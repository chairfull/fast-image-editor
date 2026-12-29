# photon-paint

Fast image editor for games. Kit-bashing first, agents first.

![screenshot](docs/screenshot.png)

- Tabs per project/symbol, each remembering its workspace. Symbol = flat
  layers; group = one level inside a symbol; deeper = symbol.
- Layers/symbols/instances/stamps/markers; export separate, flattened, or data.
- GUI symbols: F8 converts layer(s)/group to a symbol (origin = selection
  bounds top-left, instance replaces in place); library panel places
  instances (drag or Place+click), rename/duplicate/delete/export; instance
  clip/variant/swap/break-apart; variant+clip editors; Mark tool (click
  point, drag box); Stamp tool paints grid placements.
- Kitbash layers keep their original JPEG/WebP/AVIF/JXL bytes (deduped);
  paint lands in delta tiles, erase in a mask. Linked mode stores no bytes.
- Crunch (File menu / `crunch` CLI): best storage per layer, dry-run report.
  Storage per layer: lossless, photo95/photo90 (lossy once, explicit), or
  quant565/555/444/chroma2 (idempotent grid — re-saving never degrades).
- No generation loss: settled blobs/tiles are copied byte-identical across
  save/compact/save-as; only edited tiles re-encode.
- Text nodes: fonts referenced by path/family/hash, never packed;
  `fonts` / `inspect --fonts` polls requirements + glyphs used. Missing
  font falls back (chain, then bundled DejaVu Sans) and says so. Layout
  (glyphs/advances/baseline) cached, pixels rasterized at zoom.
- Shape/area nodes: rect/rounded/ellipse/polygon/polyline/path, paint
  mode filled/outline/both (fill/gradient + outline colour/width, nothing
  fancier — styling belongs in the engine/generator), semantic tags
  (hitbox/spawn/placement/trigger/collision) exporting as data (px +
  normalized) — ghosted in GUI, not flattened. SVG subset import/export
  (basic shapes/text, skipped elements/line-styles reported).
- 3D model nodes (spike): glTF/GLB/OBJ referenced by path+hash, never
  packed; static meshes, vertex colours, base-colour texture, one light.
  Ctrl+drag orbits; Proj preset + yaw/pitch/FOV/light in props
  (perspective/ortho/isometric/dimetric/trimetric/cabinet/cavalier/
  military/top/front/side/curvilinear; keys 1/3/7/0 = front/side/top/iso;
  CLI `set-camera --projection …`); missing = magenta
  placeholder + relink. `models` / `inspect --models` polls status/tris/
  bounds; `export-model-frames` writes a turntable strip + manifest.
  Skinning/animation/morphs/extensions reported, static pose rendered.
  Demo models: `tools/make-models.py` → `assets/models/`.
- Primitive nodes: parametric box/sphere/cylinder/cone, manifest only.
  Box W/H/D + per-face colours, Flipped = inside faces (room interior),
  Hide front = dollhouse view, edge overlay; sphere flipped = dome.
  Same camera/light/turntable as models. Add menu / `add-primitive`.
- Alpha masking trio: Inherit α clips a node/group to the alpha below it
  in its group/symbol (Krita semantics, GPU + export matched); Lock α
  preserves transparency while painting; paintable layer mask on any node
  (Brush hides, Erase reveals, invert/fill/clear, thumbnail in layer row).
- Palette panel: click = foreground, drag swatch to canvas/layers/group =
  solid fill layer (one colour, manifest only, no tiles; gradient
  optional), drag onto fill/shape/text recolours. Recents + doc colours
  shown; palette in QSettings or in the doc manifest (`in doc` toggle).
- Perspective per node/group: tilt X/Y + distance, or drag corners.
  GPU warp on canvas, CPU warp on export; quad in export manifest.
- Non-destructive filters, GPU in GUI, CPU for headless export.
- `.ppaint`: sparse deduplicated tiles, incremental save. [FORMAT.md](FORMAT.md)
- Drop files on canvas/tabs/layers/library: popup asks what to do
  (kitbash here/linked, new tab, replace source, mask, symbol, import
  shapes/symbols, link font, model node, palette gpl/json; unknown =
  reported, ignored). Placed at the drop point / into the group / on that
  tab. Ctrl = here, Shift = new tab, Esc cancels; Remember per file type
  (View > Reset drop choices). Paste stays instant, no popup.
- Lazy tiles: first frame shows the embedded preview; only viewport
  tiles decode (3 threads, capped caches), pan/zoom streams the rest.
  Export/save/edit always full-res exact. `--bench-sharp DOC` measures it.
- Every GUI op is a CLI op: `photon-paint help` (`drop-plan`,
  `import-symbols`, `palette --load`, `lazy-check` included)
- Photon integration: [docs/photon-connector.md](docs/photon-connector.md)

## Build
```sh
./install.sh        # deps + build + desktop/mime
./build.sh          # build only
python3 tests/run_tests.py ./build/photon-paint
tools/bench.sh      # format/boot/edit benchmarks (real Krita if installed)
python3 tools/bench-crunch.py  # source-preserve/islands/quant sizes
```

Qt6 Widgets + OpenGL, zstd. MIT (provisional).
