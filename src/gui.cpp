#include "gui.h"
#include <QApplication>
#include <QCheckBox>
#include <QDateTime>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QKeyEvent>
#include <QMatrix4x4>
#include <QColorDialog>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMainWindow>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QClipboard>
#include <QJsonArray>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QOffscreenSurface>
#include <QSurfaceFormat>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QPushButton>
#include <QSlider>
#include <QStatusBar>
#include <QTimer>
#include <QTabWidget>
#include <QTabBar>
#include <QMenu>
#include <QCloseEvent>
#include <memory>
#include <functional>
#include <QToolBar>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <cmath>

using namespace pp;

static const char *VERT = R"(
#version 330 core
layout(location=0) in vec2 pos;
layout(location=1) in vec2 uv;
uniform mat4 uMat;
out vec2 vUv;
out vec2 vPos;
void main(){ vUv=uv; vPos=pos; gl_Position=uMat*vec4(pos,0.,1.); }
)";
static const char *PLAIN_FRAG = R"(
#version 330 core
uniform sampler2D uTex;
uniform float uOpacity;
uniform int uChecker;
in vec2 vUv;
in vec2 vPos;
out vec4 frag;
void main(){
  if(uChecker==1){
    float c=mod(floor(vPos.x/16.)+floor(vPos.y/16.),2.);
    frag=vec4(vec3(.28+.10*c),1.);
  }else{
    vec4 col=texture(uTex,vUv);
    frag=vec4(col.rgb,col.a*uOpacity);
  }
}
)";

struct GlQuad {
    QOpenGLFunctions *gl = nullptr;
    GLuint vao = 0, vbo = 0;
    typedef void (*GenVAO)(GLsizei, GLuint *);
    typedef void (*BindVAO)(GLuint);
    GenVAO genVAO = nullptr;
    BindVAO bindVAO = nullptr;
    void init(QOpenGLFunctions *f, QOpenGLContext *ctx = nullptr) {
        gl = f;
        if (!ctx) ctx = QOpenGLContext::currentContext();
        if (ctx) {
            genVAO = (GenVAO)ctx->getProcAddress("glGenVertexArrays");
            bindVAO = (BindVAO)ctx->getProcAddress("glBindVertexArray");
        }
        if (genVAO) genVAO(1, &vao);
        gl->glGenBuffers(1, &vbo);
        if (bindVAO) bindVAO(vao);
        gl->glBindBuffer(GL_ARRAY_BUFFER, vbo);
        gl->glEnableVertexAttribArray(0);
        gl->glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
        gl->glEnableVertexAttribArray(1);
        gl->glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void *)(2 * sizeof(float)));
    }
    void draw(float x, float y, float w, float h) {
        float v[] = {x, y, 0, 0, x + w, y, 1, 0, x, y + h, 0, 1,
                     x + w, y, 1, 0, x + w, y + h, 1, 1, x, y + h, 0, 1};
        if (bindVAO) bindVAO(vao);
        gl->glBindBuffer(GL_ARRAY_BUFFER, vbo);
        gl->glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_DYNAMIC_DRAW);
        gl->glDrawArrays(GL_TRIANGLES, 0, 6);
    }
};
static QMatrix4x4 matFromTransform(const QTransform &t) {
    QMatrix4x4 m;
    m.setRow(0, QVector4D(t.m11(), t.m21(), 0, t.dx()));
    m.setRow(1, QVector4D(t.m12(), t.m22(), 0, t.dy()));
    return m;
}
// Apply filter chain on GPU, src texture -> returns texture id (one of fboTex[2]).
static GLuint gpuFilterChain(QOpenGLFunctions *gl, QOpenGLShaderProgram &prog, GlQuad &quad,
                             GLuint srcTex, int w, int h, const QVector<Filter> &filters,
                             GLuint fbo[2], GLuint fboTex[2]) {
    GLuint cur = srcTex;
    int dst = 0;
    prog.bind();
    for (auto &f : filters) {
        if (!f.enabled) continue;
        gl->glBindFramebuffer(GL_FRAMEBUFFER, fbo[dst]);
        gl->glViewport(0, 0, w, h);
        gl->glDisable(GL_BLEND);
        gl->glActiveTexture(GL_TEXTURE0);
        gl->glBindTexture(GL_TEXTURE_2D, cur);
        prog.setUniformValue("uTex", 0);
        prog.setUniformValue("uType", filterTypeIndex(f.type));
        float p[4]; filterParamsVec4(f, p);
        prog.setUniformValue("uP", QVector4D(p[0], p[1], p[2], p[3]));
        prog.setUniformValue("uTexel", QVector2D(1.0f / w, 1.0f / h));
        QMatrix4x4 ndc;
        ndc.setRow(0, QVector4D(2.0f / w, 0, 0, -1));
        ndc.setRow(1, QVector4D(0, -2.0f / h, 0, 1));
        // quad in pixel coords, uv flipped so FBO texture matches source orientation
        prog.setUniformValue("uMat", ndc);
        quad.draw(0, 0, w, h);
        GLenum err = gl->glGetError();
        if (err) fprintf(stderr, "filter GL error %u fboStatus %u\n", err,
                         gl->glCheckFramebufferStatus(GL_FRAMEBUFFER));
        cur = fboTex[dst];
        dst ^= 1;
    }
    prog.release();
    return cur;
}
static void makeFbo(QOpenGLFunctions *gl, int w, int h, GLuint &fbo, GLuint &tex) {
    gl->glGenTextures(1, &tex);
    gl->glBindTexture(GL_TEXTURE_2D, tex);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    gl->glGenFramebuffers(1, &fbo);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

bool benchGpuFilter(const QImage &imgIn, const QVector<Filter> &filters,
                    double *msPerRun, QString *err, int runs) {
    QSurfaceFormat fmt;
    fmt.setVersion(3, 3);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    QOffscreenSurface surf;
    surf.setFormat(fmt);
    surf.create();
    QOpenGLContext ctx;
    ctx.setFormat(fmt);
    if (!ctx.create() || !ctx.makeCurrent(&surf)) {
        if (err) *err = "no GL context";
        return false;
    }
    QOpenGLFunctions *gl = ctx.functions();
    QOpenGLShaderProgram prog;
    if (!prog.addShaderFromSourceCode(QOpenGLShader::Vertex, VERT) ||
        !prog.addShaderFromSourceCode(QOpenGLShader::Fragment, FILTER_FRAG) || !prog.link()) {
        if (err) *err = "shader: " + prog.log();
        return false;
    }
    QImage img = imgIn.convertToFormat(QImage::Format_RGBA8888);
    GLuint tex;
    gl->glGenTextures(1, &tex);
    gl->glBindTexture(GL_TEXTURE_2D, tex);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.width(), img.height(), 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, img.constBits());
    GLuint fbo[2], fboTex[2];
    makeFbo(gl, img.width(), img.height(), fbo[0], fboTex[0]);
    makeFbo(gl, img.width(), img.height(), fbo[1], fboTex[1]);
    GlQuad quad; quad.init(gl);
    gpuFilterChain(gl, prog, quad, tex, img.width(), img.height(), filters, fbo, fboTex);
    gl->glFinish();
    QElapsedTimer t; t.start();
    for (int i = 0; i < runs; i++)
        gpuFilterChain(gl, prog, quad, tex, img.width(), img.height(), filters, fbo, fboTex);
    gl->glFinish();
    *msPerRun = double(t.nsecsElapsed()) / 1e6 / runs;
    return true;
}

// ---------------- GUI ----------------
// Tabs: each tab views one symbol of a shared document session. Symbol tab
// edits update parent tabs live; dirty/undo belong to the document session.
// Per-tab workspace (zoom/pan/tool/brush/colour/markers/variant/clip/folds)
// persists in QSettings keyed by file+symbol, never in the .ppaint.
enum Tool { TMove, TBrush, TEraser, TFill, TPicker };
static QString toolName(Tool t) {
    return QStringList{"move", "brush", "eraser", "fill", "picker"}[t];
}
static Tool toolFromName(const QString &n) {
    int i = QStringList{"move", "brush", "eraser", "fill", "picker"}.indexOf(n);
    return i < 0 ? TMove : Tool(i);
}
struct Session {
    Document doc;
    QString path;
    bool dirty = false;
    QVector<QJsonObject> undoStack, redoStack;
};
struct Tab {
    std::shared_ptr<Session> s;
    QString symbolId;
    Workspace ws;
};
class Canvas;
class LayerList : public QListWidget {
public:
    std::function<void(const QStringList &, int, int)> onDrop; // ids, row, 0 above/1 on/2 below
    explicit LayerList(QWidget *p) : QListWidget(p) {
        setSelectionMode(QAbstractItemView::ExtendedSelection);
        setDragEnabled(true);
        setAcceptDrops(true);
        setDragDropMode(QAbstractItemView::InternalMove);
        setDefaultDropAction(Qt::MoveAction);
    }
protected:
    void dropEvent(QDropEvent *e) override {
        QStringList ids;
        for (auto *item : selectedItems()) ids.append(item->data(Qt::UserRole).toString());
        QListWidgetItem *target = itemAt(e->position().toPoint());
        int targetRow = target ? row(target) : count() - 1;
        int where = 2;
        if (target) {
            QRect r = visualItemRect(target);
            int y = e->position().toPoint().y() - r.top();
            where = y < r.height() / 3 ? 0 : y > 2 * r.height() / 3 ? 2 : 1;
        }
        e->acceptProposedAction();
        if (onDrop && !ids.isEmpty()) onDrop(ids, targetRow, where);
    }
};
class MainWin : public QMainWindow {
public:
    QVector<Tab> tabs;
    int cur = 0;
    QString selected; // node id in current tab
    Tool tool = TMove;
    QColor color = QColor(30, 30, 30);
    double brushSize = 24;
    bool showMarkers = true;
    Canvas *canvas = nullptr;
    QTabWidget *tabWidget = nullptr;
    LayerList *layerList = nullptr;
    QListWidget *filterList = nullptr;
    QComboBox *blendBox = nullptr, *exportBox = nullptr, *filterAddBox = nullptr;
    QComboBox *storageBox = nullptr, *variantBox = nullptr, *clipBox = nullptr;
    QSlider *opacitySlider = nullptr, *brushSlider = nullptr;
    QSlider *paramSliders[3] = {nullptr, nullptr, nullptr};
    QLabel *paramLabels[3] = {nullptr, nullptr, nullptr};
    QCheckBox *markerCheck = nullptr;
    QPushButton *colorBtn = nullptr;
    QVector<QPushButton *> toolBtns;
    QTimer *wsTimer = nullptr;
    GuiOptions opts;
    bool firstFrameDone = false;
    bool switching = false;
    struct Row { QString id, parentId, type; int depth = 0; };
    QVector<Row> rows;
    explicit MainWin(const GuiOptions &o) : opts(o) {
        wsTimer = new QTimer(this);
        wsTimer->setSingleShot(true);
        wsTimer->setInterval(400);
        connect(wsTimer, &QTimer::timeout, this, [this]() { saveWs(tab()); });
    }
    Tab &tab() { return tabs[cur]; }
    Session &session() { return *tab().s; }
    Document &doc() { return session().doc; }
    Symbol *viewSym() {
        Symbol *s = doc().symbol(tab().symbolId);
        if (!s) { tab().symbolId = doc().rootId; s = doc().root(); }
        return s;
    }
    int viewW() { Symbol *s = viewSym(); return s ? s->w : doc().w; }
    int viewH() { Symbol *s = viewSym(); return s ? s->h : doc().h; }
    Node *selectedNode() {
        Symbol *s = viewSym();
        return s && !selected.isEmpty() ? findNode(*s, selected) : nullptr;
    }
    QTransform selectedParentXf() {
        QTransform xf;
        auto path = findNodePath(*viewSym(), selected);
        for (int i = 0; i + 1 < path.size(); i++) xf = xf * path[i]->transform();
        return xf;
    }
    void snapshot() {
        session().undoStack.append(doc().manifest());
        if (session().undoStack.size() > 100) session().undoStack.removeFirst();
        session().redoStack.clear();
        touch();
    }
    void touch() {
        session().dirty = true;
        refreshTabLabels();
    }
    void restore(const QJsonObject &m) {
        TileStore keep = doc().tiles;
        BlobStore keepBlobs = doc().blobs;
        auto keepSrc = doc().sourceCache;
        QString path = doc().filePath;
        QString err;
        Document nd;
        if (Document::fromManifest(m, nd, &err)) {
            nd.tiles = keep;
            nd.blobs = keepBlobs;
            nd.sourceCache = keepSrc;
            nd.filePath = path;
            doc() = nd;
        }
        touch();
    }
    QString tabTitle(const Tab &t) {
        QString base = t.s->path.isEmpty() ? t.s->doc.name
                                           : QFileInfo(t.s->path).completeBaseName();
        if (t.symbolId != t.s->doc.rootId) {
            const Symbol *s = t.s->doc.symbol(t.symbolId);
            base += " / " + (s ? s->name : t.symbolId);
        }
        return (t.s->dirty ? "● " : "") + base;
    }
    void refreshTabLabels() {
        if (!tabWidget) return;
        for (int i = 0; i < tabs.size() && i < tabWidget->count(); i++)
            tabWidget->setTabText(i, tabTitle(tabs[i]));
        setWindowTitle("photon-paint — " + tabTitle(tab()));
    }
    void syncWsFromUi();
    void applyWsToUi();
    void saveWs(Tab &t) {
        if (t.s->path.isEmpty()) return; // unsaved: workspace lives in the tab only
        saveWorkspace(workspaceKey(t.s->path, t.symbolId), t.ws);
    }
    void wsChanged() { syncWsFromUi(); wsTimer->start(); }
    void refreshAll();
    void refreshLayers();
    void refreshFilters();
    void refreshCombos();
    void setStatus(const QString &s) { statusBar()->showMessage(s); }
    int addTab(std::shared_ptr<Session> s, const QString &symbolId, bool focus = true);
    void openSymbolTab(const QString &symbolId);
    void openFileTab(const QString &path);
    void newKitbashTab(const QStringList &files);
    void newUntitledTab();
    bool closeTab(int index);
    bool promptSaveSession(Session &s);
    bool saveSession(Session &s, bool alwaysDialog);
    void switchTab(int index, bool syncCurrent = true);
    void groupSelected();
    void ungroupSelected();
    void dropLayers(const QStringList &ids, int row, int where);
protected:
    void closeEvent(QCloseEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    bool eventFilter(QObject *obj, QEvent *e) override;
};

class Canvas : public QOpenGLWidget, protected QOpenGLFunctions {
public:
    MainWin *win;
    double zoom = 1;
    QPointF pan{40, 40};
    QVector<DrawItem> items;
    QVector<PlacedMarker> markers;
    QHash<qint64, GLuint> texCache;
    GLuint fboCache[2] = {0, 0}, fboTexCache[2] = {0, 0};
    QSize fboSize;
    QOpenGLShaderProgram plain, filterProg;
    GlQuad quad;
    bool glReady = false;
    QPointF lastPos, dragStart;
    bool dragging = false, panning = false, painting = false;
    double startX = 0, startY = 0, startScale = 1, startRot = 0;
    QTransform dragParentXf;
    explicit Canvas(MainWin *w) : win(w) {
        setAcceptDrops(true);
        setMouseTracking(true);
        setMinimumSize(480, 360);
        setFocusPolicy(Qt::StrongFocus);
    }
    int frameForView() {
        Symbol *s = win->viewSym();
        if (!s || win->tab().ws.clipName.isEmpty()) return -1;
        for (auto &c : s->clips) {
            if (c.name != win->tab().ws.clipName) continue;
            int len = qMax(1, c.end - c.start + 1), f = win->tab().ws.clipFrame;
            if (c.mode == "once") f = qBound(0, f, len - 1);
            else if (c.mode == "pingpong" && len > 1) {
                int period = 2 * len - 2;
                f = ((f % period) + period) % period;
                if (f >= len) f = period - f;
            } else f = ((f % len) + len) % len;
            return c.start + f;
        }
        return -1;
    }
    void refreshItems() {
        items.clear(); markers.clear();
        if (Symbol *s = win->viewSym())
            collectItems(win->doc(), *s, QTransform(), 1.0, win->tab().ws.variantChoices,
                         frameForView(), 0, items, &markers);
        update();
    }
    void updateItemFilters(const QString &name, const QVector<Filter> &fs) {
        for (auto &it : items) if (it.name == name) it.filters = fs;
        update();
    }
    QPointF toCanvas(QPointF p) const { return (p - pan) / zoom; }
    void fit() {
        if (!win->viewSym() || width() < 50) return;
        zoom = qMin(double(width() - 32) / win->viewW(), double(height() - 32) / win->viewH());
        if (zoom <= 0) zoom = 1;
        pan = {(width() - win->viewW() * zoom) / 2, (height() - win->viewH() * zoom) / 2};
        win->tab().ws.fitted = true;
        win->wsChanged();
        update();
    }
protected:
    void initializeGL() override {
        initializeOpenGLFunctions();
        plain.addShaderFromSourceCode(QOpenGLShader::Vertex, VERT);
        plain.addShaderFromSourceCode(QOpenGLShader::Fragment, PLAIN_FRAG);
        if (!plain.link()) fprintf(stderr, "plain shader: %s\n", qPrintable(plain.log()));
        filterProg.addShaderFromSourceCode(QOpenGLShader::Vertex, VERT);
        filterProg.addShaderFromSourceCode(QOpenGLShader::Fragment, FILTER_FRAG);
        if (!filterProg.link()) fprintf(stderr, "filter shader: %s\n", qPrintable(filterProg.log()));
        quad.init(this);
        glReady = true;
    }
    GLuint textureFor(const QImage &imgIn) {
        qint64 key = imgIn.cacheKey();
        auto it = texCache.find(key);
        if (it != texCache.end()) return it.value();
        if (texCache.size() > 200) {
            for (auto t : texCache) glDeleteTextures(1, &t);
            texCache.clear();
        }
        QImage img = imgIn.convertToFormat(QImage::Format_RGBA8888);
        GLuint tex;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.width(), img.height(), 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, img.constBits());
        texCache[key] = tex;
        return tex;
    }
    void paintGL() override {
        QElapsedTimer timer; timer.start();
        glViewport(0, 0, width() * devicePixelRatio(), height() * devicePixelRatio());
        glClearColor(0.12f, 0.12f, 0.13f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        QTransform view;
        view.translate(pan.x(), pan.y());
        view.scale(zoom, zoom);
        QTransform toNdc;
        toNdc.translate(-1, 1);
        toNdc.scale(2.0 / width(), -2.0 / height());
        plain.bind();
        plain.setUniformValue("uChecker", 1);
        plain.setUniformValue("uOpacity", 1.0f);
        plain.setUniformValue("uMat", matFromTransform(toNdc) * matFromTransform(view));
        glDisable(GL_BLEND);
        quad.draw(0, 0, win->viewW(), win->viewH());
        plain.setUniformValue("uChecker", 0);
        glEnable(GL_BLEND);
        for (auto &it : items) {
            GLuint tex = textureFor(it.img);
            bool hasFilters = false;
            for (auto &f : it.filters) if (f.enabled) hasFilters = true;
            if (hasFilters) {
                if (fboSize != it.img.size()) {
                    if (fboCache[0]) { glDeleteFramebuffers(2, fboCache); glDeleteTextures(2, fboTexCache); }
                    makeFbo(this, it.img.width(), it.img.height(), fboCache[0], fboTexCache[0]);
                    makeFbo(this, it.img.width(), it.img.height(), fboCache[1], fboTexCache[1]);
                    fboSize = it.img.size();
                }
                tex = gpuFilterChain(this, filterProg, quad, tex, it.img.width(), it.img.height(),
                                     it.filters, fboCache, fboTexCache);
                glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
                glViewport(0, 0, width() * devicePixelRatio(), height() * devicePixelRatio());
                plain.bind();
                plain.setUniformValue("uChecker", 0);
                QTransform flip(1, 0, 0, -1, 0, it.img.height());
                plain.setUniformValue("uMat", matFromTransform(toNdc) * matFromTransform(view) * matFromTransform(it.xf) * matFromTransform(flip));
            } else {
                plain.setUniformValue("uMat", matFromTransform(toNdc) * matFromTransform(view) * matFromTransform(it.xf));
            }
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, tex);
            plain.setUniformValue("uTex", 0);
            plain.setUniformValue("uOpacity", float(it.opacity));
            glEnable(GL_BLEND);
            setBlend(it.blend);
            quad.draw(0, 0, it.img.width(), it.img.height());
        }
        plain.release();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (win->showMarkers) {
            p.setPen(QPen(QColor(255, 200, 40), 1.5));
            for (auto &pm : markers) {
                QPointF c = pan + pm.xf.map(QPointF(pm.marker.x, pm.marker.y)) * zoom;
                if (pm.marker.type == "box") {
                    QPointF br = pan + pm.xf.map(QPointF(pm.marker.x + pm.marker.w,
                                                         pm.marker.y + pm.marker.h)) * zoom;
                    p.drawRect(QRectF(c, br));
                } else {
                    p.drawEllipse(c, 5, 5);
                    p.drawLine(c + QPointF(-9, 0), c + QPointF(9, 0));
                    p.drawLine(c + QPointF(0, -9), c + QPointF(0, 9));
                }
                p.drawText(c + QPointF(8, -8), pm.marker.name);
            }
        }
        if (Node *n = win->selectedNode()) {
            QSize sz;
            if (n->type == "raster") sz = {n->contentW, n->contentH};
            else if (n->type == "instance" || n->type == "stamp") {
                if (Symbol *t = win->doc().symbol(n->symbolId)) sz = {t->w, t->h};
            }
            if (sz.width() > 0) {
                QTransform xf = view * win->selectedParentXf() * n->transform();
                QPolygonF poly = xf.map(QPolygonF(QRectF(0, 0, sz.width(), sz.height())));
                p.setPen(QPen(QColor(80, 200, 255), 1.5, Qt::DashLine));
                p.setBrush(Qt::NoBrush);
                p.drawPolygon(poly);
            }
        }
        p.end();
        if (!win->firstFrameDone) {
            win->firstFrameDone = true;
            if (win->opts.benchBoot) {
                printf("%.1f\n", double(QDateTime::currentMSecsSinceEpoch() - win->opts.startMs));
                fflush(stdout);
                QTimer::singleShot(0, qApp, &QApplication::quit);
            }
        }
        win->setStatus(QString("%1x%2  %3%  %4ms")
                           .arg(win->viewW()).arg(win->viewH())
                           .arg(int(zoom * 100))
                           .arg(timer.nsecsElapsed() / 1e6, 0, 'f', 1));
    }
    void setBlend(const QString &b) {
        if (b == "add") glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        else if (b == "multiply") glBlendFunc(GL_DST_COLOR, GL_ZERO);
        else if (b == "screen") glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_COLOR);
        else glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
    void wheelEvent(QWheelEvent *e) override {
        double f = e->angleDelta().y() > 0 ? 1.12 : 1 / 1.12;
        QPointF c = toCanvas(e->position());
        zoom = qBound(0.02, zoom * f, 32.0);
        pan = e->position() - c * zoom;
        win->tab().ws.fitted = true;
        win->wsChanged();
        update();
    }
    Node *pickDeep(QVector<Node> &nodes, const QTransform &parentXf, QPointF pos,
                   QTransform &outParentXf) {
        for (int i = nodes.size() - 1; i >= 0; i--) {
            Node &n = nodes[i];
            if (!n.visible) continue;
            QTransform xf = parentXf * n.transform();
            if (n.type == "group") {
                if (Node *hit = pickDeep(n.children, xf, pos, outParentXf)) return hit;
                continue;
            }
            bool ok = false;
            QPointF local = xf.inverted(&ok).map(pos);
            if (!ok || local.x() < 0 || local.y() < 0) continue;
            bool hit = false;
            if (n.type == "raster") hit = local.x() < n.contentW && local.y() < n.contentH;
            else if (n.type == "instance" || n.type == "stamp") {
                Symbol *t = win->doc().symbol(n.symbolId);
                hit = t && local.x() < t->w && local.y() < t->h;
            }
            if (hit) { outParentXf = parentXf; return &n; }
        }
        return nullptr;
    }
    Node *pickNode(QPointF canvasPos, QTransform *parentXf = nullptr) {
        Symbol *s = win->viewSym();
        if (!s) return nullptr;
        QTransform pxf;
        Node *n = pickDeep(s->nodes, QTransform(), canvasPos, pxf);
        if (parentXf) *parentXf = pxf;
        return n;
    }
    void selectNode(Node *n) {
        if (!n) return;
        win->selected = n->id;
        win->wsChanged();
        win->refreshLayers();
        win->refreshFilters();
        win->refreshCombos();
        update();
    }
    void mouseDoubleClickEvent(QMouseEvent *e) override {
        Node *n = pickNode(toCanvas(e->position()));
        if (!n) return;
        selectNode(n);
        if ((n->type == "instance" || n->type == "stamp") && !n->symbolId.isEmpty())
            win->openSymbolTab(n->symbolId);
    }
    void mousePressEvent(QMouseEvent *e) override {
        lastPos = e->position();
        dragStart = e->position();
        QPointF c = toCanvas(e->position());
        if (e->button() == Qt::MiddleButton) { panning = true; return; }
        if (e->button() != Qt::LeftButton) return;
        if (win->tool == TPicker) {
            QImage img = renderSymbolCpu(win->doc(), *win->viewSym());
            QPoint pt = c.toPoint();
            if (img.rect().contains(pt)) { win->color = img.pixelColor(pt); win->wsChanged(); }
            return;
        }
        if (win->tool == TBrush || win->tool == TEraser) {
            Node *n = win->selectedNode();
            if (!n || n->type != "raster") {
                if (Node *picked = pickNode(c)) { selectNode(picked); n = picked; }
            }
            if (n && n->type == "raster") {
                win->snapshot();
                painting = true;
                paintAt(c);
            }
            return;
        }
        if (win->tool == TFill) {
            Node *n = win->selectedNode();
            if (n && n->type == "raster") { win->snapshot(); floodFill(n, c); }
            return;
        }
        QTransform pxf;
        if (Node *picked = pickNode(c, &pxf)) {
            selectNode(picked);
            dragParentXf = pxf;
        } else {
            dragParentXf = win->selectedParentXf();
        }
        if (Node *n = win->selectedNode()) {
            win->snapshot();
            dragging = true;
            startX = n->x; startY = n->y;
            startScale = n->scaleX; startRot = n->rotation;
        }
    }
    QPointF toNodeLocal(Node *n, QPointF canvasPos, bool *ok) {
        QTransform xf = win->selectedParentXf() * n->transform();
        return xf.inverted(ok).map(canvasPos);
    }
    void paintAt(QPointF canvasPos) {
        Node *n = win->selectedNode();
        if (!n) return;
        bool ok = false;
        QPointF local = toNodeLocal(n, canvasPos, &ok);
        if (!ok) return;
        double r = win->brushSize / 2 / qMax(0.01, qAbs(n->scaleX));
        paintStamp(win->doc(), *n, local, r, win->color, win->tool == TEraser);
        refreshItems();
    }
    void floodFill(Node *n, QPointF canvasPos) {
        bool ok = false;
        QPointF local = toNodeLocal(n, canvasPos, &ok);
        if (ok && floodFillLayer(win->doc(), *n, local, win->color))
            refreshItems();
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        QPointF delta = e->position() - lastPos;
        lastPos = e->position();
        if (panning) {
            pan += delta;
            win->tab().ws.fitted = true;
            win->wsChanged();
            update();
            return;
        }
        if (painting) { paintAt(toCanvas(e->position())); return; }
        if (dragging) {
            Node *n = win->selectedNode();
            if (!n) return;
            QPointF total = (e->position() - dragStart) / zoom;
            bool ok = false;
            QTransform inv = dragParentXf.inverted(&ok);
            QPointF local = ok ? inv.map(total) - inv.map(QPointF(0, 0)) : total;
            if (e->modifiers() & Qt::AltModifier) {
                n->rotation = startRot + total.x() * 0.5;
            } else if (e->modifiers() & Qt::ShiftModifier) {
                double s = qMax(0.02, startScale * (1 + total.x() / 200.0));
                n->scaleX = n->scaleY = s;
            } else {
                n->x = startX + local.x();
                n->y = startY + local.y();
            }
            refreshItems();
        }
    }
    void mouseReleaseEvent(QMouseEvent *) override {
        dragging = panning = painting = false;
    }
    void dragEnterEvent(QDragEnterEvent *e) override {
        if (e->mimeData()->hasUrls()) e->acceptProposedAction();
    }
    void dropEvent(QDropEvent *e) override {
        QStringList docs, imgs;
        for (auto &url : e->mimeData()->urls()) {
            QString path = url.toLocalFile();
            (path.endsWith(".ppaint") ? docs : imgs).append(path);
        }
        for (auto &d : docs) win->openFileTab(d);
        if (!imgs.isEmpty()) {
            win->snapshot();
            Symbol *sym = win->viewSym();
            Node *sel = win->selectedNode();
            QString groupId = sel && sel->type == "group" ? sel->id : QString();
            for (auto &path : imgs) {
                QString err;
                Node n = importImageAsLayer(win->doc(), path, false, &err,
                                            win->viewW(), win->viewH());
                if (!err.isEmpty()) continue;
                sym = win->viewSym();
                if (!groupId.isEmpty()) {
                    if (Node *g = findNode(*sym, groupId)) g->children.append(n);
                    else sym->nodes.append(n);
                } else sym->nodes.append(n);
                win->selected = n.id;
            }
            win->refreshAll();
        }
    }
};

void MainWin::syncWsFromUi() {
    Workspace &ws = tab().ws;
    ws.selectedId = selected;
    ws.tool = toolName(tool);
    ws.brushSize = brushSize;
    ws.color = color.name(QColor::HexArgb);
    ws.markers = showMarkers;
    if (canvas) { ws.zoom = canvas->zoom; ws.panX = canvas->pan.x(); ws.panY = canvas->pan.y(); }
}
void MainWin::applyWsToUi() {
    Workspace &ws = tab().ws;
    selected = ws.selectedId;
    if (!selected.isEmpty() && !findNode(*viewSym(), selected)) selected.clear();
    if (selected.isEmpty() && !viewSym()->nodes.isEmpty())
        selected = viewSym()->nodes.last().id;
    tool = toolFromName(ws.tool);
    brushSize = ws.brushSize;
    color = QColor(ws.color);
    if (!color.isValid()) color = QColor(30, 30, 30);
    showMarkers = ws.markers;
    if (canvas) {
        canvas->zoom = ws.zoom > 0 ? ws.zoom : 1;
        canvas->pan = {ws.panX, ws.panY};
    }
    for (auto *b : toolBtns) b->setChecked(b->property("tool").toInt() == tool);
    if (brushSlider) { brushSlider->blockSignals(true); brushSlider->setValue(int(brushSize)); brushSlider->blockSignals(false); }
    if (markerCheck) { markerCheck->blockSignals(true); markerCheck->setChecked(showMarkers); markerCheck->blockSignals(false); }
    if (colorBtn)
        colorBtn->setStyleSheet(QString("background:%1;color:%2")
                                    .arg(color.name(), color.lightness() < 128 ? "#fff" : "#000"));
}
int MainWin::addTab(std::shared_ptr<Session> s, const QString &symbolId, bool focus) {
    for (int i = 0; i < tabs.size(); i++)
        if (tabs[i].s == s && tabs[i].symbolId == symbolId) {
            if (focus) switchTab(i);
            return i;
        }
    Tab t;
    t.s = s;
    t.symbolId = symbolId.isEmpty() ? s->doc.rootId : symbolId;
    if (!s->path.isEmpty())
        loadWorkspace(workspaceKey(s->path, t.symbolId), t.ws);
    tabs.append(t);
    int index = tabs.size() - 1;
    if (tabWidget) {
        switching = true;
        tabWidget->addTab(new QWidget(this), tabTitle(tabs[index]));
        switching = false;
    }
    if (focus) switchTab(index);
    return index;
}
void MainWin::switchTab(int index, bool syncCurrent) {
    if (index < 0 || index >= tabs.size()) return;
    if (syncCurrent && !tabs.isEmpty() && cur != index) { syncWsFromUi(); saveWs(tab()); }
    cur = index;
    if (tabWidget && tabWidget->currentIndex() != index) {
        switching = true;
        tabWidget->setCurrentIndex(index);
        switching = false;
    }
    applyWsToUi();
    refreshAll();
    if (canvas && !tab().ws.fitted)
        QTimer::singleShot(0, this, [this]() { if (!tab().ws.fitted) canvas->fit(); });
}
void MainWin::openSymbolTab(const QString &symbolId) {
    if (!doc().symbol(symbolId)) return;
    addTab(tab().s, symbolId, true);
}
void MainWin::openFileTab(const QString &path) {
    QString abs = QFileInfo(path).absoluteFilePath();
    for (int i = 0; i < tabs.size(); i++)
        if (tabs[i].s->path == abs && tabs[i].symbolId == tabs[i].s->doc.rootId) {
            switchTab(i);
            return;
        }
    auto s = std::make_shared<Session>();
    QString err;
    if (!loadDocument(abs, s->doc, &err)) {
        QMessageBox::warning(this, "photon-paint", err);
        return;
    }
    s->path = abs;
    addTab(s, s->doc.rootId, true);
}
void MainWin::newKitbashTab(const QStringList &files) {
    int w = 0, h = 0;
    for (auto &f : files) {
        QImage img = loadImageFile(f);
        w = qMax(w, img.width()); h = qMax(h, img.height());
    }
    auto s = std::make_shared<Session>();
    s->doc = makeDocument("kitbash", qBound(64, w, 4096), qBound(64, h, 4096));
    for (auto &f : files) {
        QString e;
        Node n = importImageAsLayer(s->doc, f, false, &e);
        if (e.isEmpty()) s->doc.root()->nodes.append(n);
    }
    s->dirty = true;
    int i = addTab(s, s->doc.rootId, true);
    if (!s->doc.root()->nodes.isEmpty()) {
        selected = s->doc.root()->nodes.last().id;
        tabs[i].ws.selectedId = selected;
        refreshAll();
    }
}
void MainWin::newUntitledTab() {
    auto s = std::make_shared<Session>();
    s->doc = makeDocument("untitled", 1920, 1080);
    addTab(s, s->doc.rootId, true);
}
bool MainWin::saveSession(Session &s, bool alwaysDialog) {
    QString path = s.path;
    if (alwaysDialog || path.isEmpty())
        path = QFileDialog::getSaveFileName(this, "Save", path, "photon-paint (*.ppaint)");
    if (path.isEmpty()) return false;
    if (!path.endsWith(".ppaint")) path += ".ppaint";
    path = QFileInfo(path).absoluteFilePath();
    QString e; qint64 written = 0;
    if (!saveDocument(s.doc, path, false, &e, &written)) {
        QMessageBox::warning(this, "photon-paint", e);
        return false;
    }
    s.path = path;
    s.dirty = false;
    for (auto &t : tabs) if (t.s.get() == &s) saveWs(t);
    refreshTabLabels();
    setStatus(QString("saved +%1 KB").arg(written / 1024));
    return true;
}
bool MainWin::promptSaveSession(Session &s) {
    if (!s.dirty) return true;
    auto btn = QMessageBox::question(
        this, "photon-paint",
        QString("Save %1?").arg(s.path.isEmpty() ? s.doc.name : QFileInfo(s.path).fileName()),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
    if (btn == QMessageBox::Cancel) return false;
    if (btn == QMessageBox::Save) return saveSession(s, false);
    return true;
}
bool MainWin::closeTab(int index) {
    if (index < 0 || index >= tabs.size()) return false;
    auto s = tabs[index].s;
    int sessionTabs = 0;
    for (auto &t : tabs) if (t.s == s) sessionTabs++;
    if (sessionTabs == 1 && !promptSaveSession(*s)) return false;
    syncWsFromUi();
    saveWs(tabs[index]);
    tabs.remove(index);
    if (tabWidget) {
        switching = true;
        tabWidget->removeTab(index);
        switching = false;
    }
    if (tabs.isEmpty()) { newUntitledTab(); return true; }
    cur = qBound(0, cur > index ? cur - 1 : cur, int(tabs.size()) - 1);
    switchTab(cur, false); // UI state belonged to the closed tab
    return true;
}
void MainWin::closeEvent(QCloseEvent *e) {
    syncWsFromUi();
    QSet<Session *> seen;
    for (auto &t : tabs) {
        saveWs(t);
        if (seen.contains(t.s.get())) continue;
        seen.insert(t.s.get());
        if (!promptSaveSession(*t.s)) { e->ignore(); return; }
    }
    QStringList entries;
    int currentEntry = 0;
    for (int i = 0; i < tabs.size(); i++) {
        if (tabs[i].s->path.isEmpty()) continue;
        if (i == cur) currentEntry = entries.size();
        entries.append(tabs[i].s->path + "\t" + tabs[i].symbolId);
    }
    saveSessionTabs(entries, currentEntry);
    e->accept();
}
bool MainWin::eventFilter(QObject *obj, QEvent *e) {
    if (tabWidget && obj == tabWidget->tabBar()) {
        if (e->type() == QEvent::MouseButtonPress) {
            auto *me = static_cast<QMouseEvent *>(e);
            if (me->button() == Qt::MiddleButton) {
                int i = tabWidget->tabBar()->tabAt(me->pos());
                if (i >= 0) { closeTab(i); return true; }
            }
        } else if (e->type() == QEvent::DragEnter) {
            auto *de = static_cast<QDragEnterEvent *>(e);
            if (de->mimeData()->hasUrls()) { de->acceptProposedAction(); return true; }
        } else if (e->type() == QEvent::Drop) {
            auto *de = static_cast<QDropEvent *>(e);
            QStringList imgs;
            for (auto &url : de->mimeData()->urls()) {
                QString path = url.toLocalFile();
                if (path.endsWith(".ppaint")) openFileTab(path);
                else imgs.append(path);
            }
            if (!imgs.isEmpty()) newKitbashTab(imgs);
            de->acceptProposedAction();
            return true;
        }
    }
    return QMainWindow::eventFilter(obj, e);
}
void MainWin::keyPressEvent(QKeyEvent *e) {
    if (e->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) {
        QMainWindow::keyPressEvent(e);
        return;
    }
    auto setTool = [&](Tool t) {
        tool = t;
        for (auto *b : toolBtns) b->setChecked(b->property("tool").toInt() == tool);
        wsChanged();
    };
    switch (e->key()) {
    case Qt::Key_V: setTool(TMove); break;
    case Qt::Key_B: setTool(TBrush); break;
    case Qt::Key_E: setTool(TEraser); break;
    case Qt::Key_G: setTool(TFill); break;
    case Qt::Key_I: setTool(TPicker); break;
    case Qt::Key_F: canvas->fit(); break;
    case Qt::Key_Comma:
    case Qt::Key_Period:
        tab().ws.clipFrame += e->key() == Qt::Key_Period ? 1 : -1;
        wsChanged();
        canvas->refreshItems();
        break;
    default: QMainWindow::keyPressEvent(e);
    }
}
void MainWin::groupSelected() {
    QStringList ids;
    for (auto *item : layerList->selectedItems()) ids.append(item->data(Qt::UserRole).toString());
    if (ids.isEmpty() && !selected.isEmpty()) ids.append(selected);
    bool wasDirty = session().dirty;
    snapshot();
    QString err, gid;
    if (!groupNodes(*viewSym(), ids, "", &err, &gid)) {
        session().undoStack.removeLast();
        session().dirty = wasDirty;
        refreshTabLabels();
        setStatus(err);
        return;
    }
    selected = gid;
    wsChanged();
    refreshAll();
}
void MainWin::ungroupSelected() {
    Node *n = selectedNode();
    if (!n || n->type != "group") { setStatus("select a group"); return; }
    bool wasDirty = session().dirty;
    snapshot();
    QString err;
    if (!ungroupNode(*viewSym(), n->id, &err)) {
        session().undoStack.removeLast();
        session().dirty = wasDirty;
        refreshTabLabels();
        setStatus(err);
        return;
    }
    if (!viewSym()->nodes.isEmpty()) selected = viewSym()->nodes.last().id;
    wsChanged();
    refreshAll();
}
void MainWin::dropLayers(const QStringList &ids, int row, int where) {
    if (row < 0 || row >= rows.size()) return;
    Row target = rows[row];
    Symbol *sym = viewSym();
    QString parentId;
    int modelIndex = 0;
    if (where == 1 && target.type == "group") {
        parentId = target.id;
        Node *g = findNode(*sym, target.id);
        modelIndex = g ? int(g->children.size()) : 0;
    } else {
        parentId = target.parentId;
        QVector<Node> *list = parentId.isEmpty() ? &sym->nodes
                                                 : &findNode(*sym, parentId)->children;
        int at = -1;
        for (int i = 0; i < list->size(); i++) if ((*list)[i].id == target.id) at = i;
        if (at < 0) return;
        modelIndex = where == 0 ? at + 1 : at; // panel above = model after
    }
    // order dragged by current model position (ascending = panel bottom-up)
    QStringList ordered = ids;
    std::sort(ordered.begin(), ordered.end(), [&](const QString &a, const QString &b) {
        auto pos = [&](const QString &id) {
            QVector<Node> *list = parentList(*sym, id);
            if (!list) return 0;
            for (int i = 0; i < list->size(); i++) if ((*list)[i].id == id) return i;
            return 0;
        };
        return pos(a) < pos(b);
    });
    snapshot();
    QString err;
    int inserted = 0;
    for (auto &id : ordered) {
        if (!moveNode(*sym, id, parentId, modelIndex + inserted, &err)) {
            setStatus(err);
            restore(session().undoStack.takeLast());
            refreshAll();
            return;
        }
        inserted++;
        sym = viewSym();
    }
    touch();
    refreshAll();
}
void MainWin::refreshAll() {
    refreshLayers();
    refreshFilters();
    refreshCombos();
    refreshTabLabels();
    if (canvas) canvas->refreshItems();
}
void MainWin::refreshLayers() {
    if (!layerList) return;
    layerList->blockSignals(true);
    layerList->clear();
    rows.clear();
    Symbol *sym = viewSym();
    QSet<QString> folded(tab().ws.folded.begin(), tab().ws.folded.end());
    std::function<void(const QVector<Node> &, int, const QString &)> walk =
        [&](const QVector<Node> &nodes, int depth, const QString &parentId) {
            for (int i = nodes.size() - 1; i >= 0; i--) {
                const Node &n = nodes[i];
                rows.append({n.id, parentId, n.type, depth});
                QString indent(depth * 2, ' ');
                QString fold = n.type == "group" ? (folded.contains(n.id) ? "▸" : "▾") : " ";
                QString kind;
                if (n.type == "raster") {
                    QString k = storageKind(doc(), n);
                    kind = k == "source" ? " [src]"
                           : k == "source+delta" ? " [src+Δ]"
                           : k == "linked" || k == "linked+delta" ? " [link]"
                           : k == "missing" ? " [missing!]"
                           : k == "islands" ? " [isl]" : "";
                }
                QString label = QString("%1%2 %3 %4%5")
                                    .arg(indent, fold, n.visible ? "◉" : "○", n.name,
                                         n.type == "raster" ? kind : " [" + n.type + "]");
                auto *item = new QListWidgetItem(label, layerList);
                item->setData(Qt::UserRole, n.id);
                item->setData(Qt::UserRole + 1, int(rows.size()) - 1);
                if (n.id == selected) layerList->setCurrentItem(item);
                if (n.type == "group" && !folded.contains(n.id))
                    walk(n.children, depth + 1, n.id);
            }
        };
    if (sym) walk(sym->nodes, 0, "");
    layerList->blockSignals(false);
    if (Node *n = selectedNode()) {
        blendBox->blockSignals(true); blendBox->setCurrentText(n->blend); blendBox->blockSignals(false);
        exportBox->blockSignals(true); exportBox->setCurrentText(n->exportMode); exportBox->blockSignals(false);
        storageBox->blockSignals(true);
        int si = storageBox->findData(n->storage);
        if (si >= 0) storageBox->setCurrentIndex(si);
        storageBox->setToolTip("Tile storage: " + effectiveStorage(doc(), *n) +
                               (effectiveStorage(doc(), *n) == "lossless" ? "" : " (lossy)"));
        storageBox->blockSignals(false);
        storageBox->setEnabled(n->type == "raster");
        opacitySlider->blockSignals(true);
        opacitySlider->setValue(int(n->opacity * 100));
        opacitySlider->blockSignals(false);
    }
}
void MainWin::refreshCombos() {
    if (!variantBox || !clipBox) return;
    Symbol *sym = viewSym();
    variantBox->blockSignals(true);
    variantBox->clear();
    variantBox->addItem("variant: default", "");
    if (sym)
        for (auto &g : sym->variantGroups)
            for (auto &opt : g.options)
                variantBox->addItem(g.name + "=" + opt, g.name + "=" + opt);
    for (auto it = tab().ws.variantChoices.begin(); it != tab().ws.variantChoices.end(); ++it) {
        int vi = variantBox->findData(it.key() + "=" + it.value());
        if (vi >= 0) { variantBox->setCurrentIndex(vi); break; }
    }
    variantBox->setVisible(variantBox->count() > 1);
    variantBox->blockSignals(false);
    clipBox->blockSignals(true);
    clipBox->clear();
    clipBox->addItem("clip: none", "");
    if (sym) for (auto &c : sym->clips) clipBox->addItem("clip: " + c.name, c.name);
    int ci = clipBox->findData(tab().ws.clipName);
    if (ci >= 0) clipBox->setCurrentIndex(ci);
    clipBox->setVisible(clipBox->count() > 1);
    clipBox->blockSignals(false);
}
void MainWin::refreshFilters() {
    if (!filterList) return;
    filterList->blockSignals(true);
    filterList->clear();
    if (Node *n = selectedNode()) {
        for (auto &f : n->filters)
            new QListWidgetItem(QString("%1 %2").arg(f.enabled ? "◉" : "○", f.type), filterList);
        if (filterList->count()) filterList->setCurrentRow(0);
    }
    filterList->blockSignals(false);
    Node *n = selectedNode();
    int row = filterList->currentRow();
    QVector<ParamSpec> specs;
    if (n && row >= 0 && row < n->filters.size()) specs = filterParamSpecs(n->filters[row].type);
    for (int i = 0; i < 3; i++) {
        bool has = i < specs.size();
        paramLabels[i]->setVisible(has);
        paramSliders[i]->setVisible(has);
        if (has) {
            paramLabels[i]->setText(specs[i].name);
            paramSliders[i]->blockSignals(true);
            paramSliders[i]->setRange(0, 1000);
            double v = n->filters[row].params.value(specs[i].name, specs[i].def);
            paramSliders[i]->setValue(int((v - specs[i].min) / (specs[i].max - specs[i].min) * 1000));
            paramSliders[i]->blockSignals(false);
        }
    }
}

int runGui(const GuiOptions &opts) {
    QSurfaceFormat fmt;
    fmt.setVersion(3, 3);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    QSurfaceFormat::setDefaultFormat(fmt);
    MainWin win(opts);
    win.resize(1280, 800);

    auto *central = new QWidget(&win);
    auto *layout = new QHBoxLayout(central);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto *left = new QWidget(&win);
    auto *lv = new QVBoxLayout(left);
    lv->setContentsMargins(0, 0, 0, 0);
    lv->setSpacing(0);
    win.tabWidget = new QTabWidget(&win);
    win.tabWidget->setTabsClosable(true);
    win.tabWidget->setMovable(true);
    win.tabWidget->setDocumentMode(true);
    win.tabWidget->tabBar()->setAcceptDrops(true);
    win.tabWidget->tabBar()->installEventFilter(&win);
    lv->addWidget(win.tabWidget);
    win.canvas = new Canvas(&win);
    lv->addWidget(win.canvas, 1);
    layout->addWidget(left, 1);
    QObject::connect(win.tabWidget, &QTabWidget::currentChanged, &win, [&win](int i) {
        if (!win.switching && i >= 0) win.switchTab(i);
    });
    QObject::connect(win.tabWidget, &QTabWidget::tabCloseRequested, &win,
                     [&win](int i) { win.closeTab(i); });
    QObject::connect(win.tabWidget->tabBar(), &QTabBar::tabMoved, &win,
                     [&win](int from, int to) {
                         if (from >= 0 && from < win.tabs.size() && to >= 0 && to < win.tabs.size()) {
                             Tab t = win.tabs.takeAt(from);
                             win.tabs.insert(to, t);
                             win.cur = to;
                         }
                     });

    auto *side = new QWidget(&win);
    side->setFixedWidth(260);
    auto *sv = new QVBoxLayout(side);
    sv->setContentsMargins(6, 6, 6, 6);
    sv->setSpacing(4);
    auto *toolRow = new QHBoxLayout();
    struct ToolBtn { QString label; Tool tool; QString tip; };
    for (auto tb : QVector<ToolBtn>{{"Move", TMove, "V drag move, Shift scale, Alt rotate. Double-click instance opens symbol"},
                                    {"Brush", TBrush, "B"}, {"Erase", TEraser, "E"},
                                    {"Fill", TFill, "G"}, {"Pick", TPicker, "I"}}) {
        auto *b = new QPushButton(tb.label, side);
        b->setToolTip(tb.tip);
        b->setCheckable(true);
        b->setProperty("tool", int(tb.tool));
        win.toolBtns.append(b);
        QObject::connect(b, &QPushButton::clicked, &win, [&win, tb]() {
            win.tool = tb.tool;
            for (auto *btn : win.toolBtns) btn->setChecked(btn->property("tool").toInt() == win.tool);
            win.wsChanged();
        });
        toolRow->addWidget(b);
    }
    sv->addLayout(toolRow);
    auto *colorRow = new QHBoxLayout();
    win.colorBtn = new QPushButton("Colour", side);
    QObject::connect(win.colorBtn, &QPushButton::clicked, &win, [&win]() {
        QColor c = QColorDialog::getColor(win.color, &win, "Colour",
                                          QColorDialog::ShowAlphaChannel);
        if (c.isValid()) {
            win.color = c;
            win.colorBtn->setStyleSheet(QString("background:%1;color:%2")
                                            .arg(c.name(), c.lightness() < 128 ? "#fff" : "#000"));
            win.wsChanged();
        }
    });
    colorRow->addWidget(win.colorBtn);
    win.brushSlider = new QSlider(Qt::Horizontal, side);
    win.brushSlider->setRange(1, 256);
    win.brushSlider->setValue(24);
    win.brushSlider->setToolTip("Brush size");
    QObject::connect(win.brushSlider, &QSlider::valueChanged, &win,
                     [&win](int v) { win.brushSize = v; win.wsChanged(); });
    colorRow->addWidget(win.brushSlider);
    sv->addLayout(colorRow);
    win.variantBox = new QComboBox(side);
    win.variantBox->setToolTip("Variant preview (per tab)");
    sv->addWidget(win.variantBox);
    win.clipBox = new QComboBox(side);
    win.clipBox->setToolTip("Clip preview (per tab), ,/. step frame");
    sv->addWidget(win.clipBox);
    QObject::connect(win.variantBox, &QComboBox::currentIndexChanged, &win, [&win](int i) {
        QString v = win.variantBox->itemData(i).toString();
        if (v.contains('=')) {
            auto parts = v.split('=');
            win.tab().ws.variantChoices[parts[0]] = parts[1];
        } else win.tab().ws.variantChoices.clear();
        win.wsChanged();
        win.canvas->refreshItems();
    });
    QObject::connect(win.clipBox, &QComboBox::currentIndexChanged, &win, [&win](int i) {
        win.tab().ws.clipName = win.clipBox->itemData(i).toString();
        win.tab().ws.clipFrame = 0;
        win.wsChanged();
        win.canvas->refreshItems();
    });

    sv->addWidget(new QLabel("Layers", side));
    win.layerList = new LayerList(side);
    win.layerList->setToolTip("Ctrl+G group, drag to reorder, double-click instance opens symbol");
    win.layerList->onDrop = [&win](const QStringList &ids, int row, int where) {
        win.dropLayers(ids, row, where);
    };
    win.layerList->setContextMenuPolicy(Qt::CustomContextMenu);
    sv->addWidget(win.layerList, 1);
    auto *layerBtns = new QHBoxLayout();
    auto addBtn = [&](const QString &label, const QString &tip, auto fn) {
        auto *b = new QPushButton(label, side);
        b->setToolTip(tip);
        QObject::connect(b, &QPushButton::clicked, &win, fn);
        layerBtns->addWidget(b);
        return b;
    };
    auto targetList = [&win]() -> QVector<Node> * {
        Node *sel = win.selectedNode();
        if (sel && sel->type == "group") return &sel->children;
        return &win.viewSym()->nodes;
    };
    addBtn("+", "New layer", [&win, targetList]() {
        win.snapshot();
        Node n; n.id = newId();
        n.name = "layer" + QString::number(win.viewSym()->nodes.size() + 1);
        n.type = "raster"; n.contentW = win.viewW(); n.contentH = win.viewH();
        targetList()->append(n);
        win.selected = n.id;
        win.wsChanged();
        win.refreshAll();
    });
    addBtn("Import", "Kit-bash images as layers", [&win, targetList]() {
        QStringList files = QFileDialog::getOpenFileNames(
            &win, "Import as layers", {},
            "Images (*.png *.jpg *.jpeg *.webp *.bmp *.gif);;All (*)");
        if (files.isEmpty()) return;
        win.snapshot();
        QString groupId;
        if (Node *sel = win.selectedNode(); sel && sel->type == "group") groupId = sel->id;
        for (auto &f : files) {
            QString e;
            Node n = importImageAsLayer(win.doc(), f, false, &e, win.viewW(), win.viewH());
            if (!e.isEmpty()) continue;
            if (!groupId.isEmpty()) findNode(*win.viewSym(), groupId)->children.append(n);
            else win.viewSym()->nodes.append(n);
            win.selected = n.id;
        }
        win.wsChanged();
        win.refreshAll();
    });
    addBtn("Dup", "Duplicate layer/group", [&win]() {
        if (win.selected.isEmpty()) return;
        win.snapshot();
        if (Node *copy = duplicateNode(*win.viewSym(), win.selected)) {
            win.selected = copy->id;
            win.wsChanged();
        }
        win.refreshAll();
    });
    addBtn("Del", "Delete layer/group", [&win]() {
        if (win.selected.isEmpty()) return;
        win.snapshot();
        deleteNode(*win.viewSym(), win.selected);
        win.selected.clear();
        if (!win.viewSym()->nodes.isEmpty()) win.selected = win.viewSym()->nodes.last().id;
        win.wsChanged();
        win.refreshAll();
    });
    addBtn("Flip", "Flip layer", [&win]() {
        if (Node *n = win.selectedNode()) {
            win.snapshot();
            n->flipX = !n->flipX;
            win.refreshAll();
        }
    });
    sv->addLayout(layerBtns);
    auto *groupBtns = new QHBoxLayout();
    auto *groupBtn = new QPushButton("Group", side);
    groupBtn->setToolTip("Group selected layers (Ctrl+G). One level; deeper = symbol");
    QObject::connect(groupBtn, &QPushButton::clicked, &win, [&win]() { win.groupSelected(); });
    groupBtns->addWidget(groupBtn);
    auto *ungroupBtn = new QPushButton("Ungroup", side);
    ungroupBtn->setToolTip("Ungroup (Ctrl+Shift+G)");
    QObject::connect(ungroupBtn, &QPushButton::clicked, &win, [&win]() { win.ungroupSelected(); });
    groupBtns->addWidget(ungroupBtn);
    sv->addLayout(groupBtns);

    auto *form = new QFormLayout();
    win.blendBox = new QComboBox(side);
    win.blendBox->addItems({"normal", "multiply", "screen", "overlay", "add",
                            "darken", "lighten", "difference", "softlight", "hardlight"});
    form->addRow("Blend", win.blendBox);
    win.exportBox = new QComboBox(side);
    win.exportBox->addItems({"inherit", "separate", "flatten", "omit", "data"});
    win.exportBox->setToolTip("Export mode");
    form->addRow("Export", win.exportBox);
    win.storageBox = new QComboBox(side);
    win.storageBox->addItem("inherit", "inherit");
    win.storageBox->addItem("lossless", "lossless");
    win.storageBox->addItem("photo95 lossy", "photo95");
    win.storageBox->addItem("photo90 lossy", "photo90");
    win.storageBox->addItem("quant565", "quant565");
    win.storageBox->addItem("quant555", "quant555");
    win.storageBox->addItem("quant444", "quant444");
    win.storageBox->addItem("chroma2", "chroma2");
    win.storageBox->setToolTip("Tile storage; photo = lossy once, quant/chroma = idempotent grid, no generation loss");
    form->addRow("Storage", win.storageBox);
    win.opacitySlider = new QSlider(Qt::Horizontal, side);
    win.opacitySlider->setRange(0, 100);
    win.opacitySlider->setValue(100);
    form->addRow("Opacity", win.opacitySlider);
    sv->addLayout(form);
    QObject::connect(win.blendBox, &QComboBox::currentTextChanged, &win, [&win](const QString &t) {
        if (Node *n = win.selectedNode(); n && n->blend != t) {
            n->blend = t; win.touch(); win.canvas->refreshItems();
        }
    });
    QObject::connect(win.exportBox, &QComboBox::currentTextChanged, &win, [&win](const QString &t) {
        if (Node *n = win.selectedNode(); n && n->exportMode != t) {
            n->exportMode = t; win.touch();
        }
    });
    QObject::connect(win.storageBox, &QComboBox::currentIndexChanged, &win, [&win](int i) {
        Node *n = win.selectedNode();
        QString mode = win.storageBox->itemData(i).toString();
        if (n && n->storage != mode) {
            n->storage = mode;
            win.touch();
            win.setStatus("storage " + effectiveStorage(win.doc(), *n) +
                          " (applies on save)");
            win.refreshLayers();
        }
    });
    QObject::connect(win.opacitySlider, &QSlider::valueChanged, &win, [&win](int v) {
        if (Node *n = win.selectedNode()) {
            n->opacity = v / 100.0; win.touch(); win.canvas->refreshItems();
        }
    });
    QObject::connect(win.layerList, &QListWidget::itemClicked, &win,
                     [&win](QListWidgetItem *item) {
                         QString id = item->data(Qt::UserRole).toString();
                         int row = item->data(Qt::UserRole + 1).toInt();
                         int x = win.layerList->mapFromGlobal(QCursor::pos()).x() -
                                 win.layerList->visualItemRect(item).left();
                         Node *n = findNode(*win.viewSym(), id);
                         if (!n) return;
                         if (QApplication::keyboardModifiers() &
                             (Qt::ControlModifier | Qt::ShiftModifier)) {
                             win.selected = id;
                             win.refreshFilters();
                             return;
                         }
                         int depth = row >= 0 && row < win.rows.size() ? win.rows[row].depth : 0;
                         if (n->type == "group" && x < 18 + depth * 14) {
                             QStringList &folded = win.tab().ws.folded;
                             if (folded.contains(id)) folded.removeAll(id);
                             else folded.append(id);
                             win.selected = id;
                             win.wsChanged();
                             win.refreshLayers();
                             return;
                         }
                         if (x < 36 + depth * 14 && !(QApplication::keyboardModifiers() &
                                                      (Qt::ControlModifier | Qt::ShiftModifier))) {
                             n->visible = !n->visible;
                             win.touch();
                             win.selected = id;
                             win.refreshAll();
                             return;
                         }
                         win.selected = id;
                         win.wsChanged();
                         win.refreshLayers();
                         win.refreshFilters();
                         win.refreshCombos();
                         win.canvas->update();
                     });
    QObject::connect(win.layerList, &QListWidget::itemDoubleClicked, &win,
                     [&win](QListWidgetItem *item) {
                         Node *n = findNode(*win.viewSym(), item->data(Qt::UserRole).toString());
                         if (!n) return;
                         if ((n->type == "instance" || n->type == "stamp") && !n->symbolId.isEmpty())
                             win.openSymbolTab(n->symbolId);
                         else if (n->type == "group") {
                             QStringList &folded = win.tab().ws.folded;
                             if (folded.contains(n->id)) folded.removeAll(n->id);
                             else folded.append(n->id);
                             win.wsChanged();
                             win.refreshLayers();
                         }
                     });
    QObject::connect(win.layerList, &QListWidget::customContextMenuRequested, &win,
                     [&win](const QPoint &pos) {
                         QListWidgetItem *item = win.layerList->itemAt(pos);
                         if (!item) return;
                         win.selected = item->data(Qt::UserRole).toString();
                         win.refreshLayers();
                         Node *n = win.selectedNode();
                         QMenu menu(&win);
                         if (n && (n->type == "instance" || n->type == "stamp"))
                             menu.addAction("Open symbol", &win, [&win, n]() {
                                 win.openSymbolTab(n->symbolId);
                             });
                         if (n && n->type == "raster") {
                            menu.addAction("Relink…", &win, [&win]() {
                                Node *sel = win.selectedNode();
                                if (!sel) return;
                                QString f = QFileDialog::getOpenFileName(
                                    &win, "Relink source", {},
                                    "Images (*.png *.jpg *.jpeg *.webp *.bmp *.gif);;All (*)");
                                if (f.isEmpty()) return;
                                bool reset = false;
                                if (!sel->deltaTiles.isEmpty()) {
                                    auto btn = QMessageBox::question(
                                        &win, "Relink",
                                        "Delta edits over the new source?",
                                        QMessageBox::Yes | QMessageBox::No |
                                            QMessageBox::Cancel,
                                        QMessageBox::Yes);
                                    if (btn == QMessageBox::Cancel) return;
                                    reset = btn == QMessageBox::No;
                                }
                                win.snapshot();
                                QString e;
                                if (!relinkLayer(win.doc(), *sel, f, &e, reset))
                                    QMessageBox::warning(&win, "photon-paint", e);
                                win.refreshAll();
                            });
                            if (n->linked)
                                menu.addAction("Embed source", &win, [&win]() {
                                    win.snapshot();
                                    QString e;
                                    if (Node *sel = win.selectedNode();
                                        sel && !setSourceMode(win.doc(), *sel, "embed", &e))
                                        QMessageBox::warning(&win, "photon-paint", e);
                                    win.refreshAll();
                                });
                            else if (!n->sourcePath.isEmpty())
                                menu.addAction("Link source (no embed)", &win, [&win]() {
                                    win.snapshot();
                                    QString e;
                                    if (Node *sel = win.selectedNode();
                                        sel && !setSourceMode(win.doc(), *sel, "linked", &e))
                                        QMessageBox::warning(&win, "photon-paint", e);
                                    win.refreshAll();
                                });
                        }
                        menu.addAction("Group", &win, [&win]() { win.groupSelected(); });
                         if (n && n->type == "group")
                             menu.addAction("Ungroup", &win, [&win]() { win.ungroupSelected(); });
                         menu.addAction("Duplicate", &win, [&win]() {
                             win.snapshot();
                             if (Node *c = duplicateNode(*win.viewSym(), win.selected))
                                 win.selected = c->id;
                             win.refreshAll();
                         });
                         menu.addAction("Delete", &win, [&win]() {
                             win.snapshot();
                             deleteNode(*win.viewSym(), win.selected);
                             win.selected.clear();
                             win.refreshAll();
                         });
                         menu.exec(win.layerList->mapToGlobal(pos));
                     });

    sv->addWidget(new QLabel("Filters", side));
    win.filterList = new QListWidget(side);
    win.filterList->setMaximumHeight(110);
    sv->addWidget(win.filterList);
    auto *filterBtns = new QHBoxLayout();
    win.filterAddBox = new QComboBox(side);
    win.filterAddBox->setMinimumWidth(118);
    win.filterAddBox->addItems(filterTypes());
    filterBtns->addWidget(win.filterAddBox, 1);
    auto *addFilter = new QPushButton("+", side);
    filterBtns->addWidget(addFilter);
    auto *toggleFilter = new QPushButton("◉", side);
    toggleFilter->setToolTip("Toggle filter");
    filterBtns->addWidget(toggleFilter);
    auto *delFilter = new QPushButton("Del", side);
    filterBtns->addWidget(delFilter);
    sv->addLayout(filterBtns);
    for (int i = 0; i < 3; i++) {
        win.paramLabels[i] = new QLabel(side);
        win.paramSliders[i] = new QSlider(Qt::Horizontal, side);
        sv->addWidget(win.paramLabels[i]);
        sv->addWidget(win.paramSliders[i]);
        QObject::connect(win.paramSliders[i], &QSlider::valueChanged, &win, [&win, i](int v) {
            Node *n = win.selectedNode();
            int row = win.filterList->currentRow();
            if (!n || row < 0 || row >= n->filters.size()) return;
            auto specs = filterParamSpecs(n->filters[row].type);
            if (i >= specs.size()) return;
            n->filters[row].params[specs[i].name] =
                specs[i].min + (specs[i].max - specs[i].min) * v / 1000.0;
            win.touch();
            win.canvas->updateItemFilters(n->name, n->filters);
        });
    }
    QObject::connect(addFilter, &QPushButton::clicked, &win, [&win]() {
        if (Node *n = win.selectedNode()) {
            win.snapshot();
            n->filters.append(defaultFilter(win.filterAddBox->currentText()));
            win.refreshFilters();
            win.canvas->refreshItems();
        }
    });
    QObject::connect(toggleFilter, &QPushButton::clicked, &win, [&win]() {
        Node *n = win.selectedNode();
        int row = win.filterList->currentRow();
        if (n && row >= 0 && row < n->filters.size()) {
            n->filters[row].enabled = !n->filters[row].enabled;
            win.touch();
            win.refreshFilters();
            win.canvas->refreshItems();
        }
    });
    QObject::connect(delFilter, &QPushButton::clicked, &win, [&win]() {
        Node *n = win.selectedNode();
        int row = win.filterList->currentRow();
        if (n && row >= 0 && row < n->filters.size()) {
            win.snapshot();
            n->filters.remove(row);
            win.refreshFilters();
            win.canvas->refreshItems();
        }
    });
    QObject::connect(win.filterList, &QListWidget::currentRowChanged, &win,
                     [&win](int) { win.refreshFilters(); });
    win.markerCheck = new QCheckBox("Markers", side);
    win.markerCheck->setChecked(true);
    QObject::connect(win.markerCheck, &QCheckBox::toggled, &win, [&win](bool on) {
        win.showMarkers = on;
        win.wsChanged();
        win.canvas->update();
    });
    sv->addWidget(win.markerCheck);
    layout->addWidget(side);
    win.setCentralWidget(central);

    auto *fileMenu = win.menuBar()->addMenu("File");
    fileMenu->addAction("New Tab", QKeySequence("Ctrl+T"), &win,
                        [&win]() { win.newUntitledTab(); });
    fileMenu->addAction("Open…", QKeySequence::Open, &win, [&win]() {
        QStringList files = QFileDialog::getOpenFileNames(
            &win, "Open", {}, "photon-paint (*.ppaint);;Images (*.png *.jpg *.jpeg *.webp *.bmp);;All (*)");
        QStringList imgs;
        for (auto &f : files) {
            if (f.endsWith(".ppaint")) win.openFileTab(f);
            else imgs.append(f);
        }
        if (!imgs.isEmpty()) win.newKitbashTab(imgs);
    });
    fileMenu->addAction("Save", QKeySequence::Save, &win,
                        [&win]() { win.saveSession(win.session(), false); });
    fileMenu->addAction("Save As…", QKeySequence::SaveAs, &win,
                        [&win]() { win.saveSession(win.session(), true); });
    fileMenu->addAction("Close Tab", QKeySequence("Ctrl+W"), &win,
                        [&win]() { win.closeTab(win.cur); });
    fileMenu->addAction("Export PNG/WebP…", &win, [&win]() {
        QString path = QFileDialog::getSaveFileName(&win, "Export", {}, "PNG (*.png);;WebP (*.webp)");
        if (path.isEmpty()) return;
        QString e;
        if (!exportFlatten(win.doc(), path, &e)) QMessageBox::warning(&win, "photon-paint", e);
        else win.setStatus("exported " + path);
    });
    fileMenu->addAction("Export layers…", &win, [&win]() {
        QString dir = QFileDialog::getExistingDirectory(&win, "Export layers + manifest");
        if (dir.isEmpty()) return;
        QString e;
        if (!exportSeparate(win.doc(), dir, &e)) QMessageBox::warning(&win, "photon-paint", e);
        else win.setStatus("exported layers to " + dir);
    });
    auto crunchAction = [&win](const QString &lossy, bool useSize) {
        CrunchOpts opts;
        opts.lossy = lossy;
        opts.useSize = useSize;
        opts.dryRun = true;
        QString e;
        QJsonObject dry = crunchDocument(win.doc(), opts, &e);
        auto fmt = [](qint64 b) {
            return b >= 1048576 ? QString::number(b / 1048576.0, 'f', 2) + " MiB"
                                : QString::number(b / 1024.0, 'f', 1) + " KiB";
        };
        QStringList lines;
        lines << QString("Stored: %1 -> %2%3")
                     .arg(fmt(dry["before_bytes"].toVariant().toLongLong()),
                          fmt(dry["after_bytes_estimate"].toVariant().toLongLong()),
                          lossy.isEmpty() ? "" : " (lossy " + lossy + ")");
        for (auto v : dry["layers"].toArray()) {
            QJsonObject l = v.toObject();
            QStringList acts;
            for (auto a : l["actions"].toArray()) acts.append(a.toString());
            lines << QString("%1 [%2] %3 -> %4%5")
                         .arg(l["name"].toString(), l["kind_after"].toString(),
                              fmt(l["before_bytes"].toVariant().toLongLong()),
                              fmt(l["after_bytes"].toVariant().toLongLong()),
                              acts.isEmpty() ? "" : " — " + acts.join(", "));
        }
        for (auto v : dry["notes"].toArray()) lines.append(v.toString());
        if (QMessageBox::question(&win, "Crunch", lines.join("\n") + "\n\nApply?",
                                  QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
            return;
        win.snapshot();
        opts.dryRun = false;
        crunchDocument(win.doc(), opts, &e);
        win.touch();
        win.refreshAll();
        win.setStatus("crunched (save to shrink file)");
    };
    fileMenu->addAction("Crunch…", &win, [crunchAction]() { crunchAction("", false); });
    fileMenu->addAction("Crunch photo90 (lossy)…", &win,
                        [crunchAction]() { crunchAction("photo90", false); });
    fileMenu->addAction("Crunch use-size…", &win,
                        [crunchAction]() { crunchAction("", true); });
    auto *editMenu = win.menuBar()->addMenu("Edit");
    editMenu->addAction("Paste as layer", QKeySequence::Paste, &win, [&win]() {
        QImage img = QGuiApplication::clipboard()->image();
        if (img.isNull()) { win.setStatus("clipboard has no image"); return; }
        win.snapshot();
        Node n = importImageDataAsLayer(win.doc(), img, "pasted");
        win.viewSym()->nodes.append(n);
        win.selected = n.id;
        win.refreshAll();
    });
    editMenu->addAction("Undo", QKeySequence::Undo, &win, [&win]() {
        Session &s = win.session();
        if (s.undoStack.isEmpty()) return;
        s.redoStack.append(win.doc().manifest());
        win.restore(s.undoStack.takeLast());
        win.refreshAll();
    });
    editMenu->addAction("Redo", QKeySequence::Redo, &win, [&win]() {
        Session &s = win.session();
        if (s.redoStack.isEmpty()) return;
        s.undoStack.append(win.doc().manifest());
        win.restore(s.redoStack.takeLast());
        win.refreshAll();
    });
    editMenu->addAction("Group", QKeySequence("Ctrl+G"), &win,
                        [&win]() { win.groupSelected(); });
    editMenu->addAction("Ungroup", QKeySequence("Ctrl+Shift+G"), &win,
                        [&win]() { win.ungroupSelected(); });
    auto *viewMenu = win.menuBar()->addMenu("View");
    viewMenu->addAction("Fit", &win, [&win]() { win.canvas->fit(); });
    viewMenu->addAction("Next Tab", QKeySequence("Ctrl+Tab"), &win, [&win]() {
        if (!win.tabs.isEmpty()) win.switchTab((win.cur + 1) % win.tabs.size());
    });
    viewMenu->addAction("Prev Tab", QKeySequence("Ctrl+Shift+Tab"), &win, [&win]() {
        if (!win.tabs.isEmpty())
            win.switchTab((win.cur + win.tabs.size() - 1) % win.tabs.size());
    });

    // initial tabs
    if (!opts.addLayerDoc.isEmpty()) {
        win.openFileTab(opts.addLayerDoc);
        if (!win.tabs.isEmpty()) {
            win.snapshot();
            QString e;
            Node n = importImageAsLayer(win.doc(), opts.addLayerImg, false, &e);
            if (e.isEmpty()) {
                win.doc().root()->nodes.append(n);
                win.selected = n.id;
            }
        }
    } else if (opts.kitbash && !opts.files.isEmpty()) {
        QStringList imgs;
        for (auto &f : opts.files) {
            if (f.endsWith(".ppaint")) win.openFileTab(f);
            else imgs.append(f);
        }
        if (!imgs.isEmpty()) win.newKitbashTab(imgs);
    } else if (!opts.files.isEmpty()) {
        QStringList imgs;
        for (auto &f : opts.files) {
            if (f.endsWith(".ppaint")) win.openFileTab(f);
            else imgs.append(f);
        }
        if (!imgs.isEmpty()) win.newKitbashTab(imgs);
        if (!imgs.isEmpty() && win.tabs.size() > 1) win.switchTab(0);
    }
    if (win.tabs.isEmpty() && opts.screenshot.isEmpty() && !opts.benchBoot) {
        int current = 0;
        QStringList entries = loadSessionTabs(&current);
        QMap<QString, std::shared_ptr<Session>> byPath;
        int focus = 0;
        for (auto &entry : entries) {
            auto parts = entry.split('\t');
            if (parts.isEmpty() || !QFile::exists(parts[0])) continue;
            auto s = byPath.value(parts[0]);
            if (!s) {
                s = std::make_shared<Session>();
                QString e;
                if (!loadDocument(parts[0], s->doc, &e)) continue;
                s->path = parts[0];
                byPath[parts[0]] = s;
            }
            QString symId = parts.size() > 1 ? parts[1] : s->doc.rootId;
            if (!s->doc.symbol(symId)) symId = s->doc.rootId;
            int idx = win.addTab(s, symId, false);
            if (entries.indexOf(entry) == current) focus = idx;
        }
        if (!win.tabs.isEmpty()) win.switchTab(qBound(0, focus, int(win.tabs.size()) - 1));
    }
    if (win.tabs.isEmpty()) win.newUntitledTab();
    if (!opts.openSymbol.isEmpty()) {
        for (int i = 0; i < win.tabs.size(); i++) {
            if (Symbol *s = win.tabs[i].s->doc.symbolByName(opts.openSymbol)) {
                win.switchTab(i);
                win.openSymbolTab(s->id);
                break;
            }
        }
    }
    win.applyWsToUi();
    win.refreshAll();
    if (opts.crunchReport) {
        CrunchOpts co;
        co.dryRun = true;
        QString e;
        QJsonObject dry = crunchDocument(win.doc(), co, &e);
        auto fmt = [](qint64 b) {
            return b >= 1048576 ? QString::number(b / 1048576.0, 'f', 2) + " MiB"
                                : QString::number(b / 1024.0, 'f', 1) + " KiB";
        };
        win.setStatus(QString("crunch dry-run: %1 -> %2 stored, %3 layers")
                          .arg(fmt(dry["before_bytes"].toVariant().toLongLong()),
                               fmt(dry["after_bytes_estimate"].toVariant().toLongLong()))
                          .arg(dry["layers"].toArray().size()));
    }
    win.show();
    QTimer::singleShot(0, &win, [&win]() {
        if (!win.tab().ws.fitted) win.canvas->fit();
        else win.canvas->update();
    });
    if (!opts.screenshot.isEmpty()) {
        QTimer::singleShot(900, &win, [&win, opts]() {
            QImage shot = win.grab().toImage();
            shot.save(opts.screenshot);
            QApplication::quit();
        });
    }
    return QApplication::exec();
}
