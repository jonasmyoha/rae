# Compiling the generated C in several files: an experiment

**Dev builds do it since 0.4.181, release builds with ThinLTO since 0.4.183** (see "In the compiler" and
"Release builds" at the end).

A program's C is one file, so the C compiler uses one core. This experiment (2026-11-29, Rae
0.4.180, a 10-core Mac) split the C of 106_mobile_ui (294 097 lines) and 136_walker_character
(454 990 lines) into 2, 4 and 8 files, and into one file per module. It compiled the files in
parallel and measured three things: the build, the binary, and the speed of the result. Nothing of
it ships. The numbers are below, then the recommendation.

The machine was busy with another project's build (load 6 to 20), so the times are rough. Each
build ran once; the run times are the best of 3 runs. The relations between the numbers repeated
across runs; the exact values did not.

## How the C was split

`tools/split-generated-c.py <out.c> <count|modules> <dir>` writes a header `split.h` and
`part000.c`, `part001.c`, ... Each part includes the header and nothing else.

- **The header** holds everything at file scope that is not a function body, in its order: the
  includes, types, prototypes, module values and preprocessor lines. A module value stays `static`,
  so every file has its own copy. That is safe because no Rae module value is ever written (none of
  the 1 868 in 106 or the 2 804 in 136 is assigned).
- **Function bodies** move to the parts. A body inside an `#if`, or an `inline` one, stays in the
  header as `static`.
- **`static` is dropped only where it must be.** A function that another part calls loses `static`,
  in its body and in its prototypes. One that only its own part calls (or nothing calls) keeps it.
  Dropping `static` from every function was tried first. It was worse in every way. The C compiler
  can no longer drop the generated helpers that nothing calls, as it does in one file. So 2 files
  took 45 s at -O2 instead of 26 s for one, and the binaries grew from 2.5 MB to 8 to 10 MB. Of
  106's 15 534 functions, 4 311 are called from another file when it is cut in 4.
- **Calls the text does not show.** The runtime headers' macros call some generated functions:
  `rae_ext_rae_str` dispatches to `rae_text_*`, and `RAE_INT_STR_DISPATCH` builds the names
  `rae_str_<width>_value` by token pasting. These count as called from outside.
- **`runtime_emoji.h` defines a function that is not `static`**, so it is included in the first
  part only.
- **Counts** cut the bodies into runs of equal size, in file order. **`modules`** gives each Rae
  file its own part. A function's Rae file is the `#line` before it (from the dev C,
  docs/rae-lines-in-c.md). The compiler's own code has no Rae line (drops, copies, thunks, JSON
  helpers: 4.6 MB in 106), so it goes in pieces of about 300 KB. Generic instances follow their
  generic's file: 106's `lib/ecs/ComponentTable.rae` part is 2.1 MB and `lib/core/List.rae` 1.6 MB.

The split programs ran like the normal builds. 106 printed the same lines. 136 printed the same
lines, apart from timing-dependent pipeline messages. Every physics scene gave the same checksum.

## Build time and size

Each build compiled its files 10 at a time, then linked them with the cached runtime object. The
dev build is `-O0 -g` and the release build is `-O2` with the release inline threshold. The
emitted C was the same as `rae run` compiles. Times are the compile plus the link; for ThinLTO or
full LTO the link is the second number.

| 106_mobile_ui | 1 file | 2 files | 4 files | 8 files |
|---|---|---|---|---|
| dev (-O0 -g) | 4.5 s | 2.8 s | 1.7 s | **1.3 s** |
| release (-O2) | 22.9 s | 11.5 s | 6.7 s | **4.1 s** |
| release, ThinLTO | 14.2 + 13.2 s | 6.7 + 9.9 s | 3.9 + 7.1 s | 2.4 + 4.8 s |
| release, full LTO | 15.9 + 11.1 s | | | 2.5 + 12.5 s |
| binary, release | 2.49 MB | 2.96 MB | 3.12 MB | 3.42 MB |
| binary, ThinLTO | 2.30 MB | 2.41 MB | 2.51 MB | 2.53 MB |

| 136_walker_character | 1 file | 2 files | 4 files | 8 files |
|---|---|---|---|---|
| dev (-O0 -g) | 7.4 s | 4.8 s | 2.7 s | **2.0 s** |
| release (-O2) | 38.1 s (36.0 s again) | 21.5 s | **9.2 s** (8.9 s) | 13.6 s (13.1 s) |
| release, ThinLTO | 24.1 + 21.5 s | 12.5 + 18.3 s | 5.2 + 11.9 s | 7.1 + 7.1 s |
| release, full LTO | 24.3 + 17.6 s | | | 8.1 + 21.5 s |
| binary, release | 6.28 MB | 6.72 MB | 7.07 MB | 8.96 MB |
| binary, ThinLTO | 5.90 MB | 6.09 MB | 6.26 MB | 6.32 MB |

- Compiling one file takes longer than its size says. 22.9 s for one file of 106 becomes 4.1 s on
  8 cores. That is 5.6 times faster with 8 times the cores, plus less work per file.
- **Equal bytes are not equal compile time.** 136's first part of 8 holds the generated JSON
  helpers (`rae_fromJsonAt_*`, `rae_toJson_*`) and takes 13.0 s alone; the other parts take 1.3 to
  5.2 s. So 136's 8 files built slower than 4. A real split needs to balance by cost (by functions,
  or by the last build's measured times), not by bytes.
- A split binary without LTO is bigger: each file keeps its own copies of the module values and the
  header's `static` functions, and fewer helpers are dropped. ThinLTO brings it back close to one
  file.
- The physics benchmark (`benchmarks/physics/rae`, 91 314 lines) builds in 6.5 s as one file, 2.3 s
  as 4 and 3.3 s as 8 (3.7 s with ThinLTO).

## Speed of the result

**Physics** (`benchmarks/physics/rae`, one worker, ms per step, best of 3 runs; the last three
columns best of 1 or 2):

| scene | 1 file | 4 files | 8 files | 8, ThinLTO | 8, ThinLTO import 1000 | 8, full LTO | 8, small in header |
|---|---|---|---|---|---|---|---|
| large_pyramid | 12.7 | 57.8 | 59.3 | 46.7 | 27.2 | 13.2 | 18.0 |
| many_pyramids | 25.1 | 110.3 | 113.3 | 89.1 | 51.0 | 25.8 | 35.2 |
| joint_grid | 13.4 | 31.4 | 31.6 | 14.7 | 14.5 | 17.2 | 18.5 |
| convex_pile | 16.8 | 43.8 | 44.2 | 33.6 | 28.9 | 18.0 | 23.7 |
| rain | 6.0 | 12.5 | 12.4 | 6.8 | 6.4 | 6.8 | 7.5 |

- Without LTO the physics is **2 to 4.6 times slower**.
- A profile of the 8-file ThinLTO binary has `rae_Float4_mul`, `add` and `sub` at the top. These
  are one-line wrappers of `rae_f4_*`, and one file inlines them everywhere. ThinLTO did not import
  them across files. Raising its import limit (`-import-instr-limit=1000`) halved the loss but did
  not remove it. Passing the inline threshold to the LTO link changed nothing.
- Full LTO brings the physics back: within 5 % of one file on four scenes; joint_grid was 28 %
  slower in its single run.
- Keeping bodies under 600 bytes in the header as `static` (every file has its own copy to inline,
  `--small=600`) leaves it 1.25 to 1.45 times slower.

**Frames** (136, `RAE_FRAME_TIMING`, 600 headless frames, the best 120-frame average of the CPU's
own work, 3 runs each):

| 1 file | 4 files | 8 files | 8, ThinLTO | 8, full LTO |
|---|---|---|---|---|
| 4.1 ms | 6.4 ms | 6.5 ms | 4.2 ms | 4.2 ms |

Here ThinLTO is enough. 106's idle headless frames cost the same CPU either way (2.83 s user for 600
frames). They exercise too little code to tell.

## The rebuild after one module's edit (files follow modules)

The test built everything once with one file per module: 350 parts for 106 and 633 for 136. Then
it compiled one module's file again and linked. A body edit leaves the header alone, so only that
file changes.

| | full build | edit HistoryIo.rae / WalkerApp.rae | edit LayoutSystem.rae |
|---|---|---|---|
| 106, dev | 13.4 s | 0.25 + 0.14 s | 0.22 + 0.13 s |
| 106, release | 15.2 s | 0.43 + 0.14 s | 0.24 + 0.13 s |
| 106, release, ThinLTO (cached) | 17.7 s | 0.30 + 5.1 s | 0.22 + 4.9 s |
| 136, dev | 31.2 s | 0.33 + 0.15 s | 0.31 + 0.15 s |
| 136, release | 35.3 s | 0.41 + 0.14 s | 0.33 + 0.15 s |
| 136, release, ThinLTO (cached) | 42.0 s | 0.34 + 10.6 s | 0.30 + 10.6 s |

- After an edit, one file per module rebuilds in **under half a second**.
- The full build is slower than with 8 files: 13.4 s against 1.3 s for 106 in dev. Every one of the
  350 files parses the same 39 000-line header. A precompiled header, or grouping modules into 16 to
  32 files, is what would make both fast.
- The ThinLTO link stays 5 to 11 s even with its cache.
- Two things still stand in the way:
  - The emit (1.7 to 4.7 s on these programs) is not incremental yet, so it would be most of a
    rebuild.
  - The emitted C must stay the same outside the edited module. Today an edit can renumber
    temporaries, string pools or instances elsewhere. That was not measured: the test touched the
    file without changing it.

## Recommendation

- **Dev builds: yes.** Splitting into about 8 files cuts the C compile of `rae run --debug` from
  4.5 s to 1.3 s on 106 and from 7.4 s to 2.0 s on 136. The speed of a dev binary does not matter
  at -O0. The work:
  - the backend writes the header and the parts itself; it knows which functions another part
    calls, which the script had to guess;
  - compile the parts in parallel and cache each part's object by its text;
  - balance the parts by cost, not bytes.
- **Release builds: not yet.**
  - Without LTO the physics runs 2 to 4.6 times slower, and 136's frame CPU takes 56 % longer.
  - ThinLTO keeps the frames fast but not the physics, because the small Float4 helpers are not
    imported.
  - Full LTO keeps both, but saves less: 106 builds in 15.0 s against 22.9 s, 136 in 29.6 s against
    38.1 s.
  - Release splitting is worth doing once ThinLTO inlines the small helpers. Two ways to try: emit
    the one-line wrappers (Float4/Vec3 operations) as `static inline` in the header, or find why
    ThinLTO does not import them. Then 8 ThinLTO files would build 106 in about 7 s and 136 in about
    14 s.
- **Files that follow modules** pay off only with a precompiled header (or modules grouped into a
  few dozen files) and an emit that leaves other modules' C unchanged. That comes after the dev
  split.

## In the compiler (dev builds, 0.4.181)

A dev build (`rae run --debug`, `--profile dev`) whose C is at least 2 MB is compiled in several
files (`compiler/src/c_split.c`, called from `gcc_link_c_to_binary`). The backend still writes one C
file: it is the input of the split and of the link step's include checks. Beside it the split writes
`<c>.h` and `<c>.<k>.c`. The parts are compiled at once, one process each, then linked with the
runtime object. `dsymutil` writes the `.dSYM` from the objects before they are deleted: clang did
that itself when it compiled and linked in one command.

- What stays in the header, `static`:
  - a body inside a preprocessor conditional;
  - an `inline` body;
  - a `static` body written on one line. These are the `rae_text_*` and `rae_str_<width>_value`
    wrappers that the runtime header's macros call, some by names built with token pasting, so
    every part needs its own copy.
- A moved function loses `static` when another part, the header or a runtime header names it, and so
  do its prototypes. Otherwise it keeps `static`.
- A body that nothing emitted reaches is left out. The roots are the functions that are not `static`,
  what stays in the header, and the runtime headers. One file does the same: the C compiler does not
  emit an unused `static` function, even at -O0. That matters for more than time. An unused function
  may call a runtime function that this program does not link (`rae_ext_Gpu2d_setWindowIcon`), and
  compiled in a part of its own that would be an undefined symbol.
- A runtime header counts as defining only `static` functions when every head says `static` or
  `inline`, directly or through a macro of the header or of `rae_runtime.h` (`RAE_F4_INLINE`).
- A runtime header that defines a function that is not `static` (`runtime_emoji.h`, the Apple shims)
  is included by part 0 only.
- The parts were first balanced by size, largest body first into the least filled part. At -O0
  size is cost: 136's 8 parts compiled in 2.17 to 2.47 s each, all at once. The -O2 imbalance
  above (13 s for the JSON helpers' part) does not show at -O0. Since 0.4.184 a dev build's parts
  follow modules (see "A rebuild after one edit" below).
- Settings:
  - `RAE_C_PARTS=<n>` sets the number of parts (default the cores, at most 8; `1` builds one file);
  - `RAE_C_SPLIT_MIN_BYTES=<n>` sets the size from which the C is split (default 2 000 000);
  - `RAE_C_SPLIT_KEEP=1` leaves the parts beside the C file;
  - `RAE_BUILD_TIME=1` prints `@@RAE_C_SPLIT@@ parts= split_ms= compile_ms= link_ms= debug_info_ms=`;
  - `RAE_BUILD_PROFILE=dev` makes dev the profile when no flag names one (how the suite was run
    with dev builds).

Measured with `rae run --debug`, machine load 5 to 8, two runs each:

| | one file | 8 parts | of which split / compile / link / .dSYM |
|---|---|---|---|
| 106_mobile_ui | 4.63 s, 4.51 s | 1.43 s, 1.42 s | 0.12 / 0.96 / 0.12 / 0.23 s |
| 136_walker_character | 7.25 s, 7.26 s | 2.22 s, 2.20 s | 0.20 / 1.56 / 0.12 / 0.32 s |

The programs print the same as one file. lldb sets breakpoints by Rae file and line (a generic
instance, a loop, `main`), steps by Rae statement and shows the locals in a split build.

Checks:

- **The suite with every case a split dev build** (`RAE_BUILD_PROFILE=dev RAE_C_SPLIT_MIN_BYTES=0`):
  1430 passed, 1 failed. The failure is `998_box3d_c_boxstack`, which fails as a one-file dev build
  too. Without `-DNDEBUG`, Box3D's `B3_ASSERT` calls `b3InternalAssert`, which the release-built
  library does not have.
- **The normal suite:** 1592 passed, 0 failed.

## Why ThinLTO did not inline across files, and the fix (2026-11-29)

Measured on the physics benchmark, split by `compiler/src/c_split.c`, 8 parts, with Apple clang and
ld64. Times are ms per step, best of 3 runs, compared with one file (12.8 / 25.0 / 13.6 / 16.8 /
6.0 ms).

Three things together kept ThinLTO from doing what one file does:

1. **A struct by value loses its type on import.** `rae_Float4` and `rae_Quat` are both four floats.
   When ThinLTO imports `rae_Float4_mul` (or `FloatWide_multiplyWide`) into another file, LLVM gives
   it the first struct type of that shape in that file (`%struct.rae_Quat`). The calls there keep
   `%struct.rae_Float4`. A call whose type differs from its callee's type counts as indirect, so
   the inliner never sees it and gives no remark. The import itself works (`-print-imports`).
   lld -save-temps shows the 37 calls typed one way and the imported definition the other way.
   lld behaves like ld64 here, so this is LLVM (22.1), not Apple's linker. Only types passed in
   registers are affected: on arm64, structs up to 16 bytes and four-float/double aggregates. A
   larger struct goes through a pointer.
2. **A static function with one caller.** In one file the C compiler inlines a `static` function
   into its only caller whatever its size (`solveSphericalJoint` into `solveJoint`). In another
   part, called from outside, the function is not `static`, so that rule does not apply.
3. **The release inline threshold** (`-mllvm -inline-threshold=400`) reaches the compile of each
   part, but not the LTO link. ThinLTO also imports only functions up to 100 instructions.

The fix, `c_split_write(..., for_lto = true, ...)`, does three things:

- a `static` function under 4 000 bytes that takes or returns a struct by value stays in the header,
  so each part compiles its own copy with its own types;
- a function that only one other function calls goes into that function's part, with whatever
  depends on it the same way;
- the parts are still balanced by size.

The link needs `-Wl,-mllvm,-inline-threshold=400 -Wl,-mllvm,-import-instr-limit=400`.

| | large_pyramid | many_pyramids | joint_grid | convex_pile | rain | build |
|---|---|---|---|---|---|---|
| 1 file | 12.80 | 25.00 | 13.60 | 16.82 | 6.02 | 6.3 s |
| 8, ThinLTO, dev split rule, link flags | +126 % | +121 % | +12 % | +29 % | +8 % | 2.4 s |
| 8, ThinLTO, `for_lto`, no link flags | +8 % | +8 % | +23 % | +2 % | +4 % | 2.5 s |
| 8, ThinLTO, `for_lto` and link flags | **−2.0 %** | **−0.9 %** | **+2.3 %** | **+0.2 %** | **−0.2 %** | 3.6 s |

Other things tried:

- Keeping every small `static` body in the header (whatever its types) left 2 to 14 %, and copying
  them all into every part made the build almost as slow as one file (5.7 s).
- Cutting the parts in file order instead of balancing by size helped less than the grouping.

Dev builds keep `for_lto = false`, since -O0 inlines nothing. The release build in parts is the next
step ([build time: release builds in several files with ThinLTO]).

## Release builds (0.4.183)

A release build whose C is at least 2 MB is split too when the C compiler is clang. The parts are
made with `for_lto = true` and compiled with `-flto=thin`. The link takes `-flto=thin
-Wl,-mllvm,-inline-threshold=400 -Wl,-mllvm,-import-instr-limit=400`. `RAE_C_THIN_LTO=0` keeps one
file. A release build has no `-g`, so there is no `.dSYM` to write. With gcc a release build stays
one file, because gcc has no ThinLTO.

Measured with `rae run` (machine load 5 to 8), one file (`RAE_C_THIN_LTO=0`) against 8 parts:

| | one file | 8 parts, ThinLTO | of which split / compile / link |
|---|---|---|---|
| 106_mobile_ui, C compile and link | 23.1 s | 9.1 s | 0.12 / 2.8 / 6.2 s |
| 136_walker_character | 35.7 s | 17.6 s | 0.20 / 5.7 / 11.7 s |
| benchmarks/physics/rae | 6.2 s | 3.0 s | 0.04 / 0.9 / 2.1 s |

The program runs as fast as from one file:

- **Physics**, ms per step, best of 3, checksums equal:

  | | large_pyramid | many_pyramids | joint_grid | convex_pile | rain |
  |---|---|---|---|---|---|
  | one file | 12.60 | 25.12 | 14.04 | 16.86 | 6.04 |
  | 8 parts | +0.3 % | −1.6 % | +2.2 % | +0.1 % | +0.9 % |

- **136's frame CPU** (`RAE_FRAME_TIMING`, 600 headless frames, best 120-frame average of 3 runs):
  4.10 ms both ways.
- **106**, 600 headless frames: 2.82 and 2.83 s user as one file, 2.74 and 2.80 s as parts.
- The binaries are smaller: the physics program is 626 KB against 875 KB.

The ThinLTO link is now the longest step: 6 to 12 s, against 1 to 6 s for the parts.

## A rebuild after one edit (0.4.184)

**Is the C of other modules stable?** Yes. I added one line (`log("edited")`) to a function of
106's `historySystem/HistoryIo.rae`, emitted the dev C before and after, and split both by module.
The header was the same, and of 335 modules only `HistoryIo`'s C differed. Nothing outside it was
renumbered: no instance, temporary or thunk. One thing did move: the C file's own `#line N "<c>"`
directives that `c_lines.c` writes after the Rae code. Their numbers change with every edit above
them, and in `rae run` they name a new temporary folder every run. The split leaves them out, both
of the header and of the parts: a part's code the compiler made up is then named by the part's own
lines.

**What the compiler does now:**

- **A dev build's parts follow modules.** A function's part is a hash of the Rae file of the `#line`
  before it, or of its name for code the compiler makes up. The same function goes to the same part
  in every build, and an edit of one module's body changes one part. The default stays 8 parts.
  With 16, a build with an empty cache took 2.05 s against 1.76 s, for 0.04 s less after an edit.
- **An object cache for the parts**, `~/.cache/rae/parts` (under `$XDG_CACHE_HOME` when set). The
  key is the compile flags (without this build's paths), the runtime folder's files, the header and
  the part. Other headers (SDL, wgpu, Box3D) are not in the key, as for the runtime cache: delete
  the folder after changing one of them. It keeps the 400 most recently used objects once it holds
  600. `RAE_C_PART_CACHE=off` compiles every part.
- **ThinLTO's own cache for a release build** (`-Wl,-cache_path_lto,~/.cache/rae/lto`; with lld,
  `--thinlto-cache-dir`).
- **A release build's parts stay balanced by size.** Choosing them by a hash made the first build
  30 % slower at -O2 (13.3 s against about 10 s for 106). After an edit, 3 of 8 parts changed, and
  the ThinLTO link, which runs again for every part that imports from a changed one, still took 7.8
  s.

**Measured** with `rae run` (C compile and link; the emit is separate):

| | empty caches | unchanged | after the one-line edit | emit |
|---|---|---|---|---|
| 106 dev | 1.76 to 2.03 s | 0.52 s (8 of 8 cached) | 0.99 s (7 of 8) | 1.6 s |
| 136 dev (edit in `lib/app3d/WalkerApp.rae`) | 2.54 s | 0.72 s (8 of 8) | 1.45 s (7 of 8) | 3.4 s |
| 106 release | 10.3 to 13.3 s | 0.33 s (8 of 8, the ThinLTO cache) | a full build | 1.5 s |

Choosing parts by module made 106's first dev build about 0.3 s slower than balancing by size
(1.76 against 1.42 s). The modules are not spread evenly over the 8 parts.

**Not adopted: a precompiled header.** It takes 0.34 s to build, and that must come before the
parts. A part then compiles in 0.25 to 0.29 s instead of 0.41 to 0.48 s. So a first build gets
slower, and a rebuild after an edit, with the header kept, would gain about 0.15 s.

**What is left:** the emit. After an edit it is 1.6 s (106) and 3.4 s (136) out of 2.6 s and 4.9 s.
It needs an incremental front end: parse and check only the edited module and what depends on
it, and emit only its C.

## The emit cache (0.4.185)

A build whose inputs are all as in an earlier build takes that build's C, and skips sema and emit
(`compiler/src/emit_cache.c`). The module graph is still loaded, because it tells which files are
inputs. On 106 that is the load's 0.25 s instead of 1.6 s; on 136, 0.4 s instead of 3.4 s.

- **The key:**
  - the compiler binary (path, size, modification time);
  - the command line and the working folder;
  - every `RAE_*` environment variable;
  - every module file, by path and content.
- **The other files the build read or looked for** (`embedText`, the parts of `shader(files:)`) are
  listed in the entry with their content's hash, and a file that was missing counts as one too. A
  lookup checks them again.
- **The path rewrite:** a hit writes the new output path into the C's own `#line` directives
  (`rae run` uses a new temporary folder every time).
- **What is kept:** a C file of at least 2 MB (`RAE_EMIT_CACHE_MIN_BYTES`) from a build that
  printed no warning, because a hit would not print it again. The 8 most recently used entries
  stay (`RAE_EMIT_CACHE_KEEP`), in `~/.cache/rae/emit`.
- **Off:** with `RAE_EMIT_CACHE=off`, or when a debug report variable (`RAE_CHECK_TYPES`, ...) is
  set.

Checks:

- A hit's C is byte-identical to a fresh emit for 106 and 136, dev and release.
- Editing an `embedText` file, a shader part or a module is a miss, and the new C has the edit.
- Every case passed twice with every C cached: the second run took its C from the cache.

| 106 dev, `rae run --debug` | emit | C compile and link |
|---|---|---|
| first build | 1.61 s | 1.76 s |
| unchanged | 0.25 s (cached) | 0.52 s (parts cached) |

This is the first step of an incremental emit. It covers a rebuild with no source change: after
editing a scene, an asset or a setting, or when the same program runs again. After an edit of a
module body, every module is still checked and emitted again. The next steps are queued:

1. keep each module's sema results and emitted functions, keyed by the module's text and by the
   program's declarations (signatures, types, constants), and redo only the edited module's
   function bodies when the declarations are unchanged;
2. find what the emit of one body reads or writes besides its own function: generic instances it
   registers, `spawn` thunks, string pools, the specialization registry. Make that per module, or
   record it with the cached body.

## What one function's emit depends on (0.4.185)

Before an unchanged module's emitted functions can be reused after another module's edit, every
way one body's C depends on something outside that function has to be known. This was found
in two ways: by reading the backend, and with a check that makes a hidden dependency show.

**The check.** `RAE_EMIT_ORDER_CHECK` is read by `c_backend_emit_module`:

- `twice` emits every body, plain and instance, once into a buffer that is thrown away, then for
  real. A body whose C depends on what an earlier body changed comes out different.
- `reverse` emits the bodies in the opposite order.

`tools/emit-order-check.py <normal.c> <other.c>` compares the two outputs:

- the functions by name, whatever their order;
- the items at file scope by how many times each occurs. A body writes the prototypes it needs just
  before itself, so their order follows the bodies, and C only asks that a declaration comes before
  its use.

```sh
RAE_EMIT_CACHE=off rae build --emit-c --out normal.c examples/106_mobile_ui/Main.rae
RAE_EMIT_CACHE=off RAE_EMIT_ORDER_CHECK=reverse rae build --emit-c --out reverse.c examples/106_mobile_ui/Main.rae
python3 tools/emit-order-check.py normal.c reverse.c
```

**What it found.** The `__rae_nonetmpN` temporaries were numbered by one counter for the whole
program, a `static` in `c_expr.c`. So a function's C depended on how many earlier functions had
tested an owning optional against `none` (`motionNameOr`, `reportUnknownMotion`, `mountEditorChrome`
came out different in both modes). They are numbered per function now (`CFuncContext`
`none_temp_count`).

After that fix, 106 and 136 (release, and 106's dev C too) emit the same C in both modes: 0
differences out of 15 536 and 23 891 functions.

**What one body's emit reads or writes outside its function**, by reading the backend
(`compiler/src/c_*.c`):

| what | when it is decided | what a reused body needs |
|---|---|---|
| generic function instances (`register_function_specialization`) | before the bodies, by discovery; one registered while the C is written is an internal error (`report_late_instances`) | the program's instance list: part of the declarations key |
| generic types (`register_generic_type`) | before the bodies (`collect_type_refs_module`); a type registered later would have no typedef, so the C would not compile | the same |
| a body written only once (`g_emitted_spec_funcs` in `c_backend.c`) | while the bodies are written | nothing: a guard against writing an instance twice (it is also a linear search: a hash set would do) |
| the results struct of a function with several results (`c_results.c` `g_written`) | in the prototypes, before the bodies | the declarations |
| a nested container's `drop` prototype | written by the body that needs it, just before it, every time | written with the body |
| spawn thunks (`__raespawn_*`, `__raestep_*`) | after the prototypes, from each function's signature (`c_spawn_threadable` reads only the parameters) | the declarations |
| **whether a call's result is an alias** (`rae_func_returns_alias`, `c_stmt.c`) | while the caller's body is written, **by reading the callee's body**, following its calls | the callee's body: an edit of a function that changes whether it hands back a fresh value or a place someone else owns changes its callers' C (a copy or not) |
| **which functions a spawn lends to** (`c_lend.c`) | before the bodies, by walking every body for spawns in a taskScope | the bodies that spawn: a new lending spawn changes the lent-to function's C (its argument pack) |
| the wait graph and twins (`may_wait`, `c_twin.c`) | before the bodies, from every body; only for a browser build and `--report-waits` | every body: a browser build is outside this |
| the decl and generic indexes, `void` name tables, the inference memo (`c_decl_index.c`, `c_stmt.c` `g_void_names`, `c_backend.c` `s_infer_calls`) | caches over the declarations and expressions | nothing beyond the declarations: the order checks show no effect |
| string literals | written in place, `(rae_String){"..."}`, no pool | nothing |

**What this means for reusing a module's functions** ([build time: reuse unchanged modules' C
after a body edit]):

- A body's C is a function of its own module's text and of the program's declarations
  (signatures, types, constants, the instance list).
- There are two exceptions. Every function that calls another function, directly or through
  calls, depends on whether that callee hands back an alias. And a function that is lent to
  depends on the spawns that lend to it.
- So the key of a reused function also needs:
  - the alias answer of every function it calls (`rae_func_returns_alias` for each callee, which is
    cheap to compute for the whole program);
  - the set of lent-to functions and their lending spawn sites.
- If the answers are the same as in the build before, the body's C is the same.

## Where a dev rebuild's front end goes (measured for the body-reuse step)

The front end of a dev build, measured with `RAE_PROGRESS=lines` and a timer around the loops that
write the bodies, two runs each (load 5 to 8, emit cache off):

| | load | sema | emit before the bodies (discovery, types, prototypes, helpers) | the bodies | emit total |
|---|---|---|---|---|---|
| 106_mobile_ui | 0.21 s | 0.41 s | 0.46 s | 0.44 s | 1.53 s |
| 136_walker_character | 0.41 s | 1.17 s | 0.85 s | 0.88 s | 3.32 s |

Reusing the unchanged modules' emitted bodies, and writing only the edited module's, can save at
most the bodies' share: about 0.4 s on 106 and 0.85 s on 136. So a dev rebuild of 106 after a
one-line edit would take about 2.2 s instead of 2.6 s, and 136 about 4.1 s instead of 4.9 s.

The target of about 1 s for 106 also needs the work before the bodies, and sema, to skip the
unchanged modules. That means an incremental sema, which keeps each module's checked declarations
and bodies and checks again only the edited module and what depends on it, and an incremental
discovery of instances and types. That is a larger change than reusing bodies, and riskier.

## A faster front end (0.4.186)

The choice after the measurement above was to make the whole-program front end faster, rather than
reuse modules' bodies. I profiled `bin/rae` (`sample`, the normal -O2 -flto -g build) on a dev
build of 106 and 136. Each hot spot was a search repeated per call, or work done again where
keeping the answer would do:

| what | where | share of 106's samples before |
|---|---|---|
| `getcwd` for every generic instance's name (`sema_instance_name` -> `diag_simplify_path`) | `diag.c` | 5 % |
| `realpath` for every import of every module | `main.c` `module_graph_load_module` | 6 % |
| the C file written through the default stdio buffer, in thousands of small writes | `c_backend.c` (a 1 MB buffer) | 4 % |
| stdio's lock taken and released for every `fputc` | `c_backend_internal.h` (`putc_unlocked`) | 7 % |
| the list of instance bodies already written, searched from the start for every instance | `c_backend.c` `g_emitted_spec_funcs` (a hash index) | 5 % |
| `rae_func_returns_alias` walking the callee's body again at every call site | `c_stmt.c` (an answer per function) | 2 % |
| an instance's name mangled again by its prototype, its body, its calls and the instance check | `mangler.c` (kept by the pair while the C is written) | 4 % |
| long chains of string compares for primitive type names | `mangler.c` (a first-letter and length test first) | 4 % |
| `sema_any_function_named` walking every declaration of the program | `sema.c` (the module function index) | 2 % |
| `sema_imports_for_file` searching the list of all files with `strcmp` | `sema.c` (the last file found kept) | 2 % |

Three changes to the build around it:

- **The format preflight** keeps the content hashes it has found canonical, per compiler binary,
  in `~/.cache/rae/format` (`RAE_FORMAT_CACHE=off`). An unchanged file is not formatted again:
  0.19 s of 106's build.
- **A `rae run` whose binary is not kept** links its parts straight from the part cache. There is
  no `.dSYM`: lldb reads the objects through the binary's debug map. `dsymutil` (0.22 s) still runs
  for `rae build` and with `RAE_RUN_KEEP_BINARY`.
- **A precompiled header of the parts' header** (dev, clang). It is kept beside the objects, keyed
  like them, and made from a copy of the header kept with it, since clang reads the files a PCH was
  made from. When it is missing it is made as one more job beside the parts, and the build after
  uses it. A part then compiles in about 0.27 s instead of 0.5 s. Validation is off
  (`-fno-validate-pch`), because the header's path is a new temporary folder every run; the key
  already holds its text. The 4 most recently used stay.

Measured with `rae run --debug`, a one-line body edit of 106's `HistoryIo.rae` (136:
`lib/app3d/WalkerApp.rae`), each run after a dev run that filled the caches. Best of three, the
machine's load 14:

| | before (0.4.185) | after |
|---|---|---|
| 106, emit (load, preflight, sema, emit) | 1.72 s | 1.14 s |
| 106, C (one part, link, .dSYM) | 0.95 s | 0.59 s |
| **106, total** | **2.67 s** | **1.72 s** |
| 136, emit | 3.63 s | 2.49 s |
| 136, C | 1.40 s | 0.87 s |
| **136, total** | **5.03 s** | **3.36 s** |

Emit only, with the preflight off and the emit cache off: 106 went from 1.58 s to 1.11 s, and 136
from 3.44 s to 2.49 s.

**Checks.** Every case folder's C, exit code and messages are byte-identical to 0.4.185's: 1436
folders, 1135 of them write C. 106, 121 and 136 are identical in dev and release. The emit-order
check (`twice`, `reverse`) gives 0 differences on 106 and 136. lldb on a split build that used the
PCH and cached objects stops at the Rae line with its locals. The suite with every case a split dev
build passed 1592 of 1592, and the normal suite also 1592 of 1592.

**What is left.** 106's front end is still 1.14 s. Its samples are spread over sema and emit, none
above 2 %. The one larger item filed is the dev C being read and written again twice after the
emit, by `c_lines_finish` and then by the split (about 0.16 s). The next real step is an incremental
sema and discovery, filed as a design task.

## The C written once (0.4.187)

How the C goes out now:

- **The backend emits into memory** (`open_memstream`).
- **`c_output_finish` (`c_lines.c`) writes the file once.** In a dev build it first applies the C
  file's own `#line` directives, the same pass as before, over the buffer. It keeps the text, so
  `c_split_write` takes it from memory (`c_output_text`) instead of reading the 20 MB file back. The
  `#line` pass had read the file line by line and written it out again.
- **The split's own work:**
  - `scan_items` skips a run of characters it does not act on in one step;
  - the scan for function names looks up only identifiers that could be one (the moved names'
    first letters and lengths);
  - the header and the parts go out through 1 MB buffers.

  On 106's dev C the split takes 77 ms instead of 121 ms, with the same header and parts.

The resume directives could not simply be written during the emit, as the task suggested: their
numbers are the C file's own line numbers, which the emit does not count as it writes, and the
blank line before each directive is dropped there too. The pass over the buffer gives the same
bytes for little cost.

A rebuild after a one-line edit, best of three (load about 14):

| | 0.4.186 | 0.4.187 |
|---|---|---|
| 106, emit | 1.14 s | 1.12 s |
| 106, the split | 120 ms | 68 ms |
| **106, total** | **1.73 s** | **1.67 s** |
| 136, the split | 195 ms | 116 ms |
| **136, total** | **3.45 s** | **3.30 s** |

**Checks.** Every case folder's C, exit code and messages are byte-identical to 0.4.186 in release
and in dev (2 270 emitted files). 106, 121 and 136 are identical in both profiles. The emit-order
check on 106's and 136's dev C gives 0 differences.
