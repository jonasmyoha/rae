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

ETC2 (every Vulkan and GLES3 Android, also where ASTC is missing) is not done yet (QUEUE.md).

## Build time: tools/compress-textures.sh

`sh tools/compress-textures.sh <folder or PNG>... [--block 6x6] [--quality -medium]` writes `art.astc`
beside each `art.png` (ARM's astcenc, linear LDR: the texture reads as the PNG's RGBA8Unorm does), and
keeps an `.astc` newer than its PNG. astcenc is `$ASTCENC`, `astcenc` on the PATH, or ARM's release zip
unpacked into `astcenc/` beside the Rae checkout. `.astc` files are in Git LFS. The app never encodes.

## Run time

`canvasLoadImage` / `Gpu2d.loadImageKey` (and so a scene's textures) loads `art.astc` instead of
`art.png` when it is there, the device was created with `texture-compression-astc` (gpu/DeviceFeatures
asks for it where the adapter has it; `RAE_COMPRESSED_TEXTURES=0` does not) and the image size cap
would not make the image smaller (a capped image is made small from its PNG). `compressed: false`
loads the PNG. A compressed texture is whole blocks (a 202 px wide image has a 204 px texture at 6x6),
so each image keeps its texture's size and the draws (the image shader and the flow-frame shader,
uImg[11]) sample its top-left corner only, between its edge texels' centers.

Each image knows the bytes it takes on the GPU (`Gpu2dImage.gpuBytes`): `canvasImagesGpuBytes(canvas:)`
totals them, `canvasImageKeyGpuBytes(canvas:, key:)` gives one.

checks/gpu2dCompressedImage: a 202 x 150 image as the PNG and as ASTC 6x6 on this Mac: a mean error
of 0.64 a channel (no value off by more than 32, the largest 7 where a block straddles a hard edge),
13,600 bytes on the GPU for 121,200. A shader that stretches the image over its whole-block texture
(204 wide) gives 3.2 and 1.7% of the values off by more than 32, so the check fails it.
