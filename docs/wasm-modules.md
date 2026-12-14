# WASM modules: Rae code a host embeds

`rae build --target wasm` builds a **module** when the project's `.raepack`
has a `wasm` target with `exports`: a WASI reactor (no `main`, an
`_initialize` the host calls once) that exports the listed Rae functions by
their names, with the Rae runtime inside. Without `exports` the same command
builds the browser program it always did (Emscripten). SUMU's hosted apps are
such modules (its docs/HOSTED_APPS_PLAN.md §4).

```
pack Module {
  format: "raepack"
  version: 1
  defaultTarget: wasm
  targets: {
    target wasm: {
      label: "Module"
      entry: "Main.rae"
      exports: "add, greet"
      requests: "log, clock"
      sources: { source: { path: "." emit: compiled } }
    }
  }
}
```

```sh
rae build --target wasm --project . --out build/module.wasm Main.rae
```

`requests` names the capabilities the module asks a host for
(docs/wasm-interfaces.md §4): `log` (`fd_write`), `clock`, `random`, and
`runtime`, which is always included. Every module the Rae runtime is in
imports `fd_write` and `clock_time_get`, so it requests at least
`log, clock`. After the link the build reads the module's imports, and an
import no request covers fails the build, naming it and the capability to add
(`wasi_snapshot_preview1.clock_time_get: add \`clock\` to the requests`). The
requests are written into the `rae.interface` section. A request grants
nothing; the host decides.

`imports: "game.describe"` makes the `extern` function `describe` a typed
host import: the WASM import `rae.describe`, in the capability `game` (which
`requests` must name). The compiler writes the extern's C function, which
encodes the arguments like an export's, calls the import and decodes the
answer (docs/wasm-interfaces.md §6). A non-scalar parameter must be `view`.
A String or value answer arrives in a 1 KiB buffer passed as the last two
arguments (address, capacity). The import answers the length, or minus the
length when it did not fit; the module then calls
`rae.raeTakeAnswer(address)` for it.

It is built with wasi-sdk (`$WASI_SDK`, default `~/.local/wasi-sdk`):
`clang --target=wasm32-wasip1 -mexec-model=reactor`. There is no
`--allow-undefined`: a symbol the code uses and nothing defines fails the
build instead of turning into a host import, so the module imports only WASI
(`wasi_snapshot_preview1`: what wasi-libc's start-up and the runtime use, the
clock, `fd_write`, the environment, `proc_exit`).

## The ABI

Each export is a wrapper the compiler writes (`compiler/src/c_module_exports.c`)
around the Rae function, exported under the function's name:

| Rae | WASM |
|---|---|
| `Int` | `i64` |
| `Float` / `Float64` | `f32` / `f64` |
| `Bool` | `i32` (0 / 1) |
| `view String` parameter | two `i32`: the address and byte length of UTF-8 the host wrote into the module's memory; read only during the call |
| `String` result | one `i64`: the address in the high 32 bits, the length in the low 32; the host reads the bytes, then frees the address |
| struct, `List`, `opt` or enum parameter (`view` or `copy`) | two `i32`: the address and length of its binary encoding (docs/wasm-interfaces.md §2) the host wrote into the module's memory; a value that does not decode traps, and stderr names the export and the parameter |
| struct, `List`, `opt` or enum result | one `i64` like a `String` result, over the value's encoding |
| no result | nothing |

Two more exports: `raeModuleAlloc(size) -> address` (memory the host fills
with a String argument) and `raeModuleFree(address)` (for that memory and for
every String result). Every call first sets the runtime up once (what `main`
does for a program) and leaves the String pool as it found it. A String
parameter must be `view`. A `view` value is freed after the call; a `copy`
value belongs to the function, which drops it. A `mod` parameter, and a type
that cannot cross (a `Ptr` inside, a `Buffer`), are refused at build time,
naming the export and the field.

## The `rae.interface` section

The module carries a custom section `rae.interface`. It is JSON (version 1),
and a host reads it without running anything (in Node:
`WebAssembly.Module.customSections(module, "rae.interface")`):

    {"version":1,"exports":[{"name":"summarize",
      "params":[{"name":"frame","type":"FrameIn{...}","hash":"f3f860edd7d6da6c"}],
      "result":{"type":"FrameOut{...}","hash":"1abfc0bf6ffc787e"}}, ...],
     "requests":[]}

`type` is the value's canonical description and `hash` its FNV-1a hash as 16
hex digits, the same as `binarySchemaText` / `binarySchemaHash` in Rae
(docs/wasm-interfaces.md §3). `requests` is empty until capabilities land.
The section is written with an assembler `.section .custom_section.` directive
(a C `section` attribute would leave it a data segment).

## The check

`compiler/tools/wasm-module-check.sh` (one pre-suite case of every full run,
`make wasm-module-check` alone) builds `compiler/tests/wasmModule` and runs
`host.mjs` under Node: only WASI imports, the exports present and no
`main`/`_start`, `add`, `greet` with a Unicode name and an empty result, 2000
calls in bounded memory; then a pack exporting a missing function and one
exporting a `List` parameter must fail with a diagnostic. With wamrc it also
builds the module with `--aot` for this machine's CPU and runs it in the same
Rae host, which must print the same answers as interpreted. It skips without
wasi-sdk or Node.

`compiler/tools/wasm_build.sh` still builds whole WASI programs (a `_start`
that runs `main`).

## AOT: the module compiled ahead of time

`rae build --target wasm --aot <cpu> --out m.wasm` also writes `m.<cpu>.aot`
next to it: the same module compiled to that CPU's machine code by WAMR's
`wamrc` (`arm64` or `x86_64`; no WASM SIMD, which Rae's modules do not use;
on arm64 x18 left alone, which Apple's systems reserve: docs/wasm-embedding.md
"AOT").
lib/wasm's `wasmLoad` takes either file (docs/wasm-embedding.md "AOT"); the
`.aot` keeps the module's `rae.interface` (`--emit-custom-sections`), so
typed calls check it the same way.

- **Speed.** SUMU's game host spike (a frame of 300 tweened sprites and 20
  labels as 14,000 floats; its docs/GAME_HOST_PLAN.md) takes 12 µs natively
  and 12–14 µs as this `.aot` through lib/wasm on an M1 Max, against 231 µs
  in WAMR's fast interpreter: about 1.1 times native.
- **wamrc** is a build tool, never shipped: `./rae toolchain deps wamrc`
  (a toolchain's shared build) or `tools/wamr/build-wamrc.sh` (into
  `~/.cache/rae/wamrc`; `RAE_WAMRC` points the compiler elsewhere). It builds
  the pinned WAMR's `wamr-compiler` in seconds against an LLVM 18 that is
  already built (`brew install llvm@18`, `llvm-18-dev`, or `RAE_LLVM`). WAMR's
  own prebuilt wamrc is not used: its release has none for arm64 macOS, and
  its x86_64 one loads Homebrew's Intel zstd from `/usr/local`.
- **Built without WAMR's native libraries** (libc-wasi, pthread,
  wasi-threads). A wamrc that has them compiles a WASI call as a direct call
  in WAMR's plain native convention, which lib/wasm does not answer (it
  answers every import through one raw trampoline): the program would get an
  unidentified import. The script marks its build `raw-imports` and the
  compiler refuses any other wamrc. libc-builtin stays, since WAMR 2.4.5's
  wamr-compiler does not build without it; it covers only the module `env`,
  which the import check above never lets a Rae module import.
- **An `.aot` is native code for one CPU and one WAMR version.** Rebuild it
  when the pin in `tools/wamr/pin` moves. It is as trusted as a native
  library: WAMR's AOT loader checks its format, not what its code does.

## The stack

A C program in WASM keeps its stack in its linear memory, and wasi-sdk links a 64 KB one by
default: a program whose calls went a little deeper (a frame grew by a few fields) wrote past it
and stopped with "RuntimeError: memory access out of bounds" in some function that had nothing
to do with it. Since Rae 0.4.29 every WASM build gets a stack of a native build's order:

| build | stack | where |
|---|---|---|
| a program, `compiler/tools/wasm_build.sh` (wasip1, and the threads target with `WASM_THREADS=1`) | 8 MB, `RAE_WASM_STACK_BYTES` to change it | `-Wl,-z,stack-size` |
| the browser, `rae build --target wasm` (Emscripten) | 8 MB | `-sSTACK_SIZE`, as before |
| a module, `rae build` of a WASM module (reactor) | 1 MB | `-Wl,-z,stack-size`; a host caps a module's memory |
| WAMR's own stack for an instance (lib/wasm `wasmDefaultLimits`) | 1 MB | `WasmLimits.stackBytes` (was 64 KB) |

The main thread of a native build has 8 MB on the Mac and 1 MB or more on an iPhone's threads.
With the threads target, a spawned thread's stack is the pthread default, not this one.
`compiler/tools/wasm-stack-check.sh` (one pre-suite case, `make -C compiler wasm-stack-check`)
builds `compiler/tests/wasmStack` (about 400 KB of stack in 2,000 calls), runs it under Node, and
checks that the same program with a 64 KB stack still runs out, so the check stays meaningful.

