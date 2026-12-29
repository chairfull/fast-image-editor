#include <QApplication>
#include <QImageReader>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <cstdio>
#include <functional>
#include "core.h"
#include "gui.h"

using namespace pp;

static qint64 g_startMs = 0;
static int fail(const QString &msg) {
    fprintf(stderr, "error: %s\n", qPrintable(msg));
    return 1;
}
static void printJson(const QJsonObject &o) {
    printf("%s\n", QJsonDocument(o).toJson(QJsonDocument::Compact).constData());
}
struct Args {
    QStringList pos;
    QMap<QString, QStringList> opts;
    bool has(const QString &k) const { return opts.contains(k); }
    QString get(const QString &k, const QString &def = {}) const {
        return opts.contains(k) && !opts[k].isEmpty() ? opts[k].first() : def;
    }
};
static Args parseArgs(const QStringList &argv, int from) {
    Args a;
    for (int i = from; i < argv.size(); i++) {
        QString s = argv[i];
        if (s.startsWith("--")) {
            QString key = s.mid(2);
            QString val;
            int eq = key.indexOf('=');
            if (eq >= 0) { val = key.mid(eq + 1); key = key.left(eq); }
            else if (i + 1 < argv.size() && !argv[i + 1].startsWith("--")) val = argv[++i];
            a.opts[key].append(val);
        } else a.pos.append(s);
    }
    return a;
}
static bool loadOrFail(const QString &path, Document &doc) {
    QString err;
    if (!loadDocument(path, doc, &err)) { fail(err); return false; }
    return true;
}
static bool saveOrFail(Document &doc, const QString &path, bool full = false) {
    QString err;
    if (!saveDocument(doc, path, full, &err)) { fail(err); return false; }
    return true;
}
static Symbol *targetSymbol(Document &doc, const Args &a, const QString &key = "into") {
    if (a.has(key)) return doc.symbolByName(a.get(key));
    return doc.root();
}
static Node *nodeArg(Document &doc, const Args &a) {
    Symbol *sym = targetSymbol(doc, a);
    if (!sym) return nullptr;
    QString name = a.get("layer", a.get("node"));
    if (name.isEmpty() && !sym->nodes.isEmpty()) return &sym->nodes.last();
    return findNode(*sym, name);
}

// camera opts shared by model/primitive/set-camera; preset first, then
// explicit angles/params override (preset label becomes custom)
static bool applyCameraArgs(Node *n, const Args &a, QString *err) {
    if (a.has("projection") && !applyCameraPreset(*n, a.get("projection"), err))
        return false;
    if (a.has("yaw")) n->camYaw = a.get("yaw").toDouble();
    if (a.has("pitch")) n->camPitch = a.get("pitch").toDouble();
    if (a.has("distance")) n->camDist = a.get("distance").toDouble();
    if (a.has("fov")) n->camFov = a.get("fov").toDouble();
    if (a.has("oblique-angle")) n->obliqueAngle = a.get("oblique-angle").toDouble();
    if (a.has("oblique-scale")) n->obliqueScale = a.get("oblique-scale").toDouble();
    if (a.has("curve")) n->camCurve = a.get("curve").toDouble();
    if (a.has("target")) {
        auto parts = a.get("target").split(',');
        if (parts.size() == 3) {
            n->camTargetX = parts[0].toDouble();
            n->camTargetY = parts[1].toDouble();
            n->camTargetZ = parts[2].toDouble();
        }
    }
    if (a.has("light-yaw")) n->lightYaw = a.get("light-yaw").toDouble();
    if (a.has("light-pitch")) n->lightPitch = a.get("light-pitch").toDouble();
    if (a.has("light-intensity")) n->lightIntensity = a.get("light-intensity").toDouble();
    if (a.has("ambient")) n->ambient = a.get("ambient").toDouble();
    return true;
}

static int benchEdit(const QString &path) {
    Document doc;
    if (!loadOrFail(path, doc)) return 1;
    QJsonObject out;
    Symbol *root = doc.root();
    // brush stamps into a scratch raster node (in-memory)
    Node scratch; scratch.id = newId(); scratch.name = "bench"; scratch.type = "raster";
    scratch.contentW = doc.w; scratch.contentH = doc.h;
    QElapsedTimer t; t.start();
    int stamps = 200;
    for (int i = 0; i < stamps; i++)
        paintStamp(doc, scratch, {double((i * 37) % qMax(1, doc.w)), double((i * 53) % qMax(1, doc.h))},
                   32, QColor(200, 40, 40, 180), false);
    out["brush_stamp_ms"] = double(t.nsecsElapsed()) / 1e6 / stamps;
    out["brush_stamps_per_sec"] = 1000.0 / out["brush_stamp_ms"].toDouble();
    // CPU filter chain on flattened canvas
    QImage flat = renderSymbolCpu(doc, *root);
    QVector<Filter> chain = {defaultFilter("hsv"), defaultFilter("blur"),
                             defaultFilter("brightness_contrast")};
    chain[0].params["hue"] = 40; chain[1].params["radius"] = 6;
    chain[2].params["contrast"] = 0.2;
    t.restart();
    int cpuRuns = 5;
    for (int i = 0; i < cpuRuns; i++) { QImage r = applyFiltersCpu(flat, chain); Q_UNUSED(r); }
    out["filter_cpu_ms"] = double(t.nsecsElapsed()) / 1e6 / cpuRuns;
    double gpuMs = -1; QString gerr;
    if (benchGpuFilter(flat, chain, &gpuMs, &gerr)) out["filter_gpu_ms"] = gpuMs;
    else out["filter_gpu_error"] = gerr;
    // transform re-render: move top layer, composite
    t.restart();
    int trRuns = 5;
    for (int i = 0; i < trRuns; i++) {
        if (!root->nodes.isEmpty()) root->nodes.last().x += 1;
        QImage r = renderSymbolCpu(doc, *root);
        Q_UNUSED(r);
    }
    out["transform_render_cpu_ms"] = double(t.nsecsElapsed()) / 1e6 / trRuns;
    // incremental save after small edit vs full save (on copies)
    QString incPath = path + ".bench-inc.ppaint";
    QFile::remove(incPath);
    QFile::copy(path, incPath);
    Document inc;
    if (loadDocument(incPath, inc, &gerr)) {
        if (!inc.root()->nodes.isEmpty()) {
            Node *n = nullptr;
            for (auto &node : inc.root()->nodes) if (node.type == "raster") n = &node;
            if (n) paintStamp(inc, *n, {100, 100}, 16, QColor(0, 255, 0), false);
        }
        qint64 before = QFileInfo(incPath).size(), written = 0;
        t.restart();
        QString e;
        saveDocument(inc, incPath, false, &e, &written);
        out["incremental_save_ms"] = double(t.nsecsElapsed()) / 1e6;
        out["incremental_bytes_written"] = written;
        out["file_bytes_before"] = before;
        QString fullPath = path + ".bench-full.ppaint";
        t.restart();
        saveDocument(inc, fullPath, true, &e, &written);
        out["full_save_ms"] = double(t.nsecsElapsed()) / 1e6;
        out["full_bytes_written"] = written;
        QFile::remove(fullPath);
    }
    QFile::remove(incPath);
    // model render: first (parse+rasterize) vs cached, if a model node exists
    {
        Node *model = nullptr;
        std::function<void(QVector<Node> &)> findModel = [&](QVector<Node> &ns) {
            for (auto &n : ns) {
                if (!model && n.type == "model") model = &n;
                findModel(n.children);
            }
        };
        for (auto &s : doc.symbols) findModel(s.nodes);
        if (model) {
            doc.modelRenderCache.clear();
            t.restart();
            QImage first = renderModelImage(doc, *model, 1.0);
            out["model_first_render_ms"] = double(t.nsecsElapsed()) / 1e6;
            t.restart();
            int runs = 20;
            for (int i = 0; i < runs; i++) {
                QImage r = renderModelImage(doc, *model, 1.0);
                Q_UNUSED(r);
            }
            out["model_cached_render_ms"] = double(t.nsecsElapsed()) / 1e6 / runs;
            ModelInfo mi = modelInfo(doc, *model);
            out["model_triangles"] = mi.triCount;
            out["model_size"] = QJsonArray{int(model->modelW), int(model->modelH)};
            t.restart();
            QString e;
            exportModelFrames(doc, *model, 8,
                              path + ".bench-turn.png", &e);
            out["model_turntable8_ms"] = double(t.nsecsElapsed()) / 1e6;
            QFile::remove(path + ".bench-turn.png");
            QFile::remove(path + ".bench-turn.png.json");
            Q_UNUSED(first);
        }
    }
    out["width"] = doc.w; out["height"] = doc.h;
    out["layers"] = root ? int(root->nodes.size()) : 0;
    printJson(out);
    return 0;
}

int main(int argc, char **argv) {
    g_startMs = QDateTime::currentMSecsSinceEpoch();
    QStringList argvList;
    for (int i = 0; i < argc; i++) argvList.append(QString::fromLocal8Bit(argv[i]));
    QString cmd = argc > 1 ? argvList[1] : QString();
    if (cmd == "--bench-edit") cmd = "bench-edit";
    QStringList cliCmds = {"create", "import", "add-layer", "add-filter", "set-filter",
                           "set-export", "add-marker", "create-symbol", "add-instance",
                           "add-stamp", "add-variant-group", "set-variant", "add-clip",
                           "export", "export-separate", "export-stamps", "preview",
                           "extract-preview", "inspect", "unpack", "compact", "relink",
                           "transform", "duplicate", "crop", "add-mask", "bench-edit",
                           "group", "ungroup", "move", "delete", "set-storage", "workspace",
                           "crunch", "set-source", "paint", "symbols",
                           "convert-to-symbol", "duplicate-symbol", "delete-symbol",
                           "rename-symbol", "swap-symbol", "break-apart",
                           "export-symbol", "delete-marker", "set-instance",
                           "stamp-place", "layers", "add-text", "set-text", "add-shape", "set-shape",
                           "set-perspective", "fonts", "import-svg", "export-svg",
                           "add-model", "set-model", "models", "export-model-frames",
                           "add-primitive", "set-primitive", "add-fill", "set-fill", "set-camera",
                           "set-alpha", "paint-mask", "mask-op", "palette", "drop-plan",
                           "import-symbols", "lazy-check",
                           "help", "--help"};
    bool isCli = cliCmds.contains(cmd);
    if (isCli && qEnvironmentVariableIsEmpty("DISPLAY"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    // QApplication (offscreen for CLI): text layout/font engine needs Gui;
    // any save renders a preview that may contain text nodes.
    QCoreApplication *appPtr = new QApplication(argc, argv);
    QImageReader::setAllocationLimit(0); // 8k canvases exceed Qt's 128 MiB default
    QCoreApplication::setApplicationName("photon-paint");
    QCoreApplication::setOrganizationName("photon-paint");
    Q_UNUSED(appPtr);

    if (!isCli) {
        GuiOptions opts;
        opts.startMs = g_startMs;
        Args a = parseArgs(argvList, 1);
        opts.files = a.pos;
        opts.kitbash = a.has("kitbash");
        if (a.has("kitbash") && !a.get("kitbash").isEmpty()) opts.files.prepend(a.get("kitbash"));
        opts.screenshot = a.get("screenshot");
        opts.openSymbol = a.get("symbol");
        opts.benchBoot = a.has("bench-boot") || a.has("bench-sharp");
        opts.benchSharp = a.has("bench-sharp");
        opts.screenshotDrop = a.get("screenshot-drop");
        opts.crunchReport = a.has("crunch-report");
        if (opts.benchBoot && !a.get("bench-boot").isEmpty()) opts.files.prepend(a.get("bench-boot"));
        if (opts.benchSharp && !a.get("bench-sharp").isEmpty()) opts.files.prepend(a.get("bench-sharp"));
        if (a.has("add-layer")) {
            opts.addLayerDoc = a.get("add-layer");
            if (!a.pos.isEmpty()) opts.addLayerImg = a.pos[0];
        }
        return runGui(opts);
    }

    Args a = parseArgs(argvList, 2);
    QString err;
    if (cmd == "help" || cmd == "--help") {
        printf("photon-paint — agent-first fast image editor\n"
               "GUI: photon-paint [doc.ppaint|img...] [--kitbash img...] [--add-layer doc img]\n"
               "CLI: create OUT --size WxH | import DOC img... [--linked] [--into SYM]\n"
               " add-layer DOC --name N | add-filter DOC --layer L --type T [--param k=v]...\n"
               " set-export DOC --layer L --mode separate|flatten|omit|data|inherit\n"
               " add-marker DOC --name M --type point|box|polygon --x --y [--w --h] [--points x,y;...]\n"
               " create-symbol DOC --name S --size WxH | add-instance DOC --symbol S [--into SYM] --x --y [--clip C] [--variant g=o]\n"
               " add-stamp DOC --symbol S --name N --grid 64 --cells 0,0;1,0 [--into SYM]\n"
               " add-variant-group DOC --group G --options a,b --default a [--into SYM]\n"
               " set-variant DOC --layer L --group G --option O | add-clip DOC --name C --start --end --fps --mode loop|pingpong|once\n"
               " transform DOC --layer L [--x --y --scale --rotate --flip-x --opacity --blend]\n"
               " duplicate DOC --layer L | relink DOC --layer L img | crop DOC --rect x,y,w,h\n"
               " add-mask DOC --layer L img [--invert]\n"
               " export DOC out.png|out.webp | export-separate DOC dir | export-stamps DOC [out.json]\n"
               " preview DOC out.png | extract-preview DOC out.png | inspect DOC | unpack DOC dir\n"
               " group DOC --layers a,b [--name G] | ungroup DOC --layer G\n"
               " move DOC --layer L [--group GROUP|--top] --index N | delete DOC --layer L\n"
               " set-storage DOC [--layer L] --mode lossless|photo95|photo90|quant565|quant555|quant444|chroma2|inherit\n"
               " workspace DOC [--symbol S] [--set zoom=2,tool=brush,markers=1] (per-tab, outside .ppaint)\n"
               " drop-plan FILE... [--selected-raster] [--selected-text] (drop popup dispatch)\n"
               " import-symbols DOC OTHER.ppaint | palette DOC --load pal.gpl|pal.json\n"
               " lazy-check DOC [--viewport x,y,w,h] [--tile-cap N] (stream vs eager exact)\n"
               " crunch DOC [--lossy photo90|photo95|jxl|quant565|quant555|quant444|chroma2] [--use-size] [--dry-run]\n"
               " set-source DOC [--layer L] --mode embed|linked (no layer = import default)\n"
               " paint DOC --layer L --x --y [--radius R] [--color #rrggbb] [--erase]\n"
               " convert-to-symbol DOC --layers a,b [--into SYM] [--name S] | symbols DOC\n"
               " duplicate-symbol DOC --symbol S [--name N] | delete-symbol DOC --symbol S [--delete-instances]\n"
               " rename-symbol DOC --symbol S --name N | export-symbol DOC --symbol S out.png\n"
               " swap-symbol DOC --layer L --symbol S | break-apart DOC --layer L [--into SYM]\n"
               " set-instance DOC --layer L [--clip C|--no-clip] [--frame N] [--variant g=o]...\n"
               " stamp-place DOC --layer L --cell x,y [--erase] [--grid N|WxH] | delete-marker DOC --name M\n"
               " add-text DOC --text T [--font-family F --font-style S --font-path P --font-size N\n"
               "   --letter-spacing --line-height --align left|center|right --color --stroke-w\n"
               "   --box-w --anchor tl|tc|tr|ml|mc|mr|bl|bc|br --fallbacks a,b --x --y --into SYM]\n"
               " set-text DOC --layer L [same opts] | fonts DOC | inspect DOC --fonts\n"
               " add-shape DOC --kind rect|rounded|ellipse|polygon|polyline|path [--points x,y;...\n"
               "   --ctrls x,y;... --w --h --radius --mode filled|outline|both --fill --fill2\n"
               "   --outline --outline-w --tag none|hitbox|spawn|placement|trigger|collision --x --y]\n"
               " set-shape DOC --layer L [same opts]\n"
               " add-model DOC model.obj|model.gltf|model.glb [--name N --x --y --w --h --into SYM\n"
               "   --yaw --pitch --distance N(0=fit) --fov --target x,y,z --light-yaw --light-pitch\n"
               "   --light-intensity --ambient --projection P] (referenced, never packed)\n"
               " set-camera DOC --layer L --projection perspective|ortho|isometric|dimetric|\n"
               "   trimetric|cabinet|cavalier|military|top|front|side|curvilinear|oblique\n"
               "   [--yaw --pitch --fov --distance --oblique-angle --oblique-scale --curve]\n"
               " set-model DOC --layer L [same opts] | models DOC | inspect DOC --models\n"
               " export-model-frames DOC --layer L --frames N out.png (turntable strip + .json)\n"
               " add-primitive DOC --kind box|sphere|cylinder|cone [--prim-size W,H,D --color\n"
               "   --faces r,l,top,bottom,front,back --flipped --hide-front --edges --flat\n"
               "   --segments --rings --x --y --w --h --yaw --pitch --fov --projection P --into SYM]\n"
               " set-primitive DOC --layer L [same opts; --no-flipped --no-hide-front --no-edges]\n"
               " add-fill DOC --color #rrggbb [--fill2 #rrggbb --x --y --w --h --into SYM]\n"
               " set-fill DOC --layer L [same opts] (solid fill: manifest only, no tiles)\n"
               " set-alpha DOC --layer L [--inherit on|off] [--lock on|off]\n"
               " paint-mask DOC --layer L --x --y [--radius R] [--value 0..255]\n"
               " mask-op DOC add|remove|invert|fill|clear|enable|disable --layer L [--value N]\n"
               " palette DOC [--set #a,#b,...|--clear] (doc palette in manifest)\n"
               " set-perspective DOC --layer L [--tilt-x DEG --tilt-y DEG --distance N |\n"
               "   --corners x,y;x,y;x,y;x,y | --reset]\n"
               " import-svg DOC file.svg [--into SYM] | export-svg DOC out.svg [--outline-text]\n"
               " export-separate DOC dir [--outline-text] (outline = explicit opt-in)\n"
               " compact DOC | layers DOC | bench-edit DOC\n");
        return 0;
    }
    if (cmd == "create") {
        if (a.pos.isEmpty()) return fail("create needs OUT.ppaint");
        QString size = a.get("size", "1920x1080");
        auto parts = size.split('x');
        int w = parts.value(0).toInt(), h = parts.value(1).toInt();
        if (w <= 0 || h <= 0) return fail("bad --size " + size);
        Document doc = makeDocument(a.get("name", QFileInfo(a.pos[0]).completeBaseName()), w, h);
        if (!saveOrFail(doc, a.pos[0], true)) return 1;
        printJson({{"created", a.pos[0]}, {"width", w}, {"height", h}});
        return 0;
    }
    if (a.pos.isEmpty()) return fail(cmd + " needs a .ppaint path");
    if (cmd == "drop-plan") {
        if (a.pos.isEmpty()) return fail("drop-plan FILE...");
        DropContext ctx;
        ctx.hasSelectedRaster = a.has("selected-raster");
        ctx.hasSelectedText = a.has("selected-text");
        ctx.hasSelectedNode = ctx.hasSelectedRaster || ctx.hasSelectedText;
        printJson(dropPlanJson(a.pos, ctx));
        return 0;
    }
    QString path = a.pos[0];

    if (cmd == "inspect") {
        QJsonObject o = inspectDocument(path, &err);
        if (o.isEmpty()) return fail(err);
        if (a.has("fonts")) printJson({{"fonts", o["fonts"]}});
        else if (a.has("models")) printJson({{"models", o["models"]}});
        else printJson(o);
        return 0;
    }
    if (cmd == "extract-preview") {
        if (a.pos.size() < 2) return fail("extract-preview DOC OUT");
        qint64 bytes = 0;
        if (!extractPreview(path, a.pos[1], &err, &bytes)) return fail(err);
        printJson({{"preview", a.pos[1]}, {"preview_bytes", bytes}});
        return 0;
    }
    if (cmd == "unpack") {
        if (a.pos.size() < 2) return fail("unpack DOC DIR");
        if (!unpackDocument(path, a.pos[1], &err)) return fail(err);
        printJson({{"unpacked", a.pos[1]}});
        return 0;
    }
    if (cmd == "bench-edit") return benchEdit(path);

    Document doc;
    if (!loadOrFail(path, doc)) return 1;
    Symbol *root = doc.root();

    if (cmd == "layers") {
        Symbol *sym = targetSymbol(doc, a);
        QJsonArray arr;
        std::function<void(const QVector<Node> &, int, const QString &)> walk =
            [&](const QVector<Node> &nodes, int depth, const QString &parent) {
                for (auto &n : nodes) {
                    arr.append(QJsonObject{{"name", n.name}, {"id", n.id}, {"type", n.type},
                                           {"export", n.exportMode}, {"visible", n.visible},
                                           {"x", n.x}, {"y", n.y}, {"scale", n.scaleX},
                                           {"depth", depth}, {"parent", parent},
                                           {"storage", n.storage},
                                           {"storage_effective", effectiveStorage(doc, n)},
                                           {"storage_kind", storageKind(doc, n)},
                                           {"stored_bytes", nodeStoredBytes(doc, n)},
                                           {"source_format", n.sourceFormat},
                                           {"linked", n.linked},
                                           {"source_missing", sourceMissing(doc, n)},
                                           {"delta_tiles", int(n.deltaTiles.size())},
                                           {"islands", int(n.islands.size())},
                                           {"variant_group", n.variantGroup},
                                           {"variant_option", n.variantOption},
                                           {"filters", int(n.filters.size())},
                                           {"tag", n.semanticTag},
                                           {"inherit_alpha", n.inheritAlpha},
                                           {"alpha_lock", n.alphaLock},
                                           {"mask", n.maskEnabled},
                                           {"perspective", n.hasPersp}});
                    walk(n.children, depth + 1, n.name);
                }
            };
        walk(sym->nodes, 0, "");
        printJson({{"layers", arr}, {"storage_default", doc.storageDefault}});
        return 0;
    }
    if (cmd == "workspace") {
        Symbol *sym = targetSymbol(doc, a, "symbol");
        if (!sym) return fail("no such symbol");
        QString key = workspaceKey(path, sym->id);
        Workspace ws;
        loadWorkspace(key, ws);
        if (a.has("set")) {
            for (auto &kv : a.get("set").split(',', Qt::SkipEmptyParts)) {
                auto parts = kv.split('=');
                if (parts.size() != 2) continue;
                if (parts[0] == "zoom") { ws.zoom = parts[1].toDouble(); ws.fitted = true; }
                else if (parts[0] == "tool") ws.tool = parts[1];
                else if (parts[0] == "brush") ws.brushSize = parts[1].toDouble();
                else if (parts[0] == "color") ws.color = parts[1];
                else if (parts[0] == "markers") ws.markers = parts[1] != "0";
                else if (parts[0] == "selected") ws.selectedId = parts[1];
                else if (parts[0] == "clip") ws.clipName = parts[1];
                else if (parts[0] == "folded") ws.folded = parts[1].split(';', Qt::SkipEmptyParts);
            }
            if (!saveWorkspace(key, ws)) return fail("workspace save failed");
        }
        printJson({{"workspace", ws.toJson()}, {"symbol", sym->name}});
        return 0;
    }
    if (cmd == "export") {
        if (a.pos.size() < 2) return fail("export DOC OUT");
        if (!exportFlatten(doc, a.pos[1], &err)) return fail(err);
        printJson({{"exported", a.pos[1]}, {"bytes", QFileInfo(a.pos[1]).size()}});
        return 0;
    }
    if (cmd == "preview") {
        if (a.pos.size() < 2) return fail("preview DOC OUT");
        double scale = qMin(1.0, 512.0 / qMax(1, qMax(doc.w, doc.h)));
        QImage img = renderSymbolCpu(doc, *root, scale);
        if (!saveImageFile(img, a.pos[1], 90, &err)) return fail(err);
        printJson({{"preview", a.pos[1]}, {"width", img.width()}, {"height", img.height()}});
        return 0;
    }
    if (cmd == "export-separate") {
        if (a.pos.size() < 2) return fail("export-separate DOC DIR");
        QJsonObject manifest;
        if (!exportSeparate(doc, a.pos[1], &err, &manifest, a.has("outline-text"))) return fail(err);
        printJson(manifest);
        return 0;
    }
    if (cmd == "export-stamps") {
        QJsonObject o = stampExportJson(doc);
        if (a.pos.size() >= 2) {
            QFile f(a.pos[1]);
            if (!f.open(QIODevice::WriteOnly)) return fail("cannot write " + a.pos[1]);
            f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
        }
        printJson(o);
        return 0;
    }
    if (cmd == "crunch") {
        CrunchOpts opts;
        opts.lossy = a.get("lossy");
        if (!opts.lossy.isEmpty() &&
            !QStringList{"photo90", "photo95", "jxl", "quant565", "quant555", "quant444", "chroma2"}.contains(opts.lossy))
            return fail("bad --lossy " + opts.lossy);
        opts.useSize = a.has("use-size");
        opts.dryRun = a.has("dry-run");
        qint64 fileBefore = QFileInfo(path).size();
        QJsonObject report = crunchDocument(doc, opts, &err);
        report["file_before"] = fileBefore;
        if (!opts.dryRun) {
            if (!saveDocument(doc, path, true, &err, nullptr, 1)) return fail(err);
            report["file_after"] = QFileInfo(path).size();
        }
        printJson(report);
        return 0;
    }
    if (cmd == "set-source") {
        QString mode = a.get("mode");
        if (a.has("layer") || a.has("node")) {
            Node *n = nodeArg(doc, a);
            if (!n) return fail("no such layer");
            if (!setSourceMode(doc, *n, mode, &err)) return fail(err);
            if (!saveOrFail(doc, path)) return 1;
            printJson({{"layer", n->name}, {"storage_kind", storageKind(doc, *n)},
                       {"linked", n->linked}});
        } else {
            if (mode != "embed" && mode != "linked") return fail("bad --mode " + mode);
            doc.sourceDefault = mode;
            if (!saveOrFail(doc, path)) return 1;
            printJson({{"source_default", doc.sourceDefault}});
        }
        return 0;
    }
    if (cmd == "paint") {
        Node *n = nodeArg(doc, a);
        if (!n || n->type != "raster") return fail("paint DOC --layer L --x --y");
        QColor color(a.get("color", "#ff0000"));
        paintStamp(doc, *n, {a.get("x", "0").toDouble(), a.get("y", "0").toDouble()},
                   a.get("radius", "16").toDouble(), color, a.has("erase"));
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"layer", n->name}, {"storage_kind", storageKind(doc, *n)},
                   {"delta_tiles", int(n->deltaTiles.size())},
                   {"mask", n->maskEnabled}});
        return 0;
    }
    if (cmd == "compact") {
        qint64 before = QFileInfo(path).size(), written = 0;
        if (!saveDocument(doc, path, true, &err, &written, 1)) return fail(err);
        printJson({{"compacted", path}, {"before", before},
                   {"after", QFileInfo(path).size()}});
        return 0;
    }

    // mutating commands: modify + incremental save
    if (cmd == "import") {
        Symbol *sym = targetSymbol(doc, a);
        if (!sym) return fail("no such symbol: " + a.get("into"));
        QStringList imgs = a.pos.mid(1);
        if (imgs.isEmpty()) return fail("import DOC img...");
        QJsonArray added;
        for (auto &img : imgs) {
            bool linked = a.has("linked") ||
                          (!a.has("embed") && doc.sourceDefault == "linked");
            Node n = importImageAsLayer(doc, img, linked, &err);
            if (!err.isEmpty()) return fail(err);
            if (a.has("name") && imgs.size() == 1) n.name = a.get("name");
            if (a.has("at")) {
                auto p = a.get("at").split(',');
                n.x = p.value(0).toDouble(); n.y = p.value(1).toDouble();
            }
            if (a.has("scale")) n.scaleX = n.scaleY = a.get("scale").toDouble();
            if (a.has("export")) n.exportMode = a.get("export");
            sym->nodes.append(n);
            added.append(n.name);
        }
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"added", added}, {"file_bytes", QFileInfo(path).size()}});
        return 0;
    }
    if (cmd == "add-layer") {
        Symbol *sym = targetSymbol(doc, a);
        Node n; n.id = newId();
        n.name = a.get("name", "layer" + QString::number(sym->nodes.size() + 1));
        n.type = "raster"; n.contentW = sym->w; n.contentH = sym->h;
        if (a.has("export")) n.exportMode = a.get("export");
        sym->nodes.append(n);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"added", n.name}});
        return 0;
    }
    if (cmd == "add-filter" || cmd == "set-filter") {
        Node *n = nodeArg(doc, a);
        if (!n) return fail("no such layer");
        Filter f = defaultFilter(a.get("type", "hsv"));
        if (!filterTypes().contains(f.type)) return fail("unknown filter " + f.type);
        for (auto &kv : a.opts.value("param")) {
            auto parts = kv.split('=');
            if (parts.size() == 2) f.params[parts[0]] = parts[1].toDouble();
        }
        if (cmd == "set-filter") n->filters.clear();
        n->filters.append(f);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"layer", n->name}, {"filters", int(n->filters.size())}});
        return 0;
    }
    if (cmd == "set-export") {
        Node *n = nodeArg(doc, a);
        if (!n) return fail("no such layer");
        n->exportMode = a.get("mode", "inherit");
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"layer", n->name}, {"export", n->exportMode}});
        return 0;
    }
    if (cmd == "add-marker") {
        Symbol *sym = targetSymbol(doc, a);
        Node *holder = nullptr;
        for (auto &n : sym->nodes) if (n.type == "marker") holder = &n;
        if (!holder) {
            Node mn; mn.id = newId(); mn.name = "markers"; mn.type = "marker";
            mn.exportMode = "data";
            sym->nodes.append(mn);
            holder = &sym->nodes.last();
        }
        Marker m;
        m.id = newId();
        m.name = a.get("name", "marker");
        m.type = a.get("type", "point");
        m.x = a.get("x", "0").toDouble(); m.y = a.get("y", "0").toDouble();
        m.w = a.get("w", "0").toDouble(); m.h = a.get("h", "0").toDouble();
        if (a.has("points")) {
            for (auto &pt : a.get("points").split(';')) {
                auto xy = pt.split(',');
                if (xy.size() == 2) m.points.append({xy[0].toDouble(), xy[1].toDouble()});
            }
        }
        holder->markers.append(m);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"marker", m.name}, {"type", m.type}});
        return 0;
    }
    if (cmd == "create-symbol") {
        QString size = a.get("size", "256x256");
        auto parts = size.split('x');
        Symbol *s = createSymbol(doc, a.get("name", "symbol"),
                                 parts.value(0).toInt(), parts.value(1).toInt());
        QString sname = s->name, sid = s->id;
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"symbol", sname}, {"id", sid}});
        return 0;
    }
    if (cmd == "add-instance" || cmd == "add-stamp") {
        Symbol *into = targetSymbol(doc, a);
        Symbol *target = doc.symbolByName(a.get("symbol"));
        if (!into || !target) return fail("no such symbol");
        QString cycle;
        if (!canContain(doc, into->id, target->id, &cycle))
            return fail("recursion rejected: " + cycle);
        Node n; n.id = newId();
        n.type = cmd == "add-instance" ? "instance" : "stamp";
        n.name = a.get("name", target->name + (cmd == "add-stamp" ? " stamps" : ""));
        n.symbolId = target->id;
        n.x = a.get("x", "0").toDouble(); n.y = a.get("y", "0").toDouble();
        if (a.has("scale")) n.scaleX = n.scaleY = a.get("scale").toDouble();
        if (a.has("rotate")) n.rotation = a.get("rotate").toDouble();
        if (a.has("clip")) n.clipName = a.get("clip");
        if (a.has("frame")) n.clipFrame = a.get("frame").toInt();
        for (auto &v : a.opts.value("variant")) {
            auto parts = v.split('=');
            if (parts.size() == 2) n.variantChoices[parts[0]] = parts[1];
        }
        if (cmd == "add-stamp") {
            auto gp = a.get("grid", "64").split('x');
            n.gridW = gp.value(0).toDouble();
            n.gridH = gp.size() > 1 ? gp[1].toDouble() : n.gridW;
            for (auto &cell : a.get("cells").split(';', Qt::SkipEmptyParts)) {
                auto xy = cell.split(',');
                Placement p;
                p.symbolId = target->id;
                p.cellX = xy.value(0).toInt(); p.cellY = xy.value(1).toInt();
                if (xy.size() > 2) p.flipX = xy[2].contains('x');
                if (xy.size() > 2) p.flipY = xy[2].contains('y');
                n.placements.append(p);
            }
            if (a.has("placements")) { // JSON array of placement objects (agent path)
                QJsonArray arr = QJsonDocument::fromJson(a.get("placements").toUtf8()).array();
                for (auto v : arr) {
                    Placement p = Placement::fromJson(v.toObject());
                    if (p.symbolId.isEmpty()) p.symbolId = target->id;
                    else if (Symbol *s = doc.symbolByName(p.symbolId)) p.symbolId = s->id;
                    n.placements.append(p);
                }
            }
        }
        into->nodes.append(n);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"added", n.name}, {"type", n.type},
                   {"placements", int(n.placements.size())}});
        return 0;
    }
    if (cmd == "add-variant-group") {
        Symbol *sym = targetSymbol(doc, a);
        VariantGroup g;
        g.name = a.get("group");
        g.options = a.get("options").split(',', Qt::SkipEmptyParts);
        g.def = a.get("default", g.options.value(0));
        if (!upsertVariantGroup(*sym, g, &err)) return fail(err);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"variant_group", g.name}, {"options", QJsonArray::fromStringList(g.options)}});
        return 0;
    }
    if (cmd == "set-variant") {
        Node *n = nodeArg(doc, a);
        if (!n) return fail("no such layer");
        n->variantGroup = a.get("group");
        n->variantOption = a.get("option");
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"layer", n->name}, {"variant_group", n->variantGroup},
                   {"variant_option", n->variantOption}});
        return 0;
    }
    if (cmd == "add-clip") {
        Symbol *sym = targetSymbol(doc, a);
        Clip c;
        c.name = a.get("name", "clip");
        c.start = a.get("start", "0").toInt();
        c.end = a.get("end", "0").toInt();
        c.fps = a.get("fps", "12").toDouble();
        c.mode = a.get("mode", "loop");
        if (!upsertClip(*sym, c, &err)) return fail(err);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"clip", c.name}, {"start", c.start}, {"end", c.end}});
        return 0;
    }
    if (cmd == "transform") {
        Node *n = nodeArg(doc, a);
        if (!n) return fail("no such layer");
        if (a.has("x")) n->x = a.get("x").toDouble();
        if (a.has("y")) n->y = a.get("y").toDouble();
        if (a.has("scale")) n->scaleX = n->scaleY = a.get("scale").toDouble();
        if (a.has("rotate")) n->rotation = a.get("rotate").toDouble();
        if (a.has("flip-x")) n->flipX = !n->flipX;
        if (a.has("flip-y")) n->flipY = !n->flipY;
        if (a.has("opacity")) n->opacity = a.get("opacity").toDouble();
        if (a.has("blend")) n->blend = a.get("blend");
        if (a.has("frame")) n->frame = a.get("frame").toInt();
        if (a.has("visible")) n->visible = a.get("visible") != "0";
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"layer", n->name}, {"x", n->x}, {"y", n->y}, {"scale", n->scaleX}});
        return 0;
    }
    if (cmd == "duplicate") {
        Symbol *sym = targetSymbol(doc, a);
        Node *n = nodeArg(doc, a);
        if (!n) return fail("no such layer");
        Node *copy = duplicateNode(*sym, n->id);
        if (!copy) return fail("duplicate failed");
        QString name = copy->name;
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"added", name}});
        return 0;
    }
    if (cmd == "group") {
        Symbol *sym = targetSymbol(doc, a);
        QStringList ids;
        for (auto &name : a.get("layers").split(',', Qt::SkipEmptyParts)) {
            Node *n = findNode(*sym, name.trimmed());
            if (!n) return fail("no such layer: " + name);
            ids.append(n->id);
        }
        QString gid;
        if (!groupNodes(*sym, ids, a.get("name"), &err, &gid)) return fail(err);
        if (!saveOrFail(doc, path)) return 1;
        Node *g = findNode(*sym, gid);
        printJson({{"group", g ? g->name : gid}, {"id", gid},
                   {"children", g ? int(g->children.size()) : 0}});
        return 0;
    }
    if (cmd == "ungroup") {
        Symbol *sym = targetSymbol(doc, a);
        Node *n = nodeArg(doc, a);
        if (!n) return fail("no such layer");
        if (!ungroupNode(*sym, n->id, &err, &doc)) return fail(err);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"ungrouped", true}, {"layers", int(sym->nodes.size())}});
        return 0;
    }
    if (cmd == "move") {
        Symbol *sym = targetSymbol(doc, a);
        Node *n = nodeArg(doc, a);
        if (!n) return fail("no such layer");
        QString parentId;
        if (a.has("group")) {
            Node *g = findNode(*sym, a.get("group"));
            if (!g) return fail("no such group");
            parentId = g->id;
        }
        int index = a.get("index", "9999").toInt();
        if (!moveNode(*sym, n->id, parentId, index, &err)) return fail(err);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"moved", n->name}});
        return 0;
    }
    if (cmd == "delete") {
        Symbol *sym = targetSymbol(doc, a);
        Node *n = nodeArg(doc, a);
        if (!n) return fail("no such layer");
        QString name = n->name;
        if (!deleteNode(*sym, n->id)) return fail("delete failed");
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"deleted", name}});
        return 0;
    }
    if (cmd == "set-storage") {
        QString mode = a.get("mode");
        if (!QStringList{"lossless", "photo95", "photo90", "quant565", "quant555", "quant444", "chroma2", "inherit"}.contains(mode))
            return fail("bad --mode " + mode);
        if (a.has("layer") || a.has("node")) {
            Node *n = nodeArg(doc, a);
            if (!n) return fail("no such layer");
            if (n->type != "raster") return fail("storage is per raster layer (or doc default)");
            n->storage = mode;
            if (!saveOrFail(doc, path)) return 1;
            printJson({{"layer", n->name}, {"storage", n->storage},
                       {"storage_effective", effectiveStorage(doc, *n)}});
        } else {
            if (mode == "inherit") return fail("doc default cannot be inherit");
            doc.storageDefault = mode;
            if (!saveOrFail(doc, path)) return 1;
            printJson({{"storage_default", doc.storageDefault}});
        }
        return 0;
    }
    if (cmd == "relink") {
        Node *n = nodeArg(doc, a);
        if (!n || a.pos.size() < 2) return fail("relink DOC --layer L img|model");
        if (n->type == "model") {
            if (!relinkModel(doc, *n, a.pos[1], &err)) return fail(err);
            ModelInfo mi = modelInfo(doc, *n);
            if (!saveOrFail(doc, path)) return 1;
            printJson({{"layer", n->name}, {"type", "model"},
                       {"model_path", n->modelPath}, {"model_status", mi.status},
                       {"triangles", mi.triCount}});
            return 0;
        }
        int deltaBefore = int(n->deltaTiles.size());
        if (!relinkLayer(doc, *n, a.pos[1], &err, a.has("reset-delta")))
            return fail(err);
        if (a.has("linked") && !n->linked) {
            QString e2;
            setSourceMode(doc, *n, "linked", &e2);
        }
        if (a.has("embed") && n->linked) {
            QString e2;
            setSourceMode(doc, *n, "embed", &e2);
        }
        if (!saveOrFail(doc, path)) return 1;
        QJsonObject out{{"layer", n->name}, {"source", n->sourcePath},
                        {"x", n->x}, {"y", n->y},
                        {"filters", int(n->filters.size())},
                        {"storage_kind", storageKind(doc, *n)},
                        {"delta_tiles", int(n->deltaTiles.size())}};
        if (deltaBefore > 0 && !a.has("reset-delta"))
            out["warning"] = "delta edits kept over new source (--reset-delta to drop)";
        printJson(out);
        return 0;
    }
    if (cmd == "add-mask") {
        Node *n = nodeArg(doc, a);
        if (!n || a.pos.size() < 2) return fail("add-mask DOC --layer L img");
        QImage mask = loadImageFile(a.pos[1], &err);
        if (mask.isNull()) return fail(err);
        Node tmp; tmp.type = "raster";
        sliceIntoTiles(doc, tmp, mask);
        n->maskTiles = tmp.tiles;
        n->maskEnabled = true;
        n->maskInvert = a.has("invert");
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"layer", n->name}, {"mask", true}});
        return 0;
    }
    if (cmd == "symbols") {
        QJsonArray arr;
        for (auto &s : doc.symbols)
            arr.append(QJsonObject{{"name", s.name}, {"id", s.id}, {"w", s.w}, {"h", s.h},
                                   {"instances", symbolInstanceCount(doc, s.id)},
                                   {"root", s.id == doc.rootId},
                                   {"nodes", int(s.nodes.size())}});
        printJson({{"symbols", arr}});
        return 0;
    }
    if (cmd == "convert-to-symbol") {
        Symbol *sym = targetSymbol(doc, a);
        if (!sym) return fail("no such symbol: " + a.get("into"));
        QStringList ids;
        for (auto &name : a.get("layers").split(',', Qt::SkipEmptyParts)) {
            Node *n = findNode(*sym, name.trimmed());
            if (!n) return fail("no such layer: " + name);
            ids.append(n->id);
        }
        QString sid, iid;
        if (!convertToSymbol(doc, *sym, ids, a.get("name"), &err, &sid, &iid))
            return fail(err);
        Symbol *made = doc.symbol(sid);
        QString sname = made ? made->name : sid;
        int sw = made ? made->w : 0, sh = made ? made->h : 0;
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"symbol", sname}, {"id", sid}, {"instance_id", iid},
                   {"w", sw}, {"h", sh}});
        return 0;
    }
    if (cmd == "duplicate-symbol") {
        Symbol *src = doc.symbolByName(a.get("symbol"));
        if (!src) return fail("no such symbol");
        Symbol *copy = duplicateSymbol(doc, src->id, a.get("name"));
        if (!copy) return fail("duplicate failed");
        QString name = copy->name, id = copy->id;
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"symbol", name}, {"id", id}});
        return 0;
    }
    if (cmd == "delete-symbol") {
        Symbol *src = doc.symbolByName(a.get("symbol"));
        if (!src) return fail("no such symbol");
        QString name = src->name;
        int instances = 0;
        if (!deleteSymbol(doc, src->id, a.has("delete-instances"), &err, &instances))
            return fail(err);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"deleted", name}, {"instances_removed", instances}});
        return 0;
    }
    if (cmd == "rename-symbol") {
        Symbol *src = doc.symbolByName(a.get("symbol"));
        if (!src) return fail("no such symbol");
        if (!renameSymbol(doc, src->id, a.get("name"), &err)) return fail(err);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"symbol", a.get("name")}});
        return 0;
    }
    if (cmd == "export-symbol") {
        Symbol *src = doc.symbolByName(a.get("symbol"));
        if (!src || a.pos.size() < 2) return fail("export-symbol DOC --symbol S out.png");
        QMap<QString, QString> choices;
        for (auto &v : a.opts.value("variant")) {
            auto parts = v.split('=');
            if (parts.size() == 2) choices[parts[0]] = parts[1];
        }
        int frame = a.has("frame") ? a.get("frame").toInt() : -1;
        QImage img = renderSymbolCpu(doc, *src, 1.0, choices, frame);
        if (!saveImageFile(img, a.pos[1], 90, &err)) return fail(err);
        printJson({{"exported", a.pos[1]}, {"symbol", src->name},
                   {"width", img.width()}, {"height", img.height()}});
        return 0;
    }
    if (cmd == "swap-symbol" || cmd == "set-instance") {
        Symbol *sym = targetSymbol(doc, a);
        Node *n = nodeArg(doc, a);
        if (!sym || !n) return fail("no such layer");
        if (a.has("symbol")) {
            Symbol *target = doc.symbolByName(a.get("symbol"));
            if (!target) return fail("no such symbol");
            if (!swapInstanceSymbol(doc, *sym, n->id, target->id, &err)) return fail(err);
            n = findNode(*sym, n->id);
        }
        if (cmd == "set-instance") {
            if (n->type != "instance" && n->type != "stamp") return fail("select an instance");
            if (a.has("no-clip")) { n->clipName.clear(); n->clipFrame = 0; }
            if (a.has("clip")) n->clipName = a.get("clip");
            if (a.has("frame")) n->clipFrame = a.get("frame").toInt();
            for (auto &v : a.opts.value("variant")) {
                auto parts = v.split('=');
                if (parts.size() == 2) n->variantChoices[parts[0]] = parts[1];
            }
        }
        QJsonObject out{{"layer", n->name}, {"symbol_id", n->symbolId},
                        {"clip", n->clipName}, {"clip_frame", n->clipFrame}};
        if (!saveOrFail(doc, path)) return 1;
        printJson(out);
        return 0;
    }
    if (cmd == "break-apart") {
        Symbol *sym = targetSymbol(doc, a);
        Node *n = nodeArg(doc, a);
        if (!sym || !n) return fail("no such layer");
        QString gid;
        if (!breakApartInstance(doc, *sym, n->id, &err, &gid)) return fail(err);
        if (!saveOrFail(doc, path)) return 1;
        Node *g = findNode(*sym, gid);
        printJson({{"group", g ? g->name : gid}, {"id", gid},
                   {"children", g ? int(g->children.size()) : 0}});
        return 0;
    }
    if (cmd == "delete-marker") {
        Symbol *sym = targetSymbol(doc, a);
        if (!sym || !deleteMarker(*sym, a.get("name"))) return fail("no such marker");
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"deleted_marker", a.get("name")}});
        return 0;
    }
    if (cmd == "stamp-place") {
        Node *n = nodeArg(doc, a);
        if (!n || n->type != "stamp") return fail("select a stamp layer");
        if (a.has("grid")) {
            auto gp = a.get("grid").split('x');
            n->gridW = gp.value(0).toDouble();
            n->gridH = gp.size() > 1 ? gp[1].toDouble() : n->gridW;
        }
        auto xy = a.get("cell").split(',');
        if (xy.size() != 2) return fail("stamp-place DOC --layer L --cell x,y [--erase]");
        bool changed = stampPlace(*n, xy[0].toInt(), xy[1].toInt(), a.has("erase"));
        int count = int(n->placements.size());
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"layer", n->name}, {"changed", changed}, {"placements", count}});
        return 0;
    }
    if (cmd == "fonts") {
        printJson(fontsJson(doc));
        return 0;
    }
    if (cmd == "models") {
        printJson(modelsJson(doc));
        return 0;
    }
    if (cmd == "add-model" || cmd == "set-model") {
        Symbol *sym = targetSymbol(doc, a);
        if (!sym) return fail("no such symbol: " + a.get("into"));
        Node *n = nullptr;
        Node fresh;
        if (cmd == "add-model") {
            if (a.pos.size() < 2)
                return fail("add-model DOC model.obj|model.gltf|model.glb");
            fresh = makeModelNode(doc, a.pos[1], a.get("name"), &err);
            if (!err.isEmpty()) return fail(err);
            fresh.x = a.get("x", "0").toDouble();
            fresh.y = a.get("y", "0").toDouble();
            n = &fresh;
        } else {
            n = nodeArg(doc, a);
            if (!n || n->type != "model") return fail("select a model layer");
            if (a.has("x")) n->x = a.get("x").toDouble();
            if (a.has("y")) n->y = a.get("y").toDouble();
            if (a.has("name")) n->name = a.get("name");
            if (a.pos.size() >= 2) { // relink to a new model file
                if (!relinkModel(doc, *n, a.pos[1], &err)) return fail(err);
            }
        }
        if (a.has("w")) n->modelW = a.get("w").toDouble();
        if (a.has("h")) n->modelH = a.get("h").toDouble();
        if (!applyCameraArgs(n, a, &err)) return fail(err);
        if (a.has("export")) n->exportMode = a.get("export");
        ModelInfo mi = modelInfo(doc, *n);
        QJsonObject out{{"layer", n->name}, {"type", "model"},
                        {"model_path", n->modelPath}, {"model_hash", n->modelHash},
                        {"model_status", mi.status}, {"format", mi.format},
                        {"triangles", mi.triCount}, {"vertices", mi.vertexCount},
                        {"bounds3d", QJsonObject{
                            {"min", QJsonArray{mi.boundsMin.x(), mi.boundsMin.y(), mi.boundsMin.z()}},
                            {"max", QJsonArray{mi.boundsMax.x(), mi.boundsMax.y(), mi.boundsMax.z()}}}},
                        {"camera", cameraJson(*n)},
                        {"unsupported", QJsonArray::fromStringList(mi.unsupported)}};
        if (cmd == "add-model") sym->nodes.append(fresh);
        if (!saveOrFail(doc, path)) return 1;
        out["file_bytes"] = QFileInfo(path).size();
        printJson(out);
        return 0;
    }
    if (cmd == "set-camera") {
        Node *n = nodeArg(doc, a);
        if (!n || (n->type != "model" && n->type != "primitive"))
            return fail("select a model or primitive layer");
        if (!applyCameraArgs(n, a, &err)) return fail(err);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"layer", n->name}, {"type", n->type},
                   {"camera", cameraJson(*n)}});
        return 0;
    }
    if (cmd == "export-model-frames") {
        Node *n = nodeArg(doc, a);
        if (!n || (n->type != "model" && n->type != "primitive") || a.pos.size() < 2)
            return fail("export-model-frames DOC --layer L --frames N out.png");
        QJsonObject manifest;
        int frames = a.get("frames", "8").toInt();
        if (!exportModelFrames(doc, *n, frames, a.pos[1], &err, &manifest))
            return fail(err);
        manifest["exported"] = a.pos[1];
        manifest["bytes"] = QFileInfo(a.pos[1]).size();
        printJson(manifest);
        return 0;
    }
    if (cmd == "add-text" || cmd == "set-text") {
        Symbol *sym = targetSymbol(doc, a);
        if (!sym) return fail("no such symbol: " + a.get("into"));
        Node *n = nullptr;
        Node fresh;
        if (cmd == "add-text") {
            fresh.id = newId();
            fresh.type = "text";
            fresh.name = a.get("name", "text");
            fresh.text = a.get("text", "Text");
            fresh.x = a.get("x", "0").toDouble();
            fresh.y = a.get("y", "0").toDouble();
            n = &fresh;
        } else {
            n = nodeArg(doc, a);
            if (!n || n->type != "text") return fail("select a text layer");
            if (a.has("text")) n->text = a.get("text");
            if (a.has("x")) n->x = a.get("x").toDouble();
            if (a.has("y")) n->y = a.get("y").toDouble();
        }
        if (a.has("font-family")) n->fontFamily = a.get("font-family");
        if (a.has("font-style")) n->fontStyle = a.get("font-style");
        if (a.has("font-path")) {
            QString fp = a.get("font-path");
            QString abs = QFileInfo(fp).isAbsolute() ? fp
                          : QFileInfo(path).absoluteDir().filePath(fp);
            if (QFile::exists(abs)) {
                n->fontHash = fileSha256(abs);
                // store relative to doc when possible (portable project folder)
                QString rel = QFileInfo(path).absoluteDir().relativeFilePath(
                    QFileInfo(abs).absoluteFilePath());
                n->fontPath = rel.startsWith("../..") ? fp : rel;
            } else {
                n->fontPath = fp;
                n->fontHash.clear();
            }
        }
        if (a.has("no-font-path")) { n->fontPath.clear(); n->fontHash.clear(); }
        if (a.has("fallbacks"))
            n->fontFallbacks = a.get("fallbacks").split(',', Qt::SkipEmptyParts);
        if (a.has("font-size")) n->fontSize = a.get("font-size").toDouble();
        if (a.has("letter-spacing")) n->letterSpacing = a.get("letter-spacing").toDouble();
        if (a.has("line-height")) n->lineHeight = a.get("line-height").toDouble();
        if (a.has("box-w")) n->boxW = a.get("box-w").toDouble();
        if (a.has("align")) n->align = a.get("align");
        if (a.has("color")) n->textColor = a.get("color");
        if (a.has("stroke-w")) n->textStrokeW = a.get("stroke-w").toDouble();
        if (a.has("stroke-color")) n->strokeColor = a.get("stroke-color");
        if (a.has("anchor")) n->anchor = a.get("anchor");
        if (a.has("export")) n->exportMode = a.get("export");
        if (a.has("name") && cmd == "set-text") n->name = a.get("name");
        refreshTextLayout(doc, *n);
        FontResolution fr = resolveFont(doc, *n);
        QJsonObject out{{"layer", n->name}, {"type", "text"},
                        {"font_status", fr.status}, {"font_missing", fr.missing},
                        {"font_family_used", fr.familyUsed},
                        {"bounds", n->textLayout["bounds"]},
                        {"layout", n->textLayout}};
        if (cmd == "add-text") sym->nodes.append(fresh);
        if (!saveOrFail(doc, path)) return 1;
        out["file_bytes"] = QFileInfo(path).size();
        printJson(out);
        return 0;
    }
    if (cmd == "add-shape" || cmd == "set-shape") {
        Symbol *sym = targetSymbol(doc, a);
        if (!sym) return fail("no such symbol: " + a.get("into"));
        Node *n = nullptr;
        Node fresh;
        if (cmd == "add-shape") {
            fresh.id = newId();
            fresh.type = "shape";
            fresh.name = a.get("name", "shape");
            fresh.shapeKind = a.get("kind", "rect");
            fresh.x = a.get("x", "0").toDouble();
            fresh.y = a.get("y", "0").toDouble();
            n = &fresh;
        } else {
            n = nodeArg(doc, a);
            if (!n || n->type != "shape") return fail("select a shape layer");
            if (a.has("kind")) n->shapeKind = a.get("kind");
            if (a.has("x")) n->x = a.get("x").toDouble();
            if (a.has("y")) n->y = a.get("y").toDouble();
            if (a.has("name")) n->name = a.get("name");
        }
        if (!QStringList{"rect", "rounded", "ellipse", "polygon", "polyline", "path"}
                 .contains(n->shapeKind))
            return fail("bad --kind " + n->shapeKind);
        if (a.has("w")) n->shapeW = a.get("w").toDouble();
        if (a.has("h")) n->shapeH = a.get("h").toDouble();
        if (a.has("radius")) n->cornerRadius = a.get("radius").toDouble();
        auto parsePts = [](const QString &s) {
            QVector<QPointF> pts;
            for (auto &pair : s.split(';', Qt::SkipEmptyParts)) {
                auto xy = pair.split(',');
                if (xy.size() == 2) pts.append({xy[0].toDouble(), xy[1].toDouble()});
            }
            return pts;
        };
        if (a.has("points")) n->shapePoints = parsePts(a.get("points"));
        if (a.has("ctrls")) n->shapeCtrls = parsePts(a.get("ctrls"));
        if (a.has("mode")) {
            n->shapeMode = a.get("mode");
            if (!QStringList{"filled", "outline", "both"}.contains(n->shapeMode))
                return fail("bad --mode " + n->shapeMode);
        }
        if (a.has("fill")) n->fill = a.get("fill");
        if (a.has("fill2")) n->fill2 = a.get("fill2");
        if (a.has("no-fill2")) n->fill2.clear();
        if (a.has("outline")) n->shapeStroke = a.get("outline");
        if (a.has("outline-w")) n->shapeStrokeW = a.get("outline-w").toDouble();
        if (a.has("tag")) {
            n->semanticTag = a.get("tag");
            if (n->semanticTag != "none" && !a.has("export") &&
                n->exportMode == "inherit")
                n->exportMode = "data"; // areas are data unless chosen otherwise
        }
        if (a.has("export")) n->exportMode = a.get("export");
        QRectF b = shapeLocalBounds(*n);
        QJsonObject out{{"layer", n->name}, {"type", "shape"}, {"kind", n->shapeKind},
                        {"mode", n->shapeMode},
                        {"tag", n->semanticTag}, {"export", n->exportMode},
                        {"bounds", QJsonObject{{"x", b.x()}, {"y", b.y()},
                                               {"w", b.width()}, {"h", b.height()}}}};
        if (cmd == "add-shape") sym->nodes.append(fresh);
        if (!saveOrFail(doc, path)) return 1;
        out["file_bytes"] = QFileInfo(path).size();
        printJson(out);
        return 0;
    }
    if (cmd == "add-primitive" || cmd == "set-primitive") {
        Symbol *sym = targetSymbol(doc, a);
        if (!sym) return fail("no such symbol: " + a.get("into"));
        Node *n = nullptr;
        Node fresh;
        if (cmd == "add-primitive") {
            fresh = makePrimitiveNode(a.get("kind", "box"), a.get("name"));
            if (!QStringList{"box", "sphere", "cylinder", "cone"}.contains(fresh.primKind) ||
                (a.has("kind") && fresh.primKind != a.get("kind")))
                return fail("bad --kind " + a.get("kind") + " (box|sphere|cylinder|cone)");
            fresh.x = a.get("x", "0").toDouble();
            fresh.y = a.get("y", "0").toDouble();
            n = &fresh;
        } else {
            n = nodeArg(doc, a);
            if (!n || n->type != "primitive") return fail("select a primitive layer");
            if (a.has("kind")) {
                if (!QStringList{"box", "sphere", "cylinder", "cone"}.contains(a.get("kind")))
                    return fail("bad --kind " + a.get("kind"));
                n->primKind = a.get("kind");
            }
            if (a.has("x")) n->x = a.get("x").toDouble();
            if (a.has("y")) n->y = a.get("y").toDouble();
            if (a.has("name")) n->name = a.get("name");
        }
        if (a.has("prim-size")) {
            auto p = a.get("prim-size").split(',');
            if (p.size() >= 1) n->primW = p[0].toDouble();
            if (p.size() >= 2) n->primH = p[1].toDouble();
            if (p.size() >= 3) n->primD = p[2].toDouble();
        }
        if (a.has("prim-w")) n->primW = a.get("prim-w").toDouble();
        if (a.has("prim-h")) n->primH = a.get("prim-h").toDouble();
        if (a.has("prim-d")) n->primD = a.get("prim-d").toDouble();
        if (a.has("color")) { n->primColor = a.get("color"); n->faceColors.clear(); }
        if (a.has("faces"))
            n->faceColors = a.get("faces").split(',', Qt::KeepEmptyParts);
        if (a.has("flipped")) n->primFlipped = a.get("flipped") != "0" && a.get("flipped") != "off";
        if (a.has("no-flipped")) n->primFlipped = false;
        if (a.has("hide-front")) n->primHideFront = a.get("hide-front") != "0" && a.get("hide-front") != "off";
        if (a.has("no-hide-front")) n->primHideFront = false;
        if (a.has("edges")) n->primEdges = a.get("edges") != "0" && a.get("edges") != "off";
        if (a.has("no-edges")) n->primEdges = false;
        if (a.has("smooth")) n->primSmooth = a.get("smooth") != "0" && a.get("smooth") != "off";
        if (a.has("flat")) n->primSmooth = false;
        if (a.has("segments")) n->primSegments = a.get("segments").toInt();
        if (a.has("rings")) n->primRings = a.get("rings").toInt();
        if (a.has("w")) n->modelW = a.get("w").toDouble();
        if (a.has("h")) n->modelH = a.get("h").toDouble();
        if (!applyCameraArgs(n, a, &err)) return fail(err);
        if (a.has("export")) n->exportMode = a.get("export");
        QJsonObject out{{"layer", n->name}, {"type", "primitive"},
                        {"kind", n->primKind},
                        {"prim_size", QJsonArray{n->primW, n->primH, n->primD}},
                        {"color", n->primColor},
                        {"face_colors", QJsonArray::fromStringList(n->faceColors)},
                        {"flipped", n->primFlipped},
                        {"hide_front", n->primHideFront},
                        {"edges", n->primEdges}, {"smooth", n->primSmooth},
                        {"triangles", primitiveTriCount(*n)},
                        {"camera", cameraJson(*n)}};
        if (cmd == "add-primitive") sym->nodes.append(fresh);
        if (!saveOrFail(doc, path)) return 1;
        out["file_bytes"] = QFileInfo(path).size();
        printJson(out);
        return 0;
    }
    if (cmd == "add-fill" || cmd == "set-fill") {
        Symbol *sym = targetSymbol(doc, a);
        if (!sym) return fail("no such symbol: " + a.get("into"));
        Node *n = nullptr;
        Node fresh;
        if (cmd == "add-fill") {
            fresh = makeFillNode(a.get("color", "#3a7bd5"),
                                 a.has("w") ? a.get("w").toDouble() : sym->w,
                                 a.has("h") ? a.get("h").toDouble() : sym->h,
                                 a.get("name"));
            fresh.x = a.get("x", "0").toDouble();
            fresh.y = a.get("y", "0").toDouble();
            n = &fresh;
        } else {
            n = nodeArg(doc, a);
            if (!n || n->type != "fill") return fail("select a fill layer");
            if (a.has("x")) n->x = a.get("x").toDouble();
            if (a.has("y")) n->y = a.get("y").toDouble();
            if (a.has("name")) n->name = a.get("name");
            if (a.has("w")) n->shapeW = a.get("w").toDouble();
            if (a.has("h")) n->shapeH = a.get("h").toDouble();
        }
        if (a.has("color")) n->fill = a.get("color");
        if (a.has("fill2")) n->fill2 = a.get("fill2");
        if (a.has("no-fill2")) n->fill2.clear();
        if (a.has("export")) n->exportMode = a.get("export");
        QJsonObject out{{"layer", n->name}, {"type", "fill"},
                        {"color", n->fill}, {"fill2", n->fill2},
                        {"size", QJsonArray{n->shapeW, n->shapeH}},
                        {"x", n->x}, {"y", n->y}};
        if (cmd == "add-fill") sym->nodes.append(fresh);
        if (!saveOrFail(doc, path)) return 1;
        out["file_bytes"] = QFileInfo(path).size();
        printJson(out);
        return 0;
    }
    if (cmd == "set-alpha") {
        Node *n = nodeArg(doc, a);
        if (!n) return fail("set-alpha DOC --layer L [--inherit on|off] [--lock on|off]");
        auto onOff = [](const QString &v) { return v == "on" || v == "1" || v == "true"; };
        if (a.has("inherit")) n->inheritAlpha = onOff(a.get("inherit"));
        if (a.has("lock")) n->alphaLock = onOff(a.get("lock"));
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"layer", n->name}, {"inherit_alpha", n->inheritAlpha},
                   {"alpha_lock", n->alphaLock}});
        return 0;
    }
    if (cmd == "paint-mask") {
        Node *n = nodeArg(doc, a);
        if (!n) return fail("paint-mask DOC --layer L --x --y [--radius R] [--value 0..255]");
        paintMaskStamp(doc, *n, {a.get("x", "0").toDouble(), a.get("y", "0").toDouble()},
                       a.get("radius", "16").toDouble(),
                       a.get("value", "0").toInt());
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"layer", n->name}, {"mask", n->maskEnabled},
                   {"mask_tiles", int(n->maskTiles.size())}});
        return 0;
    }
    if (cmd == "mask-op") {
        Node *n = nodeArg(doc, a);
        if (!n || a.pos.size() < 2)
            return fail("mask-op DOC add|remove|invert|fill|clear|enable|disable --layer L [--value N]");
        if (!maskOp(doc, *n, a.pos[1], a.get("value", "255").toInt(), &err))
            return fail(err);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"layer", n->name}, {"mask", n->maskEnabled},
                   {"mask_invert", n->maskInvert},
                   {"mask_tiles", int(n->maskTiles.size())}});
        return 0;
    }
    if (cmd == "palette") {
        if (a.has("load")) {
            QStringList colors = parsePaletteFile(a.get("load"), &err);
            if (colors.isEmpty()) return fail(err);
            doc.palette = colors;
            if (!saveOrFail(doc, path)) return 1;
        } else if (a.has("set")) {
            doc.palette = a.get("set").split(',', Qt::SkipEmptyParts);
            if (!saveOrFail(doc, path)) return 1;
        } else if (a.has("clear")) {
            doc.palette.clear();
            if (!saveOrFail(doc, path)) return 1;
        }
        printJson({{"palette", QJsonArray::fromStringList(doc.palette)}});
        return 0;
    }
    if (cmd == "import-symbols") {
        if (a.pos.size() < 2) return fail("import-symbols DOC OTHER.ppaint");
        Document other;
        if (!loadOrFail(a.pos[1], other)) return 1;
        int n = importSymbolsFrom(doc, other, &err);
        if (n == 0) return fail(err);
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"imported_symbols", n},
                   {"symbols", int(doc.symbols.size())}});
        return 0;
    }
    if (cmd == "lazy-check") {
        // viewport tile selection + stream-to-sharp exactness, headless:
        // collect lazy (nothing decoded yet beyond caches), decode missing,
        // re-collect, compare rendered pixels vs eager render
        if (a.has("tile-cap")) doc.tiles.cacheCap = a.get("tile-cap").toInt();
        QRectF vp(0, 0, root->w, root->h);
        if (a.has("viewport")) {
            auto parts = a.get("viewport").split(',');
            if (parts.size() == 4)
                vp = QRectF(parts[0].toDouble(), parts[1].toDouble(),
                            parts[2].toDouble(), parts[3].toDouble());
        }
        QVector<LazyMissing> missing;
        LazyOptions lazy;
        lazy.viewport = vp;
        lazy.missing = &missing;
        QVector<DrawItem> items;
        collectItems(doc, *root, QTransform(), 1.0, {}, -1, 0, items, nullptr, 1.0, &lazy);
        int firstMissing = missing.size();
        int firstItems = items.size();
        QSet<QString> seen;
        for (auto &m : missing) {
            if (!m.tileHash.isEmpty() && !seen.contains(m.tileHash)) {
                seen.insert(m.tileHash);
                doc.tiles.insert(m.tileHash, doc.tiles.decode(m.tileHash));
            }
            if (!m.sourceKey.isEmpty() && !doc.sourceCache.contains(m.sourceKey)) {
                // find node to decode its source eagerly for the check
                std::function<void(QVector<Node> &)> walk = [&](QVector<Node> &ns) {
                    for (auto &n : ns) {
                        if (n.type == "raster" && sourceCacheKey(n) == m.sourceKey &&
                            !doc.sourceCache.contains(m.sourceKey)) {
                            QImage img = !n.sourceBlob.isEmpty()
                                ? decodeSourceBytes(doc.blobs.get(n.sourceBlob))
                                : decodeSourceFile(n.sourcePath);
                            if (!img.isNull()) doc.sourceCache[m.sourceKey] = img;
                        }
                        walk(n.children);
                    }
                };
                walk(root->nodes);
            }
        }
        // stream until sharp (delta/mask tiles surface on second pass)
        for (int pass = 0; pass < 4; pass++) {
            missing.clear(); items.clear();
            collectItems(doc, *root, QTransform(), 1.0, {}, -1, 0, items, nullptr, 1.0, &lazy);
            if (missing.isEmpty()) break;
            for (auto &m : missing)
                if (!m.tileHash.isEmpty())
                    doc.tiles.insert(m.tileHash, doc.tiles.decode(m.tileHash));
        }
        QImage lazyImg(root->w, root->h, QImage::Format_RGBA8888);
        lazyImg.fill(Qt::transparent);
        {
            QPainter p(&lazyImg);
            for (auto &it : items) {
                if (it.dataOnly) continue;
                QImage layer = applyClipAlpha(applyFiltersCpu(it.img, it.filters), it);
                p.save(); p.setOpacity(it.opacity);
                p.setCompositionMode(blendMode(it.blend));
                p.setTransform(it.xf); p.drawImage(0, 0, layer); p.restore();
            }
        }
        QImage eager = renderSymbolCpu(doc, *root);
        // compare only inside viewport (lazy legitimately skips outside)
        QRect vr = vp.toRect().intersected(eager.rect());
        long diff = 0;
        for (int y = vr.top(); y <= vr.bottom(); y++) {
            const uchar *a1 = lazyImg.constScanLine(y);
            const uchar *b1 = eager.constScanLine(y);
            for (int x = vr.left(); x <= vr.right(); x++)
                if (memcmp(a1 + x * 4, b1 + x * 4, 4) != 0) diff++;
        }
        printJson({{"viewport", QJsonArray{vp.x(), vp.y(), vp.width(), vp.height()}},
                   {"first_items", firstItems},
                   {"first_missing", firstMissing},
                   {"sharp_items", int(items.size())},
                   {"still_missing", int(missing.size())},
                   {"diff_pixels_in_viewport", double(diff)},
                   {"tile_cache", int(doc.tiles.cache.size())},
                   {"tile_cache_cap", doc.tiles.cacheCap}});
        return 0;
    }
    if (cmd == "set-perspective") {
        Node *n = nodeArg(doc, a);
        if (!n) return fail("no such layer");
        if (a.has("reset")) {
            clearPerspective(*n);
        } else if (a.has("corners")) {
            QVector<QPointF> corners;
            for (auto &pair : a.get("corners").split(';', Qt::SkipEmptyParts)) {
                auto xy = pair.split(',');
                if (xy.size() == 2) corners.append({xy[0].toDouble(), xy[1].toDouble()});
            }
            if (!setPerspectiveCorners(*n, corners, &err)) return fail(err);
            if (a.has("tilt-x")) n->tiltX = a.get("tilt-x").toDouble();
            if (a.has("tilt-y")) n->tiltY = a.get("tilt-y").toDouble();
            if (a.has("distance")) n->perspDist = a.get("distance").toDouble();
        } else {
            double tx = a.has("tilt-x") ? a.get("tilt-x").toDouble() : n->tiltX;
            double ty = a.has("tilt-y") ? a.get("tilt-y").toDouble() : n->tiltY;
            double dist = a.has("distance") ? a.get("distance").toDouble() : n->perspDist;
            if (!setPerspective(doc, *n, tx, ty, dist, &err)) return fail(err);
        }
        QJsonArray corners;
        for (auto &c : n->perspCorners) corners.append(QJsonArray{c.x(), c.y()});
        QJsonObject out{{"layer", n->name}, {"perspective", n->hasPersp},
                        {"corners", corners}, {"tilt_x", n->tiltX},
                        {"tilt_y", n->tiltY}, {"distance", n->perspDist}};
        if (!saveOrFail(doc, path)) return 1;
        printJson(out);
        return 0;
    }
    if (cmd == "import-svg") {
        Symbol *sym = targetSymbol(doc, a);
        if (!sym || a.pos.size() < 2) return fail("import-svg DOC file.svg [--into SYM]");
        QJsonObject report;
        if (!importSvg(doc, *sym, a.pos[1], &err, &report)) return fail(err);
        if (!saveOrFail(doc, path)) return 1;
        printJson(report);
        return 0;
    }
    if (cmd == "export-svg") {
        if (a.pos.size() < 2) return fail("export-svg DOC out.svg [--outline-text]");
        if (!exportSvg(doc, a.pos[1], a.has("outline-text"), &err)) return fail(err);
        printJson({{"exported", a.pos[1]}, {"bytes", QFileInfo(a.pos[1]).size()}});
        return 0;
    }
    if (cmd == "crop") {
        auto parts = a.get("rect").split(',');
        if (parts.size() != 4) return fail("crop DOC --rect x,y,w,h");
        double cx = parts[0].toDouble(), cy = parts[1].toDouble();
        doc.w = parts[2].toInt(); doc.h = parts[3].toInt();
        root->w = doc.w; root->h = doc.h;
        for (auto &n : root->nodes) { n.x -= cx; n.y -= cy; }
        if (!saveOrFail(doc, path)) return 1;
        printJson({{"width", doc.w}, {"height", doc.h}});
        return 0;
    }
    return fail("unknown command " + cmd);
}
