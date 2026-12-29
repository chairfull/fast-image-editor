#!/usr/bin/env python3
"""Headless CLI tests for photon-paint. Usage: run_tests.py [binary]"""
import json, os, shutil, subprocess, sys
from PIL import Image, ImageDraw

BIN = sys.argv[1] if len(sys.argv) > 1 else "./build/photon-paint"
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "test-out")
shutil.rmtree(ROOT, ignore_errors=True)
os.makedirs(ROOT)
PASS = 0

def run(*args, expect=0):
    r = subprocess.run([BIN, *args], capture_output=True, text=True, timeout=60)
    assert r.returncode == expect, f"{args} -> {r.returncode}\n{r.stdout}\n{r.stderr}"
    return r

def jrun(*args):
    r = run(*args)
    return json.loads(r.stdout.strip().splitlines()[-1])

def check(name, cond):
    global PASS
    assert cond, f"FAIL {name}"
    PASS += 1
    print(f"ok {name}")

def img(path, size, color, shape=None):
    im = Image.new("RGBA", size, color)
    if shape:
        shape(ImageDraw.Draw(im))
    im.save(path)
    return path

# fixtures
red = img(f"{ROOT}/red.png", (200, 200), (200, 30, 30, 255))
green = img(f"{ROOT}/green.png", (100, 100), (0, 0, 0, 0),
            lambda d: d.rectangle([10, 10, 90, 90], fill=(30, 200, 60, 255)))
blue = img(f"{ROOT}/blue.png", (100, 100), (30, 30, 220, 255))

# create + kitbash import + roundtrip
doc = f"{ROOT}/doc.ppaint"
jrun("create", doc, "--size", "400x300")
jrun("import", doc, red)
info = jrun("inspect", doc)
check("inspect size", info["width"] == 400 and info["layer_count"] == 1)
check("preview embedded", info["preview_bytes"] > 0 and info["preview_width"] > 0)
jrun("extract-preview", doc, f"{ROOT}/prev.png")
check("extract-preview file", Image.open(f"{ROOT}/prev.png").size[0] > 0)

# tile dedup: import same image again, referenced tiles unchanged
before = jrun("inspect", doc)["tiles_referenced"]
jrun("import", doc, red, "--name", "red2")
after = jrun("inspect", doc)
check("tile dedup", after["tiles_referenced"] == before and after["layer_count"] == 2)

# incremental save: small edit appends far less than full file
size_before = os.path.getsize(doc)
jrun("add-marker", doc, "--name", "origin", "--x", "200", "--y", "300")
grew = os.path.getsize(doc) - size_before
check("incremental append small", 0 < grew < size_before)
jrun("compact", doc)
check("compact shrinks", os.path.getsize(doc) < size_before + grew)

# filter CPU correctness: invert red -> cyan-ish
jrun("add-filter", doc, "--layer", "red2", "--type", "invert")
jrun("export", doc, f"{ROOT}/flat.png")
px = Image.open(f"{ROOT}/flat.png").convert("RGBA").getpixel((200, 150))
check("invert filter", px[0] < 80 and px[1] > 180 and px[2] > 180)

# export modes + markers + origin offset in separate manifest
doc2 = f"{ROOT}/doll.ppaint"
jrun("create", doc2, "--size", "200x200")
jrun("import", doc2, red, "--name", "body", "--at", "0,0", "--scale", "1")
jrun("import", doc2, green, "--name", "hat", "--at", "50,0")
jrun("set-export", doc2, "--layer", "body", "--mode", "flatten")
jrun("set-export", doc2, "--layer", "hat", "--mode", "separate")
jrun("add-marker", doc2, "--name", "origin", "--x", "100", "--y", "200")
jrun("add-marker", doc2, "--name", "hitbox", "--type", "box",
     "--x", "10", "--y", "10", "--w", "50", "--h", "80")
man = jrun("export-separate", doc2, f"{ROOT}/sep")
units = {u["name"]: u for u in man["units"]}
check("separate units", "hat" in units and len(man["units"]) == 2)
check("manifest file exists", os.path.exists(f"{ROOT}/sep/manifest.json"))
hat = units["hat"]
check("trim", hat["trim"]["x"] == 60 and hat["trim"]["w"] == 81)
check("origin offset", hat["origin_offset"]["x"] == 40 and hat["origin_offset"]["y"] == 190)
markers = {m["name"]: m for m in hat["markers"]}
check("markers in manifest", "hitbox" in markers and markers["hitbox"]["w"] == 50)

# variant groups + clips in model
jrun("add-variant-group", doc2, "--group", "outfit", "--options", "none,hat", "--default", "hat")
jrun("set-variant", doc2, "--layer", "hat", "--group", "outfit", "--option", "hat")
jrun("add-clip", doc2, "--name", "idle", "--start", "0", "--end", "3",
     "--fps", "8", "--mode", "pingpong")
man2 = jrun("export-separate", doc2, f"{ROOT}/sep2")
check("variant+clip manifest", man2["variant_groups"][0]["name"] == "outfit"
      and man2["clips"][0]["mode"] == "pingpong")

# symbols, instances, stamps, cycle rejection
jrun("create-symbol", doc2, "--name", "tile", "--size", "64x64")
jrun("import", doc2, blue, "--into", "tile", "--name", "tileimg", "--at", "0,0", "--scale", "0.64")
jrun("add-instance", doc2, "--symbol", "tile", "--name", "inst", "--x", "10", "--y", "10")
jrun("add-stamp", doc2, "--symbol", "tile", "--name", "grid", "--grid", "64",
     "--cells", "0,0;1,0;2,1,x")
stamps = jrun("export-stamps", doc2)
pls = stamps["stamps"][0]["placements"]
check("stamp export", len(pls) == 3 and pls[1]["x"] == 64 and pls[2]["flip"][0] is True)
r = run("add-instance", doc2, "--symbol", "doll", "--into", "tile", expect=1)
check("cycle rejected", "recursion" in r.stderr or "cycle" in r.stderr)
jrun("export", doc2, f"{ROOT}/doll.png")
check("instance+stamp render", Image.open(f"{ROOT}/doll.png").size == (200, 200))

# relink keeps transform + filters
jrun("transform", doc2, "--layer", "hat", "--x", "33", "--y", "44", "--rotate", "15")
jrun("add-filter", doc2, "--layer", "hat", "--type", "hsv", "--param", "hue=90")
out = jrun("relink", doc2, "--layer", "hat", blue)
check("relink keeps transform/filter", out["x"] == 33 and out["filters"] == 1)

# mask
mask = img(f"{ROOT}/mask.png", (100, 100), (0, 0, 0, 255),
           lambda d: d.rectangle([0, 0, 50, 100], fill=(255, 255, 255, 255)))
jrun("add-mask", doc2, "--layer", "hat", mask)
jrun("export", doc2, f"{ROOT}/masked.png")
check("mask export runs", os.path.getsize(f"{ROOT}/masked.png") > 0)

# webp export + unpack + bench-edit json
jrun("export", doc2, f"{ROOT}/doll.webp")
check("webp export", open(f"{ROOT}/doll.webp", "rb").read(4) == b"RIFF")
jrun("unpack", doc2, f"{ROOT}/unpacked")
check("unpack", os.path.exists(f"{ROOT}/unpacked/manifest.json")
      and os.path.isdir(f"{ROOT}/unpacked/tiles"))
bench = jrun("bench-edit", doc2)
check("bench-edit keys", "brush_stamp_ms" in bench and "filter_cpu_ms" in bench
      and "incremental_save_ms" in bench)

# torn tail: append garbage, doc still loads (crash safety)
with open(doc2, "ab") as f:
    f.write(b"TILE\xff\xff\xff\xffpartial")
info = jrun("inspect", doc2)
check("torn tail ignored", info["width"] == 200)

print(f"{PASS} PASS")
