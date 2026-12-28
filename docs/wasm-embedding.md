# lib/wasm: run WASM modules inside a native program

`lib/wasm` (`wasm/Wasm`, `wasm/WasiMinimal`) lets a native Rae program (macOS,
iOS, Linux) run a downloaded WASM module without a JIT: SUMU's hosted apps
(its docs/HOSTED_APPS_PLAN.md §2). The engine is WAMR's fast interpreter
(Apache-2.0 with the LLVM exception), and on macOS and Linux also its AOT
loader for a module compiled ahead of time ("AOT" below); the API is small enough that a WASM
interpreter written in Rae (docs/raepack-v2-and-packages.md §11) can replace it
behind the same functions.

```rae
var module: WasmModule = wasmLoad(bytes: bytes)                 # nothing runs
var instance: WasmInstance = wasmInstantiate(module: module, exposed: wasiMinimalCapabilities(), granted: { "log", "clock" }, limits: limits)
let values: List(WasmValue) = values, let error: WasmError = error = wasmCall(MyHost, host: host, instance: instance, name: "add", args: { wasmI64(value: 40), wasmI64(value: 2) }, timeoutMs: 1000)
wasmDestroy(instance: instance)
wasmUnload(module: module)
```

- **Capabilities, deny by default** (docs/wasm-interfaces.md §4). A
  `WasmCapability { name, imports }` is a named set of imports
  (`"module.name"`) that the host defines. `wasmLoad` lists a module's imports
  (`module.imports`: kind, module and field name, parameter and result kinds)
  and its requests (the `rae.interface` section's `requests`; a module
  without the section, not built by Rae, requests every exposed capability).
  `wasmInstantiate(module, exposed, granted, limits)` checks, before anything
  runs:
  - every request is exposed, else `requestNotExposed`;
  - every grant was requested, else `grantNotRequested` (a request never
    grants: an edited section gains nothing the host did not grant);
  - every import is a function in a requested capability, else
    `importRefused`, naming them all.

  `runtime` is granted whenever it is exposed. The imports of a capability
  that was requested but not granted still link, so the module loads, and
  `wasmCall` answers a call to one with the trap
  `capability <name> is not granted`. The host's `wasmHostCall` never sees
  that call.
- **Host functions are Rae.** `wasmCall(H, host, ...)` answers each import the
  module calls by calling `wasmHostCall(host: mod H, instance: mod WasmInstance,
  call: view WasmHostCall) ret WasmHostAnswer`, which the program writes for its
  own host type `H` (the way lib/net/ecs's frame calls a router's `route`).
  The answer is the results (`wasmAnswer`), nothing (`wasmAnswerNothing`) or a
  trap (`wasmTrap(message)`). A host function may read and write the
  instance's memory.
- **Values**: `WasmValue { kind, integer, real }` (`wasmI32`, `wasmI64`,
  `wasmF32`, `wasmF64`); an argument of another kind is converted to the one
  the export takes.
- **Limits** (`WasmLimits`): the WASM stack, a host-managed heap (0 for a
  module that brings its own allocator) and the linear memory's cap in 64 KiB
  pages: a `memory.grow` past it fails (-1) instead of taking memory.
- **Time**: a call running past `timeoutMs` is stopped and answers
  `timedOut`; `wasmStop(instanceHandle)` stops a running call from any thread
  (a watchdog), answering `trap` ("terminated by user").
- **Errors are values** (`WasmError { kind, message }`): `load`,
  `importRefused`, `instantiate`, `noSuchFunction`, `wrongArguments`, `busy`,
  `trap` (with WAMR's message, e.g. "integer divide by zero"), `timedOut`,
  `memory`, `unsupported` (no engine on this platform: the web, Windows). A
  trap leaves the instance usable.
- **Memory**: `wasmMemorySize`, `wasmMemoryRead` (none outside it),
  `wasmMemoryWrite` (false outside it), `wasmMemoryReadInt` /
  `wasmMemoryWriteInt` (little-endian 4 or 8 bytes).
- **WASI**: `wasm/WasiMinimal` answers the WASI functions a module built by
  `rae build --target wasm` imports (docs/wasm-modules.md) with nothing behind
  them: stdout / stderr text collected in a `WasiOutput` for the host's log,
  the real clock and random bytes, no environment, no arguments, EBADF for
  every file, `proc_exit` a trap. `wasiMinimalCapabilities()` is the
  standard set over it: `runtime` (the calls with no authority), `log`
  (`fd_write`), `clock` (`clock_time_get`, `clock_res_get`) and `random`
  (`random_get`). Expose it, grant the names a module may use, and call
  `wasiMinimalAnswer` from `wasmHostCall`. (`wasm/WasmMemory` reads and
  writes the little-endian integers WASI's pointer arguments need.)

## Direct calls and memory views: `wasm/WasmDirect`

`wasmCall` runs a call on the instance's worker thread so that the program's
host (`wasmHostCall`, Rae) can answer each import while the call waits: a
hand-off each way, about 4 µs an empty call on an M1 Max. A program that calls
a module once a frame, with the frame's input and output as bytes in memory
(SUMU's hosted apps), needs no host of its own during the call:

```rae
let values: List(WasmValue) = values, let error: WasmError = error = wasmCallDirect(instance: instance, name: "frame", args: args)
let log: String = wasmTakeLog(instance: instance)      # what it wrote to stdout and stderr
if let vertices: WasmMemoryView = wasmMemoryView(instance: instance, address: address, length: bytes) {
  let x: opt Float = wasmViewFloat32(memoryView: vertices, offset: 0)   # read in place
  # vertices.pointer: the native address, for a GPU upload (writeBufferFromPtr)
}
```

- **`wasmCallDirect(instance, name, args)`** runs the export on the calling
  thread: one WAMR call, no worker, no host type. lib/wasm answers the
  minimal WASI itself, with the answers `wasm/WasiMinimal` gives through
  `wasmCall`: `fd_write` to stdout and stderr collected on the instance
  (`wasmTakeLog`), the clock `nowNs` reads, the system's random bytes, empty
  arguments and environment, EBADF for another file call, ENOTSUP for
  another WASI call, `proc_exit` a trap (the table is `wasmDirectAnswerCode`;
  keep it and `wasiMinimalAnswer` the same). An import of a capability that
  was requested but not granted traps as in `wasmCall`; any other import (the
  program's own) traps with `<module>.<name> needs the program's host`: call
  that export with `wasmCall`. There is no time limit of its own;
  `wasmStop(instance.handle)` from another thread still stops it. A direct
  call while a `wasmCall` runs on the instance answers `busy`.
- **The cost** (case 1758, M1 Max, the best average of 20 rounds): a crossing
  in (an empty direct call) about 0.42 µs, a crossing out (what one WASI
  import adds) about 0.07 µs; an empty `wasmCall` about 4 µs. Most of the
  crossing in is WAMR's own call into its interpreter; the glue keeps the
  last export's lookup and lib/wasm the export name's C text, so a call made
  over and over does neither again.
- **An export called over and over** (a host's `guestInbox` and `guestFrame`
  each frame) is looked up once, `wasmExportNamed(name)`, and called with
  `wasmCallExport(instance, wasmExport, args)` (since 0.4.360): the same call
  as `wasmCallDirect`, answering the first result as an Int and the error,
  with no list of results and no C text made, so a frame's calls allocate
  nothing (`wasmCallDirect` keeps only the last name's C text, and a list of
  results is made each call). Case 1758 measures the crossings on it: an
  empty call about 0.45 µs, against 0.49 µs for `wasmCallDirect` by name.
- **`wasmMemoryView(instance, address, length)`** lends a range of the
  memory in place, bounds-checked (none outside the memory): its native
  `pointer` and `wasmViewByte`, `wasmViewInt32`, `wasmViewInt64`,
  `wasmViewFloat32`, `wasmViewFloat64` at a byte offset (none past its end).
  No copy is made. A view is valid until the next call into the instance: a
  call may grow the memory, which moves it.
- In the glue, the trampoline of a direct call answers the import on the
  calling thread from a table lib/wasm sets on the instance before its first
  direct call (`rae_wasm_direct_answer`); a direct call keeps its own WAMR
  execution environment for the thread that made it.

## Typed calls: `wasm/WasmInterface`

A module built by `rae build --target wasm` describes its exports in its
`rae.interface` section (docs/wasm-modules.md). A host built from the same Rae
types (a package both import, as `tests/wasmFrames` is for the check below)
checks an export once and then calls it with encoded values
(docs/wasm-interfaces.md §3, §5):

```rae
if let mismatch: WasmError = wasmCheckExport(
  module: module
  name: "summarize"
  params: { binarySchemaText(AppFrameIn) }
  result: binarySchemaText(AppFrameOut)
) {
  log(mismatch.message)      # interfaceMismatch: both descriptions, which part differs
}
let replyBytes: List(UInt8) = bytes, let replyError: WasmError = error = wasmCallEncoded(Host, host: host, instance: instance, name: "summarize", input: frame.toBinary(), timeoutMs: 200)
if let out: AppFrameOut = AppFrameOut.fromBinary(bytes: replyBytes) { ... }
```

- `wasmLoad` reads the section from the module's bytes (in Rae: the sections
  are an id byte, a LEB128 size and the contents; this WAMR build answers no
  custom sections) into `module.interfaceText`. `wasmModuleInterface(module)`
  parses it into a `WasmInterface` (version, each export's params and result
  as name / description / hash, the requests), none when there is none.
- `wasmCheckExport` answers none when the export takes exactly those types
  (`""` as `result` for none). Otherwise it answers an `interfaceMismatch`
  that names the export, the parameter and both descriptions. A module
  without the section, or without that export, is a mismatch too.
- `wasmCallEncoded(H, host, instance, name, input, timeoutMs)` allocates
  memory in the module (`raeModuleAlloc`), writes the bytes, calls the export
  with their address and length, reads the result and frees both
  (`raeModuleFree`). A failed step answers its error and empty bytes. A value
  the module cannot decode traps (docs/wasm-modules.md) and comes back as a
  `trap` error.

### Typed host imports

A module's typed host import (`imports: "game.describe"` in its pack,
docs/wasm-modules.md) calls the host as `rae.describe`. The host exposes it as
a capability (`WasmCapability { name: "game", imports: { "rae.describe" } }`)
and answers it in `wasmHostCall` with typed helpers:

```rae
if call.module is "rae" and call.name is "describe" {
  if let command: Command = wasmCallValue(Command, instance: instance, call: call, at: 0) {
    ret wasmAnswerValue(Command, instance: instance, call: call, value: describeCommand(command: command))
  }
  ret wasmTrap(message: "describe: the command does not decode")
}
```

An argument's position `at` counts the raw arguments: one per scalar, two
(the address and length) per String or value. `wasmAnswerValue` writes the
encoded answer into the module's buffer. When it does not fit, it keeps the
answer on the instance (`pendingAnswer`), and lib/wasm answers the module's
`rae.raeTakeAnswer` with it, never the host.

## Files: one folder, read only

A module that reads files (a hosted guest's assets) gets them through WASI's file calls, which
lib/wasm answers, on direct calls (`wasm/WasmDirect`) and on wasmCall's worker alike, inside ONE
folder the host grants:
`wasmGrantFolder(instance, folder)`, with the capability `files` (path_open, path_filestat_get,
fd_filestat_get, fd_fdstat_set_flags) granted too. The module sees the folder as its preopened
`.` (fd 3) and opens paths relative to it. A path's parts are resolved by name first (`.` is
nothing, `..` takes back the part before it: `fonts/../scenes/x` is `scenes/x`, as a package's own
paths have them); an absolute path, a `..` that would leave the folder, or a path whose real
location (links followed) is outside the folder is refused (ENOTCAPABLE), and so is anything that
writes (create, truncate, append, sync). fd_read, fd_seek, fd_close and the stats work on what it
opened (32 files at once). Without a folder the calls answer EBADF (no such file) on both paths.
One implementation answers both: the glue's (tools/wamr/rae_wasm_glue.c rae_wasm_answer_file), on
the thread the call runs on, before the program's host would see the call; wasmGrantFolder gives
the instance the answer table it reads. Case 1760 (on the TSan gate): a module that calls WASI's
file functions itself reads a granted file on both paths (also through a `..` that stays inside)
and is refused a `..` out of the folder, an absolute path, a
link out of its folder and a create, and traps when `files` was requested but not granted.

## AOT: modules compiled ahead of time

`rae build --target wasm --aot <cpu>` writes `<name>.<cpu>.aot` next to the
module's `.wasm` (docs/wasm-modules.md "AOT"). `wasmLoad` takes its bytes as
it takes a `.wasm`'s and tells them apart by their first four bytes
(`wasm/WasmAot` `wasmIsAot`); the instance, grants, `wasmCall`,
`wasmCallDirect`, memory views and the interface checks are the same, and so
are the answers (wasm-module-check runs one host on both). The program's own
code is unchanged: the same frame is about 1.1 times native instead of about
19 times in the interpreter.

- **Executable memory.** WAMR maps an AOT module's code executable; on
  macOS arm64 with `MAP_JIT`, switching the thread between writing it and
  running it (`pthread_jit_write_protect_np`). A program signed with the
  hardened runtime needs the entitlement
  `com.apple.security.cs.allow-jit`; an unsigned or ad-hoc signed one (a
  `rae run`, a dev build) needs nothing.
- **Bounds checks.** wamrc's default on a 64-bit CPU: the module's memory is
  reserved with guard pages and an access outside it faults into a trap,
  so loads and stores carry no checks of their own. Kept on numbers
  (0.4.277): a hosted guest decoding a 3.6 MB PNG takes 75 ms so, 94 ms
  with wamrc's own checks (`--bounds-checks=1`), 1144 ms in the interpreter.
  WAMR's signal handler that turns the fault into a trap is installed once a
  thread; `tools/wamr/signal-handler-once.patch` keeps the handler that was
  there before the first install as the one it passes other faults to (WAMR
  2.4.5 kept its own on the second thread, so a crash in the host recursed
  in it and the process hung).
- **arm64: x18 is not used.** wamrc makes ELF code for a Linux triple
  (`aarch64v8-pc-linux-gnu`), where x18 is an ordinary register; Apple's
  systems reserve it and may clear it at any moment. `rae build --aot arm64`
  passes `--cpu=generic --cpu-features=+reserve-x18` (no slower in the
  measurements above). Before 0.4.277 an AOT build lost values at random: a
  lib/ui guest's font PNG failed its CRC or its Huffman trees in most runs,
  and with wamrc's own bounds checks it trapped "out of bounds memory
  access". hosted-check decodes that PNG on AOT 20 times in a row.
- **Where.** `tools/wamr/build.sh` builds the host library (macOS, Linux)
  with the AOT loader; the iOS libraries stay interpreter-only, and an `.aot`
  given to them fails `wasmLoad` with a message that says so.
- **Its interface.** The `.aot` keeps the module's `rae.interface`
  section; for an AOT module `WasmModule.interfaceText` comes from what WAMR
  kept (`rae_wasm_section_length`, `rae_wasm_section_copy`), for a `.wasm`
  from its bytes as before.
- **WAMR's LLVM JIT** was not tried again: it stopped with SIGTRAP at start
  in SUMU's spike, and AOT gives the same code without compiling at run time.

## How it runs

Rae cannot hand C a function to call, so a host function cannot be a C
callback. Instead each instance has a worker thread that runs its calls, and
every granted import is one C trampoline: it posts the host call (which
import, its arguments) and waits; the Rae caller, waiting in `wasmCall`,
answers it, and the call goes on. The same wait is the watchdog. A module is
loaded once to list its imports; after the grant check the trampoline is
registered for the granted ones and the module is loaded again, so they link.

The glue is `tools/wamr/rae_wasm_glue.c` (prototypes in
`compiler/runtime/runtime_wasm_embed.h`, the module's `cheader`); platform
reason: WAMR is a C library used as a library. `tools/wamr/pin` pins
WAMR-2.4.5; `tools/wamr/build.sh` clones it into `~/.cache/rae/wamr` and builds
`librae_wamr.a` (fast interpreter, no JIT, no libc of its own, the thread
manager for terminate) for this machine with the AOT loader, and for iPhone
and the iOS simulator without it, with software bound checks there (since 0.4.327: WAMR's
hardware bound check reserves 8 GB of address space for every module memory, which iOS refuses,
so no module could be instantiated on a device).
`make setup` builds it. The compiler links it only into a program whose C
includes the glue header; `tools/ios/gen-ios.sh` links the iOS build into an
app that does (the device's or the simulator's library by SDK).

The library is linked only when it was built from this checkout's glue. `build.sh` keeps a copy of
the files it built from in `<install>/builtFrom` (the glue, its header, `CMakeLists.txt`, the
pin and WAMR's patches), and `rae` (when it links), `gen-ios.sh` and the TSan gate compare them with the checkout's
(`tools/wamr/check-install.sh`). When one differs, or the install has no `builtFrom` (built before
0.4.274), they stop with "WAMR's glue changed: run tools/wamr/build.sh" (with `RAE_WAMR=<install>`
in front when it is not the default one). A library built from older glue links and runs but answers
as the old glue did: case 1760 failed that way after 0.4.271 changed how `..` is resolved.
`compiler/tools/wasm-module-check.sh` checks that such a library is refused.

### WAMR's patches

`tools/wamr/*.patch` are Rae's changes to the pinned release, applied by `build.sh` to a clean
checkout of it before each build (the shared toolchain build's hash covers `tools/wamr`, so a new
patch makes a new build). Each says at its top what it fixes; offer it upstream.

- `signal-handler-once.patch` (0.4.277): os_thread_signal_init keeps the SIGSEGV and SIGBUS
  handlers from before WAMR's first install, not its own from an earlier thread.

## Checks

- Case 1302 runs an 823-byte module that imports one function per standard
  capability and requests only `log` (`ModuleSource.txt`, its bytes inline):
  the imports no request covers are refused by name. With its section edited
  to request all three and only `log` granted, `say` writes, while the clock
  and random calls trap in lib/wasm unseen by the host. Granting `clock`
  makes the clock answer. A grant that was not requested and a request this
  host does not expose are refused. It is on the TSan gate.
- Case 1292 runs a 391-byte module (`ModuleSource.txt`, compiled with wasi-sdk,
  its bytes inline as hex): an import no exposed capability covers refused by name, `i64` /
  `i32` / `f64` / `f32` values, a Rae host function, text through memory, a trap
  and the instance after it, the memory cap, a time limit and a watchdog
  thread. It is on the TSan gate.
- `compiler/tools/wasm-module-check.sh` also runs the module
  `rae build --target wasm` makes in a Rae host (`compiler/tests/wasmEmbedHost`):
  refused on a host that exposes nothing, then `_initialize`, `add` and a Unicode `greet`
  through the module ABI with the minimal WASI. Built from the same frame
  types (`compiler/tests/wasmFrames`), the host checks `summarize` and runs
  1000 `AppFrameIn -> AppFrameOut` frames in bounded memory. It answers the
  module's typed import `rae.describe` (a Command in and out, and once with a
  3000-byte answer that takes the fetch path). With `game` not granted, the
  call traps and the host's function never runs. A module built
  from an `AppFrameIn` with one field more is refused by `wasmCheckExport`
  before any call.
- Case 1756 (on the TSan gate) makes direct calls: the minimal WASI answered
  on the calling thread (the log taken, the clock, random bytes), the
  program's own import refused there and answered by `wasmCall` on the same
  instance, a direct call after it. Case 1757 reads 1,000 floats a module
  wrote, in place through a view, refuses reads past it and views outside
  the memory, and sees a second view lend the same address. Case 1758 holds
  the cost: a crossing in and a crossing out each under 0.5 µs, a direct
  call under a fifth of `wasmCall`'s.
- An iPhone build of case 1292's program (gen-ios, xcodebuild for iphoneos
  without signing) links WAMR's iOS library, and checks/wasmInstantiate instantiates its module
  and calls it on a device (`run-ios.sh checks/wasmInstantiate`; an iPhone 15 Pro, iOS 27.2.1,
  0.4.327).
