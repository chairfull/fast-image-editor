#include "core.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUuid>
#include <QtEndian>
#include <QBuffer>
#include <QRegularExpression>
#include <QPainterPath>
#include <algorithm>
#include <cmath>
#include <functional>
#include <cstring>
#include <thread>
#include <vector>
#include <atomic>
#include <QSettings>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QTextLayout>
#include <QGlyphRun>
#include <QStandardPaths>
#include <QXmlStreamReader>
#include <QGuiApplication>
#include <QProcess>
#include <QTemporaryFile>
#include <dlfcn.h>
#include <cstdio>
#include <unistd.h>
#include <zstd.h>

namespace pp {

QString newId() { return QUuid::createUuid().toString(QUuid::WithoutBraces).left(8); }
QString sha256Hex(const QByteArray &d) {
    return QString::fromLatin1(QCryptographicHash::hash(d, QCryptographicHash::Sha256).toHex());
}
QString fileSha256(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(&f);
    return QString::fromLatin1(h.result().toHex());
}

// ---- WebP via dlopen (no Qt plugin / dev headers needed) ----
typedef size_t (*WebPEncodeFn)(const uint8_t *, int, int, int, float, uint8_t **);
typedef uint8_t *(*WebPDecodeFn)(const uint8_t *, size_t, int *, int *);
typedef void (*WebPFreeFn)(void *);
static void *webpSym(const char *name) {
    static void *lib = dlopen("libwebp.so.7", RTLD_NOW);
    return lib ? dlsym(lib, name) : nullptr;
}
static QImage decodeImageBytes(const QByteArray &data);
QImage loadImageFile(const QString &path, QString *err) {
    QImageReader r(path);
    r.setAutoTransform(true);
    QImage img = r.read();
    if (!img.isNull()) return img.convertToFormat(QImage::Format_RGBA8888);
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        QByteArray data = f.readAll();
        auto dec = (WebPDecodeFn)webpSym("WebPDecodeRGBA");
        auto fre = (WebPFreeFn)webpSym("WebPFree");
        int w = 0, h = 0;
        if (dec) {
            uint8_t *px = dec((const uint8_t *)data.constData(), data.size(), &w, &h);
            if (px && w > 0 && h > 0) {
                QImage out(px, w, h, w * 4, QImage::Format_RGBA8888);
                QImage copy = out.copy();
                if (fre) fre(px);
                return copy;
            }
        }
    }
    {
        QFile f2(path);
        if (f2.open(QIODevice::ReadOnly)) {
            QImage img2 = decodeImageBytes(f2.readAll());
            if (!img2.isNull()) return img2;
        }
    }
    if (err) *err = "cannot load image: " + path;
    return {};
}
bool saveImageFile(const QImage &imgIn, const QString &path, int quality, QString *err) {
    QImage img = imgIn.convertToFormat(QImage::Format_RGBA8888);
    if (path.endsWith(".webp", Qt::CaseInsensitive)) {
        auto enc = (WebPEncodeFn)webpSym(quality >= 100 ? "WebPEncodeLosslessRGBA" : "WebPEncodeRGBA");
        auto fre = (WebPFreeFn)webpSym("WebPFree");
        if (!enc) { if (err) *err = "libwebp not available"; return false; }
        uint8_t *out = nullptr;
        size_t n = enc(img.constBits(), img.width(), img.height(), img.bytesPerLine(),
                       quality >= 100 ? 100.0f : float(quality), &out);
        if (!n || !out) { if (err) *err = "webp encode failed"; return false; }
        QFile f(path);
        bool ok = f.open(QIODevice::WriteOnly) && f.write((const char *)out, n) == qint64(n);
        if (fre) fre(out);
        if (!ok && err) *err = "cannot write " + path;
        return ok;
    }
    // Qt PNG quality 100 = uncompressed; use default compression for PNG.
    int q = path.endsWith(".png", Qt::CaseInsensitive) ? -1 : quality;
    if (!img.save(path, nullptr, q)) {
        if (err) *err = "cannot save " + path;
        return false;
    }
    return true;
}

static QByteArray encodeWebP(const QImage &imgIn, int quality) {
    QImage img = imgIn.convertToFormat(QImage::Format_RGBA8888);
    auto enc = (WebPEncodeFn)webpSym("WebPEncodeRGBA");
    auto fre = (WebPFreeFn)webpSym("WebPFree");
    if (!enc) return {};
    uint8_t *out = nullptr;
    size_t n = enc(img.constBits(), img.width(), img.height(), img.bytesPerLine(),
                   float(quality), &out);
    if (!n || !out) return {};
    QByteArray bytes((const char *)out, int(n));
    if (fre) fre(out);
    return bytes;
}
static QImage decodeViaFfmpeg(const QByteArray &data) {
    // AVIF/JXL sources: no Qt plugin here; ffmpeg if present (optional dep)
    QTemporaryFile in(QDir::tempPath() + "/pp-src-XXXXXX");
    if (!in.open()) return {};
    in.write(data);
    in.flush();
    QString outPath = in.fileName() + ".png";
    QProcess proc;
    proc.start("ffmpeg", {"-y", "-v", "error", "-i", in.fileName(), outPath});
    if (!proc.waitForFinished(30000) || proc.exitCode() != 0) return {};
    QImage img(outPath);
    QFile::remove(outPath);
    return img.isNull() ? QImage() : img.convertToFormat(QImage::Format_RGBA8888);
}
static QImage decodeImageBytes(const QByteArray &data) {
    QImage img;
    if (img.loadFromData(data)) return img.convertToFormat(QImage::Format_RGBA8888);
    auto dec = (WebPDecodeFn)webpSym("WebPDecodeRGBA");
    auto fre = (WebPFreeFn)webpSym("WebPFree");
    int w = 0, h = 0;
    if (dec) {
        uint8_t *px = dec((const uint8_t *)data.constData(), data.size(), &w, &h);
        if (px && w > 0 && h > 0) {
            QImage out(px, w, h, w * 4, QImage::Format_RGBA8888);
            QImage copy = out.copy();
            if (fre) fre(px);
            return copy;
        }
    }
    return decodeViaFfmpeg(data);  // AVIF etc: no Qt plugin, ffmpeg if present
}
// ---- filters ----
QStringList filterTypes() {
    return {"brightness_contrast", "hsv", "gamma_levels", "invert", "grayscale",
            "blur", "sharpen", "posterize", "threshold"};
}
QVector<ParamSpec> filterParamSpecs(const QString &t) {
    if (t == "brightness_contrast") return {{"brightness", -1, 1, 0}, {"contrast", -1, 1, 0}};
    if (t == "hsv") return {{"hue", -180, 180, 0}, {"saturation", 0, 3, 1}, {"value", 0, 3, 1}};
    if (t == "gamma_levels") return {{"gamma", 0.1, 4, 1}, {"in_black", 0, 0.9, 0}, {"in_white", 0.1, 1, 1}};
    if (t == "blur") return {{"radius", 0, 32, 4}};
    if (t == "sharpen") return {{"amount", 0, 4, 1}};
    if (t == "posterize") return {{"levels", 2, 32, 6}};
    if (t == "threshold") return {{"level", 0, 1, 0.5}};
    if (t == "grayscale") return {{"amount", 0, 1, 1}};
    return {};
}
Filter defaultFilter(const QString &type) {
    Filter f; f.type = type;
    for (auto &s : filterParamSpecs(type)) f.params[s.name] = s.def;
    return f;
}
int filterTypeIndex(const QString &t) { return filterTypes().indexOf(t); }
void filterParamsVec4(const Filter &f, float out[4]) {
    out[0] = out[1] = out[2] = out[3] = 0;
    auto specs = filterParamSpecs(f.type);
    for (int i = 0; i < specs.size() && i < 4; i++)
        out[i] = float(f.params.value(specs[i].name, specs[i].def));
}
static inline int clamp255(double v) { return v < 0 ? 0 : v > 255 ? 255 : int(v + 0.5); }

QImage applyFilterCpu(const QImage &in, const Filter &f) {
    if (!f.enabled || in.isNull()) return in;
    QImage img = in.convertToFormat(QImage::Format_RGBA8888);
    const int W = img.width(), H = img.height();
    auto P = [&](const char *n, double d) { return f.params.value(n, d); };
    if (f.type == "blur" || f.type == "sharpen") {
        if (f.type == "sharpen") {
            double a = P("amount", 1);
            QImage src = img;
            for (int y = 0; y < H; y++) {
                const uchar *up = src.constScanLine(qMax(0, y - 1));
                const uchar *mid = src.constScanLine(y);
                const uchar *dn = src.constScanLine(qMin(H - 1, y + 1));
                uchar *dst = img.scanLine(y);
                for (int x = 0; x < W; x++) {
                    int xl = qMax(0, x - 1) * 4, xr = qMin(W - 1, x + 1) * 4, xc = x * 4;
                    for (int c = 0; c < 3; c++) {
                        double v = mid[xc + c] * (1 + 4 * a) - a * (up[xc + c] + dn[xc + c] + mid[xl + c] + mid[xr + c]);
                        dst[xc + c] = uchar(clamp255(v));
                    }
                }
            }
            return img;
        }
        int r = int(P("radius", 4) + 0.5);
        if (r <= 0) return img;
        // separable box blur, two passes, premultiplied-ish (alpha blurred too)
        for (int pass = 0; pass < 2; pass++) {
            QImage src = img;
            for (int y = 0; y < H; y++) {
                // horizontal
                QVector<int> acc(4, 0);
                auto add = [&](int x, int sign) {
                    const uchar *p = src.constScanLine(y) + qBound(0, x, W - 1) * 4;
                    for (int c = 0; c < 4; c++) acc[c] += sign * p[c];
                };
                for (int x = -r; x <= r; x++) add(x, 1);
                uchar *dst = img.scanLine(y);
                int n = 2 * r + 1;
                for (int x = 0; x < W; x++) {
                    for (int c = 0; c < 4; c++) dst[x * 4 + c] = uchar(acc[c] / n);
                    add(x - r, -1); add(x + r + 1, 1);
                }
            }
            src = img;
            QVector<int> acc(W * 4, 0);
            auto addRow = [&](int y, int sign) {
                const uchar *p = src.constScanLine(qBound(0, y, H - 1));
                for (int i = 0; i < W * 4; i++) acc[i] += sign * p[i];
            };
            for (int y = -r; y <= r; y++) addRow(y, 1);
            int n = 2 * r + 1;
            for (int y = 0; y < H; y++) {
                uchar *dst = img.scanLine(y);
                for (int i = 0; i < W * 4; i++) dst[i] = uchar(acc[i] / n);
                addRow(y - r, -1); addRow(y + r + 1, 1);
            }
        }
        return img;
    }
    // pointwise via LUT where possible
    uchar lut[256];
    bool useLut = false;
    if (f.type == "brightness_contrast") {
        double b = P("brightness", 0) * 255, c = P("contrast", 0);
        double factor = c >= 0 ? 1.0 / qMax(0.01, 1.0 - c) : 1.0 + c;
        for (int i = 0; i < 256; i++) lut[i] = uchar(clamp255((i - 127.5) * factor + 127.5 + b));
        useLut = true;
    } else if (f.type == "gamma_levels") {
        double g = P("gamma", 1), ib = P("in_black", 0), iw = qMax(ib + 0.01, P("in_white", 1));
        for (int i = 0; i < 256; i++) {
            double v = qBound(0.0, (i / 255.0 - ib) / (iw - ib), 1.0);
            lut[i] = uchar(clamp255(255 * std::pow(v, 1.0 / g)));
        }
        useLut = true;
    } else if (f.type == "invert") {
        for (int i = 0; i < 256; i++) lut[i] = uchar(255 - i);
        useLut = true;
    } else if (f.type == "posterize") {
        int lv = qMax(2, int(P("levels", 6)));
        for (int i = 0; i < 256; i++) {
            int q = int(i / 255.0 * (lv - 1) + 0.5);
            lut[i] = uchar(clamp255(255.0 * q / (lv - 1)));
        }
        useLut = true;
    }
    double hueShift = P("hue", 0) / 360.0, satMul = P("saturation", 1), valMul = P("value", 1);
    double grayAmt = P("amount", 1), thresh = P("level", 0.5) * 255;
    for (int y = 0; y < H; y++) {
        uchar *p = img.scanLine(y);
        for (int x = 0; x < W; x++, p += 4) {
            if (useLut) { p[0] = lut[p[0]]; p[1] = lut[p[1]]; p[2] = lut[p[2]]; continue; }
            double r = p[0] / 255.0, g = p[1] / 255.0, b = p[2] / 255.0;
            if (f.type == "grayscale" || f.type == "threshold") {
                double lum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                if (f.type == "threshold") {
                    uchar v = lum * 255 >= thresh ? 255 : 0;
                    p[0] = p[1] = p[2] = v;
                } else {
                    p[0] = uchar(clamp255(255 * (r + (lum - r) * grayAmt)));
                    p[1] = uchar(clamp255(255 * (g + (lum - g) * grayAmt)));
                    p[2] = uchar(clamp255(255 * (b + (lum - b) * grayAmt)));
                }
            } else if (f.type == "hsv") {
                double mx = qMax(r, qMax(g, b)), mn = qMin(r, qMin(g, b)), d = mx - mn;
                double h = 0;
                if (d > 1e-9) {
                    if (mx == r) h = std::fmod((g - b) / d, 6.0);
                    else if (mx == g) h = (b - r) / d + 2;
                    else h = (r - g) / d + 4;
                    h /= 6.0; if (h < 0) h += 1;
                }
                double s = mx > 1e-9 ? d / mx : 0, v = mx;
                h = std::fmod(h + hueShift, 1.0); if (h < 0) h += 1;
                s = qBound(0.0, s * satMul, 1.0); v = qBound(0.0, v * valMul, 1.0);
                double c = v * s, xx = c * (1 - std::fabs(std::fmod(h * 6, 6.0) - 3) + 0); // placeholder fixed below
                xx = c * (1 - std::fabs(std::fmod(h * 6, 2.0) - 1));
                double m = v - c, rr = 0, gg = 0, bb = 0;
                int seg = int(h * 6) % 6;
                if (seg == 0) { rr = c; gg = xx; } else if (seg == 1) { rr = xx; gg = c; }
                else if (seg == 2) { gg = c; bb = xx; } else if (seg == 3) { gg = xx; bb = c; }
                else if (seg == 4) { rr = xx; bb = c; } else { rr = c; bb = xx; }
                p[0] = uchar(clamp255(255 * (rr + m)));
                p[1] = uchar(clamp255(255 * (gg + m)));
                p[2] = uchar(clamp255(255 * (bb + m)));
            }
        }
    }
    return img;
}
QImage applyFiltersCpu(QImage img, const QVector<Filter> &fs) {
    for (auto &f : fs) if (f.enabled) img = applyFilterCpu(img, f);
    return img;
}

const char *FILTER_FRAG = R"GLSL(
#version 330 core
uniform sampler2D uTex;
uniform int uType;
uniform vec4 uP;
uniform vec2 uTexel;
in vec2 vUv;
out vec4 frag;
vec3 rgb2hsv(vec3 c){
  vec4 K=vec4(0.,-1./3.,2./3.,-1.);
  vec4 p=mix(vec4(c.bg,K.wz),vec4(c.gb,K.xy),step(c.b,c.g));
  vec4 q=mix(vec4(p.xyw,c.r),vec4(c.r,p.yzx),step(p.x,c.r));
  float d=q.x-min(q.w,q.y);
  return vec3(abs(q.z+(q.w-q.y)/(6.*d+1e-10)),d/(q.x+1e-10),q.x);
}
vec3 hsv2rgb(vec3 c){
  vec3 p=abs(fract(c.xxx+vec3(0.,2./3.,1./3.))*6.-3.);
  return c.z*mix(vec3(1.),clamp(p-1.,0.,1.),c.y);
}
void main(){
  vec4 col=texture(uTex,vUv);
  if(uType==0){ // brightness_contrast
    float f=uP.y>=0.?1./max(.01,1.-uP.y):1.+uP.y;
    col.rgb=clamp((col.rgb-.5)*f+.5+uP.x,0.,1.);
  }else if(uType==1){ // hsv
    vec3 hsv=rgb2hsv(col.rgb);
    hsv.x=fract(hsv.x+uP.x/360.);
    hsv.y=clamp(hsv.y*uP.y,0.,1.);
    hsv.z=clamp(hsv.z*uP.z,0.,1.);
    col.rgb=hsv2rgb(hsv);
  }else if(uType==2){ // gamma_levels
    vec3 v=clamp((col.rgb-uP.y)/max(.01,uP.z-uP.y),0.,1.);
    col.rgb=pow(v,vec3(1./uP.x));
  }else if(uType==3){ col.rgb=1.-col.rgb; }
  else if(uType==4){
    float lum=dot(col.rgb,vec3(.2126,.7152,.0722));
    col.rgb=mix(col.rgb,vec3(lum),uP.x);
  }else if(uType==5){ // blur: 9-tap gaussian-ish scaled by radius
    float r=max(uP.x,0.);
    vec4 acc=col*4.;
    acc+=texture(uTex,vUv+vec2(uTexel.x*r,0.))*2.;
    acc+=texture(uTex,vUv-vec2(uTexel.x*r,0.))*2.;
    acc+=texture(uTex,vUv+vec2(0.,uTexel.y*r))*2.;
    acc+=texture(uTex,vUv-vec2(0.,uTexel.y*r))*2.;
    acc+=texture(uTex,vUv+uTexel*r);
    acc+=texture(uTex,vUv-uTexel*r);
    acc+=texture(uTex,vUv+vec2(uTexel.x,-uTexel.y)*r);
    acc+=texture(uTex,vUv+vec2(-uTexel.x,uTexel.y)*r);
    col=acc/16.;
  }else if(uType==6){ // sharpen
    vec3 s=texture(uTex,vUv+vec2(uTexel.x,0.)).rgb+texture(uTex,vUv-vec2(uTexel.x,0.)).rgb
          +texture(uTex,vUv+vec2(0.,uTexel.y)).rgb+texture(uTex,vUv-vec2(0.,uTexel.y)).rgb;
    col.rgb=clamp(col.rgb*(1.+4.*uP.x)-uP.x*s,0.,1.);
  }else if(uType==7){ // posterize
    float lv=max(uP.x,2.);
    col.rgb=floor(col.rgb*(lv-1.)+.5)/(lv-1.);
  }else if(uType==8){
    float lum=dot(col.rgb,vec3(.2126,.7152,.0722));
    col.rgb=vec3(step(uP.x,lum));
  }
  frag=col;
}
)GLSL";

// ---- model JSON ----
QJsonObject Filter::toJson() const {
    QJsonObject o{{"type", type}, {"enabled", enabled}};
    QJsonObject p;
    for (auto it = params.begin(); it != params.end(); ++it) p[it.key()] = it.value();
    o["params"] = p;
    return o;
}
Filter Filter::fromJson(const QJsonObject &o) {
    Filter f = defaultFilter(o["type"].toString());
    f.enabled = o["enabled"].toBool(true);
    QJsonObject p = o["params"].toObject();
    for (auto it = p.begin(); it != p.end(); ++it) f.params[it.key()] = it.value().toDouble();
    return f;
}
QJsonObject Marker::toJson() const {
    QJsonObject o{{"id", id}, {"name", name}, {"type", type}, {"x", x}, {"y", y}, {"w", w}, {"h", h}};
    QJsonArray pts;
    for (auto &pt : points) pts.append(QJsonArray{pt.x(), pt.y()});
    if (!pts.isEmpty()) o["points"] = pts;
    return o;
}
Marker Marker::fromJson(const QJsonObject &o) {
    Marker m;
    m.id = o["id"].toString(newId()); m.name = o["name"].toString();
    m.type = o["type"].toString("point");
    m.x = o["x"].toDouble(); m.y = o["y"].toDouble();
    m.w = o["w"].toDouble(); m.h = o["h"].toDouble();
    for (auto v : o["points"].toArray()) {
        QJsonArray a = v.toArray();
        if (a.size() == 2) m.points.append({a[0].toDouble(), a[1].toDouble()});
    }
    return m;
}
QJsonObject Placement::toJson() const {
    return {{"symbol", symbolId}, {"cell", QJsonArray{cellX, cellY}}, {"use_cell", useCell},
            {"x", x}, {"y", y}, {"rotation", rotation}, {"scale", QJsonArray{scaleX, scaleY}},
            {"flip", QJsonArray{flipX, flipY}}, {"variant", variant}};
}
Placement Placement::fromJson(const QJsonObject &o) {
    Placement p;
    p.symbolId = o["symbol"].toString();
    QJsonArray c = o["cell"].toArray();
    if (c.size() == 2) { p.cellX = c[0].toInt(); p.cellY = c[1].toInt(); }
    p.useCell = o["use_cell"].toBool(true);
    p.x = o["x"].toDouble(); p.y = o["y"].toDouble(); p.rotation = o["rotation"].toDouble();
    QJsonArray s = o["scale"].toArray();
    if (s.size() == 2) { p.scaleX = s[0].toDouble(1); p.scaleY = s[1].toDouble(1); }
    QJsonArray fl = o["flip"].toArray();
    if (fl.size() == 2) { p.flipX = fl[0].toBool(); p.flipY = fl[1].toBool(); }
    p.variant = o["variant"].toString();
    return p;
}
QJsonObject Island::toJson() const {
    QJsonObject o{{"x", x}, {"y", y}, {"w", w}, {"h", h}, {"hash", hash}};
    if (alphaContour) o["alpha_contour"] = true;
    if (!contour.isEmpty()) {
        QJsonArray a;
        for (auto &pt : contour) a.append(QJsonArray{pt.x(), pt.y()});
        o["contour"] = a;
    }
    return o;
}
Island Island::fromJson(const QJsonObject &o) {
    Island i;
    i.x = o["x"].toInt(); i.y = o["y"].toInt();
    i.w = o["w"].toInt(); i.h = o["h"].toInt();
    i.hash = o["hash"].toString();
    i.alphaContour = o["alpha_contour"].toBool(false);
    for (auto v : o["contour"].toArray()) {
        QJsonArray pt = v.toArray();
        if (pt.size() == 2) i.contour.append({pt[0].toDouble(), pt[1].toDouble()});
    }
    return i;
}
QTransform Node::transform() const {
    QTransform t;
    t.translate(x, y);
    t.rotate(rotation);
    t.scale(scaleX * (flipX ? -1 : 1), scaleY * (flipY ? -1 : 1));
    return t;
}
static QJsonObject tilesJson(const QMap<QString, QString> &tiles) {
    QJsonObject o;
    for (auto it = tiles.begin(); it != tiles.end(); ++it) o[it.key()] = it.value();
    return o;
}
static QMap<QString, QString> tilesFromJson(const QJsonObject &o) {
    QMap<QString, QString> m;
    for (auto it = o.begin(); it != o.end(); ++it) m[it.key()] = it.value().toString();
    return m;
}
// ---- camera projection quick options ----
// Exact presets (yaw/pitch deg, eye direction; front face is +Z):
//  perspective  projection only, angles kept      ortho  projection only
//  isometric    ortho yaw -45 pitch 35.264 (=atan(1/sqrt2), axes equal, 120 deg)
//  dimetric     ortho yaw -30 pitch 26.565 (=atan(0.5); X/Y axes equal length)
//  trimetric    ortho yaw -35 pitch 25 (all three axes differ)
//  cabinet      oblique front (yaw/pitch 0), depth 45 deg, scale 0.5
//  cavalier     oblique front, depth 45 deg, scale 1.0
//  military     oblique plan (yaw 0 pitch 90), height axis -135 deg, scale 1.0
//  top/plan     ortho yaw 0 pitch 90   front ortho 0/0   side ortho yaw 90/0
//  curvilinear  perspective + radial remap, curve strength kept
QStringList cameraPresets() {
    return {"perspective", "ortho", "isometric", "dimetric", "trimetric",
            "cabinet", "cavalier", "military", "top", "front", "side",
            "curvilinear"};
}
bool applyCameraPreset(Node &n, const QString &presetIn, QString *err) {
    QString p = presetIn.toLower();
    if (p == "plan") p = "top";
    if (p == "orthographic" || p == "parallel") p = "ortho";
    if (p == "fisheye") p = "curvilinear";
    if (p == "perspective") { n.camProjection = "perspective"; return true; }
    if (p == "ortho") { n.camProjection = "ortho"; return true; }
    if (p == "oblique") { n.camProjection = "oblique"; return true; }
    if (p == "curvilinear") { n.camProjection = "curvilinear"; return true; }
    if (p == "isometric") {
        n.camProjection = "ortho"; n.camYaw = -45; n.camPitch = 35.26438968;
    } else if (p == "dimetric") {
        n.camProjection = "ortho"; n.camYaw = -30; n.camPitch = 26.56505118;
    } else if (p == "trimetric") {
        n.camProjection = "ortho"; n.camYaw = -35; n.camPitch = 25;
    } else if (p == "cabinet") {
        n.camProjection = "oblique"; n.camYaw = 0; n.camPitch = 0;
        n.obliqueAngle = 45; n.obliqueScale = 0.5;
    } else if (p == "cavalier") {
        n.camProjection = "oblique"; n.camYaw = 0; n.camPitch = 0;
        n.obliqueAngle = 45; n.obliqueScale = 1.0;
    } else if (p == "military") {
        n.camProjection = "oblique"; n.camYaw = 0; n.camPitch = 90;
        n.obliqueAngle = -135; n.obliqueScale = 1.0;
    } else if (p == "top") {
        n.camProjection = "ortho"; n.camYaw = 0; n.camPitch = 90;
    } else if (p == "front") {
        n.camProjection = "ortho"; n.camYaw = 0; n.camPitch = 0;
    } else if (p == "side") {
        n.camProjection = "ortho"; n.camYaw = 90; n.camPitch = 0;
    } else {
        if (err) *err = "bad projection " + presetIn + " (" +
                        cameraPresets().join("|") + "|oblique)";
        return false;
    }
    return true;
}
QString cameraPresetName(const Node &n) {
    auto near = [](double a, double b) { return std::abs(a - b) < 0.01; };
    if (n.camProjection == "ortho") {
        if (near(n.camYaw, -45) && near(n.camPitch, 35.26438968)) return "isometric";
        if (near(n.camYaw, -30) && near(n.camPitch, 26.56505118)) return "dimetric";
        if (near(n.camYaw, -35) && near(n.camPitch, 25)) return "trimetric";
        if (near(n.camYaw, 0) && near(n.camPitch, 90)) return "top";
        if (near(n.camYaw, 0) && near(n.camPitch, 0)) return "front";
        if (near(n.camYaw, 90) && near(n.camPitch, 0)) return "side";
        return "ortho";
    }
    if (n.camProjection == "oblique") {
        if (near(n.camYaw, 0) && near(n.camPitch, 0) &&
            near(n.obliqueAngle, 45) && near(n.obliqueScale, 0.5)) return "cabinet";
        if (near(n.camYaw, 0) && near(n.camPitch, 0) &&
            near(n.obliqueAngle, 45) && near(n.obliqueScale, 1.0)) return "cavalier";
        if (near(n.camYaw, 0) && near(n.camPitch, 90) &&
            near(n.obliqueAngle, -135) && near(n.obliqueScale, 1.0)) return "military";
        return "";
    }
    if (n.camProjection == "curvilinear") return "curvilinear";
    return "perspective";
}
QJsonObject cameraJson(const Node &n) {
    QJsonObject o{{"yaw", n.camYaw}, {"pitch", n.camPitch},
                  {"distance", n.camDist}, {"fov", n.camFov},
                  {"projection", n.camProjection},
                  {"target", QJsonArray{n.camTargetX, n.camTargetY, n.camTargetZ}}};
    if (n.camProjection == "oblique") {
        o["oblique_angle"] = n.obliqueAngle;
        o["oblique_scale"] = n.obliqueScale;
    }
    if (n.camProjection == "curvilinear") o["curve"] = n.camCurve;
    QString preset = cameraPresetName(n);
    if (!preset.isEmpty()) o["preset"] = preset;
    return o;
}
QJsonObject Node::toJson() const {
    QJsonObject o{{"id", id}, {"name", name}, {"type", type}, {"visible", visible},
                  {"opacity", opacity}, {"blend", blend}, {"export", exportMode},
                  {"x", x}, {"y", y}, {"scale", QJsonArray{scaleX, scaleY}},
                  {"rotation", rotation}, {"flip", QJsonArray{flipX, flipY}}, {"frame", frame}};
    if (inheritAlpha) o["inherit_alpha"] = true;
    if (alphaLock) o["alpha_lock"] = true;
    if (!tags.isEmpty()) o["tags"] = QJsonArray::fromStringList(tags);
    if (storage != "inherit") o["storage"] = storage;
    if (!variantGroup.isEmpty()) { o["variant_group"] = variantGroup; o["variant_option"] = variantOption; }
    if (!filters.isEmpty()) {
        QJsonArray a; for (auto &f : filters) a.append(f.toJson());
        o["filters"] = a;
    }
    if (type == "raster") {
        o["tiles"] = tilesJson(tiles);
        o["content"] = QJsonArray{contentW, contentH};
        if (!sourcePath.isEmpty() || !sourceBlob.isEmpty()) {
            o["source"] = sourcePath; o["source_hash"] = sourceHash; o["linked"] = linked;
        }
        if (!sourceBlob.isEmpty()) {
            o["source_blob"] = sourceBlob; o["source_format"] = sourceFormat;
            if (!sourceQuality.isEmpty()) o["source_quality"] = sourceQuality;
        }
        if (sourceOrigW > 0) o["source_orig"] = QJsonArray{sourceOrigW, sourceOrigH};
        if (!deltaTiles.isEmpty()) o["delta_tiles"] = tilesJson(deltaTiles);
        if (!islands.isEmpty()) {
            QJsonArray a; for (auto &i : islands) a.append(i.toJson());
            o["islands"] = a;
        }
    } else if (type == "group") {
        QJsonArray a; for (auto &c : children) a.append(c.toJson());
        o["children"] = a;
    } else if (type == "instance" || type == "stamp") {
        o["symbol"] = symbolId;
        if (!clipName.isEmpty()) { o["clip"] = clipName; o["clip_frame"] = clipFrame; }
        if (!variantChoices.isEmpty()) {
            QJsonObject vc;
            for (auto it = variantChoices.begin(); it != variantChoices.end(); ++it) vc[it.key()] = it.value();
            o["variant_choices"] = vc;
        }
        if (type == "stamp") {
            o["grid"] = QJsonArray{gridW, gridH};
            QJsonArray a; for (auto &p : placements) a.append(p.toJson());
            o["placements"] = a;
        }
    } else if (type == "marker") {
        QJsonArray a; for (auto &m : markers) a.append(m.toJson());
        o["markers"] = a;
    } else if (type == "text") {
        o["text"] = text;
        QJsonObject fr{{"family", fontFamily}, {"style", fontStyle}};
        if (!fontPath.isEmpty()) fr["path"] = fontPath;
        if (!fontHash.isEmpty()) fr["hash"] = fontHash;
        if (!fontFallbacks.isEmpty()) fr["fallbacks"] = QJsonArray::fromStringList(fontFallbacks);
        o["font"] = fr;
        o["font_size"] = fontSize; o["letter_spacing"] = letterSpacing;
        o["line_height"] = lineHeight; o["box_w"] = boxW;
        o["align"] = align; o["color"] = textColor; o["anchor"] = anchor;
        if (textStrokeW > 0) { o["stroke_w"] = textStrokeW; o["stroke_color"] = strokeColor; }
        if (!textLayout.isEmpty()) o["layout"] = textLayout;
    } else if (type == "shape") {
        o["shape"] = shapeKind;
        o["size"] = QJsonArray{shapeW, shapeH};
        if (shapeKind == "rounded") o["radius"] = cornerRadius;
        auto pts = [](const QVector<QPointF> &v) {
            QJsonArray a; for (auto &pt : v) a.append(QJsonArray{pt.x(), pt.y()}); return a;
        };
        if (!shapePoints.isEmpty()) o["points"] = pts(shapePoints);
        if (!shapeCtrls.isEmpty()) o["ctrls"] = pts(shapeCtrls);
        o["mode"] = shapeMode;
        o["fill"] = fill;
        if (!fill2.isEmpty()) o["fill2"] = fill2;
        o["outline"] = shapeStroke; o["outline_w"] = shapeStrokeW;
        o["tag"] = semanticTag;
    } else if (type == "model") {
        o["model"] = QJsonObject{{"path", modelPath}, {"hash", modelHash}};
        o["size"] = QJsonArray{modelW, modelH};
        o["camera"] = cameraJson(*this);
        o["light"] = QJsonObject{{"yaw", lightYaw}, {"pitch", lightPitch},
                                 {"intensity", lightIntensity}, {"ambient", ambient}};
    } else if (type == "primitive") {
        o["primitive"] = primKind;
        o["prim_size"] = QJsonArray{primW, primH, primD};
        o["color"] = primColor;
        if (!faceColors.isEmpty())
            o["face_colors"] = QJsonArray::fromStringList(faceColors);
        if (primFlipped) o["flipped"] = true;
        if (primHideFront) o["hide_front"] = true;
        if (primEdges) o["edges"] = true;
        if (!primSmooth) o["smooth"] = false;
        o["segments"] = primSegments; o["rings"] = primRings;
        o["size"] = QJsonArray{modelW, modelH};
        o["camera"] = cameraJson(*this);
        o["light"] = QJsonObject{{"yaw", lightYaw}, {"pitch", lightPitch},
                                 {"intensity", lightIntensity}, {"ambient", ambient}};
    } else if (type == "fill") {
        o["color"] = fill;
        if (!fill2.isEmpty()) o["fill2"] = fill2;
        o["size"] = QJsonArray{shapeW, shapeH};
    }
    if (!maskTiles.isEmpty()) {
        o["mask_tiles"] = tilesJson(maskTiles);
        o["mask_enabled"] = maskEnabled; o["mask_invert"] = maskInvert;
    }
    if (hasPersp) {
        QJsonArray a; for (auto &pt : perspCorners) a.append(QJsonArray{pt.x(), pt.y()});
        o["perspective"] = QJsonObject{{"corners", a}, {"tilt_x", tiltX},
                                       {"tilt_y", tiltY}, {"distance", perspDist}};
    }
    return o;
}
Node Node::fromJson(const QJsonObject &o) {
    Node n;
    n.id = o["id"].toString(newId()); n.name = o["name"].toString();
    n.type = o["type"].toString("raster");
    n.visible = o["visible"].toBool(true);
    n.inheritAlpha = o["inherit_alpha"].toBool(false);
    n.alphaLock = o["alpha_lock"].toBool(false);
    n.opacity = o["opacity"].toDouble(1);
    n.blend = o["blend"].toString("normal");
    n.exportMode = o["export"].toString("inherit");
    for (auto v : o["tags"].toArray()) n.tags.append(v.toString());
    n.storage = o["storage"].toString("inherit");
    n.x = o["x"].toDouble(); n.y = o["y"].toDouble();
    QJsonArray s = o["scale"].toArray();
    if (s.size() == 2) { n.scaleX = s[0].toDouble(1); n.scaleY = s[1].toDouble(1); }
    n.rotation = o["rotation"].toDouble();
    QJsonArray fl = o["flip"].toArray();
    if (fl.size() == 2) { n.flipX = fl[0].toBool(); n.flipY = fl[1].toBool(); }
    n.frame = o["frame"].toInt(-1);
    n.variantGroup = o["variant_group"].toString();
    n.variantOption = o["variant_option"].toString();
    for (auto v : o["filters"].toArray()) n.filters.append(Filter::fromJson(v.toObject()));
    n.tiles = tilesFromJson(o["tiles"].toObject());
    QJsonArray c = o["content"].toArray();
    if (c.size() == 2) { n.contentW = c[0].toInt(); n.contentH = c[1].toInt(); }
    n.sourcePath = o["source"].toString();
    n.sourceHash = o["source_hash"].toString();
    n.linked = o["linked"].toBool(false);
    n.sourceBlob = o["source_blob"].toString();
    n.sourceFormat = o["source_format"].toString();
    n.sourceQuality = o["source_quality"].toString();
    {
        QJsonArray so = o["source_orig"].toArray();
        if (so.size() == 2) { n.sourceOrigW = so[0].toInt(); n.sourceOrigH = so[1].toInt(); }
    }
    n.deltaTiles = tilesFromJson(o["delta_tiles"].toObject());
    for (auto v : o["islands"].toArray()) n.islands.append(Island::fromJson(v.toObject()));
    n.maskTiles = tilesFromJson(o["mask_tiles"].toObject());
    n.maskEnabled = o["mask_enabled"].toBool(false);
    n.maskInvert = o["mask_invert"].toBool(false);
    for (auto v : o["children"].toArray()) n.children.append(Node::fromJson(v.toObject()));
    n.symbolId = o["symbol"].toString();
    n.clipName = o["clip"].toString();
    n.clipFrame = o["clip_frame"].toInt(0);
    QJsonObject vc = o["variant_choices"].toObject();
    for (auto it = vc.begin(); it != vc.end(); ++it) n.variantChoices[it.key()] = it.value().toString();
    QJsonArray g = o["grid"].toArray();
    if (g.size() == 2) { n.gridW = g[0].toDouble(64); n.gridH = g[1].toDouble(64); }
    for (auto v : o["placements"].toArray()) n.placements.append(Placement::fromJson(v.toObject()));
    for (auto v : o["markers"].toArray()) n.markers.append(Marker::fromJson(v.toObject()));
    n.text = o["text"].toString();
    {
        QJsonObject fr = o["font"].toObject();
        n.fontFamily = fr["family"].toString("DejaVu Sans");
        n.fontStyle = fr["style"].toString("Regular");
        n.fontPath = fr["path"].toString();
        n.fontHash = fr["hash"].toString();
        for (auto v : fr["fallbacks"].toArray()) n.fontFallbacks.append(v.toString());
    }
    n.fontSize = o["font_size"].toDouble(48);
    n.letterSpacing = o["letter_spacing"].toDouble(0);
    n.lineHeight = o["line_height"].toDouble(1.0);
    n.boxW = o["box_w"].toDouble(0);
    n.align = o["align"].toString("left");
    n.textColor = o["color"].toString("#1e1e1e");
    n.anchor = o["anchor"].toString("tl");
    n.textStrokeW = o["stroke_w"].toDouble(0);
    n.strokeColor = o["stroke_color"].toString("#000000");
    n.textLayout = o["layout"].toObject();
    n.shapeKind = o["shape"].toString("rect");
    {
        QJsonArray sz = o["size"].toArray();
        if (sz.size() == 2) { n.shapeW = sz[0].toDouble(100); n.shapeH = sz[1].toDouble(100); }
    }
    n.cornerRadius = o["radius"].toDouble(12);
    auto readPts = [](const QJsonArray &a) {
        QVector<QPointF> v;
        for (auto x : a) { QJsonArray pt = x.toArray();
            if (pt.size() == 2) v.append({pt[0].toDouble(), pt[1].toDouble()}); }
        return v;
    };
    n.shapePoints = readPts(o["points"].toArray());
    n.shapeCtrls = readPts(o["ctrls"].toArray());
    n.fill = o["fill"].toString("#3a7bd5");
    n.fill2 = o["fill2"].toString();
    // outline; old manifests used stroke/stroke_w (+cap/join/dash, ignored)
    n.shapeStroke = o.contains("outline") ? o["outline"].toString("#1e1e1e")
                                          : o["stroke"].toString("#1e1e1e");
    if (n.type == "shape")
        n.shapeStrokeW = o.contains("outline_w") ? o["outline_w"].toDouble(2)
                                                 : o["stroke_w"].toDouble(2);
    n.shapeMode = o["mode"].toString();
    if (!QStringList{"filled", "outline", "both"}.contains(n.shapeMode)) {
        bool noFill = n.fill.isEmpty() || n.fill == "none";
        bool noOutline = n.shapeStroke.isEmpty() || n.shapeStroke == "none" ||
                         n.shapeStrokeW <= 0;
        n.shapeMode = noFill ? "outline" : noOutline ? "filled" : "both";
    }
    n.semanticTag = o["tag"].toString("none");
    {
        QJsonObject mo = o["model"].toObject();
        n.modelPath = mo["path"].toString();
        n.modelHash = mo["hash"].toString();
        if (n.type == "model" || n.type == "primitive") {
            QJsonArray sz = o["size"].toArray();
            if (sz.size() == 2) { n.modelW = sz[0].toDouble(320); n.modelH = sz[1].toDouble(240); }
            QJsonObject cam = o["camera"].toObject();
            n.camYaw = cam["yaw"].toDouble(-35); n.camPitch = cam["pitch"].toDouble(20);
            n.camDist = cam["distance"].toDouble(0); n.camFov = cam["fov"].toDouble(40);
            n.camProjection = cam["projection"].toString("perspective");
            if (!QStringList{"perspective", "ortho", "oblique", "curvilinear"}
                     .contains(n.camProjection))
                n.camProjection = "perspective";
            n.obliqueAngle = cam["oblique_angle"].toDouble(45);
            n.obliqueScale = cam["oblique_scale"].toDouble(0.5);
            n.camCurve = cam["curve"].toDouble(0.5);
            QJsonArray tg = cam["target"].toArray();
            if (tg.size() == 3) { n.camTargetX = tg[0].toDouble(); n.camTargetY = tg[1].toDouble(); n.camTargetZ = tg[2].toDouble(); }
            QJsonObject li = o["light"].toObject();
            n.lightYaw = li["yaw"].toDouble(-40); n.lightPitch = li["pitch"].toDouble(50);
            n.lightIntensity = li["intensity"].toDouble(1.0);
            n.ambient = li["ambient"].toDouble(0.35);
        }
    }
    n.primKind = o["primitive"].toString("box");
    {
        QJsonArray ps = o["prim_size"].toArray();
        if (ps.size() == 3) {
            n.primW = ps[0].toDouble(2); n.primH = ps[1].toDouble(2);
            n.primD = ps[2].toDouble(2);
        }
    }
    if (n.type == "primitive") n.primColor = o["color"].toString("#b8b0a4");
    for (auto v : o["face_colors"].toArray()) n.faceColors.append(v.toString());
    n.primFlipped = o["flipped"].toBool(false);
    n.primHideFront = o["hide_front"].toBool(false);
    n.primEdges = o["edges"].toBool(false);
    n.primSmooth = o["smooth"].toBool(true);
    n.primSegments = o["segments"].toInt(32);
    n.primRings = o["rings"].toInt(16);
    if (n.type == "fill") {
        n.fill = o["color"].toString("#3a7bd5");
        n.fill2 = o["fill2"].toString();
        QJsonArray sz = o["size"].toArray();
        if (sz.size() == 2) { n.shapeW = sz[0].toDouble(100); n.shapeH = sz[1].toDouble(100); }
    }
    {
        QJsonObject pe = o["perspective"].toObject();
        if (!pe.isEmpty()) {
            n.perspCorners = readPts(pe["corners"].toArray());
            n.tiltX = pe["tilt_x"].toDouble(0);
            n.tiltY = pe["tilt_y"].toDouble(0);
            n.perspDist = pe["distance"].toDouble(800);
            n.hasPersp = n.perspCorners.size() == 4;
        }
    }
    return n;
}
QJsonObject Symbol::toJson() const {
    QJsonObject o{{"id", id}, {"name", name}, {"w", w}, {"h", h}};
    QJsonArray a; for (auto &n : nodes) a.append(n.toJson());
    o["nodes"] = a;
    if (!variantGroups.isEmpty()) {
        QJsonArray vg;
        for (auto &g : variantGroups)
            vg.append(QJsonObject{{"name", g.name}, {"options", QJsonArray::fromStringList(g.options)}, {"default", g.def}});
        o["variant_groups"] = vg;
    }
    if (!clips.isEmpty()) {
        QJsonArray cl;
        for (auto &c : clips)
            cl.append(QJsonObject{{"name", c.name}, {"start", c.start}, {"end", c.end}, {"fps", c.fps}, {"mode", c.mode}});
        o["clips"] = cl;
    }
    return o;
}
Symbol Symbol::fromJson(const QJsonObject &o) {
    Symbol s;
    s.id = o["id"].toString(newId()); s.name = o["name"].toString();
    s.w = o["w"].toInt(); s.h = o["h"].toInt();
    for (auto v : o["nodes"].toArray()) s.nodes.append(Node::fromJson(v.toObject()));
    for (auto v : o["variant_groups"].toArray()) {
        QJsonObject g = v.toObject();
        VariantGroup vg; vg.name = g["name"].toString(); vg.def = g["default"].toString();
        for (auto x : g["options"].toArray()) vg.options.append(x.toString());
        s.variantGroups.append(vg);
    }
    for (auto v : o["clips"].toArray()) {
        QJsonObject c = v.toObject();
        Clip cl; cl.name = c["name"].toString();
        cl.start = c["start"].toInt(); cl.end = c["end"].toInt();
        cl.fps = c["fps"].toDouble(12); cl.mode = c["mode"].toString("loop");
        s.clips.append(cl);
    }
    return s;
}

Symbol *Document::symbol(const QString &id) {
    for (auto &s : symbols) if (s.id == id) return &s;
    return nullptr;
}
const Symbol *Document::symbol(const QString &id) const {
    for (auto &s : symbols) if (s.id == id) return &s;
    return nullptr;
}
Symbol *Document::symbolByName(const QString &name) {
    for (auto &s : symbols) if (s.name == name || s.id == name) return &s;
    return nullptr;
}
Symbol *Document::root() { return symbol(rootId); }
const Symbol *Document::root() const { return symbol(rootId); }
QJsonObject Document::manifest() const {
    QJsonObject o{{"format", "photon-paint"}, {"version", 1}, {"name", name},
                  {"w", w}, {"h", h}, {"root", rootId}, {"generation", generation},
                  {"tile_size", TILE}, {"storage", storageDefault},
                  {"source_default", sourceDefault}};
    QJsonArray a; for (auto &s : symbols) a.append(s.toJson());
    o["symbols"] = a;
    if (!palette.isEmpty()) o["palette"] = QJsonArray::fromStringList(palette);
    // pollable font requirements (referenced, never packed)
    QMap<QString, QJsonObject> fonts;
    QMap<QString, QSet<uint>> glyphs;
    std::function<void(const QVector<Node> &)> walk = [&](const QVector<Node> &ns) {
        for (auto &n : ns) {
            if (n.type == "text") {
                QString key = n.fontFamily + "|" + n.fontStyle + "|" + n.fontPath;
                if (!fonts.contains(key)) {
                    QJsonObject fr{{"family", n.fontFamily}, {"style", n.fontStyle}};
                    if (!n.fontPath.isEmpty()) fr["path"] = n.fontPath;
                    if (!n.fontHash.isEmpty()) fr["hash"] = n.fontHash;
                    if (!n.fontFallbacks.isEmpty())
                        fr["fallbacks"] = QJsonArray::fromStringList(n.fontFallbacks);
                    fonts[key] = fr;
                }
                for (uint cp : n.text.toUcs4()) glyphs[key].insert(cp);
            }
            walk(n.children);
        }
    };
    for (auto &s : symbols) walk(s.nodes);
    // pollable model references (referenced, never packed)
    QMap<QString, QJsonObject> models;
    std::function<void(const QVector<Node> &)> walkModels = [&](const QVector<Node> &ns) {
        for (auto &n : ns) {
            if (n.type == "model") {
                QString key = n.modelPath + "|" + n.modelHash;
                if (!models.contains(key)) {
                    QJsonObject mr{{"path", n.modelPath}, {"hash", n.modelHash},
                                   {"nodes", QJsonArray()}};
                    models[key] = mr;
                }
                QJsonArray names = models[key]["nodes"].toArray();
                names.append(n.name);
                models[key]["nodes"] = names;
            }
            walkModels(n.children);
        }
    };
    for (auto &s : symbols) walkModels(s.nodes);
    if (!models.isEmpty()) {
        QJsonArray ma;
        for (auto it = models.begin(); it != models.end(); ++it) ma.append(it.value());
        o["models"] = ma;
    }
    if (!fonts.isEmpty()) {
        QJsonArray fa;
        for (auto it = fonts.begin(); it != fonts.end(); ++it) {
            QJsonObject fr = it.value();
            QJsonArray g;
            QList<uint> sorted = glyphs[it.key()].values();
            std::sort(sorted.begin(), sorted.end());
            for (uint cp : sorted) g.append(int(cp));
            fr["glyphs"] = g;
            fa.append(fr);
        }
        o["fonts"] = fa;
    }
    return o;
}
bool Document::fromManifest(const QJsonObject &o, Document &doc, QString *err) {
    if (o["format"].toString() != "photon-paint") {
        if (err) *err = "not a photon-paint manifest";
        return false;
    }
    doc.name = o["name"].toString("untitled");
    doc.w = o["w"].toInt(1920); doc.h = o["h"].toInt(1080);
    doc.rootId = o["root"].toString();
    doc.generation = o["generation"].toInt(0);
    doc.storageDefault = o["storage"].toString("lossless");
    doc.sourceDefault = o["source_default"].toString("embed");
    doc.palette.clear();
    for (auto v : o["palette"].toArray()) doc.palette.append(v.toString());
    doc.symbols.clear();
    for (auto v : o["symbols"].toArray()) doc.symbols.append(Symbol::fromJson(v.toObject()));
    if (!doc.root()) { if (err) *err = "root symbol missing"; return false; }
    return validateDag(doc, err);
}
static void collectTiles(const QVector<Node> &nodes, QSet<QString> &out) {
    for (auto &n : nodes) {
        for (auto &h : n.tiles) out.insert(h);
        for (auto &h : n.deltaTiles) out.insert(h);
        for (auto &h : n.maskTiles) out.insert(h);
        for (auto &i : n.islands) if (!i.hash.isEmpty()) out.insert(i.hash);
        collectTiles(n.children, out);
    }
}
static void collectBlobs(const QVector<Node> &nodes, QSet<QString> &out) {
    for (auto &n : nodes) {
        if (!n.sourceBlob.isEmpty()) out.insert(n.sourceBlob);
        collectBlobs(n.children, out);
    }
}
QSet<QString> Document::referencedBlobs() const {
    QSet<QString> out;
    for (auto &s : symbols) collectBlobs(s.nodes, out);
    return out;
}
QSet<QString> Document::referencedTiles() const {
    QSet<QString> out;
    for (auto &s : symbols) collectTiles(s.nodes, out);
    return out;
}
Document makeDocument(const QString &name, int w, int h) {
    Document d;
    d.name = name; d.w = w; d.h = h;
    Symbol root; root.id = newId(); root.name = name.isEmpty() ? "root" : name;
    root.w = w; root.h = h;
    d.rootId = root.id;
    d.symbols.append(root);
    return d;
}
Node *findNodeDeep(QVector<Node> &nodes, const QString &nameOrId) {
    for (auto &n : nodes) {
        if (n.name == nameOrId || n.id == nameOrId) return &n;
        if (Node *c = findNodeDeep(n.children, nameOrId)) return c;
    }
    return nullptr;
}
Node *findNode(Symbol &sym, const QString &nameOrId) { return findNodeDeep(sym.nodes, nameOrId); }
static void namesDeep(const QVector<Node> &nodes, QStringList &out) {
    for (auto &n : nodes) { out.append(n.name); namesDeep(n.children, out); }
}
QStringList nodeNames(const Symbol &sym) { QStringList o; namesDeep(sym.nodes, o); return o; }
static bool pathDeep(QVector<Node> &nodes, const QString &nameOrId, QVector<Node *> &path) {
    for (auto &n : nodes) {
        path.append(&n);
        if (n.name == nameOrId || n.id == nameOrId) return true;
        if (pathDeep(n.children, nameOrId, path)) return true;
        path.removeLast();
    }
    return false;
}
QVector<Node *> findNodePath(Symbol &sym, const QString &nameOrId) {
    QVector<Node *> path;
    if (!pathDeep(sym.nodes, nameOrId, path)) return {};
    return path;
}
QVector<Node> *parentList(Symbol &sym, const QString &id, Node **parentGroup) {
    auto path = findNodePath(sym, id);
    if (path.isEmpty()) return nullptr;
    if (parentGroup) *parentGroup = path.size() > 1 ? path[path.size() - 2] : nullptr;
    return path.size() > 1 ? &path[path.size() - 2]->children : &sym.nodes;
}
QString effectiveStorage(const Document &doc, const Node &node) {
    return node.storage == "inherit" ? doc.storageDefault : node.storage;
}
bool groupNodes(Symbol &sym, const QStringList &ids, const QString &name, QString *err,
                QString *groupId) {
    if (ids.isEmpty()) { if (err) *err = "nothing to group"; return false; }
    QVector<int> idx;
    for (auto &id : ids) {
        auto path = findNodePath(sym, id);
        if (path.isEmpty()) { if (err) *err = "no such layer: " + id; return false; }
        if (path.size() > 1) {
            if (err) *err = "already in a group — one level only; make a symbol for deeper structure";
            return false;
        }
        if (path[0]->type == "group") {
            if (err) *err = "groups cannot nest — make a symbol for deeper structure";
            return false;
        }
        idx.append(int(path[0] - sym.nodes.data()));
    }
    std::sort(idx.begin(), idx.end());
    idx.erase(std::unique(idx.begin(), idx.end()), idx.end());
    Node g;
    g.id = newId();
    g.type = "group";
    g.name = name.isEmpty() ? "group" : name;
    for (int i : idx) g.children.append(sym.nodes[i]);
    int insertAt = idx.last() - int(idx.size()) + 1;
    for (int i = int(idx.size()) - 1; i >= 0; i--) sym.nodes.remove(idx[i]);
    sym.nodes.insert(insertAt, g);
    if (groupId) *groupId = g.id;
    return true;
}
bool ungroupNode(Symbol &sym, const QString &id, QString *err, Document *doc) {
    Node *parent = nullptr;
    QVector<Node> *list = parentList(sym, id, &parent);
    if (!list) { if (err) *err = "no such layer"; return false; }
    int at = -1;
    for (int i = 0; i < list->size(); i++) if ((*list)[i].id == id || (*list)[i].name == id) at = i;
    if (at < 0 || (*list)[at].type != "group") { if (err) *err = "not a group"; return false; }
    Node g = (*list)[at];
    list->remove(at);
    for (int i = 0; i < g.children.size(); i++) {
        Node c = g.children[i];
        QTransform xf = c.transform() * g.transform(); // Qt: left first
        c.x = xf.dx(); c.y = xf.dy();
        double sx = std::sqrt(xf.m11() * xf.m11() + xf.m12() * xf.m12());
        double sy = std::sqrt(xf.m21() * xf.m21() + xf.m22() * xf.m22());
        c.flipX = xf.determinant() < 0;
        c.flipY = false;
        c.scaleX = sx; c.scaleY = sy;
        double rot = std::atan2(xf.m12(), xf.m11()) * 180.0 / M_PI;
        c.rotation = c.flipX ? rot - 180.0 : rot;
        c.opacity *= g.opacity;
        c.visible = c.visible && g.visible;
        if (c.blend == "normal") c.blend = g.blend;
        if (c.exportMode == "inherit") c.exportMode = g.exportMode;
        if (c.variantGroup.isEmpty()) { c.variantGroup = g.variantGroup; c.variantOption = g.variantOption; }
        c.filters = g.filters + c.filters;
        if (g.hasPersp && g.perspCorners.size() == 4) {
            // map child corners through group quad, back into child-local
            QRectF gb;
            if (doc) {
                Node gg = g; clearPerspective(gg);
                gb = nodeLocalBounds(*doc, gg);
            } else {
                for (auto &ch : g.children) {
                    QRectF b = ch.transform().mapRect(QRectF(0, 0, 1, 1));
                    gb = gb.isNull() ? b : gb.united(b);
                }
            }
            QPolygonF src({gb.topLeft(), gb.topRight(), gb.bottomRight(), gb.bottomLeft()});
            QTransform hom;
            QTransform::quadToQuad(src, QPolygonF(g.perspCorners), hom);
            QVector<QPointF> childCorners;
            if (g.children[i].hasPersp) childCorners = g.children[i].perspCorners;
            else if (doc) {
                QRectF cb = nodeLocalBounds(*doc, g.children[i]);
                childCorners = {cb.topLeft(), cb.topRight(), cb.bottomRight(), cb.bottomLeft()};
            }
            if (childCorners.size() == 4) {
                bool ok = false;
                QTransform inv = xf.inverted(&ok);
                QVector<QPointF> mapped;
                for (auto &corner : childCorners) {
                    QPointF inGroup = g.children[i].transform().map(corner);
                    QPointF warped = hom.map(inGroup);
                    QPointF parent = g.transform().map(warped);
                    mapped.append(ok ? inv.map(parent) : corner);
                }
                c.hasPersp = true;
                c.perspCorners = mapped;
                c.tiltX = g.tiltX; c.tiltY = g.tiltY; c.perspDist = g.perspDist;
            }
        }
        list->insert(at + i, c);
    }
    return true;
}
bool moveNode(Symbol &sym, const QString &id, const QString &parentGroupId, int index,
              QString *err) {
    auto path = findNodePath(sym, id);
    if (path.isEmpty()) { if (err) *err = "no such layer"; return false; }
    Node node = *path.last();
    QVector<Node> *dst = &sym.nodes;
    if (!parentGroupId.isEmpty()) {
        Node *g = findNode(sym, parentGroupId);
        if (!g || g->type != "group") { if (err) *err = "target is not a group"; return false; }
        if (node.type == "group") {
            if (err) *err = "groups cannot nest — make a symbol for deeper structure";
            return false;
        }
        if (path.size() > 1 && path[path.size() - 2]->id == g->id) dst = &g->children;
        else dst = &g->children;
    }
    QVector<Node> *src = parentList(sym, node.id);
    int srcAt = -1;
    for (int i = 0; i < src->size(); i++) if ((*src)[i].id == node.id) srcAt = i;
    if (srcAt < 0) return false;
    bool sameList = src == dst;
    src->remove(srcAt);
    // dst pointer may be invalidated if src removal shifted group in sym.nodes
    if (!parentGroupId.isEmpty()) dst = &findNode(sym, parentGroupId)->children;
    else dst = &sym.nodes;
    int at = index;
    if (sameList && srcAt < index) at--;
    at = qBound(0, at, int(dst->size()));
    dst->insert(at, node);
    return true;
}
bool deleteNode(Symbol &sym, const QString &id) {
    QVector<Node> *list = parentList(sym, id);
    if (!list) return false;
    for (int i = 0; i < list->size(); i++)
        if ((*list)[i].id == id || (*list)[i].name == id) { list->remove(i); return true; }
    return false;
}
static void reidDeep(Node &n) {
    n.id = newId();
    for (auto &c : n.children) reidDeep(c);
}
Node *duplicateNode(Symbol &sym, const QString &id) {
    QVector<Node> *list = parentList(sym, id);
    if (!list) return nullptr;
    for (int i = 0; i < list->size(); i++) {
        if ((*list)[i].id == id || (*list)[i].name == id) {
            Node copy = (*list)[i];
            reidDeep(copy);
            copy.name += " copy";
            copy.x += 16; copy.y += 16;
            list->insert(i + 1, copy);
            return &(*list)[i + 1];
        }
    }
    return nullptr;
}


// ---- symbols: creation / library ops ----
static QRect rasterBounds(const Node &node);
QString uniqueSymbolName(const Document &doc, const QString &baseIn) {
    QString base = baseIn.trimmed().isEmpty() ? "symbol" : baseIn.trimmed();
    auto taken = [&](const QString &n) {
        for (auto &sym : doc.symbols) if (sym.name == n) return true;
        return false;
    };
    if (!taken(base)) return base;
    for (int i = 2;; i++) {
        QString n = base + " " + QString::number(i);
        if (!taken(n)) return n;
    }
}
QRectF nodeLocalBounds(Document &doc, const Node &node) {
    if (node.type == "raster") return QRectF(rasterBounds(node));
    if (node.type == "group") {
        QRectF out;
        for (auto &c : node.children) {
            QRectF b = nodeParentBounds(doc, c);
            out = out.isNull() ? b : out.united(b);
        }
        return out.isNull() ? QRectF(0, 0, 1, 1) : out;
    }
    if (node.type == "instance") {
        const Symbol *t = doc.symbol(node.symbolId);
        return t ? QRectF(0, 0, qMax(1, t->w), qMax(1, t->h)) : QRectF(0, 0, 1, 1);
    }
    if (node.type == "stamp") {
        QRectF out;
        for (auto &p : node.placements) {
            const Symbol *t = doc.symbol(p.symbolId.isEmpty() ? node.symbolId : p.symbolId);
            QRectF r(0, 0, t ? qMax(1, t->w) : node.gridW, t ? qMax(1, t->h) : node.gridH);
            QTransform px;
            px.translate(p.useCell ? p.cellX * node.gridW : p.x,
                         p.useCell ? p.cellY * node.gridH : p.y);
            px.rotate(p.rotation);
            px.scale(p.scaleX * (p.flipX ? -1 : 1), p.scaleY * (p.flipY ? -1 : 1));
            QRectF b = px.mapRect(r);
            out = out.isNull() ? b : out.united(b);
        }
        if (!out.isNull()) return out;
        const Symbol *t = doc.symbol(node.symbolId);
        return QRectF(0, 0, t ? qMax(1, t->w) : node.gridW, t ? qMax(1, t->h) : node.gridH);
    }
    if (node.type == "text") return textLocalBounds(doc, node);
    if (node.type == "shape") return shapeLocalBounds(node);
    if (node.type == "model") return modelLocalBounds(node);
    if (node.type == "primitive") return primitiveLocalBounds(node);
    if (node.type == "fill") return fillLocalBounds(node);
    if (node.type == "marker") {
        QRectF out;
        for (auto &m : node.markers) {
            QRectF r(m.x, m.y, qMax(1.0, m.w), qMax(1.0, m.h));
            if (m.type == "polygon")
                for (auto &pt : m.points) r = r.united(QRectF(pt, QSizeF(1, 1)));
            out = out.isNull() ? r : out.united(r);
        }
        return out.isNull() ? QRectF(0, 0, 1, 1) : out;
    }
    return QRectF(0, 0, 1, 1);
}
QRectF nodeParentBounds(Document &doc, const Node &node) {
    if (node.hasPersp && node.perspCorners.size() == 4) {
        QPolygonF poly;
        for (auto &c : node.perspCorners) poly.append(node.transform().map(c));
        return poly.boundingRect();
    }
    return node.transform().mapRect(nodeLocalBounds(doc, node));
}
int symbolInstanceCount(const Document &doc, const QString &symbolId) {
    int count = 0;
    std::function<void(const QVector<Node> &)> walk = [&](const QVector<Node> &nodes) {
        for (auto &n : nodes) {
            if ((n.type == "instance" || n.type == "stamp") && n.symbolId == symbolId) count++;
            for (auto &p : n.placements) if (p.symbolId == symbolId) count++;
            walk(n.children);
        }
    };
    for (auto &s : doc.symbols) walk(s.nodes);
    return count;
}
Symbol *createSymbol(Document &doc, const QString &name, int w, int h) {
    Symbol s;
    s.id = newId();
    s.name = uniqueSymbolName(doc, name);
    s.w = qMax(1, w); s.h = qMax(1, h);
    doc.symbols.append(s);
    return &doc.symbols.last();
}
static QStringList nodeSymbolRefs(const Node &n) {
    QStringList refs;
    if ((n.type == "instance" || n.type == "stamp") && !n.symbolId.isEmpty())
        refs.append(n.symbolId);
    for (auto &p : n.placements) if (!p.symbolId.isEmpty()) refs.append(p.symbolId);
    for (auto &c : n.children) refs.append(nodeSymbolRefs(c));
    return refs;
}
bool convertToSymbol(Document &doc, Symbol &parentIn, const QStringList &ids,
                     const QString &name, QString *err, QString *symbolId,
                     QString *instanceId) {
    if (ids.isEmpty()) { if (err) *err = "nothing selected"; return false; }
    QString parentId = parentIn.id;
    QVector<Node> *list = parentList(parentIn, ids[0]);
    if (!list) { if (err) *err = "no such layer: " + ids[0]; return false; }
    QVector<int> idx;
    for (auto &id : ids) {
        if (parentList(parentIn, id) != list) {
            if (err) *err = "convert needs layers from the same level";
            return false;
        }
        int at = -1;
        for (int i = 0; i < list->size(); i++) if ((*list)[i].id == id) at = i;
        if (at < 0) { if (err) *err = "no such layer: " + id; return false; }
        if (!idx.contains(at)) idx.append(at);
    }
    std::sort(idx.begin(), idx.end());
    // cycle: a contained reference that (transitively) contains the parent
    // would make parent -> new -> ref -> parent.
    for (int i : idx)
        for (auto &ref : nodeSymbolRefs((*list)[i])) {
            QString cyc;
            if (!canContain(doc, parentId, ref, &cyc)) {
                if (err) *err = "recursion rejected: " + cyc;
                return false;
            }
        }
    QRectF bounds;
    for (int i : idx) {
        QRectF b = nodeParentBounds(doc, (*list)[i]);
        bounds = bounds.isNull() ? b : bounds.united(b);
    }
    if (bounds.isNull() || bounds.width() <= 0 || bounds.height() <= 0)
        bounds = QRectF(0, 0, 256, 256);
    QPointF origin = bounds.topLeft();
    Symbol sym;
    sym.id = newId();
    sym.name = uniqueSymbolName(doc, name.isEmpty() ? (*list)[idx[0]].name : name);
    sym.w = qMax(1, int(std::ceil(bounds.width())));
    sym.h = qMax(1, int(std::ceil(bounds.height())));
    bool single = idx.size() == 1;
    Node inst;
    inst.id = newId();
    inst.type = "instance";
    inst.name = sym.name;
    inst.symbolId = sym.id;
    inst.x = origin.x(); inst.y = origin.y();
    QRectF singleLocalBounds;
    QVector<QPointF> singleQuadDst;
    for (int i : idx) {
        Node copy = (*list)[i];
        reidDeep(copy);
        copy.x -= origin.x();
        copy.y -= origin.y();
        if (!copy.variantGroup.isEmpty()) {
            bool have = false;
            for (auto &g : sym.variantGroups) if (g.name == copy.variantGroup) have = true;
            if (!have)
                for (auto &g : parentIn.variantGroups)
                    if (g.name == copy.variantGroup) sym.variantGroups.append(g);
        }
        if (copy.frame >= 0 && sym.clips.isEmpty()) sym.clips = parentIn.clips;
        if (single) {
            // instance carries the node's presentation; inner node is plain
            inst.visible = copy.visible;
            inst.opacity = copy.opacity;
            inst.blend = copy.blend;
            inst.exportMode = copy.exportMode;
            inst.filters = copy.filters;
            inst.variantGroup = copy.variantGroup;
            inst.variantOption = copy.variantOption;
            inst.frame = copy.frame;
            inst.tags = copy.tags;
            if (copy.hasPersp) {
                inst.hasPersp = true;
                inst.tiltX = copy.tiltX; inst.tiltY = copy.tiltY;
                inst.perspDist = copy.perspDist;
                singleLocalBounds = nodeLocalBounds(doc, (*list)[i]);
                for (auto &c : copy.perspCorners)
                    singleQuadDst.append((*list)[i].transform().map(c) - origin);
                clearPerspective(copy);
            }
            copy.visible = true; copy.opacity = 1; copy.blend = "normal";
            copy.exportMode = "inherit"; copy.filters.clear();
            copy.variantGroup.clear(); copy.variantOption.clear();
            copy.frame = -1; copy.tags.clear();
            sym.variantGroups.clear();
            sym.clips.clear();
        }
        sym.nodes.append(copy);
    }
    if (single && inst.hasPersp && singleQuadDst.size() == 4 && !sym.nodes.isEmpty()) {
        // Symbol must contain the unwarped inner node; instance quad is the
        // homography taking inner bounds corners to the original quad,
        // applied to the symbol rect (render-identical warp).
        Node &inner = sym.nodes[0];
        QRectF extent = inner.transform().mapRect(singleLocalBounds);
        double shiftX = extent.left() < 0 ? -extent.left() : 0;
        double shiftY = extent.top() < 0 ? -extent.top() : 0;
        inner.x += shiftX; inner.y += shiftY;
        extent.translate(shiftX, shiftY);
        sym.w = qMax(sym.w, int(std::ceil(extent.right())));
        sym.h = qMax(sym.h, int(std::ceil(extent.bottom())));
        QVector<QPointF> src;
        for (auto &c : QVector<QPointF>{singleLocalBounds.topLeft(),
                                        singleLocalBounds.topRight(),
                                        singleLocalBounds.bottomRight(),
                                        singleLocalBounds.bottomLeft()})
            src.append(inner.transform().map(c));
        QTransform hom;
        if (QTransform::quadToQuad(QPolygonF(src), QPolygonF(singleQuadDst), hom)) {
            inst.perspCorners.clear();
            for (auto &c : QVector<QPointF>{{0, 0}, {double(sym.w), 0},
                                            {double(sym.w), double(sym.h)},
                                            {0, double(sym.h)}})
                inst.perspCorners.append(hom.map(c));
        } else {
            inst.perspCorners = singleQuadDst;
        }
    }
    int insertAt = idx.last() - int(idx.size()) + 1;
    doc.symbols.append(sym); // may reallocate: re-find parent/list
    Symbol *parent = doc.symbol(parentId);
    list = parentList(*parent, ids[0]);
    for (int i = int(idx.size()) - 1; i >= 0; i--) list->remove(idx[i]);
    list->insert(qBound(0, insertAt, int(list->size())), inst);
    if (symbolId) *symbolId = sym.id;
    if (instanceId) *instanceId = inst.id;
    return validateDag(doc, err);
}
Symbol *duplicateSymbol(Document &doc, const QString &symbolId, const QString &name) {
    const Symbol *src = doc.symbol(symbolId);
    if (!src) return nullptr;
    Symbol copy = *src;
    copy.id = newId();
    copy.name = uniqueSymbolName(doc, name.isEmpty() ? src->name + " copy" : name);
    for (auto &n : copy.nodes) reidDeep(n);
    doc.symbols.append(copy);
    return &doc.symbols.last();
}
bool renameSymbol(Document &doc, const QString &symbolId, const QString &name, QString *err) {
    Symbol *s = doc.symbol(symbolId);
    if (!s) { if (err) *err = "no such symbol"; return false; }
    QString n = name.trimmed();
    if (n.isEmpty()) { if (err) *err = "empty name"; return false; }
    for (auto &o : doc.symbols)
        if (o.id != symbolId && o.name == n) {
            if (err) *err = "symbol name taken: " + n;
            return false;
        }
    s->name = n;
    return true;
}
bool deleteSymbol(Document &doc, const QString &symbolId, bool deleteInstances,
                  QString *err, int *instances) {
    if (symbolId == doc.rootId) { if (err) *err = "cannot delete the root symbol"; return false; }
    if (!doc.symbol(symbolId)) { if (err) *err = "no such symbol"; return false; }
    int count = symbolInstanceCount(doc, symbolId);
    if (instances) *instances = count;
    if (count > 0 && !deleteInstances) {
        if (err) *err = QString("symbol has %1 instance(s)").arg(count);
        return false;
    }
    std::function<void(QVector<Node> &)> scrub = [&](QVector<Node> &nodes) {
        for (int i = nodes.size() - 1; i >= 0; i--) {
            Node &n = nodes[i];
            if ((n.type == "instance" || n.type == "stamp") && n.symbolId == symbolId) {
                nodes.remove(i);
                continue;
            }
            for (int j = n.placements.size() - 1; j >= 0; j--)
                if (n.placements[j].symbolId == symbolId) n.placements.remove(j);
            scrub(n.children);
        }
    };
    for (auto &s : doc.symbols) scrub(s.nodes);
    for (int i = 0; i < doc.symbols.size(); i++)
        if (doc.symbols[i].id == symbolId) { doc.symbols.remove(i); break; }
    return true;
}
bool placeInstance(Document &doc, Symbol &parent, const QString &symbolId, double x, double y,
                   const QString &name, QString *err, QString *instanceId) {
    const Symbol *target = doc.symbol(symbolId);
    if (!target) { if (err) *err = "no such symbol"; return false; }
    QString cyc;
    if (!canContain(doc, parent.id, symbolId, &cyc)) {
        if (err) *err = "recursion rejected: " + cyc;
        return false;
    }
    Node n;
    n.id = newId(); n.type = "instance";
    n.name = name.isEmpty() ? target->name : name;
    n.symbolId = symbolId; n.x = x; n.y = y;
    parent.nodes.append(n);
    if (instanceId) *instanceId = n.id;
    return true;
}
bool swapInstanceSymbol(Document &doc, Symbol &parent, const QString &nodeId,
                        const QString &newSymbolId, QString *err) {
    Node *n = findNode(parent, nodeId);
    if (!n || (n->type != "instance" && n->type != "stamp")) {
        if (err) *err = "select an instance";
        return false;
    }
    const Symbol *target = doc.symbol(newSymbolId);
    if (!target) { if (err) *err = "no such symbol"; return false; }
    QString cyc;
    if (!canContain(doc, parent.id, newSymbolId, &cyc)) {
        if (err) *err = "recursion rejected: " + cyc;
        return false;
    }
    n->symbolId = newSymbolId;
    bool clipOk = false;
    for (auto &c : target->clips) if (c.name == n->clipName) clipOk = true;
    if (!clipOk) { n->clipName.clear(); n->clipFrame = 0; }
    for (auto it = n->variantChoices.begin(); it != n->variantChoices.end();) {
        bool ok = false;
        for (auto &g : target->variantGroups)
            if (g.name == it.key() && g.options.contains(it.value())) ok = true;
        if (!ok) it = n->variantChoices.erase(it);
        else ++it;
    }
    for (auto &p : n->placements) p.symbolId = newSymbolId;
    return true;
}
bool breakApartInstance(Document &doc, Symbol &parent, const QString &nodeId,
                        QString *err, QString *groupId) {
    Node *parentGroup = nullptr;
    QVector<Node> *list = parentList(parent, nodeId, &parentGroup);
    if (!list) { if (err) *err = "no such layer"; return false; }
    if (parentGroup) {
        if (err) *err = "instance is in a group — ungroup first (one level only)";
        return false;
    }
    int at = -1;
    for (int i = 0; i < list->size(); i++) if ((*list)[i].id == nodeId) at = i;
    if (at < 0 || (*list)[at].type != "instance") {
        if (err) *err = "select an instance";
        return false;
    }
    Node inst = (*list)[at];
    const Symbol *target = doc.symbol(inst.symbolId);
    if (!target) { if (err) *err = "instance target missing"; return false; }
    for (auto &c : target->nodes)
        if (c.type == "group") {
            if (err) *err = "symbol contains a group — break apart would nest groups; edit the symbol instead";
            return false;
        }
    int absFrame = -2; // -2: no clip, keep frame assignments
    if (!inst.clipName.isEmpty()) {
        absFrame = -1;
        for (auto &c : target->clips) {
            if (c.name != inst.clipName) continue;
            int len = qMax(1, c.end - c.start + 1), f = inst.clipFrame;
            if (c.mode == "once") f = qBound(0, f, len - 1);
            else if (c.mode == "pingpong" && len > 1) {
                int period = 2 * len - 2;
                f = ((f % period) + period) % period;
                if (f >= len) f = period - f;
            } else f = ((f % len) + len) % len;
            absFrame = c.start + f;
        }
    }
    Node g;
    g.id = newId(); g.type = "group"; g.name = inst.name;
    g.visible = inst.visible; g.opacity = inst.opacity; g.blend = inst.blend;
    g.exportMode = inst.exportMode; g.filters = inst.filters;
    g.variantGroup = inst.variantGroup; g.variantOption = inst.variantOption;
    g.frame = inst.frame; g.tags = inst.tags;
    g.x = inst.x; g.y = inst.y; g.scaleX = inst.scaleX; g.scaleY = inst.scaleY;
    g.rotation = inst.rotation; g.flipX = inst.flipX; g.flipY = inst.flipY;
    g.hasPersp = inst.hasPersp; g.perspCorners = inst.perspCorners;
    g.tiltX = inst.tiltX; g.tiltY = inst.tiltY; g.perspDist = inst.perspDist;
    for (auto &c0 : target->nodes) {
        Node c = c0;
        if (!c.variantGroup.isEmpty()) {
            QString chosen = inst.variantChoices.value(c.variantGroup);
            if (chosen.isEmpty())
                for (auto &vg : target->variantGroups)
                    if (vg.name == c.variantGroup) chosen = vg.def;
            if (!chosen.isEmpty() && chosen != c.variantOption) continue;
            c.variantGroup.clear(); c.variantOption.clear();
        }
        if (absFrame >= -1 && c.frame >= 0 && c.frame != absFrame) continue;
        if (absFrame >= -1) c.frame = -1;
        reidDeep(c);
        g.children.append(c);
    }
    if (absFrame == -2)
        for (auto &c : target->clips) {
            bool have = false;
            for (auto &pc : parent.clips) if (pc.name == c.name) have = true;
            if (!have) parent.clips.append(c);
        }
    list->remove(at);
    list->insert(at, g);
    if (groupId) *groupId = g.id;
    return true;
}
bool upsertVariantGroup(Symbol &sym, const VariantGroup &group, QString *err) {
    if (group.name.trimmed().isEmpty() || group.options.isEmpty()) {
        if (err) *err = "variant group needs a name and options";
        return false;
    }
    VariantGroup g = group;
    if (!g.options.contains(g.def)) g.def = g.options[0];
    for (auto &o : sym.variantGroups)
        if (o.name == g.name) { o = g; return true; }
    sym.variantGroups.append(g);
    return true;
}
bool upsertClip(Symbol &sym, const Clip &clip, QString *err) {
    if (clip.name.trimmed().isEmpty() || clip.end < clip.start || clip.fps <= 0 ||
        !QStringList{"loop", "pingpong", "once"}.contains(clip.mode)) {
        if (err) *err = "clip needs name, end>=start, fps>0, loop|pingpong|once";
        return false;
    }
    for (auto &o : sym.clips)
        if (o.name == clip.name) { o = clip; return true; }
    sym.clips.append(clip);
    return true;
}
bool deleteMarker(Symbol &sym, const QString &nameOrId) {
    std::function<bool(QVector<Node> &)> walk = [&](QVector<Node> &nodes) {
        for (auto &n : nodes) {
            for (int i = 0; i < n.markers.size(); i++)
                if (n.markers[i].id == nameOrId || n.markers[i].name == nameOrId) {
                    n.markers.remove(i);
                    return true;
                }
            if (walk(n.children)) return true;
        }
        return false;
    };
    return walk(sym.nodes);
}
bool stampPlace(Node &stamp, int cellX, int cellY, bool erase) {
    for (int i = 0; i < stamp.placements.size(); i++) {
        const Placement &p = stamp.placements[i];
        int cx = p.useCell ? p.cellX : int(std::floor(p.x / qMax(1.0, stamp.gridW)));
        int cy = p.useCell ? p.cellY : int(std::floor(p.y / qMax(1.0, stamp.gridH)));
        if (cx == cellX && cy == cellY) {
            if (!erase) return false;
            stamp.placements.remove(i);
            return true;
        }
    }
    if (erase) return false;
    Placement p;
    p.symbolId = stamp.symbolId;
    p.useCell = true; p.cellX = cellX; p.cellY = cellY;
    stamp.placements.append(p);
    return true;
}

// ---- DAG / cycle ----
static QStringList symbolRefs(const Symbol &s) {
    QStringList refs;
    std::function<void(const QVector<Node> &)> walk = [&](const QVector<Node> &nodes) {
        for (auto &n : nodes) {
            if ((n.type == "instance" || n.type == "stamp") && !n.symbolId.isEmpty()) refs.append(n.symbolId);
            for (auto &p : n.placements) if (!p.symbolId.isEmpty()) refs.append(p.symbolId);
            walk(n.children);
        }
    };
    walk(s.nodes);
    return refs;
}
static bool reaches(const Document &doc, const QString &from, const QString &target,
                    QStringList &path, QSet<QString> &seen) {
    if (from == target) { path.append(from); return true; }
    if (seen.contains(from)) return false;
    seen.insert(from);
    const Symbol *s = doc.symbol(from);
    if (!s) return false;
    for (auto &r : symbolRefs(*s)) {
        QStringList sub;
        if (reaches(doc, r, target, sub, seen)) { path.append(from); path.append(sub); return true; }
    }
    return false;
}
static QString pathNames(const Document &doc, const QStringList &ids) {
    QStringList names;
    for (auto &id : ids) {
        const Symbol *s = doc.symbol(id);
        names.append(s ? s->name : id);
    }
    return names.join(" -> ");
}
bool canContain(const Document &doc, const QString &parentId, const QString &targetId, QString *cyclePath) {
    QStringList path; QSet<QString> seen;
    if (reaches(doc, targetId, parentId, path, seen)) {
        if (cyclePath) {
            const Symbol *p = doc.symbol(parentId);
            *cyclePath = (p ? p->name : parentId) + " -> " + pathNames(doc, path);
        }
        return false;
    }
    return true;
}
bool validateDag(const Document &doc, QString *err) {
    for (auto &s : doc.symbols) {
        for (auto &r : symbolRefs(s)) {
            QString cyc;
            if (!canContain(doc, s.id, r, &cyc)) {
                if (err) *err = "symbol cycle: " + cyc;
                return false;
            }
        }
    }
    return true;
}

// ---- tiles ----
static QByteArray tileRaw(const QImage &t) {
    QByteArray raw;
    raw.append((const char *)t.constBits(), t.height() * t.bytesPerLine());
    return raw;
}
void TileStore::insert(const QString &hash, const QImage &img) {
    if (img.isNull()) return;
    if (!cache.contains(hash)) cacheOrder.append(hash);
    cache[hash] = img;
    // evict oldest in-file tiles over cap; tmp:/unwritten tiles are pinned
    // (they exist nowhere else until save)
    while (cache.size() > cacheCap) {
        int at = -1;
        for (int i = 0; i < cacheOrder.size(); i++)
            if (inFile.contains(cacheOrder[i])) { at = i; break; }
        if (at < 0) break;
        cache.remove(cacheOrder[at]);
        cacheOrder.remove(at);
    }
}
QString TileStore::put(const QImage &tileIn) {
    QImage tile = tileIn.convertToFormat(QImage::Format_RGBA8888);
    QByteArray head;
    head.append(QString("%1x%2:").arg(tile.width()).arg(tile.height()).toLatin1());
    QString hash = sha256Hex(head + tileRaw(tile));
    if (!cache.contains(hash)) insert(hash, tile);
    return hash;
}
static quint32 crc32(const uchar *data, qsizetype len); // defined with format code
QString TileStore::putTemp(const QImage &tileIn) {
    static int counter = 0;
    QString id = QString("tmp:%1").arg(++counter);
    insert(id, tileIn.convertToFormat(QImage::Format_RGBA8888));
    return id;
}
QImage TileStore::decode(const QString &hash) const {
    auto off = fileOffsets.find(hash);
    if (off == fileOffsets.end() || filePath.isEmpty()) return {};
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly) || !f.seek(off->first)) return {};
    QByteArray payload = f.read(off->second + 4);
    if (payload.size() < off->second + 4) return {};
    quint32 stored = qFromLittleEndian<quint32>(
        (const uchar *)payload.constData() + off->second);
    payload.truncate(off->second);
    if (crc32((const uchar *)payload.constData(), payload.size()) != stored)
        return {}; // corrupt record: missing, never silently wrong pixels
    if (payload.size() < 68) return {};
    int w = qFromLittleEndian<quint16>((const uchar *)payload.constData() + 64);
    int h = qFromLittleEndian<quint16>((const uchar *)payload.constData() + 66);
    uchar filter = payload.size() > 68 ? uchar(payload[68]) : 0;
    if (filter == 6) { // flat-colour cell: 4 bytes RGBA fill w x h
        if (payload.size() < 73) return {};
        QImage img(w, h, QImage::Format_RGBA8888);
        img.fill(QColor(uchar(payload[69]), uchar(payload[70]),
                        uchar(payload[71]), uchar(payload[72])));
        return img;
    }
    if (filter >= 2 && filter <= 5) { // WebP; 4/5 = constant-alpha byte first
        int off = 69;
        int constAlpha = -1;
        if (filter >= 4) {
            if (payload.size() < 70) return {};
            constAlpha = uchar(payload[69]);
            off = 70;
        }
        QImage img = decodeImageBytes(payload.mid(off));
        if (img.isNull() || img.width() != w || img.height() != h) return {};
        if (constAlpha >= 0)
            for (int y = 0; y < h; y++) {
                uchar *row = img.scanLine(y);
                for (int x = 0; x < w; x++) row[x * 4 + 3] = uchar(constAlpha);
            }
        return img;
    }
    QByteArray comp = payload.mid(69);
    QByteArray raw(w * h * 4, 0);
    size_t n = ZSTD_decompress(raw.data(), raw.size(), comp.constData(), comp.size());
    if (ZSTD_isError(n) || int(n) != raw.size()) return {};
    if (filter == 1) {
        int stride = w * 4;
        for (int y = 0; y < h; y++) {
            uchar *row = (uchar *)raw.data() + y * stride;
            for (int i = 4; i < stride; i++) row[i] += row[i - 4];
        }
    }
    QImage img(w, h, QImage::Format_RGBA8888);
    memcpy(img.bits(), raw.constData(), raw.size());
    return img;
}
QImage TileStore::get(const QString &hash) {
    auto it = cache.find(hash);
    if (it != cache.end()) return it.value();
    QImage img = decode(hash);
    if (!img.isNull()) insert(hash, img);
    return img;
}

// ---- source blobs: original encoded kitbash bytes, content-addressed ----
QByteArray BlobStore::get(const QString &hash) {
    auto it = cache.find(hash);
    if (it != cache.end()) return it.value();
    auto off = fileOffsets.find(hash);
    if (off == fileOffsets.end() || filePath.isEmpty()) return {};
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly) || !f.seek(off->first)) return {};
    QByteArray payload = f.read(off->second + 4);
    if (payload.size() < off->second + 4) return {};
    quint32 stored = qFromLittleEndian<quint32>(
        (const uchar *)payload.constData() + off->second);
    payload.truncate(off->second);
    if (crc32((const uchar *)payload.constData(), payload.size()) != stored)
        return {};
    if (payload.size() < 65) return {};
    int fmtLen = uchar(payload[64]);
    if (payload.size() < 65 + fmtLen) return {};
    formats[hash] = QString::fromLatin1(payload.mid(65, fmtLen));
    QByteArray bytes = payload.mid(65 + fmtLen);
    cache[hash] = bytes;
    return bytes;
}
QString BlobStore::put(const QByteArray &bytes, const QString &format) {
    QString hash = sha256Hex(bytes);
    if (!cache.contains(hash)) cache[hash] = bytes;
    formats[hash] = format;
    return hash;
}
qint64 BlobStore::bytesOf(const QString &hash) {
    auto it = cache.find(hash);
    if (it != cache.end()) return it.value().size();
    auto off = fileOffsets.find(hash);
    if (off == fileOffsets.end()) return 0;
    // payload = hash64 + fmtlen1 + fmt + bytes; fmt unknown until read
    return qMax<qint64>(0, off->second - 65 - formats.value(hash).size());
}
bool hasSourceBase(const Node &node) {
    return !node.sourceBlob.isEmpty() || (node.linked && !node.sourcePath.isEmpty());
}
bool sourceMissing(Document &doc, const Node &node) {
    if (!node.sourceBlob.isEmpty()) return !doc.blobs.has(node.sourceBlob);
    if (node.linked && !node.sourcePath.isEmpty()) return !QFile::exists(node.sourcePath);
    return false;
}
QString sourceCacheKey(const Node &node) {
    return !node.sourceBlob.isEmpty() ? "blob:" + node.sourceBlob
                                      : "path:" + node.sourcePath + "@" + node.sourceHash;
}
QImage decodeSourceBytes(const QByteArray &bytes) { return decodeImageBytes(bytes); }
QImage decodeSourceFile(const QString &path) {
    QString e;
    return loadImageFile(path, &e);
}
static QImage sourceImage(Document &doc, const Node &node) {
    QString key = sourceCacheKey(node);
    auto it = doc.sourceCache.find(key);
    if (it != doc.sourceCache.end()) return it.value();
    QImage img;
    if (!node.sourceBlob.isEmpty()) img = decodeImageBytes(doc.blobs.get(node.sourceBlob));
    else if (node.linked && QFile::exists(node.sourcePath)) {
        QString e;
        img = loadImageFile(node.sourcePath, &e);
    }
    if (!img.isNull()) {
        if (doc.sourceCache.size() > 64) doc.sourceCache.clear();
        doc.sourceCache[key] = img;
    }
    return img;
}
QString storageKind(Document &doc, const Node &node) {
    if (node.type != "raster") return node.type;
    if (sourceMissing(doc, node)) return "missing";
    if (!node.sourceBlob.isEmpty())
        return node.deltaTiles.isEmpty() ? "source" : "source+delta";
    if (node.linked && !node.sourcePath.isEmpty())
        return node.deltaTiles.isEmpty() ? "linked" : "linked+delta";
    if (!node.islands.isEmpty()) return "islands";
    if (!node.tiles.isEmpty()) return "tiles";
    return "empty";
}
qint64 nodeStoredBytes(Document &doc, const Node &node) {
    qint64 total = 0;
    if (!node.sourceBlob.isEmpty()) total += doc.blobs.bytesOf(node.sourceBlob) + 77;
    QSet<QString> seen;
    auto addTiles = [&](const QMap<QString, QString> &m) {
        for (auto &h : m) {
            if (seen.contains(h) || h.startsWith("tmp:")) continue;
            seen.insert(h);
            auto off = doc.tiles.fileOffsets.find(h);
            if (off != doc.tiles.fileOffsets.end()) total += off->second + 12;
            else {
                QImage t = doc.tiles.get(h);
                if (!t.isNull()) total += qint64(t.width()) * t.height() / 2; // estimate
            }
        }
    };
    addTiles(node.tiles);
    addTiles(node.deltaTiles);
    addTiles(node.maskTiles);
    for (auto &i : node.islands) {
        if (i.hash.isEmpty() || seen.contains(i.hash)) continue;
        seen.insert(i.hash);
        auto off = doc.tiles.fileOffsets.find(i.hash);
        total += off != doc.tiles.fileOffsets.end() ? off->second + 12
                                                    : qint64(i.w) * i.h / 2;
    }
    return total;
}

void sliceIntoTiles(Document &doc, Node &node, const QImage &imgIn) {
    QImage img = imgIn.convertToFormat(QImage::Format_RGBA8888);
    node.tiles.clear();
    node.contentW = img.width();
    node.contentH = img.height();
    for (int ty = 0; ty * TILE < img.height(); ty++) {
        for (int tx = 0; tx * TILE < img.width(); tx++) {
            QRect r(tx * TILE, ty * TILE, TILE, TILE);
            QImage tile(TILE, TILE, QImage::Format_RGBA8888);
            tile.fill(Qt::transparent);
            QPainter p(&tile);
            p.drawImage(0, 0, img, r.x(), r.y(), r.width(), r.height());
            p.end();
            // skip fully transparent tiles (sparse)
            bool empty = true;
            for (int y = 0; y < TILE && empty; y++) {
                const uchar *line = tile.constScanLine(y);
                for (int x = 3; x < TILE * 4; x += 4) if (line[x]) { empty = false; break; }
            }
            if (empty) continue;
            node.tiles[QString("%1,%2").arg(tx).arg(ty)] = doc.tiles.put(tile);
        }
    }
}
QPoint rasterOffset(const Node &node) {
    int minX = 0, minY = 0; bool first = true;
    auto upd = [&](int x, int y) {
        if (first) { minX = x; minY = y; first = false; }
        else { minX = qMin(minX, x); minY = qMin(minY, y); }
    };
    if (hasSourceBase(node) || node.contentW > 0) upd(0, 0);
    for (auto *m : {&node.tiles, &node.deltaTiles})
        for (auto it = m->begin(); it != m->end(); ++it) {
            QStringList parts = it.key().split(',');
            if (parts.size() == 2) upd(parts[0].toInt() * TILE, parts[1].toInt() * TILE);
        }
    for (auto &i : node.islands) upd(i.x, i.y);
    return {minX, minY};
}
static QRect rasterBounds(const Node &node) {
    QPoint off = rasterOffset(node);
    int maxX = node.contentW, maxY = node.contentH;
    for (auto *m : {&node.tiles, &node.deltaTiles})
        for (auto it = m->begin(); it != m->end(); ++it) {
            QStringList parts = it.key().split(',');
            if (parts.size() != 2) continue;
            maxX = qMax(maxX, (parts[0].toInt() + 1) * TILE);
            maxY = qMax(maxY, (parts[1].toInt() + 1) * TILE);
        }
    for (auto &i : node.islands) {
        maxX = qMax(maxX, i.x + i.w);
        maxY = qMax(maxY, i.y + i.h);
    }
    // tile extent may overshoot content; content wins when no delta/islands beyond
    if (node.deltaTiles.isEmpty() && node.islands.isEmpty() && node.contentW > 0) {
        maxX = node.contentW; maxY = node.contentH;
    }
    return {off.x(), off.y(), qMax(1, maxX - off.x()), qMax(1, maxY - off.y())};
}
static void drawTiles(Document &doc, QPainter &p, const QMap<QString, QString> &m,
                      QPoint off) {
    for (auto it = m.begin(); it != m.end(); ++it) {
        QStringList parts = it.key().split(',');
        if (parts.size() != 2) continue;
        QImage tile = doc.tiles.get(it.value());
        if (!tile.isNull())
            p.drawImage(parts[0].toInt() * TILE - off.x(),
                        parts[1].toInt() * TILE - off.y(), tile);
    }
}
QImage composeRaster(Document &doc, const Node &node) {
    QRect b = rasterBounds(node);
    QPoint off = b.topLeft();
    QImage img(b.width(), b.height(), QImage::Format_RGBA8888);
    img.fill(Qt::transparent);
    QPainter p(&img);
    if (hasSourceBase(node)) {
        QImage src = sourceImage(doc, node);
        if (!src.isNull()) p.drawImage(-off.x(), -off.y(), src);
        else { // missing linked source: loud placeholder, relink to fix
            p.fillRect(QRect(-off.x(), -off.y(), qMax(1, node.contentW),
                             qMax(1, node.contentH)), QColor(255, 0, 255, 90));
            p.setPen(QPen(QColor(255, 0, 255), 3));
            p.drawLine(-off.x(), -off.y(), -off.x() + node.contentW, -off.y() + node.contentH);
            p.drawLine(-off.x() + node.contentW, -off.y(), -off.x(), -off.y() + node.contentH);
        }
    } else {
        drawTiles(doc, p, node.tiles, off);
    }
    for (auto &i : node.islands) {
        QImage tile = doc.tiles.get(i.hash);
        if (tile.isNull()) continue;
        if (i.alphaContour && i.contour.size() >= 3) {
            p.save();
            QPolygonF poly;
            for (auto &pt : i.contour)
                poly.append(QPointF(i.x - off.x() + pt.x(), i.y - off.y() + pt.y()));
            QPainterPath path;
            path.addPolygon(poly);
            path.closeSubpath();
            p.setClipPath(path);
            p.drawImage(QRect(i.x - off.x(), i.y - off.y(), i.w, i.h), tile);
            p.restore();
        } else {
            p.drawImage(QRect(i.x - off.x(), i.y - off.y(), i.w, i.h), tile);
        }
    }
    drawTiles(doc, p, node.deltaTiles, off); // pixel edits over source
    p.end();
    if (node.maskEnabled && !node.maskTiles.isEmpty()) {
        QImage mask(img.size(), QImage::Format_RGBA8888);
        mask.fill(Qt::white); // outside mask tiles = reveal (Krita default)
        QPainter mp(&mask);
        drawTiles(doc, mp, node.maskTiles, off);
        mp.end();
        for (int y = 0; y < img.height(); y++) {
            uchar *px = img.scanLine(y);
            const uchar *mx = mask.constScanLine(y);
            for (int x = 0; x < img.width(); x++) {
                int m = mx[x * 4];
                if (node.maskInvert) m = 255 - m;
                px[x * 4 + 3] = uchar(px[x * 4 + 3] * m / 255);
            }
        }
    }
    return img;
}
static QString sniffFormat(const QByteArray &bytes, const QString &path) {
    if (bytes.startsWith("\xFF\xD8")) return "jpeg";
    if (bytes.startsWith("RIFF") && bytes.mid(8, 4) == "WEBP") return "webp";
    if (bytes.startsWith("\x89PNG")) return "png";
    if (bytes.mid(4, 8).startsWith("ftypavif") || bytes.mid(4, 8).startsWith("ftypavis"))
        return "avif";
    if (bytes.startsWith(QByteArray::fromHex("0000000c4a584c200d0a870a")) ||
        bytes.startsWith("\xFF\x0A")) return "jxl";
    return QFileInfo(path).suffix().toLower();
}
static bool efficientSource(const QString &fmt, qint64 bytes, const QImage &img) {
    if (fmt == "jpeg" || fmt == "webp" || fmt == "avif" || fmt == "jxl") return true;
    // PNG: embed only when already small vs pixels (flat art); noisy PNG
    // re-encodes smaller as codec-choice tiles.
    if (fmt == "png") return bytes < qint64(img.width()) * img.height() / 4;
    return false;
}
static void setNodeSource(Document &doc, Node &node, const QString &path,
                          const QByteArray &bytes, const QImage &img, bool linked) {
    node.contentW = img.width();
    node.contentH = img.height();
    node.sourcePath = path.isEmpty() ? QString() : QFileInfo(path).absoluteFilePath();
    node.sourceHash = sha256Hex(bytes);
    node.linked = linked;
    node.tiles.clear();
    node.islands.clear();
    QString fmt = sniffFormat(bytes, path);
    if (!linked && efficientSource(fmt, bytes.size(), img)) {
        node.sourceBlob = doc.blobs.put(bytes, fmt);
        node.sourceFormat = fmt;
        node.sourceQuality = "original";
    } else if (!linked) {
        node.sourceBlob.clear(); node.sourceFormat.clear(); node.sourceQuality.clear();
        sliceIntoTiles(doc, node, img);
    } else {
        node.sourceBlob.clear(); node.sourceFormat.clear(); node.sourceQuality.clear();
    }
}
Node importImageAsLayer(Document &doc, const QString &path, bool linked, QString *err,
                        int fitW, int fitH) {
    QImage img = loadImageFile(path, err);
    Node n;
    n.id = newId();
    n.name = QFileInfo(path).completeBaseName();
    n.type = "raster";
    if (img.isNull()) return n;
    QFile f(path);
    QByteArray bytes = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    setNodeSource(doc, n, path, bytes, img, linked);
    int cw = fitW > 0 ? fitW : doc.w, ch = fitH > 0 ? fitH : doc.h;
    double s = qMin(1.0, qMin(double(cw) / img.width(), double(ch) / img.height()));
    n.scaleX = n.scaleY = s;
    n.x = (cw - img.width() * s) / 2;
    n.y = (ch - img.height() * s) / 2;
    return n;
}
Node importImageDataAsLayer(Document &doc, const QImage &imgIn, const QString &name) {
    // paste/clipboard: no source file. Store whichever blob is smaller:
    // PNG (lossless, flat) vs WebP q95 (photo, labelled).
    QImage img = imgIn.convertToFormat(QImage::Format_RGBA8888);
    Node n;
    n.id = newId();
    n.name = name.isEmpty() ? "pasted" : name;
    n.type = "raster";
    n.contentW = img.width();
    n.contentH = img.height();
    QByteArray png;
    QBuffer buf(&png);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    QByteArray webp = encodeWebP(img, 95);
    if (!webp.isEmpty() && webp.size() < png.size()) {
        n.sourceBlob = doc.blobs.put(webp, "webp");
        n.sourceFormat = "webp";
        n.sourceQuality = "photo95";
        n.sourceHash = sha256Hex(webp);
    } else if (!png.isEmpty() &&
               efficientSource("png", png.size(), img)) {
        n.sourceBlob = doc.blobs.put(png, "png");
        n.sourceFormat = "png";
        n.sourceQuality = "original";
        n.sourceHash = sha256Hex(png);
    } else {
        sliceIntoTiles(doc, n, img);
    }
    double s = qMin(1.0, qMin(double(doc.w) / img.width(), double(doc.h) / img.height()));
    n.scaleX = n.scaleY = s;
    n.x = (doc.w - img.width() * s) / 2;
    n.y = (doc.h - img.height() * s) / 2;
    return n;
}
bool relinkLayer(Document &doc, Node &node, const QString &path, QString *err,
                 bool resetDelta) {
    QImage img = loadImageFile(path, err);
    if (img.isNull()) return false;
    QFile f(path);
    QByteArray bytes = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    bool linked = node.linked;
    setNodeSource(doc, node, path, bytes, img, linked);
    node.sourceOrigW = node.sourceOrigH = 0;
    if (resetDelta) node.deltaTiles.clear();
    doc.sourceCache.clear();
    return true;
}
bool setSourceMode(Document &doc, Node &node, const QString &mode, QString *err) {
    if (mode == "linked") {
        if (node.sourcePath.isEmpty() || !QFile::exists(node.sourcePath)) {
            if (err) *err = "no source file on disk to link (relink first)";
            return false;
        }
        node.linked = true;
        node.sourceBlob.clear();
        node.sourceFormat.clear();
        node.sourceQuality.clear();
        doc.sourceCache.clear();
        return true;
    }
    if (mode == "embed") {
        if (!node.sourceBlob.isEmpty()) { node.linked = false; return true; }
        if (node.sourcePath.isEmpty() || !QFile::exists(node.sourcePath)) {
            if (err) *err = "source file missing; cannot embed";
            return false;
        }
        QString e;
        QImage img = loadImageFile(node.sourcePath, &e);
        if (img.isNull()) { if (err) *err = e; return false; }
        QFile f(node.sourcePath);
        QByteArray bytes = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        // keep delta/mask/transform; swap base representation only
        QMap<QString, QString> delta = node.deltaTiles;
        setNodeSource(doc, node, node.sourcePath, bytes, img, false);
        node.deltaTiles = delta;
        doc.sourceCache.clear();
        return true;
    }
    if (err) *err = "bad source mode " + mode;
    return false;
}
bool floodFillLayer(Document &doc, Node &node, QPointF localPos, QColor color) {
    QImage img = composeRaster(doc, node);
    QPoint seed = localPos.toPoint() - rasterOffset(node);
    if (!img.rect().contains(seed)) return false;
    QRgb target = img.pixel(seed);
    QRgb replacement = color.rgba();
    if (target == replacement) return false;
    QVector<QPoint> stack{seed};
    QVector<uchar> seen(qsizetype(img.width()) * img.height(), 0);
    auto close = [&](QRgb a, QRgb b) {
        return qAbs(qRed(a) - qRed(b)) < 24 && qAbs(qGreen(a) - qGreen(b)) < 24 &&
               qAbs(qBlue(a) - qBlue(b)) < 24 && qAbs(qAlpha(a) - qAlpha(b)) < 24;
    };
    QImage region(img.size(), QImage::Format_RGBA8888);
    region.fill(Qt::transparent);
    bool any = false;
    while (!stack.isEmpty()) {
        QPoint pt = stack.takeLast();
        qsizetype idx = qsizetype(pt.y()) * img.width() + pt.x();
        if (seen[idx]) continue;
        seen[idx] = 1;
        if (node.alphaLock && qAlpha(img.pixel(pt)) == 0) continue;
        if (!close(img.pixel(pt), target)) continue;
        region.setPixel(pt, node.alphaLock
                                ? qRgba(color.red(), color.green(), color.blue(),
                                        qAlpha(img.pixel(pt)))
                                : replacement);
        any = true;
        if (pt.x() > 0) stack.append({pt.x() - 1, pt.y()});
        if (pt.x() + 1 < img.width()) stack.append({pt.x() + 1, pt.y()});
        if (pt.y() > 0) stack.append({pt.x(), pt.y() - 1});
        if (pt.y() + 1 < img.height()) stack.append({pt.x(), pt.y() + 1});
    }
    if (!any) return false;
    if (hasSourceBase(node) || !node.islands.isEmpty()) {
        // delta overlay: filled pixels over source; transparent fill = erase
        // via mask is handled by caller choosing erase tool, here opaque-ish
        Node tmp; tmp.type = "raster";
        QImage shifted(region.width() + qMax(0, rasterOffset(node).x()),
                       region.height() + qMax(0, rasterOffset(node).y()),
                       QImage::Format_RGBA8888);
        shifted.fill(Qt::transparent);
        QPainter pp(&shifted);
        pp.drawImage(rasterOffset(node), region);
        pp.end();
        sliceIntoTiles(doc, tmp, shifted);
        // merge over existing delta
        QImage merged = composeRaster(doc, node); // current, for delta base
        Q_UNUSED(merged);
        for (auto it = tmp.tiles.begin(); it != tmp.tiles.end(); ++it) {
            if (!node.deltaTiles.contains(it.key())) {
                node.deltaTiles[it.key()] = it.value();
            } else {
                QImage base = doc.tiles.get(node.deltaTiles[it.key()]);
                QImage over = doc.tiles.get(it.value());
                QPainter mp(&base);
                mp.drawImage(0, 0, over);
                mp.end();
                node.deltaTiles[it.key()] = doc.tiles.putTemp(base);
            }
        }
        node.islands.clear();
    } else {
        QPainter pp(&img);
        pp.drawImage(0, 0, region);
        pp.end();
        Node tmp = node;
        sliceIntoTiles(doc, tmp, img);
        node.tiles = tmp.tiles;
    }
    return true;
}
void paintStamp(Document &doc, Node &node, QPointF localPos, double radius, QColor color, bool erase) {
    // Source/island layers: paint lands in delta tiles, erase lands in the
    // mask — the source blob/islands stay untouched (crunch stays crunched).
    bool sourceBase = hasSourceBase(node) || !node.islands.isEmpty();
    if (node.alphaLock && erase) return; // preserve transparency: eraser is a no-op
    QImage lockImg; QPoint lockOff;
    if (node.alphaLock && sourceBase) {
        lockImg = composeRaster(doc, node); // existing alpha+colour (mask applied)
        lockOff = rasterOffset(node);
    }
    if (erase && sourceBase) {
        if (!node.maskEnabled) {
            node.maskEnabled = true;
            node.maskInvert = false;
            // materialise white mask over content so missing tiles != black
            QImage white(qMax(1, node.contentW), qMax(1, node.contentH),
                         QImage::Format_RGBA8888);
            white.fill(Qt::white);
            Node tmp; tmp.type = "raster";
            sliceIntoTiles(doc, tmp, white);
            node.maskTiles = tmp.tiles;
        }
        // stamp black into mask with coverage (reuse tile painting below by
        // painting opaque black into maskTiles through a shim node view)
        Node shim = node;
        shim.alphaLock = false;
        shim.tiles = node.maskTiles;
        shim.sourceBlob.clear(); shim.linked = false; shim.islands.clear();
        // paintStamp on shim would recurse into sourceBase=false path
        paintStamp(doc, shim, localPos, radius, QColor(0, 0, 0, color.alpha()), false);
        node.maskTiles = shim.tiles;
        return;
    }
    QMap<QString, QString> &target = sourceBase ? node.deltaTiles : node.tiles;
    int r = qMax(1, int(radius));
    int x0 = int(localPos.x()) - r, y0 = int(localPos.y()) - r;
    int x1 = int(localPos.x()) + r, y1 = int(localPos.y()) + r;
    double ca = color.alpha() / 255.0;
    for (int ty = qFloor(double(y0) / TILE); ty <= qFloor(double(y1) / TILE); ty++) {
        for (int tx = qFloor(double(x0) / TILE); tx <= qFloor(double(x1) / TILE); tx++) {
            QString key = QString("%1,%2").arg(tx).arg(ty);
            QImage tile = target.contains(key) ? doc.tiles.get(target[key]) : QImage();
            if (tile.isNull()) {
                tile = QImage(TILE, TILE, QImage::Format_RGBA8888);
                tile.fill(Qt::transparent);
            } else if (tile.format() != QImage::Format_RGBA8888) {
                tile = tile.convertToFormat(QImage::Format_RGBA8888);
            } else {
                tile.detach();
            }
            int lx0 = qMax(0, x0 - tx * TILE), lx1 = qMin(TILE - 1, x1 - tx * TILE);
            int ly0 = qMax(0, y0 - ty * TILE), ly1 = qMin(TILE - 1, y1 - ty * TILE);
            for (int y = ly0; y <= ly1; y++) {
                uchar *px = tile.scanLine(y);
                double dy = (y + ty * TILE) - localPos.y();
                for (int x = lx0; x <= lx1; x++) {
                    double dx = (x + tx * TILE) - localPos.x();
                    double d = std::sqrt(dx * dx + dy * dy);
                    double cov = qBound(0.0, radius - d + 0.5, 1.0);
                    if (cov <= 0) continue;
                    uchar *pxp = px + x * 4;
                    if (node.alphaLock) {
                        // only existing alpha>0 pixels, alpha preserved exactly
                        int gx = x + tx * TILE - lockOff.x();
                        int gy = y + ty * TILE - lockOff.y();
                        const uchar *lp = nullptr;
                        double lockA;
                        if (sourceBase) {
                            if (gx < 0 || gy < 0 || gx >= lockImg.width() ||
                                gy >= lockImg.height())
                                continue;
                            lp = lockImg.constScanLine(gy) + gx * 4;
                            lockA = lp[3] / 255.0;
                        } else {
                            lockA = pxp[3] / 255.0;
                        }
                        if (lockA <= 0) continue;
                        double a = cov * ca;
                        const uchar *dst = lp ? lp : pxp;
                        pxp[0] = uchar(color.red() * a + dst[0] * (1 - a));
                        pxp[1] = uchar(color.green() * a + dst[1] * (1 - a));
                        pxp[2] = uchar(color.blue() * a + dst[2] * (1 - a));
                        pxp[3] = uchar(lockA * 255);
                        continue;
                    }
                    if (erase) {
                        pxp[3] = uchar(pxp[3] * (1 - cov * ca));
                    } else {
                        double a = cov * ca;
                        double da = pxp[3] / 255.0;
                        double oa = a + da * (1 - a);
                        if (oa > 0) {
                            pxp[0] = uchar((color.red() * a + pxp[0] * da * (1 - a)) / oa);
                            pxp[1] = uchar((color.green() * a + pxp[1] * da * (1 - a)) / oa);
                            pxp[2] = uchar((color.blue() * a + pxp[2] * da * (1 - a)) / oa);
                            pxp[3] = uchar(oa * 255);
                        }
                    }
                }
            }
            target[key] = doc.tiles.putTemp(tile);
            node.contentW = qMax(node.contentW, x1 + 1);
            node.contentH = qMax(node.contentH, y1 + 1);
        }
    }
}
QRect alphaBBox(const QImage &imgIn) {
    QImage img = imgIn.convertToFormat(QImage::Format_RGBA8888);
    int minX = img.width(), minY = img.height(), maxX = -1, maxY = -1;
    for (int y = 0; y < img.height(); y++) {
        const uchar *p = img.constScanLine(y);
        for (int x = 0; x < img.width(); x++) {
            if (p[x * 4 + 3]) {
                minX = qMin(minX, x); maxX = qMax(maxX, x);
                minY = qMin(minY, y); maxY = qMax(maxY, y);
            }
        }
    }
    if (maxX < 0) return {};
    return {minX, minY, maxX - minX + 1, maxY - minY + 1};
}

// ---- paintable mask (any node; greyscale tiles, node-local coords) ----
void ensureMask(Document &doc, Node &node) {
    node.maskEnabled = true;
    if (!node.maskTiles.isEmpty()) return;
    QRectF b = nodeLocalBounds(doc, node);
    QRect r = b.toAlignedRect();
    if (r.width() < 1) r.setWidth(1);
    if (r.height() < 1) r.setHeight(1);
    QImage white(r.width() + qMax(0, r.x()), r.height() + qMax(0, r.y()),
                 QImage::Format_RGBA8888);
    white.fill(Qt::transparent);
    QPainter p(&white);
    p.fillRect(QRect(qMax(0, r.x()), qMax(0, r.y()), r.width(), r.height()),
               Qt::white);
    p.end();
    Node tmp; tmp.type = "raster";
    sliceIntoTiles(doc, tmp, white);
    // drop fully-transparent tiles: missing mask tile = reveal
    for (auto it = tmp.tiles.begin(); it != tmp.tiles.end();) {
        QImage t = doc.tiles.get(it.value());
        bool any = false;
        for (int y = 0; y < t.height() && !any; y++) {
            const uchar *px = t.constScanLine(y);
            for (int x = 0; x < t.width(); x++)
                if (px[x * 4 + 3]) { any = true; break; }
        }
        it = any ? std::next(it) : tmp.tiles.erase(it);
    }
    node.maskTiles = tmp.tiles;
    node.maskInvert = false;
}
void paintMaskStamp(Document &doc, Node &node, QPointF localPos, double radius,
                    int value) {
    ensureMask(doc, node);
    int r = qMax(1, int(radius));
    int x0 = int(localPos.x()) - r, y0 = int(localPos.y()) - r;
    int x1 = int(localPos.x()) + r, y1 = int(localPos.y()) + r;
    for (int ty = qFloor(double(y0) / TILE); ty <= qFloor(double(y1) / TILE); ty++)
        for (int tx = qFloor(double(x0) / TILE); tx <= qFloor(double(x1) / TILE); tx++) {
            QString key = QString("%1,%2").arg(tx).arg(ty);
            QImage tile = node.maskTiles.contains(key)
                              ? doc.tiles.get(node.maskTiles[key]) : QImage();
            if (tile.isNull()) {
                tile = QImage(TILE, TILE, QImage::Format_RGBA8888);
                tile.fill(Qt::white);
            } else {
                tile = tile.convertToFormat(QImage::Format_RGBA8888);
                tile.detach();
            }
            for (int y = qMax(0, y0 - ty * TILE); y <= qMin(TILE - 1, y1 - ty * TILE); y++) {
                uchar *px = tile.scanLine(y);
                double dy = (y + ty * TILE) - localPos.y();
                for (int x = qMax(0, x0 - tx * TILE); x <= qMin(TILE - 1, x1 - tx * TILE); x++) {
                    double dx = (x + tx * TILE) - localPos.x();
                    double cov = qBound(0.0, radius - std::sqrt(dx * dx + dy * dy) + 0.5, 1.0);
                    if (cov <= 0) continue;
                    uchar *p = px + x * 4;
                    int grey = p[3] ? p[0] : 255; // transparent tile px = reveal
                    int v = int(grey * (1 - cov) + value * cov + 0.5);
                    p[0] = p[1] = p[2] = uchar(qBound(0, v, 255));
                    p[3] = 255;
                }
            }
            node.maskTiles[key] = doc.tiles.putTemp(tile);
        }
}
bool maskOp(Document &doc, Node &node, const QString &op, int value, QString *err) {
    if (op == "add") { ensureMask(doc, node); return true; }
    if (op == "remove") {
        node.maskTiles.clear(); node.maskEnabled = false; node.maskInvert = false;
        return true;
    }
    if (op == "enable") { ensureMask(doc, node); node.maskEnabled = true; return true; }
    if (op == "disable") { node.maskEnabled = false; return true; }
    if (op == "invert") { ensureMask(doc, node); node.maskInvert = !node.maskInvert; return true; }
    if (op == "fill" || op == "clear") {
        int v = op == "clear" ? 255 : qBound(0, value, 255);
        node.maskTiles.clear();
        node.maskInvert = false;
        ensureMask(doc, node);
        if (v != 255) {
            QRectF b = nodeLocalBounds(doc, node);
            paintMaskStamp(doc, node, b.center(),
                           qMax(b.width(), b.height()), v);
            // stamp is circular; force exact fill over bounds tiles
            for (auto it = node.maskTiles.begin(); it != node.maskTiles.end(); ++it) {
                QImage t(TILE, TILE, QImage::Format_RGBA8888);
                t.fill(QColor(v, v, v, 255));
                it.value() = doc.tiles.putTemp(t);
            }
        }
        return true;
    }
    if (err) *err = "bad mask op " + op + " (add|remove|invert|fill|clear|enable|disable)";
    return false;
}
QImage maskThumbnail(Document &doc, const Node &node, int size) {
    QImage img(size, size, QImage::Format_RGBA8888);
    img.fill(Qt::white);
    if (node.maskTiles.isEmpty()) return img;
    QRectF b = nodeLocalBounds(doc, node);
    QRect r = b.toAlignedRect();
    if (r.width() < 1 || r.height() < 1) return img;
    QImage mask(r.size(), QImage::Format_RGBA8888);
    mask.fill(Qt::white);
    QPainter p(&mask);
    drawTiles(doc, p, node.maskTiles, r.topLeft());
    p.end();
    if (node.maskInvert) mask.invertPixels(QImage::InvertRgb);
    return mask.scaled(size, size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(QImage::Format_RGBA8888);
}
// multiply img alpha by node mask; img covers localRect in node-local coords
static QImage applyNodeMask(Document &doc, const Node &node, QImage img,
                            const QRectF &localRect) {
    if (!node.maskEnabled || node.maskTiles.isEmpty() || img.isNull()) return img;
    img = img.convertToFormat(QImage::Format_RGBA8888);
    QRect r = localRect.toAlignedRect();
    QImage mask(qMax(1, r.width()), qMax(1, r.height()), QImage::Format_RGBA8888);
    mask.fill(Qt::white);
    QPainter p(&mask);
    drawTiles(doc, p, node.maskTiles, r.topLeft());
    p.end();
    double sx = double(mask.width()) / img.width();
    double sy = double(mask.height()) / img.height();
    for (int y = 0; y < img.height(); y++) {
        uchar *px = img.scanLine(y);
        const uchar *mx = mask.constScanLine(qMin(mask.height() - 1, int(y * sy)));
        for (int x = 0; x < img.width(); x++) {
            int m = mx[qMin(mask.width() - 1, int(x * sx)) * 4 + 3]
                        ? mx[qMin(mask.width() - 1, int(x * sx)) * 4] : 255;
            if (node.maskInvert) m = 255 - m;
            px[x * 4 + 3] = uchar(px[x * 4 + 3] * m / 255);
        }
    }
    return img;
}

// ---- text / fonts / shapes / perspective ----
// Fonts are referenced (path hint + family + hash), never packed into the
// .ppaint. Resolution: linked path -> shared font folder -> system ->
// fallback chain -> bundled DejaVu Sans. Layout (glyphs/advances/lines) is
// cached in the manifest; pixels are rasterized at render scale, not baked.
QString sharedFontDir() {
    QString env = qEnvironmentVariable("PHOTON_PAINT_FONT_DIR");
    if (!env.isEmpty()) return env;
    QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (base.isEmpty()) base = QDir::homePath() + "/.local/share";
    return base + "/photon-paint/fonts";
}
static QFont styledFont(const QString &family, const QString &style, double size,
                        double letterSpacing) {
    QFont f(family);
    f.setPixelSize(qMax(1, int(std::round(size))));
    QString st = style.toLower();
    if (st.contains("bold")) f.setBold(true);
    if (st.contains("italic") || st.contains("oblique")) f.setItalic(true);
    if (letterSpacing != 0) f.setLetterSpacing(QFont::AbsoluteSpacing, letterSpacing);
    return f;
}
static QString loadFontFile(const QString &path) {
    static QHash<QString, QString> cache;
    if (cache.contains(path)) return cache[path];
    int id = QFontDatabase::addApplicationFont(path);
    QString fam = id >= 0 ? QFontDatabase::applicationFontFamilies(id).value(0) : QString();
    cache[path] = fam;
    return fam;
}
static QString builtinFontFamily() {
    static QString fam;
    if (fam.isEmpty()) {
        int id = QFontDatabase::addApplicationFont(":/photon-paint/DejaVuSans.ttf");
        fam = id >= 0 ? QFontDatabase::applicationFontFamilies(id).value(0)
                      : QString("DejaVu Sans");
    }
    return fam;
}
FontResolution resolveFont(const Document &doc, const Node &node) {
    FontResolution r;
    auto finish = [&](const QString &family, const QString &status,
                      const QString &path, bool missing) {
        r.font = styledFont(family, node.fontStyle, node.fontSize, node.letterSpacing);
        r.status = status; r.resolvedPath = path; r.familyUsed = family;
        r.missing = missing;
        return r;
    };
    if (!qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        // headless core-only process: no font engine; layout stays cached
        r.font = QFont(node.fontFamily);
        r.status = "unresolved"; r.familyUsed = node.fontFamily; r.missing = true;
        return r;
    }
    // 1. linked path (relative to document, then as given)
    if (!node.fontPath.isEmpty()) {
        QStringList cands;
        if (!doc.filePath.isEmpty())
            cands << QFileInfo(doc.filePath).absoluteDir().filePath(node.fontPath);
        cands << node.fontPath;
        for (auto &c : cands) {
            if (QFile::exists(c)) {
                QString fam = loadFontFile(c);
                if (!fam.isEmpty()) return finish(fam, "linked", c, false);
            }
        }
    }
    // 2. shared font folder: file whose family matches, or name matches
    {
        QDir dir(sharedFontDir());
        if (dir.exists()) {
            QString want = node.fontFamily;
            want.remove(' '); want = want.toLower();
            for (auto &fi : dir.entryInfoList({"*.ttf", "*.otf", "*.ttc", "*.woff", "*.woff2"},
                                              QDir::Files)) {
                QString base = fi.completeBaseName();
                base.remove(' '); base.remove('-'); base.remove('_');
                QString fam = loadFontFile(fi.absoluteFilePath());
                if (fam.compare(node.fontFamily, Qt::CaseInsensitive) == 0 ||
                    base.toLower().startsWith(want))
                    return finish(fam.isEmpty() ? node.fontFamily : fam, "shared",
                                  fi.absoluteFilePath(), false);
            }
        }
    }
    // 3. system fonts
    for (auto &fam : QFontDatabase::families())
        if (fam.compare(node.fontFamily, Qt::CaseInsensitive) == 0)
            return finish(fam, "system", {}, false);
    // 4. fallback chain (system families)
    for (auto &fb : node.fontFallbacks)
        for (auto &fam : QFontDatabase::families())
            if (fam.compare(fb, Qt::CaseInsensitive) == 0)
                return finish(fam, "fallback", {}, true);
    // 5. bundled built-in
    return finish(builtinFontFamily(), "builtin", {}, true);
}
static QPointF anchorOffset(const QString &anchor, double w, double h) {
    double fx = anchor.endsWith('c') ? 0.5 : anchor.endsWith('r') ? 1.0 : 0.0;
    double fy = anchor.startsWith('m') ? 0.5 : anchor.startsWith('b') ? 1.0 : 0.0;
    return {-fx * w, -fy * h};
}
QJsonObject layoutText(Document &doc, const Node &node) {
    FontResolution fr = resolveFont(doc, node);
    QFont font = fr.font;
    QFontMetricsF fm(font);
    double lineH = fm.height() * qMax(0.1, node.lineHeight);
    QTextOption opt;
    opt.setAlignment(node.align == "center" ? Qt::AlignHCenter
                     : node.align == "right" ? Qt::AlignRight : Qt::AlignLeft);
    if (node.boxW > 0) opt.setWrapMode(QTextOption::WordWrap);
    else opt.setWrapMode(QTextOption::NoWrap);
    QJsonArray lines;
    double maxW = 0, y = 0;
    QStringList paras = node.text.split('\n');
    for (auto &para : paras) {
        QTextLayout layout(para, font);
        layout.setTextOption(opt);
        layout.beginLayout();
        bool any = false;
        while (true) {
            QTextLine line = layout.createLine();
            if (!line.isValid()) break;
            any = true;
            line.setLineWidth(node.boxW > 0 ? node.boxW : 1e7);
            double lw = line.naturalTextWidth();
            double lx = node.align == "center" ? (qMax(node.boxW, lw) - lw) / 2
                        : node.align == "right" ? qMax(node.boxW, lw) - lw : 0;
            line.setPosition({lx, y});
            QJsonArray glyphs;
            for (auto &run : layout.glyphRuns(line.textStart(), line.textLength())) {
                auto idx = run.glyphIndexes();
                auto pos = run.positions();
                for (int i = 0; i < idx.size() && i < pos.size(); i++) {
                    double adv = i + 1 < pos.size() ? pos[i + 1].x() - pos[i].x() : 0;
                    glyphs.append(QJsonObject{{"id", int(idx[i])},
                                              {"x", pos[i].x()}, {"y", pos[i].y()},
                                              {"advance", adv}});
                }
            }
            lines.append(QJsonObject{
                {"text", para.mid(line.textStart(), line.textLength())},
                {"x", lx}, {"y", y}, {"baseline", y + fm.ascent()},
                {"width", lw}, {"glyphs", glyphs}});
            maxW = qMax(maxW, lx + lw);
            y += lineH;
            if (line.textStart() + line.textLength() >= para.size()) break;
        }
        layout.endLayout();
        if (!any) y += lineH;
    }
    double w = node.boxW > 0 ? node.boxW : maxW;
    double h = qMax(lineH, y);
    QPointF off = anchorOffset(node.anchor, w, h);
    QJsonArray cps;
    QSet<uint> seen;
    QVector<int> cpList;
    for (uint cp : node.text.toUcs4())
        if (!seen.contains(cp)) { seen.insert(cp); cpList.append(int(cp)); }
    std::sort(cpList.begin(), cpList.end());
    for (int cp : cpList) cps.append(cp);
    return {{"bounds", QJsonObject{{"x", off.x()}, {"y", off.y()}, {"w", w}, {"h", h}}},
            {"ascent", fm.ascent()}, {"descent", fm.descent()},
            {"line_height", lineH}, {"lines", lines}, {"codepoints", cps},
            {"font_status", fr.status}, {"font_family_used", fr.familyUsed}};
}
void refreshTextLayout(Document &doc, Node &node) {
    if (node.type != "text") return;
    node.textLayout = layoutText(doc, node);
    QJsonObject b = node.textLayout["bounds"].toObject();
    node.contentW = int(std::ceil(b["w"].toDouble()));
    node.contentH = int(std::ceil(b["h"].toDouble()));
}
QRectF textLocalBounds(Document &doc, const Node &node) {
    QJsonObject b = node.textLayout["bounds"].toObject();
    if (b.isEmpty() || node.textLayout["font_status"].toString() == "unresolved") {
        Node copy = node;
        QJsonObject l = layoutText(doc, copy);
        b = l["bounds"].toObject();
    }
    double pad = node.textStrokeW;
    return QRectF(b["x"].toDouble(), b["y"].toDouble(),
                  qMax(1.0, b["w"].toDouble()), qMax(1.0, b["h"].toDouble()))
        .adjusted(-pad, -pad, pad, pad);
}
QImage renderTextImage(Document &doc, const Node &node, double scale, QPointF *offsetOut) {
    QRectF bounds = textLocalBounds(doc, node);
    if (offsetOut) *offsetOut = bounds.topLeft();
    int w = qMax(1, int(std::ceil(bounds.width() * scale)));
    int h = qMax(1, int(std::ceil(bounds.height() * scale)));
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);
    FontResolution fr = resolveFont(doc, node);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::TextAntialiasing);
    p.scale(scale, scale);
    p.translate(-bounds.topLeft());
    QPointF off = bounds.topLeft() + QPointF(node.textStrokeW, node.textStrokeW);
    p.translate(off);
    QFont font = fr.font;
    if (node.textStrokeW > 0) {
        QPainterPath path;
        QFontMetricsF fm(font);
        double lineH = fm.height() * qMax(0.1, node.lineHeight);
        double yy = 0;
        for (auto &para : node.text.split('\n')) {
            double lw = fm.horizontalAdvance(para);
            double lx = node.align == "center" ? (qMax(node.boxW, lw) - lw) / 2
                        : node.align == "right" ? qMax(node.boxW, lw) - lw : 0;
            path.addText(lx, yy + fm.ascent(), font, para);
            yy += lineH;
        }
        p.setPen(QPen(QColor(node.strokeColor), node.textStrokeW * 2,
                      Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(QColor(node.textColor));
        p.drawPath(path);
    } else {
        p.setFont(font);
        p.setPen(QColor(node.textColor));
        QTextOption opt;
        opt.setAlignment(node.align == "center" ? Qt::AlignHCenter
                         : node.align == "right" ? Qt::AlignRight : Qt::AlignLeft);
        opt.setWrapMode(node.boxW > 0 ? QTextOption::WordWrap : QTextOption::NoWrap);
        QFontMetricsF fm(font);
        double lineH = fm.height() * qMax(0.1, node.lineHeight);
        double yy = 0;
        for (auto &para : node.text.split('\n')) {
            QTextLayout layout(para, font);
            layout.setTextOption(opt);
            layout.beginLayout();
            while (true) {
                QTextLine line = layout.createLine();
                if (!line.isValid()) break;
                line.setLineWidth(node.boxW > 0 ? node.boxW : 1e7);
                double lw = line.naturalTextWidth();
                double lx = node.align == "center" ? (qMax(node.boxW, lw) - lw) / 2
                            : node.align == "right" ? qMax(node.boxW, lw) - lw : 0;
                line.setPosition({lx, yy});
                line.draw(&p, {0, 0});
                yy += lineH;
                if (line.textStart() + line.textLength() >= para.size()) break;
            }
            layout.endLayout();
        }
    }
    p.end();
    return img;
}
QPainterPath shapePath(const Node &node) {
    QPainterPath path;
    if (node.shapeKind == "ellipse") {
        path.addEllipse(QRectF(0, 0, node.shapeW, node.shapeH));
    } else if (node.shapeKind == "rounded") {
        path.addRoundedRect(QRectF(0, 0, node.shapeW, node.shapeH),
                            node.cornerRadius, node.cornerRadius);
    } else if (node.shapeKind == "polygon" || node.shapeKind == "polyline") {
        if (!node.shapePoints.isEmpty()) {
            path.moveTo(node.shapePoints[0]);
            for (int i = 1; i < node.shapePoints.size(); i++) path.lineTo(node.shapePoints[i]);
            if (node.shapeKind == "polygon") path.closeSubpath();
        }
    } else if (node.shapeKind == "path") {
        if (!node.shapePoints.isEmpty()) {
            path.moveTo(node.shapePoints[0]);
            for (int i = 1; i < node.shapePoints.size(); i++) {
                int ci = (i - 1) * 2;
                if (ci + 1 < node.shapeCtrls.size())
                    path.cubicTo(node.shapeCtrls[ci], node.shapeCtrls[ci + 1],
                                 node.shapePoints[i]);
                else
                    path.lineTo(node.shapePoints[i]);
            }
        }
    } else {
        path.addRect(QRectF(0, 0, node.shapeW, node.shapeH));
    }
    return path;
}
QRectF shapeLocalBounds(const Node &node) {
    QRectF b = shapePath(node).boundingRect();
    double pad = node.shapeStrokeW / 2 + 1;
    if (b.isNull() || b.width() <= 0) b = QRectF(0, 0, qMax(1.0, node.shapeW), qMax(1.0, node.shapeH));
    return b.adjusted(-pad, -pad, pad, pad);
}
QImage renderShapeImage(Document &doc, const Node &node, double scale, QPointF *offsetOut) {
    Q_UNUSED(doc);
    QRectF bounds = shapeLocalBounds(node);
    if (offsetOut) *offsetOut = bounds.topLeft();
    int w = qMax(1, int(std::ceil(bounds.width() * scale)));
    int h = qMax(1, int(std::ceil(bounds.height() * scale)));
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(scale, scale);
    p.translate(-bounds.topLeft());
    QPainterPath path = shapePath(node);
    bool noFill = node.shapeMode == "outline" || node.fill.isEmpty() ||
                  node.fill == "none" || node.shapeKind == "polyline" ||
                  node.shapeKind == "path";
    if (!noFill) {
        if (!node.fill2.isEmpty()) {
            QRectF b = path.boundingRect();
            QLinearGradient g(b.topLeft(), b.bottomRight());
            g.setColorAt(0, QColor(node.fill));
            g.setColorAt(1, QColor(node.fill2));
            p.fillPath(path, g);
        } else {
            p.fillPath(path, QColor(node.fill));
        }
    }
    if (node.shapeMode != "filled" && node.shapeStrokeW > 0 &&
        !node.shapeStroke.isEmpty() && node.shapeStroke != "none") {
        QPen pen(QColor(node.shapeStroke), node.shapeStrokeW);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    }
    p.end();
    return img;
}
// solid fill: one colour (+optional 2-stop gradient), manifest only
Node makeFillNode(const QString &color, double w, double h, const QString &name) {
    Node n;
    n.id = newId();
    n.type = "fill";
    n.name = name.isEmpty() ? "fill " + color : name;
    n.fill = color;
    n.shapeW = qMax(1.0, w);
    n.shapeH = qMax(1.0, h);
    return n;
}
QRectF fillLocalBounds(const Node &node) {
    return QRectF(0, 0, qMax(1.0, node.shapeW), qMax(1.0, node.shapeH));
}
QImage renderFillImage(const Node &node, double scale, QPointF *offsetOut) {
    if (offsetOut) *offsetOut = {0, 0};
    int w = qMax(1, int(std::ceil(node.shapeW * scale)));
    int h = qMax(1, int(std::ceil(node.shapeH * scale)));
    QImage img(w, h, QImage::Format_RGBA8888);
    if (node.fill2.isEmpty()) {
        img.fill(QColor(node.fill));
    } else {
        QPainter p(&img);
        QLinearGradient g(0, 0, w, h);
        g.setColorAt(0, QColor(node.fill));
        g.setColorAt(1, QColor(node.fill2));
        p.fillRect(img.rect(), g);
        p.end();
    }
    return img;
}
QVector<QPointF> perspCornersFor(const QRectF &bounds, double tiltX, double tiltY,
                                 double dist) {
    // Rotate bounds corners around centre axes, project with distance.
    // tiltY: around vertical axis (left/right edges recede); tiltX: horizontal.
    double d = qMax(50.0, dist);
    double ax = tiltX * M_PI / 180.0, ay = tiltY * M_PI / 180.0;
    QPointF c = bounds.center();
    QVector<QPointF> corners = {bounds.topLeft(), bounds.topRight(),
                                bounds.bottomRight(), bounds.bottomLeft()};
    QVector<QPointF> out;
    for (auto &pt : corners) {
        double x = pt.x() - c.x(), y = pt.y() - c.y(), z = 0;
        // rotate Y then X
        double x1 = x * std::cos(ay) + z * std::sin(ay);
        double z1 = -x * std::sin(ay) + z * std::cos(ay);
        double y2 = y * std::cos(ax) - z1 * std::sin(ax);
        double z2 = y * std::sin(ax) + z1 * std::cos(ax);
        double s = d / qMax(10.0, d + z2);
        out.append({c.x() + x1 * s, c.y() + y2 * s});
    }
    return out;
}
bool setPerspective(Document &doc, Node &node, double tiltX, double tiltY, double dist,
                    QString *err) {
    if (node.type == "marker" || node.type == "stamp") {
        if (err) *err = "perspective needs a visual node (not marker/stamp)";
        return false;
    }
    node.tiltX = tiltX; node.tiltY = tiltY; node.perspDist = dist;
    node.perspCorners = perspCornersFor(nodeLocalBounds(doc, node), tiltX, tiltY, dist);
    node.hasPersp = true;
    return true;
}
bool setPerspectiveCorners(Node &node, const QVector<QPointF> &corners, QString *err) {
    if (corners.size() != 4) { if (err) *err = "perspective needs 4 corners"; return false; }
    if (node.type == "marker" || node.type == "stamp") {
        if (err) *err = "perspective needs a visual node (not marker/stamp)";
        return false;
    }
    node.perspCorners = corners;
    node.hasPersp = true;
    return true;
}
void clearPerspective(Node &node) {
    node.hasPersp = false;
    node.perspCorners.clear();
    node.tiltX = node.tiltY = 0;
}
static QTransform perspTransform(const QRectF &bounds, const QVector<QPointF> &corners) {
    QPolygonF src({bounds.topLeft(), bounds.topRight(), bounds.bottomRight(),
                   bounds.bottomLeft()});
    QPolygonF dst(corners);
    QTransform t;
    if (QTransform::quadToQuad(src, dst, t)) return t;
    return QTransform();
}


// ---- rendering ----
QPainter::CompositionMode blendMode(const QString &b) {
    if (b == "multiply") return QPainter::CompositionMode_Multiply;
    if (b == "screen") return QPainter::CompositionMode_Screen;
    if (b == "overlay") return QPainter::CompositionMode_Overlay;
    if (b == "add") return QPainter::CompositionMode_Plus;
    if (b == "darken") return QPainter::CompositionMode_Darken;
    if (b == "lighten") return QPainter::CompositionMode_Lighten;
    if (b == "difference") return QPainter::CompositionMode_Difference;
    if (b == "softlight") return QPainter::CompositionMode_SoftLight;
    if (b == "hardlight") return QPainter::CompositionMode_HardLight;
    return QPainter::CompositionMode_SourceOver;
}
static QString variantDefault(const Symbol &sym, const QString &group) {
    for (auto &g : sym.variantGroups) if (g.name == group) return g.def;
    return {};
}
static int clipFrameAbs(const Symbol &target, const Node &node) {
    for (auto &c : target.clips) {
        if (c.name == node.clipName) {
            int len = qMax(1, c.end - c.start + 1);
            int f = node.clipFrame;
            if (c.mode == "once") f = qBound(0, f, len - 1);
            else if (c.mode == "pingpong" && len > 1) {
                int period = 2 * len - 2;
                f = ((f % period) + period) % period;
                if (f >= len) f = period - f;
            } else f = ((f % len) + len) % len;
            return c.start + f;
        }
    }
    return -1;
}
static QImage composeRasterScaled(Document &doc, const Node &node, double scale, QPoint &offOut) {
    QRect b = rasterBounds(node);
    offOut = b.topLeft();
    if (node.maskEnabled && !node.maskTiles.isEmpty()) {
        QImage full = composeRaster(doc, node);
        return full.scaled(qMax(1, int(full.width() * scale)),
                           qMax(1, int(full.height() * scale)),
                           Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    int w = qMax(1, int(b.width() * scale));
    int h = qMax(1, int(b.height() * scale));
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    auto drawScaled = [&](const QImage &src, QRectF dst) {
        if (!src.isNull()) p.drawImage(dst, src);
    };
    if (hasSourceBase(node)) {
        QImage src = sourceImage(doc, node);
        if (!src.isNull())
            drawScaled(src, QRectF(-b.x() * scale, -b.y() * scale,
                                   src.width() * scale, src.height() * scale));
        else
            p.fillRect(QRectF(-b.x() * scale, -b.y() * scale,
                              node.contentW * scale, node.contentH * scale),
                       QColor(255, 0, 255, 90));
    }
    auto drawMap = [&](const QMap<QString, QString> &m) {
        for (auto it = m.begin(); it != m.end(); ++it) {
            QStringList parts = it.key().split(',');
            if (parts.size() != 2) continue;
            drawScaled(doc.tiles.get(it.value()),
                       QRectF((parts[0].toInt() * TILE - b.x()) * scale,
                              (parts[1].toInt() * TILE - b.y()) * scale,
                              TILE * scale, TILE * scale));
        }
    };
    if (!hasSourceBase(node)) drawMap(node.tiles);
    for (auto &i : node.islands) {
        if (i.alphaContour && i.contour.size() >= 3) {
            p.save();
            QPolygonF poly;
            for (auto &pt : i.contour)
                poly.append(QPointF((i.x - b.x() + pt.x()) * scale,
                                    (i.y - b.y() + pt.y()) * scale));
            QPainterPath path;
            path.addPolygon(poly);
            path.closeSubpath();
            p.setClipPath(path);
            drawScaled(doc.tiles.get(i.hash),
                       QRectF((i.x - b.x()) * scale, (i.y - b.y()) * scale,
                              i.w * scale, i.h * scale));
            p.restore();
        } else {
            drawScaled(doc.tiles.get(i.hash),
                       QRectF((i.x - b.x()) * scale, (i.y - b.y()) * scale,
                              i.w * scale, i.h * scale));
        }
    }
    drawMap(node.deltaTiles);
    p.end();
    return img;
}

QImage applyClipAlpha(QImage layer, const DrawItem &item) {
    if (item.clip.isNull() || layer.isNull()) return layer;
    layer = layer.convertToFormat(QImage::Format_RGBA8888);
    bool ok = false;
    QTransform toClip = item.xf * item.clipXf.inverted(&ok); // left applied first
    if (!ok) return layer;
    const QImage &clip = item.clip;
    for (int y = 0; y < layer.height(); y++) {
        uchar *px = layer.scanLine(y);
        for (int x = 0; x < layer.width(); x++) {
            if (!px[x * 4 + 3]) continue;
            QPointF cp = toClip.map(QPointF(x + 0.5, y + 0.5));
            double fx = cp.x() - 0.5, fy = cp.y() - 0.5;
            int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
            double tx = fx - x0, ty = fy - y0;
            auto sample = [&](int sx, int sy) {
                if (sx < 0 || sy < 0 || sx >= clip.width() || sy >= clip.height())
                    return 0.0;
                return clip.constScanLine(sy)[sx * 4 + 3] / 255.0;
            };
            double a = sample(x0, y0) * (1 - tx) * (1 - ty) +
                       sample(x0 + 1, y0) * tx * (1 - ty) +
                       sample(x0, y0 + 1) * (1 - tx) * ty +
                       sample(x0 + 1, y0 + 1) * tx * ty;
            px[x * 4 + 3] = uchar(px[x * 4 + 3] * a);
        }
    }
    return layer;
}
// inherit alpha: alpha of items[begin,end) rendered in symbol-local space
static void attachInheritClip(const Symbol &sym, const QTransform &base, double rs,
                              QVector<DrawItem> &items, int begin, int end,
                              int firstNew) {
    if (firstNew >= items.size()) return;
    double clipScale = qMin(rs, 4096.0 / qMax(1, qMax(sym.w, sym.h)));
    int w = qMax(1, int(std::ceil(sym.w * clipScale)));
    int h = qMax(1, int(std::ceil(sym.h * clipScale)));
    QImage clip(w, h, QImage::Format_RGBA8888);
    clip.fill(Qt::transparent);
    bool ok = false;
    QTransform invBase = base.inverted(&ok);
    if (ok && end > begin) {
        QPainter p(&clip);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        for (int i = begin; i < end; i++) {
            const DrawItem &below = items[i];
            if (below.dataOnly) continue; // semantic areas don't clip
            QImage layer = applyClipAlpha(applyFiltersCpu(below.img, below.filters),
                                          below);
            p.save();
            p.setOpacity(below.opacity);
            p.setTransform(below.xf * invBase *
                           QTransform::fromScale(clipScale, clipScale));
            p.drawImage(0, 0, layer);
            p.restore();
        }
        p.end();
    }
    QTransform clipXf = QTransform::fromScale(1.0 / clipScale, 1.0 / clipScale) * base;
    for (int i = firstNew; i < items.size(); i++) {
        items[i].clip = clip;
        items[i].clipXf = clipXf;
    }
}

// one lazy tile of a plain raster node; empty image + missing filled when a
// component tile/source is not decoded yet
static QImage lazyTileImage(Document &doc, const Node &node, int tx, int ty,
                            const QTransform &xf, const LazyOptions &lazy) {
    QString key = QString("%1,%2").arg(tx).arg(ty);
    QString baseHash = node.tiles.value(key);
    QString deltaHash = node.deltaTiles.value(key);
    QString maskHash = node.maskTiles.value(key);
    bool srcBase = hasSourceBase(node);
    QString ckey = node.id + "|" + key + "|" + baseHash + "|" + deltaHash + "|" +
                   maskHash + (node.maskEnabled ? (node.maskInvert ? "|mi" : "|m") : "") +
                   (srcBase ? "|" + sourceCacheKey(node) : "");
    auto cit = doc.composedTileCache.find(ckey);
    if (cit != doc.composedTileCache.end()) return cit.value();
    QPointF center = xf.map(QPointF(tx * TILE + TILE / 2, ty * TILE + TILE / 2));
    auto missTile = [&](const QString &hash) {
        if (lazy.missing && !hash.isEmpty())
            lazy.missing->append({hash, {}, node.id, center});
    };
    if (!srcBase && deltaHash.isEmpty() && !node.maskEnabled) {
        QImage t = doc.tiles.peek(baseHash);
        if (t.isNull()) { missTile(baseHash); return {}; }
        return t; // no copy: texture cache key stays stable
    }
    QImage img(TILE, TILE, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);
    QPainter p(&img);
    if (srcBase) {
        QImage src = doc.sourceCache.value(sourceCacheKey(node));
        if (src.isNull()) {
            if (sourceMissing(doc, node)) {
                p.fillRect(QRect(0, 0, TILE, TILE), QColor(255, 0, 255, 90));
            } else {
                if (lazy.missing)
                    lazy.missing->append({{}, sourceCacheKey(node), node.id, center});
                return {};
            }
        } else {
            p.drawImage(0, 0, src, tx * TILE, ty * TILE, TILE, TILE);
        }
    } else if (!baseHash.isEmpty()) {
        QImage t = doc.tiles.peek(baseHash);
        if (t.isNull()) { missTile(baseHash); return {}; }
        p.drawImage(0, 0, t);
    }
    if (!deltaHash.isEmpty()) {
        QImage t = doc.tiles.peek(deltaHash);
        if (t.isNull()) { missTile(deltaHash); return {}; }
        p.drawImage(0, 0, t);
    }
    p.end();
    if (node.maskEnabled && !maskHash.isEmpty()) {
        QImage m = doc.tiles.peek(maskHash);
        if (m.isNull()) { missTile(maskHash); return {}; }
        for (int y = 0; y < TILE; y++) {
            uchar *px = img.scanLine(y);
            const uchar *mx = m.constScanLine(qMin(y, m.height() - 1));
            for (int x = 0; x < TILE; x++) {
                int v = mx[qMin(x, m.width() - 1) * 4];
                if (node.maskInvert) v = 255 - v;
                px[x * 4 + 3] = uchar(px[x * 4 + 3] * v / 255);
            }
        }
    }
    if (!doc.composedTileCache.contains(ckey))
        doc.composedTileOrder.append(ckey);
    doc.composedTileCache[ckey] = img;
    while (doc.composedTileCache.size() > 640 && !doc.composedTileOrder.isEmpty()) {
        doc.composedTileCache.remove(doc.composedTileOrder.first());
        doc.composedTileOrder.removeFirst();
    }
    return img;
}
static bool lazyRasterItems(Document &doc, const Node &node, const QTransform &xf,
                            double op, bool dataOnly, const LazyOptions &lazy,
                            QVector<DrawItem> &items) {
    if (!node.islands.isEmpty() && node.maskEnabled && !node.maskTiles.isEmpty())
        return false; // mask over islands: eager compose (rare)
    // tile coords present in any map, plus source grid
    QSet<QPair<int, int>> coords;
    auto addMap = [&](const QMap<QString, QString> &m) {
        for (auto it = m.begin(); it != m.end(); ++it) {
            auto parts = it.key().split(',');
            if (parts.size() == 2) coords.insert({parts[0].toInt(), parts[1].toInt()});
        }
    };
    addMap(node.tiles); addMap(node.deltaTiles);
    if (hasSourceBase(node))
        for (int ty = 0; ty * TILE < qMax(1, node.contentH); ty++)
            for (int tx = 0; tx * TILE < qMax(1, node.contentW); tx++)
                coords.insert({tx, ty});
    QVector<QPair<int, int>> sorted(coords.begin(), coords.end());
    std::sort(sorted.begin(), sorted.end(),
              [](const QPair<int, int> &a, const QPair<int, int> &b) {
                  return a.second != b.second ? a.second < b.second : a.first < b.first;
              });
    for (auto [tx, ty] : sorted) {
        QTransform txf = QTransform::fromTranslate(tx * TILE, ty * TILE) * xf;
        if (!lazy.viewport.isEmpty() &&
            !txf.mapRect(QRectF(0, 0, TILE, TILE)).intersects(lazy.viewport))
            continue; // off-screen: not decoded, not missing
        QImage img = lazyTileImage(doc, node, tx, ty, xf, lazy);
        if (img.isNull()) continue; // streaming; preview underlay covers
        DrawItem it;
        it.img = img; it.xf = txf; it.blend = node.blend; it.opacity = op;
        it.name = node.name; it.dataOnly = dataOnly;
        items.append(it);
    }
    for (auto &isl : node.islands) {
        QTransform ixf = QTransform::fromTranslate(isl.x, isl.y) * xf;
        if (!lazy.viewport.isEmpty() &&
            !ixf.mapRect(QRectF(0, 0, isl.w, isl.h)).intersects(lazy.viewport))
            continue;
        QImage t = doc.tiles.peek(isl.hash);
        if (t.isNull()) {
            if (lazy.missing)
                lazy.missing->append({isl.hash, {}, node.id,
                                      ixf.map(QPointF(isl.w / 2, isl.h / 2))});
            continue;
        }
        QImage img = t;
        if (isl.alphaContour && isl.contour.size() >= 3) {
            img = QImage(qMax(1, isl.w), qMax(1, isl.h), QImage::Format_RGBA8888);
            img.fill(Qt::transparent);
            QPainter p(&img);
            QPainterPath path;
            path.addPolygon(QPolygonF(isl.contour));
            path.closeSubpath();
            p.setClipPath(path);
            p.drawImage(QRect(0, 0, isl.w, isl.h), t);
            p.end();
        }
        DrawItem it;
        it.img = img; it.xf = ixf; it.blend = node.blend; it.opacity = op;
        it.name = node.name; it.dataOnly = dataOnly;
        items.append(it);
    }
    return true;
}

void collectItems(Document &doc, const Symbol &sym, const QTransform &base, double opacity,
                  const QMap<QString, QString> &choices, int frame, int depth,
                  QVector<DrawItem> &items, QVector<PlacedMarker> *markers, double imgScale,
                  const LazyOptions *lazy) {
    if (depth > MAX_DEPTH) return;
    double rs = imgScale > 0 ? imgScale : 1.0; // rasterize scale for text/shape/persp
    int scopeStart = items.size(); // inherit alpha clips to below in this list only
    for (auto &node : sym.nodes) {
        if (!node.visible || node.exportMode == "omit") continue;
        if (node.frame >= 0 && frame >= 0 && node.frame != frame) continue;
        if (!node.variantGroup.isEmpty()) {
            QString chosen = choices.value(node.variantGroup, variantDefault(sym, node.variantGroup));
            if (!chosen.isEmpty() && chosen != node.variantOption) continue;
        }
        QTransform xf = node.transform() * base; // Qt: left applied first
        double op = opacity * node.opacity;
        bool dataOnly = node.exportMode == "data";
        bool hasMask = node.maskEnabled && !node.maskTiles.isEmpty();
        int firstNew = items.size();
        if (node.hasPersp && node.perspCorners.size() == 4 &&
            node.type != "marker" && node.type != "stamp") {
            // render node flat in local bounds, warp quad (projective xf;
            // GPU divides by w, QPainter CPU warp matches)
            QRectF bounds = nodeLocalBounds(doc, node);
            Node copy = node;
            clearPerspective(copy);
            copy.inheritAlpha = false; // clip attaches to the warped item below
            copy.filters.clear(); copy.opacity = 1; copy.blend = "normal";
            copy.exportMode = "inherit"; copy.visible = true;
            copy.variantGroup.clear(); copy.variantOption.clear(); copy.frame = -1;
            copy.x = -bounds.x(); copy.y = -bounds.y();
            copy.scaleX = copy.scaleY = 1; copy.rotation = 0;
            copy.flipX = copy.flipY = false;
            Symbol tmp;
            tmp.w = qMax(1, int(std::ceil(bounds.width())));
            tmp.h = qMax(1, int(std::ceil(bounds.height())));
            tmp.variantGroups = sym.variantGroups;
            tmp.nodes = {copy};
            DrawItem it;
            it.img = renderSymbolCpu(doc, tmp, rs, choices, frame);
            it.xf = QTransform::fromScale(1.0 / rs, 1.0 / rs) *
                    QTransform::fromTranslate(bounds.x(), bounds.y()) *
                    perspTransform(bounds, node.perspCorners) * xf;
            it.filters = node.filters;
            it.blend = node.blend; it.opacity = op; it.name = node.name;
            it.dataOnly = dataOnly;
            items.append(it);
            if (markers && node.type == "group") {
                Symbol mtmp; mtmp.w = sym.w; mtmp.h = sym.h; mtmp.nodes = node.children;
                mtmp.variantGroups = sym.variantGroups;
                QVector<DrawItem> sink;
                collectItems(doc, mtmp, xf, op, choices, frame, depth + 1, sink, markers, imgScale);
            }
        } else if (node.type == "text" || node.type == "shape" ||
                   node.type == "model" || node.type == "primitive" ||
                   node.type == "fill") {
            DrawItem it;
            QPointF off;
            it.img = node.type == "text" ? renderTextImage(doc, node, rs, &off)
                     : node.type == "model" ? renderModelImage(doc, node, rs, &off)
                     : node.type == "primitive"
                         ? renderPrimitiveImage(doc, node, rs, &off)
                     : node.type == "fill" ? renderFillImage(node, rs, &off)
                                            : renderShapeImage(doc, node, rs, &off);
            if (hasMask)
                it.img = applyNodeMask(doc, node, it.img,
                                       QRectF(off, QSizeF(it.img.width() / rs,
                                                          it.img.height() / rs)));
            it.xf = QTransform::fromScale(1.0 / rs, 1.0 / rs) *
                    QTransform::fromTranslate(off.x(), off.y()) * xf;
            it.filters = node.filters;
            it.blend = node.blend; it.opacity = op; it.name = node.name;
            it.dataOnly = dataOnly;
            items.append(it);
        } else if (node.type == "raster" && lazy && node.filters.isEmpty() &&
                   lazyRasterItems(doc, node, xf, op, dataOnly, *lazy, items)) {
            // streamed per-tile items appended (missing reported via lazy)
        } else if (node.type == "raster") {
            DrawItem it;
            QPoint off;
            if (imgScale < 1.0) {
                it.img = composeRasterScaled(doc, node, imgScale, off);
                it.xf = QTransform::fromScale(1.0 / imgScale, 1.0 / imgScale) *
                        QTransform::fromTranslate(off.x(), off.y()) * xf;
            } else {
                it.img = composeRaster(doc, node);
                off = rasterOffset(node);
                it.xf = QTransform::fromTranslate(off.x(), off.y()) * xf;
            }
            it.filters = node.filters;
            it.blend = node.blend; it.opacity = op; it.name = node.name;
            it.dataOnly = dataOnly;
            items.append(it);
        } else if (node.type == "group") {
            if (!node.filters.isEmpty() || node.blend != "normal" || dataOnly ||
                node.inheritAlpha || hasMask) {
                Symbol tmp; tmp.w = sym.w; tmp.h = sym.h; tmp.nodes = node.children;
                tmp.variantGroups = sym.variantGroups;
                DrawItem it;
                it.img = applyNodeMask(doc, node,
                                       renderSymbolCpu(doc, tmp, 1.0, choices, frame),
                                       QRectF(0, 0, sym.w, sym.h));
                it.xf = xf; it.filters = node.filters; it.blend = node.blend;
                it.opacity = op; it.name = node.name; it.dataOnly = dataOnly;
                items.append(it);
            } else {
                Symbol tmp; tmp.w = sym.w; tmp.h = sym.h; tmp.nodes = node.children;
                tmp.variantGroups = sym.variantGroups;
                collectItems(doc, tmp, xf, op, choices, frame, depth + 1, items, markers, imgScale, lazy);
            }
        } else if (node.type == "instance") {
            const Symbol *target = doc.symbol(node.symbolId);
            if (!target) continue;
            int f = node.clipName.isEmpty() ? frame : clipFrameAbs(*target, node);
            if (!node.filters.isEmpty() || node.blend != "normal" || dataOnly ||
                node.inheritAlpha || hasMask) {
                DrawItem it;
                it.img = applyNodeMask(doc, node,
                                       renderSymbolCpu(doc, *target, 1.0,
                                                       node.variantChoices, f),
                                       QRectF(0, 0, target->w, target->h));
                it.xf = xf; it.filters = node.filters; it.blend = node.blend;
                it.opacity = op; it.name = node.name; it.dataOnly = dataOnly;
                items.append(it);
            } else {
                collectItems(doc, *target, xf, op, node.variantChoices, f, depth + 1, items, markers, imgScale, lazy);
            }
        } else if (node.type == "stamp" &&
                   (node.inheritAlpha || hasMask || !node.filters.isEmpty() ||
                    node.blend != "normal" || dataOnly)) {
            Node copy = node;
            copy.inheritAlpha = false; copy.maskEnabled = false;
            copy.filters.clear(); copy.opacity = 1; copy.blend = "normal";
            copy.exportMode = "inherit"; copy.x = copy.y = 0;
            copy.scaleX = copy.scaleY = 1; copy.rotation = 0;
            copy.flipX = copy.flipY = false; copy.frame = -1;
            copy.variantGroup.clear(); copy.variantOption.clear();
            Symbol tmp; tmp.w = sym.w; tmp.h = sym.h; tmp.nodes = {copy};
            tmp.variantGroups = sym.variantGroups;
            DrawItem it;
            it.img = applyNodeMask(doc, node,
                                   renderSymbolCpu(doc, tmp, 1.0, choices, frame),
                                   QRectF(0, 0, sym.w, sym.h));
            it.xf = xf; it.filters = node.filters; it.blend = node.blend;
            it.opacity = op; it.name = node.name; it.dataOnly = dataOnly;
            items.append(it);
        } else if (node.type == "stamp") {
            QHash<QString, QImage> cache;
            for (auto &pl : node.placements) {
                QString sid = pl.symbolId.isEmpty() ? node.symbolId : pl.symbolId;
                const Symbol *target = doc.symbol(sid);
                if (!target) continue;
                QMap<QString, QString> ch = node.variantChoices;
                if (pl.variant.contains('=')) {
                    auto parts = pl.variant.split('=');
                    ch[parts[0]] = parts[1];
                }
                QString ckey = sid + "|" + pl.variant;
                if (!cache.contains(ckey)) cache[ckey] = renderSymbolCpu(doc, *target, 1.0, ch, frame);
                QTransform px;
                px.translate(pl.useCell ? pl.cellX * node.gridW : pl.x,
                             pl.useCell ? pl.cellY * node.gridH : pl.y);
                px.rotate(pl.rotation);
                px.scale(pl.scaleX * (pl.flipX ? -1 : 1), pl.scaleY * (pl.flipY ? -1 : 1));
                DrawItem it;
                it.img = cache[ckey];
                it.xf = px * xf;
                it.filters = node.filters; it.blend = node.blend;
                it.opacity = op; it.name = node.name; it.dataOnly = dataOnly;
                items.append(it);
            }
        } else if (node.type == "marker" && markers) {
            for (auto &m : node.markers) markers->append({m, xf, node.name});
        }
        if (node.inheritAlpha)
            attachInheritClip(sym, base, rs, items, scopeStart, firstNew, firstNew);
    }
}
QImage renderSymbolCpu(Document &doc, const Symbol &sym, double scale,
                       const QMap<QString, QString> &choices, int frame) {
    int w = qMax(1, int(sym.w * scale)), h = qMax(1, int(sym.h * scale));
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);
    QVector<DrawItem> items;
    collectItems(doc, sym, QTransform::fromScale(scale, scale), 1.0, choices, frame, 0, items, nullptr, scale);
    QPainter p(&img);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    for (auto &it : items) {
        if (it.dataOnly) continue; // semantic areas: data, not pixels
        QImage layer = applyClipAlpha(applyFiltersCpu(it.img, it.filters), it);
        p.save();
        p.setOpacity(it.opacity);
        p.setCompositionMode(blendMode(it.blend));
        p.setTransform(it.xf);
        p.drawImage(0, 0, layer);
        p.restore();
    }
    p.end();
    return img;
}
QImage renderNodeCpu(Document &doc, const Symbol &parent, const Node &node, QSize canvas) {
    Symbol tmp; tmp.w = canvas.width(); tmp.h = canvas.height();
    tmp.variantGroups = parent.variantGroups;
    Node copy = node;
    copy.exportMode = "inherit";
    tmp.nodes = {copy};
    return renderSymbolCpu(doc, tmp);
}
QPointF documentOrigin(Document &doc) {
    const Symbol *root = doc.root();
    if (!root) return {0, 0};
    QVector<DrawItem> items; QVector<PlacedMarker> markers;
    collectItems(doc, *root, QTransform(), 1.0, {}, -1, 0, items, &markers);
    for (auto &pm : markers)
        if (pm.marker.name == "origin") return pm.xf.map(QPointF(pm.marker.x, pm.marker.y));
    return {0, 0};
}

// ---- .ppaint format: append-only records, manifest last ----
// [magic "PPAINT1\n"] records: type[4] u32le len payload u32le crc32(payload)
// TILE payload: hash[64 ascii] u16le w u16le h zstd(raw RGBA)
// MANI payload: JSON manifest   PREV payload: PNG preview
static quint32 crc32(const uchar *data, qsizetype len) {
    static quint32 table[256];
    static bool init = false;
    if (!init) {
        for (quint32 i = 0; i < 256; i++) {
            quint32 c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    quint32 c = 0xFFFFFFFFu;
    for (qsizetype i = 0; i < len; i++) c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}
static const char *MAGIC = "PPAINT1\n";
static bool writeRecord(QFile &f, const char *type, const QByteArray &payload, qint64 *written) {
    QByteArray head;
    head.append(type, 4);
    quint32 len = payload.size();
    char buf[4];
    qToLittleEndian(len, buf); head.append(buf, 4);
    quint32 crc = crc32((const uchar *)payload.constData(), payload.size());
    char cbuf[4];
    qToLittleEndian(crc, cbuf);
    if (f.write(head) != head.size() || f.write(payload) != payload.size() ||
        f.write(cbuf, 4) != 4)
        return false;
    if (written) *written += head.size() + payload.size() + 4;
    return true;
}
static QByteArray encodeWebPTile(const QImage &imgIn, int quality, bool lossless) {
    QImage img = imgIn.convertToFormat(QImage::Format_RGBA8888);
    auto enc = (WebPEncodeFn)webpSym(lossless ? "WebPEncodeLosslessRGBA" : "WebPEncodeRGBA");
    auto fre = (WebPFreeFn)webpSym("WebPFree");
    if (!enc) return {};
    uint8_t *out = nullptr;
    size_t n = enc(img.constBits(), img.width(), img.height(), img.bytesPerLine(),
                   float(quality), &out);
    if (!n || !out) return {};
    QByteArray bytes((const char *)out, int(n));
    if (fre) fre(out);
    return bytes;
}
template <typename F>
static void parallelFor(int n, F fn) {
    if (n <= 0) return;
    unsigned threads = std::thread::hardware_concurrency();
    threads = qBound(1u, threads ? threads : 4u, 8u);
    if (n < 4 || threads == 1) { for (int i = 0; i < n; i++) fn(i); return; }
    std::atomic<int> next{0};
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; t++)
        pool.emplace_back([&]() {
            for (int i = next.fetch_add(1); i < n; i = next.fetch_add(1)) fn(i);
        });
    for (auto &th : pool) th.join();
}
// Idempotent quantised storage: pixels land on a fixed grid, so re-saving
// (even re-encoding) is a fixed point — no generation loss, ever.
static QImage quantizeGrid(const QImage &in, int lr, int lg, int lb) {
    QImage img = in.convertToFormat(QImage::Format_RGBA8888);
    auto q = [](int v, int levels) {
        int idx = (v * (levels - 1) + 127) / 255;
        return (idx * 255 + (levels - 1) / 2) / (levels - 1);
    };
    for (int y = 0; y < img.height(); y++) {
        uchar *row = img.scanLine(y);
        for (int x = 0; x < img.width(); x++) {
            uchar *px = row + x * 4;
            px[0] = uchar(q(px[0], lr));
            px[1] = uchar(q(px[1], lg));
            px[2] = uchar(q(px[2], lb));
        }
    }
    return img;
}
static QImage chromaHalf(const QImage &in) {
    // per 2x2 block: keep per-pixel luma, one shared chroma offset.
    // Iterate to a fixed point so re-applying changes nothing.
    QImage img = in.convertToFormat(QImage::Format_RGBA8888);
    for (int iter = 0; iter < 4; iter++) {
        QImage out = img;
        for (int by = 0; by < img.height(); by += 2)
            for (int bx = 0; bx < img.width(); bx += 2) {
                double meanR = 0, meanG = 0, meanB = 0, meanY = 0;
                int cnt = 0;
                for (int dy = 0; dy < 2 && by + dy < img.height(); dy++)
                    for (int dx = 0; dx < 2 && bx + dx < img.width(); dx++) {
                        const uchar *px = img.constScanLine(by + dy) + (bx + dx) * 4;
                        meanR += px[0]; meanG += px[1]; meanB += px[2];
                        meanY += 0.299 * px[0] + 0.587 * px[1] + 0.114 * px[2];
                        cnt++;
                    }
                meanR /= cnt; meanG /= cnt; meanB /= cnt; meanY /= cnt;
                for (int dy = 0; dy < 2 && by + dy < img.height(); dy++)
                    for (int dx = 0; dx < 2 && bx + dx < img.width(); dx++) {
                        const uchar *px = img.constScanLine(by + dy) + (bx + dx) * 4;
                        uchar *op = out.scanLine(by + dy) + (bx + dx) * 4;
                        double yv = 0.299 * px[0] + 0.587 * px[1] + 0.114 * px[2];
                        op[0] = uchar(qBound(0.0, yv + (meanR - meanY), 255.0) + 0.5);
                        op[1] = uchar(qBound(0.0, yv + (meanG - meanY), 255.0) + 0.5);
                        op[2] = uchar(qBound(0.0, yv + (meanB - meanY), 255.0) + 0.5);
                        op[3] = px[3];
                    }
            }
        if (out == img) return out;
        img = out;
    }
    return img;
}
static bool isQuantStorage(const QString &q) {
    return q == "quant565" || q == "quant555" || q == "quant444" || q == "chroma2";
}
// Lossy storage: encode+decode once, tile identity becomes decoded pixels.
// Settled tiles (already stored at that quality) are never re-encoded.
static bool convertLossyTiles(Document &doc, QString *err) {
    struct Ref { Node *node; QString key, hash, quality; bool delta = false; int island = -1; };
    QVector<Ref> refs;
    QMap<QString, QPair<QString, QImage>> jobs; // hash@quality -> (quality, image)
    for (auto &sym : doc.symbols) {
        std::function<void(QVector<Node> &)> walk = [&](QVector<Node> &nodes) {
            for (auto &n : nodes) {
                if (n.type == "raster") {
                    QString q = effectiveStorage(doc, n);
                    if (q == "photo95" || q == "photo90" || isQuantStorage(q)) {
                        for (int pass = 0; pass < 2; pass++) {
                            auto &map = pass ? n.deltaTiles : n.tiles;
                            for (auto it = map.begin(); it != map.end(); ++it) {
                                if (doc.tiles.settledLossy.contains(it.value() + "@" + q)) continue;
                                refs.append({&n, it.key(), it.value(), q, pass == 1});
                                QString jk = it.value() + "@" + q;
                                if (!jobs.contains(jk)) jobs[jk] = {q, doc.tiles.get(it.value())};
                            }
                        }
                        for (int i = 0; i < n.islands.size(); i++) {
                            QString h = n.islands[i].hash;
                            if (doc.tiles.settledLossy.contains(h + "@" + q)) continue;
                            refs.append({&n, {}, h, q, false, i});
                            QString jk = h + "@" + q;
                            if (!jobs.contains(jk)) jobs[jk] = {q, doc.tiles.get(h)};
                        }
                    }
                }
                walk(n.children);
            }
        };
        walk(sym.nodes);
    }
    if (refs.isEmpty()) return true;
    QStringList keys = jobs.keys();
    QVector<QString> newHash(keys.size());
    QVector<QImage> decoded(keys.size());
    parallelFor(keys.size(), [&](int i) {
        auto &job = jobs[keys[i]];
        if (job.second.isNull()) return;
        if (isQuantStorage(job.first)) {
            decoded[i] = job.first == "quant565" ? quantizeGrid(job.second, 32, 64, 32)
                         : job.first == "quant555" ? quantizeGrid(job.second, 32, 32, 32)
                         : job.first == "quant444" ? quantizeGrid(job.second, 16, 16, 16)
                                                   : chromaHalf(job.second);
            QByteArray head = QString("%1x%2:").arg(decoded[i].width()).arg(decoded[i].height()).toLatin1();
            newHash[i] = sha256Hex(head + tileRaw(decoded[i]));
            return;
        }
        QByteArray bytes = encodeWebPTile(job.second, job.first == "photo95" ? 95 : 90, false);
        if (bytes.isEmpty()) return;
        decoded[i] = decodeImageBytes(bytes);
        if (!decoded[i].isNull()) {
            QByteArray head = QString("%1x%2:").arg(decoded[i].width()).arg(decoded[i].height()).toLatin1();
            newHash[i] = sha256Hex(head + tileRaw(decoded[i]));
        }
    });
    QMap<QString, QString> remap;
    for (int i = 0; i < keys.size(); i++) {
        if (newHash[i].isEmpty()) {
            if (err) *err = "storage conversion failed (libwebp unavailable?)";
            return false;
        }
        remap[keys[i]] = newHash[i];
        doc.tiles.cache[newHash[i]] = decoded[i];
        doc.tiles.settledLossy.insert(newHash[i] + "@" + jobs[keys[i]].first);
    }
    for (auto &r : refs) {
        QString nh = remap[r.hash + "@" + r.quality];
        if (r.island >= 0) r.node->islands[r.island].hash = nh;
        else (r.delta ? r.node->deltaTiles : r.node->tiles)[r.key] = nh;
    }
    return true;
}
struct TileJob {
    QString hash, quality; // lossless|photo95|photo90
    QImage img;
    QString oldPath;
    qint64 oldOffset = -1, oldLen = 0;
};
static QByteArray tilePayloadFor(const TileJob &job, int effort) {
    QByteArray verbatim;
    if (job.oldOffset >= 0) {
        QFile f(job.oldPath);
        if (f.open(QIODevice::ReadOnly) && f.seek(job.oldOffset))
            verbatim = f.read(job.oldLen);
        if (verbatim.size() != job.oldLen) verbatim.clear();
    }
    // Unedited tiles keep their exact stored bytes. Lossy always (re-encode
    // would generation-loss); lossless unless compacting. Compact only
    // re-encodes zstd tiles (stronger zstd / WebP try, keep smaller):
    // WebP tiles re-encode to identical bytes with the simple API, and
    // measured compact gain on them was zero at ~40 s VM cost.
    if (!verbatim.isEmpty() && (job.quality != "lossless" || effort == 0 ||
                                (verbatim.size() > 68 && uchar(verbatim[68]) != 1)))
        return verbatim;
    if (job.img.isNull()) return verbatim;
    // flat-colour cell: 4-byte record, exact
    {
        const uchar *px = job.img.constBits();
        bool flat = true;
        for (int i = 4; i < job.img.width() * job.img.height() * 4; i += 4)
            if (memcmp(px + i, px, 4) != 0) { flat = false; break; }
        if (flat) {
            QByteArray payload;
            payload.append(job.hash.toLatin1());
            char buf[2];
            qToLittleEndian<quint16>(job.img.width(), buf); payload.append(buf, 2);
            qToLittleEndian<quint16>(job.img.height(), buf); payload.append(buf, 2);
            payload.append(char(6));
            payload.append((const char *)px, 4);
            if (!verbatim.isEmpty() && verbatim.size() <= payload.size()) return verbatim;
            return payload;
        }
    }
    QByteArray best;
    auto wrap = [&](uchar codec, const QByteArray &comp) {
        QByteArray payload;
        payload.append(job.hash.toLatin1());
        char buf[2];
        qToLittleEndian<quint16>(job.img.width(), buf); payload.append(buf, 2);
        qToLittleEndian<quint16>(job.img.height(), buf); payload.append(buf, 2);
        payload.append(char(codec));
        payload.append(comp);
        return payload;
    };
    // constant alpha: encode RGB opaque, alpha as one byte (exact)
    int constAlpha = -1;
    {
        const uchar *px = job.img.constBits();
        int a0 = px[3];
        bool same = true;
        for (int i = 7; i < job.img.width() * job.img.height() * 4; i += 4)
            if (px[i] != a0) { same = false; break; }
        if (same && a0 != 255) constAlpha = a0;
    }
    auto withAlpha = [&](QImage img) {
        if (constAlpha >= 0)
            for (int y = 0; y < img.height(); y++) {
                uchar *row = img.scanLine(y);
                for (int x = 0; x < img.width(); x++) row[x * 4 + 3] = 255;
            }
        return img;
    };
    if (job.quality == "photo95" || job.quality == "photo90") {
        QImage img = withAlpha(job.img.copy());
        // alpha-aware: RGB under ~zero alpha is invisible; quantize it away
        if (constAlpha < 0)
            for (int y = 0; y < img.height(); y++) {
                uchar *row = img.scanLine(y);
                for (int x = 0; x < img.width(); x++) {
                    uchar *px = row + x * 4;
                    if (px[3] < 8) px[0] = px[1] = px[2] = 0;
                    else if (px[3] < 64) {
                        px[0] &= 0xF0; px[1] &= 0xF0; px[2] &= 0xF0;
                    }
                }
            }
        QByteArray webp = encodeWebPTile(img, job.quality == "photo95" ? 95 : 90, false);
        if (!webp.isEmpty()) {
            if (constAlpha >= 0) return wrap(4, QByteArray(1, char(constAlpha)) + webp);
            return wrap(3, webp);
        }
        // no libwebp: fall through to lossless encoding of decoded pixels
    }
    QByteArray raw = tileRaw(job.img);
    int stride = job.img.width() * 4;
    for (int y = 0; y < job.img.height(); y++) {
        uchar *row = (uchar *)raw.data() + y * stride;
        for (int i = stride - 1; i >= 4; i--) row[i] -= row[i - 4];
    }
    QByteArray comp(ZSTD_compressBound(raw.size()), 0);
    size_t n = ZSTD_compress(comp.data(), comp.size(), raw.constData(), raw.size(),
                             effort ? 10 : 5);
    if (!ZSTD_isError(n)) {
        comp.resize(int(n));
        best = wrap(1, comp);
    }
    // WebP lossless wins on photo tiles, loses/slow on flat: only try when
    // zstd ratio is poor.
    if (best.size() > 32768 || constAlpha >= 0) {
        QByteArray webp = encodeWebPTile(withAlpha(job.img.copy()), 100, true);
        QByteArray cand;
        if (!webp.isEmpty())
            cand = constAlpha >= 0 ? wrap(5, QByteArray(1, char(constAlpha)) + webp)
                                   : wrap(2, webp);
        if (!cand.isEmpty() && (best.isEmpty() || cand.size() < best.size()))
            best = cand;
    }
    if (!verbatim.isEmpty() && (best.isEmpty() || verbatim.size() <= best.size()))
        return verbatim;
    return best;
}
static QByteArray makePreview(Document &doc, QImage *imgOut = nullptr) {
    const Symbol *root = doc.root();
    if (!root) return {};
    double scale = qMin(1.0, 512.0 / qMax(1, qMax(root->w, root->h)));
    int w = qMax(1, int(root->w * scale)), h = qMax(1, int(root->h * scale));
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);
    QVector<DrawItem> items;
    collectItems(doc, *root, QTransform::fromScale(scale, scale), 1.0, {}, -1, 0, items, nullptr, scale);
    QPainter p(&img);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    for (auto &it : items) {
        if (it.dataOnly) continue; // semantic areas: data, not pixels
        QImage layer = applyClipAlpha(applyFiltersCpu(it.img, it.filters), it);
        p.save();
        p.setOpacity(it.opacity);
        p.setCompositionMode(blendMode(it.blend));
        p.setTransform(it.xf);
        p.drawImage(0, 0, layer);
        p.restore();
    }
    p.end();
    if (imgOut) *imgOut = img;
    QByteArray webp = encodeWebP(img, 80);
    if (webp.size() > 98304) webp = encodeWebP(img, 50);
    if (webp.size() > 98304) {
        QImage half = img.scaled(img.width() / 2, img.height() / 2,
                                 Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        webp = encodeWebP(half, 60);
    }
    if (!webp.isEmpty()) return QByteArray("W") + webp;
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return QByteArray("P") + bytes;
}
static QByteArray previewPayloadBytes(const QByteArray &payload, char *codec) {
    if (!payload.isEmpty() && (payload[0] == 'W' || payload[0] == 'P')) {
        if (codec) *codec = payload[0];
        return payload.mid(1);
    }
    if (codec) *codec = 'P';
    return payload;
}
static void resolveTempTiles(Document &doc) {
    std::function<void(QVector<Node> &)> walk = [&](QVector<Node> &nodes) {
        for (auto &n : nodes) {
            for (auto *map : {&n.tiles, &n.deltaTiles, &n.maskTiles})
                for (auto it = map->begin(); it != map->end(); ++it)
                    if (it.value().startsWith("tmp:"))
                        it.value() = doc.tiles.put(doc.tiles.get(it.value()));
            walk(n.children);
        }
    };
    for (auto &sym : doc.symbols) walk(sym.nodes);
}
// end of last complete record; a torn tail (crash mid-append) sits past it
// and must be truncated before appending, or the scanner desyncs and the
// new manifest is never found (silent loss of every later save)
static qint64 packValidEnd(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.read(8) != QByteArray(MAGIC, 8)) return -1;
    qint64 size = f.size(), valid = 8;
    while (valid + 8 <= size) {
        if (!f.seek(valid + 4)) break;
        QByteArray lenBytes = f.read(4);
        if (lenBytes.size() < 4) break;
        quint32 len = qFromLittleEndian<quint32>((const uchar *)lenBytes.constData());
        if (valid + 8 + len + 4 > size) break;
        valid += 8 + len + 4;
    }
    return valid;
}
int verifyRecords(Document &doc, QString *err, bool crc) {
    int bad = 0;
    auto check = [&](const QSet<QString> &hashes, const QHash<QString, QPair<qint64, qint64>> &offsets,
                     const QString &filePath, const std::function<bool(const QString &)> &cached) {
        QFile f(filePath);
        bool open = !filePath.isEmpty() && f.open(QIODevice::ReadOnly);
        for (auto &hash : hashes) {
            if (cached(hash)) continue;
            auto off = offsets.find(hash);
            if (off == offsets.end()) { bad++; continue; }
            if (!crc) continue; // presence only (inspect stays light)
            if (!open || !f.seek(off->first)) { bad++; continue; }
            QByteArray payload = f.read(off->second + 4);
            if (payload.size() < off->second + 4) { bad++; continue; }
            quint32 stored = qFromLittleEndian<quint32>(
                (const uchar *)payload.constData() + off->second);
            if (crc32((const uchar *)payload.constData(), off->second) != stored) bad++;
        }
    };
    check(doc.referencedTiles(), doc.tiles.fileOffsets, doc.tiles.filePath,
          [&](const QString &h) { return doc.tiles.cache.contains(h); });
    check(doc.referencedBlobs(), doc.blobs.fileOffsets, doc.blobs.filePath,
          [&](const QString &h) { return doc.blobs.cache.contains(h); });
    if (bad && err)
        *err = QString("%1 tile/blob record(s) missing or corrupt — "
                       "refusing to render holes; undo past a compact/crunch "
                       "or a damaged file can cause this").arg(bad);
    return bad;
}
bool saveDocument(Document &doc, const QString &path, bool forceFull, QString *err,
                  qint64 *bytesWritten, int effort) {
    if (bytesWritten) *bytesWritten = 0;
    resolveTempTiles(doc);
    // preflight: referenced records must exist somewhere (cache or file).
    // Undo past a compact/crunch can resurrect references the file no
    // longer holds; fail loudly instead of writing a manifest over holes.
    {
        int missing = 0;
        for (auto &h : doc.referencedTiles())
            if (!doc.tiles.cache.contains(h) && !doc.tiles.fileOffsets.contains(h))
                missing++;
        for (auto &h : doc.referencedBlobs())
            if (!doc.blobs.has(h)) missing++;
        if (missing) {
            if (err) *err = QString("%1 tile/blob record(s) missing (undo past "
                                    "compact/crunch?) — save refused, document "
                                    "unchanged on disk").arg(missing);
            return false;
        }
    }
    if (!convertLossyTiles(doc, err)) return false;
    QSet<QString> referenced = doc.referencedTiles();
    bool append = !forceFull && doc.filePath == path && QFile::exists(path) &&
                  (!doc.tiles.inFile.isEmpty() || !doc.blobs.inFile.isEmpty());
    // tile -> storage quality (lossless dominates a shared tile)
    QMap<QString, QString> quality;
    for (auto &sym : doc.symbols) {
        std::function<void(const QVector<Node> &)> walk = [&](const QVector<Node> &nodes) {
            for (auto &n : nodes) {
                QString q = n.type == "raster" ? effectiveStorage(doc, n) : QString("lossless");
                for (auto &h : n.tiles)
                    if (!quality.contains(h) || q == "lossless") quality[h] = q;
                for (auto &h : n.deltaTiles)
                    if (!quality.contains(h) || q == "lossless") quality[h] = q;
                for (auto &i : n.islands)
                    if (!quality.contains(i.hash) || q == "lossless") quality[i.hash] = q;
                for (auto &h : n.maskTiles) quality[h] = "lossless";
                walk(n.children);
            }
        };
        walk(sym.nodes);
    }
    QVector<TileJob> jobs;
    for (auto &hash : referenced) {
        if (append && doc.tiles.inFile.contains(hash)) continue;
        TileJob job;
        job.hash = hash;
        job.quality = quality.value(hash, "lossless");
        job.img = doc.tiles.get(hash); // serial prefetch; encode parallel below
        auto off = doc.tiles.fileOffsets.find(hash);
        if (off != doc.tiles.fileOffsets.end()) {
            job.oldPath = doc.tiles.filePath;
            job.oldOffset = off->first;
            job.oldLen = off->second;
        }
        jobs.append(job);
    }
    // source blobs to write (new ones on append, all referenced on full)
    QVector<QString> blobJobs;
    for (auto &hash : doc.referencedBlobs())
        if (!append || !doc.blobs.inFile.contains(hash)) blobJobs.append(hash);
    if (append) {
        // truncate a torn tail first (see packValidEnd); rescan only when
        // the file changed size behind our back
        qint64 size = QFileInfo(path).size();
        qint64 valid = doc.packFileBytes == size ? doc.packValidBytes
                                                 : packValidEnd(path);
        if (valid >= 8 && valid < size) {
            QFile f(path);
            if (!f.open(QIODevice::ReadWrite) || !f.resize(valid)) {
                if (err) *err = "cannot truncate torn tail " + path;
                return false;
            }
            doc.packValidBytes = doc.packFileBytes = valid;
        }
        // no-op save writes nothing (repeated Ctrl+S must not grow the pack
        // by a preview+manifest each time, nor re-render the preview)
        if (jobs.isEmpty() && blobJobs.isEmpty() && !doc.lastManifest.isEmpty()) {
            QJsonObject now = doc.manifest();
            QJsonObject last = QJsonDocument::fromJson(doc.lastManifest).object();
            now.remove("generation"); last.remove("generation");
            if (now == last) return true;
        }
    }
    QVector<QByteArray> payloads(jobs.size());
    parallelFor(jobs.size(), [&](int i) { payloads[i] = tilePayloadFor(jobs[i], effort); });
    for (int i = 0; i < jobs.size(); i++)
        if (payloads[i].isEmpty()) { if (err) *err = "tile encode failed"; return false; }
    doc.generation++;
    QByteArray preview = makePreview(doc, &doc.preview);
    QByteArray mani = QJsonDocument(doc.manifest()).toJson(QJsonDocument::Compact);
    using Offsets = QHash<QString, QPair<qint64, qint64>>;
    auto writeBlobs = [&](QFile &f, Offsets &offsets, QSet<QString> &inFile) {
        for (auto &hash : blobJobs) {
            QByteArray bytes = doc.blobs.get(hash);
            if (bytes.isEmpty()) return false;
            QByteArray payload;
            payload.append(hash.toLatin1());
            QString fmt = doc.blobs.formats.value(hash);
            payload.append(char(fmt.size()));
            payload.append(fmt.toLatin1());
            payload.append(bytes);
            qint64 payloadPos = f.pos() + 8;
            if (!writeRecord(f, "BLOB", payload, bytesWritten)) return false;
            offsets[hash] = {payloadPos, payload.size()};
            inFile.insert(hash);
        }
        return true;
    };
    auto writeTiles = [&](QFile &f, Offsets &offsets, QSet<QString> &inFile) {
        for (int i = 0; i < jobs.size(); i++) {
            qint64 payloadPos = f.pos() + 8;
            if (!writeRecord(f, "TILE", payloads[i], bytesWritten)) return false;
            offsets[jobs[i].hash] = {payloadPos, payloads[i].size()};
            inFile.insert(jobs[i].hash);
        }
        return true;
    };
    auto finish = [&]() {
        doc.filePath = path;
        doc.tiles.filePath = path;
        doc.blobs.filePath = path;
        doc.lastManifest = mani;
        doc.packValidBytes = doc.packFileBytes = QFileInfo(path).size();
        return true;
    };
    if (append) {
        QFile f(path);
        if (!f.open(QIODevice::Append)) { if (err) *err = "cannot append " + path; return false; }
        f.seek(f.size());
        if (!writeBlobs(f, doc.blobs.fileOffsets, doc.blobs.inFile) ||
            !writeTiles(f, doc.tiles.fileOffsets, doc.tiles.inFile) ||
            (!preview.isEmpty() && !writeRecord(f, "PREV", preview, bytesWritten)) ||
            !writeRecord(f, "MANI", mani, bytesWritten)) {
            if (err) *err = "write failed (disk full?) — last good manifest kept";
            doc.packFileBytes = -1; // force rescan/truncate next save
            return false;
        }
        f.flush();
        ::fsync(f.handle());
        f.close();
        return finish();
    }
    // full write: new offset maps stay local until the atomic rename lands,
    // so a failed write leaves doc + old file exactly as they were
    QString tmp = path + ".tmp";
    Offsets tileOffsets, blobOffsets;
    QSet<QString> tilesInFile, blobsInFile;
    {
        QFile f(tmp);
        if (!f.open(QIODevice::WriteOnly)) { if (err) *err = "cannot write " + tmp; return false; }
        f.write(MAGIC, 8);
        if (bytesWritten) *bytesWritten += 8;
        if (!writeBlobs(f, blobOffsets, blobsInFile) ||
            !writeTiles(f, tileOffsets, tilesInFile) ||
            (!preview.isEmpty() && !writeRecord(f, "PREV", preview, bytesWritten)) ||
            !writeRecord(f, "MANI", mani, bytesWritten)) {
            if (err) *err = "write failed (disk full?) — original kept";
            f.close();
            QFile::remove(tmp);
            return false;
        }
        f.flush();
        ::fsync(f.handle());
    }
    if (::rename(tmp.toLocal8Bit().constData(), path.toLocal8Bit().constData()) != 0) {
        if (err) *err = "rename failed: " + path;
        QFile::remove(tmp);
        return false;
    }
    doc.tiles.fileOffsets = tileOffsets;
    doc.tiles.inFile = tilesInFile;
    doc.blobs.fileOffsets = blobOffsets;
    doc.blobs.inFile = blobsInFile;
    return finish();
}
struct ScanResult {
    QByteArray manifest;
    QByteArray preview;
    QHash<QString, QPair<qint64, qint64>> tileOffsets;
    QHash<QString, QPair<qint64, qint64>> blobOffsets;
    QHash<QString, int> tileCodecs;
    int generations = 0;
    qint64 validEnd = 8; // end of last complete record
};
static bool scanPack(const QString &path, ScanResult &out, QString *err, bool previewOnly = false) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) { if (err) *err = "cannot open " + path; return false; }
    QByteArray magic = f.read(8);
    if (magic != QByteArray(MAGIC, 8)) { if (err) *err = "not a .ppaint file: " + path; return false; }
    qint64 fileSize = f.size();
    while (f.pos() + 8 <= fileSize) {
        qint64 recStart = f.pos();
        QByteArray head = f.read(8);
        if (head.size() < 8) break;
        QString type = QString::fromLatin1(head.left(4));
        quint32 len = qFromLittleEndian<quint32>((const uchar *)head.constData() + 4);
        qint64 payloadPos = f.pos();
        if (payloadPos + len + 4 > fileSize) break; // torn tail write: ignore
        if (type == "BLOB" && len >= 65) {
            if (!previewOnly) {
                QString hash = QString::fromLatin1(f.read(64));
                out.blobOffsets[hash] = {payloadPos, len};
            }
            f.seek(payloadPos + len + 4);
        } else if (type == "TILE" && len >= 68) {
            if (!previewOnly) {
                QByteArray hashBytes = f.read(64);
                QString hash = QString::fromLatin1(hashBytes);
                out.tileOffsets[hash] = {payloadPos, len};
                if (len > 68 && f.seek(payloadPos + 68)) {
                    QByteArray c = f.read(1);
                    if (!c.isEmpty()) out.tileCodecs[hash] = uchar(c[0]);
                }
            }
            f.seek(payloadPos + len + 4);
        } else if (type == "MANI" || type == "PREV") {
            QByteArray payload = f.read(len);
            QByteArray crcBytes = f.read(4);
            quint32 stored = qFromLittleEndian<quint32>((const uchar *)crcBytes.constData());
            if (crc32((const uchar *)payload.constData(), payload.size()) == stored) {
                if (type == "MANI") { out.manifest = payload; out.generations++; }
                else out.preview = payload;
            }
            // bad crc: keep earlier good manifest/preview (crash safety)
        } else {
            f.seek(payloadPos + len + 4);
        }
        out.validEnd = payloadPos + len + 4;
        if (f.pos() <= recStart) break;
    }
    return true;
}
bool loadDocument(const QString &path, Document &doc, QString *err) {
    ScanResult scan;
    if (!scanPack(path, scan, err)) return false;
    if (scan.manifest.isEmpty()) { if (err) *err = "no manifest in " + path; return false; }
    QJsonDocument jd = QJsonDocument::fromJson(scan.manifest);
    if (!Document::fromManifest(jd.object(), doc, err)) return false;
    doc.filePath = path;
    doc.lastManifest = scan.manifest;
    doc.packValidBytes = scan.validEnd;
    doc.packFileBytes = QFileInfo(path).size();
    if (!scan.preview.isEmpty())
        doc.preview = decodeImageBytes(previewPayloadBytes(scan.preview, nullptr));
    doc.tiles.filePath = path;
    doc.tiles.fileOffsets = scan.tileOffsets;
    doc.tiles.inFile.clear();
    for (auto it = scan.tileOffsets.begin(); it != scan.tileOffsets.end(); ++it)
        doc.tiles.inFile.insert(it.key());
    doc.blobs.filePath = path;
    doc.blobs.fileOffsets = scan.blobOffsets;
    doc.blobs.inFile.clear();
    for (auto it = scan.blobOffsets.begin(); it != scan.blobOffsets.end(); ++it)
        doc.blobs.inFile.insert(it.key());
    for (auto &sym : doc.symbols) {
        std::function<void(const QVector<Node> &)> walk = [&](const QVector<Node> &nodes) {
            for (auto &n : nodes) {
                if (n.type == "raster") {
                    QString q = effectiveStorage(doc, n);
                    if (q == "photo95" || q == "photo90" || isQuantStorage(q)) {
                        for (auto &h : n.tiles) doc.tiles.settledLossy.insert(h + "@" + q);
                        for (auto &h : n.deltaTiles) doc.tiles.settledLossy.insert(h + "@" + q);
                        for (auto &i : n.islands) doc.tiles.settledLossy.insert(i.hash + "@" + q);
                    }
                }
                walk(n.children);
            }
        };
        walk(sym.nodes);
    }
    // linked sources changed on disk -> re-import, keep node props
    for (auto &sym : doc.symbols) {
        std::function<void(QVector<Node> &)> walk = [&](QVector<Node> &nodes) {
            for (auto &n : nodes) {
                if (n.type == "raster" && n.linked && !n.sourcePath.isEmpty() &&
                    QFile::exists(n.sourcePath) && fileSha256(n.sourcePath) != n.sourceHash) {
                    QString e;
                    relinkLayer(doc, n, n.sourcePath, &e);
                }
                walk(n.children);
            }
        };
        walk(sym.nodes);
    }
    return true;
}
bool extractPreview(const QString &path, const QString &outPath, QString *err, qint64 *previewBytes) {
    ScanResult scan;
    if (!scanPack(path, scan, err, true)) return false;
    if (scan.preview.isEmpty()) { if (err) *err = "no preview in " + path; return false; }
    if (previewBytes) *previewBytes = scan.preview.size();
    char codec = 'P';
    QByteArray bytes = previewPayloadBytes(scan.preview, &codec);
    bool wantPng = outPath.endsWith(".png", Qt::CaseInsensitive);
    bool wantWebp = outPath.endsWith(".webp", Qt::CaseInsensitive);
    if ((wantPng && codec == 'P') || (wantWebp && codec == 'W')) {
        QFile f(outPath);
        if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size()) {
            if (err) *err = "cannot write " + outPath;
            return false;
        }
        return true;
    }
    QImage img = decodeImageBytes(bytes);
    if (img.isNull()) { if (err) *err = "preview decode failed"; return false; }
    return saveImageFile(img, outPath, 90, err);
}
QJsonObject inspectDocument(const QString &path, QString *err) {
    Document doc;
    if (!loadDocument(path, doc, err)) return {};
    ScanResult scan;
    scanPack(path, scan, nullptr);
    QImage preview = decodeImageBytes(previewPayloadBytes(scan.preview, nullptr));
    int nodes = 0, layers = 0;
    QJsonArray layerInfo;
    for (auto &s : doc.symbols) {
        std::function<void(const QVector<Node> &)> walk = [&](const QVector<Node> &ns) {
            for (auto &n : ns) {
                nodes++;
                if (n.type == "raster") {
                    layers++;
                    layerInfo.append(QJsonObject{
                        {"name", n.name}, {"storage_kind", storageKind(doc, n)},
                        {"stored_bytes", nodeStoredBytes(doc, n)},
                        {"source_format", n.sourceFormat},
                        {"source_quality", n.sourceQuality},
                        {"linked", n.linked},
                        {"source_missing", sourceMissing(doc, n)},
                        {"delta_tiles", int(n.deltaTiles.size())},
                        {"islands", int(n.islands.size())}});
                }
                walk(n.children);
            }
        };
        walk(s.nodes);
    }
    const Symbol *root = doc.root();
    QJsonObject codecs;
    {
        QMap<QString, int> counts;
        for (auto it = scan.tileCodecs.begin(); it != scan.tileCodecs.end(); ++it) {
            QString name = it.value() == 2 || it.value() == 5 ? "webp_lossless"
                           : it.value() == 3 || it.value() == 4 ? "webp_lossy"
                           : it.value() == 6 ? "flat" : "zstd";
            counts[name]++;
        }
        for (auto it = counts.begin(); it != counts.end(); ++it) codecs[it.key()] = it.value();
    }
    return {{"name", doc.name}, {"width", doc.w}, {"height", doc.h},
            {"storage_default", doc.storageDefault}, {"tile_codecs", codecs},
            {"symbols", int(doc.symbols.size())}, {"nodes", nodes},
            {"layer_count", layers},
            {"root_layers", root ? nodeNames(*root).size() : 0},
            {"tiles_referenced", int(doc.referencedTiles().size())},
            {"blobs_referenced", int(doc.referencedBlobs().size())},
            {"layers_info", layerInfo},
            {"tiles_in_file", int(doc.tiles.inFile.size())},
            {"missing_records", verifyRecords(doc, nullptr, false)},
            {"generation", doc.generation},
            {"file_bytes", QFileInfo(path).size()},
            {"preview_bytes", scan.preview.size()},
            {"preview_width", preview.width()}, {"preview_height", preview.height()},
            {"fonts", fontsJson(doc)["fonts"]},
            {"models", modelsJson(doc)["models"]}};
}
bool unpackDocument(const QString &path, const QString &outDir, QString *err) {
    Document doc;
    if (!loadDocument(path, doc, err)) return false;
    QDir().mkpath(outDir + "/tiles");
    QFile mf(outDir + "/manifest.json");
    if (!mf.open(QIODevice::WriteOnly)) { if (err) *err = "cannot write manifest"; return false; }
    mf.write(QJsonDocument(doc.manifest()).toJson(QJsonDocument::Indented));
    mf.close();
    extractPreview(path, outDir + "/preview.png", nullptr);
    for (auto &hash : doc.referencedTiles()) {
        QImage tile = doc.tiles.get(hash);
        if (!tile.isNull()) tile.save(outDir + "/tiles/" + hash + ".png");
    }
    QDir().mkpath(outDir + "/blobs");
    for (auto &hash : doc.referencedBlobs()) {
        QFile bf(outDir + "/blobs/" + hash + "." +
                 doc.blobs.formats.value(hash, "bin"));
        if (bf.open(QIODevice::WriteOnly)) bf.write(doc.blobs.get(hash));
    }
    return true;
}

// ---- crunch ----
static qint64 storedEstimate(Document &doc) {
    qint64 total = 20000; // magic + preview + manifest, approx
    for (auto &h : doc.referencedBlobs()) total += doc.blobs.bytesOf(h) + 77;
    QMap<QString, QString> quality;
    for (auto &sym : doc.symbols) {
        std::function<void(const QVector<Node> &)> walk = [&](const QVector<Node> &ns) {
            for (auto &n : ns) {
                QString q = n.type == "raster" ? effectiveStorage(doc, n) : QString("lossless");
                for (auto &h : n.tiles) if (!quality.contains(h) || q == "lossless") quality[h] = q;
                for (auto &h : n.deltaTiles) if (!quality.contains(h) || q == "lossless") quality[h] = q;
                for (auto &i : n.islands) if (!quality.contains(i.hash) || q == "lossless") quality[i.hash] = q;
                for (auto &h : n.maskTiles) quality[h] = "lossless";
                walk(n.children);
            }
        };
        walk(sym.nodes);
    }
    for (auto &h : doc.referencedTiles()) {
        auto off = doc.tiles.fileOffsets.find(h);
        // settled tiles keep exact bytes; new/converted tiles get encoded
        QString q = quality.value(h, "lossless");
        bool settled = q == "lossless" || doc.tiles.settledLossy.contains(h + "@" + q);
        if (off != doc.tiles.fileOffsets.end() && settled && doc.tiles.inFile.contains(h)) {
            total += off->second + 12;
        } else {
            TileJob job; job.hash = h; job.quality = q; job.img = doc.tiles.get(h);
            if (off != doc.tiles.fileOffsets.end()) {
                job.oldPath = doc.tiles.filePath;
                job.oldOffset = off->first; job.oldLen = off->second;
            }
            total += tilePayloadFor(job, 1).size() + 12;
        }
    }
    return total;
}
static QVector<QPointF> alphaContour(const QImage &imgIn) {
    // Moore-neighbour boundary trace on a downsampled alpha mask,
    // collinear-simplified. Metadata only; pixels stay exact.
    QImage img = imgIn.convertToFormat(QImage::Format_RGBA8888);
    int step = qMax(img.width(), img.height()) <= 512
                   ? 1
                   : qMax(1, qMin(img.width(), img.height()) / 96);
    int w = (img.width() + step - 1) / step, h = (img.height() + step - 1) / step;
    QVector<uchar> mask(qsizetype(w) * h, 0);
    QPoint start(-1, -1);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            bool any = false;
            for (int dy = 0; dy < step && !any; dy++)
                for (int dx = 0; dx < step && !any; dx++) {
                    int px = qMin(img.width() - 1, x * step + dx);
                    int py = qMin(img.height() - 1, y * step + dy);
                    if (img.constScanLine(py)[px * 4 + 3] > 8) any = true;
                }
            mask[y * w + x] = any;
            if (any && start.x() < 0) start = {x, y};
        }
    if (start.x() < 0) return {};
    static const int dirs[8][2] = {{1,0},{1,1},{0,1},{-1,1},{-1,0},{-1,-1},{0,-1},{1,-1}};
    auto inside = [&](int x, int y) {
        return x >= 0 && y >= 0 && x < w && y < h && mask[y * w + x];
    };
    QVector<QPoint> pts;
    QPoint cur = start;
    int dir = 6; // came from above
    for (int guard = 0; guard < w * h * 4 + 16; guard++) {
        pts.append(cur);
        bool moved = false;
        for (int k = 1; k <= 8; k++) {
            int d = (dir + k) % 8;
            QPoint nxt(cur.x() + dirs[d][0], cur.y() + dirs[d][1]);
            if (inside(nxt.x(), nxt.y())) {
                dir = (d + 4) % 8;
                cur = nxt;
                moved = true;
                break;
            }
        }
        if (!moved || cur == start) break;
    }
    QVector<QPointF> out;
    for (int i = 0; i < pts.size(); i++) {
        QPoint prev = pts[(i + pts.size() - 1) % pts.size()];
        QPoint next = pts[(i + 1) % pts.size()];
        // drop collinear points
        if ((pts[i].x() - prev.x()) * (next.y() - pts[i].y()) ==
            (pts[i].y() - prev.y()) * (next.x() - pts[i].x()))
            continue;
        out.append({pts[i].x() * double(step), pts[i].y() * double(step)});
        if (out.size() >= 256) break;
    }
    return out.size() >= 3 ? out : QVector<QPointF>{};
}
struct IslandCand { QVector<Island> islands; qint64 bytes = 0; };
static IslandCand quadtreeIslands(Document &doc, const QImage &img, QPoint off,
                                  const QString &quality) {
    IslandCand cand;
    std::function<void(QRect)> rec = [&](QRect r) {
        r = r.intersected(img.rect());
        if (r.isEmpty()) return;
        bool anyAlpha = false, allOpaque = true, flat = true;
        QRgb first = img.pixel(r.topLeft());
        for (int y = r.top(); y <= r.bottom(); y++) {
            const uchar *row = img.constScanLine(y);
            for (int x = r.left(); x <= r.right(); x++) {
                const uchar *px = row + x * 4;
                if (px[3]) anyAlpha = true;
                if (px[3] != 255) allOpaque = false;
                if (memcmp(px, &first, 4) != 0) flat = false;
            }
        }
        if (!anyAlpha) return;
        int minCell = 32;
        if (!flat && !allOpaque && r.width() > minCell && r.height() > minCell) {
            int hw = r.width() / 2, hh = r.height() / 2;
            rec({r.x(), r.y(), hw, hh});
            rec({r.x() + hw, r.y(), r.width() - hw, hh});
            rec({r.x(), r.y() + hh, hw, r.height() - hh});
            rec({r.x() + hw, r.y() + hh, r.width() - hw, r.height() - hh});
            return;
        }
        QImage cell = img.copy(r);
        Island isl;
        isl.x = r.x() + off.x(); isl.y = r.y() + off.y();
        isl.w = r.width(); isl.h = r.height();
        if (!allOpaque && !flat) isl.contour = alphaContour(cell);
        QImage stored = cell;
        if (quality != "lossless" && isl.contour.size() >= 3) {
            bool binary = true;
            for (int y = 0; y < cell.height() && binary; y++) {
                const uchar *row = cell.constScanLine(y);
                for (int x = 0; x < cell.width(); x++)
                    if (row[x * 4 + 3] != 0 && row[x * 4 + 3] != 255) binary = false;
            }
            if (binary) {
                isl.alphaContour = true;
                for (int y = 0; y < stored.height(); y++) {
                    uchar *row = stored.scanLine(y);
                    for (int x = 0; x < stored.width(); x++) row[x * 4 + 3] = 255;
                }
            }
        }
        isl.hash = doc.tiles.put(stored);
        TileJob job; job.hash = isl.hash; job.quality = quality; job.img = stored;
        cand.bytes += tilePayloadFor(job, 1).size() + 12 + 110 +
                      isl.contour.size() * 14; // + manifest
        cand.islands.append(isl);
    };
    for (int y = 0; y < img.height(); y += TILE)
        for (int x = 0; x < img.width(); x += TILE)
            rec({x, y, TILE, TILE});
    return cand;
}
static IslandCand componentIslands(Document &doc, const QImage &img, QPoint off,
                                   const QString &quality) {
    IslandCand cand;
    int w = img.width(), h = img.height();
    QVector<uchar> seen(qsizetype(w) * h, 0);
    QVector<int> stack;
    for (int sy = 0; sy < h; sy++) {
        const uchar *row = img.constScanLine(sy);
        for (int sx = 0; sx < w; sx++) {
            if (!row[sx * 4 + 3] || seen[qsizetype(sy) * w + sx]) continue;
            int minX = sx, maxX = sx, minY = sy, maxY = sy;
            stack.clear();
            stack.append(sy * w + sx);
            seen[qsizetype(sy) * w + sx] = 1;
            while (!stack.isEmpty()) {
                int idx = stack.takeLast();
                int x = idx % w, y = idx / w;
                minX = qMin(minX, x); maxX = qMax(maxX, x);
                minY = qMin(minY, y); maxY = qMax(maxY, y);
                const int nb[4][2] = {{1,0},{-1,0},{0,1},{0,-1}};
                for (auto &d : nb) {
                    int nx = x + d[0], ny = y + d[1];
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                    qsizetype nidx = qsizetype(ny) * w + nx;
                    if (seen[nidx]) continue;
                    if (!img.constScanLine(ny)[nx * 4 + 3]) continue;
                    seen[nidx] = 1;
                    stack.append(int(nidx));
                }
            }
            QRect r(minX, minY, maxX - minX + 1, maxY - minY + 1);
            QImage cell = img.copy(r);
            Island isl;
            isl.x = r.x() + off.x(); isl.y = r.y() + off.y();
            isl.w = r.width(); isl.h = r.height();
            isl.contour = alphaContour(cell);
            QImage stored = cell;
            if (quality != "lossless" && isl.contour.size() >= 3) {
                bool binary = true;
                for (int y = 0; y < cell.height() && binary; y++) {
                    const uchar *row = cell.constScanLine(y);
                    for (int x = 0; x < cell.width(); x++)
                        if (row[x * 4 + 3] != 0 && row[x * 4 + 3] != 255) binary = false;
                }
                if (binary) {
                    isl.alphaContour = true;
                    for (int y = 0; y < stored.height(); y++) {
                        uchar *row = stored.scanLine(y);
                        for (int x = 0; x < stored.width(); x++) row[x * 4 + 3] = 255;
                    }
                }
            }
            isl.hash = doc.tiles.put(stored);
            TileJob job; job.hash = isl.hash; job.quality = quality; job.img = stored;
            cand.bytes += tilePayloadFor(job, 1).size() + 12 + 110 +
                          isl.contour.size() * 14;
            cand.islands.append(isl);
            if (cand.islands.size() > 4096) return cand; // pathological; caller rejects on bytes
        }
    }
    return cand;
}
QJsonObject crunchDocument(Document &docIn, const CrunchOpts &opts, QString *err) {
    Q_UNUSED(err);
    Document work = docIn; // dry-run discards; apply copies back
    Document &doc = work;
    QString lossy = opts.lossy;
    QJsonArray notes;
    if (lossy == "jxl") {
        notes.append("jxl storage unsupported here (libjxl present, no headers/"
                     "unversioned soname; dlopen encoder API too fragile) — "
                     "fell back to photo90 webp");
        lossy = "photo90";
    }
    qint64 beforeTotal = storedEstimate(doc);
    QJsonArray layerReports;
    struct Ctx { Symbol *sym; Node *node; bool root; QTransform parentXf; };
    QVector<Ctx> ctxs;
    for (auto &sym : doc.symbols) {
        std::function<void(QVector<Node> &, QTransform)> walk =
            [&](QVector<Node> &ns, QTransform pxf) {
                for (auto &n : ns) {
                    if (n.type == "raster")
                        ctxs.append({&sym, &n, sym.id == doc.rootId, pxf});
                    walk(n.children, pxf * n.transform());
                }
            };
        walk(sym.nodes, QTransform());
    }
    for (auto &ctx : ctxs) {
        Node &n = *ctx.node;
        qint64 before = nodeStoredBytes(doc, n);
        QString kindBefore = storageKind(doc, n);
        QJsonArray actions;
        // prune tiles fully outside root canvas / fully masked out
        {
            int pruned = 0;
            auto pruneMap = [&](QMap<QString, QString> &m) {
                QStringList dead;
                for (auto it = m.begin(); it != m.end(); ++it) {
                    QStringList parts = it.key().split(',');
                    if (parts.size() != 2) continue;
                    QRectF local(parts[0].toInt() * TILE, parts[1].toInt() * TILE,
                                 TILE, TILE);
                    bool outside = false;
                    if (ctx.root) {
                        QPolygonF poly = (ctx.parentXf * n.transform()).map(
                            QPolygonF(local));
                        QRectF bb = poly.boundingRect();
                        outside = !bb.intersects(QRectF(0, 0, doc.w, doc.h));
                    }
                    bool maskedOut = false;
                    if (n.maskEnabled && n.maskTiles.contains(it.key())) {
                        QImage mt = doc.tiles.get(n.maskTiles[it.key()]);
                        if (!mt.isNull()) {
                            maskedOut = true;
                            int want = n.maskInvert ? 255 : 0;
                            for (int y = 0; y < mt.height() && maskedOut; y++) {
                                const uchar *row = mt.constScanLine(y);
                                for (int x = 0; x < mt.width(); x++)
                                    if (row[x * 4] != want) { maskedOut = false; break; }
                            }
                        }
                    }
                    if (outside || maskedOut) dead.append(it.key());
                }
                for (auto &k : dead) { m.remove(k); pruned++; }
            };
            pruneMap(n.tiles);
            pruneMap(n.deltaTiles);
            if (pruned) actions.append(QString("pruned %1 tiles").arg(pruned));
        }
        // source-preserve conversion (unedited tile layer w/ source on disk)
        if (!n.tiles.isEmpty() && !n.sourcePath.isEmpty() &&
            QFile::exists(n.sourcePath) &&
            (n.sourceHash.isEmpty() || fileSha256(n.sourcePath) == n.sourceHash)) {
            QString e;
            QImage src = loadImageFile(n.sourcePath, &e);
            if (!src.isNull() && src.width() == n.contentW && src.height() == n.contentH) {
                Node probe = n;
                probe.maskEnabled = false;
                probe.deltaTiles.clear();
                QImage composed = composeRaster(doc, probe);
                QImage srcCrop = src;
                if (rasterOffset(probe) != QPoint(0, 0) ||
                    composed.size() != src.size()) {
                    // tiles may cover offset area; compare overlap region only
                    QRect r(QPoint(0, 0) - rasterOffset(probe), src.size());
                    composed = composed.copy(r.intersected(composed.rect()));
                    srcCrop = src.copy(QRect(QPoint(0, 0), composed.size()));
                }
                if (composed.size() == srcCrop.size() &&
                    memcmp(composed.constBits(), srcCrop.constBits(),
                           qsizetype(composed.width()) * composed.height() * 4) == 0) {
                    QFile f(n.sourcePath);
                    QByteArray bytes = f.open(QIODevice::ReadOnly) ? f.readAll()
                                                                    : QByteArray();
                    QMap<QString, QString> delta = n.deltaTiles;
                    QMap<QString, QString> mask = n.maskTiles;
                    bool maskOn = n.maskEnabled, maskInv = n.maskInvert;
                    if (!n.linked && !efficientSource(sniffFormat(bytes, n.sourcePath),
                                                      bytes.size(), src)) {
                        actions.append("source-preserve skipped: source format not "
                                       "smaller than tiles");
                    } else {
                        setNodeSource(doc, n, n.sourcePath, bytes, src, n.linked);
                        n.deltaTiles = delta;
                        n.maskTiles = mask; n.maskEnabled = maskOn; n.maskInvert = maskInv;
                        actions.append(n.linked ? "source-preserve (linked)"
                                                : "source-preserve (embedded blob)");
                    }
                } else {
                    actions.append("source-preserve skipped: pixels differ from source (edited)");
                }
            }
        }
        // quadtree/component islands for layers with alpha shape
        if (hasSourceBase(n) || !n.tiles.isEmpty() || !n.deltaTiles.isEmpty()) {
            Node probe = n;
            probe.maskEnabled = false;
            QImage img = composeRaster(doc, probe);
            QPoint off = rasterOffset(probe);
            // only bother when alpha actually has shape
            qsizetype alphaPx = 0;
            for (int y = 0; y < img.height(); y++) {
                const uchar *row = img.constScanLine(y);
                for (int x = 0; x < img.width(); x++) if (row[x * 4 + 3]) alphaPx++;
            }
            double coverage = double(alphaPx) / qMax<qsizetype>(1, qsizetype(img.width()) * img.height());
            if (coverage < 0.92) {
                QString iq = lossy.isEmpty() ? effectiveStorage(doc, n) : lossy;
                IslandCand cand;
                if (qsizetype(img.width()) * img.height() <= 16777216)
                    cand = quadtreeIslands(doc, img, off, iq);
                IslandCand comp = componentIslands(doc, img, off, iq);
                if (!comp.islands.isEmpty() &&
                    (cand.islands.isEmpty() || comp.bytes < cand.bytes)) cand = comp;
                qint64 cur = nodeStoredBytes(doc, n);
                if (!lossy.isEmpty() && !hasSourceBase(n)) {
                    // compare at the same quality: encode current tiles lossy
                    cur = 0;
                    QSet<QString> seen;
                    for (auto *m : {&n.tiles, &n.deltaTiles})
                        for (auto &h : *m) {
                            if (seen.contains(h)) continue;
                            seen.insert(h);
                            TileJob job; job.hash = h; job.quality = iq;
                            job.img = doc.tiles.get(h);
                            cur += tilePayloadFor(job, 1).size() + 12;
                        }
                }
                if (!cand.islands.isEmpty() && cand.bytes >= cur)
                    actions.append(QString("islands rejected: %1 vs %2 bytes")
                                       .arg(cand.bytes).arg(cur));
                if (!cand.islands.isEmpty() && cand.bytes < cur) {
                    n.islands = cand.islands;
                    n.tiles.clear();
                    n.deltaTiles.clear();
                    n.sourceBlob.clear();
                    n.linked = false;
                    actions.append(QString("quadtree islands x%1").arg(cand.islands.size()));
                }
            }
        }
        // lossy storage (opt-in)
        if (!lossy.isEmpty()) {
            if (isQuantStorage(lossy) && !n.sourceBlob.isEmpty())
                actions.append("quantised storage: source blob kept as-is (already crunched)");
            else if (!n.sourceBlob.isEmpty() && n.sourceQuality != lossy) {
                QImage src = sourceImage(doc, n);
                if (!src.isNull()) {
                    QByteArray webp = encodeWebP(src, lossy == "photo95" ? 95 : 90);
                    if (!webp.isEmpty() && webp.size() < doc.blobs.bytesOf(n.sourceBlob)) {
                        n.sourceBlob = doc.blobs.put(webp, "webp");
                        n.sourceFormat = "webp";
                        n.sourceQuality = lossy;
                        doc.sourceCache.clear();
                        actions.append("lossy source blob " + lossy);
                    }
                }
            }
            if (n.storage != lossy) {
                n.storage = lossy;
                actions.append("tile storage " + lossy + " (lossy)");
            }
        }
        // store at use size (explicit, labelled)
        if (opts.useSize && hasSourceBase(n) && n.deltaTiles.isEmpty() &&
            n.islands.isEmpty()) {
            double disp = qMax(qAbs(n.scaleX), qAbs(n.scaleY));
            double factor = qMin(1.0, disp * 1.5);
            if (factor < 0.8 && n.contentW > 256) {
                QImage src = sourceImage(doc, n);
                if (!src.isNull()) {
                    int nw = qMax(1, int(n.contentW * factor));
                    int nh = qMax(1, int(n.contentH * factor));
                    QImage small = src.scaled(nw, nh, Qt::IgnoreAspectRatio,
                                              Qt::SmoothTransformation);
                    QByteArray webp = encodeWebP(small, 95);
                    QByteArray png;
                    QBuffer buf(&png);
                    buf.open(QIODevice::WriteOnly);
                    small.save(&buf, "PNG");
                    bool useWebp = !webp.isEmpty() && webp.size() < png.size();
                    QByteArray bytes = useWebp ? webp : png;
                    if (bytes.size() < nodeStoredBytes(doc, n)) {
                        if (n.sourceOrigW == 0) {
                            n.sourceOrigW = n.contentW;
                            n.sourceOrigH = n.contentH;
                        }
                        bool wasLinked = n.linked;
                        n.sourceBlob = doc.blobs.put(bytes, useWebp ? "webp" : "png");
                        n.sourceFormat = useWebp ? "webp" : "png";
                        n.sourceQuality = useWebp ? "photo95" : "original";
                        n.linked = false;
                        n.scaleX /= factor;
                        n.scaleY /= factor;
                        n.contentW = nw;
                        n.contentH = nh;
                        doc.sourceCache.clear();
                        actions.append(QString("use-size %1x%2 -> %3x%4%5")
                                           .arg(n.sourceOrigW).arg(n.sourceOrigH)
                                           .arg(nw).arg(nh)
                                           .arg(wasLinked ? " (linked: relink restores full)"
                                                          : " (embedded: destructive)"));
                    }
                }
            }
        }
        qint64 after = nodeStoredBytes(doc, n);
        if (!lossy.isEmpty() && n.sourceBlob.isEmpty()) {
            // conversion happens at save; estimate encoded size now
            qint64 est = 0;
            QSet<QString> seen;
            auto estMap = [&](const QMap<QString, QString> &m) {
                for (auto &h : m) {
                    if (seen.contains(h)) continue;
                    seen.insert(h);
                    TileJob job; job.hash = h; job.quality = lossy;
                    job.img = doc.tiles.get(h);
                    if (isQuantStorage(lossy) && !job.img.isNull())
                        job.img = lossy == "quant565" ? quantizeGrid(job.img, 32, 64, 32)
                                  : lossy == "quant555" ? quantizeGrid(job.img, 32, 32, 32)
                                  : lossy == "quant444" ? quantizeGrid(job.img, 16, 16, 16)
                                                        : chromaHalf(job.img);
                    est += tilePayloadFor(job, 1).size() + 12;
                }
            };
            estMap(n.tiles);
            estMap(n.deltaTiles);
            for (auto &i : n.islands) {
                if (seen.contains(i.hash)) continue;
                seen.insert(i.hash);
                TileJob job; job.hash = i.hash; job.quality = lossy;
                job.img = doc.tiles.get(i.hash);
                est += tilePayloadFor(job, 1).size() + 12;
            }
            if (est > 0) after = est;
        }
        layerReports.append(QJsonObject{
            {"name", n.name}, {"kind_before", kindBefore},
            {"kind_after", storageKind(doc, n)},
            {"before_bytes", before}, {"after_bytes", after},
            {"actions", actions}});
    }
    if (!lossy.isEmpty()) doc.storageDefault = lossy;
    qint64 afterTotal = storedEstimate(doc);
    QJsonObject report{
        {"dry_run", opts.dryRun},
        {"lossy", opts.lossy},
        {"use_size", opts.useSize},
        {"before_bytes", beforeTotal},
        {"after_bytes_estimate", afterTotal},
        {"tiles_referenced", int(doc.referencedTiles().size())},
        {"blobs_referenced", int(doc.referencedBlobs().size())},
        {"layers", layerReports},
        {"notes", notes}};
    if (!opts.dryRun) docIn = work;
    return report;
}

// ---- export ----
bool exportFlatten(Document &doc, const QString &outPath, QString *err) {
    const Symbol *root = doc.root();
    if (!root) { if (err) *err = "no root symbol"; return false; }
    if (verifyRecords(doc, err)) return false;
    QImage img = renderSymbolCpu(doc, *root);
    return saveImageFile(img, outPath, outPath.endsWith(".webp") ? 90 : 100, err);
}
static QJsonArray markersJson(Document &doc, const QVector<PlacedMarker> &markers, QPoint trimTopLeft) {
    QJsonArray a;
    Q_UNUSED(doc);
    for (auto &pm : markers) {
        QPointF p = pm.xf.map(QPointF(pm.marker.x, pm.marker.y)) - trimTopLeft;
        QJsonObject o{{"name", pm.marker.name}, {"type", pm.marker.type},
                      {"x", p.x()}, {"y", p.y()}};
        if (pm.marker.type == "box") {
            QPointF br = pm.xf.map(QPointF(pm.marker.x + pm.marker.w, pm.marker.y + pm.marker.h)) - trimTopLeft;
            o["w"] = br.x() - p.x(); o["h"] = br.y() - p.y();
        }
        if (!pm.marker.points.isEmpty()) {
            QJsonArray pts;
            for (auto &pt : pm.marker.points) {
                QPointF q = pm.xf.map(pt) - trimTopLeft;
                pts.append(QJsonArray{q.x(), q.y()});
            }
            o["points"] = pts;
        }
        a.append(o);
    }
    return a;
}
bool exportSeparate(Document &doc, const QString &outDir, QString *err, QJsonObject *manifestOut,
                    bool outlineText) {
    Symbol *root = doc.root();
    if (!root) { if (err) *err = "no root symbol"; return false; }
    if (verifyRecords(doc, err)) return false;
    QDir().mkpath(outDir);
    QPointF origin = documentOrigin(doc);
    // all markers in doc (for each unit we attach markers whose node is in that unit;
    // v1: attach all root markers to every unit manifest entry, coords unit-local)
    QVector<DrawItem> allItems; QVector<PlacedMarker> allMarkers;
    collectItems(doc, *root, QTransform(), 1.0, {}, -1, 0, allItems, &allMarkers);

    struct Unit { QString name; QVector<Node> nodes; QString variantGroup, variantOption; int z; };
    QVector<Unit> units;
    QVector<Node> flatAccum;
    int flatZ = 0, z = 0;
    auto flushFlat = [&]() {
        if (!flatAccum.isEmpty()) {
            units.append({root->name, flatAccum, {}, {}, flatZ});
            flatAccum.clear();
        }
    };
    // effective mode: node mode, else inherited; root default = flatten.
    // separate = whole subtree one unit; flatten = merge all into parent unit;
    // inherit group recurses so separate children still split out.
    std::function<void(const QVector<Node> &, const QString &)> walk =
        [&](const QVector<Node> &nodes, const QString &inherited) {
            for (auto &node : nodes) {
                int myZ = z++;
                if (node.type == "marker") continue;
                QString mode = node.exportMode == "inherit" ? inherited : node.exportMode;
                if (mode == "omit" || mode == "data") continue;
                if (mode == "separate") {
                    flushFlat();
                    units.append({node.name, {node}, node.variantGroup, node.variantOption, myZ});
                } else if (node.type == "group" && node.exportMode == "inherit" &&
                           node.filters.isEmpty() && node.blend == "normal" &&
                           node.opacity == 1.0 && node.variantGroup.isEmpty() &&
                           node.transform().isIdentity()) {
                    walk(node.children, inherited);
                } else {
                    if (flatAccum.isEmpty()) flatZ = myZ;
                    flatAccum.append(node);
                }
            }
        };
    walk(root->nodes, "flatten");
    flushFlat();
    std::sort(units.begin(), units.end(), [](const Unit &a, const Unit &b) { return a.z < b.z; });

    QJsonArray unitArr;
    QSet<QString> usedNames;
    for (auto &u : units) {
        Symbol tmp; tmp.w = root->w; tmp.h = root->h;
        tmp.variantGroups = root->variantGroups;
        tmp.nodes = u.nodes;
        for (auto &n : tmp.nodes) n.exportMode = "inherit";
        // inherit-alpha clips to what's below in the parent; a standalone
        // unit has nothing below, so the first node must not clip to empty
        if (!tmp.nodes.isEmpty()) tmp.nodes[0].inheritAlpha = false;
        QMap<QString, QString> choices;
        if (!u.variantGroup.isEmpty()) choices[u.variantGroup] = u.variantOption;
        QImage img = renderSymbolCpu(doc, tmp, 1.0, choices);
        QRect bbox = alphaBBox(img);
        if (bbox.isEmpty()) bbox = {0, 0, 1, 1};
        QImage trimmed = img.copy(bbox);
        QString base = u.name;
        base.replace(QRegularExpression("[^A-Za-z0-9_-]"), "_");
        if (base.isEmpty()) base = "layer";
        QString file = base + ".png";
        int suffix = 2;
        while (usedNames.contains(file)) file = base + QString::number(suffix++) + ".png";
        usedNames.insert(file);
        if (!saveImageFile(trimmed, outDir + "/" + file, 100, err)) return false;
        QJsonObject o{{"name", u.name}, {"file", file}, {"z", u.z},
                      {"trim", QJsonObject{{"x", bbox.x()}, {"y", bbox.y()},
                                           {"w", bbox.width()}, {"h", bbox.height()}}},
                      {"origin_offset", QJsonObject{{"x", origin.x() - bbox.x()},
                                                    {"y", origin.y() - bbox.y()}}},
                      {"markers", markersJson(doc, allMarkers, bbox.topLeft())}};
        if (!u.variantGroup.isEmpty()) {
            o["variant_group"] = u.variantGroup;
            o["variant_option"] = u.variantOption;
        }
        QJsonArray islArr;
        std::function<void(const QVector<Node> &)> collectIslands =
            [&](const QVector<Node> &ns) {
                for (auto &n : ns) {
                    for (auto &i : n.islands) {
                        QJsonObject io{{"layer", n.name},
                                       {"x", i.x}, {"y", i.y},
                                       {"w", i.w}, {"h", i.h}};
                        if (!i.contour.isEmpty()) {
                            QJsonArray pts;
                            for (auto &pt : i.contour) {
                                QPointF q = n.transform().map(
                                    QPointF(i.x + pt.x(), i.y + pt.y())) - bbox.topLeft();
                                pts.append(QJsonArray{q.x(), q.y()});
                            }
                            io["contour"] = pts;
                        }
                        islArr.append(io);
                    }
                    collectIslands(n.children);
                }
            };
        collectIslands(u.nodes);
        if (!islArr.isEmpty()) o["islands"] = islArr;
        unitArr.append(o);
    }
    QJsonObject manifest{{"name", doc.name}, {"width", doc.w}, {"height", doc.h},
                         {"origin", QJsonObject{{"x", origin.x()}, {"y", origin.y()}}},
                         {"units", unitArr}};
    QJsonArray vg;
    for (auto &g : root->variantGroups)
        vg.append(QJsonObject{{"name", g.name}, {"options", QJsonArray::fromStringList(g.options)}, {"default", g.def}});
    manifest["variant_groups"] = vg;
    QJsonArray cl;
    for (auto &c : root->clips)
        cl.append(QJsonObject{{"name", c.name}, {"start", c.start}, {"end", c.end}, {"fps", c.fps}, {"mode", c.mode}});
    manifest["clips"] = cl;
    manifest["stamps"] = stampExportJson(doc)["stamps"];
    QJsonObject data = exportDataJson(doc, outlineText);
    manifest["texts"] = data["texts"];
    manifest["shapes"] = data["shapes"];
    manifest["fonts"] = data["fonts"];
    manifest["models"] = data["models"];
    manifest["primitives"] = data["primitives"];
    manifest["fills"] = data["fills"];
    if (!doc.palette.isEmpty())
        manifest["palette"] = QJsonArray::fromStringList(doc.palette);
    if (data.contains("perspectives")) manifest["perspectives"] = data["perspectives"];
    QFile mf(outDir + "/manifest.json");
    if (!mf.open(QIODevice::WriteOnly)) { if (err) *err = "cannot write manifest.json"; return false; }
    mf.write(QJsonDocument(manifest).toJson(QJsonDocument::Indented));
    if (manifestOut) *manifestOut = manifest;
    return true;
}
QJsonObject stampExportJson(Document &doc) {
    QJsonArray stamps;
    for (auto &sym : doc.symbols) {
        std::function<void(const QVector<Node> &)> walk = [&](const QVector<Node> &nodes) {
            for (auto &n : nodes) {
                if (n.type == "stamp") {
                    QJsonArray pls;
                    for (auto &pl : n.placements) {
                        QString sid = pl.symbolId.isEmpty() ? n.symbolId : pl.symbolId;
                        const Symbol *t = doc.symbol(sid);
                        pls.append(QJsonObject{
                            {"symbol", t ? t->name : sid},
                            {"cell", QJsonArray{pl.cellX, pl.cellY}},
                            {"x", pl.useCell ? pl.cellX * n.gridW + n.x : pl.x + n.x},
                            {"y", pl.useCell ? pl.cellY * n.gridH + n.y : pl.y + n.y},
                            {"flip", QJsonArray{pl.flipX, pl.flipY}},
                            {"rotation", pl.rotation},
                            {"variant", pl.variant}});
                    }
                    stamps.append(QJsonObject{{"layer", n.name}, {"in_symbol", sym.name},
                                               {"grid", QJsonArray{n.gridW, n.gridH}},
                                               {"placements", pls}});
                }
                walk(n.children);
            }
        };
        walk(sym.nodes);
    }
    return {{"stamps", stamps}};
}

// ---- fonts poll / export data / SVG subset ----
QJsonObject fontsJson(Document &doc) {
    QJsonArray out;
    for (auto v : doc.manifest()["fonts"].toArray()) {
        QJsonObject fr = v.toObject();
        Node probe;
        probe.type = "text";
        probe.fontFamily = fr.value("family").toString();
        probe.fontStyle = fr.value("style").toString("Regular");
        probe.fontPath = fr.value("path").toString();
        probe.fontHash = fr.value("hash").toString();
        for (auto f : fr.value("fallbacks").toArray()) probe.fontFallbacks.append(f.toString());
        FontResolution r = resolveFont(doc, probe);
        fr["status"] = r.status;
        fr["missing"] = r.missing;
        fr["family_used"] = r.familyUsed;
        if (!r.resolvedPath.isEmpty()) fr["resolved_path"] = r.resolvedPath;
        if (!probe.fontHash.isEmpty() && !r.resolvedPath.isEmpty())
            fr["hash_mismatch"] = fileSha256(r.resolvedPath) != probe.fontHash;
        out.append(fr);
    }
    return {{"fonts", out}, {"shared_font_dir", sharedFontDir()}};
}
static QJsonArray ptsJson(const QVector<QPointF> &pts, const QTransform &xf,
                          double normW = 0, double normH = 0) {
    QJsonArray a;
    for (auto &pt : pts) {
        QPointF q = xf.map(pt);
        if (normW > 0) a.append(QJsonArray{q.x() / normW, q.y() / normH});
        else a.append(QJsonArray{q.x(), q.y()});
    }
    return a;
}
static QJsonObject rectJson(const QRectF &r) {
    return {{"x", r.x()}, {"y", r.y()}, {"w", r.width()}, {"h", r.height()}};
}
QJsonObject exportDataJson(Document &doc, bool outlineText) {
    QJsonArray texts, shapes, persps, models, prims, fills;
    const Symbol *root = doc.root();
    if (!root) return {{"texts", texts}, {"shapes", shapes}, {"fonts", QJsonArray()},
                       {"models", models}, {"primitives", prims}, {"fills", fills}};
    std::function<void(const Symbol &, const QTransform &,
                       const QMap<QString, QString> &, int, int)> walk =
        [&](const Symbol &sym, const QTransform &acc,
            const QMap<QString, QString> &choices, int frame, int depth) {
        if (depth > MAX_DEPTH) return;
        for (auto &node : sym.nodes) {
            if (!node.visible || node.exportMode == "omit") continue;
            if (node.frame >= 0 && frame >= 0 && node.frame != frame) continue;
            if (!node.variantGroup.isEmpty()) {
                QString chosen = choices.value(node.variantGroup,
                                               variantDefault(sym, node.variantGroup));
                if (!chosen.isEmpty() && chosen != node.variantOption) continue;
            }
            QTransform xf = node.transform() * acc; // Qt: left applied first
            QTransform nodeXf = xf;
            if (node.hasPersp && node.perspCorners.size() == 4) {
                nodeXf = perspTransform(nodeLocalBounds(doc, node), node.perspCorners) * xf;
                persps.append(QJsonObject{
                    {"name", node.name}, {"type", node.type},
                    {"corners", ptsJson(node.perspCorners, xf)},
                    {"tilt_x", node.tiltX}, {"tilt_y", node.tiltY},
                    {"distance", node.perspDist}});
            }
            if (node.type == "text") {
                QJsonObject layout = node.textLayout.isEmpty() ? layoutText(doc, node)
                                                               : node.textLayout;
                QJsonObject lb = layout["bounds"].toObject();
                QRectF bounds(lb["x"].toDouble(), lb["y"].toDouble(),
                              lb["w"].toDouble(), lb["h"].toDouble());
                QVector<QPointF> corners = {bounds.topLeft(), bounds.topRight(),
                                            bounds.bottomRight(), bounds.bottomLeft()};
                QPolygonF poly;
                for (auto &c : corners) poly.append(nodeXf.map(c));
                FontResolution fr = resolveFont(doc, node);
                QJsonArray lineTexts;
                double firstBaseline = lb["y"].toDouble();
                bool first = true;
                for (auto lv : layout["lines"].toArray()) {
                    QJsonObject l = lv.toObject();
                    lineTexts.append(l["text"].toString());
                    if (first) {
                        firstBaseline = lb["y"].toDouble() + l["baseline"].toDouble();
                        first = false;
                    }
                }
                QPointF anchorPt = nodeXf.map(QPointF(0, 0));
                QPointF basePt = nodeXf.map(QPointF(lb["x"].toDouble(), firstBaseline));
                QJsonObject font{{"family", node.fontFamily}, {"style", node.fontStyle},
                                 {"status", fr.status}, {"missing", fr.missing},
                                 {"family_used", fr.familyUsed}};
                if (!node.fontPath.isEmpty()) font["path"] = node.fontPath;
                if (!node.fontHash.isEmpty()) font["hash"] = node.fontHash;
                if (!node.fontFallbacks.isEmpty())
                    font["fallbacks"] = QJsonArray::fromStringList(node.fontFallbacks);
                QJsonObject entry{
                    {"name", node.name}, {"text", node.text}, {"font", font},
                    {"font_size", node.fontSize}, {"letter_spacing", node.letterSpacing},
                    {"line_height", node.lineHeight}, {"align", node.align},
                    {"color", node.textColor}, {"anchor", node.anchor},
                    {"position", QJsonObject{{"x", anchorPt.x()}, {"y", anchorPt.y()}}},
                    {"baseline", QJsonObject{{"x", basePt.x()}, {"y", basePt.y()}}},
                    {"bounds", rectJson(poly.boundingRect())},
                    {"corners", ptsJson(corners, nodeXf)},
                    {"line_breaks", lineTexts}, {"layout", layout},
                    {"export", node.exportMode}};
                if (node.hasPersp)
                    entry["perspective"] = QJsonObject{
                        {"corners", ptsJson(node.perspCorners, xf)},
                        {"tilt_x", node.tiltX}, {"tilt_y", node.tiltY},
                        {"distance", node.perspDist}};
                if (outlineText) {
                    // explicit opt-in only: glyph outlines, not default storage
                    QPainterPath path;
                    for (auto lv : layout["lines"].toArray()) {
                        QJsonObject l = lv.toObject();
                        path.addText(lb["x"].toDouble() + l["x"].toDouble(),
                                     lb["y"].toDouble() + l["baseline"].toDouble(),
                                     fr.font, l["text"].toString());
                    }
                    QJsonArray polys;
                    for (auto &sub : path.toSubpathPolygons()) {
                        QVector<QPointF> pts(sub.begin(), sub.end());
                        polys.append(ptsJson(pts, nodeXf));
                    }
                    entry["outline"] = polys;
                }
                texts.append(entry);
            } else if (node.type == "shape") {
                QVector<QPointF> pts = node.shapePoints;
                if (pts.isEmpty()) {
                    QRectF b(0, 0, node.shapeW, node.shapeH);
                    pts = {b.topLeft(), b.topRight(), b.bottomRight(), b.bottomLeft()};
                }
                QPolygonF poly;
                for (auto &pt : pts) poly.append(nodeXf.map(pt));
                QJsonObject entry{
                    {"name", node.name}, {"kind", node.shapeKind},
                    {"tag", node.semanticTag},
                    {"points", ptsJson(pts, nodeXf)},
                    {"points_normalized", ptsJson(pts, nodeXf, doc.w, doc.h)},
                    {"bounds", rectJson(poly.boundingRect())},
                    {"mode", node.shapeMode}, {"fill", node.fill},
                    {"outline", node.shapeStroke},
                    {"outline_w", node.shapeStrokeW}, {"export", node.exportMode}};
                if (!node.fill2.isEmpty()) entry["fill2"] = node.fill2;
                if (node.shapeKind == "rounded") entry["radius"] = node.cornerRadius;
                if (!node.shapeCtrls.isEmpty())
                    entry["ctrls"] = ptsJson(node.shapeCtrls, nodeXf);
                if (node.hasPersp)
                    entry["perspective"] = QJsonObject{
                        {"corners", ptsJson(node.perspCorners, xf)},
                        {"tilt_x", node.tiltX}, {"tilt_y", node.tiltY},
                        {"distance", node.perspDist}};
                shapes.append(entry);
            } else if (node.type == "model") {
                ModelInfo mi = modelInfo(doc, node);
                QRectF lb = modelLocalBounds(node);
                QVector<QPointF> corners = {lb.topLeft(), lb.topRight(),
                                            lb.bottomRight(), lb.bottomLeft()};
                QPolygonF poly;
                for (auto &c : corners) poly.append(nodeXf.map(c));
                QJsonObject entry{
                    {"name", node.name},
                    {"model", QJsonObject{{"path", node.modelPath},
                                          {"hash", node.modelHash},
                                          {"status", mi.status},
                                          {"format", mi.format},
                                          {"missing", mi.missing},
                                          {"hash_mismatch", mi.hashMismatch}}},
                    {"camera", cameraJson(node)},
                    {"light", QJsonObject{{"yaw", node.lightYaw},
                                          {"pitch", node.lightPitch},
                                          {"intensity", node.lightIntensity},
                                          {"ambient", node.ambient}}},
                    {"size", QJsonArray{node.modelW, node.modelH}},
                    {"bounds", rectJson(poly.boundingRect())},
                    {"corners", ptsJson(corners, nodeXf)},
                    {"triangles", mi.triCount}, {"vertices", mi.vertexCount},
                    {"bounds3d", QJsonObject{
                        {"min", QJsonArray{mi.boundsMin.x(), mi.boundsMin.y(), mi.boundsMin.z()}},
                        {"max", QJsonArray{mi.boundsMax.x(), mi.boundsMax.y(), mi.boundsMax.z()}}}},
                    {"export", node.exportMode}};
                if (!mi.unsupported.isEmpty())
                    entry["unsupported"] = QJsonArray::fromStringList(mi.unsupported);
                if (node.hasPersp)
                    entry["perspective"] = QJsonObject{
                        {"corners", ptsJson(node.perspCorners, xf)},
                        {"tilt_x", node.tiltX}, {"tilt_y", node.tiltY},
                        {"distance", node.perspDist}};
                models.append(entry);
            } else if (node.type == "primitive") {
                QRectF lb = primitiveLocalBounds(node);
                QVector<QPointF> corners = {lb.topLeft(), lb.topRight(),
                                            lb.bottomRight(), lb.bottomLeft()};
                QPolygonF poly;
                for (auto &c : corners) poly.append(nodeXf.map(c));
                QJsonObject entry{
                    {"name", node.name}, {"kind", node.primKind},
                    {"prim_size", QJsonArray{node.primW, node.primH, node.primD}},
                    {"color", node.primColor},
                    {"face_colors", QJsonArray::fromStringList(node.faceColors)},
                    {"flipped", node.primFlipped},
                    {"hide_front", node.primHideFront},
                    {"edges", node.primEdges}, {"smooth", node.primSmooth},
                    {"segments", node.primSegments}, {"rings", node.primRings},
                    {"camera", cameraJson(node)},
                    {"light", QJsonObject{{"yaw", node.lightYaw},
                                          {"pitch", node.lightPitch},
                                          {"intensity", node.lightIntensity},
                                          {"ambient", node.ambient}}},
                    {"size", QJsonArray{node.modelW, node.modelH}},
                    {"bounds", rectJson(poly.boundingRect())},
                    {"corners", ptsJson(corners, nodeXf)},
                    {"triangles", primitiveTriCount(node)},
                    {"export", node.exportMode}};
                if (node.hasPersp)
                    entry["perspective"] = QJsonObject{
                        {"corners", ptsJson(node.perspCorners, xf)},
                        {"tilt_x", node.tiltX}, {"tilt_y", node.tiltY},
                        {"distance", node.perspDist}};
                prims.append(entry);
            } else if (node.type == "fill") {
                QRectF lb = fillLocalBounds(node);
                QVector<QPointF> corners = {lb.topLeft(), lb.topRight(),
                                            lb.bottomRight(), lb.bottomLeft()};
                QPolygonF poly;
                for (auto &c : corners) poly.append(nodeXf.map(c));
                QJsonObject entry{
                    {"name", node.name}, {"color", node.fill},
                    {"bounds", rectJson(poly.boundingRect())},
                    {"corners", ptsJson(corners, nodeXf)},
                    {"size", QJsonArray{node.shapeW, node.shapeH}},
                    {"export", node.exportMode}};
                if (!node.fill2.isEmpty()) entry["fill2"] = node.fill2;
                if (node.hasPersp)
                    entry["perspective"] = QJsonObject{
                        {"corners", ptsJson(node.perspCorners, xf)},
                        {"tilt_x", node.tiltX}, {"tilt_y", node.tiltY},
                        {"distance", node.perspDist}};
                fills.append(entry);
            } else if (node.type == "group") {
                Symbol tmp; tmp.w = sym.w; tmp.h = sym.h; tmp.nodes = node.children;
                tmp.variantGroups = sym.variantGroups;
                walk(tmp, nodeXf, choices, frame, depth + 1);
            } else if (node.type == "instance") {
                const Symbol *target = doc.symbol(node.symbolId);
                if (target) {
                    int f = node.clipName.isEmpty() ? frame : clipFrameAbs(*target, node);
                    walk(*target, nodeXf, node.variantChoices, f, depth + 1);
                }
            }
        }
    };
    walk(*root, QTransform(), {}, -1, 0);
    QJsonObject out{{"texts", texts}, {"shapes", shapes},
                    {"fonts", fontsJson(doc)["fonts"]}, {"models", models},
                    {"primitives", prims}, {"fills", fills}};
    if (!persps.isEmpty()) out["perspectives"] = persps;
    return out;
}
static QString xmlEscape(const QString &s) {
    QString o = s;
    o.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;")
     .replace('"', "&quot;");
    return o;
}
bool exportSvg(Document &doc, const QString &outPath, bool outlineText, QString *err) {
    QJsonObject data = exportDataJson(doc, outlineText);
    QString svg = QString("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%1\" "
                          "height=\"%2\" viewBox=\"0 0 %1 %2\">\n").arg(doc.w).arg(doc.h);
    for (auto v : data["shapes"].toArray()) {
        QJsonObject sh = v.toObject();
        QString pts;
        for (auto pv : sh["points"].toArray()) {
            QJsonArray pt = pv.toArray();
            pts += QString("%1,%2 ").arg(pt[0].toDouble(), 0, 'f', 2)
                                      .arg(pt[1].toDouble(), 0, 'f', 2);
        }
        QString kind = sh["kind"].toString();
        QString tag = (kind == "polyline" || kind == "path") ? "polyline" : "polygon";
        QString mode = sh["mode"].toString("both");
        svg += QString("<%1 points=\"%2\" fill=\"%3\" stroke=\"%4\" stroke-width=\"%5\" "
                       "data-tag=\"%6\" data-name=\"%7\"/>\n")
                   .arg(tag, pts.trimmed(),
                        mode == "outline" || sh["fill"].toString() == "none"
                            ? "none" : sh["fill"].toString(),
                        mode == "filled" ? "none" : sh["outline"].toString())
                   .arg(sh["outline_w"].toDouble())
                   .arg(xmlEscape(sh["tag"].toString()), xmlEscape(sh["name"].toString()));
    }
    for (auto v : data["texts"].toArray()) {
        QJsonObject t = v.toObject();
        if (outlineText && t.contains("outline")) {
            for (auto pv : t["outline"].toArray()) {
                QString pts;
                for (auto ptv : pv.toArray()) {
                    QJsonArray pt = ptv.toArray();
                    pts += QString("%1,%2 ").arg(pt[0].toDouble(), 0, 'f', 2)
                                              .arg(pt[1].toDouble(), 0, 'f', 2);
                }
                svg += QString("<polygon points=\"%1\" fill=\"%2\"/>\n")
                           .arg(pts.trimmed(), t["color"].toString());
            }
            continue;
        }
        QJsonObject base = t["baseline"].toObject();
        QJsonObject font = t["font"].toObject();
        svg += QString("<text x=\"%1\" y=\"%2\" font-family=\"%3\" font-size=\"%4\" "
                       "fill=\"%5\" data-name=\"%6\">%7</text>\n")
                   .arg(base["x"].toDouble(), 0, 'f', 2)
                   .arg(base["y"].toDouble(), 0, 'f', 2)
                   .arg(xmlEscape(font["family"].toString()))
                   .arg(t["font_size"].toDouble())
                   .arg(t["color"].toString(), xmlEscape(t["name"].toString()),
                        xmlEscape(t["text"].toString()));
    }
    svg += "</svg>\n";
    QFile f(outPath);
    if (!f.open(QIODevice::WriteOnly)) { if (err) *err = "cannot write " + outPath; return false; }
    f.write(svg.toUtf8());
    return true;
}
static QMap<QString, QString> svgAttrs(const QXmlStreamAttributes &attrs) {
    QMap<QString, QString> m;
    for (auto &a : attrs) m[a.name().toString()] = a.value().toString();
    for (auto &decl : m.value("style").split(';')) {
        auto kv = decl.split(':');
        if (kv.size() == 2) m[kv[0].trimmed()] = kv[1].trimmed();
    }
    return m;
}
static QVector<double> svgNumbers(const QString &s) {
    QVector<double> out;
    QRegularExpression re("-?\\d*\\.?\\d+(?:[eE][-+]?\\d+)?");
    auto it = re.globalMatch(s);
    while (it.hasNext()) out.append(it.next().captured().toDouble());
    return out;
}
static QTransform svgTransform(const QString &s) {
    QTransform xf;
    QRegularExpression re("(translate|scale|rotate|matrix)\\s*\\(([^)]*)\\)");
    auto it = re.globalMatch(s);
    while (it.hasNext()) {
        auto m = it.next();
        QVector<double> n = svgNumbers(m.captured(2));
        QString fn = m.captured(1);
        if (fn == "translate" && n.size() >= 1)
            xf = QTransform::fromTranslate(n[0], n.value(1)) * xf;
        else if (fn == "scale" && n.size() >= 1)
            xf = QTransform::fromScale(n[0], n.size() > 1 ? n[1] : n[0]) * xf;
        else if (fn == "rotate" && n.size() >= 1) {
            QTransform r;
            if (n.size() >= 3) r.translate(n[1], n[2]);
            r.rotate(n[0]);
            if (n.size() >= 3) r.translate(-n[1], -n[2]);
            xf = r * xf;
        } else if (fn == "matrix" && n.size() >= 6)
            xf = QTransform(n[0], n[1], n[2], n[3], n[4], n[5]) * xf;
    }
    return xf;
}
bool importSvg(Document &doc, Symbol &sym, const QString &path, QString *err,
               QJsonObject *report) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) { if (err) *err = "cannot open " + path; return false; }
    QXmlStreamReader xml(&f);
    QVector<QTransform> stack{QTransform()};
    QMap<QString, QPair<QString, QString>> gradients;
    QString curGradient;
    QStringList skipped;
    int added = 0;
    auto applyPaint = [&skipped](Node &n, const QMap<QString, QString> &a,
                         const QMap<QString, QPair<QString, QString>> &grads) {
        QString fill = a.value("fill", "#000000");
        if (fill.startsWith("url(#")) {
            QString id = fill.mid(5, fill.indexOf(')') - 5);
            if (grads.contains(id)) { n.fill = grads[id].first; n.fill2 = grads[id].second; }
            else n.fill = "#000000";
        } else n.fill = fill;
        n.shapeStroke = a.value("stroke", "none");
        n.shapeStrokeW = a.value("stroke-width", "1").toDouble();
        bool noFill = n.fill.isEmpty() || n.fill == "none";
        bool noOutline = n.shapeStroke.isEmpty() || n.shapeStroke == "none" ||
                         n.shapeStrokeW <= 0;
        n.shapeMode = noFill ? "outline" : noOutline ? "filled" : "both";
        // line styles are dropped: shapes are filled/outline/both only
        for (auto &attr : {"stroke-dasharray", "stroke-linecap", "stroke-linejoin"})
            if (a.contains(attr) && !skipped.contains(attr)) skipped.append(attr);
        if (a.contains("data-tag")) n.semanticTag = a["data-tag"];
        if (n.semanticTag != "none") n.exportMode = "data";
    };
    while (!xml.atEnd()) {
        auto tok = xml.readNext();
        if (tok == QXmlStreamReader::StartElement) {
            QString el = xml.name().toString();
            auto a = svgAttrs(xml.attributes());
            QTransform xf = svgTransform(a.value("transform")) * stack.last();
            if (el == "svg" || el == "g" || el == "defs") { stack.append(xf); continue; }
            if (el == "linearGradient") { curGradient = a.value("id"); stack.append(xf); continue; }
            if (el == "stop") {
                QString color = a.value("stop-color", "#000000");
                auto &g = gradients[curGradient];
                if (g.first.isEmpty()) g.first = color; else g.second = color;
                continue;
            }
            Node n;
            n.id = newId();
            n.name = a.value("data-name", a.value("id", el + QString::number(added + 1)));
            bool ok = true;
            if (el == "rect" || el == "circle" || el == "ellipse") {
                n.type = "shape";
                double x, y, w, h;
                if (el == "rect") {
                    x = a.value("x").toDouble(); y = a.value("y").toDouble();
                    w = a.value("width").toDouble(); h = a.value("height").toDouble();
                    double rx = a.value("rx").toDouble();
                    n.shapeKind = rx > 0 ? "rounded" : "rect";
                    n.cornerRadius = rx;
                } else {
                    double rx = el == "circle" ? a.value("r").toDouble()
                                               : a.value("rx").toDouble();
                    double ry = el == "circle" ? rx : a.value("ry").toDouble();
                    x = a.value("cx").toDouble() - rx; y = a.value("cy").toDouble() - ry;
                    w = rx * 2; h = ry * 2;
                    n.shapeKind = "ellipse";
                }
                n.shapeW = w; n.shapeH = h;
                QPointF tl = xf.map(QPointF(x, y));
                n.x = tl.x(); n.y = tl.y();
                n.scaleX = std::sqrt(xf.m11() * xf.m11() + xf.m12() * xf.m12());
                n.scaleY = std::sqrt(xf.m21() * xf.m21() + xf.m22() * xf.m22());
                n.rotation = std::atan2(xf.m12(), xf.m11()) * 180.0 / M_PI;
                applyPaint(n, a, gradients);
            } else if (el == "polygon" || el == "polyline" || el == "line") {
                n.type = "shape";
                n.shapeKind = el == "line" ? "polyline" : el;
                QVector<double> nums = el == "line"
                    ? QVector<double>{a.value("x1").toDouble(), a.value("y1").toDouble(),
                                      a.value("x2").toDouble(), a.value("y2").toDouble()}
                    : svgNumbers(a.value("points"));
                for (int i = 0; i + 1 < nums.size(); i += 2)
                    n.shapePoints.append(xf.map(QPointF(nums[i], nums[i + 1])));
                applyPaint(n, a, gradients);
                if (el != "polygon" && n.fill == "#000000" && !a.contains("fill"))
                    n.fill = "none";
            } else if (el == "path") {
                n.type = "shape";
                n.shapeKind = "path";
                QString d = a.value("d");
                QRegularExpression re("([MLHVCQZmlhvcqz])|(-?\\d*\\.?\\d+(?:[eE][-+]?\\d+)?)");
                QVector<QPair<QString, double>> toks;
                auto it = re.globalMatch(d);
                while (it.hasNext()) {
                    auto m = it.next();
                    if (!m.captured(1).isEmpty()) toks.append({m.captured(1), 0});
                    else toks.append({{}, m.captured(2).toDouble()});
                }
                QPointF cur(0, 0), start(0, 0);
                QString cmd;
                int i = 0;
                auto num = [&]() { return i < toks.size() ? toks[i++].second : 0.0; };
                bool closed = false;
                while (i < toks.size()) {
                    if (!toks[i].first.isEmpty()) { cmd = toks[i].first; i++; }
                    if (cmd.isEmpty()) break;
                    bool rel = cmd[0].isLower();
                    QString c = cmd.toUpper();
                    if (c == "Z") { closed = true; cur = start; cmd.clear(); continue; }
                    if (c == "M" || c == "L") {
                        double x = num(), y = num();
                        QPointF pt = rel ? cur + QPointF(x, y) : QPointF(x, y);
                        if (c == "M") { start = pt; if (n.shapePoints.isEmpty()) n.shapePoints.append(xf.map(pt)); }
                        else n.shapePoints.append(xf.map(pt));
                        cur = pt;
                        if (c == "M") cmd = rel ? "l" : "L";
                    } else if (c == "H") {
                        double x = num();
                        cur.setX(rel ? cur.x() + x : x);
                        n.shapePoints.append(xf.map(cur));
                    } else if (c == "V") {
                        double y = num();
                        cur.setY(rel ? cur.y() + y : y);
                        n.shapePoints.append(xf.map(cur));
                    } else if (c == "C") {
                        QPointF c1(num(), num()), c2(num(), num()), pt(num(), num());
                        if (rel) { c1 += cur; c2 += cur; pt += cur; }
                        n.shapeCtrls.append(xf.map(c1));
                        n.shapeCtrls.append(xf.map(c2));
                        n.shapePoints.append(xf.map(pt));
                        cur = pt;
                    } else if (c == "Q") {
                        QPointF q(num(), num()), pt(num(), num());
                        if (rel) { q += cur; pt += cur; }
                        n.shapeCtrls.append(xf.map(cur + (q - cur) * (2.0 / 3.0)));
                        n.shapeCtrls.append(xf.map(pt + (q - pt) * (2.0 / 3.0)));
                        n.shapePoints.append(xf.map(pt));
                        cur = pt;
                    } else break;
                }
                if (closed && n.shapeCtrls.isEmpty()) n.shapeKind = "polygon";
                applyPaint(n, a, gradients);
            } else if (el == "text") {
                n.type = "text";
                n.text = xml.readElementText();
                n.fontFamily = a.value("font-family", "DejaVu Sans");
                n.fontSize = a.value("font-size", "48").toDouble();
                n.textColor = a.value("fill", "#1e1e1e");
                QPointF pt = xf.map(QPointF(a.value("x").toDouble(),
                                             a.value("y").toDouble()));
                n.x = pt.x(); n.y = pt.y();
                refreshTextLayout(doc, n);
                // SVG y is baseline; shift so baseline lands there
                QJsonObject lb = n.textLayout["bounds"].toObject();
                double ascent = n.textLayout["ascent"].toDouble();
                n.y -= lb["y"].toDouble() + ascent;
                if (n.name.startsWith("text")) n.name = "text";
            } else {
                ok = false;
                if (!skipped.contains(el)) skipped.append(el);
                stack.append(xf);
                continue;
            }
            if (ok) { sym.nodes.append(n); added++; }
        } else if (tok == QXmlStreamReader::EndElement) {
            if (stack.size() > 1) stack.removeLast();
        }
    }
    if (xml.hasError() && added == 0) {
        if (err) *err = "svg parse: " + xml.errorString();
        return false;
    }
    if (report) *report = {{"added", added},
                           {"skipped", QJsonArray::fromStringList(skipped)}};
    return true;
}


// ---- workspace / session (QSettings, never in the .ppaint) ----

// ---- drop popup dispatch ----
QString dropCategory(const QString &path) {
    QString ext = QFileInfo(path).suffix().toLower();
    if (ext == "ppaint") return "ppaint";
    if (ext == "svg") return "svg";
    if (QStringList{"png", "jpg", "jpeg", "webp", "avif", "jxl", "gif", "bmp",
                    "tif", "tiff"}.contains(ext))
        return "image";
    if (QStringList{"ttf", "otf", "ttc", "woff", "woff2"}.contains(ext)) return "font";
    if (QStringList{"glb", "gltf", "obj"}.contains(ext)) return "model";
    if (QStringList{"gpl", "ase", "json"}.contains(ext)) return "palette";
    return "unknown";
}
QStringList dropActions(const QString &category, const DropContext &ctx) {
    if (category == "image") {
        QStringList a{"kitbash", "kitbash-linked", "new-tab"};
        if (ctx.hasSelectedRaster) a += QStringList{"replace", "mask"};
        a.append("symbol");
        return a;
    }
    if (category == "ppaint") return {"open-tab", "import-symbols"};
    if (category == "svg") return {"svg-shapes", "kitbash", "new-tab"};
    if (category == "font") {
        QStringList a;
        if (ctx.hasSelectedText) a.append("link-font");
        a.append("shared-font");
        return a;
    }
    if (category == "model") return {"model-here", "new-tab"};
    if (category == "palette") return {"load-palette"};
    return {};
}
QString dropActionLabel(const QString &action) {
    static const QMap<QString, QString> labels{
        {"kitbash", "Kitbash here"}, {"kitbash-linked", "Kitbash linked"},
        {"new-tab", "New tab"}, {"replace", "Replace selected source"},
        {"mask", "Set as mask of selected"}, {"symbol", "Make symbol here"},
        {"open-tab", "Open tab"}, {"import-symbols", "Import symbols here"},
        {"svg-shapes", "Import shapes here"}, {"link-font", "Link for selected text"},
        {"shared-font", "Add to shared fonts"}, {"model-here", "Add model here"},
        {"load-palette", "Load palette"}};
    return labels.value(action, action);
}
QJsonObject dropPlanJson(const QStringList &files, const DropContext &ctx) {
    QJsonArray groups;
    QMap<QString, QStringList> byCat;
    QStringList order;
    for (auto &f : files) {
        QString c = dropCategory(f);
        if (!byCat.contains(c)) order.append(c);
        byCat[c].append(f);
    }
    for (auto &c : order) {
        QJsonArray acts;
        for (auto &a : dropActions(c, ctx))
            acts.append(QJsonObject{{"action", a}, {"label", dropActionLabel(a)}});
        groups.append(QJsonObject{{"category", c},
                                  {"files", QJsonArray::fromStringList(byCat[c])},
                                  {"count", int(byCat[c].size())},
                                  {"actions", acts}});
    }
    return {{"groups", groups}};
}
QStringList parsePaletteFile(const QString &path, QString *err) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = "cannot open " + path;
        return {};
    }
    QByteArray data = f.readAll();
    QString ext = QFileInfo(path).suffix().toLower();
    QStringList out;
    auto addHex = [&](const QString &hex) {
        QColor c(hex);
        if (c.isValid() && !out.contains(c.name(QColor::HexArgb)))
            out.append(c.name(QColor::HexArgb));
    };
    if (ext == "gpl") { // GIMP palette: "R G B name" lines
        for (auto &line : QString::fromUtf8(data).split('\n')) {
            auto parts = line.trimmed().split(QRegularExpression("\\s+"));
            if (parts.size() >= 3) {
                bool ok1, ok2, ok3;
                int r = parts[0].toInt(&ok1), g = parts[1].toInt(&ok2),
                    b = parts[2].toInt(&ok3);
                if (ok1 && ok2 && ok3 && r <= 255 && g <= 255 && b <= 255)
                    addHex(QColor(r, g, b).name(QColor::HexArgb));
            }
        }
    } else if (ext == "json") {
        QJsonDocument jd = QJsonDocument::fromJson(data);
        std::function<void(const QJsonValue &)> walk = [&](const QJsonValue &v) {
            if (v.isString()) {
                QString s = v.toString().trimmed();
                if (s.startsWith('#') && (s.size() == 7 || s.size() == 9)) addHex(s);
            } else if (v.isArray()) {
                for (auto e : v.toArray()) walk(e);
            } else if (v.isObject()) {
                for (auto e : v.toObject()) walk(e);
            }
        };
        walk(jd.isArray() ? QJsonValue(jd.array()) : QJsonValue(jd.object()));
    } else {
        if (err) *err = "palette format not supported: ." + ext + " (gpl/json only)";
        return {};
    }
    if (out.isEmpty() && err) *err = "no colours found in " + path;
    return out;
}
int importSymbolsFrom(Document &doc, Document &other, QString *err) {
    // copy referenced tiles/blobs across (content-addressed: same hashes)
    for (auto &h : other.referencedTiles()) {
        if (doc.tiles.cache.contains(h) || doc.tiles.inFile.contains(h)) continue;
        QImage t = other.tiles.get(h);
        if (!t.isNull()) doc.tiles.insert(h, t);
    }
    for (auto &h : other.referencedBlobs()) {
        if (doc.blobs.has(h)) continue;
        QByteArray b = other.blobs.get(h);
        if (!b.isEmpty()) doc.blobs.put(b, other.blobs.formats.value(h));
    }
    QMap<QString, QString> remap; // other symbol id -> new id here
    for (auto &s : other.symbols) remap[s.id] = newId();
    int count = 0;
    for (auto &s : other.symbols) {
        Symbol copy = s;
        copy.id = remap[s.id];
        copy.name = uniqueSymbolName(doc, s.id == other.rootId && !other.name.isEmpty()
                                             ? other.name : s.name);
        std::function<void(QVector<Node> &)> fix = [&](QVector<Node> &nodes) {
            for (auto &n : nodes) {
                n.id = newId();
                if (remap.contains(n.symbolId)) n.symbolId = remap[n.symbolId];
                for (auto &pl : n.placements)
                    if (remap.contains(pl.symbolId)) pl.symbolId = remap[pl.symbolId];
                fix(n.children);
            }
        };
        fix(copy.nodes);
        doc.symbols.append(copy);
        count++;
    }
    if (count == 0 && err) *err = "no symbols in other document";
    return count;
}
bool linkFontFile(Document &doc, Node &node, const QString &path, QString *err) {
    if (node.type != "text") { if (err) *err = "selected node is not text"; return false; }
    if (!QFile::exists(path)) { if (err) *err = "font file missing: " + path; return false; }
    node.fontHash = fileSha256(path);
    QString abs = QFileInfo(path).absoluteFilePath();
    if (!doc.filePath.isEmpty()) {
        QString rel = QFileInfo(doc.filePath).absoluteDir().relativeFilePath(abs);
        node.fontPath = rel.startsWith("../..") ? abs : rel;
    } else node.fontPath = abs;
    QString fam = loadFontFile(abs);
    if (!fam.isEmpty()) node.fontFamily = fam;
    refreshTextLayout(doc, node);
    return true;
}
bool copyFontToShared(const QString &path, QString *err) {
    QString dir = sharedFontDir();
    if (!QDir().mkpath(dir)) { if (err) *err = "cannot create " + dir; return false; }
    QString dst = dir + "/" + QFileInfo(path).fileName();
    if (QFileInfo(path).absoluteFilePath() == QFileInfo(dst).absoluteFilePath())
        return true;
    QFile::remove(dst);
    if (!QFile::copy(path, dst)) {
        if (err) *err = "cannot copy font to " + dst;
        return false;
    }
    return true;
}
bool setMaskFromFile(Document &doc, Node &node, const QString &path, QString *err) {
    QImage mask = loadImageFile(path, err);
    if (mask.isNull()) return false;
    Node tmp; tmp.type = "raster";
    sliceIntoTiles(doc, tmp, mask);
    node.maskTiles = tmp.tiles;
    node.maskEnabled = true;
    node.maskInvert = false;
    return true;
}

QJsonObject Workspace::toJson() const {
    QJsonObject o{{"zoom", zoom}, {"pan", QJsonArray{panX, panY}}, {"fitted", fitted},
                  {"selected", selectedId}, {"tool", tool}, {"brush", brushSize},
                  {"color", color}, {"markers", markers}, {"clip", clipName},
                  {"clip_frame", clipFrame}, {"folded", QJsonArray::fromStringList(folded)}};
    QJsonObject vc;
    for (auto it = variantChoices.begin(); it != variantChoices.end(); ++it) vc[it.key()] = it.value();
    o["variant_choices"] = vc;
    return o;
}
Workspace Workspace::fromJson(const QJsonObject &o) {
    Workspace ws;
    ws.zoom = o["zoom"].toDouble(1);
    QJsonArray pan = o["pan"].toArray();
    if (pan.size() == 2) { ws.panX = pan[0].toDouble(); ws.panY = pan[1].toDouble(); }
    ws.fitted = o["fitted"].toBool(false);
    ws.selectedId = o["selected"].toString();
    ws.tool = o["tool"].toString("move");
    ws.brushSize = o["brush"].toDouble(24);
    ws.color = o["color"].toString("#1e1e1e");
    ws.markers = o["markers"].toBool(true);
    ws.clipName = o["clip"].toString();
    ws.clipFrame = o["clip_frame"].toInt(0);
    for (auto v : o["folded"].toArray()) ws.folded.append(v.toString());
    QJsonObject vc = o["variant_choices"].toObject();
    for (auto it = vc.begin(); it != vc.end(); ++it) ws.variantChoices[it.key()] = it.value().toString();
    return ws;
}
QString workspaceKey(const QString &filePath, const QString &symbolId) {
    QString abs = QFileInfo(filePath).absoluteFilePath();
    return sha256Hex((abs + "|" + symbolId).toUtf8()).left(32);
}
bool saveWorkspace(const QString &key, const Workspace &ws) {
    QSettings st;
    st.setValue("workspace/" + key,
                QString::fromUtf8(QJsonDocument(ws.toJson()).toJson(QJsonDocument::Compact)));
    st.sync();
    return st.status() == QSettings::NoError;
}
bool loadWorkspace(const QString &key, Workspace &ws) {
    QSettings st;
    QString v = st.value("workspace/" + key).toString();
    if (v.isEmpty()) return false;
    ws = Workspace::fromJson(QJsonDocument::fromJson(v.toUtf8()).object());
    return true;
}
void saveSessionTabs(const QStringList &entries, int current) {
    QSettings st;
    st.setValue("session/tabs", entries);
    st.setValue("session/current", current);
    st.sync();
}
QStringList loadSessionTabs(int *current) {
    QSettings st;
    if (current) *current = st.value("session/current", 0).toInt();
    return st.value("session/tabs").toStringList();
}

} // namespace pp
