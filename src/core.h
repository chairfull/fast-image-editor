#pragma once
#include <QImage>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QString>
#include <QTransform>
#include <QVector>
#include <QHash>
#include <QPair>
#include <QPainter>
#include <QFont>
#include <QVector3D>

namespace pp {

constexpr int TILE = 256;
constexpr int MAX_DEPTH = 16;

QString newId();
QString sha256Hex(const QByteArray &data);
QString fileSha256(const QString &path);
QImage loadImageFile(const QString &path, QString *err = nullptr);
bool saveImageFile(const QImage &img, const QString &path, int quality = 90, QString *err = nullptr);

struct Filter {
    QString type;
    QMap<QString, double> params;
    bool enabled = true;
    QJsonObject toJson() const;
    static Filter fromJson(const QJsonObject &o);
};
struct ParamSpec { QString name; double min, max, def; };
QVector<ParamSpec> filterParamSpecs(const QString &type);
QStringList filterTypes();
Filter defaultFilter(const QString &type);
QImage applyFilterCpu(const QImage &in, const Filter &f);
QImage applyFiltersCpu(QImage img, const QVector<Filter> &fs);
// GLSL fragment shader implementing the same filters; uniforms:
// sampler2D uTex; int uType; vec4 uP; vec2 uTexel;
extern const char *FILTER_FRAG;
int filterTypeIndex(const QString &type);
void filterParamsVec4(const Filter &f, float out[4]);

struct Marker {
    QString id, name, type = "point"; // point|box|polygon
    double x = 0, y = 0, w = 0, h = 0;
    QVector<QPointF> points;
    QJsonObject toJson() const;
    static Marker fromJson(const QJsonObject &o);
};
struct Placement {
    QString symbolId;
    bool useCell = true;
    int cellX = 0, cellY = 0;
    double x = 0, y = 0, rotation = 0, scaleX = 1, scaleY = 1;
    bool flipX = false, flipY = false;
    QString variant; // "group=option"
    QJsonObject toJson() const;
    static Placement fromJson(const QJsonObject &o);
};
struct Island {
    int x = 0, y = 0, w = 0, h = 0;
    QString hash; // tile-store image of the trimmed island rect
    QVector<QPointF> contour; // alpha outline, island-local coords
    bool alphaContour = false; // alpha comes from contour; stored RGB opaque
    QJsonObject toJson() const;
    static Island fromJson(const QJsonObject &o);
};
struct Node {
    QString id, name, type = "raster"; // raster|group|instance|stamp|marker|text|shape|model|primitive|fill
    bool visible = true;
    bool inheritAlpha = false; // Krita clipping: clipped to alpha below in same group/symbol
    bool alphaLock = false; // preserve transparency while painting
    double opacity = 1.0;
    QString blend = "normal";
    QString exportMode = "inherit"; // inherit|separate|flatten|omit|data
    QString storage = "inherit"; // inherit|lossless|photo95|photo90 (raster tiles)
    QStringList tags;
    double x = 0, y = 0, scaleX = 1, scaleY = 1, rotation = 0;
    bool flipX = false, flipY = false;
    int frame = -1; // -1 = all frames
    QString variantGroup, variantOption;
    QVector<Filter> filters;
    // raster
    QMap<QString, QString> tiles; // "tx,ty" -> tile hash
    int contentW = 0, contentH = 0;
    QString sourcePath, sourceHash;
    bool linked = false;
    // source-preserving kitbash: original encoded bytes in blob store;
    // tiles empty, pixel edits land in deltaTiles, erase in mask.
    QString sourceBlob, sourceFormat, sourceQuality; // quality: original|photo95|photo90
    int sourceOrigW = 0, sourceOrigH = 0; // pre use-size dims, 0 = content dims
    QMap<QString, QString> deltaTiles;
    QVector<Island> islands; // crunched alpha islands (instead of tiles)
    QMap<QString, QString> maskTiles;
    bool maskEnabled = false, maskInvert = false;
    // group
    QVector<Node> children;
    // instance / stamp
    QString symbolId;
    QString clipName;
    int clipFrame = 0;
    QMap<QString, QString> variantChoices;
    double gridW = 64, gridH = 64;
    QVector<Placement> placements;
    // marker
    QVector<Marker> markers;
    // text (font referenced, never packed; layout cache, no baked pixels)
    QString text, fontFamily = "DejaVu Sans", fontStyle = "Regular";
    QString fontPath, fontHash; // path hint, relative to doc when possible
    QStringList fontFallbacks;
    double fontSize = 48, letterSpacing = 0, lineHeight = 1.0, boxW = 0;
    QString align = "left", textColor = "#1e1e1e", strokeColor = "#000000";
    double textStrokeW = 0;
    QString anchor = "tl"; // tl tc tr ml mc mr bl bc br
    QJsonObject textLayout; // cached glyphs/lines/bounds (see FORMAT.md)
    // shape (basic semantic geometry, not full SVG)
    QString shapeKind = "rect"; // rect|rounded|ellipse|polygon|polyline|path
    QVector<QPointF> shapePoints; // polygon/polyline/path anchors, local coords
    QVector<QPointF> shapeCtrls; // path cubic controls, 2 per segment
    double shapeW = 100, shapeH = 100, cornerRadius = 12;
    QString shapeMode = "both"; // filled|outline|both (nothing fancier)
    QString fill = "#3a7bd5", fill2; // fill2 set = linear gradient fill->fill2
    QString shapeStroke = "#1e1e1e"; // outline colour
    double shapeStrokeW = 2; // outline width
    QString semanticTag = "none"; // none|hitbox|spawn|placement|trigger|collision|custom
    // model (referenced glTF/OBJ, never packed; static meshes only)
    QString modelPath, modelHash; // path hint, relative to doc when possible
    double modelW = 320, modelH = 240;
    double camYaw = -35, camPitch = 20, camDist = 0; // dist 0 = fit
    double camFov = 40, camTargetX = 0, camTargetY = 0, camTargetZ = 0;
    QString camProjection = "perspective"; // perspective|ortho|oblique|curvilinear
    double obliqueAngle = 45, obliqueScale = 0.5; // depth-axis angle deg / foreshorten
    double camCurve = 0.5; // curvilinear strength 0..1 (radial remap)
    double lightYaw = -40, lightPitch = 50, lightIntensity = 1.0, ambient = 0.35;
    // primitive (parametric generated mesh, manifest only; camera/light/size
    // share the model fields above)
    QString primKind = "box"; // box|sphere|cylinder|cone
    double primW = 2, primH = 2, primD = 2; // box W/H/D; sphere/cyl/cone: W=diameter, H=height
    QString primColor = "#b8b0a4";
    QStringList faceColors; // box: right,left,top,bottom,front,back (empty = primColor)
    bool primFlipped = false; // render inside faces (room interior / dome)
    bool primHideFront = false; // box: skip +Z face (dollhouse room view)
    bool primEdges = false; // edge overlay lines
    bool primSmooth = true; // sphere/cylinder/cone smooth shading
    int primSegments = 32, primRings = 16;
    // solid fill (one colour, manifest only; bounds in shapeW/shapeH,
    // colour in fill, optional 2-stop gradient fill->fill2)
    // perspective quad (no scene camera): corners in node-local coords,
    // authoritative; tilt params regenerate them from local bounds.
    bool hasPersp = false;
    QVector<QPointF> perspCorners; // TL TR BR BL
    double tiltX = 0, tiltY = 0, perspDist = 800;
    QTransform transform() const;
    QJsonObject toJson() const;
    static Node fromJson(const QJsonObject &o);
};
struct VariantGroup { QString name; QStringList options; QString def; };
struct Clip { QString name; int start = 0, end = 0; double fps = 12; QString mode = "loop"; };
struct Symbol {
    QString id, name;
    int w = 0, h = 0;
    QVector<Node> nodes;
    QVector<VariantGroup> variantGroups;
    QVector<Clip> clips;
    QJsonObject toJson() const;
    static Symbol fromJson(const QJsonObject &o);
};

struct TileStore {
    QHash<QString, QImage> cache;
    QVector<QString> cacheOrder; // LRU, front = oldest
    int cacheCap = 640; // decoded tiles kept (~256 KB each); in-file only evict
    QHash<QString, QPair<qint64, qint64>> fileOffsets; // hash -> (payload offset, payload len)
    QSet<QString> inFile;
    QSet<QString> settledLossy; // "hash@quality": record already lossy-encoded at that quality
    QString filePath;
    QImage get(const QString &hash);
    QImage peek(const QString &hash) const { return cache.value(hash); } // no decode
    QImage decode(const QString &hash) const; // file read+decode, no cache (thread-safe)
    void insert(const QString &hash, const QImage &img); // cache + evict over cap
    QString put(const QImage &tile); // returns hash
    QString putTemp(const QImage &tile); // deferred hash, resolved on save
    void clearCache() { cache.clear(); cacheOrder.clear(); }
};

struct BlobStore {
    QHash<QString, QByteArray> cache; // hash -> encoded source bytes
    QHash<QString, QString> formats;
    QHash<QString, QPair<qint64, qint64>> fileOffsets;
    QSet<QString> inFile;
    QString filePath;
    QByteArray get(const QString &hash);
    bool has(const QString &hash) const {
        return cache.contains(hash) || fileOffsets.contains(hash);
    }
    QString put(const QByteArray &bytes, const QString &format); // content-addressed
    qint64 bytesOf(const QString &hash);
};

struct Document {
    QString name = "untitled";
    int w = 1920, h = 1080;
    QString rootId;
    QVector<Symbol> symbols;
    TileStore tiles;
    BlobStore blobs;
    QHash<QString, QImage> sourceCache; // decoded source images by blob/path key
    QHash<QString, QImage> modelRenderCache; // (hash,camera,light,size) -> render
    QHash<QString, QImage> composedTileCache; // lazy per-tile compose (bounded)
    QVector<QString> composedTileOrder;
    QImage preview; // embedded PREV, shown under streaming tiles (root only)
    QStringList palette; // doc palette (empty = palette lives in QSettings only)
    QString sourceDefault = "embed"; // embed|linked (import default)
    QString storageDefault = "lossless"; // lossless|photo95|photo90
    QString filePath;
    int generation = 0;
    // pack state as loaded/last saved: manifest bytes (no-op save check) and
    // end of last complete record (torn-tail truncation before append)
    QByteArray lastManifest;
    qint64 packValidBytes = -1, packFileBytes = -1;
    Symbol *symbol(const QString &id);
    const Symbol *symbol(const QString &id) const;
    Symbol *symbolByName(const QString &name);
    Symbol *root();
    const Symbol *root() const;
    QJsonObject manifest() const;
    static bool fromManifest(const QJsonObject &o, Document &doc, QString *err);
    QSet<QString> referencedTiles() const;
    QSet<QString> referencedBlobs() const;
};

Document makeDocument(const QString &name, int w, int h);
Node *findNode(Symbol &sym, const QString &nameOrId);
Node *findNodeDeep(QVector<Node> &nodes, const QString &nameOrId);
QStringList nodeNames(const Symbol &sym);
// path root->node (inclusive), empty if absent
QVector<Node *> findNodePath(Symbol &sym, const QString &nameOrId);
QVector<Node> *parentList(Symbol &sym, const QString &id, Node **parentGroup = nullptr);
QString effectiveStorage(const Document &doc, const Node &node);
// one nesting level: group children are flat; deeper structure = symbol
bool groupNodes(Symbol &sym, const QStringList &ids, const QString &name, QString *err,
                QString *groupId = nullptr);
bool ungroupNode(Symbol &sym, const QString &id, QString *err, Document *doc = nullptr);
bool moveNode(Symbol &sym, const QString &id, const QString &parentGroupId, int index,
              QString *err);
bool deleteNode(Symbol &sym, const QString &id);
Node *duplicateNode(Symbol &sym, const QString &id); // sibling copy, nullptr if absent

// symbols: creation / library ops (GUI op = CLI op)
QString uniqueSymbolName(const Document &doc, const QString &base);
QRectF nodeLocalBounds(Document &doc, const Node &node); // before node.transform()
QRectF nodeParentBounds(Document &doc, const Node &node); // after node.transform()
int symbolInstanceCount(const Document &doc, const QString &symbolId);
Symbol *createSymbol(Document &doc, const QString &name, int w, int h);
bool convertToSymbol(Document &doc, Symbol &parent, const QStringList &ids,
                     const QString &name, QString *err, QString *symbolId = nullptr,
                     QString *instanceId = nullptr);
Symbol *duplicateSymbol(Document &doc, const QString &symbolId, const QString &name = {});
bool renameSymbol(Document &doc, const QString &symbolId, const QString &name, QString *err);
bool deleteSymbol(Document &doc, const QString &symbolId, bool deleteInstances,
                  QString *err, int *instances = nullptr);
bool placeInstance(Document &doc, Symbol &parent, const QString &symbolId, double x, double y,
                   const QString &name, QString *err, QString *instanceId = nullptr);
bool swapInstanceSymbol(Document &doc, Symbol &parent, const QString &nodeId,
                        const QString &newSymbolId, QString *err);
bool breakApartInstance(Document &doc, Symbol &parent, const QString &nodeId,
                        QString *err, QString *groupId = nullptr);
bool upsertVariantGroup(Symbol &sym, const VariantGroup &group, QString *err);
bool upsertClip(Symbol &sym, const Clip &clip, QString *err);
bool deleteMarker(Symbol &sym, const QString &nameOrId);
bool stampPlace(Node &stamp, int cellX, int cellY, bool erase);

// cycle check: may parentSymbol contain an instance/stamp of targetSymbol?
bool canContain(const Document &doc, const QString &parentId, const QString &targetId, QString *cyclePath);
bool validateDag(const Document &doc, QString *err);

// kit-bash
Node importImageAsLayer(Document &doc, const QString &path, bool linked, QString *err,
                        int fitW = 0, int fitH = 0);
Node importImageDataAsLayer(Document &doc, const QImage &img, const QString &name);
bool relinkLayer(Document &doc, Node &node, const QString &path, QString *err,
                 bool resetDelta = false);
// embed <-> link toggle for a source layer; err if no source to embed/link
bool setSourceMode(Document &doc, Node &node, const QString &mode, QString *err);
bool hasSourceBase(const Node &node); // blob or linked source present
bool sourceMissing(Document &doc, const Node &node);
QString storageKind(Document &doc, const Node &node); // source|source+delta|linked|missing|tiles|islands|empty
qint64 nodeStoredBytes(Document &doc, const Node &node);
bool floodFillLayer(Document &doc, Node &node, QPointF localPos, QColor color);
void sliceIntoTiles(Document &doc, Node &node, const QImage &img);
QImage composeRaster(Document &doc, const Node &node); // bbox image, mask applied; offset via rasterOffset
QPoint rasterOffset(const Node &node);
void paintStamp(Document &doc, Node &node, QPointF localPos, double radius, QColor color, bool erase);
QRect alphaBBox(const QImage &img);

// rendering
struct DrawItem {
    QImage img;
    QTransform xf; // image pixels -> canvas (may be projective: perspective)
    QVector<Filter> filters;
    QString blend = "normal";
    double opacity = 1.0;
    QString name;
    bool dataOnly = false; // semantic area: GUI overlay, skipped in flatten/export
    QImage clip; // inherit-alpha: alpha of everything below in same group/symbol
    QTransform clipXf; // clip pixels -> canvas
};
// multiply layer alpha by item.clip (inherit alpha); no-op without clip
QImage applyClipAlpha(QImage layer, const DrawItem &item);
struct PlacedMarker { Marker marker; QTransform xf; QString nodeName; };
// Lazy viewport streaming (GUI): plain raster nodes emit per-tile items for
// tiles intersecting viewport (canvas/symbol coords); undecoded tiles are
// reported in missing instead of decoded. Export/save never pass this, so
// they stay full-res exact. Filtered/perspective/flattened nodes stay eager.
struct LazyMissing {
    QString tileHash; // decode via TileStore::decode (empty if source)
    QString sourceKey; // sourceCache key (empty if tile)
    QString nodeId;
    QPointF center; // canvas coords, for centre-out priority
};
struct LazyOptions {
    QRectF viewport; // canvas coords; empty = everything
    QVector<LazyMissing> *missing = nullptr;
};
void collectItems(Document &doc, const Symbol &sym, const QTransform &base, double opacity,
                  const QMap<QString, QString> &choices, int frame, int depth,
                  QVector<DrawItem> &items, QVector<PlacedMarker> *markers = nullptr,
                  double imgScale = 1.0, const LazyOptions *lazy = nullptr);
// decode a source image without touching caches (worker-thread safe given
// blob bytes / path); key matches sourceCache keying
QString sourceCacheKey(const Node &node);
QImage decodeSourceBytes(const QByteArray &bytes);
QImage decodeSourceFile(const QString &path);
QImage renderSymbolCpu(Document &doc, const Symbol &sym, double scale = 1.0,
                       const QMap<QString, QString> &choices = {}, int frame = -1);
QImage renderNodeCpu(Document &doc, const Symbol &parent, const Node &node, QSize canvas);
QPainter::CompositionMode blendMode(const QString &blend);

// format (.ppaint append-only pack)
// effort 1 = compact: stronger lossless re-encode, keep smaller; lossy tiles copied verbatim
bool saveDocument(Document &doc, const QString &path, bool forceFull, QString *err,
                  qint64 *bytesWritten = nullptr, int effort = 0);
// count referenced tile/blob records missing or CRC-corrupt (0 = sound);
// export refuses rather than silently rendering holes
int verifyRecords(Document &doc, QString *err = nullptr, bool crc = true);
bool loadDocument(const QString &path, Document &doc, QString *err);
bool extractPreview(const QString &path, const QString &outPath, QString *err, qint64 *previewBytes = nullptr);
QJsonObject inspectDocument(const QString &path, QString *err);
bool unpackDocument(const QString &path, const QString &outDir, QString *err);

// crunch: best storage per layer (source-preserve, dedup, prune, islands,
// alpha-aware lossy, use-size). Lossy steps only when opts.lossy set.
struct CrunchOpts {
    QString lossy; // ""|photo90|photo95|jxl (jxl: reported unsupported, webp fallback)
    bool useSize = false;
    bool dryRun = false;
};
QJsonObject crunchDocument(Document &doc, const CrunchOpts &opts, QString *err);

// export
bool exportFlatten(Document &doc, const QString &outPath, QString *err);
bool exportSeparate(Document &doc, const QString &outDir, QString *err, QJsonObject *manifestOut = nullptr,
                    bool outlineText = false);
// text / fonts / shapes / perspective
struct FontResolution {
    QFont font;
    QString status; // linked|shared|system|fallback|builtin
    QString resolvedPath, familyUsed;
    bool missing = false; // requested font not found; fallback/builtin in use
};
QString sharedFontDir();
FontResolution resolveFont(const Document &doc, const Node &node);
QJsonObject layoutText(Document &doc, const Node &node); // glyphs/lines/bounds
void refreshTextLayout(Document &doc, Node &node);
QRectF textLocalBounds(Document &doc, const Node &node);
QImage renderTextImage(Document &doc, const Node &node, double scale, QPointF *offsetOut = nullptr);
QPainterPath shapePath(const Node &node);
QRectF shapeLocalBounds(const Node &node);
QImage renderShapeImage(Document &doc, const Node &node, double scale, QPointF *offsetOut = nullptr);
QVector<QPointF> perspCornersFor(const QRectF &bounds, double tiltX, double tiltY, double dist);
bool setPerspective(Document &doc, Node &node, double tiltX, double tiltY, double dist, QString *err);
bool setPerspectiveCorners(Node &node, const QVector<QPointF> &corners, QString *err);
void clearPerspective(Node &node);
QJsonObject fontsJson(Document &doc); // pollable: required + resolved/missing + glyphs
// 3D model reference (static glTF/GLB/OBJ; file never packed)
struct ModelInfo {
    bool ok = false, missing = false, hashMismatch = false;
    QString status; // ok|missing|hash-mismatch|error
    QString format, resolvedPath, error;
    int triCount = 0, vertexCount = 0;
    QVector3D boundsMin, boundsMax;
    QStringList unsupported; // skinning, morphs, extensions, ...
};
QString resolveModelPath(const Document &doc, const Node &node);
ModelInfo modelInfo(Document &doc, const Node &node); // parse only, no render
QJsonObject modelsJson(Document &doc); // pollable: ref/status/tris/bounds
Node makeModelNode(Document &doc, const QString &path, const QString &name, QString *err);
bool relinkModel(Document &doc, Node &node, const QString &path, QString *err);
QRectF modelLocalBounds(const Node &node);
QImage renderModelImage(Document &doc, const Node &node, double scale,
                        QPointF *offsetOut = nullptr);
bool exportModelFrames(Document &doc, const Node &node, int frames,
                       const QString &outPath, QString *err,
                       QJsonObject *manifestOut = nullptr);
// primitives + solid fill (parametric/manifest-only, no tiles, no file)
Node makePrimitiveNode(const QString &kind, const QString &name = {});
QRectF primitiveLocalBounds(const Node &node);
QImage renderPrimitiveImage(Document &doc, const Node &node, double scale,
                            QPointF *offsetOut = nullptr);
int primitiveTriCount(const Node &node);
// camera projection quick options (model + primitive share the camera)
QStringList cameraPresets(); // perspective ortho isometric dimetric trimetric
                             // cabinet cavalier military top front side curvilinear
bool applyCameraPreset(Node &node, const QString &preset, QString *err = nullptr);
QString cameraPresetName(const Node &node); // exact preset or "" (custom)
QJsonObject cameraJson(const Node &node);
Node makeFillNode(const QString &color, double w, double h, const QString &name = {});
QRectF fillLocalBounds(const Node &node);
QImage renderFillImage(const Node &node, double scale, QPointF *offsetOut = nullptr);
// paintable mask (any node type; greyscale tiles in node-local coords)
void ensureMask(Document &doc, Node &node); // materialise white mask over local bounds
void paintMaskStamp(Document &doc, Node &node, QPointF localPos, double radius, int value);
bool maskOp(Document &doc, Node &node, const QString &op, int value, QString *err);
QImage maskThumbnail(Document &doc, const Node &node, int size = 28);
QJsonObject exportDataJson(Document &doc, bool outlineText = false); // texts/shapes/fonts
bool importSvg(Document &doc, Symbol &sym, const QString &path, QString *err,
               QJsonObject *report = nullptr);
bool exportSvg(Document &doc, const QString &outPath, bool outlineText, QString *err);
QJsonObject stampExportJson(Document &doc);
QPointF documentOrigin(Document &doc);

// drop popup dispatch (GUI popup = these actions; CLI drop-plan mirrors it)
QString dropCategory(const QString &path); // image|ppaint|svg|font|model|palette|unknown
struct DropContext {
    bool hasSelectedRaster = false;
    bool hasSelectedText = false;
    bool hasSelectedNode = false;
};
QStringList dropActions(const QString &category, const DropContext &ctx);
QString dropActionLabel(const QString &action);
QJsonObject dropPlanJson(const QStringList &files, const DropContext &ctx);
QStringList parsePaletteFile(const QString &path, QString *err = nullptr); // .gpl/.json
int importSymbolsFrom(Document &doc, Document &other, QString *err = nullptr);
bool linkFontFile(Document &doc, Node &node, const QString &path, QString *err = nullptr);
bool copyFontToShared(const QString &path, QString *err = nullptr);
bool setMaskFromFile(Document &doc, Node &node, const QString &path, QString *err = nullptr);

// per-tab workspace, persisted outside the .ppaint (QSettings)
struct Workspace {
    double zoom = 1;
    double panX = 40, panY = 40;
    bool fitted = false;
    QString selectedId;
    QString tool = "move";
    double brushSize = 24;
    QString color = "#1e1e1e";
    bool markers = true;
    QMap<QString, QString> variantChoices;
    QString clipName;
    int clipFrame = 0;
    QStringList folded; // group ids
    QJsonObject toJson() const;
    static Workspace fromJson(const QJsonObject &o);
};
QString workspaceKey(const QString &filePath, const QString &symbolId);
bool saveWorkspace(const QString &key, const Workspace &ws);
bool loadWorkspace(const QString &key, Workspace &ws);
void saveSessionTabs(const QStringList &entries, int current); // "path\tsymbolId"
QStringList loadSessionTabs(int *current = nullptr);

} // namespace pp
