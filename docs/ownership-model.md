# Ownership transfer semantics for auto-drop

Status: **implemented**. The rules in force are the summary right below and "Parameter-mode rules
(current, normative)" at the end. The sections between them are the original design (Stage 3 of
`docs/scope-exit-dealloc.md`), kept as history: where they say a plain `T` parameter is `val T`,
that was the plan then; today a parameter with no mode is a compile error and `val` is `copy`.

## Today, in short (checked against the compiler, 2026-12-04)

Every parameter of a Rae function names its mode; there is no default. `func f(count: Int)` is the
error "parameter 'count' must specify view/copy/mod/own; bare parameter types are not allowed", for
scalars as much as for structs (an `extern` describes C and is exempt).

| mode | meaning | a struct in the C | an `Int` in the C |
|---|---|---|---|
| `view T` | read-only borrow | `const T*` (no copy) | the value |
| `mod T` | mutable borrow: the callee changes the caller's value | `T*` | a pointer (in a wrapper, `rae_Mod_Int64`) |
| `copy T` | the callee gets its own copy | `T` by value, deep-copied at the call (its `List`s and `String`s too) | the value |
| `own T` | ownership moves in: the caller's binding is consumed | `T` by value, no copy | the value |

- The mode is the author's choice, not the type's size: there is no separate small and big kind. A
  `view` of a struct is a pointer even for a small one (`Vec2`); a `view` of a scalar is its value.
  The usual choice: `view` for what the function only reads, `mod` for what it changes, `copy` when
  it needs a copy of its own to change, `own` when it keeps the value (a container's `add`/`set`).
- At the call, arguments are named in the declared order (`copying(big: big)`). `mod` is not
  written at the call; `own x` may be, and a local passed to an `own` parameter is moved.
- Bindings follow the same words: `let b: T = a` is a deep copy, `let b: view T = a` /
  `let b: mod T = a` are aliases, `own a` on the right moves. A `let` is frozen after its line,
  only a `var` changes, and every binding writes its type (docs/binding-modes-design.md,
  docs/let-is-frozen.md).
- In a struct literal, `{ ids: list }` copies and `{ ids: own list }` moves.

## The problem

We need to design and implement Rae ownership transfer semantics
for auto-drop, **without breaking Rae's core rule**:

- `=` initializes a binding of the declared type: with no mode it is a copy
  (value semantics); with `view T` / `mod T` it binds an alias. The mode
  keyword marks aliasing everywhere, and nowhere else
  (docs/binding-modes-design.md §1; the `=>` binder was removed 2026-10-20).
- Plain `T` parameters are `val T`, meaning copied by value. (The plan then; today a parameter with
  no mode is an error, and the copying mode is `copy T`.)
- Ownership transfer must be explicit in syntax, **except** when
  calling a function whose parameter explicitly says `own T`.

Stage 2 added auto-drop for heap-owning locals. It fixed the
transient `List` leak test (`416`), but broke real tests via
double-free. Example:

```rae
func attachChildren(world: mod UiWorld, parent: Int, kids: view List(Int)) {
  let copy: List(Int) = createList(Int)(initialCap: kids.length)
  ...
  let ch: Children = { ids: copy }
  componentSet(this: world.childrens, entityId: parent, data: ch)
}
```

The compiler auto-drops `copy` at scope exit, but `Children.ids`
points to the same backing buffer after a shallow C struct copy,
so the world later has a dangling pointer.

## Language decision

**Do NOT silently move** in ordinary assignments or struct field
init. These should copy, or fail if no valid deep copy exists:

```rae
let b: List(Int) = a
let ch: Children = { ids: a }
```

That means `let ch: Children = { ids: copy }` must NOT move
`copy`.

### Static Strings: literals are shared, not copied

A String has three ownership states (`is_owned` in compiler/runtime/rae_runtime.h): **borrowed**
(0: a view of another String, or a literal made by C code; never freed), **owned** (1: a heap buffer
that a drop frees) and, since 0.4.253, **static** (2: a literal the compiler emitted, its bytes in
static memory for the whole program, read-only). A copy of a static String is the same String:
`rae_string_copy` (and so a struct or List deep copy, `List.copyAtDefault`, storing in a field, an
element, a return value or a `var`) returns it as it is, so storing or copying a literal allocates
nothing. Drops and the temp pool leave it, and nothing writes into it. A program cannot tell: a
String keeps value semantics, `=` gives an independent value, and every String operation returns a
new String. The one in-place operation, `shorten` (Io.readLine), writes into an owned buffer only. A
future in-place String operation (an append into spare capacity, a byte written in place) must copy a
static or borrowed String first (copy on write). docs/string-literals-without-copy.md, case 1753.

### String reassignment

`destination = source` copies a stored String value into an ordinary String
local. It does not transfer the source's allocation or borrow it. The copy is
made before the old destination is dropped, so `value = value` is safe, and a
source declared inside a loop can leave scope without invalidating an outer
destination. Fresh String results and explicit `own` retain their existing
transfer behavior. See `stress/10_stringAssignAlias` and compiler regression 906.

A `mod String` argument addresses the caller's actual String slot, including
struct members and a reference forwarded through another function. Assigning
through it copies a stored source before dropping the old pointee, so a source
that aliases the destination remains safe. A local initially holding a static
literal is still cleaned up if the callee replaces it with allocated text.
Compiler regression 907 covers these paths, including generic and method calls.

## Explicit ownership transfer with `own`

Recognize the `own` keyword in expression positions:

```rae
let ch: Children = { ids: own copy }
```

Meaning:

- `copy` is consumed / moved into `ch.ids`.
- `copy` must be marked moved.
- `copy` must not be auto-dropped at scope exit.
- Using `copy` after this should become a compiler error eventually.

## Owned parameters

Recognize `own T` as a parameter mode:

```rae
func componentSet(T)(this: mod ComponentTable(T), entityId: Int, data: own T)
```

Meaning:

- The function takes ownership of `data`.
- At the call site, if the argument is a local owned value,
  passing it to this parameter moves it automatically:

  ```rae
  componentSet(..., data: ch)
  ```

  Because the callee parameter says `own T`, `ch` is consumed /
  moved.
- `ch` must not be auto-dropped at the caller scope exit.
- Plain `data: T` remains `data: val T`, copied by value (today: `data: copy T`; no mode is an
  error).

## Keyword model

| Keyword | Meaning |
|---|---|
| `view T` | borrowed read-only |
| `mod T`  | borrowed mutable |
| `val T`  | copied value (today `copy T`; `val` is an error) |
| `own T`  | ownership transfer / consuming parameter |

Plain `T` is sugar for `val T`. (Not any more: a parameter with no mode is an error.)

## Function-call rule

| Param declared | Behavior |
|---|---|
| `view T` | borrow, no move, no copy / ownership transfer |
| `mod T`  | mutable borrow, no move, no copy / ownership transfer |
| `val T` / plain `T` (today `copy T`) | **copy**. For heap-owning types this requires real copy semantics or should eventually error if no copy implementation exists. Do NOT shallow-copy owning values. |
| `own T`  | **move / consume** from caller into callee. Mark caller local moved. |

## Struct-constructor field rule

- `field: x`     means copy.
- `field: own x` means move / consume into the field.
- No implicit field move.

## List-literal element rule (2026-10-25)

The same as a field: an element of `{ a, b }` / `[a, b]` is a COPY, `own x`
a move.

- A place (a local, a field, an index) of a heap-owning type is deep-copied
  into the list (`rae_string_copy`, `rae_deep_copy_<T>`); the place keeps
  its value and its owner drops it once. `{ payload }` in two literals
  used to give two lists sharing `payload`'s nested buffer, freed twice at
  scope exit.
- `own x` moves `x` in; `x` is not dropped again.
- A fresh value (a call, a literal, an interpolation) moves in.

`list.add(value: x)` is different: `add` declares `value: own T`, so a
bare local is MOVED (the function-call rule below) and a second use of it is
the `use of moved value` error. The generic List methods are bound by the C
backend, so sema finds their declaration by name and receiver type for this
check (`sema_unresolved_method_decl`). A caller that still needs the value
passes a copy (`"{text}"`) or reads what it needs before the call. A move on
a path that then returns does not count after it, and a collection loop's
binding is fresh on every pass.

## Return rule

- Returning an owned local from a function moves it out:
  `ret x` (or `return x` depending on current syntax).
- The returned local must not be auto-dropped in the function.
- This is allowed because returning owned locals would otherwise
  be painful.

## Compiler implementation

### 1. AST support for `own` in expression positions

At minimum for struct field values:

```rae
{ ids: own copy }
```

Add an `AST_EXPR_OWN` / `AST_EXPR_MOVE` wrapper around the inner
expression (or similar).

### 2. Type / parameter support for `own T`

Existing parameter modes probably already distinguish `view` and
`mod`; extend with `val` / plain and `own`.

### 3. Moved-local tracking in `CFuncContext`

```c
bool local_moved[256];
```

### 4. Auto-drop emission rules

When emitting auto-drops:

- Skip params.
- Skip `view` / `mod` borrows.
- Skip locals where `local_moved[i] == true`.
- Drop remaining heap-owning locals in **LIFO** order.

### 5. Move detection — what NOT to do

Move detection must **NOT** scan all identifiers and mark them
moved. That would be wrong. Example:

```rae
let len: Int = copy.length
```

…must not move `copy`.

Only mark moved in **ownership-consuming contexts**:

- `own x` expression.
- argument `x` passed to a parameter declared `own T`.
- returning owned local `ret x`.
- maybe later assignment into an `own` destination, but not
  ordinary `=`.

### 6. For `own x` expression

- Emit the value of `x` as usual.
- Mark local `x` moved.
- Ensure the moved local is not dropped later.
- **Use-after-move is rejected (done, #96111662).** A local passed to an
  `own T` parameter of a heap-owning type — bare or as `own x` — is
  consumed, and any later use of that name on a path reaching from the
  call is a compile error: `use of moved value 'x'`. The check is the
  same dataflow pass as use-after-`drop()` (sema `flow_stmt`): a move on
  one branch poisons the name after the branch, a `let`/assignment of the
  name makes it live again, and `spawn f(x: local)` is NOT a move — the
  spawn site deep-copies the argument for the worker. A caller that needs
  the value afterwards passes a copy (`"{x}"`) or the callee declares
  `copy T`. Stress case `stress/06_useAfterMove` asserts it.

### 7. For function calls

- Resolve the callee parameter mode.
- If parameter is `own T` and argument is a local owned value,
  mark that local moved.
- If parameter is `val T` (today `copy T`), do not mark moved. It is a copy.
- If parameter is `view` or `mod`, do not mark moved.

### 8. For return statements

- If returning an owned local, mark it moved so auto-drop does not
  free it before / after return.

### 9. Update `componentSet`

Change this:

```rae
func componentSet(T)(this: mod ComponentTable(T), entityId: Int, data: T)
```

to:

```rae
func componentSet(T)(this: mod ComponentTable(T), entityId: Int, data: own T)
```

Because `componentSet` stores the component into the table and
should take ownership.

### 10. Inside `componentSet`, be careful with replacing existing data

Current code uses raw buffer set:

```rae
rae_ext_rae_buf_set(buf: datas.data, index: i, value: data)
```

For owning `T`, overwriting an existing slot must eventually drop
the old value before replacing it. If existing APIs do not support
that yet, document it clearly and/or add a safer `setOwned` path
later. For now, focus on preventing caller-scope double-free.

### 11. Update `attachChildren` to use explicit field ownership transfer

```rae
let ch: Children = { ids: own copy }
componentSet(this: world.childrens, entityId: parent, data: ch)
```

Because `componentSet` has `data: own T`, the second line should
move `ch` automatically.

## Tests to write

**A. Minimal move-into-field test:**

- Create a `List(Int)`.
- Put it into a struct field using `{ ids: own list }`.
- Verify list contents are accessible through the struct.
- Verify no double-free / no crash with auto-drop enabled.

**B. Same test without `own`:**

- `{ ids: list }` should either deep-copy correctly or fail if
  deep-copy is not implemented.
- It must not silently move.
- If current compiler cannot error yet, add an expected-fail test
  documenting the intended behavior.

**C. Move into `own` parameter:**

- Function `consumeList(xs: own List(Int))`.
- Call it with a local list.
- Verify caller does not auto-drop the moved list.

**D. Plain `T` parameter still copies** (today the parameter is written `copy T`):

- Function `takesVal(xs: List(Int))` or generic `data: T`.
- Passing an owning local must not mark it moved.
- If deep copy for `List` is unavailable, this should eventually
  become a compile error rather than a shallow copy.

**E. Return owned local:**

- Function creates a List and returns it.
- Caller can use it.
- Callee does not auto-drop returned storage.

**F. Regression tests:**

- `411_json_parser`
- `412_ui_ecs`
- `413_scene_loader`
- `414_ui_layout`
- `416_memory_leak_check` (the leak marker / transient List
  allocation RSS test — should flip from FAIL to PASS once
  auto-drop is safely re-enabled).

## Examples to add

- A small ownership example showing `copy` (then `val`), `view`, `mod`, and
  `own`.
- A `componentSet` example showing why it uses `own T`.
- A struct field example showing:
  - `{ ids: list }`     = copy
  - `{ ids: own list }` = transfer ownership

## Main goal

Re-enable auto-drop safely by making the compiler aware of
explicit ownership transfer. Preserve Rae's readability rule:

- `=` with no mode copies
- `=` with `view T` / `mod T` borrows (an alias)
- `own` transfers ownership

## What's already in place for Codex to build on

- Stage 1 stdlib `drop()` API for `List(T)` / `StringMap(V)` /
  `IntMap(V)` in `lib/core.rae`.
- Stage 2 helpers:
  - `is_drop_target_type(type)`
  - `find_drop_overload_for(ctx, base)`
  - `emit_implicit_drops_for_body(ctx, out, first_let_index)`
- Discovery-pass pre-registration of `drop()` specializations
  in `compiler/src/c_discovery.c` so the specialized symbol
  lands before its first caller.
- Block-scope tracking in `emit_if` / `emit_loop`
  (`ctx->local_count` save/restore).
- Two commented-out hook points in
  `compiler/src/c_backend.c::emit_function` and
  `emit_specialized_function` where the auto-drop call goes once
  Stage 3 is ready.

Search for `Stage 2` / `Stage 3` in `c_backend.c`, `c_stmt.c`,
and `c_discovery.c` to find every relevant location.

## Parameter-mode rules (current, normative)

These rules describe the state of the language as of Stage 6 of
the memory-safety overhaul. They are enforced unconditionally by
sema — no env flag, no opt-in.

- **Every non-extern function parameter must be explicit**:
  `view T`, `mod T`, `copy T`, or `own T`. There is no primitive
  exemption — `view Int` is required even though the C backend
  lowers it to the same pass-by-value machine code as a bare
  `Int` would. Modes are *source-level semantic intent*, not
  ABI.
- This gives Rae a uniform refactoring story: replacing a
  primitive parameter type with a richer struct doesn't change
  the parameter-mode declaration. `view Bool` and
  `view Visibility` share the same syntax.
- **Bare `T` params are no longer accepted. Hard compile error
  since Stage 5; extended to all types including primitives in
  Stage 6.** The diagnostic names the parameter and recommends
  the four explicit modes. `Any` and enums also require explicit
  modes (Stage 6 narrowed earlier exemptions). Externs are
  skipped because their parameter lists describe FFI shape, not
  Rae ownership.
- **An `Any` owns what it holds** (0.4.94): a number, a Bool, a Char, a
  String or none. A String put in it is copied (`own text` moves it),
  and copied and freed with the Any as with any type that owns memory.
  A `value: Any` parameter without a mode (as `log` has) and a
  `view Any` borrow. A struct or a List is not put in an Any. Cases 1679
  and 1680.
- **The legacy `val T` syntax is also a hard error** with a
  "use `copy T` instead" suggestion. `val` was deprecated when
  `copy` landed in Stage 3.
- **`view String` is the correct mode for read-only string
  parsing APIs.** Examples: `parseJson(source: view String)`,
  `parseScene(source: view String)`, `sceneNodeIndex(nodeId:
  view String)`, `applyComponentByName(name: view String)`. Use
  `own String` only if the function stores the string in a
  struct it owns.
- **Method-call receivers must preserve ownership / view
  classification.** Method-call `let` initializers MUST NOT be
  classified as owning by default: `let x: String =
  obj.list.copyAt(index: i)` aliases the slot, so auto-dropping `x`
  at scope end would free the slot's data. The compiler now
  body-inspects the resolved method via `rae_func_returns_alias`
  to decide owning vs aliasing, the same way it already handles
  ident-call initializers.
- **View-T rvalue call args must use stable named temps,** not
  fragile compound-literal wrappers. The old
  `(rae_View_T){ .ptr = (T[]){expr} }` form had a torn-read
  pathology under nested calls in the same enclosing block.
  Codegen now hoists each view-T prim_wrap arg into a named
  stack temp inside a statement expression that wraps the
  entire call, so each arg has a distinct stack slot whose
  lifetime matches the SE block.

- **Borrowing disjoint fields and element references** (two `mod` fields
  of one world at once; a `componentMod` ref held across calls; what
  the checker enforces vs merely permits; the element-reference
  validity rule) is specified in `docs/ecs-api-reference.md`
  §"Borrowing rules — disjoint fields and element references" (#812).

### Final verification numbers (2026-05-25, Stage 6)

- Unit tests: **313 passed, 0 failed** (includes new
  `482_bare_primitive_param_rejected` and
  `483_explicit_primitive_modes_accepted` tests asserting Stage 6)
- Example smoke tests: **50 passed, 0 failed**
- Bare-T / `val T` warnings anywhere in the codebase: **0**
  (the language no longer accepts them)
- Leak tests `43[1,3,4,5,6,7,9]` + `440` + `442` + `460`-`464` +
  `470`-`475`: green under `RAE_MEM_STATS=1`, 0 outstanding
- Mobile UI 20k-iteration stress: RSS plateau at ~5.8 MB, flat
  from iter 5k onwards, no linear leak

### Stage 6 implementation notes

- The migration also corrected a class of `copy T` ↔ `own T`
  mix-ups in container `set`/`add`/`insert` operations
  (`List(T).add`, `StringMap(V).set`, `IntMap(V).set`,
  `componentSet`). These functions STORE the value into a
  container, so `own T` is the semantic intent — `copy T` would
  cause a double deep-copy at the call site (caller pays for one
  copy, callee Stage 1 deep-copies again on field-init) which
  showed up as a sustained ~3 KB/1000-iter leak in the mobile UI
  stress test.
