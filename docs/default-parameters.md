# Default parameter values

Since 0.4.189 (2026-11-29). The proposal and the reasons are in `docs/default-parameters-report.md`.

```rae
func load(prefix: view String, facesOnly: view Bool = false) ret Int {
  ...
}

load(prefix: "match.")                  # facesOnly is false
load(prefix: "match.", facesOnly: true)
```

## The rules

1. **Only a value parameter has a default:** `view`, `copy`, `own` (and `opt view`, `opt copy`, ...).
   A `mod` parameter cannot have one: its argument is a place the caller gives. An `extern` cannot
   either: the C function takes every argument.
2. **The default is a compile-time value:** a literal (`-1`, `0.5`, `"none"`, `'a'`, `true`),
   `none`, an enum case (`Mode.fast`), a constant (`maxRetries`, `Shapes.sides`), arithmetic on
   them (`maxRetries * 2`), and a struct or list literal of them (`= {}`, `= { w: 5 }`). No calls,
   and no other parameters. The default is checked against the parameter's type where it is
   written.
3. **A call may leave out any parameter that has a default.** Every argument after the first is
   named, as always, and the given arguments keep the parameters' order. So a call can leave out
   the third parameter and give the fourth: `repeat(text: "y", mode: Mode.careful)` of
   `repeat(text:, count: = 6, mode: = Mode.fast)`.
4. **An overload and a default must not overlap.** `load(prefix:)` beside
   `load(prefix:, facesOnly: = false)` in the same module is an error at the declaration, since
   `load(prefix: "x")` could mean either. Remove the overload: the default covers it.
5. **The default means the same at every call.** A constant it names is the constant of the
   function's module, whatever the calling scope holds: a local `sides` at the call does not change
   `count: view Int = sides`.

## How it works

- The parser reads `= <expr>` after a parameter's type into `AstParam.default_value`, and
  `rae format` prints it there.
- Before any body is checked, sema folds each default into a form with no names
  (`sema_check_param_defaults` in `compiler/src/sema_defaults.inc`): a constant becomes its value,
  arithmetic becomes its literal. The same pass reports a `mod` or `extern` default, a default that
  is not a compile-time value, and an overload that overlaps.
- At a call, before the call is resolved, `sema_fill_defaults` looks at the functions of that name
  the call may mean: for a bare call those this file sees, for `Module.f(...)` that module's, and
  for `value.f(...)` the non-generic ones whose first parameter is of the receiver's type. If one
  takes the arguments as written, nothing changes. Otherwise it finds those that take them with
  defaults left out, and writes each left-out default into the call's argument list, as a named
  argument, at its place. Two that would fill in different values are an error at the call.
- So the resolvers, the generic instances and the C backend only see full calls; nothing after
  sema knows about defaults.

## Not covered yet

- A generic function's default may not name its type parameter (`= T.default()`); a literal or a
  constant works.
- `value.f(...)` of a generic function (a receiver of a `List(T)` parameter) is not filled: call it
  as `f(T, this: value)` or give the argument.
- The 223 forwarders in `lib/` that are only a default (`sunDirForHour` calling
  `sunDirForHourAt`, ...) are still separate functions; merging them is a queued cleanup, one area
  at a time.

## Tests

- `compiler/tests/cases/1728_default_parameters`: plain, receiver, module-qualified and generic
  calls; every kind of default; a call-site local named like the default's constant.
- `1729_default_parameter_errors`: a `mod` default, a call as a default, an overlapping overload.
- `1730_default_parameter_type`: a default of the wrong type, reported at the declaration.
