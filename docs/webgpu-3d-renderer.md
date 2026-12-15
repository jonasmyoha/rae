# Rae WebGPU 3D Renderer — Design (future / high-level)

**Status:** Active implementation, with compute raymarch seeds in
`examples/130_gpu3d_raymarch` and `examples/131_gpu3d_procedural`, and the
raster foundation in `examples/132_gpu3d_pbr`. This document describes the
long-term raster path; the concrete Assembly demo progression is in
`docs/assembly-2026-demo-plan.md`.
Sequenced **after** the 2D/UI renderer Tier 0–1.
**Target:** Compiled (C backend) + Web, via WebGPU-everywhere (WGSL single
source). Live VM is frozen and a non-goal (`docs/live-vm-status.md`).

### Browser build

The browser path is a first-class Compiled deployment target:

```sh
compiler/bin/rae build --target wasm --profile release \
  --project examples/132_gpu3d_pbr \
  --out examples/132_gpu3d_pbr/build/web/index.html \
  examples/132_gpu3d_pbr/main.rae
```

This emits `index.html`, `index.js`, and `index.wasm` through Emscripten. SDL3
owns the browser canvas and input; EmdawnWebGPU supplies the WebGPU C API. The
runtime creates its surface from `#canvas`, omits wgpu-native-only logging and
polling calls, and lets the browser present at its frame boundary. Rae's current
blocking application loop is kept compatible with `-sASYNCIFY`; a future
first-class frame-callback API should replace that compatibility layer without
changing renderer APIs (designed, with the measurements and the open
decision, in `docs/web-frame-loop.md`; browser builds compile with
`-msimd128`).

Tooling can request an embeddable ES module by using a `.mjs` (or `.js`)
output path instead of `.html`. That build exports an asynchronous
`createRaeApp` factory; the host passes its canvas, output callbacks, and WASM
asset resolver to the factory. Rae Devtools uses this path for packages marked
`wasmWebApp`, while one-shot WASI framebuffer examples keep the existing
capture-and-draw canvas path.

The existing `compiler/tools/wasm_build.sh` remains the standalone WASI route
for CPU examples. It is intentionally separate from this browser target.

---

## 1. What this is

A 3D renderer **for games** — mobile games and indie Steam titles, not AAA — that
shares one machine with the UI:

- Same **WebGPU render binding** as the 2D renderer (extended for depth, MSAA,
  MRT, HDR formats).
- Same **ECS** (`UiWorld`/`ComponentTable(T)`) and **data-driven render graph**.
- Same **compositor** — 3D is a producer of render targets that the UI/2D layer
  composites (3D-in-a-card *and* fullscreen 3D, see 2D doc §7).
- Same **linear-light color pipeline** (`docs/color-management-plan.md`) and
  **right-handed Z-up Blender** world convention (`docs/coordinate-system.md`).

So a Rae game gets: 3D scene + 2D HUD/UI + particles + post, from one stack, on
desktop and web.

---

## 2. Goals / non-goals

**Goals**
- Indie/mobile-scale 3D: meshes, PBR-ish materials, real-time lights + shadows.
- **Good antialiasing** (the perceptual win indies notice first).
- **SSAO** for grounded contact shadows.
- **Optional GI** via techniques we prototype and pick from (see §6).
- **Great particles & effects** (reuse the compute path).
- **Good color-grading tools** — exposure, tonemap, 1D/3D LUTs (ties to the
  grading-app ambition in `color-management-plan.md`).
- **Scales down to mobile** and up to desktop via quality tiers.

**Non-goals (for now)**
- AAA feature parity (virtualized geometry, full RTGI, clustered-everything).
- A node-graph material editor (materials are data; authoring is later).
- Offline/path-traced final-frame rendering (the raytracer examples stay a
  separate compute demo, though they can feed a render target).

---

## 3. Guiding principles

1. **One stack, quality tiers.** A single render path with feature flags that
   scale by platform (mobile / web / desktop), not separate renderers.
2. **Data-driven.** Scene = ECS components; frame = a **render graph** built from
   data, not hardcoded passes. Same philosophy as the 2D DrawList extract.
3. **Linear-light, HDR internally.** Render to `rgba16f`, tonemap + grade at the
   end, output display-referred (sRGB / Display-P3). Per `color-management-plan`.
4. **Forward-first.** Favor a **clustered forward (Forward+)** path: MSAA-friendly,
   bandwidth-friendly (mobile/web tiled GPUs hate fat G-buffers), transparency is
   natural. Keep a deferred path as a *possible* desktop-tier option, not the base.
5. **Reuse, don't fork.** 3D extends the 2D renderer's binding, ECS, compositor,
   and color pipeline — it does not stand up a parallel engine.

---

## 4. Architecture — shared render graph

The 2D renderer's fixed compositor **generalizes into a data-driven render
graph** shared by 2D and 3D. Nodes declare inputs/outputs (textures, depth,
buffers); the graph schedules passes and manages transient render targets.

```
RenderGraph (data-driven; nodes from ECS + config)
  ├─ ShadowPass(s)        → shadow maps
  ├─ DepthPrepass         → depth (enables Forward+ culling, SSAO)
  ├─ LightCluster (compute)→ per-cluster light lists      [reuses lib/gpu compute]
  ├─ ForwardOpaque        → HDR color (rgba16f) + depth   [MSAA here]
  ├─ SSAO (compute/screen)→ AO buffer → applied in lighting/composite
  ├─ Sky / fog
  ├─ Transparent          → HDR color (sorted)
  ├─ Particles            → HDR color                     [compute-simulated]
  ├─ PostStack            → bloom, tonemap, color-grade (LUT)  → display color
  └─ UI / 2D composite    → swapchain                     [the 2D renderer node]
```

Mobile tier prunes nodes (no depth prepass / cluster step; simpler shadows;
FXAA instead of MSAA+TAA). The graph makes that a data decision.

**A declared pass does no GPU work it does not need to (render-perf-5).** In
the deferred renderer as built:

- `transparentForward` copies the lit image into `litCopy` only when
  transparents are queued. A refracting app (the water in 118/119) takes the
  copy itself with `snapshotOpaque`, and the underwater pass takes its own.
- `depthPyramid` stays in the graph, but no shader samples the pyramid yet.
  It is allocated and built only after `requestDepthPyramid(renderer:)`
  (110 asks, to show the whole chain).
- The two TAA history targets are allocated when TAA is on (the first post
  pass after `setTaaEnabled(on: true)`), not with the other targets. They
  stay until the next resize.
- The post passes share encoders (render-perf-5b): SSAO, the pyramid,
  lighting, the transparent copy and draw, underwater, TAA, antialias and the
  composite record into one open recording on `DeferredTargets.post`. It is
  submitted after lighting, after the composite, before an app draws with its
  own encoder (`snapshotOpaque`) and at present. That is usually two submits
  instead of five or six. An app that does its own GPU work in the middle of
  the graph, on the renderer's targets, calls `flushDeferredWork(renderer:)`
  first.
- Fewer submits is not always faster. Lighting is submitted early so the GPU
  starts on it while the CPU records the rest; batching it with the cheap
  passes after it made 112 slower. Recording the shadow cascades into the
  same submit made 114 5.3 -> 5.5 ms and 112 8.5 -> 9.0 ms, because the GPU
  no longer worked on them while the CPU recorded the G-buffer. So the shadow
  pass and the G-buffer pass keep their own submits.
- The composite and the UI draw straight into the window's drawable
  (render-perf-11b, `lib/gpu/Surface.rae`): the canvas acquires it at the
  first pass that writes the frame, so the full-screen copy (about 0.15 ms
  at 2560x1600) is gone. Headless runs, screenshots, a hidden window and
  `RAE_DIRECT_PRESENT=0` keep the offscreen target and the copy.
  Measured on an iPhone 15 Pro (render-perf-11c, 2026-10-14; `RAE_FRAME_TIMING`
  lines of 120 frames, direct vs `RAE_DIRECT_PRESENT=0`, two runs of 114): the
  copy took 0.4-0.7 ms of 114's frame and 0.2-0.3 ms of 112's; direct present
  takes 0-0.1 ms. The frame rate did not change: 114 holds 60 fps (16.7 ms)
  either way, with an occasional window of misses in both modes, and 112 is
  GPU-bound at ~30 fps (32-35 ms, 7-14 ms waiting for the GPU) in both.

Measure with `RAE_GPU_PASS_TIMING=1` (112, 114, 118 and 119 log a
`[gpu passes]` line every 60 frames). A span is the time between two
timestamp marks that are submitted between the passes. On Apple GPUs work
from separate submissions overlaps, so a pass's time can show up in a
neighboring span. Compare the total and `RAE_FRAME_TIMING=1`, not single
spans.

**A GPU that fails or hangs** (`lib/gpu/GpuFault`, `GpuFaultRules`): wgpu's
blocking wait has no limit and, on Metal, never ends for a command buffer that
failed. Every wait for the GPU has a limit instead (5 s on a phone, 20 s on a
desktop, `RAE_GPU_WAIT_SECONDS`), and on Apple Metal's own errors are read as
they happen. Past the limit, or when the driver refuses the app's work, the log
says `[gpu] lost at frame N: why`, and a new device is asked for. When it takes
work, and the app has said it makes its resources again (`gpuAllowNewDevice()`),
it becomes the device (`[gpu] the new device is the device: generation N`):
the window's surface is configured on it, `gpuDeviceGeneration()` goes up by
one, and the frames go on. Otherwise (it takes none, or the app has not said so),
nothing more is drawn or waited
for, and `pollClose` shows the OS's message and ends the app.
`RAE_GPU_ENCODER_STATUS=1` (Apple) makes the log name the pass that failed, by
its shader file. To try it: `RAE_GPU_TEST_HANG=<frame>`,
`RAE_GPU_TEST_FAULT=<frame>,<Metal's code>`, `RAE_GPU_TEST_NO_NEW_DEVICE=1` (a
new device counts as taking no work); checks `gpuHang` and
`gpuNewDeviceSurface`. A `gpu/GpuResources` manager is made again on the new
device by `remakeResources` (`gpu/GpuRemake`, when `remakeNeeded`): its buffers
and textures from the size, format and use asked of the old objects, its views
and samplers from the descriptors kept when they were made, its compute, render
and depth pipelines from their kept shader text, entries, constants and spec
(`gpu/GpuPipelineSpec`), and its bind groups from their kept entries over the new
resources, with every ID still valid; the owners write the contents again (check
`gpuRemake`). A small buffer (at most 1 KB: a uniform) is the exception: in an
app that allows a new device the runtime keeps the bytes written to it, and a
remake writes them again, so a buffer written once (a static uniform, the sea's
FFT stage numbers) needs nothing from its owner. Bind groups over an adopted external are left to their owners. The
2D canvas does this at the first frame on a new device (`Gpu2dCanvasRemake`) and
writes its pixels again: each image from its file (PNG, ASTC, KTX2) or from the
bytes kept of an image made in memory, and each font atlas from its CPU pixels;
cached drawings count as not drawn (check `gpu2dNewDevice`: the same frame
before and after `RAE_GPU_TEST_HANG`). The deferred renderer does it at its first
pass on a new device (`RendererRemake`): its manager, its meshes' vertices and
indices (kept by MeshStore only in an app that called `gpuAllowNewDevice`), the
SMAA lookups, its material images (SurfaceImages: PNG layers from their files,
pictures made in memory and tiles from bytes kept in such an app), GPU timing's
query sets, the clouds (the slab's profile strip written again, the volumetric
bake begun again) and its UI canvas (check `gpu3dNewDevice`: lit meshes textured
three ways under baked volumetric clouds, with a UI image and text, the same
frame before and after a hang; the sky itself is drawn from per-frame uniforms).
The terrain and sprite texture arrays C owns are made again from the levels C
keeps in such an app (`rae_gb_arrays_again`; their generations go up, so the
passes adopt the new views). The app3d walker kit does all this at its first
frame on a new device (`app3d/WalkerRemake`): its own manager follows the
renderer's (`remakeResourcesAdopting`: an external adopted from another manager
takes the handle that replaced its old one, and the bind groups over it are made
again), the grass writes its pictures and surface field again, the sea bakes its
spectrum again (`waterFftInvalidate`) and the far trees' impostors are baked again (check `walkerNewDevice`, run with
`sh checks/walkerNewDevice/run.sh`: the frame at frame 450 is the same with and
without a hang at frame 150).

---

## 5. Lighting, shadows, AA, SSAO

- **Lighting** — clustered forward; PBR metal/rough (or a cheaper mobile lit
  model as a tier). Punctual lights (dir/point/spot) + image-based ambient.
  - Built (2026-11-24): **local lights** in the deferred renderer, spots and
    points in candela (`lib/LocalLights`, `setLocalLights`; rules in
    `lib/LocalLightRules`, case 1587). One additive pass after the sun's
    lighting draws a quad a light over the screen rectangle of its reach and
    shades the G-buffer there; no pass without lights. At most 32 a frame, the
    nearest to the eye. No shadows; water, glass, particles and the forward
    renderer do not see them. Four headlights and backlights of a car filling
    the view cost about 0.05 ms on a Mac at 2560 x 1600.
- **Shadows** — cascaded shadow maps for the sun; atlas for local lights; PCF
  soft edges. Mobile tier: one cascade or baked.
- **Antialiasing** — primary target **MSAA** in the forward pass (cheap-ish on
  tiled GPUs, clean geometric edges) + optional **TAA** on the desktop tier for
  spec/shading aliasing. **FXAA/SMAA** as the low-end fallback. AA quality is a
  headline indie feature, so this gets real attention.
- **SSAO** — depth(+normal)-based, computed in a screen-space pass (compute or
  fragment), applied to ambient. Half-res + blur for mobile. A scalable-quality
  knob.

---

**As built (render-perf-9): SMAA 1x is the deferred renderer's default
AA.** It runs in the graph's `antialias` step at the scene resolution,
before the composite's upscale (`lib/GbufferSmaa.rae`). It has three
passes, all recorded into the post recording:

- `smaa_edges.wgsl`: luma edges, using the luma of the tone-mapped,
  gamma-encoded color;
- `smaa_weights.wgsl`: blending weights with diagonal and corner
  detection, the "high" preset (16 search steps, 8 diagonal, corner
  rounding 25);
- `smaa_blend.wgsl`: neighborhood blending in HDR, into the anti-aliased
  target the composite reads.

The lookup tables are generated, not bundled. The area texture is made
once by a GPU pass (`smaa_area.wgsl`). It is only the 160 x 80
subsample-0 band, which is all SMAA 1x reads. The search texture is made
in Rae (`lib/SmaaSearchTexture.rae`). Both match the reference
`Textures/AreaTex.h` / `SearchTex.h` exactly: every texel of the band (the
area mapping checked against the reference script's functions) and every
search byte. These files are ports of SMAA (MIT): they carry the one-line
notice, and the license is in `lib/LICENSE-smaa.md`.

- **Selecting the mode:** FXAA stays selectable with
  `setAntialiasMode(renderer:, mode: AntialiasMode.fxaa)`, and TAA
  (`setTaaEnabled`) replaces both. `RAE_AA=fxaa` / `RAE_AA=smaa` override
  the app's choice for comparisons.
- **Measured** at 2560x1600, on frozen 112 frames: the edge zig-zag (lower
  is smoother) is 0.19-0.20 for SMAA vs 0.26 for FXAA on a metaball, and
  0.19-0.49 vs 0.38-0.92 on a cube edge, over a three-frame sequence of
  the moving scene. On the red sphere the two are equal. SMAA keeps
  texture detail that FXAA blurs (114's characters). SMAA 1x uses no
  previous frames, so it cannot ghost.
- **Cost** at a phone's scene size (`RAE_RENDER_CEILING=1600x720`), frame
  time: 114 2.0 -> 2.1 ms, 112 2.5 -> 2.6, 119 3.0 -> 3.1 (about 0.1 ms
  more than FXAA).

**Half precision (render-perf-12, 0.2.34).** The device asks for
shader-f16 when the adapter has it (`lib/gpu/DeviceFeatures.rae`). Shaders
written for it compose a precision prelude FIRST: `lib/precision_f16.wgsl`
(`enable f16;`, `alias half = f16`) or `lib/precision_f32.wgsl` (`half` =
f32), chosen at pipeline creation with `deviceHasShaderF16()`, so one WGSL
file serves both. The lighting pass (`deferred_light.wgsl`) does its color
and shading arithmetic in `half`. Depth, the world-position reconstruction,
shadows, the AO upsample, the sky and the GGX specular lobe stay f32, because
GGX reaches about 7.8e4 on a smooth surface, above f16's 65504.

- **Images:** on 119's deterministic frame, f16 changes 1.9% of the pixels by
  at most 14 levels, and 0.001% by more than 8. On 114 and 112 the
  differences are no larger than two f32 runs differ from each other.
- **GPU time on the Mac** (2560x1600, no ceiling, two runs each): no
  measurable change. Frame time is the same within noise; Apple's Mac GPUs
  run f32 at the same rate as f16 for most math.
- **GPU time on the iPhone 15 Pro** (render-perf-12b): no change either. On
  112, which is GPU-bound there, f16 and f32 runs were alternated with the
  phone at the same temperature (2 runs each, 17 windows of 120 frames per
  mode): 33.4 ms per frame and 7.5 / 7.6 ms waiting for the GPU in both. The
  phone heats up over a series (the first run was at 23 ms), so only
  interleaved runs are comparable.
- **Decision (2026-10):** f16 did not pay on Apple GPUs here (M-series Mac, A17 Pro), so
  composite, SSAO, bloom and AA stayed f32 then. Since 0.4.288 the composite's grading, the AA's
  edge lumas, the SSAO and more use `half` too, again with no measurable change on the A17 Pro, for
  GPUs with faster f16 math (next paragraph); the bloom's HDR sums stay f32.

**What paid on a phone, measured (2026-12-15, Rae 0.4.283 to 0.4.290).** Measured in game proto2
on an iPhone 15 Pro (A17 Pro), its 74-bot match, the scene at 720p (Rae's phone render ceiling),
180 s of rest before each run and runs interleaved, as GPU busy time a frame:

- **Reading neighboring texels four at a time pays the most.** With the deferred lighting's SSAO
  upsample gathering the AO's four half texels, its cloud map read with one bilinear read instead
  of four texels blended, and the depth pyramid's first level gathered (0.4.289), the frame took
  13.7 and 14.0 ms; the build before it took 17.9 and 22.1 ms, and the same build with
  `RAE_GATHER=0` 22.0 ms. About 6 to 8 ms a frame from a handful of reads: in a pass that runs for
  every pixel, single `textureLoad`s cost far more on a tile GPU than their count suggests. Where a
  format can be sampled (not r32float or rg32float on every device), read a 2x2 block with
  `textureGather` or one bilinear read.
- **Half floats still did not pay on this phone.** Moving the composite's tone mapping and
  grading, the AA's edge lumas, the SSAO's occlusion and blur, the grass's color and the cloud
  look-up to `half` (0.4.288) changed nothing measurable (`RAE_SHADER_F16=0` gave the same time),
  as in October. The mechanism stays: GPUs with faster f16 math (many Android GPUs) would gain,
  not measured yet. HDR color sums (bloom, AA blends) stay f32: two of them can pass 65504.
- **The 11-11-10 lit image changed nothing measurable either** (`RAE_LIT_FORMAT=rgba16f` against
  rg11b10ufloat), nor did it band the sky; it stays the default where renderable.
- **An upscale's reads are paid at the screen's size.** The composite's first spatial upscale
  (12 texels a pixel, edge analysis) cost about 5.6 ms a frame at the phone's 2556x1179; the
  Catmull-Rom in five bilinear reads that replaced it (0.4.284) about 2.0 ms against the bilinear
  stretch. Keep a full-screen pass's reads few. `RAE_UPSCALE=bilinear` compares.
- **Read a phone profile by its wait.** Until 0.4.285 the profile page counted the wait for the
  screen's next drawable as the main thread's work, so a GPU-bound phone frame looked CPU bound
  (16 ms of "work", 12 of it waiting inside the composite). The frame pacer now records a
  "drawable acquire" zone, `tools/perf-frames.py` counts it as waiting and says whether the frame
  was GPU bound, and the "[frames]" line gives the scene's share of the screen (its "scale" is a
  share of the render ceiling, not of the screen).

**Pipelines at load (render-perf-13).** Creating a pipeline compiles its
shaders and can stall the frame it happens in, so the deferred renderer
creates all of its pipelines up front (`lib/GbufferWarmUp.rae`), the first
time its post passes are ready, still in the first frame. This covers the
optional ones too: TAA, FXAA, SMAA, bloom, the G-buffer debug views,
metaballs, the transparent and underwater passes and the terrain.
`lib/gpu/PipelineWatch.rae` logs `[pipeline] … created after the first
frame` for any Rae pipeline created later, and checks C's pipeline count
once per frame. None is created after the first frame on 114, 112, 111 or
119; on 119 that includes 2346 frames under the water with spray on. Before
this change, 119 created the transparent-forward pipeline mid-game.

## 6. Optional global illumination — prototype, then pick

GI is **optional and tiered**; we prototype a few and choose per project:

- **Baked lightmaps + light probes (irradiance)** — best quality/perf for static
  scenes, mobile-friendly, offline bake. *Likely the default for shipped games.*
- **Screen-space GI (SSGI / screen-space bounce)** — runtime, no bake, screen-
  space limits; a desktop-tier enhancement.
- **Irradiance volumes / DDGI-lite** — dynamic probe grid; a mid-tier runtime
  option to prototype.
- **Voxel GI** — desktop-only experiment; likely too heavy for our scope.

We build the **probe/irradiance plumbing first** (it's reused by baked *and*
dynamic paths) and treat GI techniques as swappable render-graph nodes.

---

## 7. Particles & effects

- **GPU particles** — simulate in a **compute pass** (reuse `lib/gpu.rae`), render
  as instanced quads/meshes in the HDR forward/transparent stage; soft particles
  via depth, additive/alpha blend, HDR for bloom-friendly glows.
- **Effects** — bloom (HDR threshold + separable blur), screen-space distortion,
  decals (later), trails. Shares the 2D renderer's offscreen/blur machinery.

---

## 8. Color grading tools

Directly leverages `docs/color-management-plan.md` (linear-light, ACES-class):

- **Exposure** (auto/manual), **tonemap** (ACES/AgX-class), **white balance**.
- **1D + 3D LUTs** (`.cube`), lift/gamma/gain, saturation/contrast — the same
  grading primitives the planned grading app needs, exposed to games as a
  post-stack node with presets.
- HDR output where the display supports it; correct SDR fallback.

This is a differentiator: indie games get filmic grading "for free" because the
grading app and the game renderer are the same linear-light machine.

---

## 9. ECS & data-driven scene

3D scene state lives in ECS components on the shared `UiWorld` (or a sibling
world): `Transform3D`, `MeshRenderer` (mesh + material handle), `Light`,
`Camera`, `Environment` (sky/IBL/fog), `ParticleEmitter`, `PostProfile`
(grade/tonemap settings). A pure **extract system** (mirroring the 2D DrawList
extract) produces the render-graph inputs each frame — O(n), sparse-set lookups,
no nested per-entity scans (`CLAUDE.md` §UI rendering loops).

Assets (meshes, textures, materials, LUTs) are handles into GPU resource tables,
same opaque-handle model as the 2D renderer and `lib/gpu.rae`.

---

## 10. Platform scaling

| Tier | AA | Shadows | SSAO | GI | Particles |
|---|---|---|---|---|---|
| Mobile/Web | FXAA or 2x MSAA | 1 cascade / baked | half-res, optional | baked probes | CPU or light compute |
| Desktop indie | MSAA (+TAA) | cascades + local | full-res | baked + SSGI option | full compute |

One code path; the render graph + feature flags select the tier.

---

## 11. Impact on the 2D renderer (changes made there)

This design pushed three changes into `docs/webgpu-2d-ui-renderer.md`:

1. **Compositor → render graph.** The 2D doc's fixed compositor is reframed as a
   node in the shared, data-driven render graph this doc introduces.
2. **Color space ordering.** The 2D UI composites **after** 3D tonemap + grade,
   in display-referred space, while **blending in linear light**
   (`color-management-plan`). The 2D doc now states the color/blend space and
   where UI sits relative to post.
3. **Render binding scope.** The Tier-0 WebGPU render binding (QUEUE #109) must
   anticipate **depth buffers, MSAA, MRT, and HDR (`rgba16f`) formats** so the 3D
   renderer extends it rather than forking it.

---

## 12. Phasing (after 2D Tier 0–1)

- **3D-Tier 0:** forward opaque + depth, one camera, single dir light + CSM,
  MSAA, HDR target + tonemap, composite into UI. A lit spinning mesh in a card.
- **3D-Tier 1:** clustered lights, SSAO, particles (compute), bloom, color-grade
  post-stack with LUTs.
- **3D-Tier 2:** GI prototypes (baked probes first, then SSGI), TAA, transparency
  sorting, decals.

Each tier ships an example (lit mesh → small scene → a tiny playable demo) the
way the 2D plan ships text/vector/ui examples.

---

## 13. Open questions

- Forward+ only, or a deferred desktop tier — decide after a bandwidth bench.
- Shared world vs. dedicated 3D world for scene ECS.
- Mesh/material/scene asset format (glTF import? Blender pipeline given Z-up).
- Skinning/animation scope for v1 (static + simple skeletal?).
- How much of the post-stack is shared verbatim with the future grading app.
