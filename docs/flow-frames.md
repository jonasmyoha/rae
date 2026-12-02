# Flow frames: a frame animation blended along precomputed flow

A frame sequence authored at a low rate (8 fps) shown smoothly at the screen's rate (60, 120), from
the same frames: between frame A (i) and frame B (i + 1) at the fraction t, the draw samples A where
its content comes from (moved forward by t along the flow from A to B), B where its content comes
from (moved back by 1 - t along the flow from B to A), and mixes them by t and the pair's mask.
The flow is precomputed offline (RIFE's flow and mask, a tool of the game's), never in the app.

## The files

- **Frames:** ordinary images (PNG, RGBA), one per frame, all of one size.
- **Flows:** for each pair of neighbouring frames, two: A to B (forward) and B to A (backward). A 16-bit
  PNG (RGB or RGBA) of any size, usually a quarter of the frame's: red = 32768 + 64 dx, green = 32768 +
  64 dy, where (dx, dy) is the displacement of the content at that place **in frame pixels** (not the
  flow image's). So +-512 px in steps of 1/64 px; blue and alpha are not read. The flow at a pixel says
  where that pixel's content goes to in the other frame.
- **Mask (optional):** an ordinary image whose red is RIFE's merge weight m of A's warp (0 to 1). With
  none, m = 0.5: a plain mix by t.

## The draw (lib/gpu2d_flow.wgsl)

For a pixel at uv (0..1 of the frame): A at uv - t * forward(uv) / size, B at uv - (1 - t) *
backward(uv) / size, both premultiplied before they are mixed (no dark rims), A's weight
(1 - t) m / ((1 - t) m + t (1 - m)): the frames themselves at t = 0 and t = 1. A **crossfade** pair
mixes A and B by t with no warp (where the flow fails and the move is small); a **hold** pair shows A
(a pause). A pair whose flows are not loaded is crossfaded. Five texture samples a pixel (two flows,
two frames, the mask).

## The API

- `Gpu2dCanvasImage.canvasLoadFlowKey(canvas:, key:, path:)`: a flow PNG as an `rg16float` texture.
  `canvasRegisterFlow(canvas:, key:, displacements:, width:, height:)`: the same from numbers (dx, dy
  per pixel, row by row).
- `canvasDrawFlowFrame(canvas:, frameKey:, nextKey:, forwardFlowKey:, backwardFlowKey:, maskKey:,
  x:, y:, w:, h:, blend:, mode:, tint:)`: one draw, `mode` `flowPairWarp` (default),
  `flowPairCrossfade` or `flowPairHold`.
- The UI component **`FlowFrames`** (docs/ui-scene-format.md section 65): `frameKeys`,
  `forwardFlowKeys`, `backwardFlowKeys`, `maskKeys` (pair i is frame i to i + 1; looping, the last pair
  is the last frame back to the first), `crossfadePairs`, `holdPairs`, `position` (a frame index with a
  fraction, set by the app: a ping-pong, a rewind, a pause) or `fps` (moved on the ambient effects'
  clock), `loopForever`. A scene's mount loads the frames and masks as images and the flows as flows.

checks/gpu2dFlowFrames draws a square moving 40 px a frame: blend 0 and 1 are the frames exactly, 0.5
puts it at +20 px (from numbers and from 16-bit PNGs), a crossfade pair mixes. Case 1740 covers the
component.
