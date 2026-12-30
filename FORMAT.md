# .ppaint format v1

Append-only record pack. Manifest last; torn tail ignored on load.

```
magic   "PPAINT1\n"
record  type[4]  u32le len  payload  u32le crc32(payload)
  TILE  hash[64 ascii] u16le w u16le h codec[1] payload
        codec 1 = zstd(PNG-Sub-filtered RGBA8888)   (v1 files: only this)
        codec 2 = WebP lossless   codec 3 = WebP lossy (photo storage)
        codec 4/5 = constant-alpha byte + WebP lossy/lossless (RGB opaque)
        codec 6 = flat colour, 4 bytes RGBA fill w x h
  BLOB  hash[64 ascii] fmtlen[1] fmt bytes   (original source image)
  PREV  codec[1] ('W' webp | 'P' png) preview image, max 512px
  MANI  JSON manifest (below)
```

- Tiles 256×256, sparse (transparent tiles absent), content-addressed
  (SHA-256 of `WxH:` + raw bytes), deduplicated across layers/symbols.
- New lossless tiles: Sub+zstd vs WebP-lossless, smaller stored (WebP only
  tried when zstd ratio is poor; flat tiles stay zstd). Encode is parallel.
- Storage quality per raster layer / document default:
  `lossless|photo95|photo90|quant565|quant555|quant444|chroma2`
  (node `storage`, manifest `storage`).
  Lossy tiles are WebP q95/q90; tile identity becomes the *decoded* pixels,
  so a settled lossy tile is never re-encoded (no generation loss) — its
  stored bytes are copied verbatim on compact/save-as. Switching quality
  re-encodes that layer's tiles on next save. Masks always lossless.
  Quantised modes land pixels on a fixed grid (RGB565/555/444, or half-res
  chroma + full luma/alpha) then encode losslessly: a fixed point, so any
  number of saves keeps identical pixels. Alpha-aware lossy encode zeroes/
  quantises RGB under ~zero alpha (invisible); lossless never alters pixels.
- **No generation loss, guaranteed:** settled blobs/tiles are copied
  byte-identical across save/compact/save-as (test-verified). Lossy
  conversion is one-time and explicit (storage mode / crunch flag); editing
  a lossy tile re-encodes only that tile.
- Source-preserving kitbash: imported JPEG/WebP/AVIF/JXL (or small PNG)
  layers store the original encoded bytes as a content-addressed BLOB,
  deduplicated across layers; no pixel tiles. Transform/flip/blend/filters/
  mask stay non-destructive; brush/fill edits land in sparse `delta_tiles`
  over the source, erase lands in the mask. Linked layers store no bytes
  (path+hash; missing source renders a magenta placeholder, relink fixes).
  Paste stores the smaller of PNG / WebP-q95 blob (quality labelled).
  AVIF/JXL decode via ffmpeg when no Qt plugin (optional dependency);
  AVIF/JXL *storage* not adopted: JXL lossless measured no win, lossy
  encode/dependency cost not yet justified vs WebP + source-preservation.
- Crunch (`crunch` CLI / File menu, `--dry-run` reports first): per layer
  source-preserve conversion (unedited tile layers with source on disk),
  dedup, prune tiles outside canvas / fully masked out, quadtree/component
  alpha islands where measurably smaller (trimmed rect + alpha contour;
  hard-edge islands in lossy modes store RGB opaque + contour alpha),
  optional lossy/quant storage, optional store-at-use-size (downscaled
  source, original dims kept; linked = relink restores, embedded =
  destructive, labelled). Islands edit via delta tiles; repack on crunch.
- Save appends only new tiles + preview + manifest; unedited tile records
  are never rewritten. A save with no changes writes nothing. `compact`
  rewrites with referenced tiles only, re-encoding lossless tiles stronger
  and keeping the smaller result, via tmp file + atomic rename (original
  kept on any failure). Crash mid-append: last good manifest wins, and the
  torn tail is truncated before the next append so later saves are never
  lost to scanner desync. Tile/blob CRCs verify on decode; export refuses
  missing/corrupt records instead of rendering holes (`inspect` counts
  missing). Old v1 files load unchanged; pre-codec builds cannot read
  codec 2/3 tiles.
- Load scans record headers, seeks past tile payloads, decodes tiles lazily.
  `extract-preview` reads only the preview record.
- Brush edits use temp tile ids in memory; hashed once, at save.

## Manifest
JSON: `{format, version, name, w, h, root, generation, tile_size, storage, symbols[]}`

Symbol: `{id, name, w, h, nodes[], variant_groups[], clips[]}`.
Root symbol = canvas.

Node: `{id, name, type, visible, opacity, blend, export, tags, x, y,
scale, rotation, flip, frame, variant_group, variant_option, filters[],
inherit_alpha?, alpha_lock?, mask_tiles/mask_enabled/mask_invert?}`
plus per type. `inherit_alpha` clips the node to the alpha of everything
below it in the same group/symbol (Krita inherit alpha; data-only areas
don't clip, blend modes accumulate as SourceOver alpha). `alpha_lock`
preserves transparency while painting (raster). Mask tiles are greyscale
in node-local coords, any node type; missing tile = reveal (white).

- `raster`: `tiles{"tx,ty": hash}`, `content[w,h]`, optional
  `source/source_hash/linked`, `source_blob/source_format/source_quality`,
  `source_orig[w,h]`, `delta_tiles{}`, `islands[{x,y,w,h,hash,contour,
  alpha_contour}]`, `storage` (absent = inherit document default)
- `group`: `children[]` — one level only; children are flat nodes.
  Deeper structure is a symbol (named, reusable, own size/origin/variants/
  clips, edited in its own tab). Group = local organisation: fold,
  visibility, opacity, blend, filters, export mode, variant assignment.
  Readers accept deeper nesting; GUI/CLI creation refuses it.
- `instance`: `symbol`, `clip/clip_frame`, `variant_choices{}`
- `stamp`: `symbol`, `grid[w,h]`, `placements[{symbol,cell,use_cell,x,y,
  rotation,scale,flip,variant}]`
- `marker`: `markers[{id,name,type:point|box|polygon,x,y,w,h,points}]`

`export`: `inherit|separate|flatten|omit|data`.
Filters: `{type, enabled, params{}}` — brightness_contrast, hsv,
gamma_levels, invert, grayscale, blur, sharpen, posterize, threshold.
Variant group: `{name, options[], default}` (exclusive paper-doll toggle).
Clip: `{name, start, end, fps, mode:loop|pingpong|once}`; node `frame`
pins a node to one frame (-1 = all).

Instances/stamps form a DAG: transitive self-reference rejected on
insert and load, cycle path reported. Render depth cap 16.

## Text, shapes, perspective
- Text node: `text`, `font{family,style,path?,hash?,fallbacks?}` (path
  relative to doc when possible; fonts are **never packed**), size,
  letter-spacing, line-height, box width, align, colour, stroke, anchor
  (tl..br), cached `layout{lines[{text,x,y,baseline,width,glyphs[{id,x,y,
  advance}]}],bounds,ascent,descent,codepoints,font_status}`. Manifest
  top-level `fonts[]` lists required fonts + glyph codepoints used —
  pollable without decoding tiles (`fonts`, `inspect --fonts` add
  resolved/missing status). Resolution: linked path → shared folder
  (`$PHOTON_PAINT_FONT_DIR` or `~/.local/share/photon-paint/fonts`) →
  system → fallback chain → bundled DejaVu Sans. Outline paths are an
  explicit export opt-in only (`export-separate --outline-text`).
- Shape node: `shape` kind, `size`/`points`/`ctrls`, `mode`
  (filled|outline|both), fill (+`fill2` gradient), `outline`/`outline_w`,
  semantic `tag`. Old `stroke`/`stroke_w` manifests load (cap/join/dash
  ignored, plain outline). Tagged areas default to `export:data`: in the
  export manifest (`shapes[]`, px + normalized points), ghosted in GUI,
  absent from flattened pixels.
- Model node: `model{path,hash}` (relative to doc when possible; the file
  is **never packed**), `size[w,h]`, `camera{yaw,pitch,distance(0=fit),
  fov,projection(perspective|ortho|oblique|curvilinear),preset?,
  oblique_angle/oblique_scale?,curve?,target[3]}`,
  `light{yaw,pitch,intensity,ambient}`. Presets: isometric ortho
  yaw-45/pitch35.264, dimetric -30/26.565, trimetric -35/25, cabinet
  oblique front 45°/0.5, cavalier 45°/1, military oblique plan -135°/1,
  top/front/side ortho; curvilinear = perspective + radial remap. Static
  glTF/GLB/OBJ (+MTL, base-colour texture referenced beside the model).
  Manifest top-level `models[]` is pollable (`models`, `inspect --models`
  add status ok/missing/hash-mismatch/error, triangles, bounds3d,
  unsupported features). Renders to an image (cached by
  hash/camera/light/size), then the normal 2D pipeline applies.
- Primitive node: `primitive` (box|sphere|cylinder|cone), `prim_size[W,H,D]`
  (sphere/cylinder/cone: W = diameter, H = height), `color`,
  `face_colors[6]` (box right/left/top/bottom/front/back), `flipped`
  (inside faces: room interior/dome), `hide_front` (box dollhouse),
  `edges`, `smooth`, `segments`/`rings`, plus model `size/camera/light`.
  Parametric mesh generated at render, cached; turntable export works.
  Colour only, no face textures.
- Fill node: `color` (+`fill2` 2-stop gradient), `size[w,h]`. One colour,
  manifest only, no tiles/blob; renders crisp at any scale.
- Doc palette: top-level `palette[]` of colours, only when stored in doc
  (GUI `in doc` toggle / `palette` CLI); otherwise palette + recents live
  in QSettings, never in the file.
- Perspective: `perspective{corners[4] (node-local, TL TR BR BL),
  tilt_x, tilt_y, distance}` on any visual node/group/instance. Corners
  authoritative; tilt regenerates them from local bounds. No scene
  camera. Export manifest carries quad corners; exports bake the warp.

## Export
- Flatten: PNG/WebP.
- Separate: trimmed PNG per unit + `manifest.json` (trim, origin offset,
  markers in unit coords, variant groups, clips, stamps, texts, shapes,
  fonts, models, primitives, fills, palette, perspectives). Separate node =
  whole subtree one unit; flatten merges into the parent unit; inherit
  group recurses so separate children still split out; omit/data no image.
  A variant-assigned unit renders with its own option selected.

## Workspace (not in the file)
Per-tab zoom/pan/tool/brush/colour/markers/variant/clip/folds/selection
persist in QSettings keyed by file path + symbol id (`workspace` CLI
get/set). Open tabs restore on launch. Workspace changes never dirty or
rewrite the `.ppaint`; unsaved docs keep workspace in-tab only.
- Stamps: JSON placements (symbol, cell, x/y, flip, rotation, variant).

## Lazy loading (runtime only, no format change)

The embedded preview is the first-frame underlay while tiles stream.
Plain raster nodes render per-256px-tile for the visible viewport only;
decoded tiles (cap 640), composed delta/mask/source tiles (cap 640) and
GL textures (cap 768) are LRU-evicted, tmp/unwritten tiles pinned.
Source-preserved layers decode once async, then tile from cache.
Export/save/paint always load full-res exact. Filtered, perspective and
flattened group/instance/stamp nodes compose eagerly. Drop-popup
remembered choices live in QSettings (`drop/<category>`), never in the
file. `import-symbols` copies referenced tiles/blobs (content-addressed)
and remaps symbol/node ids.
