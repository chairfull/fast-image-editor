# Benchmarks — VM, 2026-12-29 (slice 2 rerun)

Run: `tools/bench.sh ./build/photon-paint` (BENCH_RUNS=3, median).
Full table: bench-out/results.md (generated, not committed).

Environment: shared VM, 4 vCPU (throttled), Mesa llvmpipe software GL
under Xvfb, Qt from sysroot. Absolute numbers will differ on the R9/FX-6300;
ratios and sizes are the signal. Krita is NOT installed here — ORA
(zip of PNG layers, PIL composite) is a labelled PROXY, not .kra.
On a machine with Krita, bench.sh detects it and adds real .kra
size/boot/export rows.

Docs (deterministic, seed 1234): photo 1920×1080 ×12 noisy layers,
sprite 1024×1024 ×6 flat alpha layers, sparse 8192×8192 ×3 small layers.

## File size
| doc | .ppaint | .ora PROXY | flat PNG | flat WebP q90 |
|---|---|---|---|---|
| photo lossless | **43.58 MiB** | 56.32 MiB | 4.32 MiB | 437.6 KiB |
| photo photo95 storage | **9.44 MiB** | — | — | — |
| photo photo90 storage | **6.48 MiB** | — | — | — |
| sprite | 58.4 KiB | 58.4 KiB | 20.0 KiB | 31.0 KiB |
| sparse | 8.5 KiB | 19.5 KiB | 263.8 KiB | — |

Slice 2 codec choice (per tile: Sub+zstd vs WebP-lossless, smaller wins;
462/480 photo tiles chose WebP) took photo lossless 53.23 → 43.58 MiB.
Sprite/sparse unchanged (flat tiles stay zstd). Lossy tile storage
(per layer or doc default) is the order-of-magnitude lever for photo
kitbash layers: 43.58 → 9.44 (q95) / 6.48 MiB (q90), still 12 editable
layers vs the 437.6 KiB single flattened lossy image.
Conversion cost, one-time, VM: set-storage photo90 on the photo doc
34.9 s wall (19 s CPU, parallel tile encode); compact after 8.5 s wall.
Compact of the lossless doc: 14.7 s wall / 1.4 s CPU (VM throttling);
an earlier compact that re-encoded WebP tiles took 40.6 s median for
zero size gain and was removed — compact now copies WebP/lossy tile
bytes verbatim and only re-encodes zstd tiles stronger.

## Open / export (subprocess wall, median of 3, slice-2 rerun)
| op | photo | sprite | sparse |
|---|---|---|---|
| inspect | 95 ms | 205 ms | 87 ms |
| extract-preview | 297 ms | 198 ms | 171 ms |
| export PNG | 4639 ms | 439 ms | 17795 ms |
| export WebP | 2906 ms | 416 ms | 15883 ms |
| ORA PROXY composite→PNG | 4869 ms | 603 ms | 3688 ms |

Sparse export is CPU compose of an 8192² canvas on a throttled VM
(7.1 s in the v1 run; variance is large). Photo export improved with
WebP tile decode.

## Boot to first frame (self-reported, Xvfb/llvmpipe)
demo 960×600: 375 ms (v1) · sprite: 658 ms (v1) · photo ×12: 2070 ms.
Photo boot composes/uploads 12 full layers; lazy tile textures are future work.

## Edit (photo doc, bench-edit, slice-2 rerun)
- brush stamp r=32: 0.77 ms/stamp
- filter chain (HSV+blur+contrast) 1920×1080: CPU 581 ms, GPU 119 ms (llvmpipe!)
- transform re-render CPU composite: 297 ms (GUI transform is a GPU quad)
- incremental save after 1 stamp: 1199 ms, 190 KB written (of 43.6 MB file;
  preview compose dominates)
- full save: 1039 ms (unedited tile bytes copied verbatim)

GPU numbers are software-rendered; on the R9 the filter chain should be
far faster. Re-run tools/bench.sh there for real Krita + GPU numbers.

## Slice 3 crunch (VM, 2026-12-29)
Run: `python3 tools/bench-crunch.py ./build/photon-paint bench-out/crunch`.
Kitbash doc: 12 JPEG q90 1920×1080 gradient+noise(σ9) sources imported,
transformed/filtered, 1 brush-edited (delta) layer. Source JPEGs 6.85 MiB.

| storage | .ppaint | crunch time (VM) |
|---|---|---|
| source-preserved (original JPEG blobs) | **7.00 MiB** | — (import only) |
| tile lossless (PNG imports) | 49.18 MiB | — |
| crunch photo90 | 7.30 MiB | 30.9 s |
| crunch quant565 | 27.74 MiB | 80.1 s |
| crunch quant555 | 24.39 MiB | 66.6 s |
| crunch quant444 | 13.88 MiB | 58.2 s |
| crunch chroma2 | 32.55 MiB | 172.1 s |

Source-preservation beats even photo90 tile storage for kitbash, at zero
quality cost. Quantised modes are idempotent fixed points (test-verified
byte/pixel-identical across save cycles) but far larger than lossy;
chroma2 is slow and not recommended on this evidence. Inspect: source
96 ms / tiles 52 ms. Export PNG: source 4852 ms / tiles 6228 ms (median 3).

Sparse islands: 8192×8192, 14 diagonal photo-textured triangle islands,
one PNG layer: 9.19 MiB as embedded source blob → lossless island crunch
3.38 MiB stored (12 islands, dry-run estimate) → photo90 island crunch
**1.11 MiB** file. Islands only apply when measurably smaller; rejected
candidates are reported with bytes.

Not adopted: JXL storage (lossless measured no win: 44.66 MiB e3 vs
43.58 tile choice; lossy d1.0 4.91 MiB but libjxl here has no headers/
unversioned soname — dlopen encoder too fragile; `crunch --lossy jxl`
reports this and falls back to photo90). AVIF: source-preserve supported
(decode via ffmpeg if no Qt plugin); AVIF crunch storage not adopted —
bench-layer AV1 numbers (SVT crf35: 0.07 MiB/12 layers, α dropped) are
inflated by smooth-gradient content; needs realistic-detail + alpha +
FX-6300 encode-heat measurement first. WebP near-lossless measured
42.15 MiB — no win, not chased.

Slice 5 text/shapes/perspective (VM, median 5): demo doc 960×600 (gradient
shape, perspective board + text sign, hitbox polygon, spawn ellipse,
caption) = **11,510 bytes** .ppaint; export PNG 124 ms, `fonts` poll
58 ms, `inspect` 62 ms (process startup included).

Slice 6 shapes + 3D model reference (VM, median 5 unless noted): doc with
house.glb (76 tris) + textured cube.obj referenced = **8,093 bytes**;
`models` poll 21 ms, inspect 27 ms, export PNG (both models) 140 ms
(process startup included). In-process (`bench-edit`, median 3): house
first render 420x340 12.6 ms (mesh parse cached), cached render 0.03 ms,
turntable 8 frames 214 ms (mostly PNG encode of the 3360x340 strip).
Software rasterizer; no GPU model path yet.

## Slice 7 primitives/fill (VM, llvmpipe/offscreen)
- Doc bg fill + flipped room box + sphere: 3,841 bytes. Demo (+ clipped
  disc group + in-doc palette): 5,519 bytes. Manifest only, no tiles.
- bench-edit demo: brush stamp 1.67 ms, full save 29 ms, CPU render
  81 ms (960x600, room+sphere+clipped fill).

## Slice 9: lazy tiles / photo boot (Dec 29)

Method: same VM (shared, throttled, Mesa llvmpipe Xvfb). Bench doc
regenerated for this slice: 1920x1080, 12 PNG layers (gradient + gaussian
noise sigma9, seed 1234, alpha 255 bottom / 150 above) imported embedded,
49 MiB `.ppaint`. Before = main e3285d2 `--bench-boot`, median of 3
(2109/3165/5341 ms, noisy VM). After = median of 5 (boot) / 3 (sharp),
fresh QSettings. `--bench-sharp` opens at 100% zoom, waits for the
viewport to be fully decoded+uploaded, then pans half a viewport.

| metric | before | after |
|---|---|---|
| first frame (fit) | 3165 ms | **465 ms** |
| sharp viewport @100% | = first frame (all 12 layers upfront) | 1586 ms |
| pan half-viewport to sharp | n/a (already decoded) | 608 ms |
| RSS at sharp / after pan | not measured | 363 / 407 MiB |
| decoded tile cache | unbounded | 360 / 420 of 640 cap |

First frame is the embedded preview + whatever tiles already landed;
tiles stream centre-out on 3 decode threads, 10 ms/frame upload budget.
Filtered/perspective/flattened-group nodes still compose eagerly.
Real R9 numbers still owed (`tools/bench.sh` on the user's machine).
