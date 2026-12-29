#!/usr/bin/env python3
"""Generate demo/test 3D models: textured cube (OBJ+MTL) and a low-poly
house+tree (GLB, vertex colours + embedded texture). No external assets.
Usage: make-models.py [outdir]  (default assets/models)"""
import json, math, os, struct, sys
from PIL import Image, ImageDraw

OUT = sys.argv[1] if len(sys.argv) > 1 else "assets/models"
os.makedirs(OUT, exist_ok=True)

# --- checker texture ---
tex = Image.new("RGB", (128, 128), (240, 240, 235))
d = ImageDraw.Draw(tex)
for y in range(4):
    for x in range(4):
        if (x + y) % 2:
            d.rectangle([x * 32, y * 32, x * 32 + 31, y * 32 + 31],
                        fill=(200, 60, 50))
d.rectangle([0, 0, 127, 127], outline=(30, 30, 30), width=4)
tex.save(f"{OUT}/checker.png")

# --- cube.obj: 2x2x2, per-face UVs, MTL texture ---
faces = [  # normal, 4 corners (CCW from outside)
    ((0, 0, 1), [(-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]),
    ((0, 0, -1), [(1, -1, -1), (-1, -1, -1), (-1, 1, -1), (1, 1, -1)]),
    ((1, 0, 0), [(1, -1, 1), (1, -1, -1), (1, 1, -1), (1, 1, 1)]),
    ((-1, 0, 0), [(-1, -1, -1), (-1, -1, 1), (-1, 1, 1), (-1, 1, -1)]),
    ((0, 1, 0), [(-1, 1, 1), (1, 1, 1), (1, 1, -1), (-1, 1, -1)]),
    ((0, -1, 0), [(-1, -1, -1), (1, -1, -1), (1, -1, 1), (-1, -1, 1)]),
]
lines = ["# photon-paint demo cube", "mtllib cube.mtl", "usemtl checker"]
vi = 1
for n, corners in faces:
    for c in corners:
        lines.append(f"v {c[0]} {c[1]} {c[2]}")
    lines.append(f"vn {n[0]} {n[1]} {n[2]}")
    for uv in [(0, 0), (1, 0), (1, 1), (0, 1)]:
        lines.append(f"vt {uv[0]} {uv[1]}")
    ni = (vi - 1) // 4 + 1
    idx = [f"{vi + k}/{vi + k}/{ni}" for k in range(4)]
    lines.append(f"f {idx[0]} {idx[1]} {idx[2]} {idx[3]}")
    vi += 4
open(f"{OUT}/cube.obj", "w").write("\n".join(lines) + "\n")
open(f"{OUT}/cube.mtl", "w").write(
    "newmtl checker\nKd 1 1 1\nmap_Kd checker.png\n")

# --- house.glb: walls box (textured), roof prism, door, tree cone+trunk ---
verts = []  # (pos, normal, uv, color, material) material 0=vertex colour 1=texture
def quad(corners, normal, color, mat=0):
    uvs = [(0, 1), (1, 1), (1, 0), (0, 0)]
    order = [0, 1, 2, 0, 2, 3]
    for i in order:
        verts.append((corners[i], normal, uvs[i], color, mat))

def box(cx, cy, cz, sx, sy, sz, color, mat=0):
    x0, x1, y0, y1, z0, z1 = cx-sx/2, cx+sx/2, cy-sy/2, cy+sy/2, cz-sz/2, cz+sz/2
    quad([(x0,y0,z1),(x1,y0,z1),(x1,y1,z1),(x0,y1,z1)], (0,0,1), color, mat)
    quad([(x1,y0,z0),(x0,y0,z0),(x0,y1,z0),(x1,y1,z0)], (0,0,-1), color, mat)
    quad([(x1,y0,z1),(x1,y0,z0),(x1,y1,z0),(x1,y1,z1)], (1,0,0), color, mat)
    quad([(x0,y0,z0),(x0,y0,z1),(x0,y1,z1),(x0,y1,z0)], (-1,0,0), color, mat)
    quad([(x0,y1,z1),(x1,y1,z1),(x1,y1,z0),(x0,y1,z0)], (0,1,0), color, mat)
    quad([(x0,y0,z0),(x1,y0,z0),(x1,y0,z1),(x0,y0,z1)], (0,-1,0), color, mat)

box(0, 0.75, 0, 2.2, 1.5, 1.8, (1, 1, 1), mat=1)          # walls, textured
box(0, 0.45, 0.92, 0.5, 0.9, 0.06, (0.35, 0.2, 0.1))      # door
box(-0.65, 0.95, 0.92, 0.45, 0.45, 0.06, (0.6, 0.85, 1))  # window
box(0.65, 0.95, 0.92, 0.45, 0.45, 0.06, (0.6, 0.85, 1))
# roof prism: ridge along z
rx, ry, rz = 1.35, 1.5, 1.05
roof = (0.75, 0.25, 0.18)
for sgn in (1, -1):
    n = (sgn * 0.55, 0.83, 0)
    quad([(sgn*rx, ry, rz), (0, ry+0.85, rz), (0, ry+0.85, -rz),
          (sgn*rx, ry, -rz)] if sgn > 0 else
         [(0, ry+0.85, rz), (sgn*rx, ry, rz), (sgn*rx, ry, -rz),
          (0, ry+0.85, -rz)], n, roof)
for sgn in (1, -1):  # gable triangles
    z = sgn * rz
    tri = [(-rx, ry, z), (rx, ry, z), (0, ry + 0.85, z)]
    if sgn < 0:
        tri = [tri[1], tri[0], tri[2]]
    for p in tri:
        verts.append((p, (0, 0, sgn), (0, 0), roof, 0))
box(1.9, 0.35, 0.4, 0.22, 0.7, 0.22, (0.4, 0.26, 0.14))   # trunk
# cone foliage
seg = 10
for i in range(seg):
    a0, a1 = i / seg * 2 * math.pi, (i + 1) / seg * 2 * math.pi
    p0 = (1.9 + 0.65 * math.cos(a0), 0.7, 0.4 + 0.65 * math.sin(a0))
    p1 = (1.9 + 0.65 * math.cos(a1), 0.7, 0.4 + 0.65 * math.sin(a1))
    top = (1.9, 2.1, 0.4)
    n = (math.cos((a0+a1)/2), 0.45, math.sin((a0+a1)/2))
    for p in (p0, p1, top):
        verts.append((p, n, (0, 0), (0.16, 0.5, 0.22), 0))

# split primitives by material
prims = []
bin_parts = []
views, accessors = [], []
offset = 0
def add_buffer(data, target=None):
    global offset
    pad = (-len(data)) % 4
    data = data + b"\0" * pad
    view = {"buffer": 0, "byteOffset": offset, "byteLength": len(data) - pad}
    if target:
        view["target"] = target
    views.append(view)
    bin_parts.append(data)
    offset += len(data)
    return len(views) - 1

for mat in (0, 1):
    vs = [v for v in verts if v[4] == mat]
    if not vs:
        continue
    pos = b"".join(struct.pack("<3f", *v[0]) for v in vs)
    nor = b"".join(struct.pack("<3f", *v[1]) for v in vs)
    uv = b"".join(struct.pack("<2f", *v[2]) for v in vs)
    col = b"".join(struct.pack("<3f", *v[3]) for v in vs)
    idx = b"".join(struct.pack("<I", i) for i in range(len(vs)))
    def acc(data, comp, typ, count, mn=None, mx=None):
        a = {"bufferView": add_buffer(data, 34962 if typ != "SCALAR" else 34963),
             "componentType": comp, "count": count, "type": typ}
        if mn is not None:
            a["min"], a["max"] = mn, mx
        accessors.append(a)
        return len(accessors) - 1
    mn = [min(v[0][k] for v in vs) for k in range(3)]
    mx = [max(v[0][k] for v in vs) for k in range(3)]
    prims.append({
        "attributes": {"POSITION": acc(pos, 5126, "VEC3", len(vs), mn, mx),
                       "NORMAL": acc(nor, 5126, "VEC3", len(vs)),
                       "TEXCOORD_0": acc(uv, 5126, "VEC2", len(vs)),
                       "COLOR_0": acc(col, 5126, "VEC3", len(vs))},
        "indices": acc(idx, 5125, "SCALAR", len(vs)),
        "material": mat})

import io
buf = io.BytesIO()
tex.save(buf, "PNG")
img_view = add_buffer(buf.getvalue())
bin_data = b"".join(bin_parts)
gltf = {
    "asset": {"version": "2.0", "generator": "photon-paint make-models"},
    "scene": 0,
    "scenes": [{"nodes": [0]}],
    "nodes": [{"mesh": 0, "name": "house"}],
    "meshes": [{"primitives": prims, "name": "house"}],
    "materials": [
        {"pbrMetallicRoughness": {"baseColorFactor": [1, 1, 1, 1],
                                  "metallicFactor": 0, "roughnessFactor": 1}},
        {"pbrMetallicRoughness": {"baseColorFactor": [1, 1, 1, 1],
                                  "baseColorTexture": {"index": 0},
                                  "metallicFactor": 0, "roughnessFactor": 1}},
    ],
    "textures": [{"source": 0}],
    "images": [{"bufferView": img_view, "mimeType": "image/png"}],
    "buffers": [{"byteLength": len(bin_data)}],
    "bufferViews": views,
    "accessors": accessors,
}
json_bytes = json.dumps(gltf).encode()
json_bytes += b" " * ((-len(json_bytes)) % 4)
total = 12 + 8 + len(json_bytes) + 8 + len(bin_data)
with open(f"{OUT}/house.glb", "wb") as f:
    f.write(struct.pack("<4sII", b"glTF", 2, total))
    f.write(struct.pack("<I4s", len(json_bytes), b"JSON"))
    f.write(json_bytes)
    f.write(struct.pack("<I4s", len(bin_data), b"BIN\0"))
    f.write(bin_data)
print(f"{OUT}/cube.obj {OUT}/house.glb tris={len(verts)//3}")
