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


# ---- slice 2: groups (one level), codec/storage, workspace, old format ----
import random, struct
os.environ["XDG_CONFIG_HOME"] = os.path.join(ROOT, "config")

def tile_payloads(path):
    data = open(path, "rb").read()
    assert data[:8] == b"PPAINT1\n"
    out, pos = {}, 8
    while pos + 8 <= len(data):
        typ = data[pos:pos+4]; ln = struct.unpack("<I", data[pos+4:pos+8])[0]
        payload = data[pos+8:pos+8+ln]
        if len(payload) < ln: break
        if typ == b"TILE":
            out[payload[:64].decode()] = payload
        pos += 8 + ln + 4
    return out

# old-format fixture (v1 zstd tiles) still loads + exports
old = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fixtures", "old-format.ppaint")
info = jrun("inspect", old)
check("old format loads", info["width"] == 300 and info["tile_codecs"].get("zstd", 0) >= 1)
jrun("export", old, f"{ROOT}/old.png")
check("old format exports", Image.open(f"{ROOT}/old.png").size == (300, 200))

# groups: create, export separate, variant on group, one-level enforcement
gdoc = f"{ROOT}/group.ppaint"
jrun("create", gdoc, "--size", "200x200")
jrun("import", gdoc, red, "--name", "body", "--at", "0,0", "--scale", "1")
jrun("import", gdoc, green, "--name", "hat", "--at", "50,0")
jrun("import", gdoc, blue, "--name", "bg", "--at", "0,100")
out = jrun("group", gdoc, "--layers", "body,hat", "--name", "doll")
check("group created", out["children"] == 2)
layers = jrun("layers", gdoc)["layers"]
by_name = {l["name"]: l for l in layers}
check("group children depth", by_name["hat"]["depth"] == 1 and by_name["hat"]["parent"] == "doll")
r = run("group", gdoc, "--layers", "doll,bg", expect=1)
check("group nesting refused", "symbol" in r.stderr)
r = run("move", gdoc, "--layer", "doll", "--group", "doll", expect=1)
check("move group into group refused", "symbol" in r.stderr or "group" in r.stderr)
jrun("move", gdoc, "--layer", "bg", "--group", "doll", "--index", "0")
layers = jrun("layers", gdoc)["layers"]
check("move into group", {l["name"]: l for l in layers}["bg"]["parent"] == "doll")
jrun("move", gdoc, "--layer", "bg", "--top", "--index", "0")
check("move to top", {l["name"]: l for l in jrun("layers", gdoc)["layers"]}["bg"]["depth"] == 0)
jrun("set-export", gdoc, "--layer", "doll", "--mode", "separate")
jrun("add-variant-group", gdoc, "--group", "outfit", "--options", "none,doll", "--default", "none")
jrun("set-variant", gdoc, "--layer", "doll", "--group", "outfit", "--option", "doll")
man = jrun("export-separate", gdoc, f"{ROOT}/gsep")
units = {u["name"]: u for u in man["units"]}
check("group separate unit + variant", "doll" in units
      and units["doll"].get("variant_option") == "doll"
      and os.path.getsize(f"{ROOT}/gsep/doll.png") > 0)
# group flatten merges into parent unit
jrun("set-export", gdoc, "--layer", "doll", "--mode", "flatten")
man = jrun("export-separate", gdoc, f"{ROOT}/gsep2")
check("group flatten merges", "doll" not in {u["name"] for u in man["units"]})
jrun("ungroup", gdoc, "--layer", "doll")
layers = jrun("layers", gdoc)["layers"]
check("ungroup splices children", all(l["depth"] == 0 for l in layers) and len(layers) == 3)

# codec choice + lossy storage on noisy photo-ish layer
rng = random.Random(42)
noise = Image.new("RGBA", (512, 512))
noise.putdata([(rng.randrange(256), rng.randrange(256), rng.randrange(256), 255)
               for _ in range(512 * 512)])
noise.save(f"{ROOT}/noise.png")
ndoc = f"{ROOT}/noise.ppaint"
jrun("create", ndoc, "--size", "512x512")
jrun("import", ndoc, f"{ROOT}/noise.png", "--name", "photo", "--at", "0,0", "--scale", "1")
jrun("compact", ndoc)
lossless_size = os.path.getsize(ndoc)
info = jrun("inspect", ndoc)
check("codec choice recorded", sum(info["tile_codecs"].values()) >= 4)
jrun("set-storage", ndoc, "--layer", "photo", "--mode", "photo90")
jrun("compact", ndoc)
lossy_size = os.path.getsize(ndoc)
info = jrun("inspect", ndoc)
check("photo90 much smaller", lossy_size < lossless_size * 0.5
      and info["tile_codecs"].get("webp_lossy", 0) >= 4)
jrun("export", ndoc, f"{ROOT}/noise-out.png")
check("lossy export runs", Image.open(f"{ROOT}/noise-out.png").size == (512, 512))
# unedited lossy tiles: compact again -> tile payloads byte-identical
before = tile_payloads(ndoc)
jrun("compact", ndoc)
after = tile_payloads(ndoc)
check("unedited tile bytes unchanged on compact",
      all(after[h] == p for h, p in before.items() if h in after) and len(after) >= 4)
# incremental save appends only: existing prefix untouched
prefix = open(ndoc, "rb").read()
jrun("add-marker", ndoc, "--name", "origin", "--x", "1", "--y", "2")
now = open(ndoc, "rb").read()
check("incremental save keeps prefix", now[:len(prefix)] == prefix and len(now) > len(prefix))
# doc-default storage
jrun("set-storage", ndoc, "--mode", "photo95")
check("doc storage default", jrun("inspect", ndoc)["storage_default"] == "photo95")

# workspace persistence across processes, outside the .ppaint
size_before = os.path.getsize(ndoc)
jrun("workspace", ndoc, "--set", "zoom=2.5,tool=brush,markers=0")
ws = jrun("workspace", ndoc)["workspace"]
check("workspace persists", ws["zoom"] == 2.5 and ws["tool"] == "brush" and ws["markers"] is False)
check("workspace does not dirty doc", os.path.getsize(ndoc) == size_before)

# ---- slice 3: source-preserving kitbash, crunch, islands, quant ----
# JPEG source preserved as blob, deduped, no tiles
photo = Image.new("RGB", (320, 240))
photo.putdata([(rng.randrange(256), rng.randrange(256), rng.randrange(256))
               for _ in range(320 * 240)])
photo.save(f"{ROOT}/kit.jpg", quality=90)
kdoc = f"{ROOT}/kit.ppaint"
jrun("create", kdoc, "--size", "320x240")
jrun("import", kdoc, f"{ROOT}/kit.jpg", "--name", "kit", "--at", "0,0", "--scale", "1")
info = jrun("inspect", kdoc)
li = info["layers_info"][0]
check("jpeg source-preserved", li["storage_kind"] == "source"
      and li["source_format"] == "jpeg" and info["tiles_referenced"] == 0
      and info["blobs_referenced"] == 1)
jrun("import", kdoc, f"{ROOT}/kit.jpg", "--name", "kit2", "--at", "0,0", "--scale", "1")
info = jrun("inspect", kdoc)
check("source blob dedup", info["blobs_referenced"] == 1 and info["layer_count"] == 2)
jrun("delete", kdoc, "--layer", "kit2")
# delta paint over source + erase via mask; source blob untouched
blob_before = open(kdoc, "rb").read()
out = jrun("paint", kdoc, "--layer", "kit", "--x", "50", "--y", "50",
           "--radius", "10", "--color", "#00ff00")
check("delta over source", out["storage_kind"] == "source+delta" and out["delta_tiles"] >= 1)
out = jrun("paint", kdoc, "--layer", "kit", "--x", "200", "--y", "150",
           "--radius", "20", "--erase")
check("erase via mask", out["mask"] is True)
jrun("export", kdoc, f"{ROOT}/kit-out.png")
px = Image.open(f"{ROOT}/kit-out.png").convert("RGBA")
check("delta pixel rendered", px.getpixel((50, 50))[1] > 200)
check("erased pixel transparent", px.getpixel((200, 150))[3] < 10)
# no generation loss: compact/save-as cycles keep blob+tile payloads identical
def record_payloads(path):
    data = open(path, "rb").read()
    out, pos = {}, 8
    while pos + 8 <= len(data):
        typ = data[pos:pos+4]; ln = struct.unpack("<I", data[pos+4:pos+8])[0]
        payload = data[pos+8:pos+8+ln]
        if len(payload) < ln: break
        if typ in (b"TILE", b"BLOB"):
            out[(typ, payload[:64])] = payload
        pos += 8 + ln + 4
    return out
jrun("compact", kdoc)
pay1 = record_payloads(kdoc)
for _ in range(3):
    jrun("compact", kdoc)
    jrun("add-marker", kdoc, "--name", "m", "--x", "1", "--y", "1")
pay2 = record_payloads(kdoc)
check("no generation loss: payloads byte-identical across saves",
      all(pay2[k] == v for k, v in pay1.items()) and len(pay1) >= 2)
# linked mode: no blob, missing source flagged, relink restores
ldoc = f"{ROOT}/linked.ppaint"
jrun("create", ldoc, "--size", "320x240")
jrun("import", ldoc, f"{ROOT}/kit.jpg", "--name", "kit", "--linked",
     "--at", "0,0", "--scale", "1")
info = jrun("inspect", ldoc)
check("linked no blob", info["blobs_referenced"] == 0
      and info["layers_info"][0]["storage_kind"] == "linked")
os.rename(f"{ROOT}/kit.jpg", f"{ROOT}/kit-moved.jpg")
info = jrun("inspect", ldoc)
check("missing source flagged", info["layers_info"][0]["source_missing"] is True
      and info["layers_info"][0]["storage_kind"] == "missing")
jrun("export", ldoc, f"{ROOT}/missing.png")  # placeholder, must not crash
out = jrun("relink", ldoc, "--layer", "kit", f"{ROOT}/kit-moved.jpg")
check("relink restores", out["storage_kind"] == "linked")
out = jrun("set-source", ldoc, "--layer", "kit", "--mode", "embed")
check("embed toggle", out["storage_kind"] == "source")
out = jrun("set-source", ldoc, "--layer", "kit", "--mode", "linked")
check("link toggle", out["storage_kind"] == "linked")
os.rename(f"{ROOT}/kit-moved.jpg", f"{ROOT}/kit.jpg")
jrun("relink", ldoc, "--layer", "kit", f"{ROOT}/kit.jpg")
# relink keeps delta + warns; --reset-delta drops
out = jrun("relink", kdoc, "--layer", "kit", blue)
check("relink delta warning", "warning" in out and out["delta_tiles"] >= 1)
out = jrun("relink", kdoc, "--layer", "kit", f"{ROOT}/kit.jpg", "--reset-delta")
check("relink reset delta", out["delta_tiles"] == 0)
# crunch dry-run does not write; apply shrinks old tile doc via source-preserve
cdoc = f"{ROOT}/crunch.ppaint"
jrun("create", cdoc, "--size", "512x512")
jrun("import", cdoc, f"{ROOT}/noise.png", "--name", "photo", "--at", "0,0", "--scale", "1")
size0 = os.path.getsize(cdoc)
rep = jrun("crunch", cdoc, "--dry-run")
check("crunch dry-run no write", os.path.getsize(cdoc) == size0 and rep["dry_run"] is True)
rep = jrun("crunch", cdoc, "--lossy", "photo90")
check("crunch lossy shrinks layer", rep["layers"][0]["after_bytes"]
      < rep["layers"][0]["before_bytes"])
rep = jrun("crunch", cdoc, "--lossy", "jxl")
check("crunch jxl fallback noted", any("jxl" in n for n in rep["notes"]))
# quantised storage: idempotent fixed point across save cycles
qdoc = f"{ROOT}/quant.ppaint"
jrun("create", qdoc, "--size", "512x512")
jrun("import", qdoc, f"{ROOT}/noise.png", "--name", "photo", "--at", "0,0", "--scale", "1")
for mode in ("quant565", "quant444", "chroma2"):
    jrun("set-storage", qdoc, "--layer", "photo", "--mode", mode)
    jrun("compact", qdoc)
    jrun("export", qdoc, f"{ROOT}/quant-{mode}.png")
    pay1 = record_payloads(qdoc)
    for _ in range(3):
        jrun("compact", qdoc)
    jrun("export", qdoc, f"{ROOT}/quant-{mode}-2.png")
    pay2 = record_payloads(qdoc)
    same_px = (open(f"{ROOT}/quant-{mode}.png", "rb").read()
               == open(f"{ROOT}/quant-{mode}-2.png", "rb").read())
    check(f"{mode} idempotent pixels+payloads", same_px
          and all(pay2[k] == v for k, v in pay1.items() if k in pay2))
# islands: diagonal alpha shape crunches to islands, render exact
isl = Image.new("RGBA", (2048, 2048), (0, 0, 0, 0))
for i in range(12):
    cx, cy = rng.randrange(200, 1600), rng.randrange(200, 1600)
    patch = Image.new("RGBA", (300, 300))
    patch.putdata([((x * 255 // 300 + rng.randrange(-18, 18)) % 256,
                    (y * 255 // 300 + rng.randrange(-18, 18)) % 256, 140, 255)
                   for y in range(300) for x in range(300)])
    m = Image.new("L", (300, 300), 0)
    ImageDraw.Draw(m).ellipse([0, 0, 300, 300], fill=255)
    isl.paste(patch, (cx, cy), m)
isl.save(f"{ROOT}/isl.png")
idoc = f"{ROOT}/isl.ppaint"
jrun("create", idoc, "--size", "2048x2048")
jrun("import", idoc, f"{ROOT}/isl.png", "--name", "diag", "--at", "0,0", "--scale", "1")
jrun("export", idoc, f"{ROOT}/isl-before.png")
rep = jrun("crunch", idoc, "--lossy", "photo90")
layers = jrun("layers", idoc)["layers"]
check("islands crunched", layers[0]["storage_kind"] == "islands"
      and layers[0]["islands"] >= 1)
jrun("export", idoc, f"{ROOT}/isl-after.png")
check("islands render sane", Image.open(f"{ROOT}/isl-after.png").size == (2048, 2048))
man = jrun("export-separate", idoc, f"{ROOT}/isl-sep")
check("island contours in manifest",
      any("contour" in i for u in man["units"] for i in u.get("islands", [])))
# use-size crunch
udoc = f"{ROOT}/use.ppaint"
jrun("create", udoc, "--size", "320x240")
jrun("import", udoc, f"{ROOT}/kit.jpg", "--name", "kit", "--at", "0,0", "--scale", "0.25")
rep = jrun("crunch", udoc, "--use-size")
acts = " ".join(rep["layers"][0]["actions"])
check("use-size applied", "use-size" in acts and rep["file_after"] < rep["file_before"])


# ---- slice 4: GUI symbol creation (core/CLI parity) ----
sdoc = f"{ROOT}/sym.ppaint"
jrun("create", sdoc, "--size", "400x300")
jrun("import", sdoc, green, "--name", "hero", "--at", "50,60")
jrun("import", sdoc, blue, "--name", "bg", "--at", "0,0", "--scale", "0.5")
jrun("add-filter", sdoc, "--layer", "hero", "--type", "invert")
jrun("export", sdoc, f"{ROOT}/sym-before.png")
blobs_before = jrun("inspect", sdoc)["blobs_referenced"]
out = jrun("convert-to-symbol", sdoc, "--layers", "hero", "--name", "heroSym")
check("convert origin/size", out["w"] == 100 and out["h"] == 100)
syms = {s["name"]: s for s in jrun("symbols", sdoc)["symbols"]}
check("symbols list + instance count", syms["heroSym"]["instances"] == 1
      and syms["heroSym"]["w"] == 100)
layers = {l["name"]: l for l in jrun("layers", sdoc)["layers"]}
check("convert instance in place", layers["heroSym"]["type"] == "instance"
      and layers["heroSym"]["x"] == 50 and layers["heroSym"]["y"] == 60
      and layers["heroSym"]["filters"] == 1)
check("convert source blob not re-encoded",
      jrun("inspect", sdoc)["blobs_referenced"] == blobs_before)
jrun("export", sdoc, f"{ROOT}/sym-after.png")
check("convert pixel-identical",
      open(f"{ROOT}/sym-before.png", "rb").read()
      == open(f"{ROOT}/sym-after.png", "rb").read())
# nested convert: instance -> symbol containing instance
out = jrun("convert-to-symbol", sdoc, "--layers", "heroSym", "--name", "outer")
syms = {s["name"]: s for s in jrun("symbols", sdoc)["symbols"]}
check("nested symbol convert", syms["outer"]["instances"] == 1
      and syms["heroSym"]["instances"] == 1)
jrun("export", sdoc, f"{ROOT}/sym-nested.png")
check("nested convert pixel-identical",
      open(f"{ROOT}/sym-before.png", "rb").read()
      == open(f"{ROOT}/sym-nested.png", "rb").read())
# cycle refusal via swap: heroSym instance inside outer, swap it to outer itself
r = run("swap-symbol", sdoc, "--layer", "heroSym", "--into", "outer",
        "--symbol", "outer", expect=1)
check("swap cycle refused", "recursion" in r.stderr or "cycle" in r.stderr)
# duplicate symbol shares blobs; rename; export symbol
out = jrun("duplicate-symbol", sdoc, "--symbol", "heroSym")
check("duplicate symbol unique name", out["symbol"] == "heroSym copy")
check("duplicate shares blobs",
      jrun("inspect", sdoc)["blobs_referenced"] == blobs_before)
jrun("rename-symbol", sdoc, "--symbol", "heroSym copy", "--name", "heroAlt")
r = run("rename-symbol", sdoc, "--symbol", "heroAlt", "--name", "heroSym", expect=1)
check("rename collision refused", "taken" in r.stderr)
out = jrun("export-symbol", sdoc, "--symbol", "heroSym", f"{ROOT}/heroSym.png")
check("export symbol png", out["width"] == 100
      and Image.open(f"{ROOT}/heroSym.png").size == (100, 100))
# swap keeps transform; break apart pixel-identical
jrun("transform", sdoc, "--layer", "outer", "--x", "70", "--y", "80")
out = jrun("swap-symbol", sdoc, "--layer", "outer", "--symbol", "heroAlt")
layers = {l["name"]: l for l in jrun("layers", sdoc)["layers"]}
check("swap keeps transform", layers["outer"]["x"] == 70 and layers["outer"]["y"] == 80)
jrun("export", sdoc, f"{ROOT}/sym-swapped.png")
out = jrun("break-apart", sdoc, "--layer", "outer")
check("break apart group", out["children"] == 1)
jrun("export", sdoc, f"{ROOT}/sym-broken.png")
check("break apart pixel-identical",
      open(f"{ROOT}/sym-swapped.png", "rb").read()
      == open(f"{ROOT}/sym-broken.png", "rb").read())
# delete symbol: refuse with instances, then delete-instances
r = run("delete-symbol", sdoc, "--symbol", "heroSym", expect=1)
check("delete symbol with instances refused", "instance" in r.stderr)
out = jrun("delete-symbol", sdoc, "--symbol", "heroSym", "--delete-instances")
check("delete symbol + instances", out["instances_removed"] >= 1
      and "heroSym" not in {s["name"] for s in jrun("symbols", sdoc)["symbols"]})
r = run("delete-symbol", sdoc, "--symbol", "sym", expect=1)
check("delete root refused", "root" in r.stderr)
# convert group + multi-layer
gdoc2 = f"{ROOT}/symgroup.ppaint"
jrun("create", gdoc2, "--size", "300x300")
jrun("import", gdoc2, red, "--name", "a", "--at", "10,10", "--scale", "0.5")
jrun("import", gdoc2, green, "--name", "b", "--at", "60,60")
jrun("group", gdoc2, "--layers", "a,b", "--name", "pair")
jrun("export", gdoc2, f"{ROOT}/pair-before.png")
out = jrun("convert-to-symbol", gdoc2, "--layers", "pair", "--name", "pairSym")
jrun("export", gdoc2, f"{ROOT}/pair-after.png")
check("convert group pixel-identical",
      open(f"{ROOT}/pair-before.png", "rb").read()
      == open(f"{ROOT}/pair-after.png", "rb").read())
# break apart symbol containing a group refused (one level)
jrun("create-symbol", gdoc2, "--name", "hasGroup", "--size", "100x100")
jrun("import", gdoc2, blue, "--into", "hasGroup", "--name", "x", "--at", "0,0")
jrun("import", gdoc2, green, "--into", "hasGroup", "--name", "y", "--at", "10,10")
jrun("group", gdoc2, "--into", "hasGroup", "--layers", "x,y", "--name", "inner")
jrun("add-instance", gdoc2, "--symbol", "hasGroup", "--name", "hg", "--x", "5", "--y", "5")
r = run("break-apart", gdoc2, "--layer", "hg", expect=1)
check("break apart group-containing refused", "group" in r.stderr)
# variant/clip upsert edits in place; set-instance choices
jrun("add-variant-group", gdoc2, "--into", "pairSym", "--group", "outfit",
     "--options", "none,hat", "--default", "none")
jrun("add-variant-group", gdoc2, "--into", "pairSym", "--group", "outfit",
     "--options", "none,hat,cap", "--default", "hat")
jrun("add-clip", gdoc2, "--into", "pairSym", "--name", "idle",
     "--start", "0", "--end", "3", "--fps", "8", "--mode", "loop")
jrun("add-clip", gdoc2, "--into", "pairSym", "--name", "idle",
     "--start", "0", "--end", "5", "--fps", "12", "--mode", "pingpong")
out = jrun("set-instance", gdoc2, "--layer", "pairSym", "--clip", "idle",
           "--frame", "2", "--variant", "outfit=cap")
check("set-instance clip/variant", out["clip"] == "idle" and out["clip_frame"] == 2)
man = jrun("export-separate", gdoc2, f"{ROOT}/pair-sep")
check("variant/clip upsert single",
      len([g for g in man["variant_groups"] if g["name"] == "outfit"]) <= 1)
# markers + stamp placement ops
jrun("add-marker", gdoc2, "--name", "origin", "--x", "150", "--y", "300")
jrun("add-marker", gdoc2, "--name", "tmp", "--x", "1", "--y", "1")
out = jrun("delete-marker", gdoc2, "--name", "tmp")
check("delete marker", out["deleted_marker"] == "tmp")
jrun("add-stamp", gdoc2, "--symbol", "pairSym", "--name", "grid",
     "--grid", "64x32", "--cells", "0,0")
out = jrun("stamp-place", gdoc2, "--layer", "grid", "--cell", "1,2")
check("stamp place", out["changed"] is True and out["placements"] == 2)
out = jrun("stamp-place", gdoc2, "--layer", "grid", "--cell", "1,2")
check("stamp place idempotent", out["changed"] is False and out["placements"] == 2)
out = jrun("stamp-place", gdoc2, "--layer", "grid", "--cell", "1,2", "--erase")
check("stamp erase", out["changed"] is True and out["placements"] == 1)
out = jrun("stamp-place", gdoc2, "--layer", "grid", "--cell", "3,3", "--grid", "32")
check("stamp grid resize", out["placements"] == 2)

# ---- slice 5: text + shapes + perspective ----
tdoc = f"{ROOT}/text.ppaint"
jrun("create", tdoc, "--size", "800x500")
jrun("add-shape", tdoc, "--name", "board", "--kind", "rounded", "--x", "80",
     "--y", "60", "--w", "420", "--h", "120", "--fill", "#224466")
out = jrun("add-text", tdoc, "--name", "sign", "--text", "OPEN LATE",
           "--x", "100", "--y", "80", "--font-size", "64", "--color", "#ffffff")
check("text font system", out["font_status"] == "system" and not out["font_missing"])
check("text layout glyphs", len(out["layout"]["lines"][0]["glyphs"]) == 9
      and 79 in out["layout"]["codepoints"])
layout1 = out["layout"]
out = jrun("set-text", tdoc, "--layer", "sign", "--text", "OPEN LATE")
check("text layout deterministic", out["layout"] == layout1)
jrun("add-shape", tdoc, "--name", "hit", "--kind", "polygon",
     "--points", "90,70;490,70;490,170;90,170", "--tag", "hitbox",
     "--fill", "none", "--outline", "#ffcc00")
out = jrun("set-perspective", tdoc, "--layer", "sign", "--tilt-y", "-25")
check("perspective corners", out["perspective"] and len(out["corners"]) == 4)
check("text/shape doc tiny", os.path.getsize(tdoc) < 20000)
fonts = jrun("fonts", tdoc)["fonts"]
check("fonts poll", fonts[0]["family"] == "DejaVu Sans"
      and fonts[0]["status"] == "system" and 79 in fonts[0]["glyphs"])
check("inspect --fonts", jrun("inspect", tdoc, "--fonts")["fonts"][0]["missing"] is False)
man = jrun("export-separate", tdoc, f"{ROOT}/text-sep")
t0 = man["texts"][0]
check("text export manifest", t0["text"] == "OPEN LATE" and t0["anchor"] == "tl"
      and t0["line_breaks"] == ["OPEN LATE"] and t0["baseline"]["y"] > 80
      and t0["font"]["status"] == "system")
hit = [sh for sh in man["shapes"] if sh["name"] == "hit"][0]
check("shape export normalized", hit["tag"] == "hitbox" and hit["export"] == "data"
      and abs(hit["points_normalized"][1][0] - 490 / 800) < 1e-9
      and hit["points"][2] == [490, 170])
check("perspective export corners match text",
      all(abs(a - b) < 1e-6 for pa, pb in
          zip(man["perspectives"][0]["corners"], t0["corners"]) for a, b in zip(pa, pb)))
jrun("export", tdoc, f"{ROOT}/text.png")
px = list(Image.open(f"{ROOT}/text.png").convert("RGBA").getdata())
check("perspective text renders", sum(1 for p in px if p[0] > 200 and p[1] > 200 and p[2] > 200) > 100)
check("data hitbox not flattened",
      sum(1 for p in px if p[0] > 200 and p[1] > 170 and p[2] < 80) == 0)
# missing font -> builtin fallback, labelled; fallback chain honoured
out = jrun("add-text", tdoc, "--name", "ghost", "--text", "boo",
           "--font-family", "NoSuchFontXYZ", "--x", "100", "--y", "300")
check("missing font builtin fallback", out["font_missing"] and out["font_status"] == "builtin")
out = jrun("set-text", tdoc, "--layer", "ghost", "--fallbacks", "DejaVu Sans")
check("font fallback chain", out["font_missing"] and out["font_status"] == "fallback")
jrun("delete", tdoc, "--layer", "ghost")
# linked font by relative path + hash, never packed
os.makedirs(f"{ROOT}/fonts", exist_ok=True)
shutil.copy("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            f"{ROOT}/fonts/DejaVuSans.ttf")
out = jrun("add-text", tdoc, "--name", "linked", "--text", "linked",
           "--font-path", "fonts/DejaVuSans.ttf", "--x", "100", "--y", "360")
check("linked font resolves", out["font_status"] == "linked" and not out["font_missing"])
lf = [f for f in jrun("fonts", tdoc)["fonts"] if f.get("path")][0]
check("linked font poll path+hash", lf["path"] == "fonts/DejaVuSans.ttf"
      and len(lf["hash"]) == 64 and lf["hash_mismatch"] is False)
check("font not packed", os.path.getsize(tdoc) < 20000)
jrun("delete", tdoc, "--layer", "linked")
# shared font folder beats system
import subprocess as _sp
env = dict(os.environ, PHOTON_PAINT_FONT_DIR=f"{ROOT}/fonts")
r = _sp.run([BIN, "fonts", tdoc], capture_output=True, text=True, env=env, timeout=60)
check("shared font folder", json.loads(r.stdout)["fonts"][0]["status"] == "shared")
# perspective warp pixel checks (CPU export)
pdoc = f"{ROOT}/persp.ppaint"
jrun("create", pdoc, "--size", "400x300")
jrun("add-shape", pdoc, "--name", "quad", "--kind", "rect", "--x", "100",
     "--y", "100", "--w", "200", "--h", "100", "--fill", "#ff0000",
     "--mode", "filled")
out = jrun("set-perspective", pdoc, "--layer", "quad", "--tilt-y", "40")
corners = out["corners"]  # local coords; node at 100,100
cx = 100 + sum(c[0] for c in corners) / 4
cy = 100 + sum(c[1] for c in corners) / 4
jrun("export", pdoc, f"{ROOT}/persp.png")
im = Image.open(f"{ROOT}/persp.png").convert("RGBA")
check("warp centroid filled", im.getpixel((int(cx), int(cy)))[0] > 200)
check("warp receded corner empty", im.getpixel((296, 104))[3] == 0)
out = jrun("set-perspective", pdoc, "--layer", "quad", "--reset")
check("perspective reset", out["perspective"] is False)
jrun("export", pdoc, f"{ROOT}/persp-flat.png")
check("flat corner filled again",
      Image.open(f"{ROOT}/persp-flat.png").convert("RGBA").getpixel((296, 104))[0] > 200)
r = run("set-perspective", pdoc, "--layer", "quad", "--corners", "0,0;10,0", expect=1)
check("perspective needs 4 corners", "4 corners" in r.stderr)
# SVG subset round-trip + skipped report
svg = f"{ROOT}/in.svg"
open(svg, "w").write(
    '<svg xmlns="http://www.w3.org/2000/svg" width="400" height="300">'
    '<defs><linearGradient id="g"><stop offset="0" stop-color="#ff0000"/>'
    '<stop offset="1" stop-color="#0000ff"/></linearGradient>'
    '<filter id="f"><feGaussianBlur stdDeviation="2"/></filter></defs>'
    '<rect x="10" y="10" width="100" height="50" fill="url(#g)"/>'
    '<polygon points="200,10 300,10 250,90" fill="#00ff00" data-tag="spawn"/>'
    '<path d="M10,200 L100,200 C120,220 140,220 160,200" fill="none" stroke="#000"/>'
    '<text x="20" y="280" font-family="DejaVu Sans" font-size="32">hi</text></svg>')
sdoc2 = f"{ROOT}/svg.ppaint"
jrun("create", sdoc2, "--size", "400x300")
out = jrun("import-svg", sdoc2, svg)
check("svg import added+skipped", out["added"] == 4 and "filter" in out["skipped"])
man = jrun("export-separate", sdoc2, f"{ROOT}/svg-sep")
spawn = [sh for sh in man["shapes"] if sh["tag"] == "spawn"][0]
check("svg spawn data shape", spawn["export"] == "data"
      and spawn["points"][0] == [200, 10])
grad = [sh for sh in man["shapes"] if sh.get("fill2")][0]
check("svg gradient fill2", grad["fill"] == "#ff0000" and grad["fill2"] == "#0000ff")
check("svg text imported", man["texts"][0]["text"] == "hi")
jrun("export-svg", sdoc2, f"{ROOT}/out.svg")
sdoc3 = f"{ROOT}/svg2.ppaint"
jrun("create", sdoc3, "--size", "400x300")
out = jrun("import-svg", sdoc3, f"{ROOT}/out.svg")
check("svg round-trip", out["added"] >= 4)
# text+shape inside symbol/instance; variant + clip frame on text
jrun("create-symbol", tdoc, "--name", "signSym", "--size", "400x200")
jrun("add-shape", tdoc, "--into", "signSym", "--name", "bg", "--kind", "rect",
     "--x", "0", "--y", "0", "--w", "400", "--h", "200", "--fill", "#333333")
jrun("add-text", tdoc, "--into", "signSym", "--name", "label", "--text", "SALE",
     "--x", "20", "--y", "20", "--font-size", "48", "--color", "#ffffff")
jrun("add-variant-group", tdoc, "--into", "signSym", "--group", "lang",
     "--options", "en,fr", "--default", "en")
jrun("set-variant", tdoc, "--into", "signSym", "--layer", "label",
     "--group", "lang", "--option", "en")
jrun("add-instance", tdoc, "--symbol", "signSym", "--name", "signInst",
     "--x", "50", "--y", "260")
jrun("export", tdoc, f"{ROOT}/text-inst.png")
px = list(Image.open(f"{ROOT}/text-inst.png").convert("RGBA").getdata())
check("text in instance renders",
      sum(1 for p in px if p[0] > 200 and p[1] > 200 and p[2] > 200) > 100)
# convert perspective text to symbol: near-identical render
jrun("export", tdoc, f"{ROOT}/conv-before.png")
jrun("convert-to-symbol", tdoc, "--layers", "sign", "--name", "signConverted")
jrun("export", tdoc, f"{ROOT}/conv-after.png")
a = Image.open(f"{ROOT}/conv-before.png").convert("RGBA")
b = Image.open(f"{ROOT}/conv-after.png").convert("RGBA")
diff = sum(1 for pa, pb in zip(a.getdata(), b.getdata())
           if abs(pa[0] - pb[0]) > 16 or abs(pa[3] - pb[3]) > 16)
check("convert persp text near-identical", diff < a.width * a.height * 0.01)
# outline only on explicit export opt-in
man = jrun("export-separate", tdoc, f"{ROOT}/text-sep2")
check("no outline by default", "outline" not in man["texts"][0])
man = jrun("export-separate", tdoc, f"{ROOT}/text-sep3", "--outline-text")
check("outline opt-in", len(man["texts"][0]["outline"]) > 0)


# ---- slice 6: shape modes + 3D model reference ----
sdoc6 = f"{ROOT}/shapes6.ppaint"
jrun("create", sdoc6, "--size", "400x300")
out = jrun("add-shape", sdoc6, "--name", "filled", "--kind", "rect", "--x", "10",
           "--y", "10", "--w", "100", "--h", "80", "--mode", "filled",
           "--fill", "#ff0000", "--outline", "#00ff00", "--outline-w", "10")
check("shape mode filled", out["mode"] == "filled")
jrun("add-shape", sdoc6, "--name", "outline", "--kind", "rect", "--x", "150",
     "--y", "10", "--w", "100", "--h", "80", "--mode", "outline",
     "--fill", "#ff0000", "--outline", "#0000ff", "--outline-w", "6")
jrun("add-shape", sdoc6, "--name", "both", "--kind", "polygon",
     "--points", "10,150;110,150;60,240", "--mode", "both",
     "--fill", "#ffff00", "--outline", "#ff00ff", "--outline-w", "4")
jrun("export", sdoc6, f"{ROOT}/shapes6.png")
im = Image.open(f"{ROOT}/shapes6.png").convert("RGBA")
check("filled centre, no outline", im.getpixel((60, 50))[0] > 200
      and im.getpixel((11, 50))[1] < 80)
check("outline edge, hollow centre", im.getpixel((200, 50))[3] == 0
      and im.getpixel((151, 50))[2] > 200)
check("both fill+outline", im.getpixel((60, 190))[0] > 200
      and sum(1 for p in im.getdata() if p[0] > 200 and p[2] > 200 and p[1] < 80) > 20)
man = jrun("export-separate", sdoc6, f"{ROOT}/shapes6-sep")
modes = {sh["name"]: sh["mode"] for sh in man["shapes"]}
check("shape modes export", modes == {"filled": "filled", "outline": "outline",
                                      "both": "both"}
      and man["shapes"][0]["outline"] == "#00ff00"
      and man["shapes"][0]["outline_w"] == 10)
r = run("add-shape", sdoc6, "--mode", "dashed", expect=1)
check("bad shape mode refused", "bad --mode" in r.stderr)
# old manifest (stroke/cap/join/dash) loads, renders plain outline
import struct as _st, zlib as _zl
jrun("unpack", sdoc6, f"{ROOT}/shapes6-unpack")
old_man = json.load(open(f"{ROOT}/shapes6-unpack/manifest.json"))
for sym in old_man["symbols"]:
    for node in sym["nodes"]:
        if node.get("name") == "outline":
            node.pop("mode", None)
            node["fill"] = "none"
            node["stroke"] = node.pop("outline")
            node["stroke_w"] = node.pop("outline_w")
            node["cap"] = "square"; node["join"] = "miter"; node["dash"] = "6,4"
payload = json.dumps(old_man).encode()
with open(sdoc6, "ab") as f:
    f.write(b"MANI" + _st.pack("<I", len(payload)) + payload
            + _st.pack("<I", _zl.crc32(payload) & 0xFFFFFFFF))
man = jrun("export-separate", sdoc6, f"{ROOT}/shapes6-sep2")
old_shape = [sh for sh in man["shapes"] if sh["name"] == "outline"][0]
check("old dash manifest loads as outline", old_shape["mode"] == "outline"
      and old_shape["outline"] == "#0000ff")
jrun("export", sdoc6, f"{ROOT}/shapes6-old.png")
im = Image.open(f"{ROOT}/shapes6-old.png").convert("RGBA")
check("old dash renders solid", im.getpixel((200, 11))[2] > 200
      and im.getpixel((170, 11))[2] > 200)
# SVG dash dropped + reported, stroke -> outline mode
svg6 = f"{ROOT}/dash.svg"
open(svg6, "w").write(
    '<svg xmlns="http://www.w3.org/2000/svg" width="200" height="100">'
    '<rect x="10" y="10" width="80" height="50" fill="none" stroke="#123456"'
    ' stroke-width="3" stroke-dasharray="6,4" stroke-linecap="square"/></svg>')
jrun("create", f"{ROOT}/svg6.ppaint", "--size", "200x100")
out = jrun("import-svg", f"{ROOT}/svg6.ppaint", svg6)
check("svg dash dropped+reported", "stroke-dasharray" in out["skipped"]
      and "stroke-linecap" in out["skipped"])
man = jrun("export-separate", f"{ROOT}/svg6.ppaint", f"{ROOT}/svg6-sep")
check("svg stroke maps to outline", man["shapes"][0]["mode"] == "outline"
      and man["shapes"][0]["outline"] == "#123456")

# 3D models: generated assets, referenced never packed
mdir = f"{ROOT}/models"
subprocess.run([sys.executable, os.path.join(os.path.dirname(
    os.path.abspath(__file__)), "..", "tools", "make-models.py"), mdir],
    check=True, capture_output=True)
mdoc = f"{mdir}/scene.ppaint"
jrun("create", mdoc, "--size", "960x600")
out = jrun("add-model", mdoc, f"{mdir}/house.glb", "--name", "house",
           "--x", "80", "--y", "120", "--w", "420", "--h", "340")
check("glb loads", out["model_status"] == "ok" and out["format"] == "glb"
      and out["triangles"] == 76 and out["model_path"] == "house.glb")
check("glb bounds", abs(out["bounds3d"]["max"][1] - 2.35) < 0.01)
out = jrun("add-model", mdoc, f"{mdir}/cube.obj", "--name", "cube",
           "--x", "560", "--y", "140", "--w", "300", "--h", "300")
check("obj loads", out["model_status"] == "ok" and out["format"] == "obj"
      and out["triangles"] == 12)
check("model doc tiny (not packed)", os.path.getsize(mdoc) < 20000)
models = jrun("models", mdoc)["models"]
check("models poll", len(models) == 2
      and all(m["status"] == "ok" and len(m["hash"]) == 64 for m in models))
check("inspect --models",
      len(jrun("inspect", mdoc, "--models")["models"]) == 2)
jrun("export", mdoc, f"{ROOT}/models.png")
im = Image.open(f"{ROOT}/models.png").convert("RGBA")
check("models render", sum(1 for p in im.getdata() if p[3] > 10) > 20000
      and im.getpixel((710, 290))[0] > 100)
# camera yaw changes render
jrun("set-model", mdoc, "--layer", "cube", "--yaw", "120")
jrun("export", mdoc, f"{ROOT}/models-yaw.png")
im2 = Image.open(f"{ROOT}/models-yaw.png").convert("RGBA")
diff = sum(1 for a, b in zip(im.getdata(), im2.getdata()) if a != b)
check("camera yaw changes render", diff > 1000)
jrun("set-model", mdoc, "--layer", "cube", "--yaw", "-35")
# turntable strip + manifest, frames differ
out = jrun("export-model-frames", mdoc, "--layer", "house", "--frames", "8",
           f"{ROOT}/house-turn.png")
strip = Image.open(f"{ROOT}/house-turn.png").convert("RGBA")
check("turntable strip", strip.size == (420 * 8, 340)
      and len(out["frames"]) == 8 and out["frames"][1]["yaw"] == 10.0
      and os.path.exists(f"{ROOT}/house-turn.png.json"))
f0 = list(strip.crop((0, 0, 420, 340)).getdata())
f2 = list(strip.crop((840, 0, 1260, 340)).getdata())
check("turntable frames differ", sum(1 for a, b in zip(f0, f2) if a != b) > 1000)
# export-separate manifest models[]
man = jrun("export-separate", mdoc, f"{ROOT}/models-sep")
check("models export manifest", len(man["models"]) == 2
      and man["models"][0]["camera"]["fov"] == 40
      and man["models"][0]["triangles"] > 0
      and man["models"][0]["model"]["status"] == "ok")
# model inside symbol/instance + perspective compose
jrun("convert-to-symbol", mdoc, "--layers", "cube", "--name", "cubeSym")
jrun("add-instance", mdoc, "--symbol", "cubeSym", "--name", "cube2",
     "--x", "60", "--y", "40")
jrun("set-perspective", mdoc, "--layer", "house", "--tilt-y", "15")
jrun("export", mdoc, f"{ROOT}/models-inst.png")
im = Image.open(f"{ROOT}/models-inst.png").convert("RGBA")
check("model in instance + perspective renders",
      sum(1 for p in im.getdata() if p[3] > 10) > 20000)
# missing model: placeholder + labelled, relink fixes
os.rename(f"{mdir}/house.glb", f"{mdir}/house.glb.away")
models = jrun("models", mdoc)["models"]
house_m = [m for m in models if m["path"] == "house.glb"][0]
check("missing model labelled", house_m["status"] == "missing"
      and house_m["missing"] is True)
jrun("export", mdoc, f"{ROOT}/models-missing.png")
im = Image.open(f"{ROOT}/models-missing.png").convert("RGBA")
check("missing model magenta placeholder",
      sum(1 for p in im.getdata() if p[0] > 200 and p[1] < 80 and p[2] > 200) > 500)
os.rename(f"{mdir}/house.glb.away", f"{mdir}/house.glb")
out = jrun("relink", mdoc, "--layer", "house", f"{mdir}/house.glb")
check("model relink", out["model_status"] == "ok")
# hash mismatch labelled (file changed since reference)
with open(f"{mdir}/cube.obj", "a") as f:
    f.write("# touched\n")
models = jrun("models", mdoc)["models"]
cube_m = [m for m in models if m["path"] == "cube.obj"][0]
check("model hash mismatch labelled", cube_m["status"] == "hash-mismatch"
      and cube_m["hash_mismatch"] is True)
# unsupported features reported, static pose renders
gltf_bad = f"{mdir}/anim.gltf"
json.dump({"asset": {"version": "2.0"}, "scene": 0,
           "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0, "skin": 0}],
           "skins": [{"joints": [0]}],
           "animations": [{"channels": [], "samplers": []}],
           "extensionsUsed": ["KHR_draco_mesh_compression"],
           "meshes": [{"primitives": [{"attributes": {"POSITION": 0},
                                       "indices": 1}]}],
           "buffers": [{"uri": "data:application/octet-stream;base64,"
                        + __import__("base64").b64encode(
                            struct.pack("<9f3H", 0,0,0, 1,0,0, 0,1,0,
                                        0,1,2)).decode(),
                        "byteLength": 42}],
           "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 36},
                           {"buffer": 0, "byteOffset": 36, "byteLength": 6}],
           "accessors": [
               {"bufferView": 0, "componentType": 5126, "count": 3,
                "type": "VEC3", "min": [0,0,0], "max": [1,1,0]},
               {"bufferView": 1, "componentType": 5123, "count": 3,
                "type": "SCALAR"}]},
          open(gltf_bad, "w"))
out = jrun("add-model", mdoc, gltf_bad, "--name", "anim", "--x", "0", "--y", "0")
check("gltf unsupported reported", out["model_status"] == "ok"
      and any("animation" in u for u in out["unsupported"])
      and any("skinning" in u for u in out["unsupported"])
      and any("KHR_draco" in u for u in out["unsupported"]))


# slice 7: primitives + alpha masking + palette/fill
pdoc = f"{ROOT}/prim.ppaint"
jrun("create", pdoc, "--size", "960x600")
out = jrun("add-fill", pdoc, "--color", "#2a3a5a", "--name", "bg")
check("fill full canvas", out["size"] == [960, 600] and out["file_bytes"] < 4000)
out = jrun("add-primitive", pdoc, "--kind", "box", "--name", "room",
           "--prim-size", "6,3,5", "--flipped", "--edges",
           "--x", "80", "--y", "60", "--w", "640", "--h", "440",
           "--yaw", "-25", "--pitch", "12")
check("box prim", out["triangles"] == 12 and out["flipped"] is True
      and len(out["face_colors"]) == 6)
out = jrun("add-primitive", pdoc, "--kind", "sphere", "--name", "ball",
           "--color", "#c94a6f", "--x", "640", "--y", "300", "--w", "260", "--h", "260")
check("sphere prim", out["triangles"] == 1024)
prim_bytes = os.path.getsize(pdoc)
check("room+sphere+fill doc tiny", prim_bytes < 20000)
jrun("export", pdoc, f"{ROOT}/prim.png")
im = Image.open(f"{ROOT}/prim.png").convert("RGBA")
# flipped room: interior back wall (grey #b8b0a4 shaded) visible, front green culled
px = im.getpixel((400, 280))
check("flipped room interior back wall", px[0] > 120 and abs(px[0] - px[2]) < 40)
green_px = sum(1 for p in im.getdata() if p[1] > 150 and p[0] < 170 and p[2] < 110)
check("flipped room front face culled", green_px < 50)
px = im.getpixel((770, 430))
check("sphere renders", px[0] > 150 and px[2] > 60)
# hide-front dollhouse: front green gone, interior visible, exterior top remains
jrun("set-primitive", pdoc, "--layer", "room", "--no-flipped", "--hide-front")
jrun("export", pdoc, f"{ROOT}/prim2.png")
im = Image.open(f"{ROOT}/prim2.png").convert("RGBA")
green_px = sum(1 for p in im.getdata() if p[1] > 150 and p[0] < 170 and p[2] < 110)
check("hide-front removes front face", green_px < 50)
check("hide-front interior visible", im.getpixel((400, 280))[3] == 255)
# cylinder + cone + flipped sphere dome
jrun("add-primitive", pdoc, "--kind", "cylinder", "--name", "can",
     "--color", "#4a7bc9", "--x", "40", "--y", "420", "--w", "140", "--h", "160")
jrun("add-primitive", pdoc, "--kind", "cone", "--name", "hat3d",
     "--color", "#e67e22", "--x", "200", "--y", "420", "--w", "140", "--h", "160")
jrun("set-primitive", pdoc, "--layer", "ball", "--flipped")
jrun("export", pdoc, f"{ROOT}/prim3.png")
im = Image.open(f"{ROOT}/prim3.png").convert("RGBA")
check("cylinder renders", im.getpixel((110, 500))[2] > 100)
check("cone renders", im.getpixel((270, 520))[0] > 150)
check("flipped sphere dome renders", im.getpixel((770, 430))[0] > 100)
r = run("add-primitive", pdoc, "--kind", "torus", expect=1)
check("bad prim kind refused", "bad --kind" in r.stderr)
# primitive turntable + export manifest
out = jrun("export-model-frames", pdoc, "--layer", "room", "--frames", "8",
           f"{ROOT}/room-turn.png")
check("prim turntable", out["primitive"]["kind"] == "box"
      and Image.open(f"{ROOT}/room-turn.png").size == (640 * 8, 440))
man = jrun("export-separate", pdoc, f"{ROOT}/primsep")
check("primitives+fills export manifest", len(man["primitives"]) == 4
      and len(man["fills"]) == 1 and man["fills"][0]["color"] == "#2a3a5a"
      and man["primitives"][0]["flipped"] is False)
# primitive in symbol/instance + perspective
jrun("create-symbol", pdoc, "--name", "props", "--size", "200x200")
jrun("add-primitive", pdoc, "--kind", "sphere", "--name", "orb", "--into", "props",
     "--color", "#27ae60", "--x", "20", "--y", "20", "--w", "160", "--h", "160")
jrun("add-instance", pdoc, "--symbol", "props", "--name", "orb1", "--x", "760", "--y", "40")
jrun("set-perspective", pdoc, "--layer", "orb1", "--tilt-y", "20")
jrun("export", pdoc, f"{ROOT}/prim4.png")
im = Image.open(f"{ROOT}/prim4.png").convert("RGBA")
check("prim in instance+perspective renders", im.getpixel((840, 120))[1] > 80)

# inherit alpha (clipping to below in same group/symbol)
adoc = f"{ROOT}/alpha.ppaint"
jrun("create", adoc, "--size", "400x200")
jrun("add-shape", adoc, "--kind", "rect", "--name", "base", "--x", "0", "--y", "0",
     "--w", "200", "--h", "200", "--mode", "filled", "--fill", "#ffffff")
jrun("add-fill", adoc, "--color", "#ff0000", "--name", "clipred")
out = jrun("set-alpha", adoc, "--layer", "clipred", "--inherit", "on")
check("set-alpha inherit", out["inherit_alpha"] is True)
jrun("export", adoc, f"{ROOT}/alpha.png")
im = Image.open(f"{ROOT}/alpha.png").convert("RGBA")
check("inherit alpha clipped to below", im.getpixel((100, 100))[0] > 200
      and im.getpixel((300, 100))[3] == 0)
# group boundary: inherit inside group sees only below-in-group (nothing) -> invisible
jrun("add-fill", adoc, "--color", "#0000ff", "--name", "groupblue")
jrun("group", adoc, "--layers", "groupblue", "--name", "g1")
jrun("set-alpha", adoc, "--layer", "groupblue", "--inherit", "on")
jrun("export", adoc, f"{ROOT}/alpha2.png")
im = Image.open(f"{ROOT}/alpha2.png").convert("RGBA")
check("inherit alpha group boundary", im.getpixel((100, 100))[2] < 80
      and im.getpixel((100, 100))[0] > 200)
# alpha lock: tile/source layer, paint outside alpha unchanged, inside recolours
ldoc = f"{ROOT}/lock.ppaint"
jrun("create", ldoc, "--size", "100x100")
jrun("import", ldoc, green, "--name", "blob", "--at", "0,0", "--scale", "1")
out = jrun("set-alpha", ldoc, "--layer", "blob", "--lock", "on")
check("set-alpha lock", out["alpha_lock"] is True)
jrun("paint", ldoc, "--layer", "blob", "--x", "5", "--y", "5",
     "--radius", "10", "--color", "#0000ff")
jrun("paint", ldoc, "--layer", "blob", "--x", "50", "--y", "50",
     "--radius", "10", "--color", "#0000ff")
jrun("paint", ldoc, "--layer", "blob", "--x", "50", "--y", "50",
     "--radius", "10", "--erase")
jrun("export", ldoc, f"{ROOT}/lock.png")
im = Image.open(f"{ROOT}/lock.png").convert("RGBA")
check("alpha lock outside unchanged", im.getpixel((5, 5))[3] == 0)
check("alpha lock inside recoloured, alpha kept",
      im.getpixel((50, 50))[2] > 150 and im.getpixel((50, 50))[3] == 255)
# paintable mask on fill node
mdoc7 = f"{ROOT}/mask7.ppaint"
jrun("create", mdoc7, "--size", "200x200")
jrun("add-fill", mdoc7, "--color", "#ff0000", "--name", "redfill")
out = jrun("mask-op", mdoc7, "add", "--layer", "redfill")
check("mask add", out["mask"] is True and out["mask_tiles"] > 0)
jrun("paint-mask", mdoc7, "--layer", "redfill", "--x", "100", "--y", "100",
     "--radius", "40", "--value", "0")
jrun("export", mdoc7, f"{ROOT}/mask7.png")
im = Image.open(f"{ROOT}/mask7.png").convert("RGBA")
check("mask paint hides centre", im.getpixel((100, 100))[3] == 0
      and im.getpixel((10, 10))[0] > 200)
jrun("mask-op", mdoc7, "invert", "--layer", "redfill")
jrun("export", mdoc7, f"{ROOT}/mask7b.png")
im = Image.open(f"{ROOT}/mask7b.png").convert("RGBA")
check("mask invert", im.getpixel((100, 100))[0] > 200
      and im.getpixel((10, 10))[3] == 0)
jrun("mask-op", mdoc7, "remove", "--layer", "redfill")
jrun("export", mdoc7, f"{ROOT}/mask7c.png")
im = Image.open(f"{ROOT}/mask7c.png").convert("RGBA")
check("mask remove restores", im.getpixel((100, 100))[0] > 200
      and im.getpixel((10, 10))[0] > 200)
# palette in doc manifest + fill gradient
out = jrun("palette", mdoc7, "--set", "#ff0000,#00ff00,#0000ff")
check("palette set", out["palette"] == ["#ff0000", "#00ff00", "#0000ff"])
out = jrun("palette", mdoc7)
check("palette poll", len(out["palette"]) == 3)
jrun("set-fill", mdoc7, "--layer", "redfill", "--fill2", "#0000ff")
man = jrun("export-separate", mdoc7, f"{ROOT}/masksep")
check("palette+fill gradient export", man["palette"][1] == "#00ff00"
      and man["fills"][0]["fill2"] == "#0000ff")
print(f"prim doc bytes: {prim_bytes}")

# slice 8: camera projection quick options
import math
cdoc = f"{ROOT}/cam.ppaint"
jrun("create", cdoc, "--size", "400x400")
# unlit exact face colours: R red, L blue, top white, bottom black, front green, back grey
jrun("add-primitive", cdoc, "--kind", "box", "--name", "cube",
     "--prim-size", "2,2,2", "--w", "400", "--h", "400", "--x", "0", "--y", "0",
     "--faces", "#ff0000,#0000ff,#ffffff,#000000,#00ff00,#808080",
     "--ambient", "1", "--light-intensity", "0")
def cam_export(name):
    jrun("export", cdoc, f"{ROOT}/{name}.png")
    return Image.open(f"{ROOT}/{name}.png").convert("RGBA")
def color_pts(im, rgb):
    return [(x, y) for y in range(im.height) for x in range(im.width)
            if im.getpixel((x, y))[:3] == rgb and im.getpixel((x, y))[3] > 200]
def bbox(pts):
    xs = [p[0] for p in pts]; ys = [p[1] for p in pts]
    return min(xs), min(ys), max(xs), max(ys)
def centroid(pts):
    return (sum(p[0] for p in pts) / len(pts), sum(p[1] for p in pts) / len(pts))

out = jrun("set-camera", cdoc, "--layer", "cube", "--projection", "isometric")
check("iso preset", out["camera"]["projection"] == "ortho"
      and out["camera"]["preset"] == "isometric"
      and abs(out["camera"]["yaw"] + 45) < 0.01
      and abs(out["camera"]["pitch"] - 35.264) < 0.01)
im = cam_export("cam-iso")
cents = {}
for name, rgb in [("front", (0, 255, 0)), ("left", (0, 0, 255)), ("top", (255, 255, 255))]:
    pts = color_pts(im, rgb)
    check(f"iso {name} face visible", len(pts) > 5000)
    cents[name] = centroid(pts)
ctr = (sum(c[0] for c in cents.values()) / 3, sum(c[1] for c in cents.values()) / 3)
vecs = {k: (c[0] - ctr[0], c[1] - ctr[1]) for k, c in cents.items()}
lens = [math.hypot(*v) for v in vecs.values()]
check("iso face centroids equidistant", max(lens) / min(lens) < 1.08)
angs = sorted(math.degrees(math.atan2(v[1], v[0])) for v in vecs.values())
gaps = [angs[1] - angs[0], angs[2] - angs[1], angs[0] + 360 - angs[2]]
check("iso axes 120deg apart", all(abs(g - 120) < 4 for g in gaps))
alpha_pts = [(x, y) for y in range(400) for x in range(400)
             if im.getpixel((x, y))[3] > 200]
x0, y0, x1, y1 = bbox(alpha_pts)
check("iso silhouette hexagon ratio", abs((x1 - x0) / (y1 - y0) - 0.866) < 0.03)

for preset, rgb in [("front", (0, 255, 0)), ("side", (255, 0, 0)),
                    ("top", (255, 255, 255))]:
    out = jrun("set-camera", cdoc, "--layer", "cube", "--projection", preset)
    im = cam_export(f"cam-{preset}")
    pts = color_pts(im, rgb)
    others = sum(len(color_pts(im, c)) for c in
                 [(255,0,0),(0,0,255),(255,255,255),(0,255,0),(128,128,128)]
                 if c != rgb)
    x0, y0, x1, y1 = bbox(pts)
    check(f"{preset} single square face", len(pts) > 100000 and others < 50
          and abs((x1 - x0) - (y1 - y0)) <= 2 and x1 - x0 > 360)

for preset, ratio in [("cabinet", 1 + 0.5 * math.cos(math.radians(45))),
                      ("cavalier", 1 + math.cos(math.radians(45)))]:
    out = jrun("set-camera", cdoc, "--layer", "cube", "--projection", preset)
    check(f"{preset} preset params", out["camera"]["preset"] == preset
          and out["camera"]["projection"] == "oblique"
          and abs(out["camera"]["oblique_scale"] - (0.5 if preset == "cabinet" else 1.0)) < 0.01)
    im = cam_export(f"cam-{preset}")
    fx0, fy0, fx1, fy1 = bbox(color_pts(im, (0, 255, 0)))  # front face true shape
    alpha_pts = [(x, y) for y in range(400) for x in range(400)
                 if im.getpixel((x, y))[3] > 200]
    x0, y0, x1, y1 = bbox(alpha_pts)
    check(f"{preset} front square + depth ratio",
          abs((fx1 - fx0) - (fy1 - fy0)) <= 2
          and abs((x1 - x0) / (fx1 - fx0) - ratio) < 0.03
          and abs((y1 - y0) / (fy1 - fy0) - ratio) < 0.03)

out = jrun("set-camera", cdoc, "--layer", "cube", "--projection", "military")
im = cam_export("cam-military")
check("military plan + height faces", out["camera"]["preset"] == "military"
      and len(color_pts(im, (255, 255, 255))) > 20000
      and len(color_pts(im, (0, 255, 0))) > 5000)
for preset, yaw, pitch in [("dimetric", -30, 26.565), ("trimetric", -35, 25)]:
    out = jrun("set-camera", cdoc, "--layer", "cube", "--projection", preset)
    check(f"{preset} preset", out["camera"]["preset"] == preset
          and abs(out["camera"]["yaw"] - yaw) < 0.01
          and abs(out["camera"]["pitch"] - pitch) < 0.01)
    im = cam_export(f"cam-{preset}")
    check(f"{preset} renders 3 faces",
          all(len(color_pts(im, c)) > 3000
              for c in [(0,255,0),(0,0,255),(255,255,255)]))
# ortho no taper vs perspective taper: back/top edge widths via silhouette rows
jrun("set-camera", cdoc, "--layer", "cube", "--projection", "ortho",
     "--yaw", "-35", "--pitch", "20")
im_o = cam_export("cam-ortho")
jrun("set-camera", cdoc, "--layer", "cube", "--projection", "perspective")
im_p = cam_export("cam-persp")
check("ortho vs perspective differ",
      sum(1 for a, b in zip(im_o.getdata(), im_p.getdata()) if a != b) > 2000)
out = jrun("set-camera", cdoc, "--layer", "cube", "--projection", "curvilinear",
           "--curve", "0.8")
im_c = cam_export("cam-curve")
check("curvilinear remap differs, centre kept",
      out["camera"]["preset"] == "curvilinear"
      and sum(1 for a, b in zip(im_p.getdata(), im_c.getdata()) if a != b) > 500
      and im_c.getpixel((200, 200)) == im_p.getpixel((200, 200)))
# custom oblique: no preset name; preset round-trips through manifest
out = jrun("set-camera", cdoc, "--layer", "cube", "--projection", "oblique",
           "--yaw", "0", "--pitch", "0", "--oblique-angle", "30",
           "--oblique-scale", "0.7")
check("custom oblique no preset", "preset" not in out["camera"]
      and abs(out["camera"]["oblique_angle"] - 30) < 0.01)
jrun("set-camera", cdoc, "--layer", "cube", "--projection", "isometric")
man = jrun("export-separate", cdoc, f"{ROOT}/camsep")
cam = man["primitives"][0]["camera"]
check("preset manifest round-trip", cam["preset"] == "isometric"
      and cam["projection"] == "ortho" and abs(cam["pitch"] - 35.264) < 0.01)
out = jrun("export-model-frames", cdoc, "--layer", "cube", "--frames", "8",
           f"{ROOT}/iso-turn.png")
check("iso turntable", out["camera"]["preset"] == "isometric"
      and abs(out["frames"][1]["yaw"] - 0.0) < 0.01
      and Image.open(f"{ROOT}/iso-turn.png").size == (400 * 8, 400))
r = run("set-camera", cdoc, "--layer", "cube", "--projection", "bogus", expect=1)
check("bad projection refused", "bad projection" in r.stderr)
# flipped room under iso + cabinet: interior back visible, front culled
jrun("set-primitive", cdoc, "--layer", "cube", "--prim-size", "6,3,5",
     "--flipped", "--faces", "#ff0000,#0000ff,#ffffff,#000000,#00ff00,#808080")
for preset in ["isometric", "cabinet"]:
    jrun("set-camera", cdoc, "--layer", "cube", "--projection", preset)
    im = cam_export(f"cam-room-{preset}")
    check(f"flipped room {preset}",
          len(color_pts(im, (128, 128, 128))) > 3000
          and len(color_pts(im, (0, 255, 0))) < 50)
# model node camera preset too
out = jrun("set-camera", mdoc, "--layer", "house", "--projection", "cabinet")
check("model cabinet preset", out["camera"]["preset"] == "cabinet")



# ---- slice 9: drop popup dispatch + lazy tiles ----
plan = jrun("drop-plan", "a.png", "b.jpg", "c.ppaint", "d.svg", "e.ttf",
            "f.glb", "g.gpl", "h.xyz", "--selected-raster")
groups = {g["category"]: g for g in plan["groups"]}
check("drop-plan categories", set(groups) == {"image", "ppaint", "svg", "font",
                                              "model", "palette", "unknown"})
check("drop-plan multi count", groups["image"]["count"] == 2)
acts = [a["action"] for a in groups["image"]["actions"]]
check("drop-plan image actions", acts == ["kitbash", "kitbash-linked", "new-tab",
                                          "replace", "mask", "symbol"])
check("drop-plan ppaint actions",
      [a["action"] for a in groups["ppaint"]["actions"]] ==
      ["open-tab", "import-symbols"])
check("drop-plan unknown no actions", groups["unknown"]["actions"] == [])
plan2 = jrun("drop-plan", "x.png", "y.ttf", "--selected-text")
g2 = {g["category"]: g for g in plan2["groups"]}
check("drop-plan no raster no replace",
      "replace" not in [a["action"] for a in g2["image"]["actions"]])
check("drop-plan font link with text selected",
      [a["action"] for a in g2["font"]["actions"]] == ["link-font", "shared-font"])
# palette files
with open(f"{ROOT}/pal.gpl", "w") as f:
    f.write("GIMP Palette\nName: test\n255 0 0 red\n0 255 0 green\n0 0 255 blue\n")
out = jrun("palette", doc, "--load", f"{ROOT}/pal.gpl")
check("palette gpl load", len(out["palette"]) == 3)
with open(f"{ROOT}/pal.json", "w") as f:
    json.dump({"colors": ["#112233", "#445566"]}, f)
out = jrun("palette", doc, "--load", f"{ROOT}/pal.json")
check("palette json load", len(out["palette"]) == 2)
with open(f"{ROOT}/pal.ase", "wb") as f:
    f.write(b"ASEF")
r = run("palette", doc, "--load", f"{ROOT}/pal.ase", expect=1)
check("palette ase refused", "not supported" in r.stderr)
# import symbols from another doc
src_doc = f"{ROOT}/symsrc.ppaint"
jrun("create", src_doc, "--size", "200x200")
jrun("import", src_doc, red, "--name", "thing")
jrun("convert-to-symbol", src_doc, "--layers", "thing", "--name", "widget")
dst_doc = f"{ROOT}/symdst.ppaint"
jrun("create", dst_doc, "--size", "200x200")
out = jrun("import-symbols", dst_doc, src_doc)
check("import-symbols count", out["imported_symbols"] >= 2)
jrun("add-instance", dst_doc, "--symbol", "widget", "--x", "0", "--y", "0")
jrun("export", dst_doc, f"{ROOT}/symdst.png")
px = Image.open(f"{ROOT}/symdst.png").convert("RGBA").getpixel((100, 100))
check("imported symbol renders", px[0] > 150 and px[1] < 80)
# lazy tiles: viewport selection, stream-to-sharp exact vs eager
lz = f"{ROOT}/lazy.ppaint"
jrun("create", lz, "--size", "1024x768")
big1 = img(f"{ROOT}/big1.png", (1024, 768), (200, 30, 30, 255),
           lambda d: d.rectangle([0, 0, 512, 384], fill=(30, 200, 60, 255)))
big2 = img(f"{ROOT}/big2.png", (1024, 768), (30, 30, 220, 160))
jrun("import", lz, big1, "--name", "l1")
jrun("import", lz, big2, "--name", "l2")
out = jrun("lazy-check", lz, "--viewport", "0,0,256,256")
check("lazy viewport subset missing", 0 < out["first_missing"] <= 4)
check("lazy sharp exact in viewport",
      out["still_missing"] == 0 and out["diff_pixels_in_viewport"] == 0)
out = jrun("lazy-check", lz)
check("lazy full exact", out["diff_pixels_in_viewport"] == 0
      and out["sharp_items"] > out["first_items"])
out = jrun("lazy-check", lz, "--tile-cap", "4")
check("lazy tile cache eviction cap", out["tile_cache"] <= 4
      and out["diff_pixels_in_viewport"] == 0)
# edit a not-yet-loaded tile: paint loads it first, export exact
jrun("paint", lz, "--layer", "l2", "--x", "900", "--y", "700",
     "--radius", "20", "--color", "#ffffff")
jrun("export", lz, f"{ROOT}/lazy.png")
px = Image.open(f"{ROOT}/lazy.png").convert("RGBA").getpixel((900, 700))
check("edit unloaded tile", px[0] > 200 and px[1] > 200)

# audit Dec 29: crash-safety / no silent holes / no-op save / separate+inherit
import struct as _s2
def records(data):
    pos, out = 8, []
    while pos + 8 <= len(data):
        ln = _s2.unpack("<I", data[pos+4:pos+8])[0]
        if pos + 8 + ln + 4 > len(data): break
        out.append((data[pos:pos+4], pos, ln)); pos += 8 + ln + 4
    return out
adoc = f"{ROOT}/audit.ppaint"
jrun("create", adoc, "--size", "400x300"); jrun("import", adoc, green, "--name", "g")
jrun("paint", adoc, "--layer", "g", "--x", "50", "--y", "50",
     "--radius", "20", "--color", "#ffff00")
# no-op save: same transform again writes nothing
jrun("transform", adoc, "--layer", "g", "--x", "0")
size0 = os.path.getsize(adoc)
jrun("transform", adoc, "--layer", "g", "--x", "0")
check("no-op save writes nothing", os.path.getsize(adoc) == size0)
# torn tail (crash mid-append) then keep editing: edit must survive
jrun("paint", adoc, "--layer", "g", "--x", "80", "--y", "80",
     "--radius", "15", "--color", "#00ffff")
data = open(adoc, "rb").read()
mani = [p for t, p, ln in records(data) if t == b"MANI"][-1]
open(adoc, "wb").write(data[:mani - 20])  # tear inside last append
jrun("paint", adoc, "--layer", "g", "--x", "30", "--y", "30",
     "--radius", "10", "--color", "#ff00ff")
jrun("export", adoc, f"{ROOT}/audit.png")
pxs = Image.open(f"{ROOT}/audit.png").convert("RGBA").getdata()
check("torn tail truncated, later edit survives",
      any(p[0] > 200 and p[1] < 80 and p[2] > 200 for p in pxs))
# missing tile record: export + save refuse loudly, inspect counts it
data = open(adoc, "rb").read()
kept = data[:8] + b"".join(data[p:p+8+ln+4] for t, p, ln in records(data)
                            if t != b"TILE")
open(adoc, "wb").write(kept)
check("inspect counts missing records",
      jrun("inspect", adoc)["missing_records"] >= 1)
r = run("export", adoc, f"{ROOT}/audit2.png", expect=1)
check("missing tile export refused", "missing or corrupt" in r.stderr)
r = run("transform", adoc, "--layer", "g", "--x", "5", expect=1)
check("missing tile save refused", "save refused" in r.stderr)
# corrupt tile payload (CRC): export refused, not silently blank
cdoc = f"{ROOT}/audit-corrupt.ppaint"
jrun("create", cdoc, "--size", "400x300"); jrun("import", cdoc, green, "--name", "g")
jrun("paint", cdoc, "--layer", "g", "--x", "50", "--y", "50",
     "--radius", "20", "--color", "#ffff00")
data = bytearray(open(cdoc, "rb").read())
for t, p, ln in records(bytes(data)):
    if t == b"TILE":
        for k in range(p + 78, p + 8 + ln): data[k] ^= 0x5A
open(cdoc, "wb").write(data)
r = run("export", cdoc, f"{ROOT}/audit3.png", expect=1)
check("corrupt tile export refused", "missing or corrupt" in r.stderr)
# separate export: inherit-alpha instance alone must not clip to empty
idoc = f"{ROOT}/audit-inherit.ppaint"
jrun("create", idoc, "--size", "400x300")
jrun("add-fill", idoc, "--color", "#202020", "--x", "0", "--y", "0",
     "--w", "400", "--h", "300")
jrun("create-symbol", idoc, "--name", "doll", "--size", "100x100")
jrun("import", idoc, red, "--into", "doll")
jrun("add-instance", idoc, "--symbol", "doll", "--x", "50", "--y", "50")
inst = [l for l in jrun("layers", idoc)["layers"] if l["type"] == "instance"][0]
jrun("set-alpha", idoc, "--layer", inst["name"], "--inherit", "on")
jrun("set-export", idoc, "--layer", inst["name"], "--mode", "separate")
out = jrun("export-separate", idoc, f"{ROOT}/audit-sep")
unit = [u for u in out["units"] if u["name"] == inst["name"]][0]
check("separate inherit-alpha unit not empty",
      unit["trim"]["w"] > 10 and unit["trim"]["h"] > 10)


print(f"{PASS} PASS")
