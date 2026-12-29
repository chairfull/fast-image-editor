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
enum Tool { TMove, TBrush, TEraser, TFill, TPicker };
class Canvas;
class MainWin : public QMainWindow {
public:
    Document doc;
    QString currentPath;
    QString selected; // node name
    Tool tool = TMove;
    QColor color = QColor(30, 30, 30);
    double brushSize = 24;
    bool showMarkers = true;
    Canvas *canvas = nullptr;
    QListWidget *layerList = nullptr, *filterList = nullptr;
    QComboBox *blendBox = nullptr, *exportBox = nullptr, *filterAddBox = nullptr;
    QSlider *opacitySlider = nullptr;
    QSlider *paramSliders[3] = {nullptr, nullptr, nullptr};
    QLabel *paramLabels[3] = {nullptr, nullptr, nullptr};
    QVector<QJsonObject> undoStack, redoStack;
    GuiOptions opts;
    bool firstFrameDone = false;
    explicit MainWin(const GuiOptions &o) : opts(o) {}
    Symbol *rootSym() { return doc.root(); }
    Node *selectedNode() {
        Symbol *r = rootSym();
        return r ? findNode(*r, selected) : nullptr;
    }
    void snapshot() {
        undoStack.append(doc.manifest());
        if (undoStack.size() > 100) undoStack.removeFirst();
        redoStack.clear();
    }
    void restore(const QJsonObject &m) {
        TileStore keep = doc.tiles;
        QString path = doc.filePath;
        QString err;
        Document nd;
        if (Document::fromManifest(m, nd, &err)) {
            nd.tiles = keep;
            nd.filePath = path;
            doc = nd;
        }
    }
    void refreshAll();
    void refreshLayers();
    void refreshFilters();
    void setStatus(const QString &s) { statusBar()->showMessage(s); }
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
    explicit Canvas(MainWin *w) : win(w) {
        setAcceptDrops(true);
        setMouseTracking(true);
        setMinimumSize(480, 360);
    }
    void refreshItems() {
        items.clear(); markers.clear();
        if (Symbol *r = win->rootSym())
            collectItems(win->doc, *r, QTransform(), 1.0, {}, -1, 0, items, &markers);
        update();
    }
    void updateItemFilters(const QString &name, const QVector<Filter> &fs) {
        for (auto &it : items) if (it.name == name) it.filters = fs;
        update();
    }
    QPointF toCanvas(QPointF p) const { return (p - pan) / zoom; }
    void fit() {
        if (!win->rootSym()) return;
        zoom = qMin(double(width() - 32) / win->doc.w, double(height() - 32) / win->doc.h);
        if (zoom <= 0) zoom = 1;
        pan = {(width() - win->doc.w * zoom) / 2, (height() - win->doc.h * zoom) / 2};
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
        // checker canvas
        plain.bind();
        plain.setUniformValue("uChecker", 1);
        plain.setUniformValue("uOpacity", 1.0f);
        plain.setUniformValue("uMat", matFromTransform(toNdc) * matFromTransform(view));
        glDisable(GL_BLEND);
        quad.draw(0, 0, win->doc.w, win->doc.h);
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
                GLuint *fbo = fboCache, *fboTex = fboTexCache;
                tex = gpuFilterChain(this, filterProg, quad, tex, it.img.width(), it.img.height(),
                                     it.filters, fbo, fboTex);
                glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
                glViewport(0, 0, width() * devicePixelRatio(), height() * devicePixelRatio());
                plain.bind();
                plain.setUniformValue("uChecker", 0);
                // FBO textures are y-flipped vs uploaded images: flip V via transform
                QTransform flip(1, 0, 0, -1, 0, it.img.height());
                plain.setUniformValue("uMat", matFromTransform(toNdc) * matFromTransform(view) * matFromTransform(it.xf) * matFromTransform(flip));
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, tex);
                plain.setUniformValue("uTex", 0);
                plain.setUniformValue("uOpacity", float(it.opacity));
                glEnable(GL_BLEND);
                setBlend(it.blend);
                quad.draw(0, 0, it.img.width(), it.img.height());
            } else {
                plain.setUniformValue("uMat", matFromTransform(toNdc) * matFromTransform(view) * matFromTransform(it.xf));
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, tex);
                plain.setUniformValue("uTex", 0);
                plain.setUniformValue("uOpacity", float(it.opacity));
                glEnable(GL_BLEND);
                setBlend(it.blend);
                quad.draw(0, 0, it.img.width(), it.img.height());
            }
        }
        plain.release();
        // overlay: markers + selection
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
            if (n->type == "raster" && n->contentW > 0) {
                QTransform xf = view * n->transform();
                QPolygonF poly = xf.map(QPolygonF(QRectF(0, 0, n->contentW, n->contentH)));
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
                           .arg(win->doc.w).arg(win->doc.h)
                           .arg(int(zoom * 100))
                           .arg(timer.nsecsElapsed() / 1e6, 0, 'f', 1));
    }
    void setBlend(const QString &b) {
        if (b == "add") glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        else if (b == "multiply") glBlendFunc(GL_DST_COLOR, GL_ZERO);
        else if (b == "screen") glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_COLOR);
        else glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); // overlay etc: CPU export exact
    }
    void wheelEvent(QWheelEvent *e) override {
        double f = e->angleDelta().y() > 0 ? 1.12 : 1 / 1.12;
        QPointF c = toCanvas(e->position());
        zoom = qBound(0.02, zoom * f, 32.0);
        pan = e->position() - c * zoom;
        update();
    }
    Node *pickNode(QPointF canvasPos) {
        Symbol *r = win->rootSym();
        if (!r) return nullptr;
        for (int i = r->nodes.size() - 1; i >= 0; i--) {
            Node &n = r->nodes[i];
            if (!n.visible) continue;
            bool ok = false;
            QPointF local = n.transform().inverted(&ok).map(canvasPos);
            if (!ok) continue;
            if (n.type == "raster" && local.x() >= 0 && local.y() >= 0 &&
                local.x() < n.contentW && local.y() < n.contentH)
                return &n;
            if ((n.type == "instance" || n.type == "stamp") && local.x() >= 0 && local.y() >= 0)
                return &n;
        }
        return nullptr;
    }
    void mousePressEvent(QMouseEvent *e) override {
        lastPos = e->position();
        dragStart = e->position();
        QPointF c = toCanvas(e->position());
        if (e->button() == Qt::MiddleButton) { panning = true; return; }
        if (e->button() != Qt::LeftButton) return;
        if (win->tool == TPicker) {
            QImage img = renderSymbolCpu(win->doc, *win->rootSym());
            QPoint pt = c.toPoint();
            if (img.rect().contains(pt)) win->color = img.pixelColor(pt);
            return;
        }
        if (win->tool == TBrush || win->tool == TEraser) {
            Node *n = win->selectedNode();
            if (!n || n->type != "raster") {
                if (Node *picked = pickNode(c)) { win->selected = picked->name; win->refreshLayers(); n = picked; }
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
        // move / transform
        if (Node *picked = pickNode(c)) {
            win->selected = picked->name;
            win->refreshLayers();
            win->refreshFilters();
        }
        if (Node *n = win->selectedNode()) {
            win->snapshot();
            dragging = true;
            startX = n->x; startY = n->y;
            startScale = n->scaleX; startRot = n->rotation;
        }
    }
    void paintAt(QPointF canvasPos) {
        Node *n = win->selectedNode();
        if (!n) return;
        bool ok = false;
        QPointF local = n->transform().inverted(&ok).map(canvasPos);
        if (!ok) return;
        double r = win->brushSize / 2 / qMax(0.01, qAbs(n->scaleX));
        paintStamp(win->doc, *n, local, r, win->color, win->tool == TEraser);
        refreshItems();
    }
    void floodFill(Node *n, QPointF canvasPos) {
        bool ok = false;
        QPointF local = n->transform().inverted(&ok).map(canvasPos);
        if (!ok) return;
        QImage img = composeRaster(win->doc, *n);
        QPoint off = rasterOffset(*n);
        QPoint seed = local.toPoint() - off;
        if (!img.rect().contains(seed)) return;
        QRgb target = img.pixel(seed);
        QRgb replacement = win->color.rgba();
        if (target == replacement) return;
        QVector<QPoint> stack{seed};
        QVector<uchar> seen(img.width() * img.height(), 0);
        auto close = [&](QRgb a, QRgb b) {
            return qAbs(qRed(a) - qRed(b)) < 24 && qAbs(qGreen(a) - qGreen(b)) < 24 &&
                   qAbs(qBlue(a) - qBlue(b)) < 24 && qAbs(qAlpha(a) - qAlpha(b)) < 24;
        };
        while (!stack.isEmpty()) {
            QPoint pt = stack.takeLast();
            int idx = pt.y() * img.width() + pt.x();
            if (seen[idx]) continue;
            seen[idx] = 1;
            if (!close(img.pixel(pt), target)) continue;
            img.setPixel(pt, replacement);
            if (pt.x() > 0) stack.append({pt.x() - 1, pt.y()});
            if (pt.x() + 1 < img.width()) stack.append({pt.x() + 1, pt.y()});
            if (pt.y() > 0) stack.append({pt.x(), pt.y() - 1});
            if (pt.y() + 1 < img.height()) stack.append({pt.x(), pt.y() + 1});
        }
        Node tmp = *n;
        sliceIntoTiles(win->doc, tmp, img);
        n->tiles = tmp.tiles;
        refreshItems();
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        QPointF delta = e->position() - lastPos;
        lastPos = e->position();
        if (panning) { pan += delta; update(); return; }
        if (painting) { paintAt(toCanvas(e->position())); return; }
        if (dragging) {
            Node *n = win->selectedNode();
            if (!n) return;
            QPointF total = (e->position() - dragStart) / zoom;
            if (e->modifiers() & Qt::AltModifier) {
                n->rotation = startRot + total.x() * 0.5;
            } else if (e->modifiers() & Qt::ShiftModifier) {
                double s = qMax(0.02, startScale * (1 + total.x() / 200.0));
                n->scaleX = n->scaleY = s;
            } else {
                n->x = startX + total.x();
                n->y = startY + total.y();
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
        win->snapshot();
        for (auto &url : e->mimeData()->urls()) {
            QString path = url.toLocalFile();
            if (path.endsWith(".ppaint")) continue;
            QString err;
            Node n = importImageAsLayer(win->doc, path, false, &err);
            if (err.isEmpty() && win->rootSym()) {
                win->rootSym()->nodes.append(n);
                win->selected = n.name;
            }
        }
        win->refreshAll();
    }
};

void MainWin::refreshAll() {
    refreshLayers();
    refreshFilters();
    if (canvas) canvas->refreshItems();
}
void MainWin::refreshLayers() {
    if (!layerList) return;
    layerList->blockSignals(true);
    layerList->clear();
    Symbol *r = rootSym();
    if (r) {
        for (int i = r->nodes.size() - 1; i >= 0; i--) {
            Node &n = r->nodes[i];
            QString label = QString("%1 %2%3").arg(n.visible ? "◉" : "○", n.name,
                                n.type == "raster" ? "" : " [" + n.type + "]");
            auto *item = new QListWidgetItem(label, layerList);
            item->setData(Qt::UserRole, n.name);
            if (n.name == selected) layerList->setCurrentItem(item);
        }
    }
    layerList->blockSignals(false);
    if (Node *n = selectedNode()) {
        blendBox->setCurrentText(n->blend);
        exportBox->setCurrentText(n->exportMode);
        opacitySlider->setValue(int(n->opacity * 100));
    }
}
void MainWin::refreshFilters() {
    if (!filterList) return;
    filterList->blockSignals(true);
    filterList->clear();
    if (Node *n = selectedNode()) {
        for (auto &f : n->filters) {
            auto *item = new QListWidgetItem(QString("%1 %2").arg(f.enabled ? "◉" : "○", f.type), filterList);
            item->setData(Qt::UserRole, f.type);
        }
        if (filterList->count()) filterList->setCurrentRow(0);
    }
    filterList->blockSignals(false);
    // param sliders for current filter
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
    win.setWindowTitle("photon-paint");
    win.resize(1280, 800);
    win.doc = makeDocument("untitled", 1920, 1080);

    // initial document from args
    QString err;
    if (!opts.addLayerDoc.isEmpty()) {
        if (loadDocument(opts.addLayerDoc, win.doc, &err)) {
            win.currentPath = opts.addLayerDoc;
            Node n = importImageAsLayer(win.doc, opts.addLayerImg, false, &err);
            if (err.isEmpty()) { win.rootSym()->nodes.append(n); win.selected = n.name; }
        }
    } else if (opts.kitbash && !opts.files.isEmpty()) {
        int w = 0, h = 0;
        for (auto &f : opts.files) {
            QImage img = loadImageFile(f);
            w = qMax(w, img.width()); h = qMax(h, img.height());
        }
        if (w > 0) win.doc = makeDocument("kitbash", qMin(w, 4096), qMin(h, 4096));
        for (auto &f : opts.files) {
            QString e;
            Node n = importImageAsLayer(win.doc, f, false, &e);
            if (e.isEmpty()) { win.rootSym()->nodes.append(n); win.selected = n.name; }
        }
    } else if (!opts.files.isEmpty()) {
        QString first = opts.files[0];
        if (first.endsWith(".ppaint")) {
            if (loadDocument(first, win.doc, &err)) win.currentPath = first;
            else QMessageBox::warning(&win, "photon-paint", err);
        } else {
            // images: kitbash them
            GuiOptions o2 = opts; o2.kitbash = true;
            return runGui(o2);
        }
        for (auto &n : win.rootSym()->nodes) if (n.type == "raster") win.selected = n.name;
    }

    auto *central = new QWidget(&win);
    auto *layout = new QHBoxLayout(central);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    win.canvas = new Canvas(&win);
    layout->addWidget(win.canvas, 1);

    auto *side = new QWidget(&win);
    side->setFixedWidth(260);
    auto *sv = new QVBoxLayout(side);
    sv->setContentsMargins(6, 6, 6, 6);
    sv->setSpacing(4);
    auto *toolRow = new QHBoxLayout();
    struct ToolBtn { QString label; Tool tool; QString tip; };
    for (auto tb : QVector<ToolBtn>{{"Move", TMove, "V drag move, Shift scale, Alt rotate"},
                                    {"Brush", TBrush, "B"}, {"Erase", TEraser, "E"},
                                    {"Fill", TFill, "G"}, {"Pick", TPicker, "I"}}) {
        auto *b = new QPushButton(tb.label, side);
        b->setToolTip(tb.tip);
        b->setCheckable(true);
        if (tb.tool == TMove) b->setChecked(true);
        QObject::connect(b, &QPushButton::clicked, &win, [&win, tb, toolRow]() {
            win.tool = tb.tool;
            for (int i = 0; i < toolRow->count(); i++)
                if (auto *btn = qobject_cast<QPushButton *>(toolRow->itemAt(i)->widget()))
                    btn->setChecked(btn->text() == tb.label);
        });
        toolRow->addWidget(b);
    }
    sv->addLayout(toolRow);
    auto *colorRow = new QHBoxLayout();
    auto *colorBtn = new QPushButton("Colour", side);
    QObject::connect(colorBtn, &QPushButton::clicked, &win, [&win]() {
        QColor c = QColorDialog::getColor(win.color, &win, "Colour",
                                          QColorDialog::ShowAlphaChannel);
        if (c.isValid()) win.color = c;
    });
    colorRow->addWidget(colorBtn);
    auto *brushSlider = new QSlider(Qt::Horizontal, side);
    brushSlider->setRange(1, 256);
    brushSlider->setValue(int(win.brushSize));
    brushSlider->setToolTip("Brush size");
    QObject::connect(brushSlider, &QSlider::valueChanged, &win,
                     [&win](int v) { win.brushSize = v; });
    colorRow->addWidget(brushSlider);
    sv->addLayout(colorRow);

    sv->addWidget(new QLabel("Layers", side));
    win.layerList = new QListWidget(side);
    sv->addWidget(win.layerList, 1);
    auto *layerBtns = new QHBoxLayout();
    auto addBtn = [&](const QString &label, const QString &tip, auto fn) {
        auto *b = new QPushButton(label, side);
        b->setToolTip(tip);
        QObject::connect(b, &QPushButton::clicked, &win, fn);
        layerBtns->addWidget(b);
        return b;
    };
    addBtn("+", "New layer", [&win]() {
        win.snapshot();
        Node n; n.id = newId(); n.name = "layer" + QString::number(win.rootSym()->nodes.size() + 1);
        n.type = "raster"; n.contentW = win.doc.w; n.contentH = win.doc.h;
        win.rootSym()->nodes.append(n);
        win.selected = n.name;
        win.refreshAll();
    });
    addBtn("Import", "Kit-bash images as layers", [&win]() {
        QStringList files = QFileDialog::getOpenFileNames(
            &win, "Import as layers", {},
            "Images (*.png *.jpg *.jpeg *.webp *.bmp *.gif);;All (*)");
        if (files.isEmpty()) return;
        win.snapshot();
        for (auto &f : files) {
            QString e;
            Node n = importImageAsLayer(win.doc, f, false, &e);
            if (e.isEmpty()) { win.rootSym()->nodes.append(n); win.selected = n.name; }
        }
        win.refreshAll();
    });
    addBtn("Dup", "Duplicate layer", [&win]() {
        Node *n = win.selectedNode();
        if (!n) return;
        win.snapshot();
        Node copy = *n;
        copy.id = newId();
        copy.name = n->name + " copy";
        copy.x += 16; copy.y += 16;
        win.rootSym()->nodes.append(copy);
        win.selected = copy.name;
        win.refreshAll();
    });
    addBtn("Del", "Delete layer", [&win]() {
        Symbol *r = win.rootSym();
        for (int i = 0; i < r->nodes.size(); i++)
            if (r->nodes[i].name == win.selected) {
                win.snapshot();
                r->nodes.remove(i);
                break;
            }
        if (!r->nodes.isEmpty()) win.selected = r->nodes.last().name;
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

    auto *form = new QFormLayout();
    win.blendBox = new QComboBox(side);
    win.blendBox->addItems({"normal", "multiply", "screen", "overlay", "add",
                            "darken", "lighten", "difference", "softlight", "hardlight"});
    form->addRow("Blend", win.blendBox);
    win.exportBox = new QComboBox(side);
    win.exportBox->addItems({"inherit", "separate", "flatten", "omit", "data"});
    win.exportBox->setToolTip("Export mode");
    form->addRow("Export", win.exportBox);
    win.opacitySlider = new QSlider(Qt::Horizontal, side);
    win.opacitySlider->setRange(0, 100);
    win.opacitySlider->setValue(100);
    form->addRow("Opacity", win.opacitySlider);
    sv->addLayout(form);
    QObject::connect(win.blendBox, &QComboBox::currentTextChanged, &win, [&win](const QString &t) {
        if (Node *n = win.selectedNode()) { n->blend = t; win.canvas->refreshItems(); }
    });
    QObject::connect(win.exportBox, &QComboBox::currentTextChanged, &win, [&win](const QString &t) {
        if (Node *n = win.selectedNode()) n->exportMode = t;
    });
    QObject::connect(win.opacitySlider, &QSlider::valueChanged, &win, [&win](int v) {
        if (Node *n = win.selectedNode()) { n->opacity = v / 100.0; win.canvas->refreshItems(); }
    });
    QObject::connect(win.layerList, &QListWidget::itemClicked, &win,
                     [&win](QListWidgetItem *item) {
                         QString name = item->data(Qt::UserRole).toString();
                         // click on eye glyph area toggles visibility
                         if (win.layerList->visualItemRect(item).left() + 22 >
                             win.layerList->mapFromGlobal(QCursor::pos()).x()) {
                             if (Node *n = findNode(*win.rootSym(), name)) {
                                 n->visible = !n->visible;
                                 win.refreshAll();
                                 return;
                             }
                         }
                         win.selected = name;
                         win.refreshLayers();
                         win.refreshFilters();
                         win.canvas->update();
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
            win.canvas->updateItemFilters(n->name, n->filters); // GPU re-render only
        });
    }
    QObject::connect(addFilter, &QPushButton::clicked, &win, [&win]() {
        if (Node *n = win.selectedNode()) {
            win.snapshot();
            n->filters.append(defaultFilter(win.filterAddBox->currentText()));
            win.refreshFilters();
            win.canvas->updateItemFilters(n->name, n->filters);
        }
    });
    QObject::connect(toggleFilter, &QPushButton::clicked, &win, [&win]() {
        Node *n = win.selectedNode();
        int row = win.filterList->currentRow();
        if (n && row >= 0 && row < n->filters.size()) {
            n->filters[row].enabled = !n->filters[row].enabled;
            win.refreshFilters();
            win.canvas->updateItemFilters(n->name, n->filters);
        }
    });
    QObject::connect(delFilter, &QPushButton::clicked, &win, [&win]() {
        Node *n = win.selectedNode();
        int row = win.filterList->currentRow();
        if (n && row >= 0 && row < n->filters.size()) {
            win.snapshot();
            n->filters.remove(row);
            win.refreshFilters();
            win.canvas->updateItemFilters(n->name, n->filters);
        }
    });
    QObject::connect(win.filterList, &QListWidget::currentRowChanged, &win,
                     [&win](int) { win.refreshFilters(); });
    auto *markerCheck = new QCheckBox("Markers", side);
    markerCheck->setChecked(true);
    QObject::connect(markerCheck, &QCheckBox::toggled, &win, [&win](bool on) {
        win.showMarkers = on;
        win.canvas->update();
    });
    sv->addWidget(markerCheck);
    layout->addWidget(side);
    win.setCentralWidget(central);

    auto *fileMenu = win.menuBar()->addMenu("File");
    auto saveAs = [&win](bool alwaysDialog) {
        QString path = win.currentPath;
        if (alwaysDialog || path.isEmpty())
            path = QFileDialog::getSaveFileName(&win, "Save", path, "photon-paint (*.ppaint)");
        if (path.isEmpty()) return;
        if (!path.endsWith(".ppaint")) path += ".ppaint";
        QString e; qint64 written = 0;
        if (saveDocument(win.doc, path, false, &e, &written)) {
            win.currentPath = path;
            win.setWindowTitle("photon-paint — " + path);
            win.setStatus(QString("saved +%1 KB").arg(written / 1024));
        } else QMessageBox::warning(&win, "photon-paint", e);
    };
    fileMenu->addAction("Open…", QKeySequence::Open, &win, [&win]() {
        QString path = QFileDialog::getOpenFileName(&win, "Open", {}, "photon-paint (*.ppaint);;Images (*.png *.jpg *.webp)");
        if (path.isEmpty()) return;
        QString e;
        if (path.endsWith(".ppaint") && loadDocument(path, win.doc, &e)) {
            win.currentPath = path;
            if (!win.rootSym()->nodes.isEmpty()) win.selected = win.rootSym()->nodes.last().name;
            win.refreshAll();
            win.canvas->fit();
        } else if (!path.endsWith(".ppaint")) {
            win.snapshot();
            Node n = importImageAsLayer(win.doc, path, false, &e);
            if (e.isEmpty()) { win.rootSym()->nodes.append(n); win.selected = n.name; win.refreshAll(); }
        } else QMessageBox::warning(&win, "photon-paint", e);
    });
    fileMenu->addAction("Save", QKeySequence::Save, &win, [saveAs]() { saveAs(false); });
    fileMenu->addAction("Save As…", QKeySequence::SaveAs, &win, [saveAs]() { saveAs(true); });
    fileMenu->addAction("Export PNG/WebP…", &win, [&win]() {
        QString path = QFileDialog::getSaveFileName(&win, "Export", {}, "PNG (*.png);;WebP (*.webp)");
        if (path.isEmpty()) return;
        QString e;
        if (!exportFlatten(win.doc, path, &e)) QMessageBox::warning(&win, "photon-paint", e);
        else win.setStatus("exported " + path);
    });
    fileMenu->addAction("Export layers…", &win, [&win]() {
        QString dir = QFileDialog::getExistingDirectory(&win, "Export layers + manifest");
        if (dir.isEmpty()) return;
        QString e;
        if (!exportSeparate(win.doc, dir, &e)) QMessageBox::warning(&win, "photon-paint", e);
        else win.setStatus("exported layers to " + dir);
    });
    auto *editMenu = win.menuBar()->addMenu("Edit");
    editMenu->addAction("Undo", QKeySequence::Undo, &win, [&win]() {
        if (win.undoStack.isEmpty()) return;
        win.redoStack.append(win.doc.manifest());
        win.restore(win.undoStack.takeLast());
        win.refreshAll();
    });
    editMenu->addAction("Redo", QKeySequence::Redo, &win, [&win]() {
        if (win.redoStack.isEmpty()) return;
        win.undoStack.append(win.doc.manifest());
        win.restore(win.redoStack.takeLast());
        win.refreshAll();
    });
    auto *viewMenu = win.menuBar()->addMenu("View");
    viewMenu->addAction("Fit", QKeySequence("F"), &win, [&win]() { win.canvas->fit(); });

    win.refreshAll();
    win.show();
    QTimer::singleShot(0, &win, [&win]() { win.canvas->fit(); });
    if (!opts.screenshot.isEmpty()) {
        QTimer::singleShot(700, &win, [&win, opts]() {
            QImage shot = win.grab().toImage();
            shot.save(opts.screenshot);
            QApplication::quit();
        });
    }
    return QApplication::exec();
}
