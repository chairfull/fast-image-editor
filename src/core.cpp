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
#include <algorithm>
#include <cmath>
#include <functional>
#include <cstring>
#include <dlfcn.h>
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
    return {};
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
QJsonObject Node::toJson() const {
    QJsonObject o{{"id", id}, {"name", name}, {"type", type}, {"visible", visible},
                  {"opacity", opacity}, {"blend", blend}, {"export", exportMode},
                  {"x", x}, {"y", y}, {"scale", QJsonArray{scaleX, scaleY}},
                  {"rotation", rotation}, {"flip", QJsonArray{flipX, flipY}}, {"frame", frame}};
    if (!tags.isEmpty()) o["tags"] = QJsonArray::fromStringList(tags);
    if (!variantGroup.isEmpty()) { o["variant_group"] = variantGroup; o["variant_option"] = variantOption; }
    if (!filters.isEmpty()) {
        QJsonArray a; for (auto &f : filters) a.append(f.toJson());
        o["filters"] = a;
    }
    if (type == "raster") {
        o["tiles"] = tilesJson(tiles);
        o["content"] = QJsonArray{contentW, contentH};
        if (!sourcePath.isEmpty()) {
            o["source"] = sourcePath; o["source_hash"] = sourceHash; o["linked"] = linked;
        }
        if (!maskTiles.isEmpty()) {
            o["mask_tiles"] = tilesJson(maskTiles);
            o["mask_enabled"] = maskEnabled; o["mask_invert"] = maskInvert;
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
    }
    return o;
}
Node Node::fromJson(const QJsonObject &o) {
    Node n;
    n.id = o["id"].toString(newId()); n.name = o["name"].toString();
    n.type = o["type"].toString("raster");
    n.visible = o["visible"].toBool(true);
    n.opacity = o["opacity"].toDouble(1);
    n.blend = o["blend"].toString("normal");
    n.exportMode = o["export"].toString("inherit");
    for (auto v : o["tags"].toArray()) n.tags.append(v.toString());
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
                  {"tile_size", TILE}};
    QJsonArray a; for (auto &s : symbols) a.append(s.toJson());
    o["symbols"] = a;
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
    doc.symbols.clear();
    for (auto v : o["symbols"].toArray()) doc.symbols.append(Symbol::fromJson(v.toObject()));
    if (!doc.root()) { if (err) *err = "root symbol missing"; return false; }
    return validateDag(doc, err);
}
static void collectTiles(const QVector<Node> &nodes, QSet<QString> &out) {
    for (auto &n : nodes) {
        for (auto &h : n.tiles) out.insert(h);
        for (auto &h : n.maskTiles) out.insert(h);
        collectTiles(n.children, out);
    }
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
QString TileStore::put(const QImage &tileIn) {
    QImage tile = tileIn.convertToFormat(QImage::Format_RGBA8888);
    QByteArray head;
    head.append(QString("%1x%2:").arg(tile.width()).arg(tile.height()).toLatin1());
    QString hash = sha256Hex(head + tileRaw(tile));
    if (!cache.contains(hash)) cache[hash] = tile;
    return hash;
}
static quint32 crc32(const uchar *data, qsizetype len); // defined with format code
QString TileStore::putTemp(const QImage &tileIn) {
    static int counter = 0;
    QString id = QString("tmp:%1").arg(++counter);
    cache[id] = tileIn.convertToFormat(QImage::Format_RGBA8888);
    return id;
}
QImage TileStore::get(const QString &hash) {
    auto it = cache.find(hash);
    if (it != cache.end()) return it.value();
    auto off = fileOffsets.find(hash);
    if (off == fileOffsets.end() || filePath.isEmpty()) return {};
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly) || !f.seek(off->first)) return {};
    QByteArray payload = f.read(off->second);
    if (payload.size() < 68) return {};
    int w = qFromLittleEndian<quint16>((const uchar *)payload.constData() + 64);
    int h = qFromLittleEndian<quint16>((const uchar *)payload.constData() + 66);
    uchar filter = payload.size() > 68 ? uchar(payload[68]) : 0;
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
    cache[hash] = img;
    return img;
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
    int minTx = 0, minTy = 0; bool first = true;
    for (auto it = node.tiles.begin(); it != node.tiles.end(); ++it) {
        QStringList parts = it.key().split(',');
        if (parts.size() != 2) continue;
        int tx = parts[0].toInt(), ty = parts[1].toInt();
        if (first) { minTx = tx; minTy = ty; first = false; }
        else { minTx = qMin(minTx, tx); minTy = qMin(minTy, ty); }
    }
    return {minTx * TILE, minTy * TILE};
}
QImage composeRaster(Document &doc, const Node &node) {
    if (node.tiles.isEmpty()) {
        QImage img(qMax(1, node.contentW), qMax(1, node.contentH), QImage::Format_RGBA8888);
        img.fill(Qt::transparent);
        return img;
    }
    int maxTx = 0, maxTy = 0;
    QPoint off = rasterOffset(node);
    for (auto it = node.tiles.begin(); it != node.tiles.end(); ++it) {
        QStringList parts = it.key().split(',');
        maxTx = qMax(maxTx, parts[0].toInt());
        maxTy = qMax(maxTy, parts[1].toInt());
    }
    int w = (maxTx + 1) * TILE - off.x(), h = (maxTy + 1) * TILE - off.y();
    if (node.contentW > 0) w = qMin(w, node.contentW - off.x());
    if (node.contentH > 0) h = qMin(h, node.contentH - off.y());
    QImage img(qMax(1, w), qMax(1, h), QImage::Format_RGBA8888);
    img.fill(Qt::transparent);
    QPainter p(&img);
    for (auto it = node.tiles.begin(); it != node.tiles.end(); ++it) {
        QStringList parts = it.key().split(',');
        QImage tile = doc.tiles.get(it.value());
        if (!tile.isNull())
            p.drawImage(parts[0].toInt() * TILE - off.x(), parts[1].toInt() * TILE - off.y(), tile);
    }
    p.end();
    if (node.maskEnabled && !node.maskTiles.isEmpty()) {
        QImage mask(img.size(), QImage::Format_RGBA8888);
        mask.fill(node.maskInvert ? Qt::white : Qt::black);
        QPainter mp(&mask);
        for (auto it = node.maskTiles.begin(); it != node.maskTiles.end(); ++it) {
            QStringList parts = it.key().split(',');
            QImage tile = doc.tiles.get(it.value());
            if (!tile.isNull())
                mp.drawImage(parts[0].toInt() * TILE - off.x(), parts[1].toInt() * TILE - off.y(), tile);
        }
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
Node importImageAsLayer(Document &doc, const QString &path, bool linked, QString *err) {
    QImage img = loadImageFile(path, err);
    Node n;
    n.id = newId();
    n.name = QFileInfo(path).completeBaseName();
    n.type = "raster";
    if (img.isNull()) return n;
    sliceIntoTiles(doc, n, img);
    n.sourcePath = QFileInfo(path).absoluteFilePath();
    n.sourceHash = fileSha256(path);
    n.linked = linked;
    // kit-bash placement: fit inside canvas, centred
    double s = qMin(1.0, qMin(double(doc.w) / img.width(), double(doc.h) / img.height()));
    n.scaleX = n.scaleY = s;
    n.x = (doc.w - img.width() * s) / 2;
    n.y = (doc.h - img.height() * s) / 2;
    return n;
}
bool relinkLayer(Document &doc, Node &node, const QString &path, QString *err) {
    QImage img = loadImageFile(path, err);
    if (img.isNull()) return false;
    // keep transform/filters/mask/export/blend; swap pixels + source only
    sliceIntoTiles(doc, node, img);
    node.sourcePath = QFileInfo(path).absoluteFilePath();
    node.sourceHash = fileSha256(path);
    return true;
}
void paintStamp(Document &doc, Node &node, QPointF localPos, double radius, QColor color, bool erase) {
    int r = qMax(1, int(radius));
    int x0 = int(localPos.x()) - r, y0 = int(localPos.y()) - r;
    int x1 = int(localPos.x()) + r, y1 = int(localPos.y()) + r;
    double ca = color.alpha() / 255.0;
    for (int ty = qFloor(double(y0) / TILE); ty <= qFloor(double(y1) / TILE); ty++) {
        for (int tx = qFloor(double(x0) / TILE); tx <= qFloor(double(x1) / TILE); tx++) {
            QString key = QString("%1,%2").arg(tx).arg(ty);
            QImage tile = node.tiles.contains(key) ? doc.tiles.get(node.tiles[key]) : QImage();
            if (tile.isNull()) {
                tile = QImage(TILE, TILE, QImage::Format_RGBA8888);
                tile.fill(Qt::transparent);
            } else if (tile.format() != QImage::Format_RGBA8888) {
                tile = tile.convertToFormat(QImage::Format_RGBA8888);
            } else {
                tile.detach(); // copy-on-write: shared tiles stay intact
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
                    uchar *p = px + x * 4;
                    if (erase) {
                        p[3] = uchar(p[3] * (1 - cov * ca));
                    } else {
                        double a = cov * ca;
                        double da = p[3] / 255.0;
                        double oa = a + da * (1 - a);
                        if (oa > 0) {
                            p[0] = uchar((color.red() * a + p[0] * da * (1 - a)) / oa);
                            p[1] = uchar((color.green() * a + p[1] * da * (1 - a)) / oa);
                            p[2] = uchar((color.blue() * a + p[2] * da * (1 - a)) / oa);
                            p[3] = uchar(oa * 255);
                        }
                    }
                }
            }
            node.tiles[key] = doc.tiles.putTemp(tile);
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
    // preview path: draw tiles scaled, never compose full-res
    QPoint off = rasterOffset(node);
    offOut = off;
    int w = qMax(1, int((node.contentW - off.x()) * scale));
    int h = qMax(1, int((node.contentH - off.y()) * scale));
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);
    QPainter p(&img);
    for (auto it = node.tiles.begin(); it != node.tiles.end(); ++it) {
        QStringList parts = it.key().split(',');
        QImage tile = doc.tiles.get(it.value());
        if (tile.isNull()) continue;
        QRectF dst((parts[0].toInt() * TILE - off.x()) * scale,
                   (parts[1].toInt() * TILE - off.y()) * scale,
                   TILE * scale, TILE * scale);
        p.drawImage(dst, tile);
    }
    p.end();
    return img;
}
void collectItems(Document &doc, const Symbol &sym, const QTransform &base, double opacity,
                  const QMap<QString, QString> &choices, int frame, int depth,
                  QVector<DrawItem> &items, QVector<PlacedMarker> *markers, double imgScale) {
    if (depth > MAX_DEPTH) return;
    for (auto &node : sym.nodes) {
        if (!node.visible || node.exportMode == "omit") continue;
        if (node.frame >= 0 && frame >= 0 && node.frame != frame) continue;
        if (!node.variantGroup.isEmpty()) {
            QString chosen = choices.value(node.variantGroup, variantDefault(sym, node.variantGroup));
            if (!chosen.isEmpty() && chosen != node.variantOption) continue;
        }
        QTransform xf = base * node.transform();
        double op = opacity * node.opacity;
        if (node.type == "raster") {
            DrawItem it;
            QPoint off;
            if (imgScale < 1.0) {
                it.img = composeRasterScaled(doc, node, imgScale, off);
                it.xf = xf * QTransform::fromTranslate(off.x(), off.y()) *
                        QTransform::fromScale(1.0 / imgScale, 1.0 / imgScale);
            } else {
                it.img = composeRaster(doc, node);
                off = rasterOffset(node);
                it.xf = xf * QTransform::fromTranslate(off.x(), off.y());
            }
            it.filters = node.filters;
            it.blend = node.blend; it.opacity = op; it.name = node.name;
            items.append(it);
        } else if (node.type == "group") {
            if (!node.filters.isEmpty() || node.blend != "normal") {
                Symbol tmp; tmp.w = sym.w; tmp.h = sym.h; tmp.nodes = node.children;
                DrawItem it;
                it.img = renderSymbolCpu(doc, tmp, 1.0, choices, frame);
                it.xf = xf; it.filters = node.filters; it.blend = node.blend;
                it.opacity = op; it.name = node.name;
                items.append(it);
            } else {
                Symbol tmp; tmp.w = sym.w; tmp.h = sym.h; tmp.nodes = node.children;
                tmp.variantGroups = sym.variantGroups;
                collectItems(doc, tmp, xf, op, choices, frame, depth + 1, items, markers, imgScale);
            }
        } else if (node.type == "instance") {
            const Symbol *target = doc.symbol(node.symbolId);
            if (!target) continue;
            int f = node.clipName.isEmpty() ? frame : clipFrameAbs(*target, node);
            if (!node.filters.isEmpty() || node.blend != "normal") {
                DrawItem it;
                it.img = renderSymbolCpu(doc, *target, 1.0, node.variantChoices, f);
                it.xf = xf; it.filters = node.filters; it.blend = node.blend;
                it.opacity = op; it.name = node.name;
                items.append(it);
            } else {
                collectItems(doc, *target, xf, op, node.variantChoices, f, depth + 1, items, markers, imgScale);
            }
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
                it.xf = xf * px;
                it.filters = node.filters; it.blend = node.blend;
                it.opacity = op; it.name = node.name;
                items.append(it);
            }
        } else if (node.type == "marker" && markers) {
            for (auto &m : node.markers) markers->append({m, xf, node.name});
        }
    }
}
QImage renderSymbolCpu(Document &doc, const Symbol &sym, double scale,
                       const QMap<QString, QString> &choices, int frame) {
    int w = qMax(1, int(sym.w * scale)), h = qMax(1, int(sym.h * scale));
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);
    QVector<DrawItem> items;
    collectItems(doc, sym, QTransform::fromScale(scale, scale), 1.0, choices, frame, 0, items);
    QPainter p(&img);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    for (auto &it : items) {
        QImage layer = applyFiltersCpu(it.img, it.filters);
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
static QByteArray tilePayload(Document &doc, const QString &hash) {
    QImage tile = doc.tiles.get(hash);
    if (tile.isNull()) return {};
    QByteArray raw = tileRaw(tile);
    // PNG-style Sub filter (byte - byte 4 to the left): gradients -> near-zero
    int stride = tile.width() * 4;
    for (int y = 0; y < tile.height(); y++) {
        uchar *row = (uchar *)raw.data() + y * stride;
        for (int i = stride - 1; i >= 4; i--) row[i] -= row[i - 4];
    }
    QByteArray comp(ZSTD_compressBound(raw.size()), 0);
    size_t n = ZSTD_compress(comp.data(), comp.size(), raw.constData(), raw.size(), 5);
    if (ZSTD_isError(n)) return {};
    comp.resize(int(n));
    QByteArray payload;
    payload.append(hash.toLatin1());
    char buf[2];
    qToLittleEndian<quint16>(tile.width(), buf); payload.append(buf, 2);
    qToLittleEndian<quint16>(tile.height(), buf); payload.append(buf, 2);
    payload.append(char(1)); // filter: 1 = Sub
    payload.append(comp);
    return payload;
}
static QByteArray makePreview(Document &doc) {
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
        QImage layer = applyFiltersCpu(it.img, it.filters);
        p.save();
        p.setOpacity(it.opacity);
        p.setCompositionMode(blendMode(it.blend));
        p.setTransform(it.xf);
        p.drawImage(0, 0, layer);
        p.restore();
    }
    p.end();
    QByteArray webp = encodeWebP(img, 80);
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
            for (auto *map : {&n.tiles, &n.maskTiles})
                for (auto it = map->begin(); it != map->end(); ++it)
                    if (it.value().startsWith("tmp:"))
                        it.value() = doc.tiles.put(doc.tiles.get(it.value()));
            walk(n.children);
        }
    };
    for (auto &sym : doc.symbols) walk(sym.nodes);
}
bool saveDocument(Document &doc, const QString &path, bool forceFull, QString *err, qint64 *bytesWritten) {
    if (bytesWritten) *bytesWritten = 0;
    resolveTempTiles(doc);
    doc.generation++;
    QSet<QString> referenced = doc.referencedTiles();
    bool append = !forceFull && doc.filePath == path && QFile::exists(path) &&
                  !doc.tiles.inFile.isEmpty();
    QByteArray preview = makePreview(doc);
    QByteArray mani = QJsonDocument(doc.manifest()).toJson(QJsonDocument::Compact);
    if (append) {
        QFile f(path);
        if (!f.open(QIODevice::Append)) { if (err) *err = "cannot append " + path; return false; }
        for (auto &hash : referenced) {
            if (doc.tiles.inFile.contains(hash)) continue;
            QByteArray payload = tilePayload(doc, hash);
            if (payload.isEmpty() || !writeRecord(f, "TILE", payload, bytesWritten)) {
                if (err) *err = "tile write failed";
                return false;
            }
            doc.tiles.inFile.insert(hash);
        }
        if (!preview.isEmpty()) writeRecord(f, "PREV", preview, bytesWritten);
        if (!writeRecord(f, "MANI", mani, bytesWritten)) {
            if (err) *err = "manifest write failed";
            return false;
        }
        f.flush();
        // refresh offsets for newly appended tiles lazily on next load; keep cache warm
        doc.filePath = path;
        doc.tiles.filePath = path;
        return true;
    }
    QString tmp = path + ".tmp";
    {
        QFile f(tmp);
        if (!f.open(QIODevice::WriteOnly)) { if (err) *err = "cannot write " + tmp; return false; }
        f.write(MAGIC, 8);
        if (bytesWritten) *bytesWritten += 8;
        for (auto &hash : referenced) {
            QByteArray payload = tilePayload(doc, hash);
            if (payload.isEmpty() || !writeRecord(f, "TILE", payload, bytesWritten)) {
                if (err) *err = "tile write failed";
                return false;
            }
        }
        if (!preview.isEmpty()) writeRecord(f, "PREV", preview, bytesWritten);
        if (!writeRecord(f, "MANI", mani, bytesWritten)) {
            if (err) *err = "manifest write failed";
            return false;
        }
        f.flush();
    }
    QFile::remove(path);
    if (!QFile::rename(tmp, path)) { if (err) *err = "rename failed: " + path; return false; }
    doc.filePath = path;
    doc.tiles.filePath = path;
    doc.tiles.inFile = referenced;
    // rescan offsets so lazy tile reads work after cache clear
    Document probe;
    QString perr;
    if (loadDocument(path, probe, &perr)) {
        doc.tiles.fileOffsets = probe.tiles.fileOffsets;
        doc.tiles.inFile = probe.tiles.inFile;
    }
    return true;
}
struct ScanResult {
    QByteArray manifest;
    QByteArray preview;
    QHash<QString, QPair<qint64, qint64>> tileOffsets;
    int generations = 0;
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
        if (type == "TILE" && len >= 68) {
            if (!previewOnly) {
                QByteArray hashBytes = f.read(64);
                out.tileOffsets[QString::fromLatin1(hashBytes)] = {payloadPos, len};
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
    doc.tiles.filePath = path;
    doc.tiles.fileOffsets = scan.tileOffsets;
    doc.tiles.inFile.clear();
    for (auto it = scan.tileOffsets.begin(); it != scan.tileOffsets.end(); ++it)
        doc.tiles.inFile.insert(it.key());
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
    scanPack(path, scan, nullptr, true);
    QImage preview = decodeImageBytes(previewPayloadBytes(scan.preview, nullptr));
    int nodes = 0, layers = 0;
    for (auto &s : doc.symbols) {
        std::function<void(const QVector<Node> &)> walk = [&](const QVector<Node> &ns) {
            for (auto &n : ns) { nodes++; if (n.type == "raster") layers++; walk(n.children); }
        };
        walk(s.nodes);
    }
    const Symbol *root = doc.root();
    return {{"name", doc.name}, {"width", doc.w}, {"height", doc.h},
            {"symbols", int(doc.symbols.size())}, {"nodes", nodes},
            {"layer_count", layers},
            {"root_layers", root ? nodeNames(*root).size() : 0},
            {"tiles_referenced", int(doc.referencedTiles().size())},
            {"tiles_in_file", int(doc.tiles.inFile.size())},
            {"generation", doc.generation},
            {"file_bytes", QFileInfo(path).size()},
            {"preview_bytes", scan.preview.size()},
            {"preview_width", preview.width()}, {"preview_height", preview.height()}};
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
    return true;
}

// ---- export ----
bool exportFlatten(Document &doc, const QString &outPath, QString *err) {
    const Symbol *root = doc.root();
    if (!root) { if (err) *err = "no root symbol"; return false; }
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
bool exportSeparate(Document &doc, const QString &outDir, QString *err, QJsonObject *manifestOut) {
    Symbol *root = doc.root();
    if (!root) { if (err) *err = "no root symbol"; return false; }
    QDir().mkpath(outDir);
    QPointF origin = documentOrigin(doc);
    // all markers in doc (for each unit we attach markers whose node is in that unit;
    // v1: attach all root markers to every unit manifest entry, coords unit-local)
    QVector<DrawItem> allItems; QVector<PlacedMarker> allMarkers;
    collectItems(doc, *root, QTransform(), 1.0, {}, -1, 0, allItems, &allMarkers);

    struct Unit { QString name; QVector<Node> nodes; QString variantGroup, variantOption; int z; };
    QVector<Unit> units;
    QVector<Node> flatAccum;
    int flatZ = 0;
    auto flushFlat = [&]() {
        if (!flatAccum.isEmpty()) {
            units.append({root->name, flatAccum, {}, {}, flatZ});
            flatAccum.clear();
        }
    };
    int z = 0;
    for (auto &node : root->nodes) {
        if (node.exportMode == "omit" || node.type == "marker") { z++; continue; }
        if (node.exportMode == "data") { z++; continue; }
        if (node.exportMode == "separate") {
            units.append({node.name, {node}, node.variantGroup, node.variantOption, z});
        } else { // inherit / flatten: merge into parent unit
            if (flatAccum.isEmpty()) flatZ = z;
            flatAccum.append(node);
        }
        z++;
    }
    flushFlat();
    std::sort(units.begin(), units.end(), [](const Unit &a, const Unit &b) { return a.z < b.z; });

    QJsonArray unitArr;
    QSet<QString> usedNames;
    for (auto &u : units) {
        Symbol tmp; tmp.w = root->w; tmp.h = root->h;
        tmp.variantGroups = root->variantGroups;
        tmp.nodes = u.nodes;
        for (auto &n : tmp.nodes) n.exportMode = "inherit";
        QImage img = renderSymbolCpu(doc, tmp);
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

} // namespace pp
