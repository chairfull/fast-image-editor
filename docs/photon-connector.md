# Photon ↔ photon-paint

Paint side implemented; Photon side next round. Photon shells out; no IPC, no daemon.

## Preview (hover)
`photon-paint extract-preview DOC.ppaint OUT.png`
Reads embedded preview only — no layer decode, no GUI, no display needed.
Photon: cache result in `.photon.pack` keyed by path+mtime+size; regenerate on change.
Preview may be smaller than canvas; scale to hover box, never upscale past native.

## Open
`photon-paint DOC.ppaint [DOC2.ppaint ...]` — GUI open, one tab per doc.
`--symbol NAME` also opens that symbol in its own tab. Detach; do not wait.
No args: previous session's tabs restore.
Double-click via mime `application/x-photon-paint` (`packaging/photon-paint.xml`, `*.ppaint`, magic `PPAINT1`@0) + `packaging/photon-paint.desktop`.

## Kitbash selection
`photon-paint --kitbash IMG...` — new doc tab, each selected image one layer, GUI.
Dropping images on the canvas kitbashes into the current tab (into the
selected group if one is selected); dropping on the tab bar opens a new
kitbash tab; dropping `.ppaint` files opens tabs.
Order = argument order, first at bottom. Detach; do not wait.

## Add as layer
`photon-paint --add-layer DOC.ppaint IMG` — appends IMG as top layer to DOC, GUI.
Photon passes its open/last-used `.ppaint`; if none, fall back to `--kitbash IMG`.
Detach; do not wait.

## Inspect (metadata without opening)
`photon-paint inspect DOC.ppaint` — JSON on stdout, no display needed.
Fields Photon may use: `width`, `height`, `layer_count`, `preview_width`, `preview_height`.
Ignore unknown fields; they may grow.

## Future (not implemented)
Send region/clip as layer: Photon crops (image or video frame) → temp PNG → `--add-layer`.
No paint-side change needed; marked future only because Photon has no crop-to-layer UI yet.

## Exit codes
`0` ok · `1` usage/bad args · `2` input missing/unreadable/not a `.ppaint` · `3` write/export failed.
Nonzero ⇒ no output file is valid; Photon shows no preview rather than a stale one.
Stderr is human text only; parse stdout JSON (`inspect`) or nothing.
