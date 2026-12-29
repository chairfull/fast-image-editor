#!/usr/bin/env python3
"""Slice-3 crunch bench: kitbash source-preserve + islands + quant.
Usage: tools/bench-crunch.py [binary] [workdir]"""
import json, os, shutil, subprocess, sys, time
import numpy as np
from PIL import Image, ImageDraw

BIN = sys.argv[1] if len(sys.argv) > 1 else "./build/photon-paint"
ROOT = sys.argv[2] if len(sys.argv) > 2 else "bench-out/crunch"
shutil.rmtree(ROOT, ignore_errors=True)
os.makedirs(ROOT)
rng = np.random.default_rng(1234)

def run(*args):
    r = subprocess.run([BIN, *args], capture_output=True, text=True, timeout=300)
    assert r.returncode == 0, f"{args}\n{r.stdout}\n{r.stderr}"
    return r

def jrun(*args):
    return json.loads(run(*args).stdout.strip().splitlines()[-1])

def timed(args, runs=3):
    ts = []
    for _ in range(runs):
        t = time.time()
        run(*args)
        ts.append((time.time() - t) * 1000)
    return sorted(ts)[len(ts) // 2]

def mib(p):
    return os.path.getsize(p) / 1048576

def photo_layer(i, w=1920, h=1080):
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    ph = i * 0.7
    rgb = np.stack([128 + 90 * np.sin(xx / w * 3.1 + ph) * np.cos(yy / h * 2.3),
                    128 + 90 * np.sin((xx + yy) / (w + h) * 4.0 + ph * 1.3),
                    128 + 90 * np.cos(xx / w * 2.0 - yy / h * 3.7 + ph * 0.5)], axis=-1)
    rgb += rng.normal(0, 9, rgb.shape).astype(np.float32)
    return Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8), "RGB")

print("== kitbash doc: 12 JPEG q90 sources 1920x1080 ==")
jpgs, pngs = [], []
for i in range(12):
    im = photo_layer(i)
    jp = f"{ROOT}/kit{i:02d}.jpg"; im.save(jp, quality=90); jpgs.append(jp)
    pp = f"{ROOT}/kit{i:02d}.png"; im.save(pp); pngs.append(pp)
print(f"source JPEGs total {sum(os.path.getsize(p) for p in jpgs)/1048576:.2f} MiB")

def build(doc, files):
    jrun("create", doc, "--size", "1920x1080")
    for i, f in enumerate(files):
        jrun("import", doc, f, "--name", f"kit{i}", "--at", f"{i*8},{i*5}", "--scale", "0.98")
    jrun("add-filter", doc, "--layer", "kit3", "--type", "hsv", "--param", "hue=30")
    jrun("transform", doc, "--layer", "kit5", "--rotate", "4")
    jrun("paint", doc, "--layer", "kit7", "--x", "400", "--y", "300",
         "--radius", "40", "--color", "#22cc44")

src_doc = f"{ROOT}/kitbash-source.ppaint"
build(src_doc, jpgs)
print(f"source-preserved .ppaint {mib(src_doc):.2f} MiB")
info = jrun("inspect", src_doc)
print("kinds", [l["storage_kind"] for l in info["layers_info"]][:3], "... blobs",
      info["blobs_referenced"], "tiles", info["tiles_referenced"])

tile_doc = f"{ROOT}/kitbash-tiles.ppaint"
build(tile_doc, pngs)
for pp in pngs: os.remove(pp)
jrun("compact", tile_doc)
print(f"tile-lossless .ppaint {mib(tile_doc):.2f} MiB")

for mode in ("photo90", "quant565", "quant555", "quant444", "chroma2"):
    doc = f"{ROOT}/kitbash-{mode}.ppaint"
    shutil.copyfile(tile_doc, doc)
    t = time.time()
    jrun("crunch", doc, "--lossy", mode)
    print(f"crunch {mode}: {mib(doc):.2f} MiB ({time.time()-t:.1f}s)", flush=True)
    os.remove(doc)

for label, doc in (("source", src_doc), ("tiles", tile_doc)):
    print(f"{label}: inspect {timed(['inspect', doc]):.0f} ms, "
          f"export PNG {timed(['export', doc, ROOT + '/flat.png']):.0f} ms")

print("== sparse island doc: 8192x8192 diagonal photo islands ==")
img = Image.new("RGBA", (8192, 8192), (0, 0, 0, 0))
for i in range(14):
    cx, cy = int(rng.integers(300, 7200)), int(rng.integers(300, 7200))
    yy, xx = np.mgrid[0:700, 0:700].astype(np.float32)
    rgb = np.stack([128 + 90 * np.sin(xx / 90), 128 + 90 * np.cos(yy / 70),
                    np.full_like(xx, 140)], axis=-1)
    rgb += rng.normal(0, 9, rgb.shape).astype(np.float32)
    patch = Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8), "RGB").convert("RGBA")
    mask = Image.new("L", (700, 700), 0)
    ImageDraw.Draw(mask).polygon([(0, 700), (350, 0), (700, 700)], fill=255)
    img.paste(patch, (cx, cy), mask)
img.save(f"{ROOT}/islands.png")
del img
idoc = f"{ROOT}/islands.ppaint"
jrun("create", idoc, "--size", "8192x8192")
jrun("import", idoc, f"{ROOT}/islands.png", "--name", "isl", "--at", "0,0", "--scale", "1")
os.remove(f"{ROOT}/islands.png")
print(f"islands before crunch {mib(idoc):.2f} MiB")
rep = jrun("crunch", idoc, "--dry-run")
print("lossless crunch dry:", rep["layers"][0]["actions"],
      f"{rep['before_bytes']/1048576:.2f} -> {rep['after_bytes_estimate']/1048576:.2f} MiB est")
t = time.time()
rep = jrun("crunch", idoc, "--lossy", "photo90")
print(f"islands after photo90 crunch {mib(idoc):.2f} MiB ({time.time()-t:.1f}s) "
      f"actions={rep['layers'][0]['actions']}")
print("inspect islands", timed(["inspect", idoc], 1), "ms")
