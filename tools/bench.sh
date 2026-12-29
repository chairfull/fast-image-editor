#!/usr/bin/env bash
# photon-paint bench: sizes + open/export/boot/edit timings.
# Usage: tools/bench.sh [path-to-photon-paint] [workdir]
# Env:   BENCH_RUNS (default 5)   BENCH_TIMEOUT seconds per command (default 120)
# ORA/PIL numbers are a PROXY, never Krita. Real Krita runs only if `krita` is on PATH.
# Exit nonzero only if the photon-paint binary (or python3/PIL/numpy) is missing;
# every other failure is a FAIL row and the bench continues.
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BIN="${1:-./build/photon-paint}"
WORKDIR="${2:-$SCRIPT_DIR/../bench-out}"
BENCH_RUNS="${BENCH_RUNS:-5}"
export BENCH_TIMEOUT="${BENCH_TIMEOUT:-120}"

# Default binary may be meant relative to the repo root, not the caller's cwd.
if [ ! -x "$BIN" ] && [ -x "$SCRIPT_DIR/../build/photon-paint" ]; then
  BIN="$SCRIPT_DIR/../build/photon-paint"
fi
if [ ! -x "$BIN" ]; then
  echo "FAIL: photon-paint binary not found/executable: $BIN" >&2
  echo "Build it first, or pass its path: tools/bench.sh /path/to/photon-paint" >&2
  exit 1
fi
BIN="$(cd "$(dirname "$BIN")" && pwd)/$(basename "$BIN")"

case "$WORKDIR" in
  /tmp|/tmp/*)
    echo "WARN: workdir under /tmp is not persistent; using $SCRIPT_DIR/../bench-out" >&2
    WORKDIR="$SCRIPT_DIR/../bench-out" ;;
esac
mkdir -p "$WORKDIR" || { echo "FAIL: cannot create workdir $WORKDIR" >&2; exit 1; }
WORKDIR="$(cd "$WORKDIR" && pwd)"

command -v python3 >/dev/null 2>&1 || { echo "FAIL: python3 not found" >&2; exit 1; }

exec python3 - "$BIN" "$WORKDIR" "$BENCH_RUNS" <<'PY'
import json, os, platform, re, shutil, statistics, subprocess, sys, tempfile, time, zipfile
from datetime import datetime, timezone
from pathlib import Path
from xml.sax.saxutils import escape

BIN, WORKDIR = sys.argv[1], Path(sys.argv[2])
try:
    RUNS = max(1, int(sys.argv[3]))
except ValueError:
    RUNS = 5
TIMEOUT = float(os.environ.get("BENCH_TIMEOUT", "120"))
ASSETS = WORKDIR / "assets"
DOCS = WORKDIR / "docs"
for d in (ASSETS, DOCS):
    d.mkdir(parents=True, exist_ok=True)
SCRATCH = Path(tempfile.mkdtemp(prefix=".scratch-", dir=WORKDIR))

rows = []          # (section, metric, value, notes)
extra_sections = []  # raw markdown blocks (bench-edit JSON, krita note)
krita_found = shutil.which("krita") is not None

def log(msg):
    print(f"[bench] {msg}", file=sys.stderr, flush=True)

def row(section, metric, value, notes=""):
    rows.append((section, metric, str(value), notes))

def fail(section, metric, why):
    row(section, metric, "FAIL", str(why)[:300])
    log(f"FAIL {section} / {metric}: {why}")

def fmt_bytes(n):
    if n is None:
        return "FAIL"
    if n < 1024:
        return f"{n} B"
    if n < 1024 ** 2:
        return f"{n / 1024:.1f} KiB ({n} B)"
    return f"{n / 1024 ** 2:.2f} MiB ({n} B)"

def fmt_ms(ms):
    return "FAIL" if ms is None else f"{ms:.1f} ms"

def run(cmd, timeout=TIMEOUT, env=None):
    """Run once; return (seconds, CompletedProcess|None, error_str)."""
    full_env = dict(os.environ)
    if env:
        full_env.update(env)
    t0 = time.perf_counter()
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, env=full_env)
        return time.perf_counter() - t0, p, ""
    except subprocess.TimeoutExpired:
        return time.perf_counter() - t0, None, f"timeout after {timeout:.0f}s"
    except OSError as e:
        return time.perf_counter() - t0, None, str(e)

def median_cmd(section, metric, cmd, notes="", timeout=TIMEOUT, env=None, check=None):
    """Median wall time of RUNS runs. check(proc)->error str or '' to validate output."""
    times, last_err = [], ""
    for i in range(RUNS):
        dt, p, err = run(cmd, timeout=timeout, env=env)
        if err:
            last_err = err
            continue
        if p.returncode != 0:
            last_err = f"exit {p.returncode}: {(p.stderr or p.stdout).strip()[:200]}"
            continue
        if check:
            last_err = check(p)
            if last_err:
                continue
        times.append(dt * 1000.0)
    if not times:
        fail(section, metric, last_err or "no successful runs")
        return None
    med = statistics.median(times)
    row(section, metric, fmt_ms(med),
        notes + (f" median of {len(times)}/{RUNS}" if len(times) < RUNS else f" median of {RUNS}"))
    return med

def size_row(section, metric, path, notes=""):
    p = Path(path)
    if p.is_file():
        row(section, metric, fmt_bytes(p.stat().st_size), notes)
        return p.stat().st_size
    fail(section, metric, f"missing: {p}")
    return None

# ---------------------------------------------------------------- generation
try:
    import numpy as np
    from PIL import Image, ImageDraw
except ImportError as e:
    print(f"FAIL: python3 needs PIL + numpy ({e})", file=sys.stderr)
    sys.exit(1)

rng = np.random.default_rng(1234)

def photo_layer(i, w=1920, h=1080):
    """Smooth gradient + noise + shapes: photo-ish, poorly compressible."""
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    phase = i * 0.7
    r = 128 + 90 * np.sin(xx / w * 3.1 + phase) * np.cos(yy / h * 2.3)
    g = 128 + 90 * np.sin((xx + yy) / (w + h) * 4.0 + phase * 1.3)
    b = 128 + 90 * np.cos(xx / w * 2.0 - yy / h * 3.7 + phase * 0.5)
    rgb = np.stack([r, g, b], axis=-1)
    rgb += rng.normal(0, 9, rgb.shape).astype(np.float32)
    img = Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8), "RGB").convert("RGBA")
    if i > 0:
        img.putalpha(150)  # upper layers partly transparent so compositing does work
    d = ImageDraw.Draw(img, "RGBA")
    for _ in range(14):
        x, y = rng.integers(0, w - 200), rng.integers(0, h - 200)
        s = int(rng.integers(40, 320))
        col = tuple(int(c) for c in rng.integers(0, 256, 3)) + (int(rng.integers(90, 256)),)
        kind = int(rng.integers(0, 3))
        if kind == 0:
            d.ellipse([x, y, x + s, y + s * 2 // 3], fill=col)
        elif kind == 1:
            d.rectangle([x, y, x + s, y + s // 2], fill=col)
        else:
            d.polygon([(x, y + s), (x + s // 2, y), (x + s, y + s)], fill=col)
    return img

def sprite_layer(i, size=1024):
    """Flat-colour alpha shapes: sprite-ish, highly compressible."""
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    palette = [(220, 60, 50, 255), (50, 140, 220, 255), (240, 200, 60, 255),
               (70, 200, 120, 255), (160, 80, 220, 255), (240, 240, 240, 255)]
    for k in range(10):
        x, y = int(rng.integers(0, size - 260)), int(rng.integers(0, size - 260))
        s = int(rng.integers(60, 260))
        col = palette[(i + k) % len(palette)]
        if k % 3 == 0:
            d.ellipse([x, y, x + s, y + s], fill=col)
        elif k % 3 == 1:
            d.rectangle([x, y, x + s, y + s // 2], fill=col)
        else:
            d.polygon([(x, y + s), (x + s // 2, y), (x + s, y + s)], fill=col)
    return img

def sparse_layer(i, size=384):
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    col = [(230, 90, 60, 255), (60, 160, 230, 255), (90, 220, 140, 255)][i % 3]
    d.ellipse([10, 10, size - 10, size - 10], fill=col)
    d.rectangle([size // 4, size // 4, 3 * size // 4, 3 * size // 4],
                fill=(255, 255, 255, 160))
    return img

# case -> (canvas W,H, [layer images], [(x,y) offset per layer])
CASES = {}
def gen_case(name, w, h, maker, count, offsets=None):
    layers, paths = [], []
    for i in range(count):
        img = maker(i)
        p = ASSETS / f"{name}_layer{i:02d}.png"
        img.save(p)
        layers.append(img)
        paths.append(p)
    CASES[name] = dict(w=w, h=h, layers=layers, paths=paths,
                       offsets=offsets or [(0, 0)] * count)
    log(f"generated {name}: {w}x{h}, {count} layers")

try:
    gen_case("photo", 1920, 1080, photo_layer, 12)
    gen_case("sprite", 1024, 1024, sprite_layer, 6)
    gen_case("sparse", 8192, 8192, sparse_layer, 3,
             offsets=[(300, 400), (4200, 900), (6500, 6100)])
except Exception as e:  # generation failure: record and still emit a report
    fail("setup", "generate test images", repr(e))

def composite(case):
    base = Image.new("RGBA", (case["w"], case["h"]), (0, 0, 0, 0))
    for img, (x, y) in zip(case["layers"], case["offsets"]):
        base.alpha_composite(img, (x, y))
    return base

# ------------------------------------------------------- flattened + ORA proxy
def build_ora(name, case, merged):
    """OpenRaster PROXY (not Krita): mimetype stored first, stack.xml, layers, merged."""
    ora = DOCS / f"{name}.ora"
    entries = []
    for i, (img, (x, y)) in enumerate(zip(case["layers"], case["offsets"])):
        entries.append((f"data/layer{i}.png", x, y))
    # ORA lists layers top-first; our layer 0 is the bottom.
    stack = [f'<image w="{case["w"]}" h="{case["h"]}" xres="72" yres="72"><stack>']
    for i in reversed(range(len(entries))):
        src, x, y = entries[i]
        stack.append(f'<layer name="{escape(name)}-{i}" src="{src}" x="{x}" y="{y}" opacity="1"/>')
    stack.append("</stack></image>")
    with zipfile.ZipFile(ora, "w", zipfile.ZIP_DEFLATED) as z:
        info = zipfile.ZipInfo("mimetype")
        info.compress_type = zipfile.ZIP_STORED  # must be first + stored
        z.writestr(info, "image/openraster")
        z.writestr("stack.xml", "".join(stack))
        for i, p in enumerate(case["paths"]):
            z.write(p, f"data/layer{i}.png")
        merged_path = SCRATCH / f"{name}_merged.png"
        merged.save(merged_path)
        z.write(merged_path, "mergedimage.png")
    return ora

flat_png, flat_webp, ora_path = {}, {}, {}
for name, case in CASES.items():
    try:
        merged = composite(case)
        flat_png[name] = DOCS / f"{name}_flat.png"
        merged.save(flat_png[name])
        if name != "sparse":  # 8192px WebP encode is slow/memory-heavy; skip, noted below
            flat_webp[name] = DOCS / f"{name}_flat.webp"
            merged.save(flat_webp[name], quality=90)
        ora_path[name] = build_ora(name, case, merged)
        del merged
        log(f"built {name} flattened PNG/WebP + ORA proxy")
    except Exception as e:
        fail("setup", f"flattened/ORA proxy ({name})", repr(e))

# ------------------------------------------------------------- ppaint via CLI
ppaint_path = {}
for name, case in CASES.items():
    doc = DOCS / f"{name}.ppaint"
    doc.unlink(missing_ok=True)
    _, p, err = run([BIN, "create", str(doc), "--size", f"{case['w']}x{case['h']}"])
    if err or p.returncode != 0:
        fail("setup", f"create {name}.ppaint",
             err or f"exit {p.returncode}: {(p.stderr or p.stdout).strip()[:200]}")
        continue
    _, p, err = run([BIN, "import", str(doc)] + [str(x) for x in case["paths"]],
                    timeout=max(TIMEOUT, 300))
    if err or p.returncode != 0:  # salvage: import one by one
        log(f"batch import {name} failed ({err or p.returncode}); retrying per-image")
        bad = ""
        for path in case["paths"]:
            _, p2, err2 = run([BIN, "import", str(doc), str(path)], timeout=max(TIMEOUT, 300))
            if err2 or p2.returncode != 0:
                bad = err2 or f"exit {p2.returncode}: {(p2.stderr or p2.stdout).strip()[:200]}"
                break
        if bad:
            fail("setup", f"import {name} layers", bad)
            continue
    ppaint_path[name] = doc
    log(f"built {name}.ppaint")

# -------------------------------------------------------------------- sizes
for name in CASES:
    case = CASES[name]
    label = f"{name} {case['w']}x{case['h']} x{len(case['layers'])} layers"
    if name in ppaint_path:
        size_row("file size", f"{label} — .ppaint", ppaint_path[name])
    if name in ora_path:
        size_row("file size", f"{label} — .ora PROXY (zip of PNG layers)", ora_path[name])
    if name in flat_png:
        size_row("file size", f"{label} — flattened PNG (PIL)", flat_png[name])
    if name in flat_webp:
        size_row("file size", f"{label} — flattened WebP q90 (PIL)", flat_webp[name])
    elif name == "sparse":
        row("file size", f"{label} — flattened WebP", "skipped", "8192px WebP encode omitted")

# ------------------------------------------------------------- timed: ppaint
def out_file(suffix):
    return str(SCRATCH / f"out{suffix}")

def file_nonempty(path):
    def check(_p):
        f = Path(path)
        return "" if f.is_file() and f.stat().st_size > 0 else f"no/empty output {path}"
    return check

for name in CASES:
    if name not in ppaint_path:
        fail("open+export", f"{name} .ppaint export PNG", "doc not built (see setup)")
        continue
    doc = str(ppaint_path[name])
    median_cmd("open+export", f"{name}: photon-paint export → PNG (open+flatten+save)",
               [BIN, "export", doc, out_file(".png")], check=file_nonempty(out_file(".png")))
    median_cmd("open+export", f"{name}: photon-paint export → WebP (open+flatten+save)",
               [BIN, "export", doc, out_file(".webp")], check=file_nonempty(out_file(".webp")))
    median_cmd("open+export", f"{name}: photon-paint extract-preview",
               [BIN, "extract-preview", doc, out_file("_preview.png")],
               check=file_nonempty(out_file("_preview.png")))
    median_cmd("open+export", f"{name}: photon-paint inspect",
               [BIN, "inspect", doc])

if "photo" in ppaint_path:
    sep = SCRATCH / "separate"
    sep.mkdir(exist_ok=True)
    median_cmd("open+export", "photo: photon-paint export-separate (12 layers)",
               [BIN, "export-separate", str(ppaint_path["photo"]), str(sep)])
    compact_copy = SCRATCH / "photo_compact.ppaint"
    def compact_once(_p=None):
        shutil.copyfile(ppaint_path["photo"], compact_copy)
        return ""
    # compact mutates its input, so re-copy before each run via a wrapper command
    wrapper = ("import shutil,subprocess,sys;"
               f"shutil.copyfile({str(ppaint_path['photo'])!r},{str(compact_copy)!r});"
               f"sys.exit(subprocess.run([{BIN!r},'compact',{str(compact_copy)!r}]).returncode)")
    median_cmd("open+export", "photo: photon-paint compact (incl. re-copy of doc)",
               [sys.executable, "-c", wrapper])
    if compact_copy.is_file():
        size_row("file size", "photo — .ppaint after compact", compact_copy)
    for mode in ("photo95", "photo90"):
        store_copy = SCRATCH / f"photo_{mode}.ppaint"
        shutil.copyfile(ppaint_path["photo"], store_copy)
        def store_once(_p=None, mode=mode, store_copy=store_copy):
            shutil.copyfile(ppaint_path["photo"], store_copy)
            return ""
        wrapper = ("import shutil,subprocess,sys;"
                   f"shutil.copyfile({str(ppaint_path['photo'])!r},{str(store_copy)!r});"
                   f"subprocess.run([{BIN!r},'set-storage',{str(store_copy)!r},'--mode',{mode!r}],check=True,capture_output=True);"
                   f"sys.exit(subprocess.run([{BIN!r},'compact',{str(store_copy)!r}]).returncode)")
        median_cmd("open+export", f"photo: set-storage {mode} + compact (incl. re-copy)",
                   [sys.executable, "-c", wrapper])
        if store_copy.is_file():
            size_row("file size", f"photo — .ppaint {mode} storage (lossy tiles)", store_copy)

# ------------------------------------------- timed: ORA proxy + PNG decode
ORA_COMPOSITE = r"""
import sys, zipfile
import xml.etree.ElementTree as ET
from PIL import Image
ora, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(ora) as z:
    root = ET.fromstring(z.read("stack.xml"))
    base = Image.new("RGBA", (int(root.get("w")), int(root.get("h"))), (0, 0, 0, 0))
    layers = root.find("stack").findall("layer")  # top-first in ORA
    for lay in reversed(layers):
        with z.open(lay.get("src")) as f:
            img = Image.open(f).convert("RGBA")
            img.load()
        base.alpha_composite(img, (int(lay.get("x", 0)), int(lay.get("y", 0))))
    base.save(out)
"""
PNG_DECODE = r"""
import sys
from PIL import Image
img = Image.open(sys.argv[1])
img.load()
img.convert("RGBA")
"""
for name in CASES:
    if name in ora_path:
        median_cmd("open+export (PROXY)",
                   f"{name}: ORA PROXY unzip+composite+save PNG (python/PIL subprocess)",
                   [sys.executable, "-c", ORA_COMPOSITE, str(ora_path[name]), out_file("_ora.png")],
                   check=file_nonempty(out_file("_ora.png")))
    if name in flat_png:
        median_cmd("open+export (PROXY)",
                   f"{name}: flattened PNG decode only (python/PIL subprocess)",
                   [sys.executable, "-c", PNG_DECODE, str(flat_png[name])])

# ------------------------------------------------------- bench-edit / boot
edit_doc = ppaint_path.get("photo") or next(iter(ppaint_path.values()), None)
if edit_doc is None:
    fail("bench-edit", "photon-paint --bench-edit", "no .ppaint doc built")
else:
    xvfb0 = shutil.which("xvfb-run")
    edit_cmd = ([xvfb0, "-a"] if xvfb0 and not os.environ.get("DISPLAY") else []) + [BIN, "--bench-edit", str(edit_doc)]
    _, p, err = run(edit_cmd, timeout=max(TIMEOUT, 300))
    if err or p.returncode != 0:
        fail("bench-edit", f"photon-paint --bench-edit {edit_doc.name}",
             err or f"exit {p.returncode}: {(p.stderr or p.stdout).strip()[:300]}")
    else:
        raw = p.stdout.strip()
        try:
            pretty = json.dumps(json.loads(raw), indent=2, sort_keys=True)
        except ValueError:
            pretty = raw
            row("bench-edit", "--bench-edit output", "non-JSON (raw below)", "")
        extra_sections.append(
            f"### `--bench-edit {edit_doc.name}` (passthrough)\n\n```json\n{pretty}\n```\n")

xvfb = shutil.which("xvfb-run")
if edit_doc is None:
    fail("bench-boot", "photon-paint --bench-boot", "no .ppaint doc built")
elif xvfb:
    boot_cmd = [xvfb, "-a", BIN, "--bench-boot", str(edit_doc)]
    notes = "under xvfb-run; wall incl. Xvfb start"
elif os.environ.get("DISPLAY"):
    boot_cmd = [BIN, "--bench-boot", str(edit_doc)]
    notes = "on $DISPLAY"
else:
    boot_cmd = None
    fail("bench-boot", "photon-paint --bench-boot", "no xvfb-run and no $DISPLAY")
if boot_cmd:
    median_cmd("bench-boot", f"photon-paint --bench-boot {edit_doc.name} (wall)", boot_cmd, notes)
    # self-reported boot ms, parsed from stdout (last number printed)
    vals, last_err = [], ""
    for _ in range(RUNS):
        _, p, err = run(boot_cmd)
        nums = re.findall(r"[-+]?\d+(?:\.\d+)?", p.stdout) if p else []
        if err or p.returncode != 0 or not nums:
            last_err = err or f"exit {p.returncode if p else '?'}: no number in stdout"
            continue
        vals.append(float(nums[-1]))
    if vals:
        row("bench-boot", f"photon-paint --bench-boot {edit_doc.name} (self-reported)",
            fmt_ms(statistics.median(vals)), f"median of {len(vals)}/{RUNS}")
    else:
        fail("bench-boot", "self-reported boot ms", last_err)

# ---------------------------------------------------------------- real Krita
if not krita_found:
    extra_sections.append("Krita not found on PATH — proxy numbers only, no real-Krita section.\n")
else:
    krita = shutil.which("krita")
    if xvfb:
        prefix, kenv, knote = [xvfb, "-a"], None, "under xvfb-run"
    else:
        prefix, kenv, knote = [], {"QT_QPA_PLATFORM": "offscreen"}, "QT_QPA_PLATFORM=offscreen"
    extra_sections.append(f"### REAL KRITA ({krita}, {knote})\n")
    kra = DOCS / "photo.kra"
    src_ora = ora_path.get("photo")
    if src_ora is None:
        fail("REAL KRITA", "convert photo.ora → photo.kra", "ORA proxy not built")
    else:
        kra.unlink(missing_ok=True)
        dt, p, err = run(prefix + [krita, "--export", "--export-filename", str(kra), str(src_ora)],
                         timeout=120, env=kenv)
        if err or p.returncode != 0 or not kra.is_file():
            fail("REAL KRITA", "convert photo.ora → photo.kra",
                 err or f"exit {p.returncode}: {(p.stderr or p.stdout).strip()[:300]}")
        else:
            row("REAL KRITA", "convert photo.ora → photo.kra (one run)", fmt_ms(dt * 1000), knote)
            size_row("REAL KRITA", "photo 1920x1080 x12 layers — .kra", kra)
            median_cmd("REAL KRITA", "krita headless export photo.kra → PNG",
                       prefix + [krita, "--export", "--export-filename",
                                 out_file("_krita.png"), str(kra)],
                       notes=knote, timeout=120, env=kenv,
                       check=file_nonempty(out_file("_krita.png")))
    median_cmd("REAL KRITA", "krita boot proxy (`krita --help` wall, not GUI boot)",
               prefix + [krita, "--help"], notes=knote, timeout=120, env=kenv)

# ------------------------------------------------------------------- report
env_line = (f"{platform.system()} {platform.release()} {platform.machine()} · "
            f"{os.cpu_count()} CPUs · python {platform.python_version()} · "
            f"{datetime.now(timezone.utc).strftime('%Y-%m-%d %H:%M UTC')}")
lines = [
    "# photon-paint bench",
    "",
    f"Environment: {env_line} (`{os.uname().sysname} {os.uname().release} {os.uname().machine}`)",
    f"Binary: `{BIN}` · runs per timing: {RUNS} (median) · per-command timeout: {TIMEOUT:.0f}s",
    "",
    "Method: deterministic generated images (seed 1234) — photo 1920x1080 x12 layers "
    "(gradients+noise+shapes), sprite 1024x1024 x6 flat alpha layers, sparse 8192x8192 "
    "x3 small layers. `.ppaint` built via CLI create/import. ORA is a PROXY built with "
    "python zipfile (mimetype stored first, stack.xml, data/layerN.png, mergedimage.png) "
    "and composited with PIL — it is NOT Krita and says nothing about .kra. Flattened "
    "PNG/WebP via PIL. Timings are subprocess wall time (process start included) for "
    "photon-paint, the ORA/PNG python snippets, and Krita alike. FAIL rows mean that "
    "step failed; the bench continued.",
    "",
    "| section | metric | value | notes |",
    "|---|---|---|---|",
]
for section, metric, value, notes in rows:
    clean = lambda s: s.replace("|", "\\|").replace("\n", " ")
    lines.append(f"| {clean(section)} | {clean(metric)} | {clean(value)} | {clean(notes)} |")
lines.append("")
lines.extend(extra_sections)
report = "\n".join(lines) + "\n"

(WORKDIR / "results.md").write_text(report)
shutil.rmtree(SCRATCH, ignore_errors=True)
print(report)
log(f"wrote {WORKDIR / 'results.md'}")
PY
