# Hosted guests: `rae build --target hosted`

A **hosted guest** is a whole Rae program that another program (its **host**) runs frame by frame:
SUMU's surface apps (its docs/GUEST_APPS_PLAN.md) and any app a Rae program wants to embed. The
program is written as any Rae program with a window is: `main` sets up its state and ends with
`mainLoop state { ... }` (docs/web-frame-loop.md §5). `rae build --target hosted` builds it as a
WASM module (a WASI reactor, wasi-sdk) whose exports are the guest ABI below; the host loads it
with lib/wasm (interpreted, or the `.aot` that `--aot <cpu>` writes next to it,
docs/wasm-modules.md "AOT") and runs it with lib/hosted/Host. With `--native` the same program is
a native shared library instead, the fastest way to run it (below, "The native library").

```sh
rae build --target hosted --out build/hosted/app.wasm Main.rae
rae build --target hosted --aot arm64 --out build/hosted/app.wasm Main.rae   # also app.arm64.aot
rae build --target hosted --native --out build/hosted/app.dylib Main.rae     # a .so on Linux
```

## What exists (0.4.264)

- **The build.** The program's C and the Rae runtime compiled for wasm32-wasip1 as a reactor, with
  `RAE_HOSTED_GUEST` and `main` renamed `rae_hosted_program_main`. `Target.hostedGuest` is true
  (os and arch are `web` and `wasm32`, as for any module). The module's imports must be covered by
  the capabilities its pack's `hosted` target `requests` (default `log, clock, random`): the same
  deny-by-default check as a module's (docs/wasm-interfaces.md §4).
- **The guest ABI** (`compiler/runtime/runtime_hosted.c`):

  | export | does |
  |---|---|
  | `guestFrameIn` | the address of the frame block the host writes before every call |
  | `guestFrameOut` | the address of the answer the guest leaves |
  | `guestCreate` | runs `main` up to its `mainLoop`: 1 when the frames run; else main's exit code negated |
  | `guestFrame` | runs the loop's body once: 1 while it goes on, 0 once it ended (its state dropped) |

  `mainLoop` lowers (compiler/src/c_stmt.c emit_main_loop) to a heap box of the state and a tick
  the runtime is handed (`rae_hosted_set_frame`), as the browser's frame callback is.
- **The frame block, version 1** (64 bytes, little-endian; a field is only ever added at the end):
  version (i32), frame number (i32), wall clock ms since 1970 (f64), a monotonic clock in seconds
  (f64), the surface's width, height and scale, its safe area's top, right, bottom and left insets
  and the keyboard's height (f32 each, design units), shown (i32), woke (i32: this frame is the wake
  the guest asked for).
- **The answer, version 1** (16 bytes): version (i32), wants the next frame at once (i32), the wall
  clock time to be run again at (f64, 0 for none). Version 4 is today's (below, "The native
  library").
- **The guest's side** (lib/hosted/Guest): `guestSurface`, `guestWallMs`, `guestSeconds`,
  `guestFrameNumber`, `guestWoke`, `guestWantFrame`, `guestWakeAt`. Natively they answer for a
  program with no host (no surface, the system's clocks, never a wake), so one program builds both
  ways unchanged.
- **The host's side** (lib/hosted/Host): `hostedGuestLoad` (a .wasm or a .aot, the minimal WASI
  capabilities granted), `hostedGuestCreate` and `hostedGuestFrame` with a `HostedFrame` (the
  block's values), `hostedGuestWishes`, `hostedGuestTakeLog`, `hostedGuestClose`. Calls run on
  the host's thread (wasm/WasmDirect, about 0.4 µs a crossing), the block is written into the
  guest's memory and the answer read where the guest left it.
- **What a guest cannot use**, each refused by the build with its reason: a `main` without a
  `mainLoop`, `spawn` (a guest runs on its host's thread, a frame at a time), a package with its
  own C (a module cannot carry it), raw WebGPU (below).
- **The check:** `compiler/tools/hosted-check.sh` (one pre-suite case of every full run, `make
  hosted-check` alone): `compiler/tests/hostedGuest` built hosted and run by
  `compiler/tests/hostedHost` (created on a phone-sized surface, five frames on a test clock with
  its state kept, a wake it asked for answered with `woke`, its end seen), the same from its AOT
  build, the same program natively on its own, and the three refusals.

## Gpu2d in a guest (0.4.265)

A Gpu2d and lib/ui program builds hosted with its code unchanged (examples 104 and 105, whose
loops are now `mainLoop`s). In such a build:

- **The window is the host's surface.** `compiler/runtime/runtime_hosted_gpu2d.c` answers Gpu2d's
  window, surface, time and input functions (in place of the stubs a build without a window gets):
  the design size is the surface's (`setDesignResolution` is the host's to decide), the pixel
  ratio its scale, the safe area and keyboard height its insets, and `initWindow` makes no device.
- **The clocks are the host's.** `nowMs` and `nowNs` (lib/core: everything that times, animates or
  reads the date) and `Gpu2d.nowSeconds` read the frame block's wall clock and seconds, which stand
  still within a frame: a host's test clock reaches the guest, and an animation runs on the
  host's frame time.
- **The frame block, version 2** (744 bytes, after version 1's 64): the pointer (x, y, down,
  pressed, released, kind), the mouse buttons as bit masks (down, pressed, released) and the
  click count, the wheel (x, y, kind), the pinch scale, the keyboard focus, up to 10 touches (id,
  x, y, pressed), the keys down, pressed and repeated (512 bits each, by SDL scancode) and up to 256
  bytes of typed text, all in the surface's design units (runtime_hosted.h). lib/ui's input step
  reads them as it reads a window's.
- **WebGPU has no device.** The canvas's GPU paths are compiled in and never reached (the surface
  is never ready); every WebGPU function is defined to do nothing (runtime_hosted_webgpu.c,
  generated from the pinned wgpu-native headers by `compiler/tools/hosted/make-no-device-webgpu.py`),
  so the module imports none. A program whose own files import `webgpu/` or `gpu/` (raw WebGPU) is
  refused by the build, naming the file.
- **The frame is a render list.** `Gpu2d.beginFrame` records (lib/Gpu2dCanvasRecord, the clear a
  box over the surface) and `endFrame` publishes the list's four arrays in the answer, where the
  canvas keeps them until the next frame begins: the host reads them in place.
- **The answer, version 2** (88 bytes): the list's version (0 before the first), whether this
  frame drew a new one, its surface size, the address and length of each array (batches and items
  are 8-byte Ints, floats and clips 4-byte floats), the draws it dropped, and the addresses and
  counts of two tables: the font atlases the guest loaded (its path's address and length, its
  size, its RGBA8 pixels' address; handle = index + 1) and the images its canvas holds (handle,
  size, pixels' address). A host loads or uploads them as its own and maps the guest's handles.
- **Images keep their pixels.** An image a guest registers or decodes (lib/Gpu2dCanvasImage) gets
  no texture: its pixels are kept and named in the image table; one let go of leaves it.
- **Frame wishes.** A frame that drew wants the next one at once (as a window's loop goes on
  after a present); `Gpu2d.waitEvents(t)` is the guest saying it is idle: a wait of about a frame
  still wants the next one, a longer one asks to be woken after `t` (input wakes it before).
- **Files.** A guest reads its own assets through the WASI files capability (`files`, in the
  default requests): lib/wasm's direct calls answer the read-only file calls inside one folder the
  host grants (`wasmGrantFolder`, which `hostedGuestLoad` takes as `folder`; docs/wasm-embedding.md
  "Files"). The guest's relative paths are relative to that folder.
- **The host's side.** lib/hosted/Host's `HostedFrame` carries a `HostedInput`;
  lib/hosted/HostDraw reads the answer: `hostedGuestDrew`, `hostedGuestList` (a copy of the list;
  `hostedGuestListInto` copies into a list the host keeps, each array one copy out of the guest's
  memory, lib/NativeLibrary `nativeIntsRead` and `nativeFloatsRead`), `hostedGuestAtlases`,
  `hostedGuestImages`, `hostedGuestGrants`.
- **Not yet in a guest:** the clipboard, the edit menu, dropped files, the window's own controls
  (size, position, full screen, cursor, icon): answered as by a window that has none.
- **The check:** hosted-check builds examples 104 (from its AOT build too) and 105 hosted and runs
  them in `compiler/tests/hostedDrawHost` over a folder holding only their assets: the first
  frame's list passes `renderListCheck` with the atlases the guest named, at rest (its appearing
  animation over, on the host's clock) it draws boxes and text, a tap on a button changes what it
  draws and a tap where there is nothing does not.

## The host draws a guest (0.4.267)

- **Its assets as the host's** (lib/hosted/HostReplay `hostedSyncAssets`): each font atlas the
  guest names is loaded by the host from the same file in the guest's folder (the host's atlas
  registry finds one it has already), each image the guest holds is uploaded from the guest's memory
  (again when its pixels move, let go of when the guest lets go of it); `HostedAssets` keeps each
  guest handle beside the host's.
- **Its list replayed** (`hostedReplay`): the guest's latest list, its text batches' atlases and its
  items' images and masks mapped to the host's handles, drawn with `Gpu2d.replay` into the guest's
  rectangle (checked first: a list naming a handle the host did not map is refused whole). The
  mapped list is kept in `HostedAssets` and replayed as it is on a frame the host draws without a
  new one from the guest (it was not called, or its call drew nothing new); it is copied and
  mapped again when the guest draws a new list or its assets change. The assets are synced only
  after a call of the guest (they change only in its calls).
- **What a replay costs** (0.4.276, Tetris through SUMU's Shell on an M1, its native library):
  about 360 us a frame, of which the copy out of the guest's memory is about 2 us (25 us read a
  value at a time before), the mapping under 1 us and `renderListCheck` 6 us. The rest is Gpu2d's
  own drawing, the same a native program pays: a flush at each change of kind (22 batches), each
  writing its buffers with `wgpuQueueWriteBuffer`, which makes a new staging buffer every call.
- **Its input** (lib/hosted/HostInput `hostedInputFromWindow`): the host window's pointer, buttons,
  wheel, pinch, touches, keys and typed text, in the guest's units; a press that begins on the
  surface is the guest's until it is let go, keys and text go to the surface pressed last.
  `hostedSurfaceAt` is the surface a place gives (its size, the window's pixel ratio times the
  place's scale, the keyboard).
- **Memory:** `hostedGuestLoad` takes the guest's `WasmLimits`; by default 256 MB (4096 pages), as
  a lib/ui guest decodes its fonts' atlases in its own memory (Rae's icon font is 16 MB).
- **examples/156_hosted_host** runs examples 104 and 105 hosted side by side in one window, both
  clickable. **checks/hostedReplay/run.sh** builds them hosted and natively and runs it headless:
  each half against its native build's picture (104 matched to the pixel; 105 on all but 50
  glyph-edge pixels, by at most 3: the guest's text is placed by WASM's math library; the tolerance
  is 0.1% of the pixels by at most 4), then a click on a button of each changes what it draws. The
  native builds run as their own programs: an example cannot hold another's native build in its
  window until the native library ([guest apps 5f/12]).

## Sound and network (0.4.268)

- **The message channel** (lib/hosted/Messages): records a guest and its host send each other: a
  kind (4 bytes), a length (4 bytes) and that many bytes (an Int 8 bytes, a Float64 its bits, a text
  its length and UTF-8; little-endian). A reader skips a kind it does not know, so a kind is only
  ever added. The guest's messages go into its outbox (the runtime's, `rae_hosted_send`), named in
  the answer, version 3 (96 bytes: its address and length at 88 and 92); the host's for the next
  call are written into its inbox through the export `guestInbox(size)` (room for that many bytes)
  before the call, and read by the guest that frame. lib/hosted/GuestMessages is the guest's side,
  lib/hosted/HostMessages the host's (`hostedGuestMessages`, `hostedGuestPost`).
- **Sound** (lib/hosted/GuestSound): `guestPlaySound(name, bus, gainDecibels, looping, pan)` (a
  voice number), `guestStopSound`, `guestFadeSound`, `guestSetVoiceGain`, `guestSetVoicePan`,
  `guestSetBusGain`, as commands (a play message carries its pan after its other fields since
  0.4.269: a message without it plays centred); the host plays them on
  its own engine with the audio package's `HostedSound` (`hostedPlaySounds`): a sound loaded once by
  its file's name in the guest's folder (nothing absolute, no `..`), on the bus it names (music,
  effects, alerts, voice). A bus that is not one, a sound that does not load, a voice that is not
  playing: the command is not played and the host is told why.
- **Network** (lib/hosted/GuestNet): `guestHttpRequest(url, method, body)` (an id) and
  `guestHttpResponses()` (this frame's); the host (lib/hosted/HostNet `hostedNetworkStep`) makes
  the request on a worker with lib/net (a 15 s limit) and posts the response for a later frame,
  but only to a host the guest's pack names: its `hosted` target's `hosts`
  ("api.met.no, 127.0.0.1:8123": a name alone is its scheme's port), which the build writes into
  the module's section `rae.hosted` and `hostedGuestLoad` reads (`HostedGuest.hosts`). Another URL
  is answered at once, naming why, and nothing is sent. WebSockets later.
- **The audio package in a guest** (0.4.269, packages/audio/AudioHosted): a program that plays its
  sounds with the audio package itself builds hosted unchanged. In a hosted build the package has
  no C (its `cheader` is inside `when not Target.hostedGuest`, and every call into its C is in a
  branch a guest does not take) and starts no thread: `audioStart` makes an engine with no device,
  session or render thread; `loadSound` names a file in the guest's folder (the host loads it);
  `play` sends the sound by that name on its bus at its gain and pan, looping or not; `stopVoice`,
  `fadeOut`, `setVoiceGain`, `setVoicePan` and `setBusGain` follow it as commands; `update` and
  `stopAudio` do nothing more. **Not carried**, and said in the guest's log when it is asked for
  (any other engine command is not sent, `[audio] a hosted guest's host does not play the command
  ...`): a sound made in memory (`addSound`: its samples are the guest's; playing one logs why and
  plays nothing), ducking, pausing a bus, voice rates, the bus graph and its effects, custom nodes (a guest has no C for the engine to call), streams, the capture,
  the microphone, the session's events, and sample-exact timing (`atSample`, `startFrame`): a
  guest's voice starts in the frame its command reaches the host.
- **The check:** hosted-check builds tests/hostedChannelGuest hosted and runs it in
  tests/hostedChannelHost on an offline engine, with a file served on 127.0.0.1:47613: its tone
  plays and, stopped, falls silent; a sound on a bus that is not one is refused; its request to its
  host gets the file and one to example.com is refused by name. Then tests/hostedAudioGuest, which
  uses the audio package's own API, in the same host: its voice starts panned left, quieter after
  `setVoiceGain`, right after `setVoicePan`, silent after its fade, its duck reported as not
  carried; a second voice stops (each
  channel's level in whole decibels, tests/hostedChannelHost/expected-audio.txt). Case 1761 checks
  the records and the URL rules without a guest.

## The native library (0.4.270)

- **The build.** `rae build --target hosted --native` compiles the same C (the same refusals, the
  same `Target.hostedGuest`) with the system's C compiler into a shared library (`-dynamiclib` on
  the Mac, `-shared` on Linux) with its own Rae runtime inside, every symbol hidden
  (`-fvisibility=hidden`) but the guest functions, so the host's runtime and the guest's never
  meet: each has its own heap and globals, and only bytes cross. The guest functions are the
  module's exports by the same names, each taking and giving 8-byte Ints (`guestCreate`,
  `guestFrame`, `guestFrameIn`, `guestFrameOut`, `guestInbox`), and four only a library has, for
  what a module's host gets from WAMR: `guestLogLength` and `guestLogTake` (the guest's `log`,
  kept for its host as a module's WASI output is), `guestFolder` (the folder its relative paths
  open in, as a module's preopened one) and `guestSection` (the JSON a module carries as
  `rae.hosted`: the hosts it may reach). Its runtime installs no crash handler: the signals are
  its host's. `--native` with `--aot` is refused.
- **The answer, version 4** (152 bytes, runtime_hosted.h): every address and count is 8 bytes,
  so it holds a library's pointers as well as a module's offsets (the version that brought the
  library; versions 1 to 3 had 4-byte ones). Offsets: version 0, wants a frame 4, wake 8, the
  list's version 16 and drawn 20, its size 24 and 28; batches 32 (count 40), items 48 (56),
  floats 64 (72), clips 80 (88), dropped 96; the atlas table 104 (count 112; 40 bytes an atlas:
  path, path length, width, height, pixels), the image table 120 (128; 32 bytes an image: handle,
  width, height, pixels); the outbox 136 (length 144). A host reads version 4 only: a guest built
  with an older Rae is refused at create, naming the versions (build it again).
- **The host** (lib/hosted/Host): `hostedGuestLoadNative(path, folder)` opens the library in the
  host's process (lib/NativeLibrary: dlopen, its symbols local to it) behind the same API as a
  module: create, frames, wishes, messages, the render list and its atlases and images, the log,
  close. `hostedGuestLoadFile(path, granted, folder)` picks by the file: a `.dylib` or `.so` is a
  library, anything else a module's `.wasm` or `.aot`. The calls and the memory go through one
  layer (`hostedCall`, `hostedMemoryWrite`, `hostedMemoryView`, `hostedMemoryRead`), so
  HostDraw, HostReplay, HostMessages and HostNet do not know which kind they serve.
- **Trust.** A library is native code in the host's process: what it reads and writes is not
  checked, `granted` and the memory limits do not apply, and a fault in it is the host's. It is
  for code the host trusts as its own (SUMU: built-in apps, and signed downloads where a platform
  loads native code). A module is the sandbox.
- **lib/NativeLibrary** is general: `nativeLibraryOpen`, `nativeLibrarySymbol`, `nativeCall` and
  `nativeCallWith` (a function taking none or one 8-byte Int and giving one), `nativeMemoryRead`,
  `nativeMemoryWrite`, `nativeTextAt`, `nativeLibraryClose`. A WASM build and Windows have no
  loader: the open says so.
- **The checks:** hosted-check runs the test guest, example 104 (drawn and tapped), the channel
  guest (sound, network) and the audio package's guest from their native libraries in the same
  hosts, with the same expected output as their modules. checks/hostedReplay runs
  examples/156_hosted_host a second time with 104 from its native library: its half matches 104's
  native build to the pixel, and a click changes it. Mac only so far (Linux builds a `.so`, not
  yet run).

## On iOS (0.4.326)

- **The build.** `rae build --target hosted --native --ios` builds the same library for an iOS
  device: arm64, with Xcode's iOS SDK (`xcrun --sdk iphoneos clang`), at the deployment target
  tools/ios builds apps for (`RAE_IOS_DEPLOYMENT_TARGET`, 15.0 by default), with UIKit, which the
  runtime's iOS calls use. Without `--out` it is `build/hosted/guest.ios-arm64.dylib`. `--ios`
  without `--native` is refused, and it needs a Mac with Xcode.
- **In an app.** iOS loads no code that is not signed by the app's own team, and none that was
  downloaded. A library the app carries among its files (its pack's `assets` name the folder) is
  signed by the app's build: tools/ios/sign-bundled-code.sh, a post-build step of the Xcode target
  gen-ios.sh writes, signs every `.dylib` and `.so` in the app with the identity Xcode then signs
  the app with (none for the simulator's unsigned build). The host opens it with
  `hostedGuestLoadNative` as on the Mac.
- **The check:** hosted-check builds the test guest with `--ios` and checks it is an arm64 iOS
  library (not run: no device); SUMU ran Tetris this way on an iPhone 15 Pro (424 us a frame in
  the app). A library outside a `.framework` is fine on a device; the App Store's upload checks may
  want each in a framework, which is not done yet.

## Raw GPU: a command list (0.4.356)

A guest that draws in 3D cannot use WebGPU (it has no device, and a guest's own files may not
import `webgpu/` or `gpu/`). It records what it wants the GPU to do as data instead, a **command
list** (lib/hosted/GpuList), which its host checks and replays (design B of SUMU's
docs/GAME_HOST_PLAN.md, as data rather than a few hundred WebGPU imports):

- **What a list holds.** Buffers (a size and uses: vertices, indices, uniforms) and writes into
  them; shaders from WGSL text (the program's own `shader(files: [...]).text`, checked by naga
  when it is built); render pipelines (a shader's two entry points, one vertex buffer's layout,
  depth on or off, culling); bind groups (a pipeline's group 0 of uniform buffers); and each
  frame's pass: a clear color and indexed draws (or draws whose shader makes its vertices). Every
  handle is the guest's own number. Resource commands go to the host once (message kind
  `hostedGpuResources`, 30); a frame's pass each frame it changes (`hostedGpuFrame`, 31).
- **The host checks every command** (lib/hosted/GpuListRules, pure, case 1823) against a model of
  what the guest made: a handle is new when made and one of the guest's (of the right kind) when
  used; a buffer's size is within the limit (64 MB, 256 MB in all), a write lands inside it, an
  attribute fits its stride, a bind group's buffers are uniform ones of 16 bytes or more, and a
  draw reads no index past its buffer. A new shader's WGSL is checked by naga before it is kept
  (`hostedGpuTake`: the validator Rae's compiler uses; wgpu would end the process on a shader it
  refuses). A fault stops the guest's GPU drawing for good and says why. What neither can see (a
  uniform struct larger than its buffer) is wgpu's to refuse, so a command list is for signed,
  trusted apps, as GAME_HOST_PLAN §6 says.
- **The host replays it** (lib/hosted/HostGpu) with lib/gpu: the guest's resources made the host's
  own, its latest pass replayed into a color texture (RGBA8) with a depth texture (cleared each
  frame: `RenderTarget.clearDepth`), the size of the guest's surface in pixels, and drawn as an
  image in its rectangle under its render list: a guest that clears its frame see-through (alpha 0)
  shows its 3D picture with its lib/ui over it. `HostedAssets.gpu` carries it, so `hostedReplay`
  draws it; a host hands it each call's messages with `hostedAssetsTakeGpu`.
- **A host lets go of it when it closes the guest** (0.4.358): `hostedGpuRelease(gpu, canvas)` waits
  for the submissions in flight (bounded, RAE_GPU_WAIT_SECONDS), retires every buffer, pipeline and
  bind group the guest made and its color and depth textures, and releases the picture's image;
  `hostedAssetsRelease(assets, canvas)` does that and releases the guest's images (its font atlases
  stay: SdfText keeps an atlas loaded from a file for the next program that loads it). A host that
  makes new HostedAssets each time it opens a guest calls it when the guest closes, or each opening
  leaves the last one's GPU resources behind. checks/hostedGpuRelease: a guest's list opened, drawn
  for 20 frames and released twice, the GPU manager's live counts back where they were each time.
- **Native, the same list** replays in the program's own process (`hostedGpuPresent`, trusted: its
  shaders were checked when it was built), so one source draws the same natively and hosted.
- **examples/162_gpu_cube**: a lit spinning cube, one pipeline and one indexed draw. Run by
  examples/156_hosted_host from its native library and its WASM module (RAE_HOSTED_HELLO,
  RAE_HOSTED_COUNTER). checks/hostedGpu: its picture natively and hosted (both runtimes), and naga
  refusing a guest's shader.
- **Textures and passes.** A list also makes textures (`gpuCreateTexture`: RGBA8, or depth; a
  target one can be drawn into) and fills them (`gpuWriteTexture`, the whole texture's pixels),
  samplers (`gpuCreateSampler`: repeating or clamped, linear), and bind groups of any of them in
  binding order (`gpuCreateBindGroupWith`, `GpuBinding`). A frame can draw passes into textures
  before the surface's (`gpuBeginPassInto` a color target with a depth texture of its size, then
  `gpuDrawIndexedInto`); such a frame is message kind `hostedGpuPasses` (32). The host checks
  them too (case 1825): a texture's side (4096) and all textures' bytes (256 MB), a write of
  exactly its pixels, a pass's targets (an RGBA8 target with a depth texture of its size), at most
  8 passes, and no draw that samples its own pass's target. It replays the passes in their order in
  one recording, then the surface's.
- **examples/163_gpu_shadow**: a cube over a checked ground with its shadow: the ground's texture
  and a repeating sampler, a shadow map (the depth seen from the sun packed into an RGBA8 target)
  drawn in a pass before the scene's. checks/hostedGpu runs it natively and hosted too.
- **Not yet:** more than one vertex buffer, compute, a pass's draws into several color targets,
  and the iPhone (naga is a desktop program: a host without it refuses a guest's shaders).



1. **appSdk's guest contract** ([guest apps 6/12]): HostedRunner over the runtimes, fastest first
   (the native library, WAMR AOT, the interpreter).

Files on wasmCall's worker path landed in 0.4.266 (docs/wasm-embedding.md "Files", case 1760).
