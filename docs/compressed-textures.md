# GPU-compressed textures

An image's texture is RGBA8 by default, 4 bytes a pixel on the GPU. A frame sequence (a boss's 13-43
frames of 350-512 x 512-600 px) is 11-43 MB that way. Compressed in blocks the GPU decodes as it
samples, the same image takes a fraction:

| format | bytes a pixel | where |
|---|---|---|
| RGBA8 (the PNG) | 4 | everywhere |
| ASTC 4x4 | 1 | Apple A8 and later, Apple Silicon Macs, most Android Vulkan GPUs (Mali, Adreno 4xx on) |
| ASTC 6x6 (the default) | 0.44 | the same |
| ASTC 8x8 | 0.25 | the same |
| ETC2 RGBA8 (EAC alpha) | 1 | every GLES3 / Vulkan Android GPU, also the older ones without ASTC (Mali-T6xx, Adreno 3xx); Apple Silicon Macs and iPhones |

ASTC is the first choice; ETC2 is for the Android GPUs without it. It costs the build a second file
per image (about the PNG's size), so a project asks for it with `--formats astc,etc2`.

## Build time: tools/compress-textures.sh

`sh tools/compress-textures.sh <folder or PNG>... [--formats astc] [--block 6x6] [--quality -medium]
[--effort 70]` writes `art.astc` beside each `art.png` (ARM's astcenc, linear LDR: the texture reads as
the PNG's RGBA8Unorm does) and, with `--formats astc,etc2` (or `etc2`), `art.ktx2`: ETC2 RGBA8 in a
KTX2 file (the image's real size, whole 4x4 blocks, one level). A file newer than its PNG is kept.
`.astc` and `.ktx2` files are in Git LFS. The app never encodes.

- astcenc is `$ASTCENC`, `astcenc` on the PATH, or ARM's release zip unpacked into `astcenc/` beside
  the Rae checkout.
- The ETC2 encoder is Google's etc2comp (Apache 2.0): `$ETCTOOL`, `EtcTool` on the PATH, or
  `etc2comp/bin/EtcTool` beside the checkout. It has no release binaries; build it from
  github.com/google/etc2comp without CMake: `clang++ -std=c++14 -O2 -w -IEtcLib/Etc -IEtcLib/EtcCodec
  -IEtcTool -Ithird_party/lodepng EtcLib/Etc/*.cpp EtcLib/EtcCodec/*.cpp EtcTool/*.cpp
  third_party/lodepng/*.cpp -o bin/EtcTool`, after changing `new char[c]` to `new char[c + 1]` in
  `EtcTool/EtcTool.cpp` (it writes the output folder's terminating zero one byte past the end, which
  aborts on a long output path). It runs with the `rgba` error metric (color weighted by alpha) and
  `--effort` 70: about 2 s for a 416 x 600 frame, 6x faster at 40 with slightly worse hard edges.
  etc2comp writes KTX1; `tools/ktx1ToKtx2.py` rewraps the blocks as KTX2.
- etcpak, the fast ETC2 encoder, was tried and left out: on the check's image it put 296 values off
  by more than 32 (up to 202, a blue of 40 decoded as 242 where a block straddles the disc's hard
  edge), where etc2comp has none (largest 9).

## Run time

`canvasLoadImage` / `Gpu2d.loadImageKey` (and so a scene's textures) loads, in this order:

1. `art.astc` when it is there and the device was created with `texture-compression-astc`;
2. else `art.ktx2` when it is there and the device has `texture-compression-etc2`;
3. else `art.png`.

gpu/DeviceFeatures asks for both features where the adapter has them. `RAE_COMPRESSED_TEXTURES=0`
asks for neither, `=astc` or `=etc2` for that one only (`=etc2` is how a Mac, which has both, runs
the ETC2 path). A compressed file is not used when the image size cap would make the image smaller
(a capped image is made small from its PNG). `compressed: false` loads the PNG. A compressed
texture is whole blocks (a 202 px wide image has a 204 px texture at 6x6 and at 4x4),
so each image keeps its texture's size and the draws (the image shader and the flow-frame shader,
uImg[11]) sample its top-left corner only, between its edge texels' centers.

Each image knows the bytes it takes on the GPU (`Gpu2dImage.gpuBytes`): `canvasImagesGpuBytes(canvas:)`
totals them, `canvasImageKeyGpuBytes(canvas:, key:)` gives one.

checks/gpu2dCompressedImage: a 202 x 150 image as the PNG and as ASTC 6x6 on this Mac: a mean error
of 0.64 a channel (no value off by more than 32, the largest 7 where a block straddles a hard edge),
13,600 bytes on the GPU for 121,200; as ETC2 (loaded too where the device takes both, as this Mac
does): a mean error of 0.53 (the largest 9), 31,008 bytes in a 204 x 152 texture.
`RAE_COMPRESSED_TEXTURES=etc2` runs it as a device with ETC2 only (the canvas picks the `.ktx2`). A shader that stretches the image over its whole-block texture
(204 wide) gives 3.2 and 1.7% of the values off by more than 32, so the check fails it.

## Memory on a phone (iPhone 15 Pro, 2026-12-03)

checks/gpu2dCompressedMemory loads 40 frames of 416 x 600 (a boss frame's size) and logs the
process footprint (phys_footprint, which counts the GPU's memory on Apple) before the load, after
the first frame and after all 40. On the iPhone 15 Pro (`sh tools/ios/run-ios.sh
checks/gpu2dCompressedMemory`, then launched with `devicectl device process launch
--environment-variables`):

| loaded as | the 39 frames after the first | per frame | its texture |
|---|---|---|---|
| ASTC 6x6 (the `.astc`) | +8.2 MB | 214 KB | 109 KB |
| RGBA8 (the PNG, `RAE_COMPRESSED_TEXTURES=0`) | +44.5 MB | 1,167 KB | 975 KB |

So a frame costs 5.5 times less as ASTC (the textures alone: 9 times). About 100-190 KB a frame
is not the texture in either case. The first image seemed to cost about 89 MB once, the same either
way; that is the cost of drawing at all, not of the image (below). The
screenshot (`RAE_GPU2D_SCREENSHOT=grid.png RAE_HEADLESS_FRAMES=100000`, written to the app's
Documents) shows the 40 ASTC frames drawn right. The Mac's footprint tells less: there the same
load costs 399 KB a compressed frame.

## The first frame (iPhone 15 Pro, 2026-12-03)

The check's `step:` lines follow the footprint through the first frames. An app's first frames cost
about 117 MB however little they draw, and nearly all of it is the system's:

| step | footprint | what it is |
|---|---|---|
| the window and the device made | 6 MB | |
| the first GPU submission | +41 MB | the Metal driver's (an empty submission before any present does it too; not Metal resources: `MTLDevice.currentAllocatedSize` stays at 1 MB) |
| the first frame (an empty one) | +16 MB | the first drawable (12.5 MB: 1179 x 2556 x 4) |
| 0.5 s later, nothing running | +36 MB | the system's after the first present (not Metal resources either) |
| the second frame | +12 MB | the second drawable |
| the third frame | +12 MB | the third drawable, which the 120 Hz display link holds (`RAE_METAL_DISPLAY_LINK=0`: not made) |
| the first image (pipeline, texture, draw) | +2 MB | Rae's |

Tried and changing nothing: the surface without `CopyDst` (so `framebufferOnly`), an opaque
layer, no display link (only the third drawable). The 41 + 36 MB is what any Metal app on this phone
pays; the drawables are the screen's size.

The canvas no longer makes its offscreen target (a whole screen, 12.5 MB here) for a frame drawn
straight into the drawable (since 0.4.225): `canvasSyncFrameSize` takes the frame's size from the
surface, and the texture is made the first time a frame cannot go direct (a screenshot, a backdrop
blur or a region read without a bindable drawable, a frame that loads its target, a resize, the 3D
renderer's own passes). On the iPhone the unused texture's pages were never committed, so the
footprint is the same (Metal's allocated size is 12.5 MB lower); on Vulkan (Android) a texture's
memory is committed when it is made, so there it saves a screen.

