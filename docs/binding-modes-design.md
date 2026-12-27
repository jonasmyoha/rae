# Binding modes

Status: **decided 2026-09-30: option N of `docs/binding-syntax-survey.md`;
revised 2026-10-20: `=` is the only binder, `=>` goes (§1).** The revision
lands in six queued steps ("binding `=` 1/6" to "6/6"): the compiler takes
`=` for an alias binding since 0.2.95, the tree was swept to it, and `=>`
is a compile error since 0.2.96 ('alias bindings use `=`'; `rae format`
still reads `=>` and rewrites it to `=`). Every row of the table in §1 has
its compiler case (compiler/tests/cases/1173–1183, 0.2.97). The 2026-09-30 decision replaced the
`name: mode Type: value` grammar settled on 2026-09-29, which is withdrawn
(it is in git history). The ownership model (who takes, who copies, who
aliases) is unchanged.

Origin: the canvas-hover leak (#13186639) showed that the C backend decides
ownership with flags flipped during emission. The fix for that is
implementation work (§5). The syntax question it raised, how a binding says
what it does, is answered here: by the mode written on the binding's line.

## 1. The decision

**Decision 2026-10-20: `=` is the only binder; `=>` goes.** A
binding's mode, written on the same line, decides what the name denotes:

- no mode (`let x: T = v`): the name holds a **fresh deep copy** of the
  right-hand side, also when that is a call that answers a slot someone else
  owns (`eventAt`); the one exception is the raw slot read in unsafe code
  (`rae_ext_rae_buf_get`), whose binding is the slot's bits, for a container
  that moves its elements (`own value` moves them out, anything else copies);
- `view T` / `mod T` (`let x: view T = place`): the name is an **alias** of
  the place on the right;
- `own x` on the right (`let x: T = own y`): a **move**, `y` ends.
- `copy x` on the right (`let x: T = copy y`): a **copy**, `y` stays (since
  0.4.341). It works wherever `own x` does, the same for every type, and is
  never required: it is how to pass a duplicate to an `own` parameter, which
  would otherwise take a name over (`list.add(value: copy path)`).

`=` initializes a binding of the declared type; `view T` and `mod T` are
types whose values are aliases, exactly as they already are for parameters
and `loop let`. Aliasing is marked by the mode keyword everywhere, and
nowhere else.

**The one subtlety.** `=` on a declaration line initializes. `=` on any
other line writes into the place the name denotes. An alias can never be
rebound, so

```rae
let m: mod Particle = world.a
m = world.b      # deep-copies world.b INTO world.a; m still denotes world.a
```

is a write through the alias, not a rebind, and `world.b` stays independent.
A `view` on the left of a non-declaration `=` is an error.

The table (approved 2026-10-20):

| # | binding | rebind | `x = v` on a later line | `x.f = v` |
|---|---|---|---|---|
| 1 | `let x: T = v` | no | error: a `let` is frozen | error: a `let` is frozen |
| 2 | `var x: T = v` | — | replaces `x` with a deep copy of `v`; the source never changes | allowed |
| 3 | `let x: view T = place` | no | error: 'cannot assign through read-only view' | error: 'cannot mutate through read-only view' |
| 4 | `let x: mod T = place` | no | deep-copies `v` into the place | allowed, writes the place |
| 5 | `var x: view T = …` / `var x: mod T = …` | — | error: 'aliases are bind-once; declare with let' | — |
| 6 | `loop let x: view T in list` | no | error (read-only) | error (read-only) |
|   | `loop let x: mod T in list` | no | deep-copies `v` into the element | allowed, writes the element |
|   | `loop var x: mod T in list` | — | error: 'aliases are bind-once; declare with let' | — |
|   | `loop var x: T in list` | — | allowed: a writable local copy of each element | allowed, the copy only |
| 7 | parameter `a: T` (no mode) | — | error: a parameter needs a mode | — |
|   | parameter `a: view T` | no | error (read-only) | error (read-only) |
|   | parameter `a: mod T` | no | deep-copies `v` into the caller's place | allowed, writes the caller's place; a `let` cannot be passed to it |

Errors in every alias row (3, 4, 6, 7):

- a `view`/`mod` of a temporary: `let v: view T = makeThing()` is 'cannot
  bind a reference to a call that returns ownership';
- a `view` passed on to `mod` (binding, argument or method receiver);
- (from step 2 of the migration) a `mod` alias of a `let`, or a `mod` loop
  over a `let`: the same 'frozen' error a `let` passed to a `mod` parameter
  already gets.

**Considered and rejected: `var x: mod T`.** `var` means rebindable, and an
alias never is. A `var` alias would make `x = v` ambiguous (rebind the name,
or write the place?), which is exactly the question the mode keyword is
there to settle. So an alias is `let`-only, as it already was with `=>`.

Labels stay `:`. The left side of `f(world: world)` or `{ name: n }` is not
a place the caller can see. It is a parameter of the callee, or a field of
the type being built: a slot defined elsewhere and filled from here.

Where modes are written:

- **Parameters always carry one**: `own`, `copy`, `view` or `mod`. This is
  already the rule (bare parameters are a compile error, see
  `docs/ownership-model.md`). It is the contract with the caller: `own`
  versus `copy` says whether the caller's name ends or survives.
- **Locals carry one only when they alias**: `let v: view T = x`,
  `let m: mod T = x`. A value local is `let x: T = v` or `var x: T = v`, and
  what `=` does is read off the right-hand side (§2).
- **Return types carry one only when they hand out an alias**: `ret view T`,
  `ret mod T`, `ret opt view T`. A plain `ret T` returns a value. `own` /
  `copy` on a return would be invisible to the caller, who receives a fresh
  value it owns either way.

```rae
type Holder {
  label: String                      # a field has no mode: the struct owns it
  items: List(String)
  count: Int = 0                     # a field default: a place written at construction
}

func store(holder: own Holder)       # takes: the caller's owned name ends
func snapshot(holder: copy Holder)   # never takes: the caller's name survives
func inspect(holder: view Holder)
func step(world: mod UiWorld)
func makeLabel(seed: view Int) ret String
func labelOf(holder: view Holder) ret String         # returns a field: copied
func firstItem(holder: view Holder) ret opt view String

let a: Holder = makeHolder()         # a new value: taken
let b: Holder = a                    # copied; a stays
var c: Holder = own a                # moved; a ends
let v: view Holder = b               # an alias
let m: mod Holder = c                # an alias that writes c
let n: Int = settings.count          # a field: copied

store(holder: b)                     # own parameter: b ends
snapshot(holder: c)                  # copy parameter: c stays
store(holder: v)                     # an alias into own: copied
holder.label = name                  # copied; name stays
app.document = own newDocument       # moved
m = b                                # deep-copies b into c (not a rebind)
ret Holder { label: other.label, items: own items }   # copied; moved

loop let row: view ListViewRow in rows { … }
loop var i: Int = 0, i < n, ++i { … }
if let inner: view Inner = outer.maybe { … }
if let member: EntityId = selection.copyAt(index: k) { … }
if var track: Track = loadTrack(id: 3) { track.volume = 0.5 }   # a mutable payload
loop var word: String in words { … }   # a mutable COPY of each element
```

The 2026-09-30 form of this decision had three binders: `:` for labels,
`=` for "a place here is written now", and `=>` for "a name is bound to an
existing place". The revision folds `=>` into `=`: the alias is already
written on the line, in the type, so a second marker in the operator said
the same thing twice and had to be kept in step with it.

A binding that holds its own value has a frozen `let` form and a mutable
`var` form, everywhere it appears: `let`/`var`, `if let`/`if var`,
`loop let x: T in`/`loop var x: T in` (docs/let-is-frozen.md). An alias
(`view T` / `mod T`, a local or a loop element) has only `let`:
its mode already says what it may do, and aliases are bind-once.

A name is bound once per scope (2026-10-22). A second binding of a name
already bound in the same scope is an error naming the first: in one block,
a parameter's name at the top of a function body, a loop's own variable at
the top of its body. A nested block may shadow an outer binding, and an `if
let` binding lives only as long as its statement, so the next `if let` may
use the name again (cases 1229 and 1230).

## 2. The matrix

Every place a value lands is a **receiver**, and every value that lands is a
**source**. What happens is read off one table.

Sources: an owned name `x`; `own x`; `copy x`; an alias or a field (`v`, `a.b`,
`items[i]`, a `const`); a new value (a call result, a literal, an operator
expression). A call that returns `view T` / `mod T` / `opt view T` yields an
alias, never a new value.

| source ↓ / receiver → | `own` parameter | `copy` parameter | `view` / `mod` (parameter, alias local or loop element) | value position (`=`, literal field, `ret`) |
|---|---|---|---|---|
| owned name `x` | **move**, x ends | copy | alias (`mod`: x must be `var`) | copy |
| `own x` | move, asserted | error | error | **move**, x ends |
| `copy x` | **copy**, x stays | copy | error | copy, x stays |
| alias or field | **copy** | copy | alias (`mod`: source must be `mod` or owned) | copy |
| new value | taken | taken | `view`: alias to the end of the statement; `mod`: error | taken |

Rules the table does not show:

- **A moved name cannot be read** on any path that reaches the move. A `var`
  that was moved from is live again once assigned.
- **A `const` is an alias-or-field source**: copied or viewed, never taken.
- **`view` → `mod` is an error**, whether in an alias binding or when a `view`
  is passed to a `mod` parameter. So is passing a field of a `view` to `mod`.
- **`ret x` of an owned local hands it over**; `ret` of a field copies; `ret`
  of a new value takes it.
- **A copy of a temporary is elided.** Implementation, not a rule.
- **Copies are visible from the line.** A copy happens only where a value
  position takes an unmarked name or field, or where an `own` / `copy`
  parameter receives an alias or a field. It never depends on the type, and
  never on code below the line.

This is today's normative behavior (`docs/ownership-model.md`: "Do NOT
silently move in ordinary assignments or struct field init", "`own T` …
move / consume", "Returning an owned local … moves it out") written as one
table. §4 lists the cells today's compiler does not yet enforce.

## 3. Why not the alternatives

`docs/binding-syntax-survey.md` has the full comparison (options A–N) and the
same snippet in 18 languages. In short:

- **`name: mode T: value`** (the withdrawn grammar) puts a value after `:`.
  That is the one place in Rae where `:` would not be a label, and in Odin
  and Jai `x: T: v` means a compile-time constant.
- **`=` for named arguments** (option M) buys call/declaration mirroring,
  but a parameter label is not a place in the caller's scope, and the change
  touches most lines of the tree.
- **Option N keeps `README.md`'s refactoring argument true**: a binding
  without a mode copies whatever the type; a binding aliases only when its
  type says `view` or `mod`; a move is always the written word `own`. (In the
  2026-09-30 form the argument was "the operator carries the meaning": `=`
  copies, `=>` aliases. Since 2026-10-20 the mode keyword carries it, the
  same keyword parameters and `loop let` already use.)
- **Keeping `=>` beside the mode** (the 2026-09-30 form) marks an alias
  twice, once in the type and once in the operator, and the two must agree
  or the line is an error. One marker is enough when it is always written.

## 4. What the compiler must change

Only what option N makes an error but today's compiler accepts:

1. **Reject a `view` passed to a `mod` parameter** (and a field of a `view`
   passed to `mod`). Today only the `=>` binding is checked (fixture 613).
   There is one known case in the tree: `examples/121_ui_editor`'s
   `syncInspectorPanel` (via `setWidgetRows`) and
   `ClickScript.logInspectorPanel` took `world: view UiWorld` and wrote it.
   Both now take `mod` (fixed in the source; it compiles on today's
   compiler), so turning the check on breaks nothing known. A fixture joins
   613 for the argument case.
   **Done (compiler 0.1.90):** `sema_reject_view_to_mod` checks every
   argument whose parameter is `mod`, and a method receiver whose `this` is
   `mod`; fixture 929. Turning it on found 46 more bindings in `lib/ui` and
   the UI examples that were declared `uiSystems: view UiSystems` (and one
   `view DebugOverlay`) while their callees wrote through them — the
   hierarchy's parent table, list-view pools, hero transitions. They now
   take `mod`.
2. **Confirm the edge cells of §2 against today's compiler** before relying
   on them: an alias or field passed to an `own` parameter copies (it
   compiles today, e.g. `entities.add(value: entityId)` with a `view
   EntityId`, but whether it deep-copies a heap type is unverified); `own x`
   into a `copy` parameter is an error; `ret` of a field copies. Each gets a
   fixture; any cell that disagrees is either a bug fix or a correction to
   this table, decided per cell.
   **Done (compiler 0.1.91), the table unchanged:** every edge cell now
   matches it. Fixture 930 covers the cells that already agreed (a String
   field into `own` copies, `ret` of a field copies, a moved `var` is live
   again once assigned); 931 the ones fixed to match — a List or struct
   FIELD, an alias, a view parameter and a constant handed to `own` are now
   deep-COPIED (a field used to be handed over bit-for-bit and freed twice;
   an alias was a compile error); 932 `own x` into a `copy` parameter, now
   an error.

No parser, formatter or migration work is needed. The spelling does not
change.

## 5. Implementation that is not a language change

**Sema owns ownership.** A per-function pass computes, per name and per
control-flow path, live / moved / alias, rejects everything the matrix
rejects, and emits a per-statement table the backend reads (drop here /
ended on this path). It replaces `local_moved[]` /
`local_struct_owns_heap[]` in the C backend. The emitted C for the suite must
be byte-identical before and after. This is the fix for the bug class behind
#13186639, and it stands on its own: it neither needs nor implies any syntax
change.

## 6. Made possible, deliberately not done

These are legal (or cleaner) under the matrix, but none is required, and
none should be swept for its own sake:

- **Interpolation-as-copy workarounds** (`typeLine = "{entityType}"`,
  `"{tally.name}"`, `"{mixedMarker}"`) and `stringCopy(string: x)` in a
  literal field can become plain `=` / `own x`, because `=` copies. Clean
  them up only in files already being edited, the same phasing as the naming
  rules in AGENTS.md.
- **Moving at last use** (`chromeSystem.inspectorType = own typeLine`) saves a
  copy where the name dies anyway. It is an optimization to make when it
  matters, not a rule.
- **A call-site `copy x`**, to pass a copy into an `own` parameter and keep
  the name, is not in use anywhere and is not added.

## 7. Open, not decided here

- **Call-site `mod`.** `README.md` says that after a parameter becomes `mod`,
  "every caller reads `process(x: mod track)`". Today a call-site mode is
  optional: it appears in fixture 612 and nowhere in `lib/` or `examples/`.
  So changing a parameter from `copy` / `view` to `mod` still compiles every
  caller, now mutating the caller's value: the C++ trap the README says Rae
  avoids. Either require `mod` at the call site for a `mod` parameter (the
  spelling `x: mod track` works because arguments use `:`), or correct the
  README. Independent of option N.
- **Cost changes silently with the type.** An `Int` → `Track` refactor keeps
  every meaning, but each `=` of a `Track` holding a `List` becomes a deep
  copy. Noted, not addressed.
