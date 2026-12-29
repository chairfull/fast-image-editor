# .ppaint format v1

Append-only record pack. Manifest last; torn tail ignored on load.

```
magic   "PPAINT1\n"
record  type[4]  u32le len  payload  u32le crc32(payload)
  TILE  hash[64 ascii] u16le w u16le h filter[1] zstd(filtered RGBA8888)
        filter 1 = PNG Sub (byte - byte 4 left), applied before zstd
  PREV  codec[1] ('W' webp | 'P' png) preview image, max 512px
  MANI  JSON manifest (below)
```

- Tiles 256×256, sparse (transparent tiles absent), content-addressed
  (SHA-256 of `WxH:` + raw bytes), deduplicated across layers/symbols.
- Save appends only new tiles + preview + manifest. `compact` rewrites
  with referenced tiles only. Crash mid-append: last good manifest wins.
- Load scans record headers, seeks past tile payloads, decodes tiles lazily.
  `extract-preview` reads only the preview record.
- Brush edits use temp tile ids in memory; hashed once, at save.

## Manifest
JSON: `{format, version, name, w, h, root, generation, tile_size, symbols[]}`

Symbol: `{id, name, w, h, nodes[], variant_groups[], clips[]}`.
Root symbol = canvas.

Node: `{id, name, type, visible, opacity, blend, export, tags, x, y,
scale, rotation, flip, frame, variant_group, variant_option, filters[]}`
plus per type:

- `raster`: `tiles{"tx,ty": hash}`, `content[w,h]`, optional
  `source/source_hash/linked`, `mask_tiles/mask_enabled/mask_invert`
- `group`: `children[]`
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
  markers in unit coords, variant groups, clips, stamps). Flatten/inherit
  nodes merge into one parent unit; separate nodes are own units;
  omit/data produce no image.
- Stamps: JSON placements (symbol, cell, x/y, flip, rotation, variant).
