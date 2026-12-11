# String literals without a copy (a plan, 2026-12-11)

Status: steps 1 and 2 done in 0.4.253 (approved 2026-12-11). `emit_string_literal` writes `is_owned`
2 (`RAE_STRING_STATIC`); `rae_string_copy` is inline and returns a static String as it is, so a copy of
a literal folds to the literal itself in the C compiler (step 1 at every place the compiler copies a
String) and a copy of a stored literal allocates nothing (step 2); drop, the temp pool, the
interpolation's freeing of its parts and `shorten` test `is_owned == RAE_STRING_OWNED`. Case 1753
counts it: storing 100 structs of four literal words 300 allocations before, 0 after; copying 100 out
of a List, setting and assigning 500 before, 0 after; a struct and a 100-row List deep-copied 307
before, 1 (the List's buffer) after. In visible windows (tools/perf-examples.sh, the commit before
and after, two runs each): 136 made 782 allocations a frame before and 737 after (-6%; the sampled
`rae_string_copy` allocations 211 to 87 of about 2 000), 106 58 and 58 (its frames copy no literals).
The frame times did not move beyond the runs' spread (106 alternately before and after: 12.8, 15.5,
11.8, 8.4 ms, under another program's load). The text below is the plan as it was approved.

## What happens now

A `String` is `{data, len, capacity, is_owned}` (compiler/runtime/rae_runtime.h). A literal is emitted
as `(rae_String){(uint8_t*)"gun", 3}`: unowned (`is_owned` 0), pointing at the C string literal in
static memory. Dropping an unowned String frees nothing.

Where a value is stored (a struct field, a List element, a returned value, a `var`), the compiler emits
`rae_string_copy(...)`, and `rae_string_copy` always allocates: it cannot tell a literal (static
memory, alive for the whole program) from a borrowed view of someone else's heap String (which may die),
since both are `is_owned` 0. So

```rae
ret WeaponWords { word: "gun", name: "Gun", pickedUp: "Picked up a gun", icon: "weaponGun" }
```

makes four heap allocations on every call, `""` included, and every later copy of that value (a
`List.copyAtDefault`, a `deep_copy` of a struct holding it) makes four more.

How much it is: in a game's bot match on a Mac after its own allocation fixes, `rae_string_copy` is 263
of 1 784 sampled allocations (15%), most of them under `List.copyAtDefault` and `deep_copy` of values
holding Strings; before those fixes it was most of all allocations.

## Why sharing a literal is safe

Strings are immutable in Rae: every String operation returns a new String. The one in-place operation,
`rae_ext_rae_str_shorten` (lib/Io.rae readLine), changes `len` and writes a NUL only into an owned
buffer. So two Strings may share a literal's bytes, and nothing can observe the sharing.

## The plan

1. **The compiler skips the copy of a literal.** Where it emits `rae_string_copy(E)` and `E` is a
   string literal, it emits the literal itself. The stored String is unowned and points at static memory
   that lives for the whole program; dropping it is a no-op, as for a literal today.
2. **Static Strings stay static when copied.** A third ownership state, `is_owned` 2: static, immortal,
   read-only. The compiler emits literals with it; `rae_string_copy` and `rae_deep_copy` return such a
   String as it is; `drop`, the temp pool and `rae_str_shorten` treat it as unowned (no free, no write).
   So a row of words copied out of a List, or a struct copied whole, allocates nothing for its literal
   words.
3. **Tests.** A compiler case counts `Sys.allocationCount` around storing, returning, copying and
   deep-copying literals in structs and Lists (0 after), around a String built at run time (still
   copied), and around `readLine`'s shorten on both kinds; the full suite; a game's profile before and
   after.

## Its effect on the language rules

None that a program can see: a String keeps value semantics, `=` still gives an independent value, and
a literal is still a String. What changes is only that a copy of a literal (or of a copy of one) costs
no allocation. The ownership docs (ownership-model.md, strings.md, scope-exit-dealloc.md Layer 5) gain
the static state.

What it would rule out later: a future in-place String operation (an append into spare capacity, a byte
written in place) must copy a static or unowned String first (copy on write). Today there is none
besides shorten, which is already safe.

## The question for the team

Implement steps 1 and 2 (the compiler's literal copies, and the static ownership state), with the tests
of step 3? Step 1 alone is the smaller change; step 2 is where most of a game's remaining copies go.
