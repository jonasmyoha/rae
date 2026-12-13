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
  own C (a module cannot carry it). Gpu2d and WebGPU are refused for now too (below).
- **The check:** `compiler/tools/hosted-check.sh` (one pre-suite case of every full run, `make
  hosted-check` alone): `compiler/tests/hostedGuest` built hosted and run by
  `compiler/tests/hostedHost` (created on a phone-sized surface, five frames on a test clock with
  its state kept, a wake it asked for answered with `woke`, its end seen), the same from its AOT
  build, the same program natively on its own, and the three refusals.

## The next steps (SUMU's queue, [guest apps 5/12] split)

1. **Gpu2d hosted.** The hosted runtime answers Gpu2d's window, surface and input functions from
   the frame block (a version 2 adds pointer and touch events, keys, typed text, the wheel and
   pinch); `Gpu2d.beginFrame` records (`canvasRecordBegin`, docs/gpu2d-render-list.md) and
   `endFrame` publishes the list's four arrays in the answer, so the host reads them in place.
   WebGPU itself is answered by a "no device" back end (the canvas's GPU paths are compiled in but
   never reached: the surface is never ready). Font atlases are made by the guest (SdfText's C
   reads the files) and named in the answer, so the host loads the same file and maps the guest's
   atlas numbers to its own; images registered or decoded in the guest likewise, their pixels read
   from the guest's memory. Raw WebGPU outside Gpu2d is refused then.
2. **Files as a capability.** lib/wasm answers WASI's read-only file calls (path_open, fd_read,
   fd_seek, fd_filestat_get, the preopened folder) inside a folder the host grants (the guest's
   assets), for wasmCall and direct calls alike.
3. **The host library's render list and the example host.** lib/hosted/Host replays a guest's list
   (Gpu2d.replay with the atlas and image maps) into the host's canvas and feeds lib/ui-shaped
   input; an example host runs examples 104 and 105 built hosted beside their native builds.
4. **Sound and network.** The audio package's back end for guests: its calls as commands in the
   answer, played by the host's engine; network requests by URL to the hosts the guest may reach,
   answered in a later frame.
5. **The native library** (`--target hosted --native`): the same exports in a .dylib or .so with
   its own Rae runtime, only the guest functions visible; lib/hosted/Host loads it beside a module.
