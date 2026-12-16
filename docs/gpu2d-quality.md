# The 2D canvas's quality levers

A game with graphics tiers (high, medium, low) scales textures, the display and effects to the
phone, so a low-end phone holds its frame rate and does not run out of memory while a top phone
gets everything. The 2D canvas (lib/Gpu2d, lib/Gpu2dCanvas) gives the app two levers, set once at
boot from its saved quality setting. MSAA is not a lever of the 2D canvas: it has none (see the
end).

## The image size cap

```rae
Gpu2d.setImageSizeCap(canvas: canvas, threshold: 1536, target: 1024)
```

An image file whose longer side is at least `threshold` pixels is decoded, made small so that side
is `target` pixels (the aspect kept), and uploaded at that size. It holds for every image the canvas
loads from a file: those a scene mount loads (lib/ImageRegistry) and `Gpu2d.loadImageKey` alike.
`threshold` 0 turns it off. Set it on the canvas before the first load: an image loaded already
keeps its size. A draw is not changed: a sprite is as large as its node, so a capped image is drawn
at the same size, from fewer pixels. `Gpu2d.imageKeyWidth` / `imageKeyHeight` give the size it was
uploaded at.

- **Memory:** the biggest lever. An RGBA8 texture is 4 bytes a pixel: a 2048 x 2048 image is 16 MiB
  on the GPU, a 1024 x 1024 one 4 MiB, a quarter. A scene of ten such images goes from 160 MiB to
  40 MiB.
- **Load time:** the image is made small on the CPU after it is decoded, each new pixel the mean of
  the 2 x 2 (in general the box) it covers, weighed by alpha (lib/ImageScale, the same code as the
  thumbnails). A 2048 x 2048 image takes about 10 ms more on an Apple M-class Mac; a phone takes
  longer. It is paid once, at load.
- **Look:** fine detail under the target's resolution is lost; an image drawn larger than half its
  file size on a 3x phone shows it.

The cap is in `canvasLoadImage` (lib/Gpu2dCanvasImage/Load.rae); a picture registered from bytes or
pixels made in the program (`registerImageBytes`, `registerImageRgba`) is not capped: the program
chose its size. Case 1711 checks the rule and the resize without a GPU; checks/gpu2dQuality loads a
2048 x 1024 PNG under a 1024 cap and gets a 1024 x 512 texture, drawn at the size the draw asks for.

## The render scale cap

```rae
Gpu2d.setRenderScaleCap(cap: 1.5)     # before initWindow
Gpu2d.initWindow(width: 393, height: 852, title: "Game")
```

The window is drawn at most `cap` pixels a point and shown scaled up by the system (the CAMetalLayer
stretches the smaller drawable over the window). `Gpu2d.dpr()` is the capped ratio, so the canvas
draws its design units at it. `0` is the display's own ratio. Set before the window it is the size
the surface is first made; set later (from a settings menu), the surface is made again at once and
`Gpu2d.windowResized()` says so, as after a resize.

- **Fill rate:** the pixels drawn are the scale squared: a 3x phone capped at 2 draws 44% of its
  pixels, at 1.5 a quarter; a 2x display capped at 1.5 draws 56%, at 1 a quarter. Every pass of the
  frame shrinks with it (the boxes, the images, the text, a backdrop blur).
- **Look:** text and edges are softer, as the frame is scaled up; at 2 on a 3x phone it is hard to
  see, at 1 it is plain.
- **Platforms:** the Mac and iOS (Metal), the desktop, and Android. On Android the window's units
  are pixels and its ratio is the display density: the surface is the pixel size times cap / density,
  the native window's buffers are set to that size (ANativeWindow_setBuffersGeometry, so the
  compositor scales the frame up to the screen), and dpr() is the cap. The window's size and the
  pointer are in those surface pixels, so they keep the same points (on a 1080 x 2400 phone at
  2.625: 1080 x 2400 at dpr 2.625 uncapped, 411 x 914 at dpr 1 under a cap of 1).

checks/gpu2dQuality makes the window under a cap of 1 and reads a ratio of 1, then lifts the cap and
reads the display's (2 on a Retina Mac), with the window resized. A frame under the cap is drawn at
the window's size in points (400 x 300 for a 400 x 300 window on a 2x display, 800 x 600 without
it; read with `RAE_GPU2D_SCREENSHOT`).

## The frame rate

```rae
if Gpu2d.maxDisplayFrameRate() > 60 and settings.highFrameRate {
  Gpu2d.setMaxFrameRate(fps: 0)       # the screen's fastest
} else {
  Gpu2d.setMaxFrameRate(fps: 60)
}
```

`setMaxFrameRate(fps:)` caps the frames a second; `0` is the screen's fastest.
The settings panel offers the player the cap (app3d/SettingsRendering: "Frame rate" 30, 60 or
Max, kept with the other settings; `RAE_FRAME_RATE=30|60|0` starts on one; by default 60 on a
phone, the screen's most on a desktop): an app gives `settingsFrameRateCap(settingsState:,
below:)` to `setMaxFrameRate`, `below` a lower cap of its own where it wants one, such as a
menu over a still world.
`maxDisplayFrameRate()` is that fastest: 120 on a ProMotion iPhone or iPad, the display's refresh
rate on a desktop, 60 where it is not known. Either may be called at any time, before or after the
window; a change holds from the next frame.

- **iOS:** the display link's rate range is set again at once (`setPreferredFrameRateRange:`) and kept
  when the link is made again around a surface configure. A slow app keeps the link (giving it up
  for the layer's own drawables showed every other frame black on iOS 27.2.1;
  `RAE_METAL_DISPLAY_LINK=giveup` still does, for comparisons). Without the link
  (`RAE_METAL_DISPLAY_LINK=0`, or iOS before 17) the frame pacer holds the cap. iOS presents above 60 only for an app built with `RAE_IOS_HIGH_REFRESH=1`
  (tools/ios/README.md), which should cap itself to 60 unless the player asked for more.
- **Desktop and Android:** a cap below the display's rate is held by the frame pacer
  (lib/gpu/FramePacer.rae), which waits out the rest of each frame (`Time.waitUntil`) on a fixed
  schedule: each deadline is one period after the last, so the wait's own lateness does not drift
  against the screen's refresh. A cap at or above the display's rate changes nothing, as presenting
  already waits for the screen. The display is the window's: a window moved from a 60 Hz monitor
  to a 120 Hz one is held to a cap of 60 from then on. `RAE_FRAME_TIMING` reports that wait as
  `cap wait`, apart from `gpu wait`, and a frame is "slow" only by its time without it.
- **Android** also asks the display for the rate (RaeActivity.preferFrameRate, from
  `setMaxFrameRate`): among the display modes of the screen's size, the fastest for 0, else the
  slowest at or above the cap, set as the window's `preferredDisplayModeId` and, from Android 11, as
  the surface's frame rate (`Surface.setFrameRate`, set again when the surface is made again). A cap
  below that mode's rate is still held by the frame pacer. `maxDisplayFrameRate` is the fastest
  mode of the screen's size (asked once), not the current one, so a 120 Hz phone that shows 60 until
  asked says 120. An app that never calls `setMaxFrameRate` gets the window's default mode, often
  60. On the emulator (one 60 Hz mode, Android 15) the request reaches the display as an app vote
  (`dumpsys display`: `PRIORITY_APP_REQUEST_BASE_MODE_REFRESH_RATE`); the switch between modes
  needs a phone with several.
- **The browser** runs at the page's frame callback; the cap is not held there.

checks/gpu2dFrameRate switches the cap 60, none, 30 three times and counts each phase's second
second. On an iPhone 15 Pro built with `RAE_IOS_HIGH_REFRESH=1` (2026-12-01): 56-60, 120, 30-39,
60, 120, ... — 60 and 120 follow within a second; iOS brings the link down to 30 over a few
seconds. On a 60 Hz Mac display: 60, 60, 30. On a MacBook Pro's 120 Hz built-in display (the
window moved there; 2026-12-01, 0.4.207): 60, 87-120, 30, 60, 110-120, 30 ...; the frames under a cap
of 60 take 16-18 ms and under 30 33-34 ms (RAE_FRAME_TIMING=all, none more than 4 ms off). With no
cap the rate is 96-120 there whether or not a cap was ever set: macOS presents a window at up to 120,
not always at 120.
- **No cap on a fast desktop screen:** each frame waits for the system's next drawable, and macOS's
  compositor can hand them out slower than the screen's rate while other windows animate on the
  same screen. Measured on a 120 Hz MacBook screen (2026-12-10): 72-118 frames a second from run to
  run, 96-97% of each frame in the drawable acquire and under 1 ms of Rae's own work.
  checks/gpu2dFrameRate therefore asks that no cap be clearly above the cap of 60 (over 66), and
  under 80 on a faster screen only when most of the frame waited for a drawable; it logs that
  share for each uncapped phase.


## MSAA

The 2D canvas does not use MSAA: its pipelines draw one sample a pixel (`sampleCount: 1`), and a
rounded box, a border, an image's corner and a glyph are antialiased in their shaders (by their
distance to the edge). There is nothing to turn off on a low tier and nothing it costs on a high
one. A 3D renderer over the canvas (lib/gpu) has its own sample count.

## A nine-slice is one quad

`canvasDrawImageKeyNineSlice` (lib/Gpu2dCanvasImage/Draw.rae) used to queue nine image quads, one
per slice. The image shader smooths each quad's own box edges: at an edge the coverage is about
0.5, rising over a pixel. So where two slices met, both were partly covered. Together that is
about 0.75, and what was under the image showed through as a thin line. The slices' inner edges
also fall between pixels. Game proto4's tab pills, the deck's suit tabs, a progress bar's fill
and the match banner all showed it, on the Mac and on an iPhone.

Since 0.4.188 a nine-slice is one quad. Its uniforms carry the borders as drawn (`uImg[9]`: left,
top, right and bottom, in the quad's own units) and in the image (`uImg[10]`, as fractions of
it). The fragment shader maps its position to the texture through them (`gpu2d_image.wgsl`
`sliceAxis`): the borders keep their size and the middle stretches. Only the quad's outer edges
are smoothed, as before, and there is no inner edge to seam. Any other image has all eight values
0, which maps as before.

`checks/gpu2dNineSlice` draws a white nine-slice over red at fractional positions, sizes and border
scales. One pose has a box smaller than its borders, another a stage scaled by 0.83. Every pixel
more than 1.5 pixels inside must be white. With nine quads the slice boundaries read green 142 to
153 of 255; with one quad 255.

## Additive and glow

For light: neon lines, sparks, explosion flashes, glowing particles (example 157, `checks/gpu2dGlow`).

**Additive.** `Gpu2d.setBlendAdditive(canvas:, on:)` (`canvasSetAdditive`) draws the next shapes and
images (rects, rounded rects, lines, curves, triangles, radial gradients, images, sprites) additively
until it is set off or the frame ends: each one's color is added to what is under it, so light adds
up where effects overlap. The canvas draws premultiplied color with the blend
`src + dst * (1 - src.a)`; an additive draw is the same premultiplied color with alpha 0, which that
blend adds. So it needs no other pipeline and no other batch, keeps its place in the draw order,
and costs nothing. (A premultiplied color with alpha 0 has always been additive here: the switch
writes it for you, from an ordinary color.) Text is drawn as before.

**Glow.** What is drawn between `Gpu2d.beginGlow(canvas:)` and `Gpu2d.endGlow(canvas:)` is drawn
into the frame as usual and also blooms: a halo round every line, spark and flash in the block,
added over the frame, that adds up where they overlap. `Gpu2d.setGlow(canvas:, intensity:,
radius:)` sets how bright the halo is (1 as bright as what is drawn; 1.5 to 2 a strong bloom) and
how far it reaches (design units, 16 by default). Draw the glowing things in the block (usually
additively), and the rest before or after it.

How it works (`lib/Gpu2dCanvasGlow.rae`): while a block is open, the canvas notes the box and image
instances it draws. At the frame's close, a command buffer of its own draws those same instances
again into a glow layer a quarter of the frame's size (an eighth for a reach of 32 pixels or more),
from the frame's own uploads through a viewport scaled to the layer, with each quad a pixel larger
so a line thinner than the layer's pixel still covers one; then blurs it across and down
(BackdropBlur's 25-tap pass), and is submitted before the frame's. In the frame's pass, where the
first block ends, one full-screen pass (`lib/gpu2d_glow.wgsl`, one bilinear read a pixel) adds the
blurred layer times the intensity. The frame's render pass is never broken. Text and flow draws in
a block are drawn sharp but add no halo; a clip limits a glow draw in the frame, and its halo only
by the clip's rounded shape (no scissor in the layer). The halo is drawn once a frame, where the
frame's first block ends.

A frame with glow blocks allocates no more than one without (checks/gpu2dGlowAllocations: a busy
block of about 40 runs, 0 allocations a frame either way): the blur's bind groups are kept for the
layer's views, each image run's by its texture, mask and buffer, and the glow's command buffer
takes the manager's second spare set of use lists (gpu/GpuLifetime keepRecordingLists).

What it costs: a frame that opens no block pays nothing, and the layer follows the frame's render
size (the render scale cap shrinks it with the frame). `Gpu2d.setGlowEnabled(canvas:, on: false)`
is the quality lever for a low tier: a block then only draws into the frame, sharp, with no halo
and no cost. Measured with example 157 (three bolts, a few hundred sparks, a flash):

| device | plain | glow |
|---|---|---|
| Mac (Apple GPU), 860 x 1720 | 0.6 ms of GPU a frame | 1.6 ms |
| Redmi Note 9T 5G (Mali-G57 MC3), 1080 x 2340 | 60 fps | 60 fps; 2.1 to 2.4 ms more a frame when the frame is made heavier (`RAE_NEON_BOARDS=3`, `6`) |

The Mali has no GPU timestamps, so its cost is the difference in frame time at a load where both
fall below 60. A first version captured the block into a layer the frame's size and drew it back
with the image shader: it broke the frame's pass twice and ran the phone at 31 frames a second.
Measured there part by part, the full-screen draw through the general image shader (its rounding,
clip, mask and nine-slice work over 2.5 million pixels) cost more than all the rest, hence the
one-read pass. Pictures: looks-development, rendering/gpu2dGlow.html.

## A filled triangle

`Gpu2d.drawTriangle(canvas:, x0:, y0:, x1:, y1:, x2:, y2:, color:)` (`canvasDrawTriangle` in
`lib/Gpu2dCanvasTriangle.rae`) fills a triangle given by its three corners in design units, in
either winding: a compass needle, an arrow head, a play button. It is one primitive of the frame's
box draw, like a rect or a line: a quad round the triangle, where the box shader's triangle mode
(`gpu2d_box.wgsl` mode 5) measures each pixel's signed distance to it, so its edges are smoothed at
any angle and size with no MSAA. The canvas rotation, a stage and a clip apply to it as to a box;
one with no area draws nothing. `checks/gpu2dTriangle` reads back four (a thin needle, one wound
the other way, one at fractional corners, one under a stage): every pixel 1.5 pixels inside is the
color, every pixel 1.5 pixels outside is untouched, and each edge is antialiased.

## Many images

Since 0.4.257 the image pass draws consecutive images on one texture (with one mask and one clip)
as ONE instanced draw: each queued image's block (its rect, tint, uv window, clip, color change,
mask, nine-slice borders) goes into the frame's instance buffer, written once a flush, and each
instance reads its own block (gpu2d_image.wgsl `uImgs`). A different texture in between ends the
run, so the painter order is the order of the draw calls. A flow draw (FlowFrames) is still one
draw of its own.

checks/gpu2dImageBatch measures it: 100, 400 and 1000 images of 24 x 24 points a frame from 16
textures in turn, from one texture, and 1000 cells of one sheet (`Gpu2d.drawImageKeyRegion`). On an
M1 Max Mac (2026-12-12), the CPU time of queuing and flushing them:

| images a frame | before: draw calls, ms | 16 textures: draw calls, ms | one texture or one sheet: draw calls, ms |
|---|---|---|---|
| 100 | 100, 0.60 | 100, 0.15 | 1, 0.12 |
| 400 | 400, 2.20 | 400, 0.24 | 1, 0.15 |
| 1000 | 1000, 5.40 | 1000, 0.42 | 1, 0.20 |

Before, every image was its own uniform write, bind group and draw (about 5.4 us each); now every
image is about 0.2-0.4 us, and its draw call is shared with the images next to it on the same
texture. A phone is several times slower than the Mac in both (the iPhone and Android numbers are
queued).

When to use a sheet: when many images of one kind are drawn next to each other (a board of pieces,
their effects, the items of a grid), put them in one image and draw each with
`Gpu2d.drawImageKeyRegion(key:, sourceX:, sourceY:, sourceW:, sourceH:, x:, y:, w:, h:)` (the source
rect in the image's own pixels): the whole board is one draw. Leave a gutter of a few pixels
between cells (or repeat each cell's edge into it), since the sampler filters across a cell's edge
when the cell is drawn larger or smaller than its pixels. Separate images are still fine where
they are few; they cost about 0.4 us each now and a draw call each.

### Atlas pages: packed at build time, drawn by name

`tools/pack-atlas.py <folder of PNGs> <out folder> [--name atlas] [--max 2048] [--gutter 2]
[--compress astc|astc,etc2]` packs a folder of single PNGs into square power-of-two pages (as small
as holds them, more pages of --max when they do not fit one) and writes `<name>.json`: the pages and
each cell's page and pixels, named by its file name (`sub/name` in a subfolder). Each cell has a
gutter of its own edge pixels repeated, so a cell drawn smaller or larger than its pixels never
filters in its neighbor's; --compress encodes the pages with tools/compress-textures.sh. It needs
only Python's standard library.

`lib/Atlas`: `loadAtlas(canvas:, path: "<out>/atlas.json", key: "pieces")` loads the pages
(`pieces/atlas0.png`, ...; their .astc / .ktx2 where the device takes them) and the names;
`drawAtlasImage(canvas:, atlas:, name: "gem", x:, y:, w:, h:)` draws one, through
`drawImageKeyRegion`, so cells of one page drawn one after another are one draw. A scene's Sprite
draws a cell with the page's key as `textureKey` and the cell as its source rect (`sourceX`,
`sourceY`, `sourceW`, `sourceH`, in the image's pixels; `atlasPageKey` and `atlasCell` give them),
by its scale mode (fit, fill, stretch).

checks/gpu2dAtlas: 40 cells of five sizes packed into one 256-pixel page and drawn by name at 0.25,
0.5, 1 and 2 design units a pixel (160 draws: 1 draw call), and a Sprite's cell: every cell's center
and the pixels just inside its edges are its own color (800 points read). Packed with no gutter, 134
of them show a neighbor's color. A compressed page (ASTC, ETC2) is lossy in blocks of 4 to 8 pixels,
and a block can hold two cells' pixels; a wider gutter (`--gutter 4` or more) keeps a cell's edge
pixels apart from its neighbor's.

## The canvas's GPU objects

The 2D canvas keeps a pool of GPU objects per slot from frame to frame: a uniform buffer and a bind
group per image draw, a uniform per clip run, an instance buffer per flush. A pool grows to the
busiest frame. Its manager's tables hold 16,384 of each kind, live and retired-but-pinned together,
and a full table makes every new one fail, so what needs it is not drawn.

That is how game proto4's menu stopped drawing card art and list rows on an iPhone (2026-11-30,
Rae 0.4.201): 0.26 s after it came back from 18 minutes in the background, the buffers table was
full, and two minutes later the bind groups table. One frame with 20,000 images does the same on
any platform (`checks/gpu2dRenderScaleCap`); an effect whose particles kept being made while the
app did not draw is such a frame. The render scale cap's changes, the surface made again and the
trips to the background leaked nothing, measured on an iPhone 15 Pro, in the iOS Simulator and on
the Mac.

Since 0.4.202:

- **A frame draws at most `canvasImageDrawLimit` (4,096) images**, a quarter of the tables; the rest
  of such a frame's images are not drawn, and the log says so once (`[gpu2d] a frame drew more than
  4096 images`).
- **The pools are trimmed:** every `canvasPoolTrimFrames` (120) frames, the slots above what the
  busiest of those frames used are let go (Gpu2dCanvasFrame `canvasTrimPools`), so a burst gives
  its buffers and bind groups back.
- **The `[beat]` line counts them:** `heartbeatUpdate(..., resources: canvas.gpuResources)` adds
  `gpu buffers 73 +0, bind groups 49 +0, textures 180 +0 of 16384` (each table's live objects and,
  after the +, those retired but still held by a submission), so a phone's log shows a leak as it
  grows.

`checks/gpu2dRenderScaleCap` changes the render scale cap 300 times (each change making the surface
again) with the counts unchanged, and draws one frame of 20,000 images: at most the limit's slots,
and the counts back once the pools are trimmed.

