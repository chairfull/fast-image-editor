# photon-paint

Fast image editor for games. Kit-bashing first, agents first.

![screenshot](docs/screenshot.png)

- Tabs per project/symbol, each remembering its workspace. Symbol = flat
  layers; group = one level inside a symbol; deeper = symbol.
- Layers/symbols/instances/stamps/markers; export separate, flattened, or data.
- Tile storage per layer: lossless, or photo95/photo90 lossy for photo layers.
- Non-destructive filters, GPU in GUI, CPU for headless export.
- `.ppaint`: sparse deduplicated tiles, incremental save. [FORMAT.md](FORMAT.md)
- Every GUI op is a CLI op: `photon-paint help`
- Photon integration: [docs/photon-connector.md](docs/photon-connector.md)

## Build
```sh
./install.sh        # deps + build + desktop/mime
./build.sh          # build only
python3 tests/run_tests.py ./build/photon-paint
tools/bench.sh      # format/boot/edit benchmarks (real Krita if installed)
```

Qt6 Widgets + OpenGL, zstd. MIT (provisional).
