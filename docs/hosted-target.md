# Hosted guests: `rae build --target hosted`

A **hosted guest** is a whole Rae program that another program (its **host**) runs frame by frame:
SUMU's surface apps (its docs/GUEST_APPS_PLAN.md) and any app a Rae program wants to embed. The
program is written as any Rae program with a window is: `main` sets up its state and ends with
`mainLoop state { ... }` (docs/web-frame-loop.md §5). `rae build --target hosted` builds it as a
WASM module (a WASI reactor, wasi-sdk) whose exports are the guest ABI below; the host loads it
with lib/wasm (interpreted, or the `.aot` that `--aot <cpu>` writes next to it,
docs/wasm-modules.md "AOT") and runs it with lib/hosted/Host.

```sh
rae build --target hosted --out build/hosted/app.wasm Main.rae
rae build --target hosted --aot arm64 --out build/hosted/app.wasm Main.rae   # also app.arm64.aot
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
  clock time to be run again at (f64, 0 for none).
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
  lib/hosted/HostDraw reads the answer: `hostedGuestDrew`, `hostedGuestList` (a copy of the list),
  `hostedGuestAtlases`, `hostedGuestImages`, `hostedGuestGrants`.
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
  rectangle (checked first: a list naming a handle the host did not map is refused whole).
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

## The next steps (SUMU's queue)

1. **Sound and network** ([guest apps 5e/12]).
2. **The native library** ([guest apps 5f/12]), and then the example host shows a guest's native
   library beside its module.

Files on wasmCall's worker path landed in 0.4.266 (docs/wasm-embedding.md "Files", case 1760).
