# Gpu2d's render list: the record back end and replay

A Gpu2d canvas has two back ends behind the same API. The GPU back end draws each flush with
WebGPU. The **record** back end (`lib/Gpu2dCanvasRecord.rae`) puts the same flushes into a
**render list** (`lib/Gpu2dRenderList.rae`) instead, and touches no GPU. A **replay**
(`lib/Gpu2dCanvasReplay.rae`) draws a render list with another canvas's GPU back end, into a
rectangle of its frame. This is how a program that runs as a guest (a hosted app: SUMU's
docs/GUEST_APPS_PLAN.md §5) hands its frame to the host that shows it.

```rae
# the guest: its frame as usual, between beginRecord and endRecord
Gpu2d.beginRecord(canvas: canvas, width: 390.0, height: 844.0)
renderSystemGpu2d(world: world, uiSystems: uiSystems, res: gpuUi, canvas: canvas)
let list: RenderList = Gpu2d.endRecord(canvas: canvas)

# the host, in its own frame: "" when drawn, else why nothing of it was
let refused: String = Gpu2d.replay(canvas: hostCanvas, list: list, grants: grants, x: 0.0, y: 56.0, scale: 1.0)
```

## What a list holds

Four flat arrays, so a host can read them where a guest wrote them (in a WASM module's memory,
one block each), and a version:

| array | each record | |
|---|---|---|
| `batches` | 4 Ints: kind, first item, item count, handle | in painter order; the handle is a text batch's font atlas |
| `items` | 3 Ints: clip, image, mask | the clip is an index into `clips`; image and mask only for images |
| `floats` | the item's floats, by kind | batch after batch |
| `clips` | 14 Floats: box (x, y, w, h), radius, the node's frame (origin, size, a 2x2), full | clip 0 is the whole surface |

The kinds and their floats: boxes (24: rect, radii, fill, border, params, gradient: every box,
rounded rect, border, gradient, line, ring arc, radial gradient and curve, `lib/gpu2d_box.wgsl`),
images (44: `lib/gpu2d_image.wgsl`'s block: plain, tiled, nine-slice, masked, colored), text (20 a
glyph, `lib/gpu2d_text.wgsl`, one batch per font atlas), a backdrop (7: the box, its radius, the
blur's reach, alpha) and a backdrop layer (no items: a later backdrop sees what was drawn before
it).

The floats are the canvas's own instance data, so recording copies what a GPU flush would
upload, and a replay at scale 1 uploads the same floats. The guest's layers (opacity, offset),
stage, rotation, saturation and image color are applied as it queues, as on the GPU back end, so
a list needs no layer commands. Pipelines are the host's own, named by the kind; images and font
atlases are handles the host gave. No pixels and no shaders are in a list.

## Recording

`canvasRecordBegin(canvas, width, height)` (`Gpu2d.beginRecord`) works on any canvas: a guest's,
which has no GPU frame and only records, or a host's in the middle of its own frame (what it
queued so far is drawn first; its clip, stage, layers, rotation, image color and mask are put
back at `canvasRecordEnd`). The guest starts with none of those. Each flush appends the batches a
GPU flush would draw (boxes, images, text font by font); `canvasRecordEnd` flushes the rest and
copies the guest's clips into the list.

Not carried by version 1: a cached drawing (`canvasCacheBegin` answers -1 while recording, so
lib/ui draws such a subtree as it is, and an isolated layer fades draw by draw) and a flow-frame
image (left out and counted in the list's `dropped`, logged at the end).

## Checking

`renderListCheck(list, grants, limits)` is pure and runs before anything is drawn. It refuses,
with a reason, a list of another version, a surface that is not a positive size, arrays that are
not whole records, more batches, items, floats or clips than `RenderListLimits` allows (20,000,
200,000, 8,000,000 and 20,000 by default), a kind version 1 does not have, a batch that does not
cover the next items or runs past the floats, floats or items left over, any float that is not a
number within the limits' magnitude (10,000,000; NaN and infinities included), a clip index
outside the list's clips, and an image, mask or font atlas not in `grants`. Replay then checks
that every granted image is still loaded on the host's canvas. A list refused is drawn not at all.

## Replay

`canvasReplayRenderList(canvas, list, grants, x, y, scale)` (`Gpu2d.replay`) places the list's
surface at (x, y) in the host's design units, `scale` host units to one of the list's, under the
host's stage and layer opacity, cut to that rectangle and to the host's current clip. Its clips
are added to the host's clip table, placed and cut; its items are queued on the host's canvas as
if the host had drawn them (boxes into the box batch, images into the image queue with their clip
written again from the host's table, glyphs into their atlas's batch), each kept in painter order
by `canvasKeepOrder`, so they share the host's flushes. A backdrop is the host's own
`canvasBackdropBlur` over what the host drew so far.

Placing (pure, in Gpu2dRenderList): a point goes to offset + scale × point, a length (a size, a
radius, a border or stroke width, a glyph's distance range, a curve's points, a nine-slice's
drawn borders, a mask's rect) to scale × length; fractions (a radial gradient's center and
reach, uvs, a nine-slice's source borders) stay; premultiplied colors take the host layer's
opacity in all four channels, straight ones in their alpha. A plain clip stays plain (its box,
frame and radius scaled); a turned or scaled one keeps its frame's size and radius in its node's
units and divides its 2x2 by the scale. A replay under a host rotation is not turned.

## How it is checked

- Case 1759 (no GPU): the check's every refusal with its reason, and the placing arithmetic for
  a box (and a radial gradient and a curve), an image, a glyph, the whole-surface clip, a plain
  clip cut by the rectangle and a turned clip.
- `checks/gpu2dRecordReplay` (a GPU): two lib/ui scenes, `plain` (rounded rects, a border, text)
  and `rich` (stripes under a backdrop blur with text on it, an image, a nine-slice, a rounded clip
  with a box and text running past it), each drawn natively, recorded on the same canvas and
  replayed beside it, and drawn natively in a stage of 0.5 above the list replayed at 0.5. Read
  back from the frame: at scale 1 the replay is the native drawing but for float rounding (at
  most 1 of 255 in a channel on at most 0.1% of the pixels; measured: the rich scene exact, the
  plain one 101 of 460,800 pixels by 1), at 0.5 within 0.5% of the pixels and a mean of 0.05 a
  channel (the backdrop's blur reaches past its region; measured 118 pixels, 0.014). A list whose
  images the host did not grant is refused and queues nothing.
