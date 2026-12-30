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
#include <QFrame>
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
#include <QInputDialog>
#include <QDialog>
#include <QLineEdit>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QDrag>
#include <QPixmap>
#include <QJsonDocument>
#include <QSettings>
#include <QGridLayout>
#include <QFontDatabase>
#include <QPlainTextEdit>
#include <cmath>
#include <QThreadPool>
#include <QRunnable>
#include <atomic>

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
uniform sampler2D uClip;
uniform mat4 uClipMat;
uniform int uHasClip;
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
    float a=col.a*uOpacity;
    if(uHasClip==1){
      vec4 cp=uClipMat*vec4(vPos,0.,1.);
      vec2 cuv=cp.xy/cp.w;
      float ca=(cuv.x<0.||cuv.x>1.||cuv.y<0.||cuv.y>1.)
                   ? 0. : texture(uClip,cuv).a;
      a*=ca;
    }
    frag=vec4(col.rgb,a);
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
    m.setRow(3, QVector4D(t.m13(), t.m23(), 0, t.m33())); // perspective w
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
enum Tool { TMove, TBrush, TEraser, TFill, TPicker, TMarker, TStamp,
            TText, TRect, TEllipse, TPoly };
static QString toolName(Tool t) {
    return QStringList{"move", "brush", "eraser", "fill", "picker", "marker", "stamp",
                       "text", "rect", "ellipse", "poly"}[t];
}
static Tool toolFromName(const QString &n) {
    int i = QStringList{"move", "brush", "eraser", "fill", "picker", "marker", "stamp",
                        "text", "rect", "ellipse", "poly"}.indexOf(n);
    return i < 0 ? TMove : Tool(i);
}
struct Session {
    Document doc;
    QString path;
    bool dirty = false;
    QVector<QJsonObject> undoStack, redoStack;
    // lazy tile streaming: generation cancels stale decode jobs
    std::atomic<int> streamGen{0};
    QSet<QString> streamInFlight; // tile hashes / source keys (main thread)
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
    std::function<void(const QColor &, int)> onColorDrop; // palette colour, row
    std::function<void(const QStringList &, const QPoint &, int, Qt::KeyboardModifiers)>
        onFileDrop; // files, global pos, row, mods
    explicit LayerList(QWidget *p) : QListWidget(p) {
        setSelectionMode(QAbstractItemView::ExtendedSelection);
        setDragEnabled(true);
        setAcceptDrops(true);
        setDragDropMode(QAbstractItemView::InternalMove);
        setDefaultDropAction(Qt::MoveAction);
        setIconSize(QSize(28, 28));
    }
protected:
    void dragEnterEvent(QDragEnterEvent *e) override {
        if (e->mimeData()->text().startsWith("photon-color:") ||
            e->mimeData()->hasUrls())
            e->acceptProposedAction();
        else QListWidget::dragEnterEvent(e);
    }
    void dragMoveEvent(QDragMoveEvent *e) override {
        if (e->mimeData()->text().startsWith("photon-color:") ||
            e->mimeData()->hasUrls())
            e->acceptProposedAction();
        else QListWidget::dragMoveEvent(e);
    }
    void dropEvent(QDropEvent *e) override {
        if (e->mimeData()->hasUrls() && onFileDrop) {
            QStringList files;
            for (auto &url : e->mimeData()->urls())
                if (!url.toLocalFile().isEmpty()) files.append(url.toLocalFile());
            QListWidgetItem *target = itemAt(e->position().toPoint());
            e->acceptProposedAction();
            onFileDrop(files, mapToGlobal(e->position().toPoint()),
                       target ? row(target) : -1, e->modifiers());
            return;
        }
        if (e->mimeData()->text().startsWith("photon-color:")) {
            QColor c(e->mimeData()->text().mid(13));
            QListWidgetItem *target = itemAt(e->position().toPoint());
            e->acceptProposedAction();
            if (onColorDrop && c.isValid())
                onColorDrop(c, target ? row(target) : -1);
            return;
        }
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
class LibraryList : public QListWidget {
public:
    std::function<void(const QStringList &, const QPoint &, Qt::KeyboardModifiers)>
        onFileDrop;
    explicit LibraryList(QWidget *p) : QListWidget(p) {
        setDragEnabled(true);
        setAcceptDrops(true);
        setIconSize(QSize(44, 44));
    }
protected:
    void dragEnterEvent(QDragEnterEvent *e) override {
        if (e->mimeData()->hasUrls()) e->acceptProposedAction();
        else QListWidget::dragEnterEvent(e);
    }
    void dragMoveEvent(QDragMoveEvent *e) override {
        if (e->mimeData()->hasUrls()) e->acceptProposedAction();
        else QListWidget::dragMoveEvent(e);
    }
    void dropEvent(QDropEvent *e) override {
        if (e->mimeData()->hasUrls() && onFileDrop) {
            QStringList files;
            for (auto &url : e->mimeData()->urls())
                if (!url.toLocalFile().isEmpty()) files.append(url.toLocalFile());
            e->acceptProposedAction();
            onFileDrop(files, mapToGlobal(e->position().toPoint()), e->modifiers());
            return;
        }
        QListWidget::dropEvent(e);
    }
protected:
    QMimeData *mimeData(const QList<QListWidgetItem *> &items) const override {
        auto *m = new QMimeData();
        if (!items.isEmpty())
            m->setText("photon-symbol:" + items[0]->data(Qt::UserRole).toString());
        return m;
    }
};
// palette swatch: click = foreground, drag = solid fill layer / recolour
class Swatch : public QPushButton {
public:
    QColor col;
    QPoint pressPos;
    explicit Swatch(const QColor &c, QWidget *p) : QPushButton(p), col(c) {
        setFixedSize(20, 20);
        setToolTip(c.name(QColor::HexArgb) +
                   " — click: foreground, drag: fill layer, right-click: edit/remove");
        setStyleSheet(QString("background:%1;border:1px solid #555").arg(c.name()));
        setContextMenuPolicy(Qt::CustomContextMenu);
    }
protected:
    void mousePressEvent(QMouseEvent *e) override {
        pressPos = e->pos();
        QPushButton::mousePressEvent(e);
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if ((e->buttons() & Qt::LeftButton) &&
            (e->pos() - pressPos).manhattanLength() > 8) {
            auto *mime = new QMimeData();
            mime->setText("photon-color:" + col.name(QColor::HexArgb));
            mime->setColorData(col);
            auto *drag = new QDrag(this);
            drag->setMimeData(mime);
            QPixmap pm(20, 20);
            pm.fill(col);
            drag->setPixmap(pm);
            drag->exec(Qt::CopyAction);
            setDown(false);
            return;
        }
        QPushButton::mouseMoveEvent(e);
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
    LibraryList *libraryList = nullptr;
    QLineEdit *librarySearch = nullptr;
    QListWidget *markerList = nullptr;
    QWidget *instanceBox = nullptr;
    QVBoxLayout *instanceLayout = nullptr;
    QWidget *nodeBox = nullptr;
    QVBoxLayout *nodeLayout = nullptr;
    QTimer *playTimer = nullptr;
    QString pendingPlaceSymbolId;
    QHash<QString, QPixmap> thumbCache;
    QPushButton *colorBtn = nullptr;
    QVector<QPushButton *> toolBtns;
    QWidget *paletteBox = nullptr;
    QGridLayout *paletteGrid = nullptr;
    QCheckBox *paletteInDoc = nullptr;
    QStringList recents; // recent foreground colours (QSettings)
    bool paintMask = false; // brush/erase/fill paint the selected node's mask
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
        playTimer = new QTimer(this);
        connect(playTimer, &QTimer::timeout, this, [this]() { playStep(); });
    }
    ~MainWin() override {
        for (auto &t : tabs) t.s->streamGen++; // cancel stale decode jobs
        QThreadPool::globalInstance()->waitForDone(3000);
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
        for (int i = int(path.size()) - 2; i >= 0; i--) xf = xf * path[i]->transform();
        return xf; // Qt: left applied first (inner parent, then outer)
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
            nd.lastManifest = doc().lastManifest;
            nd.packValidBytes = doc().packValidBytes;
            nd.packFileBytes = doc().packFileBytes;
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
    bool hasVectorish();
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
    void refreshLibrary();
    void refreshInstanceProps();
    void refreshNodeProps();
    void editTextDialog();
    void relinkFontDialog();
    void refreshMarkers();
    QString librarySymbolId();
    void convertSelectedToSymbol();
    void newSymbolDialog();
    void placeLibrarySymbol();
    void duplicateLibrarySymbol();
    void deleteLibrarySymbol();
    void renameLibrarySymbol();
    void exportLibrarySymbol();
    void breakApartSelected();
    void swapSelectedDialog();
    void variantGroupDialog();
    void assignVariantDialog();
    void clipDialog();
    void playToggle();
    void playStep();
    void dropLayers(const QStringList &ids, int row, int where);
    void setForeground(const QColor &c, bool remember = true);
    QStringList paletteColors();
    void savePalette(const QStringList &colors);
    void refreshPalette();
    void addFillLayer(const QColor &c, const QString &groupId = {},
                      const QString &afterId = {});
    void dropColorOnLayers(const QColor &c, int row);
    void addPrimitive(const QString &kind);
    // drop popup
    struct DropTarget {
        QString kind = "canvas"; // canvas|tabbar|layers|library
        QPointF canvasPos; // canvas coords (canvas drops)
        QString groupId; // drop into this group
        int tabIndex = -1; // tabbar drop: switch there first
    };
    void handleFileDrop(const QStringList &files, const QPoint &globalPos,
                        DropTarget target, Qt::KeyboardModifiers mods);
    void applyDropAction(const QString &category, const QString &action,
                         const QStringList &files, const DropTarget &target);
    void scheduleStream(const QVector<LazyMissing> &missing);
    void benchSharpCheck();
    QTimer *streamRefreshTimer = nullptr;
    QTimer *thumbTimer = nullptr;
    bool benchSharpDone = false;
    qint64 benchFirstFrameMs = 0, benchPanStartMs = 0;
    int benchStage = 0; // 0 first frame, 1 sharp, 2 pan-sharp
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
    QVector<LazyMissing> missing; // tiles still streaming for this viewport
    QHash<qint64, GLuint> texCache;
    QVector<qint64> texOrder; // LRU
    QElapsedTimer uploadClock;
    bool uploadDeferred = false;
    QTimer *viewRefreshTimer = nullptr;
    GLuint fboCache[2] = {0, 0}, fboTexCache[2] = {0, 0};
    QSize fboSize;
    QOpenGLShaderProgram plain, filterProg;
    GlQuad quad;
    bool glReady = false;
    QPointF lastPos, dragStart;
    bool dragging = false, panning = false, painting = false;
    bool markerDragging = false, stampPainting = false;
    bool shapeDragging = false;
    bool orbiting = false; // Ctrl+drag on a model node
    double orbitStartYaw = 0, orbitStartPitch = 0;
    QPointF shapeStartCanvas;
    QVector<QPointF> polyPoints; // in-progress polygon, canvas coords
    int dragCorner = -1; // perspective corner index
    int dragPoint = -1; // shape point index
    QPointF markerStartCanvas;
    QString dragMarkerNodeId;
    int dragMarkerIndex = -1;
    QPointF dragMarkerStartXY;
    double startX = 0, startY = 0, startScale = 1, startRot = 0;
    QTransform dragParentXf;
    explicit Canvas(MainWin *w) : win(w) {
        setAcceptDrops(true);
        setMouseTracking(true);
        setMinimumSize(480, 360);
        setFocusPolicy(Qt::StrongFocus);
        viewRefreshTimer = new QTimer(this);
        viewRefreshTimer->setSingleShot(true);
        viewRefreshTimer->setInterval(40);
        connect(viewRefreshTimer, &QTimer::timeout, this, [this]() { refreshItems(); });
    }
    void scheduleViewRefresh() { // pan/zoom/resize: stream new viewport tiles
        if (!viewRefreshTimer->isActive()) viewRefreshTimer->start();
    }
    QRectF viewportCanvas() const {
        QPointF tl = toCanvas(QPointF(0, 0));
        QPointF br = toCanvas(QPointF(width(), height()));
        double m = 256.0; // one tile margin
        return QRectF(tl, br).normalized().adjusted(-m, -m, m, m);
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
        items.clear(); markers.clear(); missing.clear();
        // text/shape/perspective rasterize at zoom scale: crisp, not baked
        double imgScale = win->hasVectorish() ? qBound(0.5, zoom, 3.0) : 1.0;
        LazyOptions lazy;
        lazy.viewport = viewportCanvas();
        lazy.missing = &missing;
        if (Symbol *s = win->viewSym())
            collectItems(win->doc(), *s, QTransform(), 1.0, win->tab().ws.variantChoices,
                         frameForView(), 0, items, &markers, imgScale, &lazy);
        if (!missing.isEmpty()) win->scheduleStream(missing);
        else win->benchSharpCheck();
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
        // upload budget per frame: defer the rest, preview underlay covers
        if (uploadClock.isValid() && uploadClock.elapsed() > 10) {
            uploadDeferred = true;
            return 0;
        }
        if (texCache.size() > 768) { // evict oldest quarter
            for (int i = 0; i < 192 && !texOrder.isEmpty(); i++) {
                glDeleteTextures(1, &texCache[texOrder.first()]);
                texCache.remove(texOrder.first());
                texOrder.removeFirst();
            }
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
        texOrder.append(key);
        return tex;
    }
    void paintGL() override {
        QElapsedTimer timer; timer.start();
        uploadClock.start();
        uploadDeferred = false;
        QPainter p(this);
        p.beginNativePainting();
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
        plain.setUniformValue("uHasClip", 0);
        plain.setUniformValue("uOpacity", 1.0f);
        plain.setUniformValue("uMat", matFromTransform(toNdc) * matFromTransform(view));
        glDisable(GL_BLEND);
        quad.draw(0, 0, win->viewW(), win->viewH());
        plain.setUniformValue("uChecker", 0);
        glEnable(GL_BLEND);
        // embedded preview under streaming tiles (root view, unedited doc)
        if (!missing.isEmpty() && !win->doc().preview.isNull() &&
            !win->session().dirty &&
            win->tab().symbolId == win->doc().rootId) {
            const QImage &pv = win->doc().preview;
            GLuint ptex = textureFor(pv);
            if (ptex) {
                QTransform pxf = QTransform::fromScale(
                    double(win->viewW()) / pv.width(),
                    double(win->viewH()) / pv.height());
                plain.setUniformValue("uMat", matFromTransform(toNdc) *
                                                   matFromTransform(view) *
                                                   matFromTransform(pxf));
                plain.setUniformValue("uHasClip", 0);
                plain.setUniformValue("uOpacity", 1.0f);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, ptex);
                plain.setUniformValue("uTex", 0);
                glEnable(GL_BLEND);
                setBlend("normal");
                quad.draw(0, 0, pv.width(), pv.height());
            }
        }
        for (auto &it : items) {
            GLuint tex = textureFor(it.img);
            if (!tex) continue; // upload deferred to next frame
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
            if (!it.clip.isNull()) { // inherit alpha clip (below-alpha)
                bool ok = false;
                QTransform toClip = it.xf * it.clipXf.inverted(&ok) *
                    QTransform::fromScale(1.0 / it.clip.width(),
                                          1.0 / it.clip.height());
                plain.setUniformValue("uHasClip", ok ? 1 : 0);
                plain.setUniformValue("uClipMat", matFromTransform(toClip));
                glActiveTexture(GL_TEXTURE1);
                GLuint ctex = textureFor(it.clip);
                if (!ctex) plain.setUniformValue("uHasClip", 0);
                glBindTexture(GL_TEXTURE_2D, ctex);
                plain.setUniformValue("uClip", 1);
                glActiveTexture(GL_TEXTURE0);
            } else {
                plain.setUniformValue("uHasClip", 0);
            }
            plain.setUniformValue("uOpacity", float(it.opacity * (it.dataOnly ? 0.45 : 1.0)));
            glEnable(GL_BLEND);
            setBlend(it.blend);
            quad.draw(0, 0, it.img.width(), it.img.height());
        }
        plain.release();
        p.endNativePainting();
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
        if (Node *sn = win->selectedNode();
            sn && sn->type == "stamp" && (win->tool == TStamp)) {
            p.setPen(QPen(QColor(120, 220, 120, 140), 1, Qt::DotLine));
            QTransform xf = sn->transform() * win->selectedParentXf();
            for (int gx = 0; gx <= win->viewW(); gx += qMax(1, int(sn->gridW))) {
                QPointF a = pan + xf.map(QPointF(gx, 0)) * zoom;
                QPointF b = pan + xf.map(QPointF(gx, win->viewH())) * zoom;
                p.drawLine(a, b);
            }
            for (int gy = 0; gy <= win->viewH(); gy += qMax(1, int(sn->gridH))) {
                QPointF a = pan + xf.map(QPointF(0, gy)) * zoom;
                QPointF b = pan + xf.map(QPointF(win->viewW(), gy)) * zoom;
                p.drawLine(a, b);
            }
        }
        if (markerDragging) {
            p.setPen(QPen(QColor(255, 200, 40), 1.5, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            p.drawRect(QRectF(pan + markerStartCanvas * zoom,
                              pan + toCanvas(mapFromGlobal(QCursor::pos())) * zoom));
        }
        if (!polyPoints.isEmpty()) {
            p.setPen(QPen(QColor(80, 220, 255), 1.5));
            p.setBrush(QColor(80, 220, 255));
            QPolygonF poly;
            for (auto &pt : polyPoints) poly.append(pan + pt * zoom);
            p.drawPolyline(poly);
            for (auto &pt : poly) p.drawEllipse(pt, 3, 3);
        }
        if (shapeDragging) {
            p.setPen(QPen(QColor(80, 220, 255), 1.5, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            QRectF r(pan + shapeStartCanvas * zoom,
                     pan + toCanvas(mapFromGlobal(QCursor::pos())) * zoom);
            if (win->tool == TEllipse) p.drawEllipse(r.normalized());
            else p.drawRect(r.normalized());
        }
        if (Node *n = win->selectedNode()) {
            QRectF bounds = nodeLocalBounds(win->doc(), *n);
            if (bounds.width() > 0 && n->type != "marker") {
                QTransform xf = n->transform() * win->selectedParentXf() * view;
                QVector<QPointF> corners = n->hasPersp && n->perspCorners.size() == 4
                    ? n->perspCorners
                    : QVector<QPointF>{bounds.topLeft(), bounds.topRight(),
                                       bounds.bottomRight(), bounds.bottomLeft()};
                QPolygonF poly;
                for (auto &c : corners) poly.append(xf.map(c));
                p.setPen(QPen(QColor(80, 200, 255), 1.5, Qt::DashLine));
                p.setBrush(Qt::NoBrush);
                p.drawPolygon(poly);
                if (n->hasPersp) {
                    p.setPen(QPen(QColor(255, 180, 60), 1.5));
                    p.setBrush(QColor(255, 180, 60));
                    for (auto &pt : poly) p.drawEllipse(pt, 4, 4);
                }
                if (n->type == "shape" && !n->shapePoints.isEmpty()) {
                    p.setPen(QPen(QColor(120, 255, 160), 1.5));
                    p.setBrush(QColor(120, 255, 160));
                    for (auto &pt : n->shapePoints) p.drawEllipse(xf.map(pt), 3.5, 3.5);
                }
            }
        }
        p.end();
        if (uploadDeferred) QTimer::singleShot(0, this, [this]() { update(); });
        else if (win->opts.benchSharp && win->benchStage > 0 && missing.isEmpty())
            win->benchSharpCheck();
        if (!win->firstFrameDone) {
            win->firstFrameDone = true;
            win->benchFirstFrameMs =
                QDateTime::currentMSecsSinceEpoch() - win->opts.startMs;
            if (win->opts.benchBoot && !win->opts.benchSharp) {
                printf("%.1f\n", double(win->benchFirstFrameMs));
                fflush(stdout);
                QTimer::singleShot(0, qApp, &QApplication::quit);
            } else if (win->opts.benchSharp) {
                win->benchStage = 1;
                win->benchSharpCheck();
            }
            if (win->thumbTimer) win->thumbTimer->start(60);
        }
        win->setStatus(QString("%1x%2  %3%  %4ms%5")
                           .arg(win->viewW()).arg(win->viewH())
                           .arg(int(zoom * 100))
                           .arg(timer.nsecsElapsed() / 1e6, 0, 'f', 1)
                           .arg(missing.isEmpty()
                                    ? QString()
                                    : QString("  streaming %1").arg(missing.size())));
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
        if (win->hasVectorish()) refreshItems();
        else { update(); scheduleViewRefresh(); }
    }
    Node *pickDeep(QVector<Node> &nodes, const QTransform &parentXf, QPointF pos,
                   QTransform &outParentXf) {
        for (int i = nodes.size() - 1; i >= 0; i--) {
            Node &n = nodes[i];
            if (!n.visible) continue;
            QTransform xf = n.transform() * parentXf;
            if (n.type == "group" && !n.hasPersp) {
                if (Node *hit = pickDeep(n.children, xf, pos, outParentXf)) return hit;
                continue;
            }
            QRectF bounds = nodeLocalBounds(win->doc(), n);
            QTransform hitXf = xf;
            if (n.hasPersp && n.perspCorners.size() == 4) {
                QPolygonF src({bounds.topLeft(), bounds.topRight(),
                               bounds.bottomRight(), bounds.bottomLeft()});
                QTransform hom;
                if (QTransform::quadToQuad(src, QPolygonF(n.perspCorners), hom))
                    hitXf = hom * xf;
            }
            bool ok = false;
            QPointF local = hitXf.inverted(&ok).map(pos);
            if (!ok) continue;
            bool hit = bounds.contains(local);
            if (n.type == "shape" && n.shapeKind == "polygon" &&
                n.shapePoints.size() >= 3)
                hit = QPolygonF(n.shapePoints).containsPoint(local, Qt::OddEvenFill) ||
                      (bounds.adjusted(-4, -4, 4, 4).contains(local) &&
                      [&] { for (auto &pt : n.shapePoints)
                                if (QLineF(pt, local).length() < 8 / qMax(0.05, zoom))
                                    return true;
                            return false; }());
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
        win->refreshInstanceProps();
        win->refreshNodeProps();
        update();
    }
public:
    void finishPoly() {
        if (polyPoints.size() < 3) { polyPoints.clear(); update(); return; }
        win->snapshot();
        Node n; n.id = newId(); n.type = "shape"; n.shapeKind = "polygon";
        n.name = "polygon";
        n.shapePoints = polyPoints;
        n.fill = win->color.name(QColor::HexArgb);
        n.shapeStroke = "#1e1e1e"; n.shapeStrokeW = 2;
        win->viewSym()->nodes.append(n);
        win->selected = n.id;
        polyPoints.clear();
        win->wsChanged();
        win->refreshAll();
    }
protected:
    void mouseDoubleClickEvent(QMouseEvent *e) override {
        if (win->tool == TPoly) { finishPoly(); return; }
        Node *n = pickNode(toCanvas(e->position()));
        if (!n) return;
        selectNode(n);
        if ((n->type == "instance" || n->type == "stamp") && !n->symbolId.isEmpty())
            win->openSymbolTab(n->symbolId);
        else if (n->type == "text") win->editTextDialog();
    }
    Node *markerHolder(bool create) {
        Symbol *sym = win->viewSym();
        for (auto &n : sym->nodes) if (n.type == "marker") return &n;
        if (!create) return nullptr;
        Node mn; mn.id = newId(); mn.name = "markers"; mn.type = "marker";
        mn.exportMode = "data";
        sym->nodes.append(mn);
        return &sym->nodes.last();
    }
    // existing marker near canvas pos (view-symbol coords), or nullptr
    Marker *markerAt(QPointF c, QString *nodeId = nullptr, int *index = nullptr) {
        Symbol *sym = win->viewSym();
        double tol = 10.0 / qMax(0.05, zoom);
        std::function<Marker *(QVector<Node> &, const QTransform &)> walk =
            [&](QVector<Node> &nodes, const QTransform &parent) -> Marker * {
            for (auto &n : nodes) {
                QTransform xf = n.transform() * parent;
                if (n.type == "marker") {
                    bool ok = false;
                    QPointF local = xf.inverted(&ok).map(c);
                    if (!ok) continue;
                    for (int i = 0; i < n.markers.size(); i++) {
                        Marker &m = n.markers[i];
                        QRectF r(m.x, m.y, qMax(1.0, m.w), qMax(1.0, m.h));
                        if (r.adjusted(-tol, -tol, tol, tol).contains(local)) {
                            if (nodeId) *nodeId = n.id;
                            if (index) *index = i;
                            return &m;
                        }
                    }
                }
                if (Marker *hit = walk(n.children, xf)) return hit;
            }
            return nullptr;
        };
        return walk(sym->nodes, QTransform());
    }
    void stampAt(QPointF c, bool erase) {
        Node *n = win->selectedNode();
        if (!n || n->type != "stamp") {
            win->setStatus("select a stamp layer (Symbol > Stamp layer)");
            return;
        }
        bool ok = false;
        QPointF local = (n->transform() * win->selectedParentXf()).inverted(&ok).map(c);
        if (!ok) return;
        int cx = int(std::floor(local.x() / qMax(1.0, n->gridW)));
        int cy = int(std::floor(local.y() / qMax(1.0, n->gridH)));
        if (stampPlace(*n, cx, cy, erase)) {
            win->touch();
            refreshItems();
        }
    }
    void mousePressEvent(QMouseEvent *e) override {
        lastPos = e->position();
        dragStart = e->position();
        QPointF c = toCanvas(e->position());
        if (e->button() == Qt::MiddleButton) { panning = true; return; }
        if (e->button() == Qt::RightButton && win->tool == TPoly) {
            finishPoly();
            return;
        }
        if (e->button() == Qt::RightButton && win->tool == TStamp) {
            win->snapshot();
            stampAt(c, true);
            return;
        }
        if (e->button() != Qt::LeftButton) return;
        if (win->tool == TPicker) {
            QImage img = renderSymbolCpu(win->doc(), *win->viewSym());
            QPoint pt = c.toPoint();
            if (img.rect().contains(pt)) { win->color = img.pixelColor(pt); win->wsChanged(); }
            return;
        }
        if (!win->pendingPlaceSymbolId.isEmpty()) {
            QString sid = win->pendingPlaceSymbolId;
            win->pendingPlaceSymbolId.clear();
            win->snapshot();
            QString err, iid;
            if (placeInstance(win->doc(), *win->viewSym(), sid, c.x(), c.y(), "", &err, &iid)) {
                win->selected = iid;
                win->wsChanged();
            } else {
                win->session().undoStack.removeLast();
                QMessageBox::warning(win, "photon-paint", err);
            }
            win->refreshAll();
            return;
        }
        if (win->tool == TText) {
            win->snapshot();
            Node n; n.id = newId(); n.type = "text"; n.name = "text";
            n.text = "Text"; n.x = c.x(); n.y = c.y();
            n.fontSize = 48; n.textColor = win->color.name(QColor::HexArgb);
            refreshTextLayout(win->doc(), n);
            win->viewSym()->nodes.append(n);
            win->selected = n.id;
            win->wsChanged();
            win->refreshAll();
            win->editTextDialog();
            return;
        }
        if (win->tool == TRect || win->tool == TEllipse) {
            shapeDragging = true;
            shapeStartCanvas = c;
            return;
        }
        if (win->tool == TPoly) {
            polyPoints.append(c);
            update();
            win->setStatus("polygon: click points, Enter/double-click closes, Esc cancels");
            return;
        }
        if (win->tool == TMove) {
            if (Node *sel = win->selectedNode()) {
                QTransform xf = sel->transform() * win->selectedParentXf();
                auto nearScreen = [&](QPointF local) {
                    QPointF screen = pan + xf.map(local) * zoom;
                    return QLineF(screen, e->position()).length() < 10;
                };
                if (sel->hasPersp) {
                    for (int i = 0; i < sel->perspCorners.size(); i++)
                        if (nearScreen(sel->perspCorners[i])) {
                            win->snapshot();
                            dragCorner = i;
                            return;
                        }
                }
                if (sel->type == "shape") {
                    for (int i = 0; i < sel->shapePoints.size(); i++)
                        if (nearScreen(sel->shapePoints[i])) {
                            win->snapshot();
                            dragPoint = i;
                            return;
                        }
                }
            }
        }
        if (win->tool == TMarker) {
            QString nid; int midx = -1;
            if (Marker *m = markerAt(c, &nid, &midx)) {
                win->snapshot();
                dragMarkerNodeId = nid;
                dragMarkerIndex = midx;
                dragMarkerStartXY = {m->x, m->y};
                markerDragging = true;
                markerStartCanvas = c;
                win->selected = nid;
                win->refreshAll();
                return;
            }
            markerDragging = true;
            dragMarkerNodeId.clear();
            dragMarkerIndex = -1;
            markerStartCanvas = c;
            return;
        }
        if (win->tool == TStamp) {
            Node *sel = win->selectedNode();
            if (!sel || sel->type != "stamp") {
                win->setStatus("select a stamp layer (Library right-click: New stamp layer)");
                return;
            }
            win->snapshot();
            stampPainting = true;
            stampAt(c, e->modifiers() & Qt::AltModifier);
            return;
        }
        if (win->tool == TBrush || win->tool == TEraser) {
            Node *n = win->selectedNode();
            if (win->paintMask && n && !n->maskTiles.isEmpty()) {
                win->snapshot();
                painting = true;
                paintAt(c);
                return;
            }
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
            if (win->paintMask && n && !n->maskTiles.isEmpty()) {
                win->snapshot();
                QString e;
                maskOp(win->doc(), *n, "fill",
                       int(win->color.lightnessF() * 255), &e);
                refreshItems();
                win->refreshNodeProps();
                win->refreshLayers();
            } else if (n && n->type == "raster") {
                win->snapshot(); floodFill(n, c);
            }
            return;
        }
        if (win->tool == TMove && (e->modifiers() & Qt::ControlModifier)) {
            if (Node *picked = pickNode(c);
                picked && (picked->type == "model" || picked->type == "primitive")) {
                selectNode(picked);
                win->snapshot();
                orbiting = true;
                orbitStartYaw = picked->camYaw;
                orbitStartPitch = picked->camPitch;
                win->setStatus("orbit: Ctrl+drag (move = plain drag)");
                return;
            }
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
        QTransform xf = n->transform() * win->selectedParentXf();
        return xf.inverted(ok).map(canvasPos);
    }
    void paintAt(QPointF canvasPos) {
        Node *n = win->selectedNode();
        if (!n) return;
        bool ok = false;
        QPointF local = toNodeLocal(n, canvasPos, &ok);
        if (!ok) return;
        double r = win->brushSize / 2 / qMax(0.01, qAbs(n->scaleX));
        if (win->paintMask && !n->maskTiles.isEmpty())
            paintMaskStamp(win->doc(), *n, local, r,
                           win->tool == TEraser ? 255 : 0);
        else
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
            scheduleViewRefresh();
            return;
        }
        if (stampPainting) {
            stampAt(toCanvas(e->position()), e->modifiers() & Qt::AltModifier);
            return;
        }
        if (markerDragging && dragMarkerIndex >= 0) {
            Node *holder = findNode(*win->viewSym(), dragMarkerNodeId);
            if (holder && dragMarkerIndex < holder->markers.size()) {
                QPointF delta = (e->position() - dragStart) / zoom;
                holder->markers[dragMarkerIndex].x = dragMarkerStartXY.x() + delta.x();
                holder->markers[dragMarkerIndex].y = dragMarkerStartXY.y() + delta.y();
                win->touch();
                refreshItems();
            }
            return;
        }
        if (markerDragging) { update(); return; }
        if (painting) { paintAt(toCanvas(e->position())); return; }
        if (shapeDragging) { update(); return; }
        if (dragCorner >= 0 || dragPoint >= 0) {
            Node *n = win->selectedNode();
            if (!n) return;
            bool ok = false;
            QTransform xf = n->transform() * win->selectedParentXf();
            QPointF local = xf.inverted(&ok).map(toCanvas(e->position()));
            if (!ok) return;
            if (dragCorner >= 0 && dragCorner < n->perspCorners.size())
                n->perspCorners[dragCorner] = local;
            if (dragPoint >= 0 && dragPoint < n->shapePoints.size())
                n->shapePoints[dragPoint] = local;
            win->touch();
            refreshItems();
            return;
        }
        if (orbiting) {
            Node *n = win->selectedNode();
            if (!n) return;
            QPointF total = e->position() - dragStart;
            n->camYaw = orbitStartYaw + total.x() * 0.5;
            n->camPitch = qBound(-89.0, orbitStartPitch + total.y() * 0.5, 89.0);
            win->touch();
            refreshItems();
            return;
        }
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
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (shapeDragging) {
            shapeDragging = false;
            QRectF r = QRectF(shapeStartCanvas, toCanvas(e->position())).normalized();
            if (r.width() > 2 && r.height() > 2) {
                win->snapshot();
                Node n; n.id = newId(); n.type = "shape";
                n.shapeKind = win->tool == TEllipse ? "ellipse" : "rect";
                n.name = n.shapeKind;
                n.x = r.x(); n.y = r.y(); n.shapeW = r.width(); n.shapeH = r.height();
                n.fill = win->color.name(QColor::HexArgb);
                n.shapeStroke = "#1e1e1e"; n.shapeStrokeW = 2;
                win->viewSym()->nodes.append(n);
                win->selected = n.id;
                win->wsChanged();
                win->refreshAll();
            } else update();
            return;
        }
        dragCorner = dragPoint = -1;
        if (markerDragging && dragMarkerIndex < 0) {
            QPointF c = toCanvas(e->position());
            QRectF r = QRectF(markerStartCanvas, c).normalized();
            bool isBox = r.width() > 4 / zoom && r.height() > 4 / zoom;
            win->snapshot();
            Node *holder = markerHolder(true);
            Marker m;
            m.id = newId();
            m.type = isBox ? "box" : "point";
            bool hasOrigin = false;
            for (auto &x : holder->markers) if (x.name == "origin") hasOrigin = true;
            m.name = !isBox && !hasOrigin ? "origin"
                     : (isBox ? "box" : "marker") + QString::number(holder->markers.size() + 1);
            bool ok = false;
            QTransform inv = holder->transform().inverted(&ok);
            QPointF tl = ok ? inv.map(r.topLeft()) : r.topLeft();
            m.x = tl.x(); m.y = tl.y();
            if (isBox) { m.w = r.width(); m.h = r.height(); }
            holder->markers.append(m);
            win->selected = holder->id;
            win->showMarkers = true;
            win->wsChanged();
            win->refreshAll();
        }
        if (orbiting) win->refreshNodeProps(); // preset label refresh
        dragging = panning = painting = orbiting = false;
        markerDragging = stampPainting = false;
        dragMarkerIndex = -1;
    }
    void dragEnterEvent(QDragEnterEvent *e) override {
        if (e->mimeData()->hasUrls() ||
            e->mimeData()->text().startsWith("photon-symbol:") ||
            e->mimeData()->text().startsWith("photon-color:"))
            e->acceptProposedAction();
    }
    void dropEvent(QDropEvent *e) override {
        if (e->mimeData()->text().startsWith("photon-color:")) {
            QColor c(e->mimeData()->text().mid(13));
            QPointF cpos = toCanvas(e->position());
            Node *picked = pickNode(cpos);
            if (picked && (picked->type == "fill" || picked->type == "shape" ||
                           picked->type == "text")) {
                win->snapshot();
                if (picked->type == "text") picked->textColor = c.name(QColor::HexArgb);
                else picked->fill = c.name(QColor::HexArgb);
                win->selected = picked->id;
                win->wsChanged();
                win->refreshAll();
            } else if (picked && picked->type == "group") {
                win->addFillLayer(c, picked->id);
            } else {
                win->addFillLayer(c);
            }
            e->acceptProposedAction();
            return;
        }
        if (e->mimeData()->text().startsWith("photon-symbol:")) {
            QString sid = e->mimeData()->text().mid(14);
            QPointF c = toCanvas(e->position());
            win->snapshot();
            QString err, iid;
            if (placeInstance(win->doc(), *win->viewSym(), sid, c.x(), c.y(), "", &err, &iid)) {
                win->selected = iid;
                win->wsChanged();
            } else {
                win->session().undoStack.removeLast();
                QMessageBox::warning(win, "photon-paint", err);
            }
            win->refreshAll();
            e->acceptProposedAction();
            return;
        }
        QStringList files;
        for (auto &url : e->mimeData()->urls())
            if (!url.toLocalFile().isEmpty()) files.append(url.toLocalFile());
        if (!files.isEmpty()) {
            MainWin::DropTarget target;
            target.kind = "canvas";
            target.canvasPos = toCanvas(e->position());
            Node *picked = pickNode(target.canvasPos);
            if (picked && picked->type == "group") target.groupId = picked->id;
            else if (Node *sel = win->selectedNode();
                     sel && sel->type == "group")
                target.groupId = sel->id;
            e->acceptProposedAction();
            win->handleFileDrop(files, mapToGlobal(e->position().toPoint()),
                                target, e->modifiers());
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
    if (sessionTabs == 1) s->streamGen++; // cancel stale decode jobs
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
            QStringList files;
            for (auto &url : de->mimeData()->urls())
                if (!url.toLocalFile().isEmpty()) files.append(url.toLocalFile());
            de->acceptProposedAction();
            DropTarget target;
            target.kind = "tabbar";
            target.tabIndex = tabWidget->tabBar()->tabAt(de->position().toPoint());
            handleFileDrop(files,
                           tabWidget->tabBar()->mapToGlobal(de->position().toPoint()),
                           target, de->modifiers());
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
    case Qt::Key_F8: convertSelectedToSymbol(); break;
    case Qt::Key_M: setTool(TMarker); break;
    case Qt::Key_S: setTool(TStamp); break;
    case Qt::Key_T: setTool(TText); break;
    case Qt::Key_R: setTool(TRect); break;
    case Qt::Key_O: setTool(TEllipse); break;
    case Qt::Key_P: setTool(TPoly); break;
    case Qt::Key_1: case Qt::Key_3: case Qt::Key_7: case Qt::Key_0: {
        // Blender-numpad-ish views on selected model/primitive
        Node *n = selectedNode();
        if (n && (n->type == "model" || n->type == "primitive")) {
            snapshot();
            n = selectedNode();
            applyCameraPreset(*n, e->key() == Qt::Key_1 ? "front"
                                  : e->key() == Qt::Key_3 ? "side"
                                  : e->key() == Qt::Key_7 ? "top"
                                                          : "isometric");
            touch(); refreshAll();
        }
        break;
    }
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (tool == TPoly) canvas->finishPoly();
        break;
    case Qt::Key_Escape:
        pendingPlaceSymbolId.clear();
        canvas->polyPoints.clear();
        canvas->update();
        if (playTimer->isActive()) playToggle();
        setStatus("");
        break;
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
    if (!ungroupNode(*viewSym(), n->id, &err, &doc())) {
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
QString MainWin::librarySymbolId() {
    if (!libraryList || !libraryList->currentItem()) return {};
    return libraryList->currentItem()->data(Qt::UserRole).toString();
}
void MainWin::setForeground(const QColor &c, bool remember) {
    if (!c.isValid()) return;
    color = c;
    if (colorBtn)
        colorBtn->setStyleSheet(QString("background:%1;color:%2")
                                    .arg(c.name(), c.lightness() < 128 ? "#fff" : "#000"));
    if (remember) {
        QString hex = c.name(QColor::HexArgb);
        recents.removeAll(hex);
        recents.prepend(hex);
        while (recents.size() > 12) recents.removeLast();
        QSettings().setValue("palette/recents", recents);
        refreshPalette();
    }
    wsChanged();
}
static QStringList defaultPalette() {
    return {"#1e1e1e", "#ffffff", "#c0392b", "#e67e22", "#f1c40f", "#27ae60",
            "#16a085", "#2980b9", "#8e44ad", "#d6336c", "#7f8c8d", "#b8b0a4",
            "#5a5348", "#2a3a5a", "#7bc94a", "#4a7bc9"};
}
QStringList MainWin::paletteColors() {
    if (!doc().palette.isEmpty()) return doc().palette;
    QStringList saved = QSettings().value("palette/colors").toStringList();
    return saved.isEmpty() ? defaultPalette() : saved;
}
void MainWin::savePalette(const QStringList &colors) {
    if (paletteInDoc && paletteInDoc->isChecked()) {
        snapshot();
        doc().palette = colors;
        touch();
    } else {
        if (!doc().palette.isEmpty()) { snapshot(); doc().palette.clear(); touch(); }
        QSettings().setValue("palette/colors", colors);
    }
    refreshPalette();
}
void MainWin::refreshPalette() {
    if (!paletteGrid) return;
    QLayoutItem *child;
    while ((child = paletteGrid->takeAt(0)) != nullptr) {
        if (child->widget()) { child->widget()->hide(); child->widget()->deleteLater(); }
        delete child;
    }
    if (paletteInDoc) {
        paletteInDoc->blockSignals(true);
        paletteInDoc->setChecked(!doc().palette.isEmpty());
        paletteInDoc->blockSignals(false);
    }
    int col = 0, row = 0;
    auto addSwatch = [&](const QColor &c, bool editable) {
        auto *sw = new Swatch(c, paletteBox);
        connect(sw, &QPushButton::clicked, this, [this, c]() { setForeground(c); });
        if (editable) {
            connect(sw, &QWidget::customContextMenuRequested, this,
                    [this, c](const QPoint &pos) {
                        QMenu menu(this);
                        menu.addAction("Edit…", this, [this, c]() {
                            QColor nc = QColorDialog::getColor(
                                c, this, "Colour", QColorDialog::ShowAlphaChannel);
                            if (!nc.isValid()) return;
                            QStringList colors = paletteColors();
                            int i = colors.indexOf(c.name(QColor::HexArgb));
                            if (i < 0) i = colors.indexOf(c.name());
                            if (i >= 0) colors[i] = nc.name(QColor::HexArgb);
                            savePalette(colors);
                        });
                        menu.addAction("Remove", this, [this, c]() {
                            QStringList colors = paletteColors();
                            colors.removeAll(c.name(QColor::HexArgb));
                            colors.removeAll(c.name());
                            savePalette(colors);
                        });
                        menu.exec(QCursor::pos());
                        Q_UNUSED(pos);
                    });
        }
        paletteGrid->addWidget(sw, row, col);
        if (++col >= 12) { col = 0; row++; }
    };
    for (auto &hex : paletteColors()) addSwatch(QColor(hex), true);
    if (!recents.isEmpty()) {
        col = 0; row++;
        for (auto &hex : recents) addSwatch(QColor(hex), false);
    }
    // colours used in doc (fill/shape/text/primitive), drag or click
    QSet<QString> used;
    std::function<void(const QVector<Node> &)> walk = [&](const QVector<Node> &ns) {
        for (auto &n : ns) {
            if (n.type == "fill" || n.type == "shape") used.insert(n.fill);
            if (n.type == "text") used.insert(n.textColor);
            if (n.type == "primitive") {
                used.insert(n.primColor);
                for (auto &f : n.faceColors) used.insert(f);
            }
            walk(n.children);
        }
    };
    for (auto &s : doc().symbols) walk(s.nodes);
    used.remove(""); used.remove("none");
    if (!used.isEmpty()) {
        col = 0; row++;
        QStringList sorted(used.begin(), used.end());
        sorted.sort();
        for (auto &hex : sorted.mid(0, 24)) addSwatch(QColor(hex), false);
    }
}
void MainWin::addFillLayer(const QColor &c, const QString &groupId,
                           const QString &afterId) {
    snapshot();
    Node n = makeFillNode(c.name(QColor::HexArgb), viewW(), viewH());
    Symbol *sym = viewSym();
    if (!groupId.isEmpty()) {
        if (Node *g = findNode(*sym, groupId); g && g->type == "group")
            g->children.append(n);
        else sym->nodes.append(n);
    } else if (!afterId.isEmpty()) {
        Node *parentGroup = nullptr;
        QVector<Node> *list = parentList(*sym, afterId, &parentGroup);
        if (!list) list = &sym->nodes;
        int at = int(list->size());
        for (int i = 0; i < list->size(); i++)
            if ((*list)[i].id == afterId) at = i + 1;
        list->insert(at, n);
    } else {
        sym->nodes.append(n);
    }
    selected = n.id;
    wsChanged();
    refreshAll();
    setStatus("fill layer " + c.name() + " (manifest only, no tiles)");
}
void MainWin::dropColorOnLayers(const QColor &c, int row) {
    if (row < 0 || row >= rows.size()) { addFillLayer(c); return; }
    Row target = rows[row];
    Node *n = findNode(*viewSym(), target.id);
    if (!n) { addFillLayer(c); return; }
    if (n->type == "group") { addFillLayer(c, target.id); return; }
    if (n->type == "fill" || n->type == "shape" || n->type == "text") {
        snapshot();
        n = findNode(*viewSym(), target.id);
        if (n->type == "text") n->textColor = c.name(QColor::HexArgb);
        else n->fill = c.name(QColor::HexArgb);
        selected = target.id;
        wsChanged();
        refreshAll();
        setStatus("recoloured " + n->name);
        return;
    }
    addFillLayer(c, {}, target.id);
}
void MainWin::addPrimitive(const QString &kind) {
    snapshot();
    Node n = makePrimitiveNode(kind);
    n.x = viewW() / 2 - n.modelW / 2;
    n.y = viewH() / 2 - n.modelH / 2;
    if (Node *sel = selectedNode(); sel && sel->type == "group")
        sel->children.append(n);
    else
        viewSym()->nodes.append(n);
    selected = n.id;
    wsChanged();
    refreshAll();
    setStatus(kind + " (Ctrl+drag to orbit)");
}
void MainWin::refreshLibrary() {
    if (!libraryList) return;
    QString keep = librarySymbolId();
    QString filter = librarySearch ? librarySearch->text().trimmed().toLower() : QString();
    libraryList->blockSignals(true);
    libraryList->clear();
    for (auto &sym : doc().symbols) {
        if (!filter.isEmpty() && !sym.name.toLower().contains(filter)) continue;
        int count = symbolInstanceCount(doc(), sym.id);
        QString label = QString("%1  %2x%3  ×%4%5")
                            .arg(sym.name).arg(sym.w).arg(sym.h).arg(count)
                            .arg(sym.id == doc().rootId ? "  [root]" : "");
        auto *item = new QListWidgetItem(label, libraryList);
        item->setData(Qt::UserRole, sym.id);
        item->setToolTip("Double-click: open tab. Drag to canvas or Place: instance");
        QString key = sym.id + "|" +
                      sha256Hex(QJsonDocument(sym.toJson()).toJson(QJsonDocument::Compact));
        auto it = thumbCache.find(key);
        if (it == thumbCache.end()) {
            QPixmap pm;
            if (sym.id == doc().rootId && !doc().preview.isNull() && !session().dirty) {
                // embedded preview: no tile decode for the root thumb
                pm = QPixmap::fromImage(doc().preview.scaled(
                    44, 44, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                thumbCache[key] = pm;
            } else if (!firstFrameDone) {
                // defer symbol thumb renders past first frame (photo boot)
                QImage img(44, 44, QImage::Format_RGBA8888);
                img.fill(QColor(70, 70, 76));
                pm = QPixmap::fromImage(img); // placeholder, not cached
                if (!thumbTimer) {
                    thumbTimer = new QTimer(this);
                    thumbTimer->setSingleShot(true);
                    connect(thumbTimer, &QTimer::timeout, this,
                            [this]() { refreshLibrary(); });
                }
            } else {
                // lazy thumb: cached tiles only, stream the rest, retry
                double scale = qMin(44.0 / qMax(1, sym.w), 44.0 / qMax(1, sym.h));
                scale = qMin(1.0, scale);
                QVector<LazyMissing> miss;
                LazyOptions lazy;
                lazy.viewport = QRectF(0, 0, sym.w, sym.h);
                lazy.missing = &miss;
                QVector<DrawItem> titems;
                collectItems(doc(), sym, QTransform::fromScale(scale, scale), 1.0,
                             {}, -1, 0, titems, nullptr, scale, &lazy);
                QImage img(qMax(1, int(sym.w * scale)), qMax(1, int(sym.h * scale)),
                           QImage::Format_RGBA8888);
                img.fill(Qt::transparent);
                QPainter tp(&img);
                tp.setRenderHint(QPainter::SmoothPixmapTransform);
                for (auto &ti : titems) {
                    if (ti.dataOnly) continue;
                    QImage layer = applyClipAlpha(applyFiltersCpu(ti.img, ti.filters), ti);
                    tp.save(); tp.setOpacity(ti.opacity);
                    tp.setCompositionMode(blendMode(ti.blend));
                    tp.setTransform(ti.xf); tp.drawImage(0, 0, layer); tp.restore();
                }
                tp.end();
                pm = QPixmap::fromImage(img);
                if (miss.isEmpty()) {
                    if (thumbCache.size() > 64) thumbCache.clear();
                    thumbCache[key] = pm;
                } else {
                    scheduleStream(miss);
                    if (!thumbTimer) {
                        thumbTimer = new QTimer(this);
                        thumbTimer->setSingleShot(true);
                        connect(thumbTimer, &QTimer::timeout, this,
                                [this]() { refreshLibrary(); });
                    }
                    if (!thumbTimer->isActive()) thumbTimer->start(400);
                }
            }
            item->setIcon(QIcon(pm));
            if (sym.id == keep) libraryList->setCurrentItem(item);
            continue;
        }
        item->setIcon(QIcon(it.value()));
        if (sym.id == keep) libraryList->setCurrentItem(item);
    }
    if (!libraryList->currentItem() && libraryList->count())
        libraryList->setCurrentRow(0);
    libraryList->blockSignals(false);
}
void MainWin::refreshMarkers() {
    if (!markerList) return;
    markerList->blockSignals(true);
    markerList->clear();
    std::function<void(const QVector<Node> &)> walk = [&](const QVector<Node> &nodes) {
        for (auto &n : nodes) {
            for (auto &m : n.markers) {
                auto *item = new QListWidgetItem(
                    QString("%1 [%2] %3,%4").arg(m.name, m.type)
                        .arg(int(m.x)).arg(int(m.y)), markerList);
                item->setData(Qt::UserRole, m.id);
                item->setData(Qt::UserRole + 1, n.id);
            }
            walk(n.children);
        }
    };
    if (Symbol *s = viewSym()) walk(s->nodes);
    markerList->blockSignals(false);
}
void MainWin::refreshInstanceProps() {
    if (!instanceBox || !instanceLayout) return;
    QLayoutItem *child;
    while ((child = instanceLayout->takeAt(0)) != nullptr) {
        if (child->widget()) {
            child->widget()->hide();
            child->widget()->setParent(nullptr);
            child->widget()->deleteLater();
        }
        if (child->layout()) {
            QLayoutItem *sub;
            while ((sub = child->layout()->takeAt(0)) != nullptr) {
                if (sub->widget()) {
                    sub->widget()->hide();
                    sub->widget()->setParent(nullptr);
                    sub->widget()->deleteLater();
                }
                delete sub;
            }
        }
        delete child;
    }
    Node *n = selectedNode();
    bool isInst = n && (n->type == "instance" || n->type == "stamp");
    instanceBox->setVisible(isInst);
    if (!isInst) return;
    const Symbol *target = doc().symbol(n->symbolId);
    auto *title = new QLabel(QString("%1: %2").arg(n->type, target ? target->name : "?"),
                             instanceBox);
    instanceLayout->addWidget(title);
    if (n->type == "instance" && target && !target->clips.isEmpty()) {
        auto *row = new QHBoxLayout();
        auto *clipCombo = new QComboBox(instanceBox);
        clipCombo->addItem("clip: none", "");
        for (auto &c : target->clips) clipCombo->addItem("clip: " + c.name, c.name);
        clipCombo->setCurrentIndex(qMax(0, clipCombo->findData(n->clipName)));
        QString nid = n->id;
        connect(clipCombo, &QComboBox::currentIndexChanged, this, [this, nid, clipCombo](int i) {
            if (Node *node = findNode(*viewSym(), nid)) {
                node->clipName = clipCombo->itemData(i).toString();
                node->clipFrame = 0;
                touch();
                canvas->refreshItems();
            }
        });
        row->addWidget(clipCombo, 1);
        auto *frameSpin = new QSpinBox(instanceBox);
        frameSpin->setRange(0, 999);
        frameSpin->setValue(n->clipFrame);
        frameSpin->setToolTip("Clip frame");
        connect(frameSpin, &QSpinBox::valueChanged, this, [this, nid](int v) {
            if (Node *node = findNode(*viewSym(), nid)) {
                node->clipFrame = v;
                touch();
                canvas->refreshItems();
            }
        });
        row->addWidget(frameSpin);
        auto *playBtn = new QPushButton(playTimer->isActive() ? "Pause" : "Play", instanceBox);
        connect(playBtn, &QPushButton::clicked, this, [this]() { playToggle(); });
        row->addWidget(playBtn);
        instanceLayout->addLayout(row);
    }
    if (target)
        for (auto &g : target->variantGroups) {
            auto *combo = new QComboBox(instanceBox);
            combo->addItem(g.name + ": default (" + g.def + ")", "");
            for (auto &opt : g.options) combo->addItem(g.name + "=" + opt, opt);
            combo->setCurrentIndex(qMax(0, combo->findData(n->variantChoices.value(g.name))));
            QString nid = n->id, gname = g.name;
            connect(combo, &QComboBox::currentIndexChanged, this,
                    [this, nid, gname, combo](int i) {
                        if (Node *node = findNode(*viewSym(), nid)) {
                            QString v = combo->itemData(i).toString();
                            if (v.isEmpty()) node->variantChoices.remove(gname);
                            else node->variantChoices[gname] = v;
                            touch();
                            canvas->refreshItems();
                        }
                    });
            instanceLayout->addWidget(combo);
        }
    if (n->type == "stamp") {
        auto *row = new QHBoxLayout();
        row->addWidget(new QLabel("Grid", instanceBox));
        QString nid = n->id;
        for (int axis = 0; axis < 2; axis++) {
            auto *spin = new QSpinBox(instanceBox);
            spin->setRange(1, 4096);
            spin->setValue(int(axis ? n->gridH : n->gridW));
            connect(spin, &QSpinBox::valueChanged, this, [this, nid, axis](int v) {
                if (Node *node = findNode(*viewSym(), nid)) {
                    if (axis) node->gridH = v; else node->gridW = v;
                    touch();
                    canvas->refreshItems();
                }
            });
            row->addWidget(spin);
        }
        instanceLayout->addLayout(row);
    }
    auto *row = new QHBoxLayout();
    auto *editBtn = new QPushButton("Edit symbol", instanceBox);
    connect(editBtn, &QPushButton::clicked, this, [this]() {
        if (Node *node = selectedNode()) openSymbolTab(node->symbolId);
    });
    row->addWidget(editBtn);
    auto *swapBtn = new QPushButton("Swap…", instanceBox);
    connect(swapBtn, &QPushButton::clicked, this, [this]() { swapSelectedDialog(); });
    row->addWidget(swapBtn);
    if (n->type == "instance") {
        auto *breakBtn = new QPushButton("Break apart", instanceBox);
        connect(breakBtn, &QPushButton::clicked, this, [this]() { breakApartSelected(); });
        row->addWidget(breakBtn);
    }
    instanceLayout->addLayout(row);
}
bool MainWin::hasVectorish() {
    for (auto &sym : doc().symbols) {
        std::function<bool(const QVector<Node> &)> walk =
            [&](const QVector<Node> &ns) {
                for (auto &n : ns) {
                    if (n.type == "text" || n.type == "shape" ||
                        n.type == "model" || n.type == "primitive" ||
                        n.type == "fill" || n.hasPersp || n.inheritAlpha)
                        return true;
                    if (walk(n.children)) return true;
                }
                return false;
            };
        if (walk(sym.nodes)) return true;
    }
    return false;
}
void MainWin::editTextDialog() {
    Node *n = selectedNode();
    if (!n || n->type != "text") return;
    QDialog dlg(this);
    dlg.setWindowTitle("Text");
    auto *v = new QVBoxLayout(&dlg);
    auto *edit = new QPlainTextEdit(n->text, &dlg);
    v->addWidget(edit);
    auto *row = new QHBoxLayout();
    auto *ok = new QPushButton("OK", &dlg);
    auto *cancel = new QPushButton("Cancel", &dlg);
    row->addWidget(ok); row->addWidget(cancel);
    v->addLayout(row);
    connect(ok, &QPushButton::clicked, &dlg, &QDialog::accept);
    connect(cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return;
    snapshot();
    if (Node *node = selectedNode(); node && node->type == "text") {
        node->text = edit->toPlainText();
        refreshTextLayout(doc(), *node);
    }
    refreshAll();
}
void MainWin::relinkFontDialog() {
    Node *n = selectedNode();
    if (!n || n->type != "text") return;
    QString f = QFileDialog::getOpenFileName(
        this, "Link font (referenced, not packed)", {},
        "Fonts (*.ttf *.otf *.ttc *.woff *.woff2);;All (*)");
    if (f.isEmpty()) return;
    snapshot();
    n = selectedNode();
    n->fontHash = fileSha256(f);
    if (!session().path.isEmpty()) {
        QString rel = QFileInfo(session().path).absoluteDir().relativeFilePath(
            QFileInfo(f).absoluteFilePath());
        n->fontPath = rel.startsWith("../..") ? f : rel;
    } else n->fontPath = f;
    refreshTextLayout(doc(), *n);
    refreshAll();
}
void MainWin::refreshNodeProps() {
    if (!nodeBox || !nodeLayout) return;
    QLayoutItem *child;
    while ((child = nodeLayout->takeAt(0)) != nullptr) {
        if (child->widget()) {
            child->widget()->hide();
            child->widget()->setParent(nullptr);
            child->widget()->deleteLater();
        }
        if (child->layout()) {
            QLayoutItem *sub;
            while ((sub = child->layout()->takeAt(0)) != nullptr) {
                if (sub->widget()) {
                    sub->widget()->hide();
                    sub->widget()->setParent(nullptr);
                    sub->widget()->deleteLater();
                }
                delete sub;
            }
        }
        delete child;
    }
    Node *n = selectedNode();
    bool show = n && (n->type == "text" || n->type == "shape" ||
                      (n->type != "marker" && n->type != "stamp"));
    nodeBox->setVisible(show);
    if (!show) return;
    QString nid = n->id;
    auto node = [this, nid]() { return findNode(*viewSym(), nid); };
    auto colorBtn = [&](const QString &label, const QString &cur,
                        std::function<void(Node *, const QString &)> apply) {
        auto *b = new QPushButton(label, nodeBox);
        QColor c(cur);
        if (c.isValid())
            b->setStyleSheet(QString("background:%1;color:%2")
                                 .arg(c.name(), c.lightness() < 128 ? "#fff" : "#000"));
        connect(b, &QPushButton::clicked, this, [this, node, apply, cur]() {
            QColor c = QColorDialog::getColor(QColor(cur), this, "Colour",
                                              QColorDialog::ShowAlphaChannel);
            if (!c.isValid()) return;
            snapshot();
            if (Node *nd = node()) apply(nd, c.name(QColor::HexArgb));
            refreshAll();
        });
        return b;
    };
    // camera quick options, shared by model + primitive
    auto cameraProps = [&](Node *cur) {
        auto *row = new QHBoxLayout();
        row->addWidget(new QLabel("Proj", nodeBox));
        auto *combo = new QComboBox(nodeBox);
        combo->addItems({"Custom", "Perspective", "Ortho", "Isometric",
                         "Dimetric", "Trimetric", "Cabinet", "Cavalier",
                         "Military", "Top", "Front", "Side", "Curvilinear"});
        QString preset = cameraPresetName(*cur);
        combo->setCurrentText(preset.isEmpty()
                                  ? "Custom"
                                  : preset[0].toUpper() + preset.mid(1));
        combo->setToolTip("Camera projection preset (keys 1/3/7/0: front/side/top/iso)");
        connect(combo, &QComboBox::currentTextChanged, this,
                [this, node](const QString &t) {
                    if (t == "Custom") return;
                    Node *nd = node();
                    if (!nd) return;
                    snapshot(); nd = node();
                    applyCameraPreset(*nd, t.toLower());
                    touch(); refreshAll();
                });
        row->addWidget(combo, 1);
        nodeLayout->addLayout(row);
        auto spinRow = [&](const QString &label, double val, int lo, int hi,
                           const QString &tip,
                           std::function<void(Node *, double)> apply) {
            auto *r = new QHBoxLayout();
            r->addWidget(new QLabel(label, nodeBox));
            auto *spin = new QSpinBox(nodeBox);
            spin->setRange(lo, hi); spin->setValue(int(std::round(val)));
            spin->setToolTip(tip); spin->setKeyboardTracking(false);
            connect(spin, &QSpinBox::valueChanged, this,
                    [this, node, apply](int v) {
                        Node *nd = node();
                        if (!nd) return;
                        snapshot(); nd = node(); apply(nd, v);
                        touch(); canvas->refreshItems(); refreshNodeProps();
                    });
            r->addWidget(spin, 1);
            nodeLayout->addLayout(r);
        };
        auto dSpinRow = [&](const QString &label, double val, double lo,
                            double hi, double step, const QString &tip,
                            std::function<void(Node *, double)> apply) {
            auto *r = new QHBoxLayout();
            r->addWidget(new QLabel(label, nodeBox));
            auto *spin = new QDoubleSpinBox(nodeBox);
            spin->setRange(lo, hi); spin->setSingleStep(step);
            spin->setDecimals(2); spin->setValue(val);
            spin->setToolTip(tip); spin->setKeyboardTracking(false);
            connect(spin, &QDoubleSpinBox::valueChanged, this,
                    [this, node, apply](double v) {
                        Node *nd = node();
                        if (!nd) return;
                        snapshot(); nd = node(); apply(nd, v);
                        touch(); canvas->refreshItems(); refreshNodeProps();
                    });
            r->addWidget(spin, 1);
            nodeLayout->addLayout(r);
        };
        spinRow("Yaw", cur->camYaw, -360, 360,
                "Camera yaw (Ctrl+drag canvas to orbit)",
                [](Node *nd, double v) { nd->camYaw = v; });
        spinRow("Pitch", cur->camPitch, -90, 90, "Camera pitch",
                [](Node *nd, double v) { nd->camPitch = v; });
        if (cur->camProjection == "perspective" ||
            cur->camProjection == "curvilinear")
            spinRow("FOV", cur->camFov, 5, 120, "Camera field of view",
                    [](Node *nd, double v) { nd->camFov = v; });
        if (cur->camProjection == "oblique") {
            dSpinRow("Obl angle", cur->obliqueAngle, -180, 180, 5,
                     "Oblique depth-axis angle (deg)",
                     [](Node *nd, double v) { nd->obliqueAngle = v; });
            dSpinRow("Obl scale", cur->obliqueScale, 0, 2, 0.05,
                     "Oblique depth foreshortening (cabinet 0.5, cavalier 1)",
                     [](Node *nd, double v) { nd->obliqueScale = v; });
        }
        if (cur->camProjection == "curvilinear")
            dSpinRow("Curve", cur->camCurve, 0, 1, 0.05,
                     "Curvilinear strength (radial remap)",
                     [](Node *nd, double v) { nd->camCurve = v; });
        spinRow("Light", cur->lightYaw, -360, 360, "Light yaw",
                [](Node *nd, double v) { nd->lightYaw = v; });
    };
    if (n->type == "text") {
        auto *edit = new QLineEdit(n->text, nodeBox);
        edit->setToolTip("Text (double-click canvas for multiline)");
        connect(edit, &QLineEdit::editingFinished, this, [this, node, edit]() {
            if (Node *nd = node(); nd && nd->text != edit->text()) {
                snapshot();
                nd = node();
                nd->text = edit->text();
                refreshTextLayout(doc(), *nd);
                refreshAll();
            }
        });
        nodeLayout->addWidget(edit);
        auto *famRow = new QHBoxLayout();
        auto *fam = new QComboBox(nodeBox);
        fam->setEditable(true);
        fam->addItems(QFontDatabase::families());
        fam->setCurrentText(n->fontFamily);
        fam->setToolTip("Font family (referenced, not packed)");
        connect(fam, &QComboBox::currentTextChanged, this, [this, node](const QString &t) {
            if (Node *nd = node(); nd && nd->fontFamily != t) {
                snapshot();
                nd = node();
                nd->fontFamily = t;
                refreshTextLayout(doc(), *nd);
                touch();
                canvas->refreshItems();
                refreshNodeProps();
            }
        });
        famRow->addWidget(fam, 1);
        auto *style = new QComboBox(nodeBox);
        style->addItems({"Regular", "Bold", "Italic", "Bold Italic"});
        style->setCurrentText(n->fontStyle);
        connect(style, &QComboBox::currentTextChanged, this, [this, node](const QString &t) {
            if (Node *nd = node(); nd && nd->fontStyle != t) {
                snapshot();
                nd = node();
                nd->fontStyle = t;
                refreshTextLayout(doc(), *nd);
                refreshAll();
            }
        });
        famRow->addWidget(style);
        nodeLayout->addLayout(famRow);
        auto *row = new QHBoxLayout();
        auto *size = new QSpinBox(nodeBox);
        size->setRange(4, 1024); size->setValue(int(n->fontSize));
        size->setToolTip("Font size px");
        size->setKeyboardTracking(false);
        connect(size, &QSpinBox::valueChanged, this, [this, node](int v) {
            if (Node *nd = node(); nd && int(nd->fontSize) != v) {
                snapshot();
                nd = node();
                nd->fontSize = v;
                refreshTextLayout(doc(), *nd);
                touch();
                canvas->refreshItems();
            }
        });
        row->addWidget(size);
        auto *align = new QComboBox(nodeBox);
        align->addItems({"left", "center", "right"});
        align->setCurrentText(n->align);
        connect(align, &QComboBox::currentTextChanged, this, [this, node](const QString &t) {
            if (Node *nd = node()) {
                snapshot(); nd = node(); nd->align = t;
                refreshTextLayout(doc(), *nd); refreshAll();
            }
        });
        row->addWidget(align);
        auto *anchor = new QComboBox(nodeBox);
        anchor->addItems({"tl", "tc", "tr", "ml", "mc", "mr", "bl", "bc", "br"});
        anchor->setCurrentText(n->anchor);
        anchor->setToolTip("Anchor point");
        connect(anchor, &QComboBox::currentTextChanged, this, [this, node](const QString &t) {
            if (Node *nd = node()) {
                snapshot(); nd = node(); nd->anchor = t;
                refreshTextLayout(doc(), *nd); refreshAll();
            }
        });
        row->addWidget(anchor);
        row->addWidget(colorBtn("Colour", n->textColor,
                                [](Node *nd, const QString &c) { nd->textColor = c; }));
        nodeLayout->addLayout(row);
        auto *row2 = new QHBoxLayout();
        auto *boxW = new QSpinBox(nodeBox);
        boxW->setRange(0, 8192); boxW->setValue(int(n->boxW));
        boxW->setToolTip("Wrap box width (0 = no wrap)");
        boxW->setKeyboardTracking(false);
        connect(boxW, &QSpinBox::valueChanged, this, [this, node](int v) {
            if (Node *nd = node()) {
                snapshot(); nd = node(); nd->boxW = v;
                refreshTextLayout(doc(), *nd); touch(); canvas->refreshItems();
            }
        });
        row2->addWidget(new QLabel("Box", nodeBox));
        row2->addWidget(boxW);
        auto *stroke = new QSpinBox(nodeBox);
        stroke->setRange(0, 64); stroke->setValue(int(n->textStrokeW));
        stroke->setToolTip("Text stroke width");
        stroke->setKeyboardTracking(false);
        connect(stroke, &QSpinBox::valueChanged, this, [this, node](int v) {
            if (Node *nd = node()) {
                snapshot(); nd = node(); nd->textStrokeW = v;
                touch(); canvas->refreshItems();
            }
        });
        row2->addWidget(new QLabel("Stroke", nodeBox));
        row2->addWidget(stroke);
        nodeLayout->addLayout(row2);
        FontResolution fr = resolveFont(doc(), *n);
        auto *status = new QLabel(
            fr.missing ? QString("font missing: %1 → %2 (%3)")
                             .arg(n->fontFamily, fr.familyUsed, fr.status)
                       : QString("font: %1 (%2)").arg(fr.familyUsed, fr.status),
            nodeBox);
        status->setWordWrap(true);
        if (fr.missing) status->setStyleSheet("color:#e8a33d");
        nodeLayout->addWidget(status);
        auto *linkBtn = new QPushButton("Link font…", nodeBox);
        linkBtn->setToolTip("Reference a font file by path; never packed into the .ppaint");
        connect(linkBtn, &QPushButton::clicked, this, [this]() { relinkFontDialog(); });
        nodeLayout->addWidget(linkBtn);
    }
    if (n->type == "shape") {
        auto *row = new QHBoxLayout();
        auto *kind = new QComboBox(nodeBox);
        kind->addItems({"rect", "rounded", "ellipse", "polygon", "polyline", "path"});
        kind->setCurrentText(n->shapeKind);
        connect(kind, &QComboBox::currentTextChanged, this, [this, node](const QString &t) {
            if (Node *nd = node()) { snapshot(); nd = node(); nd->shapeKind = t; refreshAll(); }
        });
        row->addWidget(kind);
        auto *tag = new QComboBox(nodeBox);
        tag->setEditable(true);
        tag->addItems({"none", "hitbox", "spawn", "placement", "trigger", "collision"});
        tag->setCurrentText(n->semanticTag);
        tag->setToolTip("Semantic tag; tagged areas export as data");
        connect(tag, &QComboBox::currentTextChanged, this, [this, node](const QString &t) {
            if (Node *nd = node(); nd && nd->semanticTag != t) {
                snapshot(); nd = node(); nd->semanticTag = t;
                if (t != "none" && nd->exportMode == "inherit") nd->exportMode = "data";
                refreshAll();
            }
        });
        row->addWidget(tag);
        auto *mode = new QComboBox(nodeBox);
        mode->addItems({"filled", "outline", "both"});
        mode->setCurrentText(n->shapeMode);
        mode->setToolTip("Filled, outline, or both — nothing fancier");
        connect(mode, &QComboBox::currentTextChanged, this, [this, node](const QString &t) {
            if (Node *nd = node()) { snapshot(); nd = node(); nd->shapeMode = t; refreshAll(); }
        });
        row->addWidget(mode);
        nodeLayout->addLayout(row);
        auto *row2 = new QHBoxLayout();
        row2->addWidget(colorBtn("Fill", n->fill == "none" ? "#3a7bd5" : n->fill,
                                 [](Node *nd, const QString &c) { nd->fill = c; }));
        row2->addWidget(colorBtn("Fill2", n->fill2.isEmpty() ? "#ffffff" : n->fill2,
                                 [](Node *nd, const QString &c) { nd->fill2 = c; }));
        row2->addWidget(colorBtn("Outline", n->shapeStroke == "none" ? "#1e1e1e" : n->shapeStroke,
                                 [](Node *nd, const QString &c) { nd->shapeStroke = c; }));
        auto *sw = new QSpinBox(nodeBox);
        sw->setRange(0, 128); sw->setValue(int(n->shapeStrokeW));
        sw->setToolTip("Outline width");
        sw->setKeyboardTracking(false);
        connect(sw, &QSpinBox::valueChanged, this, [this, node](int v) {
            if (Node *nd = node()) {
                snapshot(); nd = node(); nd->shapeStrokeW = v;
                touch(); canvas->refreshItems();
            }
        });
        row2->addWidget(sw);
        nodeLayout->addLayout(row2);
    }
    if (n->type == "model") {
        ModelInfo mi = modelInfo(doc(), *n);
        auto *status = new QLabel(
            mi.missing ? QString("model missing: %1").arg(n->modelPath)
            : mi.hashMismatch ? QString("model changed on disk: %1").arg(n->modelPath)
            : QString("%1 · %2 tris%3").arg(n->modelPath).arg(mi.triCount)
                  .arg(mi.unsupported.isEmpty()
                           ? "" : " · " + mi.unsupported.join(", ")),
            nodeBox);
        status->setWordWrap(true);
        if (mi.missing || mi.hashMismatch)
            status->setStyleSheet("color:#e8a33d");
        nodeLayout->addWidget(status);
        cameraProps(n);
        auto *btnRow = new QHBoxLayout();
        auto *relinkBtn = new QPushButton("Relink…", nodeBox);
        relinkBtn->setToolTip("Reference a model file by path; never packed");
        connect(relinkBtn, &QPushButton::clicked, this, [this]() {
            QString f = QFileDialog::getOpenFileName(
                this, "Relink model (referenced, not packed)", {},
                "Models (*.obj *.gltf *.glb);;All (*)");
            if (f.isEmpty()) return;
            snapshot();
            QString e;
            if (Node *sel = selectedNode(); sel && !relinkModel(doc(), *sel, f, &e))
                QMessageBox::warning(this, "photon-paint", e);
            refreshAll();
        });
        btnRow->addWidget(relinkBtn);
        auto *framesBtn = new QPushButton("Turntable…", nodeBox);
        framesBtn->setToolTip("Export 8-frame yaw sweep strip + manifest");
        connect(framesBtn, &QPushButton::clicked, this, [this]() {
            Node *sel = selectedNode();
            if (!sel) return;
            QString path = QFileDialog::getSaveFileName(
                this, "Turntable strip", sel->name + "-turntable.png",
                "PNG (*.png)");
            if (path.isEmpty()) return;
            QString e;
            if (!exportModelFrames(doc(), *sel, 8, path, &e))
                QMessageBox::warning(this, "photon-paint", e);
            else setStatus("turntable: " + path);
        });
        btnRow->addWidget(framesBtn);
        nodeLayout->addLayout(btnRow);
    }
    if (n->type == "primitive") {
        auto *row = new QHBoxLayout();
        auto *kind = new QComboBox(nodeBox);
        kind->addItems({"box", "sphere", "cylinder", "cone"});
        kind->setCurrentText(n->primKind);
        connect(kind, &QComboBox::currentTextChanged, this, [this, node](const QString &t) {
            if (Node *nd = node()) { snapshot(); nd = node(); nd->primKind = t; refreshAll(); }
        });
        row->addWidget(kind);
        row->addWidget(colorBtn("Colour", n->primColor, [](Node *nd, const QString &c) {
            nd->primColor = c; nd->faceColors.clear();
        }));
        auto *framesBtn = new QPushButton("Turntable…", nodeBox);
        framesBtn->setToolTip("Export 8-frame yaw sweep strip + manifest");
        connect(framesBtn, &QPushButton::clicked, this, [this]() {
            Node *sel = selectedNode();
            if (!sel) return;
            QString path = QFileDialog::getSaveFileName(
                this, "Turntable strip", sel->name + "-turntable.png", "PNG (*.png)");
            if (path.isEmpty()) return;
            QString e;
            if (!exportModelFrames(doc(), *sel, 8, path, &e))
                QMessageBox::warning(this, "photon-paint", e);
            else setStatus("turntable: " + path);
        });
        row->addWidget(framesBtn);
        nodeLayout->addLayout(row);
        auto dimSpin = [&](const QString &label, double val,
                           std::function<void(Node *, double)> apply) {
            auto *spin = new QDoubleSpinBox(nodeBox);
            spin->setRange(0.05, 100);
            spin->setDecimals(2);
            spin->setSingleStep(0.1);
            spin->setValue(val);
            spin->setToolTip(label + " (world units; Shift+drag canvas scales node)");
            spin->setKeyboardTracking(false);
            connect(spin, &QDoubleSpinBox::valueChanged, this,
                    [this, node, apply](double v) {
                        Node *nd = node();
                        if (!nd) return;
                        snapshot(); nd = node(); apply(nd, v);
                        touch(); canvas->refreshItems();
                    });
            return spin;
        };
        auto *dimRow = new QHBoxLayout();
        dimRow->addWidget(new QLabel("W/H/D", nodeBox));
        dimRow->addWidget(dimSpin("Width", n->primW,
                                  [](Node *nd, double v) { nd->primW = v; }));
        dimRow->addWidget(dimSpin("Height", n->primH,
                                  [](Node *nd, double v) { nd->primH = v; }));
        dimRow->addWidget(dimSpin("Depth", n->primD,
                                  [](Node *nd, double v) { nd->primD = v; }));
        nodeLayout->addLayout(dimRow);
        if (n->primKind == "box") {
            auto *faceRow = new QHBoxLayout();
            QStringList labels = {"R", "L", "Top", "Bot", "Front", "Back"};
            for (int i = 0; i < 6; i++) {
                QString cur = i < n->faceColors.size() && !n->faceColors[i].isEmpty()
                                  ? n->faceColors[i] : n->primColor;
                faceRow->addWidget(colorBtn(labels[i], cur,
                    [i](Node *nd, const QString &c) {
                        while (nd->faceColors.size() < 6)
                            nd->faceColors.append(nd->primColor);
                        nd->faceColors[i] = c;
                    }));
            }
            nodeLayout->addLayout(faceRow);
        }
        auto checkRow = [&](const QString &label, bool val, const QString &tip,
                            std::function<void(Node *, bool)> apply) {
            auto *cb = new QCheckBox(label, nodeBox);
            cb->setChecked(val);
            cb->setToolTip(tip);
            connect(cb, &QCheckBox::toggled, this, [this, node, apply](bool on) {
                Node *nd = node();
                if (!nd) return;
                snapshot(); nd = node(); apply(nd, on);
                touch(); canvas->refreshItems();
            });
            return cb;
        };
        auto *chkRow = new QHBoxLayout();
        chkRow->addWidget(checkRow("Flipped", n->primFlipped,
            "Render inside faces (room interior / dome)",
            [](Node *nd, bool on) { nd->primFlipped = on; }));
        if (n->primKind == "box")
            chkRow->addWidget(checkRow("Hide front", n->primHideFront,
                "Skip front face (dollhouse room view)",
                [](Node *nd, bool on) { nd->primHideFront = on; }));
        chkRow->addWidget(checkRow("Edges", n->primEdges, "Edge overlay lines",
            [](Node *nd, bool on) { nd->primEdges = on; }));
        if (n->primKind != "box")
            chkRow->addWidget(checkRow("Smooth", n->primSmooth, "Smooth shading",
                [](Node *nd, bool on) { nd->primSmooth = on; }));
        nodeLayout->addLayout(chkRow);
        if (n->primKind != "box") {
            auto *segRow = new QHBoxLayout();
            segRow->addWidget(new QLabel("Seg/Rings", nodeBox));
            auto segSpin = [&](int val, std::function<void(Node *, int)> apply) {
                auto *spin = new QSpinBox(nodeBox);
                spin->setRange(3, 256); spin->setValue(val);
                spin->setKeyboardTracking(false);
                connect(spin, &QSpinBox::valueChanged, this,
                        [this, node, apply](int v) {
                            Node *nd = node();
                            if (!nd) return;
                            snapshot(); nd = node(); apply(nd, v);
                            touch(); canvas->refreshItems();
                        });
                return spin;
            };
            segRow->addWidget(segSpin(n->primSegments,
                                      [](Node *nd, int v) { nd->primSegments = v; }));
            segRow->addWidget(segSpin(n->primRings,
                                      [](Node *nd, int v) { nd->primRings = v; }));
            nodeLayout->addLayout(segRow);
        }
        cameraProps(n);
    }
    if (n->type == "fill") {
        auto *row = new QHBoxLayout();
        row->addWidget(colorBtn("Colour", n->fill,
                                [](Node *nd, const QString &c) { nd->fill = c; }));
        row->addWidget(colorBtn("Fill2", n->fill2.isEmpty() ? "#ffffff" : n->fill2,
                                [](Node *nd, const QString &c) { nd->fill2 = c; }));
        auto *noGrad = new QPushButton("No grad", nodeBox);
        connect(noGrad, &QPushButton::clicked, this, [this, node]() {
            if (Node *nd = node(); nd && !nd->fill2.isEmpty()) {
                snapshot(); nd = node(); nd->fill2.clear(); refreshAll();
            }
        });
        row->addWidget(noGrad);
        nodeLayout->addLayout(row);
        auto *sizeRow = new QHBoxLayout();
        sizeRow->addWidget(new QLabel("Size", nodeBox));
        auto sizeSpin = [&](double val, std::function<void(Node *, double)> apply) {
            auto *spin = new QSpinBox(nodeBox);
            spin->setRange(1, 16384); spin->setValue(int(val));
            spin->setKeyboardTracking(false);
            connect(spin, &QSpinBox::valueChanged, this,
                    [this, node, apply](int v) {
                        Node *nd = node();
                        if (!nd) return;
                        snapshot(); nd = node(); apply(nd, v);
                        touch(); canvas->refreshItems();
                    });
            return spin;
        };
        sizeRow->addWidget(sizeSpin(n->shapeW,
                                    [](Node *nd, double v) { nd->shapeW = v; }));
        sizeRow->addWidget(sizeSpin(n->shapeH,
                                    [](Node *nd, double v) { nd->shapeH = v; }));
        nodeLayout->addLayout(sizeRow);
    }
    // alpha: inherit (clipping) + lock + paintable mask, any visual node
    {
        auto *row = new QHBoxLayout();
        auto *inherit = new QCheckBox("Inherit α", nodeBox);
        inherit->setChecked(n->inheritAlpha);
        inherit->setToolTip("Clip to alpha of everything below in this group/symbol (Krita inherit alpha)");
        connect(inherit, &QCheckBox::toggled, this, [this, node](bool on) {
            Node *nd = node();
            if (!nd) return;
            snapshot(); nd = node(); nd->inheritAlpha = on;
            touch(); refreshLayers(); canvas->refreshItems();
        });
        row->addWidget(inherit);
        auto *lock = new QCheckBox("Lock α", nodeBox);
        lock->setChecked(n->alphaLock);
        lock->setToolTip("Preserve transparency: brush/fill only touch existing alpha");
        lock->setEnabled(n->type == "raster");
        connect(lock, &QCheckBox::toggled, this, [this, node](bool on) {
            Node *nd = node();
            if (!nd) return;
            snapshot(); nd = node(); nd->alphaLock = on;
            touch(); refreshLayers();
        });
        row->addWidget(lock);
        if (!n->maskTiles.isEmpty()) {
            auto *thumb = new QLabel(nodeBox);
            thumb->setPixmap(QPixmap::fromImage(maskThumbnail(doc(), *n, 28)));
            thumb->setToolTip(n->maskEnabled ? "Layer mask (white = reveal)"
                                             : "Layer mask (disabled)");
            row->addWidget(thumb);
        }
        nodeLayout->addLayout(row);
        auto *maskRow = new QHBoxLayout();
        auto maskBtn = [&](const QString &label, const QString &tip, auto fn) {
            auto *b = new QPushButton(label, nodeBox);
            b->setToolTip(tip);
            connect(b, &QPushButton::clicked, this, fn);
            maskRow->addWidget(b);
            return b;
        };
        if (n->maskTiles.isEmpty()) {
            maskBtn("Add mask", "Paintable layer mask (white = reveal)", [this, node]() {
                Node *nd = node();
                if (!nd) return;
                snapshot(); nd = node();
                QString e; maskOp(doc(), *nd, "add", 255, &e);
                paintMask = true;
                refreshAll();
                setStatus("mask: Brush hides, Erase reveals, Fill fills grey");
            });
        } else {
            auto *paintBtn = maskBtn("Paint mask", "Brush hides, Erase reveals, Fill fills with foreground grey",
                [this]() {
                    paintMask = !paintMask;
                    refreshNodeProps();
                    setStatus(paintMask ? "mask paint on" : "mask paint off");
                });
            paintBtn->setCheckable(true);
            paintBtn->setChecked(paintMask);
            maskBtn("Invert", "Invert mask", [this, node]() {
                Node *nd = node();
                if (!nd) return;
                snapshot(); nd = node();
                QString e; maskOp(doc(), *nd, "invert", 255, &e);
                refreshAll();
            });
            maskBtn(n->maskEnabled ? "Disable" : "Enable", "Toggle mask", [this, node]() {
                Node *nd = node();
                if (!nd) return;
                snapshot(); nd = node();
                QString e;
                maskOp(doc(), *nd, nd->maskEnabled ? "disable" : "enable", 255, &e);
                refreshAll();
            });
            maskBtn("Clear", "Mask all white (reveal all)", [this, node]() {
                Node *nd = node();
                if (!nd) return;
                snapshot(); nd = node();
                QString e; maskOp(doc(), *nd, "clear", 255, &e);
                refreshAll();
            });
            maskBtn("Remove", "Delete mask", [this, node]() {
                Node *nd = node();
                if (!nd) return;
                snapshot(); nd = node();
                QString e; maskOp(doc(), *nd, "remove", 255, &e);
                paintMask = false;
                refreshAll();
            });
        }
        nodeLayout->addLayout(maskRow);
    }
    // perspective (any visual node): tilt spins + drag orange corners
    {
        auto *row = new QHBoxLayout();
        row->addWidget(new QLabel("Persp", nodeBox));
        auto tiltSpin = [&](const QString &tip, double val, int axis) {
            auto *spin = new QSpinBox(nodeBox);
            spin->setRange(-80, 80);
            spin->setValue(int(val));
            spin->setToolTip(tip);
            spin->setKeyboardTracking(false);
            connect(spin, &QSpinBox::valueChanged, this, [this, node, axis](int v) {
                Node *nd = node();
                if (!nd) return;
                snapshot();
                nd = node();
                double tx = axis == 0 ? v : nd->tiltX;
                double ty = axis == 1 ? v : nd->tiltY;
                QString e;
                if (tx == 0 && ty == 0 && !nd->hasPersp) { /* stay flat */ }
                else setPerspective(doc(), *nd, tx, ty, nd->perspDist, &e);
                touch();
                canvas->refreshItems();
            });
            return spin;
        };
        row->addWidget(tiltSpin("Tilt X degrees", n->tiltX, 0));
        row->addWidget(tiltSpin("Tilt Y degrees", n->tiltY, 1));
        auto *dist = new QSpinBox(nodeBox);
        dist->setRange(100, 8000);
        dist->setValue(int(n->perspDist));
        dist->setToolTip("Perspective distance");
        dist->setKeyboardTracking(false);
        connect(dist, &QSpinBox::valueChanged, this, [this, node](int v) {
            Node *nd = node();
            if (!nd || !nd->hasPersp) return;
            snapshot();
            nd = node();
            QString e;
            setPerspective(doc(), *nd, nd->tiltX, nd->tiltY, v, &e);
            touch();
            canvas->refreshItems();
        });
        row->addWidget(dist);
        auto *reset = new QPushButton("Reset", nodeBox);
        reset->setToolTip("Clear perspective. Drag orange corners on canvas to warp directly");
        connect(reset, &QPushButton::clicked, this, [this, node]() {
            if (Node *nd = node(); nd && nd->hasPersp) {
                snapshot(); nd = node(); clearPerspective(*nd); refreshAll();
            }
        });
        row->addWidget(reset);
        nodeLayout->addLayout(row);
    }
}
void MainWin::convertSelectedToSymbol() {
    QStringList ids;
    for (auto *item : layerList->selectedItems()) ids.append(item->data(Qt::UserRole).toString());
    if (ids.isEmpty() && !selected.isEmpty()) ids.append(selected);
    if (ids.isEmpty()) { setStatus("select layer(s) to convert"); return; }
    Node *first = findNode(*viewSym(), ids[0]);
    bool ok = false;
    QString name = QInputDialog::getText(this, "Convert to symbol", "Name",
                                         QLineEdit::Normal, first ? first->name : "symbol", &ok);
    if (!ok || name.trimmed().isEmpty()) return;
    bool wasDirty = session().dirty;
    snapshot();
    QString err, sid, iid;
    if (!convertToSymbol(doc(), *viewSym(), ids, name, &err, &sid, &iid)) {
        session().undoStack.removeLast();
        session().dirty = wasDirty;
        refreshTabLabels();
        QMessageBox::warning(this, "photon-paint", err);
        return;
    }
    selected = iid;
    wsChanged();
    refreshAll();
    const Symbol *s = doc().symbol(sid);
    setStatus(QString("symbol %1 %2x%3 (origin = selection bounds top-left)")
                  .arg(s ? s->name : name).arg(s ? s->w : 0).arg(s ? s->h : 0));
}
void MainWin::newSymbolDialog() {
    QDialog dlg(this);
    dlg.setWindowTitle("New symbol");
    auto *form = new QFormLayout(&dlg);
    auto *nameEdit = new QLineEdit(uniqueSymbolName(doc(), "symbol"), &dlg);
    auto *sizeEdit = new QLineEdit("256x256", &dlg);
    form->addRow("Name", nameEdit);
    form->addRow("Size", sizeEdit);
    auto *btns = new QHBoxLayout();
    auto *okBtn = new QPushButton("Create", &dlg);
    auto *cancelBtn = new QPushButton("Cancel", &dlg);
    btns->addWidget(okBtn); btns->addWidget(cancelBtn);
    form->addRow(btns);
    connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return;
    auto parts = sizeEdit->text().split('x');
    int w = parts.value(0).toInt(), h = parts.value(1).toInt();
    if (w <= 0 || h <= 0) { QMessageBox::warning(this, "photon-paint", "bad size"); return; }
    snapshot();
    Symbol *s = createSymbol(doc(), nameEdit->text(), w, h);
    QString sid = s->id;
    refreshAll();
    openSymbolTab(sid);
}
void MainWin::placeLibrarySymbol() {
    QString sid = librarySymbolId();
    if (sid.isEmpty()) { setStatus("select a symbol in the library"); return; }
    pendingPlaceSymbolId = sid;
    setStatus("click canvas to place instance (Esc cancels)");
    canvas->setFocus();
}
void MainWin::duplicateLibrarySymbol() {
    QString sid = librarySymbolId();
    if (sid.isEmpty()) return;
    snapshot();
    Symbol *copy = duplicateSymbol(doc(), sid);
    if (!copy) { session().undoStack.removeLast(); return; }
    QString cid = copy->id;
    refreshAll();
    for (int i = 0; i < libraryList->count(); i++)
        if (libraryList->item(i)->data(Qt::UserRole).toString() == cid)
            libraryList->setCurrentRow(i);
}
void MainWin::deleteLibrarySymbol() {
    QString sid = librarySymbolId();
    const Symbol *s = doc().symbol(sid);
    if (!s) return;
    int count = symbolInstanceCount(doc(), sid);
    bool deleteInstances = false;
    if (count > 0) {
        auto btn = QMessageBox::question(
            this, "Delete symbol",
            QString("%1 has %2 instance(s). Delete symbol and its instances?")
                .arg(s->name).arg(count),
            QMessageBox::Yes | QMessageBox::No);
        if (btn != QMessageBox::Yes) return;
        deleteInstances = true;
    }
    snapshot();
    QString err;
    if (!deleteSymbol(doc(), sid, deleteInstances, &err)) {
        session().undoStack.removeLast();
        QMessageBox::warning(this, "photon-paint", err);
        return;
    }
    // close symbol tabs viewing the deleted symbol (same session)
    auto sess = tab().s;
    for (int i = tabs.size() - 1; i >= 0; i--) {
        int sessionTabs = 0;
        for (auto &t : tabs) if (t.s == sess) sessionTabs++;
        if (tabs[i].s == sess && tabs[i].symbolId == sid && sessionTabs > 1)
            closeTab(i);
    }
    refreshAll();
}
void MainWin::renameLibrarySymbol() {
    QString sid = librarySymbolId();
    const Symbol *s = doc().symbol(sid);
    if (!s) return;
    bool ok = false;
    QString name = QInputDialog::getText(this, "Rename symbol", "Name",
                                         QLineEdit::Normal, s->name, &ok);
    if (!ok || name.trimmed().isEmpty()) return;
    snapshot();
    QString err;
    if (!renameSymbol(doc(), sid, name, &err)) {
        session().undoStack.removeLast();
        QMessageBox::warning(this, "photon-paint", err);
        return;
    }
    refreshAll();
}
void MainWin::exportLibrarySymbol() {
    QString sid = librarySymbolId();
    const Symbol *s = doc().symbol(sid);
    if (!s) return;
    QString path = QFileDialog::getSaveFileName(this, "Export symbol", s->name + ".png",
                                                "PNG (*.png);;WebP (*.webp)");
    if (path.isEmpty()) return;
    QImage img = renderSymbolCpu(doc(), *s);
    QString err;
    if (!saveImageFile(img, path, 90, &err)) QMessageBox::warning(this, "photon-paint", err);
    else setStatus("exported " + path);
}
void MainWin::breakApartSelected() {
    Node *n = selectedNode();
    if (!n || n->type != "instance") { setStatus("select an instance"); return; }
    bool wasDirty = session().dirty;
    snapshot();
    QString err, gid;
    if (!breakApartInstance(doc(), *viewSym(), n->id, &err, &gid)) {
        session().undoStack.removeLast();
        session().dirty = wasDirty;
        refreshTabLabels();
        QMessageBox::warning(this, "photon-paint", err);
        return;
    }
    selected = gid;
    wsChanged();
    refreshAll();
}
void MainWin::swapSelectedDialog() {
    Node *n = selectedNode();
    if (!n || (n->type != "instance" && n->type != "stamp")) {
        setStatus("select an instance");
        return;
    }
    QStringList names;
    for (auto &s : doc().symbols) names.append(s.name);
    bool ok = false;
    QString name = QInputDialog::getItem(this, "Swap symbol", "Symbol", names, 0, false, &ok);
    if (!ok) return;
    Symbol *target = doc().symbolByName(name);
    if (!target) return;
    bool wasDirty = session().dirty;
    snapshot();
    QString err;
    if (!swapInstanceSymbol(doc(), *viewSym(), n->id, target->id, &err)) {
        session().undoStack.removeLast();
        session().dirty = wasDirty;
        refreshTabLabels();
        QMessageBox::warning(this, "photon-paint", err);
        return;
    }
    refreshAll();
}
void MainWin::variantGroupDialog() {
    Symbol *sym = viewSym();
    QDialog dlg(this);
    dlg.setWindowTitle("Variant group");
    auto *form = new QFormLayout(&dlg);
    auto *nameEdit = new QLineEdit(sym->variantGroups.isEmpty() ? "outfit"
                                                                : sym->variantGroups[0].name, &dlg);
    auto *optsEdit = new QLineEdit("none,hat", &dlg);
    auto *defEdit = new QLineEdit("none", &dlg);
    if (!sym->variantGroups.isEmpty()) {
        optsEdit->setText(sym->variantGroups[0].options.join(","));
        defEdit->setText(sym->variantGroups[0].def);
    }
    form->addRow("Group", nameEdit);
    form->addRow("Options", optsEdit);
    form->addRow("Default", defEdit);
    auto *btns = new QHBoxLayout();
    auto *okBtn = new QPushButton("Save", &dlg);
    auto *cancelBtn = new QPushButton("Cancel", &dlg);
    btns->addWidget(okBtn); btns->addWidget(cancelBtn);
    form->addRow(btns);
    connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return;
    VariantGroup g;
    g.name = nameEdit->text().trimmed();
    g.options = optsEdit->text().split(',', Qt::SkipEmptyParts);
    for (auto &o : g.options) o = o.trimmed();
    g.def = defEdit->text().trimmed();
    snapshot();
    QString err;
    if (!upsertVariantGroup(*viewSym(), g, &err)) {
        session().undoStack.removeLast();
        QMessageBox::warning(this, "photon-paint", err);
        return;
    }
    refreshAll();
}
void MainWin::assignVariantDialog() {
    Node *n = selectedNode();
    Symbol *sym = viewSym();
    if (!n) { setStatus("select a layer/group"); return; }
    if (sym->variantGroups.isEmpty()) { setStatus("create a variant group first"); return; }
    QStringList choices{"(none)"};
    for (auto &g : sym->variantGroups)
        for (auto &o : g.options) choices.append(g.name + "=" + o);
    bool ok = false;
    QString pick = QInputDialog::getItem(this, "Assign variant", "Variant", choices, 0, false, &ok);
    if (!ok) return;
    snapshot();
    n = selectedNode();
    if (pick == "(none)") { n->variantGroup.clear(); n->variantOption.clear(); }
    else {
        auto parts = pick.split('=');
        n->variantGroup = parts[0];
        n->variantOption = parts.value(1);
    }
    refreshAll();
}
void MainWin::clipDialog() {
    Symbol *sym = viewSym();
    QDialog dlg(this);
    dlg.setWindowTitle("Clip");
    auto *form = new QFormLayout(&dlg);
    Clip base = sym->clips.isEmpty() ? Clip{"idle", 0, 3, 8, "loop"} : sym->clips[0];
    auto *nameEdit = new QLineEdit(base.name, &dlg);
    auto *startSpin = new QSpinBox(&dlg); startSpin->setRange(0, 9999); startSpin->setValue(base.start);
    auto *endSpin = new QSpinBox(&dlg); endSpin->setRange(0, 9999); endSpin->setValue(base.end);
    auto *fpsSpin = new QDoubleSpinBox(&dlg); fpsSpin->setRange(0.1, 240); fpsSpin->setValue(base.fps);
    auto *modeBox = new QComboBox(&dlg);
    modeBox->addItems({"loop", "pingpong", "once"});
    modeBox->setCurrentText(base.mode);
    form->addRow("Name", nameEdit);
    form->addRow("Start", startSpin);
    form->addRow("End", endSpin);
    form->addRow("FPS", fpsSpin);
    form->addRow("Mode", modeBox);
    auto *btns = new QHBoxLayout();
    auto *okBtn = new QPushButton("Save", &dlg);
    auto *cancelBtn = new QPushButton("Cancel", &dlg);
    btns->addWidget(okBtn); btns->addWidget(cancelBtn);
    form->addRow(btns);
    connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return;
    Clip c{nameEdit->text().trimmed(), startSpin->value(), endSpin->value(),
           fpsSpin->value(), modeBox->currentText()};
    snapshot();
    QString err;
    if (!upsertClip(*viewSym(), c, &err)) {
        session().undoStack.removeLast();
        QMessageBox::warning(this, "photon-paint", err);
        return;
    }
    tab().ws.clipName = c.name;
    tab().ws.clipFrame = 0;
    wsChanged();
    refreshAll();
}
void MainWin::playStep() {
    Node *n = selectedNode();
    if (n && n->type == "instance" && !n->clipName.isEmpty()) {
        n->clipFrame++;
        touch();
    } else {
        tab().ws.clipFrame++;
        wsChanged();
    }
    canvas->refreshItems();
    refreshInstanceProps();
}
void MainWin::playToggle() {
    if (playTimer->isActive()) {
        playTimer->stop();
        refreshInstanceProps();
        return;
    }
    double fps = 12;
    Node *n = selectedNode();
    const Symbol *target = n ? doc().symbol(n->symbolId) : viewSym();
    QString clipName = n && !n->clipName.isEmpty() ? n->clipName : tab().ws.clipName;
    if (target)
        for (auto &c : target->clips) if (c.name == clipName) fps = c.fps;
    if (clipName.isEmpty()) { setStatus("pick a clip first"); return; }
    playTimer->start(qMax(16, int(1000.0 / fps)));
    refreshInstanceProps();
}


// ---- drop popup: ask what to do with dragged files ----
class DropPopup : public QFrame {
public:
    QString chosen;
    QCheckBox *rememberBox = nullptr;
    std::function<void()> onDone;
    bool done = false;
    explicit DropPopup(QWidget *parent) : QFrame(parent) {
        // in-window overlay (not a top-level popup): grabs/screenshots see it,
        // outside click dismisses via event filter below
        setAttribute(Qt::WA_DeleteOnClose);
        setAutoFillBackground(true);
        setFrameStyle(QFrame::StyledPanel | QFrame::Raised);
        qApp->installEventFilter(this);
    }
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::MouseButtonPress && isVisible()) {
            auto *me = static_cast<QMouseEvent *>(e);
            if (!rect().contains(mapFromGlobal(me->globalPosition().toPoint())))
                finish({});
        }
        return false;
    }
    void finish(const QString &action) {
        if (done) return;
        done = true;
        chosen = action;
        hide();
        if (onDone) onDone();
        close();
    }
protected:
    void keyPressEvent(QKeyEvent *e) override {
        if (e->key() == Qt::Key_Escape) finish({});
        else QFrame::keyPressEvent(e);
    }
};

void MainWin::handleFileDrop(const QStringList &filesIn, const QPoint &globalPos,
                             DropTarget target, Qt::KeyboardModifiers mods) {
    if (filesIn.isEmpty() || tabs.isEmpty()) return;
    if (target.tabIndex >= 0 && target.tabIndex < tabs.size() &&
        target.tabIndex != cur)
        switchTab(target.tabIndex);
    if (target.canvasPos.isNull())
        target.canvasPos = QPointF(viewW() / 2, viewH() / 2);
    // group by category, popup per group in order
    struct Group { QString category; QStringList files; };
    auto queue = std::make_shared<QVector<Group>>();
    for (auto &f : filesIn) {
        QString c = dropCategory(f);
        bool found = false;
        for (auto &g : *queue)
            if (g.category == c) { g.files.append(f); found = true; }
        if (!found) queue->append({c, {f}});
    }
    auto processNext = std::make_shared<std::function<void()>>();
    *processNext = [this, queue, globalPos, target, mods, processNext]() {
        if (queue->isEmpty()) return;
        Group g = queue->takeFirst();
        auto next = [processNext]() { (*processNext)(); };
        if (g.category == "unknown") {
            setStatus("unsupported drop: " +
                      QFileInfo(g.files.first()).fileName() +
                      (g.files.size() > 1
                           ? QString(" (+%1)").arg(g.files.size() - 1) : ""));
            next();
            return;
        }
        Node *sel = selectedNode();
        DropContext ctx;
        ctx.hasSelectedRaster = sel && sel->type == "raster";
        ctx.hasSelectedText = sel && sel->type == "text";
        ctx.hasSelectedNode = sel != nullptr;
        QStringList actions = dropActions(g.category, ctx);
        auto apply = [this, g, target, next](const QString &action) {
            if (!action.isEmpty()) applyDropAction(g.category, action, g.files, target);
            next();
        };
        // modifier bypass: Ctrl = here/default, Shift = new tab
        if (mods & Qt::ControlModifier) { apply(actions.value(0)); return; }
        if (mods & Qt::ShiftModifier) {
            apply(actions.contains("new-tab") ? "new-tab" : actions.value(0));
            return;
        }
        QString remembered = QSettings().value("drop/" + g.category).toString();
        if (!remembered.isEmpty() && actions.contains(remembered)) {
            apply(remembered);
            return;
        }
        auto *pop = new DropPopup(this);
        auto *lay = new QVBoxLayout(pop);
        lay->setContentsMargins(8, 8, 8, 8);
        lay->setSpacing(4);
        QString title = g.files.size() == 1
            ? QFileInfo(g.files.first()).fileName()
            : QString("%1 %2 files").arg(g.files.size()).arg(g.category);
        auto *head = new QLabel(title, pop);
        head->setStyleSheet("font-weight:bold");
        lay->addWidget(head);
        for (auto &a : actions) {
            auto *btn = new QPushButton(dropActionLabel(a), pop);
            btn->setStyleSheet("text-align:left;padding:4px 10px");
            connect(btn, &QPushButton::clicked, pop, [pop, a]() { pop->finish(a); });
            lay->addWidget(btn);
        }
        auto *cancel = new QPushButton("Cancel", pop);
        cancel->setStyleSheet("text-align:left;padding:4px 10px");
        connect(cancel, &QPushButton::clicked, pop, [pop]() { pop->finish({}); });
        lay->addWidget(cancel);
        pop->rememberBox = new QCheckBox("Remember for " + g.category, pop);
        lay->addWidget(pop->rememberBox);
        auto *foot = new QLabel("Ctrl: here · Shift: new tab · Esc: cancel", pop);
        foot->setStyleSheet("color:#888;font-size:11px");
        lay->addWidget(foot);
        pop->onDone = [this, pop, g, apply]() {
            if (!pop->chosen.isEmpty() && pop->rememberBox->isChecked())
                QSettings().setValue("drop/" + g.category, pop->chosen);
            apply(pop->chosen);
        };
        pop->adjustSize();
        QPoint pos = mapFromGlobal(globalPos);
        pos.setX(qBound(0, pos.x(), qMax(0, width() - pop->width())));
        pos.setY(qBound(0, pos.y(), qMax(0, height() - pop->height())));
        pop->move(pos);
        pop->show();
        pop->raise();
        pop->setFocus();
    };
    (*processNext)();
}

void MainWin::applyDropAction(const QString &category, const QString &action,
                              const QStringList &files, const DropTarget &target) {
    Symbol *sym = viewSym();
    auto appendNode = [&](const Node &n) {
        Symbol *s = viewSym();
        if (!target.groupId.isEmpty()) {
            if (Node *grp = findNode(*s, target.groupId);
                grp && grp->type == "group") {
                grp->children.append(n);
                return;
            }
        }
        s->nodes.append(n);
    };
    if (action == "kitbash" || action == "kitbash-linked") {
        snapshot();
        bool linked = action == "kitbash-linked";
        int i = 0;
        for (auto &path : files) {
            QString err;
            Node n = importImageAsLayer(doc(), path, linked, &err, viewW(), viewH());
            if (!err.isEmpty()) { setStatus(err); continue; }
            n.x = target.canvasPos.x() - n.contentW * n.scaleX / 2 + i * 24;
            n.y = target.canvasPos.y() - n.contentH * n.scaleY / 2 + i * 24;
            appendNode(n);
            selected = n.id;
            i++;
        }
        wsChanged(); refreshAll();
        setStatus(QString("kitbashed %1").arg(i));
        return;
    }
    if (action == "new-tab") {
        if (category == "model") {
            auto s = std::make_shared<Session>();
            s->doc = makeDocument("model", 960, 720);
            for (auto &path : files) {
                QString err;
                Node n = makeModelNode(s->doc, path, "", &err);
                if (err.isEmpty()) {
                    n.x = (960 - n.modelW) / 2; n.y = (720 - n.modelH) / 2;
                    s->doc.root()->nodes.append(n);
                }
            }
            s->dirty = true;
            addTab(s, s->doc.rootId, true);
        } else if (category == "svg") {
            auto s = std::make_shared<Session>();
            s->doc = makeDocument("svg", 960, 720);
            for (auto &path : files) {
                QString err;
                importSvg(s->doc, *s->doc.root(), path, &err);
            }
            s->dirty = true;
            addTab(s, s->doc.rootId, true);
        } else {
            newKitbashTab(files);
        }
        return;
    }
    if (action == "replace") {
        Node *n = selectedNode();
        if (!n || n->type != "raster") return;
        snapshot();
        n = selectedNode();
        QString err;
        if (relinkLayer(doc(), *n, files.first(), &err, true)) {
            wsChanged(); refreshAll();
            setStatus("replaced source: " + QFileInfo(files.first()).fileName());
        } else { session().undoStack.removeLast(); setStatus(err); }
        return;
    }
    if (action == "mask") {
        Node *n = selectedNode();
        if (!n) return;
        snapshot();
        n = selectedNode();
        QString err;
        if (setMaskFromFile(doc(), *n, files.first(), &err)) {
            wsChanged(); refreshAll();
            setStatus("mask set from " + QFileInfo(files.first()).fileName());
        } else { session().undoStack.removeLast(); setStatus(err); }
        return;
    }
    if (action == "symbol") {
        snapshot();
        QStringList ids;
        for (auto &path : files) {
            QString err;
            Node n = importImageAsLayer(doc(), path, false, &err, viewW(), viewH());
            if (!err.isEmpty()) continue;
            appendNode(n);
            ids.append(n.id);
        }
        if (ids.isEmpty()) { session().undoStack.removeLast(); return; }
        QString err, symId, instId;
        QString base = QFileInfo(files.first()).completeBaseName();
        if (convertToSymbol(doc(), *viewSym(), ids, base, &err, &symId, &instId)) {
            if (Node *inst = findNode(*viewSym(), instId)) {
                const Symbol *s = doc().symbol(symId);
                inst->x = target.canvasPos.x() - (s ? s->w : 0) / 2;
                inst->y = target.canvasPos.y() - (s ? s->h : 0) / 2;
                selected = instId;
            }
            wsChanged(); refreshAll();
            setStatus("symbol: " + base);
        } else {
            session().undoStack.removeLast();
            setStatus(err);
            refreshAll();
        }
        return;
    }
    if (action == "open-tab") {
        for (auto &f : files) openFileTab(f);
        return;
    }
    if (action == "import-symbols") {
        snapshot();
        int total = 0;
        for (auto &f : files) {
            Document other;
            QString err;
            if (loadDocument(f, other, &err))
                total += importSymbolsFrom(doc(), other, &err);
            else setStatus(err);
        }
        wsChanged(); refreshAll();
        setStatus(QString("imported %1 symbols").arg(total));
        return;
    }
    if (action == "svg-shapes") {
        snapshot();
        QSet<QString> before;
        for (auto &n : sym->nodes) before.insert(n.id);
        QStringList skipped;
        for (auto &f : files) {
            QString err;
            QJsonObject report;
            if (!importSvg(doc(), *viewSym(), f, &err, &report)) setStatus(err);
            for (auto v : report["skipped"].toArray()) skipped.append(v.toString());
        }
        // shift new nodes to drop point (import lands at origin)
        for (auto &n : viewSym()->nodes)
            if (!before.contains(n.id)) {
                n.x += target.canvasPos.x();
                n.y += target.canvasPos.y();
                selected = n.id;
            }
        wsChanged(); refreshAll();
        setStatus(skipped.isEmpty() ? "svg shapes imported"
                                    : "svg imported, skipped: " + skipped.join(", "));
        return;
    }
    if (action == "link-font") {
        Node *n = selectedNode();
        if (!n || n->type != "text") return;
        snapshot();
        n = selectedNode();
        QString err;
        if (linkFontFile(doc(), *n, files.first(), &err)) {
            wsChanged(); refreshAll();
            setStatus("font linked: " + QFileInfo(files.first()).fileName());
        } else { session().undoStack.removeLast(); setStatus(err); }
        return;
    }
    if (action == "shared-font") {
        int ok = 0;
        for (auto &f : files) {
            QString err;
            if (copyFontToShared(f, &err)) ok++;
            else setStatus(err);
        }
        setStatus(QString("added %1 font(s) to %2").arg(ok).arg(sharedFontDir()));
        return;
    }
    if (action == "model-here") {
        snapshot();
        int i = 0;
        for (auto &path : files) {
            QString err;
            Node n = makeModelNode(doc(), path, "", &err);
            if (!err.isEmpty()) { setStatus(err); continue; }
            n.x = target.canvasPos.x() - n.modelW / 2 + i * 24;
            n.y = target.canvasPos.y() - n.modelH / 2 + i * 24;
            appendNode(n);
            selected = n.id;
            i++;
        }
        wsChanged(); refreshAll();
        return;
    }
    if (action == "load-palette") {
        QStringList colors;
        for (auto &f : files) {
            QString err;
            colors += parsePaletteFile(f, &err);
            if (!err.isEmpty() && colors.isEmpty()) setStatus(err);
        }
        if (!colors.isEmpty()) {
            savePalette(colors);
            setStatus(QString("palette: %1 colours").arg(colors.size()));
        }
        return;
    }
}

void MainWin::scheduleStream(const QVector<LazyMissing> &missingIn) {
    auto sess = tab().s;
    // centre-out, top layers first
    QVector<LazyMissing> jobs = missingIn;
    QPointF centre = canvas ? canvas->viewportCanvas().center() : QPointF();
    std::sort(jobs.begin(), jobs.end(), [&](const LazyMissing &a, const LazyMissing &b) {
        double da = QLineF(a.center, centre).length();
        double db = QLineF(b.center, centre).length();
        return da < db;
    });
    static bool poolInit = false;
    if (!poolInit) {
        poolInit = true;
        QThreadPool::globalInstance()->setMaxThreadCount(3); // heat cap
    }
    if (!streamRefreshTimer) {
        streamRefreshTimer = new QTimer(this);
        streamRefreshTimer->setSingleShot(true);
        streamRefreshTimer->setInterval(30);
        connect(streamRefreshTimer, &QTimer::timeout, this, [this]() {
            if (canvas) canvas->refreshItems();
        });
    }
    int gen = sess->streamGen.load();
    QPointer<MainWin> self(this);
    for (auto &m : jobs) {
        QString key = !m.tileHash.isEmpty() ? "t:" + m.tileHash : "s:" + m.sourceKey;
        if (sess->streamInFlight.contains(key)) continue;
        sess->streamInFlight.insert(key);
        if (!m.tileHash.isEmpty()) {
            TileStore snapshot = sess->doc.tiles; // filePath+offsets; decode is const
            snapshot.cache.clear(); snapshot.cacheOrder.clear();
            QString hash = m.tileHash;
            QThreadPool::globalInstance()->start(QRunnable::create(
                [self, sess, gen, hash, key, snapshot]() mutable {
                    if (sess->streamGen.load() != gen) return; // stale: tab closed/panned far
                    QImage img = snapshot.decode(hash);
                    if (!self) return;
                    QMetaObject::invokeMethod(self, [self, sess, hash, key, img]() {
                        sess->streamInFlight.remove(key);
                        if (!img.isNull()) sess->doc.tiles.insert(hash, img);
                        if (self && !self->tabs.isEmpty() && self->tab().s == sess &&
                            self->streamRefreshTimer &&
                            !self->streamRefreshTimer->isActive())
                            self->streamRefreshTimer->start();
                    }, Qt::QueuedConnection);
                }));
        } else {
            // source: find node for blob/path, decode off-thread
            Node found;
            bool have = false;
            std::function<void(const QVector<Node> &)> walk =
                [&](const QVector<Node> &ns) {
                    for (auto &n : ns) {
                        if (n.type == "raster" && sourceCacheKey(n) == m.sourceKey) {
                            found = n; have = true;
                        }
                        walk(n.children);
                    }
                };
            for (auto &sym : sess->doc.symbols) walk(sym.nodes);
            if (!have) { sess->streamInFlight.remove(key); continue; }
            BlobStore blobs = sess->doc.blobs;
            blobs.cache.clear();
            QString skey = m.sourceKey;
            QThreadPool::globalInstance()->start(QRunnable::create(
                [self, sess, gen, found, key, skey, blobs]() mutable {
                    if (sess->streamGen.load() != gen) return;
                    QImage img = !found.sourceBlob.isEmpty()
                        ? decodeSourceBytes(blobs.get(found.sourceBlob))
                        : decodeSourceFile(found.sourcePath);
                    if (!self) return;
                    QMetaObject::invokeMethod(self, [self, sess, key, skey, img]() {
                        sess->streamInFlight.remove(key);
                        if (!img.isNull()) {
                            if (sess->doc.sourceCache.size() > 64)
                                sess->doc.sourceCache.clear();
                            sess->doc.sourceCache[skey] = img;
                        }
                        if (self && !self->tabs.isEmpty() && self->tab().s == sess &&
                            self->streamRefreshTimer &&
                            !self->streamRefreshTimer->isActive())
                            self->streamRefreshTimer->start();
                    }, Qt::QueuedConnection);
                }));
        }
    }
}
void MainWin::benchSharpCheck() {
    if (!opts.benchSharp || benchStage == 0 || !canvas) return;
    if (!canvas->missing.isEmpty() || canvas->uploadDeferred) return;
    qint64 now = QDateTime::currentMSecsSinceEpoch() - opts.startMs;
    auto rssKb = []() {
        QFile f("/proc/self/status");
        if (f.open(QIODevice::ReadOnly))
            for (auto &line : QString::fromUtf8(f.readAll()).split('\n'))
                if (line.startsWith("VmRSS:"))
                    return line.split(QRegularExpression("\\s+")).value(1).toLongLong();
        return qint64(0);
    };
    if (benchStage == 1) {
        printf("{\"first_frame_ms\":%lld,\"sharp_ms\":%lld,\"rss_kb\":%lld,"
               "\"tile_cache\":%d}\n",
               (long long)benchFirstFrameMs, (long long)now, (long long)rssKb(),
               int(doc().tiles.cache.size()));
        fflush(stdout);
        benchStage = 2;
        benchPanStartMs = QDateTime::currentMSecsSinceEpoch();
        canvas->pan -= QPointF(canvas->width() / 2, canvas->height() / 2);
        canvas->refreshItems();
        if (canvas->missing.isEmpty()) benchSharpCheck();
    } else if (benchStage == 2) {
        printf("{\"pan_sharp_ms\":%lld,\"rss_kb\":%lld,\"tile_cache\":%d}\n",
               (long long)(QDateTime::currentMSecsSinceEpoch() - benchPanStartMs),
               (long long)rssKb(), int(doc().tiles.cache.size()));
        fflush(stdout);
        benchStage = 3;
        QTimer::singleShot(0, qApp, &QApplication::quit);
    }
}

void MainWin::refreshAll() {
    refreshLayers();
    refreshFilters();
    refreshCombos();
    refreshLibrary();
    refreshInstanceProps();
    refreshNodeProps();
    refreshMarkers();
    refreshPalette();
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
                if (n.type == "model") {
                    ModelInfo mi = modelInfo(doc(), n);
                    kind = mi.missing ? " [model missing!]"
                           : mi.hashMismatch ? " [model changed]" : " [model]";
                }
                if (n.inheritAlpha) kind += " [α-inherit]";
                if (n.alphaLock) kind += " [α-lock]";
                if (!n.maskTiles.isEmpty())
                    kind += n.maskEnabled ? " [mask]" : " [mask off]";
                QString label = QString("%1%2 %3 %4%5")
                                    .arg(indent, fold, n.visible ? "◉" : "○", n.name,
                                         n.type == "raster" || n.type == "model"
                                             ? kind : " [" + n.type + "]" + kind);
                auto *item = new QListWidgetItem(label, layerList);
                if (!n.maskTiles.isEmpty())
                    item->setIcon(QIcon(QPixmap::fromImage(
                        maskThumbnail(doc(), n, 28))));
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
    side->setFixedWidth(300);
    auto *sv = new QVBoxLayout(side);
    sv->setContentsMargins(6, 6, 6, 6);
    sv->setSpacing(4);
    auto *toolRow = new QHBoxLayout();
    struct ToolBtn { QString label; Tool tool; QString tip; };
    for (auto tb : QVector<ToolBtn>{{"Move", TMove, "V drag move, Shift scale, Alt rotate. Double-click instance opens symbol"},
                                    {"Brush", TBrush, "B"}, {"Erase", TEraser, "E"},
                                    {"Fill", TFill, "G"}, {"Pick", TPicker, "I"},
                                    {"Mark", TMarker, "M click point, drag box, drag marker moves"},
                                    {"Stamp", TStamp, "S click/drag cells, Alt/right-click erases"}}) {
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
    auto *toolRow2 = new QHBoxLayout();
    for (auto tb : QVector<ToolBtn>{{"Text", TText, "T click place text"},
                                    {"Rect", TRect, "R drag rectangle"},
                                    {"Ellipse", TEllipse, "O drag ellipse"},
                                    {"Poly", TPoly, "P click points, Enter closes"}}) {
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
        toolRow2->addWidget(b);
    }
    sv->addLayout(toolRow2);
    auto *colorRow = new QHBoxLayout();
    win.colorBtn = new QPushButton("Colour", side);
    QObject::connect(win.colorBtn, &QPushButton::clicked, &win, [&win]() {
        QColor c = QColorDialog::getColor(win.color, &win, "Colour",
                                          QColorDialog::ShowAlphaChannel);
        if (c.isValid()) win.setForeground(c);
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
    auto *palRow = new QHBoxLayout();
    palRow->addWidget(new QLabel("Palette", side));
    auto *palAdd = new QPushButton("+", side);
    palAdd->setToolTip("Add foreground colour to palette");
    QObject::connect(palAdd, &QPushButton::clicked, &win, [&win]() {
        QStringList colors = win.paletteColors();
        QString hex = win.color.name(QColor::HexArgb);
        if (!colors.contains(hex)) { colors.append(hex); win.savePalette(colors); }
    });
    palRow->addWidget(palAdd);
    win.paletteInDoc = new QCheckBox("in doc", side);
    win.paletteInDoc->setToolTip("Store palette in the .ppaint manifest (else QSettings)");
    QObject::connect(win.paletteInDoc, &QCheckBox::toggled, &win,
                     [&win](bool on) {
                         QStringList colors = win.paletteColors();
                         if (on) {
                             win.snapshot();
                             win.doc().palette = colors;
                             win.touch();
                         } else {
                             QSettings().setValue("palette/colors", colors);
                             win.snapshot();
                             win.doc().palette.clear();
                             win.touch();
                         }
                         win.refreshPalette();
                     });
    palRow->addWidget(win.paletteInDoc);
    palRow->addStretch(1);
    sv->addLayout(palRow);
    win.paletteBox = new QWidget(side);
    win.paletteGrid = new QGridLayout(win.paletteBox);
    win.paletteGrid->setContentsMargins(0, 0, 0, 0);
    win.paletteGrid->setSpacing(2);
    win.paletteBox->setToolTip("Click: foreground. Drag to canvas/layers: solid fill layer");
    sv->addWidget(win.paletteBox);
    win.recents = QSettings().value("palette/recents").toStringList();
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
    win.layerList->onColorDrop = [&win](const QColor &c, int row) {
        win.dropColorOnLayers(c, row);
    };
    win.layerList->onFileDrop = [&win](const QStringList &files, const QPoint &pos,
                                       int row, Qt::KeyboardModifiers mods) {
        MainWin::DropTarget target;
        target.kind = "layers";
        if (row >= 0 && row < win.rows.size() && win.rows[row].type == "group")
            target.groupId = win.rows[row].id;
        win.handleFileDrop(files, pos, target, mods);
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
    auto *symbolBtns = new QHBoxLayout();
    auto *toSymbolBtn = new QPushButton("To Symbol", side);
    toSymbolBtn->setToolTip("Convert selected layer(s)/group to symbol (F8)");
    QObject::connect(toSymbolBtn, &QPushButton::clicked, &win,
                     [&win]() { win.convertSelectedToSymbol(); });
    symbolBtns->addWidget(toSymbolBtn);
    auto *newSymbolBtn = new QPushButton("New Symbol", side);
    newSymbolBtn->setToolTip("Empty symbol, opens in its own tab");
    QObject::connect(newSymbolBtn, &QPushButton::clicked, &win,
                     [&win]() { win.newSymbolDialog(); });
    symbolBtns->addWidget(newSymbolBtn);
    sv->addLayout(symbolBtns);
    sv->addWidget(new QLabel("Library", side));
    win.librarySearch = new QLineEdit(side);
    win.librarySearch->setPlaceholderText("filter symbols");
    QObject::connect(win.librarySearch, &QLineEdit::textChanged, &win,
                     [&win]() { win.refreshLibrary(); });
    sv->addWidget(win.librarySearch);
    win.libraryList = new LibraryList(side);
    win.libraryList->onFileDrop = [&win](const QStringList &files, const QPoint &pos,
                                         Qt::KeyboardModifiers mods) {
        MainWin::DropTarget target;
        target.kind = "library";
        win.handleFileDrop(files, pos, target, mods);
    };
    win.libraryList->setMaximumHeight(150);
    win.libraryList->setToolTip("Double-click: symbol tab. Drag to canvas: place instance");
    sv->addWidget(win.libraryList);
    QObject::connect(win.libraryList, &QListWidget::itemDoubleClicked, &win,
                     [&win](QListWidgetItem *item) {
                         win.openSymbolTab(item->data(Qt::UserRole).toString());
                     });
    win.libraryList->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(win.libraryList, &QListWidget::customContextMenuRequested, &win,
                     [&win](const QPoint &pos) {
                         if (auto *item = win.libraryList->itemAt(pos))
                             win.libraryList->setCurrentItem(item);
                         QMenu menu(&win);
                         menu.addAction("Open symbol tab", &win, [&win]() {
                             win.openSymbolTab(win.librarySymbolId());
                         });
                         menu.addAction("Place instance…", &win,
                                        [&win]() { win.placeLibrarySymbol(); });
                         menu.addAction("New stamp layer", &win, [&win]() {
                             QString sid = win.librarySymbolId();
                             const Symbol *t = win.doc().symbol(sid);
                             if (!t) return;
                             win.snapshot();
                             QString err;
                             if (!canContain(win.doc(), win.viewSym()->id, sid, &err)) {
                                 win.session().undoStack.removeLast();
                                 QMessageBox::warning(&win, "photon-paint",
                                                      "recursion rejected: " + err);
                                 return;
                             }
                             Node n; n.id = newId(); n.type = "stamp";
                             n.name = t->name + " stamps"; n.symbolId = sid;
                             win.viewSym()->nodes.append(n);
                             win.selected = n.id;
                             win.tool = TStamp;
                             for (auto *b : win.toolBtns)
                                 b->setChecked(b->property("tool").toInt() == win.tool);
                             win.wsChanged();
                             win.refreshAll();
                             win.setStatus("stamp: click/drag cells, Alt/right-click erases");
                         });
                         menu.addAction("Rename…", &win, [&win]() { win.renameLibrarySymbol(); });
                         menu.addAction("Duplicate symbol", &win,
                                        [&win]() { win.duplicateLibrarySymbol(); });
                         menu.addAction("Export symbol…", &win,
                                        [&win]() { win.exportLibrarySymbol(); });
                         menu.addAction("Delete symbol", &win,
                                        [&win]() { win.deleteLibrarySymbol(); });
                         menu.exec(win.libraryList->mapToGlobal(pos));
                     });
    auto *libBtns = new QHBoxLayout();
    auto libBtn = [&](const QString &label, const QString &tip, auto fn) {
        auto *b = new QPushButton(label, side);
        b->setToolTip(tip);
        QObject::connect(b, &QPushButton::clicked, &win, fn);
        libBtns->addWidget(b);
    };
    libBtn("Place", "Place instance: then click canvas", [&win]() { win.placeLibrarySymbol(); });
    libBtn("Dup", "Duplicate symbol (shared tiles/blobs)", [&win]() { win.duplicateLibrarySymbol(); });
    libBtn("Rename", "Rename symbol", [&win]() { win.renameLibrarySymbol(); });
    libBtn("Del", "Delete symbol", [&win]() { win.deleteLibrarySymbol(); });
    sv->addLayout(libBtns);
    win.instanceBox = new QWidget(side);
    win.instanceLayout = new QVBoxLayout(win.instanceBox);
    win.instanceLayout->setContentsMargins(0, 0, 0, 0);
    win.instanceLayout->setSpacing(4);
    sv->addWidget(win.instanceBox);
    win.nodeBox = new QWidget(side);
    win.nodeLayout = new QVBoxLayout(win.nodeBox);
    win.nodeLayout->setContentsMargins(0, 0, 0, 0);
    win.nodeLayout->setSpacing(4);
    sv->addWidget(win.nodeBox);
    auto *varBtns = new QHBoxLayout();
    auto varBtn = [&](const QString &label, const QString &tip, auto fn) {
        auto *b = new QPushButton(label, side);
        b->setToolTip(tip);
        QObject::connect(b, &QPushButton::clicked, &win, fn);
        varBtns->addWidget(b);
    };
    varBtn("Variant…", "Create/edit variant group in this symbol",
           [&win]() { win.variantGroupDialog(); });
    varBtn("Assign", "Assign selected layer/group to variant option",
           [&win]() { win.assignVariantDialog(); });
    varBtn("Clip…", "Create/edit clip in this symbol", [&win]() { win.clipDialog(); });
    varBtn("Play", "Play clip preview", [&win]() { win.playToggle(); });
    sv->addLayout(varBtns);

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
                         win.refreshInstanceProps();
                         win.refreshNodeProps();
                         win.canvas->update();
                     });
    QObject::connect(win.layerList, &QListWidget::itemDoubleClicked, &win,
                     [&win](QListWidgetItem *item) {
                         Node *n = findNode(*win.viewSym(), item->data(Qt::UserRole).toString());
                         if (!n) return;
                         if ((n->type == "instance" || n->type == "stamp") && !n->symbolId.isEmpty())
                             win.openSymbolTab(n->symbolId);
                         else if (n->type == "text") {
                             win.selected = n->id;
                             win.editTextDialog();
                         } else if (n->type == "group") {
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
                        if (n && n->type == "model") {
                            menu.addAction("Relink model…", &win, [&win]() {
                                QString f = QFileDialog::getOpenFileName(
                                    &win, "Relink model (referenced, not packed)", {},
                                    "Models (*.obj *.gltf *.glb);;All (*)");
                                if (f.isEmpty()) return;
                                win.snapshot();
                                QString e;
                                if (Node *sel = win.selectedNode();
                                    sel && !relinkModel(win.doc(), *sel, f, &e))
                                    QMessageBox::warning(&win, "photon-paint", e);
                                win.refreshAll();
                            });
                        }
                        if (n && n->type == "text") {
                            menu.addAction("Edit text…", &win, [&win]() { win.editTextDialog(); });
                            menu.addAction("Link font…", &win, [&win]() { win.relinkFontDialog(); });
                        }
                        if (n && n->hasPersp)
                            menu.addAction("Reset perspective", &win, [&win]() {
                                win.snapshot();
                                if (Node *sel = win.selectedNode()) clearPerspective(*sel);
                                win.refreshAll();
                            });
                        menu.addAction("Convert to Symbol (F8)", &win,
                                       [&win]() { win.convertSelectedToSymbol(); });
                        if (n && n->type == "instance") {
                            menu.addAction("Swap symbol…", &win,
                                           [&win]() { win.swapSelectedDialog(); });
                            menu.addAction("Break apart", &win,
                                           [&win]() { win.breakApartSelected(); });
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
    win.markerList = new QListWidget(side);
    win.markerList->setMaximumHeight(72);
    win.markerList->setToolTip("Markers in this symbol (Mark tool: click point, drag box)");
    sv->addWidget(win.markerList);
    auto *delMarkerBtn = new QPushButton("Delete marker", side);
    QObject::connect(delMarkerBtn, &QPushButton::clicked, &win, [&win]() {
        auto *item = win.markerList->currentItem();
        if (!item) return;
        win.snapshot();
        deleteMarker(*win.viewSym(), item->data(Qt::UserRole).toString());
        win.refreshAll();
    });
    sv->addWidget(delMarkerBtn);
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
    fileMenu->addAction("Import model…", &win, [&win]() {
        QStringList files = QFileDialog::getOpenFileNames(
            &win, "Import 3D model (referenced, not packed)", {},
            "Models (*.obj *.gltf *.glb);;All (*)");
        if (files.isEmpty()) return;
        win.snapshot();
        for (auto &f : files) {
            QString e;
            Node n = makeModelNode(win.doc(), f, "", &e);
            if (!e.isEmpty()) {
                QMessageBox::warning(&win, "photon-paint", e);
                continue;
            }
            n.x = win.viewW() / 2 - n.modelW / 2;
            n.y = win.viewH() / 2 - n.modelH / 2;
            win.viewSym()->nodes.append(n);
            win.selected = n.id;
        }
        win.refreshAll();
        win.setStatus("model referenced (Ctrl+drag to orbit)");
    });
    fileMenu->addAction("Import SVG…", &win, [&win]() {
        QString f = QFileDialog::getOpenFileName(&win, "Import SVG shapes", {}, "SVG (*.svg)");
        if (f.isEmpty()) return;
        win.snapshot();
        QString e; QJsonObject report;
        if (!importSvg(win.doc(), *win.viewSym(), f, &e, &report)) {
            win.session().undoStack.removeLast();
            QMessageBox::warning(&win, "photon-paint", e);
            return;
        }
        win.refreshAll();
        QStringList skipped;
        for (auto v : report["skipped"].toArray()) skipped.append(v.toString());
        win.setStatus(QString("svg: %1 shapes%2").arg(report["added"].toInt())
                          .arg(skipped.isEmpty() ? "" : ", skipped " + skipped.join(",")));
    });
    fileMenu->addAction("Export SVG…", &win, [&win]() {
        QString path = QFileDialog::getSaveFileName(&win, "Export SVG", {}, "SVG (*.svg)");
        if (path.isEmpty()) return;
        QString e;
        if (!exportSvg(win.doc(), path, false, &e)) QMessageBox::warning(&win, "photon-paint", e);
        else win.setStatus("exported " + path);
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
    auto *symbolMenu = win.menuBar()->addMenu("Symbol");
    symbolMenu->addAction("Convert to Symbol", QKeySequence("F8"), &win,
                          [&win]() { win.convertSelectedToSymbol(); });
    symbolMenu->addAction("New Symbol…", &win, [&win]() { win.newSymbolDialog(); });
    symbolMenu->addAction("Place Instance…", &win, [&win]() { win.placeLibrarySymbol(); });
    symbolMenu->addAction("Edit Symbol", &win, [&win]() {
        if (Node *n = win.selectedNode(); n && !n->symbolId.isEmpty())
            win.openSymbolTab(n->symbolId);
        else win.openSymbolTab(win.librarySymbolId());
    });
    symbolMenu->addAction("Swap Symbol…", &win, [&win]() { win.swapSelectedDialog(); });
    symbolMenu->addAction("Break Apart", &win, [&win]() { win.breakApartSelected(); });
    symbolMenu->addSeparator();
    symbolMenu->addAction("Variant Group…", &win, [&win]() { win.variantGroupDialog(); });
    symbolMenu->addAction("Assign Variant…", &win, [&win]() { win.assignVariantDialog(); });
    symbolMenu->addAction("Clip…", &win, [&win]() { win.clipDialog(); });
    symbolMenu->addAction("Play/Pause Clip", &win, [&win]() { win.playToggle(); });
    symbolMenu->addSeparator();
    symbolMenu->addAction("Duplicate Library Symbol", &win,
                          [&win]() { win.duplicateLibrarySymbol(); });
    symbolMenu->addAction("Rename Library Symbol…", &win,
                          [&win]() { win.renameLibrarySymbol(); });
    symbolMenu->addAction("Export Library Symbol…", &win,
                          [&win]() { win.exportLibrarySymbol(); });
    symbolMenu->addAction("Delete Library Symbol", &win,
                          [&win]() { win.deleteLibrarySymbol(); });
    auto *addMenu = win.menuBar()->addMenu("Add");
    addMenu->addAction("Cube", &win, [&win]() { win.addPrimitive("box"); });
    addMenu->addAction("Sphere", &win, [&win]() { win.addPrimitive("sphere"); });
    addMenu->addAction("Cylinder", &win, [&win]() { win.addPrimitive("cylinder"); });
    addMenu->addAction("Cone", &win, [&win]() { win.addPrimitive("cone"); });
    addMenu->addAction("Solid fill", &win, [&win]() { win.addFillLayer(win.color); });
    auto *viewMenu = win.menuBar()->addMenu("View");
    viewMenu->addAction("Fit", &win, [&win]() { win.canvas->fit(); });
    viewMenu->addAction("Reset drop choices", &win, [&win]() {
        QSettings st;
        st.beginGroup("drop");
        st.remove("");
        st.endGroup();
        win.setStatus("drop choices reset");
    });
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
    QTimer::singleShot(0, &win, [&win, opts]() {
        if (opts.benchSharp) { // 100% viewport: pan must stream new tiles
            win.canvas->zoom = 1.0;
            win.canvas->pan = {0, 0};
            win.tab().ws.fitted = true;
            win.canvas->refreshItems();
        } else if (!win.tab().ws.fitted) win.canvas->fit();
        else win.canvas->update();
    });
    if (!opts.screenshotDrop.isEmpty()) {
        QTimer::singleShot(500, &win, [&win, opts]() {
            MainWin::DropTarget target;
            target.kind = "canvas";
            target.canvasPos = QPointF(win.viewW() / 2, win.viewH() / 2);
            QPoint pos = win.canvas->mapToGlobal(
                QPoint(win.canvas->width() / 3, win.canvas->height() / 3));
            win.handleFileDrop({opts.screenshotDrop}, pos, target, Qt::NoModifier);
        });
    }
    if (!opts.screenshot.isEmpty()) {
        QTimer::singleShot(900, &win, [&win, opts]() {
            QImage shot = win.grab().toImage();
            shot.save(opts.screenshot);
            QApplication::quit();
        });
    }
    return QApplication::exec();
}
