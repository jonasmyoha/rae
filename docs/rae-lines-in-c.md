# Rae line numbers in the generated C

The compiler writes C, so a debugger, a crash trace and the sanitizers (ThreadSanitizer, ASan,
RealtimeSanitizer) see C. With `#line` directives in that C they name the `.rae` file and line
instead of a line of `out.c`.

## When the C has them

| build | `#line` |
|---|---|
| `rae run --debug`, `--profile dev` (run and build) | yes |
| `--sanitize realtime` | yes (and `-g`, so the report has lines) |
| `--line-directives` on any build | yes |
| release (the default) | no; the C is byte for byte what it was before 0.4.176 |

`RAE_LINE_DIRECTIVES=1` or `=0` overrides all of these for one command. The C warnings gate
(`compiler/tools/c-warnings-gate.sh`) builds release C, so its warnings name lines of the C file.

## What is written (`compiler/src/c_lines.c`)

- Each Rae function (and each instance of a generic one) starts with `#line <its line> "<its
  file>"`. A generic's body names the file the generic is written in, not the file that uses it.
- Each statement whose line differs from the last one written gets `#line N "<file>"` before it
  (before its temporaries, so stepping stops once per Rae statement). A directive always starts a
  line of its own, so it is never inside a macro call or an expression.
- What the compiler makes up outside a Rae function (spawn thunks, the drops and copies of types,
  helpers, the runtime) must not look like the last Rae line. Once the file is written, a pass puts
  `#line <its own line> "<the .c file>"` before every file-scope line that follows a Rae directive,
  so that code is named by the C file's own numbering.

The runtime cache keys on the whole compile command, so a build with `-g` does not reuse a
runtime built without it.

## Using it

```sh
RAE_RUN_KEEP_BINARY=/tmp/app ./rae run --debug Main.rae   # keeps the program and its .dSYM
lldb /tmp/app
(lldb) breakpoint set --file Main.rae --line 12
(lldb) run
(lldb) next              # one Rae statement
(lldb) frame variable    # the locals, by their Rae names
```

A frame in made-up code (a spawn thunk) shows the generated C file and its own line.

## Cost (106_mobile_ui, measured 2026-11-29)

| | release | with `#line` |
|---|---|---|
| emit | 3.52 s | 3.69 s |
| lines of C | 294 097 | 362 668 |
| `clang -O0 -g -c` | 3.93 s | 4.45 s |
