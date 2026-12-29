// 3D model reference spike: static glTF/GLB/OBJ, referenced never packed.
// Own minimal parser (no dependency) + CPU rasterizer; the node renders to
// an image and then flows through the normal 2D pipeline (transform, blend,
// filters, perspective, export). No skinning/animation/morphs: reported in
// `unsupported`, static/bind pose rendered.
#include "core.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMatrix4x4>
#include <algorithm>
#include <cmath>

namespace pp {
namespace {

struct MVert {
    QVector3D pos, normal;
    float u = 0, v = 0;
    float r = 1, g = 1, b = 1, a = 1; // vertex colour x material base colour
    int tex = -1;
    int face = -1; // primitive face index, -1 = model
    bool hasNormal = false;
};
struct Mesh {
    QVector<MVert> tris; // expanded triangles, 3 verts each
    QVector<QPair<QVector3D, QVector3D>> edges; // primitive edge overlay
    QVector<QImage> textures;
    QVector3D boundsMin, boundsMax;
    QStringList unsupported;
    QString format;
    bool ok = false;
    QString error;
};

QHash<QString, Mesh> &meshCache() {
    static QHash<QString, Mesh> cache;
    return cache;
}

void finishMesh(Mesh &m) {
    if (m.tris.isEmpty()) { m.error = "no triangles"; return; }
    m.boundsMin = m.boundsMax = m.tris[0].pos;
    for (auto &v : m.tris) {
        m.boundsMin.setX(qMin(m.boundsMin.x(), v.pos.x()));
        m.boundsMin.setY(qMin(m.boundsMin.y(), v.pos.y()));
        m.boundsMin.setZ(qMin(m.boundsMin.z(), v.pos.z()));
        m.boundsMax.setX(qMax(m.boundsMax.x(), v.pos.x()));
        m.boundsMax.setY(qMax(m.boundsMax.y(), v.pos.y()));
        m.boundsMax.setZ(qMax(m.boundsMax.z(), v.pos.z()));
    }
    // flat normals where the file gave none
    for (int i = 0; i + 2 < m.tris.size(); i += 3) {
        QVector3D n = QVector3D::crossProduct(m.tris[i + 1].pos - m.tris[i].pos,
                                              m.tris[i + 2].pos - m.tris[i].pos);
        if (n.lengthSquared() > 0) n.normalize();
        for (int k = 0; k < 3; k++)
            if (!m.tris[i + k].hasNormal) m.tris[i + k].normal = n;
    }
    m.ok = true;
}

struct Material {
    float r = 1, g = 1, b = 1, a = 1;
    int tex = -1;
};

int loadTexture(Mesh &m, const QString &path) {
    QString e;
    QImage img = loadImageFile(path, &e);
    if (img.isNull()) {
        if (!m.unsupported.contains("missing texture"))
            m.unsupported.append("missing texture");
        return -1;
    }
    m.textures.append(img.convertToFormat(QImage::Format_RGBA8888));
    return int(m.textures.size()) - 1;
}

// ---- OBJ (+MTL) ----
Mesh loadObj(const QString &path) {
    Mesh m;
    m.format = "obj";
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) { m.error = "cannot open " + path; return m; }
    QDir dir = QFileInfo(path).absoluteDir();
    QVector<QVector3D> pos, norms;
    QVector<QVector3D> cols; // optional vertex colours (v x y z r g b)
    QVector<QPointF> uvs;
    QMap<QString, Material> mats;
    Material cur;
    auto parseMtl = [&](const QString &mtlPath) {
        QFile mf(mtlPath);
        if (!mf.open(QIODevice::ReadOnly)) {
            m.unsupported.append("missing MTL");
            return;
        }
        QString name;
        for (auto &raw : QString::fromUtf8(mf.readAll()).split('\n')) {
            QStringList t = raw.trimmed().split(QRegularExpression("\\s+"),
                                               Qt::SkipEmptyParts);
            if (t.isEmpty()) continue;
            if (t[0] == "newmtl" && t.size() > 1) {
                name = t[1];
                mats[name] = Material();
            } else if (!name.isEmpty() && t[0] == "Kd" && t.size() >= 4) {
                mats[name].r = t[1].toFloat();
                mats[name].g = t[2].toFloat();
                mats[name].b = t[3].toFloat();
            } else if (!name.isEmpty() && (t[0] == "d" || t[0] == "Tr") && t.size() >= 2) {
                double d = t[1].toDouble();
                mats[name].a = float(t[0] == "d" ? d : 1.0 - d);
            } else if (!name.isEmpty() && t[0] == "map_Kd" && t.size() >= 2) {
                QString texPath = dir.filePath(t.last());
                mats[name].tex = loadTexture(m, texPath);
            }
        }
    };
    for (auto &raw : QString::fromUtf8(f.readAll()).split('\n')) {
        QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;
        QStringList t = line.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
        if (t[0] == "v" && t.size() >= 4) {
            pos.append({t[1].toFloat(), t[2].toFloat(), t[3].toFloat()});
            if (t.size() >= 7)
                cols.append({t[4].toFloat(), t[5].toFloat(), t[6].toFloat()});
            else
                cols.append({1, 1, 1});
        } else if (t[0] == "vn" && t.size() >= 4) {
            norms.append({t[1].toFloat(), t[2].toFloat(), t[3].toFloat()});
        } else if (t[0] == "vt" && t.size() >= 3) {
            uvs.append({t[1].toDouble(), t[2].toDouble()});
        } else if (t[0] == "mtllib" && t.size() >= 2) {
            parseMtl(dir.filePath(t[1]));
        } else if (t[0] == "usemtl" && t.size() >= 2) {
            cur = mats.value(t[1], Material());
        } else if (t[0] == "f" && t.size() >= 4) {
            QVector<MVert> corners;
            for (int i = 1; i < t.size(); i++) {
                QStringList parts = t[i].split('/');
                auto idx = [&](int at, int count) {
                    if (at >= parts.size() || parts[at].isEmpty()) return -1;
                    int v = parts[at].toInt();
                    return v < 0 ? count + v : v - 1;
                };
                int pi = idx(0, pos.size());
                if (pi < 0 || pi >= pos.size()) continue;
                MVert v;
                v.pos = pos[pi];
                QVector3D c = cols.value(pi, {1, 1, 1});
                v.r = c.x() * cur.r; v.g = c.y() * cur.g;
                v.b = c.z() * cur.b; v.a = cur.a;
                v.tex = cur.tex;
                int ti = idx(1, uvs.size());
                if (ti >= 0 && ti < uvs.size()) {
                    v.u = float(uvs[ti].x());
                    v.v = float(1.0 - uvs[ti].y()); // OBJ v origin bottom-left
                }
                int ni = idx(2, norms.size());
                if (ni >= 0 && ni < norms.size()) {
                    v.normal = norms[ni].normalized();
                    v.hasNormal = true;
                }
                corners.append(v);
            }
            for (int i = 1; i + 1 < corners.size(); i++) {
                m.tris.append(corners[0]);
                m.tris.append(corners[i]);
                m.tris.append(corners[i + 1]);
            }
        }
    }
    finishMesh(m);
    return m;
}

// ---- glTF / GLB ----
QByteArray gltfBuffer(const QJsonObject &root, const QJsonObject &buf,
                      const QDir &dir, const QByteArray &binChunk) {
    QString uri = buf["uri"].toString();
    if (uri.isEmpty()) return binChunk; // GLB binary chunk
    if (uri.startsWith("data:")) {
        int comma = uri.indexOf(',');
        if (comma >= 0)
            return QByteArray::fromBase64(uri.mid(comma + 1).toLatin1());
        return {};
    }
    QFile f(dir.filePath(QUrl::fromPercentEncoding(uri.toUtf8())));
    if (f.open(QIODevice::ReadOnly)) return f.readAll();
    return {};
}

// read accessor as doubles, `comps` per element
QVector<double> readAccessor(const QJsonObject &root,
                             const QVector<QByteArray> &buffers, int accIdx,
                             int *compsOut) {
    QVector<double> out;
    *compsOut = 0;
    QJsonArray accs = root["accessors"].toArray();
    if (accIdx < 0 || accIdx >= accs.size()) return out;
    QJsonObject acc = accs[accIdx].toObject();
    QString type = acc["type"].toString();
    int comps = type == "SCALAR" ? 1 : type == "VEC2" ? 2 : type == "VEC3" ? 3
                : type == "VEC4" ? 4 : type == "MAT4" ? 16 : 0;
    if (!comps) return out;
    *compsOut = comps;
    int count = acc["count"].toInt();
    int compType = acc["componentType"].toInt();
    int compSize = compType == 5120 || compType == 5121 ? 1
                   : compType == 5122 || compType == 5123 ? 2 : 4;
    bool normalized = acc["normalized"].toBool(false);
    QJsonArray views = root["bufferViews"].toArray();
    int viewIdx = acc["bufferView"].toInt(-1);
    if (viewIdx < 0 || viewIdx >= views.size()) { // zero-filled (sparse base)
        out.fill(0, count * comps);
        return out;
    }
    QJsonObject view = views[viewIdx].toObject();
    int bufIdx = view["buffer"].toInt(0);
    if (bufIdx < 0 || bufIdx >= buffers.size()) return out;
    const QByteArray &buf = buffers[bufIdx];
    qint64 base = view["byteOffset"].toVariant().toLongLong() +
                  acc["byteOffset"].toVariant().toLongLong();
    int stride = view["byteStride"].toInt(comps * compSize);
    out.resize(count * comps);
    for (int i = 0; i < count; i++) {
        for (int c = 0; c < comps; c++) {
            qint64 off = base + qint64(i) * stride + c * compSize;
            if (off + compSize > buf.size()) { out[i * comps + c] = 0; continue; }
            const uchar *p = reinterpret_cast<const uchar *>(buf.constData()) + off;
            double v = 0;
            switch (compType) {
            case 5120: v = qint8(*p); if (normalized) v = qMax(v / 127.0, -1.0); break;
            case 5121: v = *p; if (normalized) v /= 255.0; break;
            case 5122: { qint16 x; memcpy(&x, p, 2); v = x;
                         if (normalized) v = qMax(v / 32767.0, -1.0);
                         break; }
            case 5123: { quint16 x; memcpy(&x, p, 2); v = x;
                         if (normalized) v /= 65535.0;
                         break; }
            case 5125: { quint32 x; memcpy(&x, p, 4); v = x; break; }
            case 5126: { float x; memcpy(&x, p, 4); v = x; break; }
            }
            out[i * comps + c] = v;
        }
    }
    return out;
}

Mesh loadGltf(const QString &path) {
    Mesh m;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) { m.error = "cannot open " + path; return m; }
    QByteArray data = f.readAll();
    QDir dir = QFileInfo(path).absoluteDir();
    QByteArray jsonBytes, binChunk;
    if (data.size() >= 12 && data.startsWith("glTF")) {
        m.format = "glb";
        quint32 version, length;
        memcpy(&version, data.constData() + 4, 4);
        memcpy(&length, data.constData() + 8, 4);
        Q_UNUSED(version); Q_UNUSED(length);
        qint64 off = 12;
        while (off + 8 <= data.size()) {
            quint32 chunkLen, chunkType;
            memcpy(&chunkLen, data.constData() + off, 4);
            memcpy(&chunkType, data.constData() + off + 4, 4);
            QByteArray chunk = data.mid(off + 8, chunkLen);
            if (chunkType == 0x4E4F534A) jsonBytes = chunk;       // JSON
            else if (chunkType == 0x004E4942) binChunk = chunk;   // BIN\0
            off += 8 + chunkLen;
        }
    } else {
        m.format = "gltf";
        jsonBytes = data;
    }
    QJsonParseError perr;
    QJsonObject root = QJsonDocument::fromJson(jsonBytes, &perr).object();
    if (root.isEmpty()) { m.error = "glTF parse: " + perr.errorString(); return m; }

    if (!root["animations"].toArray().isEmpty())
        m.unsupported.append("animation (static pose)");
    if (!root["skins"].toArray().isEmpty())
        m.unsupported.append("skinning (bind pose)");
    for (auto v : root["extensionsUsed"].toArray()) {
        QString ext = v.toString();
        if (!m.unsupported.contains("extension " + ext))
            m.unsupported.append("extension " + ext);
    }

    QVector<QByteArray> buffers;
    for (auto v : root["buffers"].toArray())
        buffers.append(gltfBuffer(root, v.toObject(), dir, binChunk));

    // images -> textures (referenced files / data uri / bufferView; not packed)
    QVector<int> imageTex;
    for (auto v : root["images"].toArray()) {
        QJsonObject img = v.toObject();
        QString uri = img["uri"].toString();
        int tex = -1;
        if (!uri.isEmpty() && !uri.startsWith("data:")) {
            tex = loadTexture(m, dir.filePath(QUrl::fromPercentEncoding(uri.toUtf8())));
        } else {
            QByteArray bytes;
            if (uri.startsWith("data:")) {
                int comma = uri.indexOf(',');
                if (comma >= 0) bytes = QByteArray::fromBase64(uri.mid(comma + 1).toLatin1());
            } else if (img.contains("bufferView")) {
                QJsonArray views = root["bufferViews"].toArray();
                int vi = img["bufferView"].toInt(-1);
                if (vi >= 0 && vi < views.size()) {
                    QJsonObject view = views[vi].toObject();
                    int bi = view["buffer"].toInt(0);
                    if (bi >= 0 && bi < buffers.size())
                        bytes = buffers[bi].mid(
                            int(view["byteOffset"].toVariant().toLongLong()),
                            view["byteLength"].toInt());
                }
            }
            QImage qimg = QImage::fromData(bytes);
            if (!qimg.isNull()) {
                m.textures.append(qimg.convertToFormat(QImage::Format_RGBA8888));
                tex = int(m.textures.size()) - 1;
            }
        }
        imageTex.append(tex);
    }
    QVector<Material> mats;
    for (auto v : root["materials"].toArray()) {
        Material mat;
        QJsonObject pbr = v.toObject()["pbrMetallicRoughness"].toObject();
        QJsonArray bc = pbr["baseColorFactor"].toArray();
        if (bc.size() == 4) {
            mat.r = float(bc[0].toDouble(1)); mat.g = float(bc[1].toDouble(1));
            mat.b = float(bc[2].toDouble(1)); mat.a = float(bc[3].toDouble(1));
        }
        if (pbr.contains("baseColorTexture")) {
            int ti = pbr["baseColorTexture"].toObject()["index"].toInt(-1);
            QJsonArray textures = root["textures"].toArray();
            if (ti >= 0 && ti < textures.size()) {
                int src = textures[ti].toObject()["source"].toInt(-1);
                if (src >= 0 && src < imageTex.size()) mat.tex = imageTex[src];
            }
        }
        mats.append(mat);
    }

    auto addPrimitive = [&](const QJsonObject &prim, const QMatrix4x4 &xf) {
        int mode = prim["mode"].toInt(4);
        if (mode != 4) {
            if (!m.unsupported.contains("non-triangle primitive"))
                m.unsupported.append("non-triangle primitive");
            return;
        }
        if (prim.contains("targets") &&
            !m.unsupported.contains("morph targets"))
            m.unsupported.append("morph targets");
        QJsonObject attrs = prim["attributes"].toObject();
        int comps = 0;
        QVector<double> pos = readAccessor(root, buffers,
                                           attrs["POSITION"].toInt(-1), &comps);
        if (comps != 3 || pos.isEmpty()) return;
        int vcount = int(pos.size()) / 3;
        int nc = 0, uc = 0, cc = 0;
        QVector<double> norm = attrs.contains("NORMAL")
            ? readAccessor(root, buffers, attrs["NORMAL"].toInt(), &nc)
            : QVector<double>();
        QVector<double> uv = attrs.contains("TEXCOORD_0")
            ? readAccessor(root, buffers, attrs["TEXCOORD_0"].toInt(), &uc)
            : QVector<double>();
        QVector<double> col = attrs.contains("COLOR_0")
            ? readAccessor(root, buffers, attrs["COLOR_0"].toInt(), &cc)
            : QVector<double>();
        Material mat;
        int mi = prim["material"].toInt(-1);
        if (mi >= 0 && mi < mats.size()) mat = mats[mi];
        QMatrix3x3 nmat = xf.normalMatrix();
        auto vertAt = [&](int i) {
            MVert v;
            QVector3D p(float(pos[i * 3]), float(pos[i * 3 + 1]),
                        float(pos[i * 3 + 2]));
            v.pos = xf.map(p);
            if (nc == 3 && i * 3 + 2 < norm.size()) {
                QVector3D n(float(norm[i * 3]), float(norm[i * 3 + 1]),
                            float(norm[i * 3 + 2]));
                v.normal = QVector3D(
                    nmat(0, 0) * n.x() + nmat(0, 1) * n.y() + nmat(0, 2) * n.z(),
                    nmat(1, 0) * n.x() + nmat(1, 1) * n.y() + nmat(1, 2) * n.z(),
                    nmat(2, 0) * n.x() + nmat(2, 1) * n.y() + nmat(2, 2) * n.z())
                    .normalized();
                v.hasNormal = true;
            }
            if (uc == 2 && i * 2 + 1 < uv.size()) {
                v.u = float(uv[i * 2]);
                v.v = float(uv[i * 2 + 1]); // glTF v origin top-left
            }
            v.r = mat.r; v.g = mat.g; v.b = mat.b; v.a = mat.a;
            if ((cc == 3 || cc == 4) && i * cc + cc - 1 < col.size()) {
                v.r *= float(col[i * cc]);
                v.g *= float(col[i * cc + 1]);
                v.b *= float(col[i * cc + 2]);
                if (cc == 4) v.a *= float(col[i * cc + 3]);
            }
            v.tex = mat.tex;
            return v;
        };
        QVector<int> indices;
        if (prim.contains("indices")) {
            int ic = 0;
            QVector<double> idx = readAccessor(root, buffers,
                                               prim["indices"].toInt(), &ic);
            for (double d : idx) indices.append(int(d));
        } else {
            for (int i = 0; i < vcount; i++) indices.append(i);
        }
        for (int i = 0; i + 2 < indices.size(); i += 3) {
            int a = indices[i], b = indices[i + 1], c = indices[i + 2];
            if (a < 0 || b < 0 || c < 0 || a >= vcount || b >= vcount || c >= vcount)
                continue;
            m.tris.append(vertAt(a));
            m.tris.append(vertAt(b));
            m.tris.append(vertAt(c));
        }
    };

    QJsonArray meshes = root["meshes"].toArray();
    QJsonArray nodes = root["nodes"].toArray();
    std::function<void(int, const QMatrix4x4 &)> walkNode =
        [&](int idx, const QMatrix4x4 &parent) {
            if (idx < 0 || idx >= nodes.size()) return;
            QJsonObject node = nodes[idx].toObject();
            QMatrix4x4 local;
            if (node.contains("matrix")) {
                QJsonArray a = node["matrix"].toArray();
                float vals[16];
                for (int i = 0; i < 16 && i < a.size(); i++)
                    vals[i] = float(a[i].toDouble());
                local = QMatrix4x4(vals).transposed(); // glTF column-major
            } else {
                QJsonArray t = node["translation"].toArray();
                QJsonArray r = node["rotation"].toArray();
                QJsonArray s = node["scale"].toArray();
                if (t.size() == 3)
                    local.translate(float(t[0].toDouble()), float(t[1].toDouble()),
                                    float(t[2].toDouble()));
                if (r.size() == 4)
                    local.rotate(QQuaternion(float(r[3].toDouble()),
                                             float(r[0].toDouble()),
                                             float(r[1].toDouble()),
                                             float(r[2].toDouble())));
                if (s.size() == 3)
                    local.scale(float(s[0].toDouble(1)), float(s[1].toDouble(1)),
                                float(s[2].toDouble(1)));
            }
            QMatrix4x4 xf = parent * local;
            if (node.contains("mesh")) {
                int mi = node["mesh"].toInt(-1);
                if (mi >= 0 && mi < meshes.size())
                    for (auto pv : meshes[mi].toObject()["primitives"].toArray())
                        addPrimitive(pv.toObject(), xf);
            }
            for (auto cv : node["children"].toArray())
                walkNode(cv.toInt(-1), xf);
        };
    QJsonArray scenes = root["scenes"].toArray();
    int sceneIdx = root["scene"].toInt(0);
    if (sceneIdx >= 0 && sceneIdx < scenes.size() &&
        !scenes[sceneIdx].toObject()["nodes"].toArray().isEmpty()) {
        for (auto nv : scenes[sceneIdx].toObject()["nodes"].toArray())
            walkNode(nv.toInt(-1), QMatrix4x4());
    } else {
        for (auto mv : meshes)
            for (auto pv : mv.toObject()["primitives"].toArray())
                addPrimitive(pv.toObject(), QMatrix4x4());
    }
    finishMesh(m);
    return m;
}

const Mesh &loadMesh(const QString &resolvedPath) {
    QFileInfo fi(resolvedPath);
    QString key = resolvedPath + "|" + QString::number(fi.size()) + "|" +
                  QString::number(fi.lastModified().toMSecsSinceEpoch());
    auto &cache = meshCache();
    auto it = cache.find(key);
    if (it != cache.end()) return it.value();
    if (cache.size() > 16) cache.clear();
    QString ext = fi.suffix().toLower();
    Mesh m = ext == "obj" ? loadObj(resolvedPath) : loadGltf(resolvedPath);
    return cache.insert(key, m).value();
}

QVector3D dirFromYawPitch(double yawDeg, double pitchDeg) {
    double yaw = yawDeg * M_PI / 180.0, pitch = pitchDeg * M_PI / 180.0;
    return {float(std::sin(yaw) * std::cos(pitch)), float(std::sin(pitch)),
            float(std::cos(yaw) * std::cos(pitch))};
}

QImage placeholderImage(int w, int h) {
    QImage img(qMax(1, w), qMax(1, h), QImage::Format_RGBA8888);
    img.fill(QColor(255, 0, 255, 90));
    QPainter p(&img);
    p.setPen(QPen(QColor(255, 0, 255), qMax(1, w / 80)));
    p.drawRect(img.rect().adjusted(1, 1, -2, -2));
    p.drawLine(0, 0, w, h);
    p.drawLine(w, 0, 0, h);
    p.end();
    return img;
}

} // namespace

QString resolveModelPath(const Document &doc, const Node &node) {
    if (node.modelPath.isEmpty()) return {};
    QFileInfo fi(node.modelPath);
    if (fi.isAbsolute()) return fi.absoluteFilePath();
    if (!doc.filePath.isEmpty()) {
        QString rel = QFileInfo(doc.filePath).absoluteDir().filePath(node.modelPath);
        if (QFile::exists(rel)) return QFileInfo(rel).absoluteFilePath();
        return QFileInfo(rel).absoluteFilePath();
    }
    return fi.absoluteFilePath();
}

static QString relativeHint(const Document &doc, const QString &absPath) {
    if (!doc.filePath.isEmpty()) {
        QString rel = QFileInfo(doc.filePath).absoluteDir().relativeFilePath(absPath);
        if (!rel.startsWith("../..")) return rel;
    }
    return absPath;
}

ModelInfo modelInfo(Document &doc, const Node &node) {
    ModelInfo info;
    info.resolvedPath = resolveModelPath(doc, node);
    QString ext = QFileInfo(info.resolvedPath).suffix().toLower();
    info.format = ext == "obj" ? "obj" : ext == "glb" ? "glb" : "gltf";
    if (info.resolvedPath.isEmpty() || !QFile::exists(info.resolvedPath)) {
        info.missing = true;
        info.status = "missing";
        info.error = "model file not found: " + node.modelPath;
        return info;
    }
    if (!node.modelHash.isEmpty())
        info.hashMismatch = fileSha256(info.resolvedPath) != node.modelHash;
    const Mesh &m = loadMesh(info.resolvedPath);
    info.format = m.format;
    info.unsupported = m.unsupported;
    if (!m.ok) {
        info.status = "error";
        info.error = m.error;
        return info;
    }
    info.ok = true;
    info.status = info.hashMismatch ? "hash-mismatch" : "ok";
    info.triCount = int(m.tris.size()) / 3;
    info.vertexCount = int(m.tris.size());
    info.boundsMin = m.boundsMin;
    info.boundsMax = m.boundsMax;
    return info;
}

QJsonObject modelsJson(Document &doc) {
    QJsonArray out;
    for (auto v : doc.manifest()["models"].toArray()) {
        QJsonObject mr = v.toObject();
        Node probe;
        probe.type = "model";
        probe.modelPath = mr["path"].toString();
        probe.modelHash = mr["hash"].toString();
        ModelInfo info = modelInfo(doc, probe);
        mr["status"] = info.status;
        mr["format"] = info.format;
        mr["missing"] = info.missing;
        mr["hash_mismatch"] = info.hashMismatch;
        mr["triangles"] = info.triCount;
        mr["vertices"] = info.vertexCount;
        mr["bounds3d"] = QJsonObject{
            {"min", QJsonArray{info.boundsMin.x(), info.boundsMin.y(), info.boundsMin.z()}},
            {"max", QJsonArray{info.boundsMax.x(), info.boundsMax.y(), info.boundsMax.z()}}};
        if (!info.unsupported.isEmpty())
            mr["unsupported"] = QJsonArray::fromStringList(info.unsupported);
        if (!info.error.isEmpty()) mr["error"] = info.error;
        out.append(mr);
    }
    return {{"models", out}};
}

Node makeModelNode(Document &doc, const QString &path, const QString &name,
                   QString *err) {
    Node n;
    n.id = newId();
    n.type = "model";
    QString abs = QFileInfo(path).absoluteFilePath();
    n.name = name.isEmpty() ? QFileInfo(abs).completeBaseName() : name;
    QString ext = QFileInfo(abs).suffix().toLower();
    if (!QStringList{"obj", "gltf", "glb"}.contains(ext)) {
        if (err) *err = "model must be .obj, .gltf or .glb: " + path;
        return n;
    }
    if (!QFile::exists(abs)) {
        if (err) *err = "model file not found: " + path;
        return n;
    }
    n.modelPath = relativeHint(doc, abs);
    n.modelHash = fileSha256(abs);
    ModelInfo info = modelInfo(doc, n);
    if (!info.ok && err) *err = info.error;
    return n;
}

bool relinkModel(Document &doc, Node &node, const QString &path, QString *err) {
    if (node.type != "model" && node.type != "primitive") {
        if (err) *err = "select a model or primitive layer";
        return false;
    }
    Node fresh = makeModelNode(doc, path, node.name, err);
    if (err && !err->isEmpty()) return false;
    node.modelPath = fresh.modelPath;
    node.modelHash = fresh.modelHash;
    doc.modelRenderCache.clear();
    return true;
}

QRectF modelLocalBounds(const Node &node) {
    return QRectF(0, 0, qMax(1.0, node.modelW), qMax(1.0, node.modelH));
}

// cull: 0 double-sided (models, hide-front room), 1 inside faces only
// (flipped room/dome), 2 outside faces only (solid primitive).
// Projection: perspective (divide), ortho (parallel), oblique (parallel +
// depth-axis shear at obliqueAngle/obliqueScale), curvilinear (perspective
// render + radial remap). Parallel depth = distance along forward axis.
static QImage renderMeshImage(const Mesh &mesh, const Node &node, int w, int h,
                              int cull, bool drawEdges) {
    QVector3D center = (mesh.boundsMin + mesh.boundsMax) * 0.5f +
                   QVector3D(float(node.camTargetX), float(node.camTargetY),
                             float(node.camTargetZ));
    float radius = qMax(1e-4f, (mesh.boundsMax - mesh.boundsMin).length() * 0.5f);
    double fov = qBound(5.0, node.camFov, 120.0) * M_PI / 180.0;
    double aspect = double(w) / h;
    double fovH = 2 * std::atan(std::tan(fov / 2) * aspect);
    double fitDist = radius / std::sin(qMin(fov, fovH) / 2) * 1.02;
    double dist = node.camDist > 0 ? node.camDist : fitDist;
    bool persp = node.camProjection != "ortho" && node.camProjection != "oblique";
    bool oblique = node.camProjection == "oblique";
    QVector3D eyeDir = dirFromYawPitch(node.camYaw, node.camPitch);
    QVector3D eye = center + eyeDir * float(dist);
    QVector3D forward = -eyeDir;
    QVector3D up0 = std::abs(forward.y()) > 0.99f ? QVector3D(0, 0, -1)
                                               : QVector3D(0, 1, 0);
    QVector3D right = QVector3D::crossProduct(forward, up0).normalized();
    QVector3D up = QVector3D::crossProduct(right, forward);
    QVector3D lightDir = dirFromYawPitch(node.lightYaw, node.lightPitch);
    double focal = (h / 2.0) / std::tan(fov / 2);
    double nearZ = qMax(1e-4, dist - radius * 1.5);
    double oblA = node.obliqueAngle * M_PI / 180.0;
    double oblX = node.obliqueScale * std::cos(oblA);
    double oblY = node.obliqueScale * std::sin(oblA);

    // camera-space coords per vertex: px/py pre-scale, d = depth away
    struct CV { double px, py, d; };
    auto camSpace = [&](const QVector3D &pos) {
        QVector3D rel = pos - center;
        double vx = QVector3D::dotProduct(rel, right);
        double vy = QVector3D::dotProduct(rel, up);
        double d = QVector3D::dotProduct(rel, forward);
        if (oblique) { vx += d * oblX; vy += d * oblY; }
        return CV{vx, vy, d};
    };
    // parallel fit: exact projected bounds (incl. oblique shear + edges)
    double scale = focal / dist, offX = 0, offY = 0;
    if (!persp && node.camDist <= 0) {
        double mnx = 1e30, mxx = -1e30, mny = 1e30, mxy = -1e30;
        auto eat = [&](const QVector3D &pos) {
            CV c = camSpace(pos);
            mnx = qMin(mnx, c.px); mxx = qMax(mxx, c.px);
            mny = qMin(mny, c.py); mxy = qMax(mxy, c.py);
        };
        for (auto &v : mesh.tris) eat(v.pos);
        for (auto &e : mesh.edges) { eat(e.first); eat(e.second); }
        double rw = qMax(1e-6, mxx - mnx), rh = qMax(1e-6, mxy - mny);
        scale = qMin(w * 0.96 / rw, h * 0.96 / rh);
        offX = (mnx + mxx) / 2; offY = (mny + mxy) / 2;
    }
    auto project = [&](const QVector3D &pos, double &sx, double &sy,
                       double &depth, double &invZ) {
        CV c = camSpace(pos);
        if (persp) {
            double vz = dist + c.d;
            if (vz <= nearZ * 0.05) return false;
            sx = w / 2.0 + c.px * focal / vz;
            sy = h / 2.0 - c.py * focal / vz;
            depth = vz; invZ = 1.0 / vz;
        } else {
            sx = w / 2.0 + (c.px - offX) * scale;
            sy = h / 2.0 - (c.py - offY) * scale;
            depth = dist + c.d; invZ = 1.0; // affine interpolation
        }
        return true;
    };

    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);
    QVector<float> depth(w * h, 1e30f);

    struct SV { double x, y, invZ, dep, u, v, r, g, b, a; };
    for (int t = 0; t + 2 < mesh.tris.size(); t += 3) {
    if (cull != 0) {
        QVector3D nAvg = mesh.tris[t].normal + mesh.tris[t + 1].normal +
                         mesh.tris[t + 2].normal;
        // facing the viewer: perspective uses eye point, parallel the view dir
        double facing;
        if (persp) {
            QVector3D centroid = (mesh.tris[t].pos + mesh.tris[t + 1].pos +
                                  mesh.tris[t + 2].pos) / 3.0f;
            facing = QVector3D::dotProduct(nAvg, eye - centroid);
        } else {
            facing = QVector3D::dotProduct(nAvg, eyeDir);
        }
        if (cull == 1 && facing > 0) continue; // flipped: inside faces only
        if (cull == 2 && facing < 0) continue; // solid: outside faces only
    }
    SV sv[3];
    int tex = mesh.tris[t].tex;
    bool behind = false;
    for (int k = 0; k < 3; k++) {
        const MVert &v = mesh.tris[t + k];
        if (!project(v.pos, sv[k].x, sv[k].y, sv[k].dep, sv[k].invZ)) {
            behind = true; break;
        }
        QVector3D n = v.normal;
        if (QVector3D::dotProduct(n, eyeDir) < 0) n = -n; // double-sided
        double diffuse = qMax(0.0f, QVector3D::dotProduct(n, lightDir));
        double shade = qBound(0.0, node.ambient + node.lightIntensity * diffuse,
                              1.5);
        sv[k].u = v.u; sv[k].v = v.v;
        sv[k].r = qMin(1.0, v.r * shade);
        sv[k].g = qMin(1.0, v.g * shade);
        sv[k].b = qMin(1.0, v.b * shade);
        sv[k].a = v.a;
    }
    if (behind) continue;
    double minX = qMin(sv[0].x, qMin(sv[1].x, sv[2].x));
    double maxX = qMax(sv[0].x, qMax(sv[1].x, sv[2].x));
    double minY = qMin(sv[0].y, qMin(sv[1].y, sv[2].y));
    double maxY = qMax(sv[0].y, qMax(sv[1].y, sv[2].y));
    int x0 = qMax(0, int(std::floor(minX))), x1 = qMin(w - 1, int(std::ceil(maxX)));
    int y0 = qMax(0, int(std::floor(minY))), y1 = qMin(h - 1, int(std::ceil(maxY)));
    if (x0 > x1 || y0 > y1) continue;
    double area = (sv[1].x - sv[0].x) * (sv[2].y - sv[0].y) -
                  (sv[1].y - sv[0].y) * (sv[2].x - sv[0].x);
    if (std::abs(area) < 1e-9) continue;
    const QImage *texture =
        tex >= 0 && tex < mesh.textures.size() ? &mesh.textures[tex] : nullptr;
    for (int y = y0; y <= y1; y++) {
        uchar *line = img.scanLine(y);
        for (int x = x0; x <= x1; x++) {
            double px = x + 0.5, py = y + 0.5;
            double w0 = ((sv[1].x - px) * (sv[2].y - py) -
                         (sv[1].y - py) * (sv[2].x - px)) / area;
            double w1 = ((sv[2].x - px) * (sv[0].y - py) -
                         (sv[2].y - py) * (sv[0].x - px)) / area;
            double w2 = 1 - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            double invZ = w0 * sv[0].invZ + w1 * sv[1].invZ + w2 * sv[2].invZ;
            double z = persp ? 1.0 / invZ
                             : w0 * sv[0].dep + w1 * sv[1].dep + w2 * sv[2].dep;
            int di = y * w + x;
            if (float(z) >= depth[di]) continue;
            auto interp = [&](double SV::*f) {
                return (w0 * sv[0].*f * sv[0].invZ +
                        w1 * sv[1].*f * sv[1].invZ +
                        w2 * sv[2].*f * sv[2].invZ) / invZ;
            };
            double r = interp(&SV::r), g = interp(&SV::g),
                   b = interp(&SV::b), a = interp(&SV::a);
            if (texture) {
                double u = interp(&SV::u), v = interp(&SV::v);
                u = u - std::floor(u); v = v - std::floor(v);
                int tx = qMin(texture->width() - 1, int(u * texture->width()));
                int ty = qMin(texture->height() - 1, int(v * texture->height()));
                const uchar *tp = texture->constScanLine(ty) + tx * 4;
                r *= tp[0] / 255.0; g *= tp[1] / 255.0;
                b *= tp[2] / 255.0; a *= tp[3] / 255.0;
            }
            if (a <= 0.004) continue;
            if (a > 0.98) depth[di] = float(z);
            uchar *dst = line + x * 4;
            double da = dst[3] / 255.0;
            double outA = a + da * (1 - a);
            if (outA <= 0) continue;
            dst[0] = uchar(qBound(0.0, (r * a + dst[0] / 255.0 * da * (1 - a)) / outA, 1.0) * 255);
            dst[1] = uchar(qBound(0.0, (g * a + dst[1] / 255.0 * da * (1 - a)) / outA, 1.0) * 255);
            dst[2] = uchar(qBound(0.0, (b * a + dst[2] / 255.0 * da * (1 - a)) / outA, 1.0) * 255);
            dst[3] = uchar(outA * 255);
        }
    }
}

    if (drawEdges && !mesh.edges.isEmpty()) {
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(QColor(20, 20, 20, 210), qMax(1.0, w / 420.0)));
        for (auto &e : mesh.edges) {
            double ax, ay, bx, by, dep, inv;
            if (project(e.first, ax, ay, dep, inv) &&
                project(e.second, bx, by, dep, inv))
                p.drawLine(QPointF(ax, ay), QPointF(bx, by));
        }
        p.end();
    }
    if (node.camProjection == "curvilinear") {
        // radial remap of the perspective render (labelled approximation:
        // straight lines bow, centre unchanged, corners pulled in)
        double k = qBound(0.0, node.camCurve, 1.0) * 1.2; // theta max scale
        QImage out(w, h, QImage::Format_RGBA8888);
        out.fill(Qt::transparent);
        double cx = w / 2.0, cy = h / 2.0;
        double rmax = std::sqrt(cx * cx + cy * cy);
        for (int y = 0; y < h; y++) {
            uchar *line = out.scanLine(y);
            for (int x = 0; x < w; x++) {
                double dx = x + 0.5 - cx, dy = y + 0.5 - cy;
                double rn = std::sqrt(dx * dx + dy * dy) / rmax;
                double rs = k < 1e-6 ? rn
                                     : std::sin(rn * k) / std::sin(k);
                double f = rn < 1e-9 ? 1.0 : rs / rn;
                int sx = int(std::floor(cx + dx * f));
                int sy = int(std::floor(cy + dy * f));
                if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
                memcpy(line + x * 4, img.constScanLine(sy) + sx * 4, 4);
            }
        }
        return out;
    }
    return img;
}

QImage renderModelImage(Document &doc, const Node &node, double scale,
                        QPointF *offsetOut) {
    if (offsetOut) *offsetOut = {0, 0};
    int w = qMax(1, int(std::round(node.modelW * scale)));
    int h = qMax(1, int(std::round(node.modelH * scale)));
    QString resolved = resolveModelPath(doc, node);
    if (resolved.isEmpty() || !QFile::exists(resolved))
        return placeholderImage(w, h);
    QFileInfo fi(resolved);
    QString key = QString("%1|%2|%3|%4|%5|%6|%7|%8|%9|%10|%11|%12|%13x%14")
                      .arg(resolved)
                      .arg(fi.size())
                      .arg(fi.lastModified().toMSecsSinceEpoch())
                      .arg(node.camYaw, 0, 'f', 2).arg(node.camPitch, 0, 'f', 2)
                      .arg(node.camDist, 0, 'f', 4).arg(node.camFov, 0, 'f', 2)
                      .arg(node.camTargetX, 0, 'f', 3).arg(node.camTargetY, 0, 'f', 3)
                      .arg(node.camTargetZ, 0, 'f', 3)
                      .arg(node.lightYaw, 0, 'f', 1).arg(node.lightPitch, 0, 'f', 1)
                      .arg(w).arg(h) +
                  QString("|%1|%2|%3|%4|%5|%6").arg(node.lightIntensity, 0, 'f', 3)
                                   .arg(node.ambient, 0, 'f', 3)
                                   .arg(node.camProjection)
                                   .arg(node.obliqueAngle, 0, 'f', 2)
                                   .arg(node.obliqueScale, 0, 'f', 3)
                                   .arg(node.camCurve, 0, 'f', 3);
    auto cached = doc.modelRenderCache.find(key);
    if (cached != doc.modelRenderCache.end()) return cached.value();

    const Mesh &mesh = loadMesh(resolved);
    if (!mesh.ok) return placeholderImage(w, h);

    QImage img = renderMeshImage(mesh, node, w, h, 0, false);
    if (doc.modelRenderCache.size() > 64) doc.modelRenderCache.clear();
    doc.modelRenderCache[key] = img;
    return img;
}

// ---- primitives: parametric generated mesh, manifest only, no file ----
namespace {
void primVert(Mesh &m, QVector3D pos, QVector3D normal, const QColor &c, int face,
              bool hasNormal = true) {
    MVert v;
    v.pos = pos; v.normal = normal; v.hasNormal = hasNormal; v.face = face;
    v.r = c.redF(); v.g = c.greenF(); v.b = c.blueF(); v.a = c.alphaF();
    m.tris.append(v);
}
QColor faceColor(const Node &node, int face) {
    if (face >= 0 && face < node.faceColors.size() &&
        !node.faceColors[face].isEmpty())
        return QColor(node.faceColors[face]);
    return QColor(node.primColor);
}
Mesh buildPrimitiveMesh(const Node &node) {
    Mesh m;
    m.format = "primitive";
    float hx = float(qMax(0.01, node.primW) / 2), hy = float(qMax(0.01, node.primH) / 2),
          hz = float(qMax(0.01, node.primD) / 2);
    int seg = qBound(3, node.primSegments, 256);
    int rings = qBound(2, node.primRings, 128);
    if (node.primKind == "box") {
        struct Face { QVector3D n; QVector3D c[4]; };
        QVector<Face> faces = {
            {{1, 0, 0}, {{hx, -hy, hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {hx, hy, hz}}},
            {{-1, 0, 0}, {{-hx, -hy, -hz}, {-hx, -hy, hz}, {-hx, hy, hz}, {-hx, hy, -hz}}},
            {{0, 1, 0}, {{-hx, hy, hz}, {hx, hy, hz}, {hx, hy, -hz}, {-hx, hy, -hz}}},
            {{0, -1, 0}, {{-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, -hy, hz}, {-hx, -hy, hz}}},
            {{0, 0, 1}, {{-hx, -hy, hz}, {hx, -hy, hz}, {hx, hy, hz}, {-hx, hy, hz}}},
            {{0, 0, -1}, {{hx, -hy, -hz}, {-hx, -hy, -hz}, {-hx, hy, -hz}, {hx, hy, -hz}}},
        };
        for (int i = 0; i < 6; i++) {
            if (i == 4 && node.primHideFront) continue; // +Z front: dollhouse view
            QColor c = faceColor(node, i);
            for (int k : {0, 1, 2, 0, 2, 3})
                primVert(m, faces[i].c[k], faces[i].n, c, i);
        }
        QVector3D v[8] = {{-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz},
                          {-hx, hy, -hz}, {-hx, -hy, hz},  {hx, -hy, hz},
                          {hx, hy, hz},   {-hx, hy, hz}};
        int e[12][2] = {{0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},
                        {0,4},{1,5},{2,6},{3,7}};
        for (auto &pr : e) m.edges.append({v[pr[0]], v[pr[1]]});
    } else if (node.primKind == "sphere") {
        QColor c = QColor(node.primColor);
        auto pt = [&](int ring, int s) {
            double phi = M_PI * ring / rings;         // 0 top .. pi bottom
            double th = 2 * M_PI * s / seg;
            return QVector3D(float(hx * std::sin(phi) * std::sin(th)),
                             float(hy * std::cos(phi)),
                             float(hz * std::sin(phi) * std::cos(th)));
        };
        auto nrm = [&](QVector3D p) {
            return QVector3D(float(p.x() / (hx * hx)), float(p.y() / (hy * hy)),
                             float(p.z() / (hz * hz))).normalized();
        };
        for (int r = 0; r < rings; r++)
            for (int s = 0; s < seg; s++) {
                QVector3D a = pt(r, s), b = pt(r, s + 1), cc = pt(r + 1, s + 1),
                          d = pt(r + 1, s);
                for (auto &p : {a, d, cc, a, cc, b})
                    primVert(m, p, nrm(p), c, -1, node.primSmooth);
            }
        for (int s = 0; s < seg; s++) {
            double t0 = 2 * M_PI * s / seg, t1 = 2 * M_PI * (s + 1) / seg;
            m.edges.append({{float(hx * std::sin(t0)), 0, float(hz * std::cos(t0))},
                            {float(hx * std::sin(t1)), 0, float(hz * std::cos(t1))}});
            double p0 = M_PI * s / seg, p1 = M_PI * (s + 1) / seg;
            m.edges.append({{0, float(hy * std::cos(p0)), float(hz * std::sin(p0))},
                            {0, float(hy * std::cos(p1)), float(hz * std::sin(p1))}});
            m.edges.append({{float(hx * std::sin(p0)), float(hy * std::cos(p0)), 0},
                            {float(hx * std::sin(p1)), float(hy * std::cos(p1)), 0}});
        }
    } else { // cylinder | cone
        bool cone = node.primKind == "cone";
        QColor side = QColor(node.primColor);
        auto ringPt = [&](double y, double scale, int s) {
            double th = 2 * M_PI * s / seg;
            return QVector3D(float(hx * scale * std::sin(th)), float(y),
                             float(hz * scale * std::cos(th)));
        };
        for (int s = 0; s < seg; s++) {
            QVector3D a = ringPt(-hy, 1, s), b = ringPt(-hy, 1, s + 1);
            QVector3D cc = cone ? QVector3D(0, float(hy), 0) : ringPt(hy, 1, s + 1);
            QVector3D d = cone ? QVector3D(0, float(hy), 0) : ringPt(hy, 1, s);
            auto sn = [&](QVector3D p) {
                QVector3D n(float(p.x() / (hx * hx)), cone ? float(0.5 / hy) : 0.0f,
                            float(p.z() / (hz * hz)));
                return n.normalized();
            };
            QVector<QVector3D> quad = cone ? QVector<QVector3D>{a, b, cc}
                                           : QVector<QVector3D>{a, b, cc, a, cc, d};
            for (auto &p : quad) primVert(m, p, sn(p), side, -1, node.primSmooth);
            // caps: bottom always, top for cylinder
            primVert(m, {0, float(-hy), 0}, {0, -1, 0}, faceColor(node, 3), 3);
            primVert(m, b, {0, -1, 0}, faceColor(node, 3), 3);
            primVert(m, a, {0, -1, 0}, faceColor(node, 3), 3);
            if (!cone) {
                primVert(m, {0, float(hy), 0}, {0, 1, 0}, faceColor(node, 2), 2);
                primVert(m, d, {0, 1, 0}, faceColor(node, 2), 2);
                primVert(m, cc, {0, 1, 0}, faceColor(node, 2), 2);
            }
            m.edges.append({a, b});
            if (!cone) m.edges.append({d, cc});
            if (s % qMax(1, seg / 4) == 0) m.edges.append({a, cc});
        }
    }
    finishMesh(m);
    return m;
}
} // namespace

Node makePrimitiveNode(const QString &kind, const QString &name) {
    Node n;
    n.id = newId();
    n.type = "primitive";
    n.primKind = QStringList{"box", "sphere", "cylinder", "cone"}.contains(kind)
                     ? kind : "box";
    n.name = name.isEmpty() ? n.primKind : name;
    n.modelW = 420; n.modelH = 340;
    n.camYaw = -35; n.camPitch = 20; n.camFov = 40;
    if (n.primKind == "box")
        n.faceColors = {"#c96f4a", "#4a7bc9", "#d9d3c3",
                        "#5a5348", "#7bc94a", "#b8b0a4"}; // R L top bottom front back
    return n;
}
QRectF primitiveLocalBounds(const Node &node) {
    return QRectF(0, 0, qMax(1.0, node.modelW), qMax(1.0, node.modelH));
}
int primitiveTriCount(const Node &node) {
    return int(buildPrimitiveMesh(node).tris.size()) / 3;
}
QImage renderPrimitiveImage(Document &doc, const Node &node, double scale,
                            QPointF *offsetOut) {
    if (offsetOut) *offsetOut = {0, 0};
    int w = qMax(1, int(std::round(node.modelW * scale)));
    int h = qMax(1, int(std::round(node.modelH * scale)));
    QString key = QString("prim|%1|%2|%3|%4|%5|%6|%7|%8|%9|%10|%11|%12|%13|%14|%15|%16|%17|%18|%19x%20")
                      .arg(node.primKind).arg(node.primW).arg(node.primH)
                      .arg(node.primD).arg(node.primColor)
                      .arg(node.faceColors.join(","))
                      .arg(node.primFlipped).arg(node.primHideFront)
                      .arg(node.primEdges).arg(node.primSmooth)
                      .arg(node.primSegments).arg(node.primRings)
                      .arg(node.camYaw, 0, 'f', 2).arg(node.camPitch, 0, 'f', 2)
                      .arg(node.camDist, 0, 'f', 4).arg(node.camFov, 0, 'f', 2)
                      .arg(node.lightYaw, 0, 'f', 1).arg(node.lightPitch, 0, 'f', 1)
                      .arg(w).arg(h) +
                  QString("|%1|%2|%3|%4|%5|%6|%7|%8|%9")
                      .arg(node.lightIntensity, 0, 'f', 3).arg(node.ambient, 0, 'f', 3)
                      .arg(node.camTargetX).arg(node.camTargetY).arg(node.camTargetZ)
                      .arg(node.camProjection).arg(node.obliqueAngle, 0, 'f', 2)
                      .arg(node.obliqueScale, 0, 'f', 3).arg(node.camCurve, 0, 'f', 3);
    auto cached = doc.modelRenderCache.find(key);
    if (cached != doc.modelRenderCache.end()) return cached.value();
    Mesh mesh = buildPrimitiveMesh(node);
    // flipped = inside faces (room/dome); hide-front = double-sided dollhouse;
    // otherwise solid outside faces
    int cull = node.primFlipped ? 1 : node.primHideFront ? 0 : 2;
    QImage img = renderMeshImage(mesh, node, w, h, cull, node.primEdges);
    if (doc.modelRenderCache.size() > 64) doc.modelRenderCache.clear();
    doc.modelRenderCache[key] = img;
    return img;
}

bool exportModelFrames(Document &doc, const Node &node, int frames,
                       const QString &outPath, QString *err,
                       QJsonObject *manifestOut) {
    if (node.type != "model" && node.type != "primitive") {
        if (err) *err = "select a model or primitive layer";
        return false;
    }
    frames = qBound(1, frames, 360);
    int fw = qMax(1, int(std::round(node.modelW)));
    int fh = qMax(1, int(std::round(node.modelH)));
    QImage strip(fw * frames, fh, QImage::Format_RGBA8888);
    strip.fill(Qt::transparent);
    QPainter p(&strip);
    QJsonArray frameArr;
    ModelInfo info = modelInfo(doc, node);
    for (int i = 0; i < frames; i++) {
        Node copy = node;
        copy.camYaw = node.camYaw + 360.0 * i / frames;
        QImage frame = node.type == "primitive"
                           ? renderPrimitiveImage(doc, copy, 1.0)
                           : renderModelImage(doc, copy, 1.0);
        p.drawImage(i * fw, 0, frame);
        QRect bbox = alphaBBox(frame);
        frameArr.append(QJsonObject{
            {"index", i}, {"yaw", copy.camYaw}, {"pitch", copy.camPitch},
            {"x", i * fw}, {"y", 0}, {"w", fw}, {"h", fh},
            {"trim", QJsonObject{{"x", bbox.x()}, {"y", bbox.y()},
                                 {"w", bbox.width()}, {"h", bbox.height()}}},
            {"origin", QJsonObject{{"x", fw / 2}, {"y", fh}}}});
    }
    p.end();
    if (!saveImageFile(strip, outPath, 100, err)) return false;
    QJsonObject manifest{
        {"name", node.name},
        {"model", QJsonObject{{"path", node.modelPath}, {"hash", node.modelHash},
                              {"status", info.status}, {"format", info.format}}},
        {"camera", cameraJson(node)},
        {"light", QJsonObject{{"yaw", node.lightYaw}, {"pitch", node.lightPitch},
                              {"intensity", node.lightIntensity},
                              {"ambient", node.ambient}}},
        {"frame_w", fw}, {"frame_h", fh}, {"frames", frameArr},
        {"triangles", node.type == "primitive" ? primitiveTriCount(node)
                                               : info.triCount},
        {"bounds3d", QJsonObject{
            {"min", QJsonArray{info.boundsMin.x(), info.boundsMin.y(), info.boundsMin.z()}},
            {"max", QJsonArray{info.boundsMax.x(), info.boundsMax.y(), info.boundsMax.z()}}}}};
    if (!info.unsupported.isEmpty())
        manifest["unsupported"] = QJsonArray::fromStringList(info.unsupported);
    if (node.type == "primitive")
        manifest["primitive"] = QJsonObject{
            {"kind", node.primKind},
            {"prim_size", QJsonArray{node.primW, node.primH, node.primD}},
            {"color", node.primColor},
            {"face_colors", QJsonArray::fromStringList(node.faceColors)},
            {"flipped", node.primFlipped}, {"hide_front", node.primHideFront}};
    QString manifestPath = outPath + ".json";
    QFile mf(manifestPath);
    if (mf.open(QIODevice::WriteOnly))
        mf.write(QJsonDocument(manifest).toJson(QJsonDocument::Indented));
    if (manifestOut) *manifestOut = manifest;
    return true;
}

} // namespace pp
