# Rae Language Specification

**Version:** 0.3 (Strict)
**Scope:** Lexer, parser, AST, pretty-printer, VM, C backend

---

## 0. Design

Rae is a minimalistic language for code that humans and AI agents both read. It
is built around the **Entity Component System (ECS)** as its general
architecture — not only for games but as the default shape for programs of any
kind: data lives in components on entities, behavior lives in systems, and shared
state is a resource owned by a World or App rather than a global.

The language is deliberately **strict and explicit**, so a reader — person or
tool — never has to reconstruct missing information:

* **Types are always written** — there is no type inference (§2.4).
* **No module-level globals** — mutable/heap state lives on an owner (§2.5).
* **Parameter modes and named arguments are mandatory** (§5.1).
* **Struct literals are field-checked** — an unknown field name is a compile
  error (§2.4).
* **Naming conventions are enforced by the compiler** (§1.2).

See `README.md` / `AGENTS.md` for the fuller rationale, and
`docs/globals-and-app-ownership.md` for the ownership model behind §2.5.

---

## 1. Lexical Structure

### 1.0 Source Files

*   **Encoding:** Rae source files (`.rae`) must be encoded in **UTF-8**.
*   **Indentation:** Rae uses **2 spaces** for indentation. Tabs are prohibited for indentation.
*   **Line Endings:** Rae files must use LF (`\n`) line endings.

### 1.1 Comments

* **Line comment:** `# comment until newline`
* **Multiline comment:** `#[ comment across multiple lines ]#`

### 1.2 Identifiers

* Pattern: `[a-zA-Z_][a-zA-Z0-9_]*`
* **Naming Conventions (compiler-enforced — a violation is a compile error):**
  * Type, enum and module names MUST be `PascalCase` (e.g. `List`, `Map`, `Point`).
  * Everything else — functions, parameters, locals, struct fields, enum cases
    and constants — MUST be `camelCase` (e.g. `add`, `removeLast`, `maxRetries`).
  * `snake_case` and `SCREAMING_SNAKE_CASE` are rejected everywhere (an `_` in an
    identifier, or the wrong first-letter case, fails to compile).
  * The one exception is C-interop names, matching how `extern` is the C-boundary
    escape hatch: `extern` function names and their parameters name C symbols, a
    `type X: c_struct` name mirrors a C struct, and generated `lib/webgpu/`
    bindings mirror the WebGPU C API.
* Case-sensitive

### 1.3 Keywords

```
type func let var const ret spawn
view mod copy own val opt
if else match case
true false none
and or not is
pub priv extern pack default enum loop in
```

`const` is a value binding, not a special category — it holds a compile-time
constant (`const maxRetries: Int = 5`). (Contextual keywords used for modules —
`import`, `open`, `as` — are recognized only in directive position and are
ordinary identifiers elsewhere; see `docs/module-namespacing.md`.)

### 1.4 Literals

* **Integer:** `0 | [1-9][0-9]*`
* **Float:** `[0-9]+\.[0-9]*`
* **String:** `"text"` (supports `\n \t \\ \" {expression}`)
* **Raw String:** `r"text"` or `r#"text"#`
* **Char:** `'c'`
* **Boolean:** `true false`
* **None literal:** `none`

A numeric literal takes the type its context gives it: a binding
(`let small: UInt8 = 200`), an assignment, an argument, a return, a struct or
list literal field, or the typed operand on the other side of `+ - * / %`
(`small + 55` is `UInt8` arithmetic). Two rules follow:

* A literal must **fit** that type: `let big: UInt8 = 300` is an error
  ("300 does not fit UInt8 (0 to 255)"), never a value that wraps.
* A literal is **not cast to the type it already gets**: `var frameEnd: UInt64
  = 0 as UInt64` is an error ("the literal already is a UInt64 here; drop `as
  UInt64`"); write `var frameEnd: UInt64 = 0`. A cast that converts
  (`count as Float`, `2.75 as Int`) and a literal cast where no context gives
  the literal a type (`"{5 as UInt32}"`, `(3 as Float) / 2`) stay legal. An
  operator's RIGHT operand is typed by its left one (`small + 1`); a literal on
  the LEFT is not — the expression takes the left operand's type — so
  `(0.0 as Float64) - x` keeps its cast.

### 1.5 Operators and Punctuation

```
=  =>  +  -  *  /  %  ++  --
<  >  <=  >=  is
( )  { }  [ ]
,  :  .
```

### 1.6 Loops

`loop` is Rae's only loop keyword. It supports condition, three-clause,
collection, and unconditional forms:

```rae
# Condition loop
loop index < count {
  index = index + 1
}

# Three-clause loop. The initializer must be an inline `var` declaration.
loop var index: Int = 0, index < count, ++index {
  process(index: index)
}

# The same clauses may be separated by newlines instead of commas.
loop var index: Int = 0
  index < count
  index++ {
  process(index: index)
}

# Collection loop
loop let item: view Thing in things {
  process(item: item)
}

# A mutable owned value copy uses `var`.
loop var item: Thing in things {
  item = normalize(thing: item)
}

# Unconditional loop
loop {
  if finished {
    break
  }
}
```

Both prefix (`++index`) and postfix (`index++`) increment are supported. A
collection expression is evaluated once and its elements are visited in order.
Collection bindings require `let` or `var` and an explicit type. Reference
bindings (`view`/`mod`) are aliases and therefore require `let`; use `var` only
for an owned value copy whose binding is reassigned. No numeric range syntax is
defined by these forms.

---

## 2. Bindings and Aliasing

Rae distinguishes between **value replacement** and **storage aliasing**.

### 2.1 The `let` keyword

`let` is the only keyword for introducing local bindings. `def` is prohibited for locals.

### 2.2 Value replacement (`=`) vs Alias binding (`=>`)

*   **`=` (Copy/Replace)**: Replaces the value in the current storage. SEMANTIC: Always a deep copy.
*   **`=>` (Alias Binding)**: Creates a stable alias to an existing storage location. 
    *   `=>` is **required, and only legal, when the target type contains `view` or `mod` at any level** — `view T`, `mod T`, and also `opt view T` and `opt mod T`.
    *   Alias bindings are **bind-once**. Rebinding an alias (using `=>` again on the same name) is illegal.
    *   Copying *through* a `mod` alias using `=` is legal and modifies the underlying target.

The "at any level" rule keeps `=` honest. `=` produces an INDEPENDENT value; a
type whose payload is a reference cannot be copied independently, because
duplicating it would yield a second name onto the same storage. Requiring `=>`
for those types means `=` never has to be explained away for a special case.

Examples:
```rae
let v: Pos = { x: 5, y: 12 }
v = { x: 9, y: 9 }          # Legal: value copy

let w: mod Pos => transform.position()
w = { x: 1, y: 2 }          # Legal: copies value into aliased storage
# w => other.position()     # ERROR: alias rebinding is illegal
```

### 2.3 Semantic stability of `=` and `=>`

The meaning of `=` and `=>` is **fixed by the operator alone**. It does not vary
with the type on either side, with the size of that type, or with what the
compiler is able to optimize.

*   `=` means **copy**. The programmer reads `=` and knows a separate value is
    produced, whether the type is `Int` or a struct holding lists and strings.
*   `=>` means **bind**. The programmer reads `=>` and knows no independent value
    is produced; the name refers to storage that already exists.

Rae has no type-dependent assignment rule. There is no category of type that is
silently referenced by `=`, and none that is silently copied by `=>`.

**Optimization is permitted; reinterpretation is not.** A compiler may implement
a binding however it likes, provided every observable Rae semantic is preserved:

*   `view T` is a **window**, not a snapshot. If the underlying storage changes
    while the view is alive, reads through the view observe the new value. A
    compiler may implement a `view` as a physical copy ONLY where it can
    establish that no such change is observable during the binding's lifetime.
*   `mod T` requires **true aliasing**. Writes through the alias must be
    observable in the original. This is the meaning of `mod`, not a strategy for
    implementing it.
*   `=` may have its physical copy elided whenever the result is
    indistinguishable.

#### 2.3.1 The binding matrix

Every `let`/`var` line is one of these combinations. The rule is decided by
two facts the reader can see: the declared type of the binding, and whether
the right-hand side produces an **owned value** or hands back a **reference**
(a call declared `ret view T` / `ret mod T`, or a place — a named binding, a
field, an element).

| destination | source: owned value | source: reference / place |
|---|---|---|
| `T =` | **valid** — the binding takes ownership | **rejected** from a call (see below); **valid** from a named `view`/`mod` binding — the copy is visible because the source's viewness is declared nearby |
| `view T =` / `mod T =` | rejected — `=` never produces a shared handle (§2.2) | rejected — same |
| `view T =>` / `mod T =>` | **rejected** — see below | **valid** — this is what `=>` is for |

Two of these cells are load-bearing decisions rather than restatements:

**A reference binding cannot take an owned result.**

```rae
let t: view Track => makeTrack()   # ERROR: makeTrack returns ownership
let m: mod Track => makeTrack()    # ERROR: nothing else can even observe this
```

`=>` binds to storage that already exists. An owned return is a fresh value
whose ownership is being handed over — and a `view`/`mod` binding, by
definition, does not take ownership. Accepting this would force the compiler
to invent a hidden owner for the value (invisible storage, invisible drop
point), which is exactly the class of silent machinery Rae refuses. The
honest spelling costs nothing: `let t: Track = makeTrack()` transfers the
fresh value; it is a move, not a copy. To view an element rather than copy
it, use an accessor that returns a reference (`viewAt`, `viewGet`, `modAt`,
`modGet`, `componentView`, …).

The same applies to a literal right-hand side: `let v: view Track =>
{ title: "x" }` is rejected — there is no existing storage to view.

**An owned binding cannot take a reference-returning call.**

```rae
let t: Track = returnsView()       # ERROR: crosses view -> owned implicitly
```

Although "copy what the view refers to" is a coherent meaning, it hides a
potentially deep copy behind a call whose viewness is only visible at its
declaration. The copy must be spelled where it happens:

```rae
let source: view Track => returnsView()
let t: Track = source              # copy visible: source is declared view
```

The second line stays legal because the source's `view` declaration is in
local scope — the reader sees both the viewness and the copy on adjacent
lines.

The same holds for `ret`: a function that returns a value cannot return a
reference-returning call, because that `ret` is the same implicit copy:

```rae
func pick(lib: view Library) ret Track {
  ret returnsView()                # ERROR: crosses view -> owned implicitly
}

func pick(lib: view Library) ret Track {
  let source: view Track => returnsView()
  ret source                       # copy visible, as above
}
```

Forwarding the reference (`ret view returnsView()` from a function declared
`ret view Track`) is not a copy and stays legal (see below).

`if let` is NOT an exception to this table — it is the same matrix with a
presence test in front. An owned optional produced by a call is taken with
`= ` (ownership transfer); a reference optional is narrowed with `=>`; a view
binding to a produced owned optional is rejected here for the same reason as
above (§4.2).

### 2.4 Type Visibility Rule — no type inference

**Rae has no type inference, by design.** Every value binding — `let`, `var` or
`const` — writes its type on the left-hand side. A binding without a type is a
**compile error** (a parse error): the compiler asks for the type, it never
guesses one from the right-hand side. A struct is constructed with the type on
the LEFT and bare braces on the right (`let p: Point = { ... }`); the right side
must be type-free for the top-level expression.

With `ret`, where there is no left-hand side, the structural literal carries the
type at the return site: `ret Point { ... }`.

Legal:
```rae
let i: Int = 5
let v: Pos = { x: 5, y: 12 }
let v: Pos = {}
let v: Pos                      # declaration, default-initialized
const maxRetries: Int = 5
ret Color { r: 255, g: 0, b: 0, a: 255 }
```

Illegal:
```rae
let i = 5                       # ERROR: no type — Rae has no inference
let q = makeTrack()             # ERROR: no type — write `let q: Track = ...`
let i = Int { 5 }               # ERROR: type on wrong side
let v: Pos = Pos { x: 5 }       # ERROR: redundant type on RHS
ret { r: 255, g: 0, b: 0 }      # ERROR: structural literal must be typed in ret
```

What is *written* but never *inferred*: `if let v: T = opt` (you still write
`T`), a `=>` alias whose `view T` / `mod T` you write, and `loop var i: Int = 0`.
The ban is specifically on inferring the type of a binding from its initializer.

**Exception:** Nested structural literals MUST be typed when their type is not otherwise known from immediate context.
```rae
let t: Transform = {
  position: Pos { y: 12 }       # REQUIRED: Pos type is introduced here
}
```

**Struct-literal field names are checked.** Every field name in a struct literal
must be a real field of the struct — an unknown or renamed field name is a
compile error at the literal, not a mismatch discovered later by the C backend.
A field with a default may be omitted; only *unknown* names are rejected.
```rae
type Rect { position: Vec2, size: Vec2 }
let r: Rect = { x: 0, y: 0, w: 1, h: 1 }   # ERROR: Rect has no field `x`/`w`/…
```

### 2.5 No module-level globals

There is no hidden, program-wide, mutable channel between functions. At module
(file) level:

* A **`var`** (mutable global state) and a **`let` that owns heap** (a `String`,
  `List`, `Map`, or any struct carrying heap) are a **compile error** — anywhere,
  no exemption. (The rule shipped in phases — warning, then a `lib/`-scoped
  error, now universal.)
* A **`const`** and a **`let` bound to a literal** (a POD or string literal) are
  allowed — those are constants, not state. A constant `let` should usually just
  be spelled `const`.

Shared state instead has an **owner**: a singleton is a resource on a **World or
App** and is threaded explicitly through the `mod`/`view` parameter that already
says who may touch it (e.g. a former `var activeTheme` becomes `app.theme`). This
is the ECS architecture doing the work the language points toward. Full rationale
and the migration model: `docs/globals-and-app-ownership.md`.

---

## 3. Memory Safety and Initialization

Rae guarantees that all memory is initialized before use. Every variable and type member is automatically assigned a default value.

### 3.1 Default Values

| Type | Default Value | Literal Syntax |
|------|---------------|----------------|
| `Int` | `0` | `0` |
| `Float` | `0.0` | `0.0` |
| `Bool` | `false` | `false` |
| `String` | `""` | `""` |
| `opt T` | `none` | `none` |
| `T` (struct) | All members defaulted | `T {}` |

### 3.2 Explicit Default Literal

The canonical expression for a default value of a type `T` is `T {}`.
```rae
let result: Int = v.some(that: (o or Pos {}))
```

---

## 4. Optionality and References

### 4.1 The `opt` rule

*   `opt T` represents an optional owned value.
*   `opt` members in types are allowed.
*   `opt` parameters are allowed.
*   **`opt view T` and `opt mod T` are allowed**, in exactly the positions any
    reference is allowed: function parameters, return types, and local bindings
    (§4.3). They are bound with `=>`, per §2.2.

`opt` composes with the reference modes rather than competing with them.
Optionality adds no lifetime obligation to a reference: the `none` case has no
referent at all, and the `some` case carries exactly the obligation `view T` or
`mod T` already carries. The rule that keeps stored references from outliving
their target is §4.3, which excludes ALL references from type members — optional
or not — so `opt` is not what creates that risk.

```rae
func selected(list: view Playlist) ret opt view Track
func draw(scene: view Scene, highlight: opt view Track)

let sel: opt view Track => selected(list: playlist)
```

An `opt view T` / `opt mod T` parameter takes `none`, a `T` (`view x`,
`mod x`), another optional reference, or an optional VALUE (`opt T`): the
callee's reference names the optional's payload when there is one and is
`none` when there is not — so a `mod` writes into the payload in place. The
same holds for every `T`, numbers, `Bool` and `String` included.

An earlier version of this specification prohibited these types, citing hidden
lifetime complexity. That rationale did not hold: the complexity it named is
handled by §4.3, and forbidding them made optionality behave differently
depending on whether its payload was a value or a reference — the type-dependent
rule §2.3 exists to rule out.

An optional is never used as the value inside it. Reading a field of an `opt T`
or `opt view T`, calling a method on it, passing it to a parameter that is not
`opt`, using it in arithmetic or binding it to a non-optional name is a compile
error; narrow it first (§4.2) — a stored optional with `if let x: view T =>`, a
call's optional value with `if let x: T =`, or `match let`. What needs no
narrowing: comparing it with `none` (`is none` / `is not none`), formatting it
(`"{x}"`, `x.toString()`, which write `none`), and passing it to an `opt`
parameter.

### 4.2 Binding the payload of an optional (`if let`)

`if let` conditionally introduces a binding to the value inside an optional, for
the duration of the branch.

```rae
if let track: view Track => library.current {
    log("{track.title}")
} else {
    log("nothing playing")
}
```

`if let` adds a presence test to an ordinary binding — nothing more. It does
not create an owner, extend a lifetime, or change what `=` and `=>` mean. Which
form is legal therefore follows entirely from §2.3.1, applied to the payload:

*   **`=>` with `view T` / `mod T`** is legal exactly where a plain binding to
    the payload would be: when the optional is a **reference** (`opt view T`,
    `opt mod T` — the reference already names storage that exists elsewhere),
    or when it is an owned optional stored in a **place** (a field, an element,
    a named binding — the payload's storage is the place itself, and the view
    points into it). `library.current` above is the place case.
*   **`= ` with owned `T`** is legal when the right-hand side is a **produced**
    owned optional — a call returning `opt T`. This is ownership transfer, the
    same `=` as `let t: Track = makeTrack()`: the binding takes the fresh
    payload, owns it for the branch (an ordinary lexical scope), and drops it
    at the end. Nothing pre-existing is copied, so no copy is hidden.

```rae
if let track: Track = getTrack() {      # getTrack() ret opt Track — take it
    log("{track.title}")
}

if let track: view Track => getTrackView() {   # ret opt view Track — view it
    log("{track.title}")
}
```

*   The combinations those rules exclude are errors for the same reasons as
    their plain-`let` counterparts (§2.3.1):

```rae
if let track: view Track => getTrack()   # ERROR: an owned result has no owner
                                         # here — a view binding refuses
                                         # ownership, and `if` adds only a
                                         # presence test, not an owner
if let track: Track = library.current    # ERROR: hides a deep copy of a place;
                                          # view it, and copy in the branch
```

    A copy from a place is written as an ordinary statement inside the branch,
    where it is visible as a copy:

```rae
if let track: view Track => library.current {
    let mine: Track = track          # explicit copy, if one is wanted
}
```

This is a design pressure, not a workaround: a function that wants callers to
**view** must say so in its type — `ret opt view Track`. A function declaring
`ret opt Track` is offering ownership, and the caller takes it or does not
call.

*   The binding is in scope only within the `if` branch. It is not in scope in
    the `else` branch, where by definition there is no value.
*   Bind-once applies (§2.2): the name introduced by `if let` may not be rebound.
*   `mod` narrowing writes through to the optional's payload:

```rae
if let track: mod Track => library.current {
    track.plays = track.plays + 1    # the stored track is updated
}
```

`if let` NARROWS an optional: inside the branch, the name denotes the payload —
owned, `view T` or `mod T`, per the rules above — and the branch is entered only
when there is one. For `opt view T` and `opt mod T`, narrowing yields a
reference to the same storage the optional referenced, not a second level of
indirection.

Narrowing is the preferred way to reach the value inside an optional even where
a local of reference-optional type would be legal, because absence is handled
structurally by the branch rather than by a check the programmer must remember
to write.

The right-hand side may be any expression producing an optional, including a
function call — the binding form just has to match what the call hands back:

```rae
if let seconds: Int = durations.get(k: "intro") { ... }        # opt Int: take it
if let track: view Track => byName.viewGet(key: "intro") { ... } # opt view: view it
```

(Earlier drafts let a `view` binding take a produced owned optional by making
the if statement own the value. That was an invented ownership rule — an owner
appearing in no declaration, existing for one statement kind only — and it is
withdrawn. §2.3.1 applies inside `if let` unchanged.)

`is none` and `is not none` remain available and are preferred where the value
itself is not wanted:

```rae
if found is none {
    ret noEntity()
}
```

### 4.3 Aliasing Scope

`mod T` and `view T` references are short-lived handles.
*   They may appear in: function parameters, return types, and local bindings.
*   They **MUST NOT** be used as members of types.

#### 4.3.1 A returned reference must outlive the call

A function that returns `view T` or `mod T` hands the caller a reference, so
whatever it names **MUST** still exist after the function returns. Three
things satisfy that, and only those three:

*   a **parameter** (the caller owns that storage) — except a `view` number,
    `Bool` or `Char`, which is passed by value: the callee holds a copy, so a
    reference to it is an error like one to a local (declare the function
    `ret Int` and return the value, or take the parameter as `mod`),
*   a **global**, and
*   anything reached through one of those — a field, an element, or a
    reference returned by another function and forwarded on.

A `let`/`var` in the function's own body does not: its storage dies at `ret`.
Returning a reference to one is an error — *reference escapes local storage*.

In a function that returns a reference, a bare `ret x` (or `ret x.field`)
means `ret view x` (`ret mod x` for a `ret mod` function): when `x` is itself
a reference binding, that reference is handed back as it is, and the same
rules apply to both spellings.

Neither does a **temporary** — a value produced by the expression itself,
with no storage of its own. So a reference to a value-returning call is an
error too:

```rae
func pick(tracks: view List(Track)) ret opt view Track {
  ret view tracks.at(index: 0)   # ERROR: `at` returns T — a value
}
```

`at` is declared `ret T`, so its result is a fresh value that dies with
`pick`. To hand back a window into the list, the accessor itself has to
return a reference. Forwarding one is fine, because the reference then names
storage that already outlives both calls:

```rae
func forward(lib: view Library) ret opt view Track {
  ret view nowPlaying(lib: view lib)   # OK: nowPlaying returns a reference
}
```

The same rule applies to arguments: if a call returns a reference, passing it
a temporary is an error, because the returned reference may point into
something that dies at the end of the statement.

```rae
let a: mod Int => xMod({ x: 1 })   # ERROR: reference to a temporary literal
```

Passing a temporary to a `view` parameter of a **value**-returning function is
fine — the temporary outlives the call.

---

## 5. Core Language Rules

### 5.1 Functions

* All function parameters are **named**.
* **Positional First Argument:** The first argument of a function call can be passed positionally if it is unambiguous (e.g. `log("Hi")`).
* Functions with a return type must use an explicit `ret` statement.

#### 5.1.1 Parameter Passing Semantics

**Every parameter states its mode explicitly** — `view`, `copy`, `mod` or
`own`. A bare `x: T` with no mode is a **compile error**; there is no default
mode. Writing the mode means a call site tells the reader what the function does
to their value without going to the declaration.

*   **`view T`**: a read-only reference; does not transfer ownership.
*   **`mod T`**: a mutable reference; may write back into the caller's value.
*   **`copy T`**: passed by value (a copy); the function owns its copy to mutate
    locally without affecting the caller.
*   **`own T`**: ownership of the argument is transferred into the function.
*   **Optimization (SVO)**: the compiler may internally pass small, trivially
    copyable types (e.g. `Int`, `Float`, `Vec2`, `Color`) by value even when
    declared `view`, provided it does not change observable semantics.

Examples:
```rae
func draw(p: view Point)      # read-only reference (mode is mandatory)
func move(p: mod Point)       # mutable reference
func update(p: copy Point)    # passed by value (an owned copy)
```

#### 5.1.2 Default parameter values

A `view`, `copy` or `own` parameter may have a default, written after its type:
`func load(prefix: view String, facesOnly: view Bool = false)`. A call may leave out
any parameter that has one; the arguments it gives keep the parameters' order, so
`load(prefix: "x")` and `load(prefix: "x", facesOnly: true)` are the two spellings.
The default is a compile-time value (a literal, `none`, an enum case, a constant,
arithmetic on them, a struct or list literal of them), the same at every call. A
`mod` parameter has none, and an overload that a call could mean as well as a
function with its defaults left out is an error (`docs/default-parameters.md`).

### 5.2 Indexing

* `[]` is reserved **exclusively for indexing**.

### 5.3 Member-Call Syntax Sugar

Any function whose first parameter matches a type `T` can be called using member syntax on an expression of type `T`: `p.x()` desugars to `x(p)`.

---

**End of Rae Specification v0.3**

### 5.4 Constructors, destructors and copies by name

Three function names are reserved by shape (`docs/constructors-and-destructors.md`):

- **`create`** — a constructor of `T` is any function named `create` whose return
  type is `T` or `opt T`. A bare `create(...)` is resolved by the type of the
  position it appears in, exactly where an untyped struct literal is legal: a
  typed binding, an `if let` binding, a call argument, a struct-literal field.
  `T.create(...)` (and `List(String).create(...)`) names the type where nothing
  expects one, such as `ret`. Generic types bind their arguments from the
  expected type. At most one `create` per type and argument count is visible.
- **`drop`** — `func drop(this: mod T)` in T's module is T's destructor. The
  compiler runs it wherever a T is released (scope exit, `ret`, `break`/`continue`,
  reassignment, an `own` parameter, a field, a `List` element, an optional),
  before the fields drop in reverse declaration order, once per value that was
  not moved out. `value.drop()` consumes the binding; a later use is an error
  until it is assigned again. Any other function named `drop` on a user type
  is an error.
- **`copy`** — `func copy(this: view T) ret T` in T's module is T's copy, and is
  what `=` means for T: an owning binding from a place, a `copy` parameter, a
  literal field without `own`, a `copyAt`, a whole-container copy and a
  structural copy of a containing struct all call it. A type with a destructor
  and no `copy` cannot be copied at all; it moves with `own` and is borrowed
  with `view`/`mod`. `copy` is also the parameter-mode keyword; it is accepted
  as a name after `func` and after `.`.
### 5.5 Several results

A function can have several results. Each has a label:

```rae
func divide(a: view Int, b: view Int) ret quotient: Int, remainder: Int {
  ret quotient: a / b, remainder: a % b
}

func parse(text: view String) ret value: Int, error: opt String {
  if text.length() is 0 {
    ret value: 0, error: "nothing to parse"
  }
  ret value: text.length(), error: none
}
```

- **Every `ret` gives every result, by its label**, in any order. A `ret` that gives only some of
  them, one without labels, a label twice or an unknown label is an error. Each value is checked
  against the type of its own result.
- **The call is taken apart where it is made**, in one statement: each local with its type, `=` and
  the label of the result it takes, then `=` and the call.

  ```rae
  let quotient: Int = quotient, var rest: Int = remainder = divide(a: 7, b: 2)
  let value: Int = value, let error: opt String = error = parse(text: "four")
  ```

  A local may have the name of the label it takes (the word after the inner `=` is a label of the
  called function, never a value in scope). `let` and `var` are chosen per local, and a `let` is
  frozen as any other. Every result goes to a local, and the written type must be the result's.
  `rae format` writes a local per line when the statement does not fit in 100 columns.
- **A `ret` may pass on another function's results whole**, when they are its own: the same
  labels, each of the same type (their order may differ). Nothing else is given in that `ret`.

  ```rae
  func readAll(socketId: view SocketId) ret bytes: Int, status: NetStatus {
    ret socketRead(socketId: socketId, maxBytes: 4096)
  }
  ```

  Results that differ are taken apart first, then given by label.
- **Such a call is no value anywhere else**: not the right side of a plain `let`, not an argument,
  not the subject of a `match` or an `if let`, and not what a `spawn` starts (a Task has one
  result).
- **Ownership is that of any result.** The caller owns what it binds. In a `ret`, a local of the
  function moves out (also written `own name`), a place is copied (a field, a parameter that is a
  `view`), and what a call or a text makes is given as it is. A local that two values of one `ret`
  name, or that a `defer` still uses, is copied.
- The call may be a function's, a method's (`box.split()`), a generic function's (each instance
  has its own results) or a module's function by the module's name. A result is a value, never a
  `view` or a `mod`. An `extern` or `cExport` function has one result.
- There are no tuples: results have labels, not positions, and several results are not a type. A
  group of values that is stored, passed on or returned through several functions is a named
  struct.
- **A function with one result is compiled as it always was.** Several results are one C struct
  returned by value: the same cost as returning a named struct (measured: 50 000 000 calls take
  72 ms either way).

