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
