# Hi-Z occlusion culling

The instance batches of the G-buffer pass (`GbufferInstanced drawInstances`: the prop fields'
trees, bushes and rocks, the scatter, an app's buildings and props) are culled on the GPU against
the last frame's depth, after the CPU's view culling (`lib/ViewCull.rae`). Since 0.4.322.

## How a frame goes

1. **The draws.** A batch is uploaded into the G-buffer's draws buffer as before (its kept
   records at the cursor), then as many slots again are kept after it for its survivors
   (`GbufferHiZ drawRecordsHiZ`). It is drawn with one `drawIndexedIndirect` whose five words
   (index count, instance count, first index, base vertex, first instance = the survivors'
   first slot) are its own in the culling's arguments buffer; the instance count starts at 0.
   WebGPU on the web has no multi-draw-indirect, so it is one indirect draw a batch.
2. **The cull.** At the pass's end (`Gbuffer end`), before the pass's own submission,
   `HiZCull hiZDispatch` uploads the frame's batches (records' slot, count, survivors' slot,
   mesh sphere) and submits one compute dispatch (`lib/hiz_cull.wgsl`, 64 instances a
   workgroup across, a batch a row down). Each instance's mesh sphere, through its model and a
   little larger, is projected with the view-projection the last frame drew with; the level of
   the last frame's pyramid where its screen rectangle is at most one texel wide gives four
   texels whose least depth is the farthest thing drawn over it. Behind that (reverse Z: its
   nearest depth smaller) it is hidden; else it is copied into the next survivor slot and
   counted (an atomic add on its instance count). Behind the last camera, or off its screen,
   it is kept.
3. **The pyramid.** After the G-buffer the renderer builds the depth pyramid
   (`GbufferPasses buildDepthPyramid`, half size, a MIN chain: with reverse Z each texel the
   farthest depth of its area) and hands it to the culling with that frame's view-projection
   (`RendererDeferred`, `hiZNotePyramid`). The first frame, and any frame without a pyramid,
   draws the batches as before.

## What it needs and what it costs

- The device's `indirect-first-instance` (the survivors do not start at slot 0); asked for in
  `gpu/DeviceFeatures` where the adapter has it. Without it (some browsers), the batches are
  drawn as before.
- Twice the draws buffer's slots for a culled batch; one extra submission a frame; the pyramid
  built every frame (it was built only on request).

## What can pop

The test reads the last frame's depth. Something the last frame saw hidden, which this frame's
camera sees (the camera moved past the thing hiding it, or turned so fast that the hiding thing
left the view while the hidden one entered), is missing for one frame. Things the last frame did
not see at all (off its screen, behind its camera) are always kept, so turning toward new ground
does not pop; uncovering does. The spheres are tested larger (`RAE_HIZ_SLACK`, 1.1 times, and
`RAE_HIZ_MORE`, 0.25 m more) so that a thing at the edge of what hides it stays drawn.

## Switches and counts

- Off by default since 0.4.325: in a game it hid trees that were in view (their leaf cards' bounds were too small, fixed in MeshStore meshBoundsOf, and a crown's own depth hid its sphere) and saved no time one could measure. `RAE_HIZ=1` turns it on for comparing.
- `RAE_HIZ_COUNT=1`: every 120 frames the survivors are read back (blocking) for the frame log
  (`app3d/FrameLog`: `[draws] occlusion: N instances tested on the GPU; counted: M drawn of K`).
- Case 1786: a wall and a batch of boxes in front of it and behind it: all tested, the hidden
  ones not drawn, the image the same as with the culling off.
