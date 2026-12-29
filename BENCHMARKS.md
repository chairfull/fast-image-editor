# Benchmarks — VM, 2026-12-29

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
| photo | 53.23 MiB | 56.32 MiB | 4.32 MiB | 437.6 KiB |
| sprite | 58.4 KiB | 58.4 KiB | 20.0 KiB | 31.0 KiB |
| sparse | 8.5 KiB | 19.5 KiB | 263.8 KiB | — |

Noisy photo layers are the worst case for any lossless layer format;
.ppaint still beats the ORA proxy (Sub-filter + zstd tiles, dedup).
Sparse/flat game art is where tiles win big.

## Open / export (subprocess wall, median of 3)
| op | photo | sprite | sparse |
|---|---|---|---|
| inspect | 78 ms | 97 ms | 72 ms |
| extract-preview | 321 ms | 186 ms | 78 ms |
| export PNG | 5757 ms | 304 ms | 7097 ms |
| export WebP | 3401 ms | 391 ms | 12833 ms |
| ORA PROXY composite→PNG | 4770 ms | 608 ms | 4424 ms |

## Boot to first frame (self-reported, Xvfb/llvmpipe)
demo 960×600: 375 ms · sprite: 658 ms · photo ×12: 1871 ms.
Photo boot composes/uploads 12 full layers; lazy tile textures are future work.

## Edit (photo doc, bench-edit)
- brush stamp r=32: 1.0–2.0 ms/stamp
- filter chain (HSV+blur+contrast) 1920×1080: CPU 598 ms, GPU 155 ms (llvmpipe!)
- transform re-render CPU composite: 498 ms (GUI transform is a GPU quad)
- incremental save after 1 stamp: 575 ms, 220 KB written (of 53 MB file)
- full save: 2.9–4.3 s

GPU numbers are software-rendered; on the R9 the filter chain should be
far faster. Re-run tools/bench.sh there for real Krita + GPU numbers.
