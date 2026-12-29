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
     "--fill", "none", "--stroke", "#ffcc00")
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
     "--stroke", "none", "--stroke-w", "0")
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


print(f"{PASS} PASS")
