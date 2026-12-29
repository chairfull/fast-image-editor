# .ppaint format v1

Append-only record pack. Manifest last; torn tail ignored on load.

```
magic   "PPAINT1\n"
record  type[4]  u32le len  payload  u32le crc32(payload)
  TILE  hash[64 ascii] u16le w u16le h codec[1] payload
        codec 1 = zstd(PNG-Sub-filtered RGBA8888)   (v1 files: only this)
        codec 2 = WebP lossless   codec 3 = WebP lossy (photo storage)
  PREV  codec[1] ('W' webp | 'P' png) preview image, max 512px
  MANI  JSON manifest (below)
```

- Tiles 256×256, sparse (transparent tiles absent), content-addressed
  (SHA-256 of `WxH:` + raw bytes), deduplicated across layers/symbols.
- New lossless tiles: Sub+zstd vs WebP-lossless, smaller stored (WebP only
  tried when zstd ratio is poor; flat tiles stay zstd). Encode is parallel.
- Storage quality per raster layer / document default:
  `lossless|photo95|photo90` (node `storage`, manifest `storage`).
  Lossy tiles are WebP q95/q90; tile identity becomes the *decoded* pixels,
  so a settled lossy tile is never re-encoded (no generation loss) — its
  stored bytes are copied verbatim on compact/save-as. Switching quality
  re-encodes that layer's tiles on next save. Masks always lossless.
- Save appends only new tiles + preview + manifest; unedited tile records
  are never rewritten. `compact` rewrites with referenced tiles only,
  re-encoding lossless tiles stronger and keeping the smaller result.
  Crash mid-append: last good manifest wins. Old v1 files load unchanged;
  pre-codec builds cannot read codec 2/3 tiles.
- Load scans record headers, seeks past tile payloads, decodes tiles lazily.
  `extract-preview` reads only the preview record.
- Brush edits use temp tile ids in memory; hashed once, at save.

## Manifest
JSON: `{format, version, name, w, h, root, generation, tile_size, storage, symbols[]}`

Symbol: `{id, name, w, h, nodes[], variant_groups[], clips[]}`.
Root symbol = canvas.

Node: `{id, name, type, visible, opacity, blend, export, tags, x, y,
scale, rotation, flip, frame, variant_group, variant_option, filters[]}`
plus per type:

- `raster`: `tiles{"tx,ty": hash}`, `content[w,h]`, optional
  `source/source_hash/linked`, `mask_tiles/mask_enabled/mask_invert`,
  `storage` (absent = inherit document default)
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

## Export
- Flatten: PNG/WebP.
- Separate: trimmed PNG per unit + `manifest.json` (trim, origin offset,
  markers in unit coords, variant groups, clips, stamps). Separate node =
  whole subtree one unit; flatten merges into the parent unit; inherit
  group recurses so separate children still split out; omit/data no image.
  A variant-assigned unit renders with its own option selected.

## Workspace (not in the file)
Per-tab zoom/pan/tool/brush/colour/markers/variant/clip/folds/selection
persist in QSettings keyed by file path + symbol id (`workspace` CLI
get/set). Open tabs restore on launch. Workspace changes never dirty or
rewrite the `.ppaint`; unsaved docs keep workspace in-tab only.
- Stamps: JSON placements (symbol, cell, x/y, flip, rotation, variant).
