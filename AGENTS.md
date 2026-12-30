# AGENTS.md — Codex working instructions (Rae compiler)

This repository contains the **Rae programming language compiler**.  
Codex is used as an implementation agent, while the human maintains architectural direction, language design, and final decisions.

These instructions define **how Codex should work**, communicate progress, and interact with the surrounding workflow.

---

## Global Language Rules (MUST BE ENFORCED)

### Mandates:
- **Timeouts**: ALWAYS run long-running commands (builds, tests, examples) with explicit timeouts (e.g. `timeout 60 ...` or `perl -e 'alarm shift; exec @ARGV' 60 ...`) to prevent infinite hangs.

### Naming conventions (language-wide, normative):
- Function names MUST be `camelCase` (e.g. `add`, `removeLast`, `ensureCapacity`)
- Type names MUST be `PascalCase` (e.g. `List`, `Map`, `HashMap`, `Ptr`)
- EVERYTHING that is NOT a type is `camelCase` — functions, parameters, locals,
  struct fields, enum cases, AND constants. A `const` is a value binding, not a
  special category: write `const serialize: Int = 1`, `const maxRetries: Int = 5`.
- `snake_case` and `SHOUTING_SNAKE_CASE` are BANNED, everywhere, no exceptions.
  They are C / other-language habits, not Rae. In particular constants are NOT
  `SCREAMING_SNAKE_CASE` (that is the single most common way this slips in) — a
  const named `SERIALIZE` or `MAX_RETRIES` is wrong; use `serialize` /
  `maxRetries`. Enum cases are `camelCase` too (`roundedRect`, not `ROUNDED_RECT`).
- Violations MUST produce a compiler diagnostic

### US English spelling, in code and in the UI:
- Rae uses **US English spelling** everywhere: identifiers, comments, docs,
  UI text, data keys, file names (2026-10-28: "this is a
  code naming thing"). `color`, `center`/`centered`, `meter`, `gray`,
  `behavior`, `neighbor`, `favorite`, `license`, `catalog`, `artifact`,
  `judgment`, `tire`, `program` (a program; `programmer` is the same in
  both); `-ize` verbs (`initialize`, `normalize`, `serialize`, `optimize`,
  `recognize`, `stylized`, `analyze`); one `l` before an ending
  (`canceled`, `traveled`, `labeled`, `modeled`, `signaled`).
- NOT `colour`, `centre`, `metre`, `grey`, `behaviour`, `-ise`/`-isation`,
  `cancelled`, `programme`. The tree was swept on 2026-10-28; a British
  spelling is now a slip, like a `snake_case` name.
- Names that come from outside keep their own spelling: the C APIs and
  their generated bindings (wgpu's `WGPUGLFenceBehaviour`, lodepng's
  `LCT_GREY`) and vendored code (`third_party/`, `lodepng`, `stb`).

### File and folder names follow the same rule — no `snake_case` on disk either:
- A MODULE's name is spelled in code at every `import`/`open` and every
  qualified call (`GpuTiming.createGpuTiming()`). `snake_case` there is the same
  C habit as a `snake_case` identifier, so it is banned too.
- **A module is a `PascalCase` FILE or a `PascalCase` FOLDER; any other folder
  is `camelCase`** (docs/module-model-options.md). A module is a namespace,
  spelled like a type — `GpuTiming.rae`, `CameraRig.rae`, `Vec3.rae`,
  `Math.rae`, and EQUALLY `WorldBiome.rae`, `NoiseWgsl.rae`. There is NO "bag of
  functions stays camelCase" exception: every module is PascalCase whether or
  not it has a single owning type. A **module folder** (`lib/Gpu2d/`) is ONE
  module: every `.rae` file in it and in its camelCase subfolders, called as
  `Gpu2d.` with one `import Gpu2d`; the files' own names do not matter (they are
  storage, PascalCase like every `.rae` file), and code that uses the module
  cannot tell a file from a folder. A PascalCase subfolder of a module folder is
  a module of its own. A **plain folder** is camelCase and only part of a path —
  `ui/`, `ecs/`, `webgpu/`, `compress/`, `legacyRaylib/`. A file and a folder of
  one name in one place is an error. A program's own tree follows the same rule
  (since 0.3.178): `game/Hud/` is the module `Hud`, seen from the rest of the
  program with no import like every program file, while a camelCase folder only
  breaks a tie between two same-named functions (`enemies.tick()`).
- **"Package" means a `.raepack` package** (a versioned dependency such as
  `packages/audio`), never a plain folder.
- The import separator is `/` (never `.`): `import ui/RenderSystem`,
  `open ecs/hierarchySystem/HierarchySystem`, `import Gpu2d`. An import and a
  qualifier are spelled exactly as on disk, with the same upper and lower case
  (`import vec3` is an error even where the filesystem ignores case). The
  program entry file is the `Main` module — `Main.rae`.
- **There is no lowercase-file exception any more: EVERY `.rae` file is
  PascalCase.** `core` used to be the one lowercase module; it is now the
  package `lib/core/` (`Core.rae`, `List.rae`), a camelCase folder with
  PascalCase files like every other package. It is still the prelude —
  auto-loaded and auto-opened, so `log(x)` and `List` are bare-callable with no
  import — but the folder name being `core` is just the normal camelCase-folder
  rule, not a special case (#818).
- **Rule of thumb — core vs collections:** put a type in `core/` only if the
  *compiler itself* understands it (like `List`, which collection loops and the
  ECS are built on). A data structure written in ordinary Rae over `List`/
  `Buffer` — the hash maps, and future `Set`/`Queue`/`RingBuffer` — goes in the
  `collections/` folder, which is NOT in the prelude: you `open collections/
  StringMap` to use it. core = what the language needs; collections = a library
  you ask for (#819, see `docs/collections.md`).
- Exceptions that keep their existing spelling:
  - Number-prefixed example/test directories (`106_*`, `414_*`, `550_*`) are a
    separate bucket scheme, not packages, and keep their names.
  - Non-module data on disk is not a module and is not renamed: shader assets
    (`*.wgsl`), `.raescene` files, images and other assets are referenced only by
    string paths. And the generated `lib/webgpu/` bindings mirror the WebGPU C
    API verbatim, so their `WGPU*` symbol names keep the C spelling — the same
    C-boundary exception `extern` gets.
- When you rename a module, update every `import`/`open` path and every
  `oldName.` qualifier that referenced it (they live in code, never in strings —
  a `"lib/foo_bar.wgsl"` asset path is a string and stays). A plain-folder
  rename only changes the folder component of import paths — the file component
  stays PascalCase (`gfx/Texture` -> `graphics/Texture`).
  Splitting a module FILE into a module FOLDER of the same name changes no
  import and no qualifier.

### No single-letter names for parameters or meaningful locals:
- Write `state`, `settings`, `world` — not `s`, `c`, `w`. A single letter says
  nothing about what it holds, and the reader has to scroll back to the
  signature to find out.
- It is WORSE IN RAE THAN ELSEWHERE, because arguments are named at the call
  site: the parameter name is what a reader sees at every call. `syncUi(world:
  world, s: state)` puts a meaningless label in front of a meaningful value;
  `syncUi(world: world, state: state)` reads. A one-letter parameter makes the
  language's best readability feature carry no information.
- Loop counters (`i`, `j`) and genuinely conventional maths coordinates (`x`,
  `y`, `z`, `w`) are fine — those names ARE the meaning. (`dt` is NOT — spell it
  `deltaTime`; see the no-abbreviations rule below.)
- Not yet swept through existing code. Fix it in files you are already editing;
  do not open a mass rename.

### No abbreviations — a binding is named for what it HOLDS (usually its type):
- `cam` -> `cameraSystem`, `io` -> `inputSystem`, `ctx` -> `context`,
  `cfg` -> `config`, `tmp` -> `temporary`. An abbreviation makes the reader
  decode it and, because arguments are named at the call site, stamps the
  decoded-in-your-head short form onto every call — the exact spot the language
  wants to READ. Write the whole word.
- **A local/parameter that holds ONE instance of a type is named the camelCase
  of that type**: `renderSystem: RenderSystem`, `world: GameWorld`,
  `settings: Settings`. This is the default; reach for a different name only when
  it says something the type does not (a ROLE: `previous`/`current`, `source`/
  `destination`, `hero`/`crowd`).
- **An id/handle is named for the ID, not for the thing it points at.** The
  whole type name is lowercased, including `Id`: `entityId: EntityId`, never
  `entity: EntityId`. `entity` suggests you are holding the entity (its
  components, its data), but you only have its id, so the reader draws the
  wrong conclusion at every call site (`componentView(this: table, entityId:
  entityId)`). The same goes for any `…Id` / handle type (`nodeId: NodeId`,
  `meshHandle: MeshHandle`). When a role is added, the `Id` suffix stays:
  `rootEntityId`, `hoveredEntityId`, `targetEntityId`, not `rootEntity`. A
  plain `Int` index into an entity array is not an id either, so name it
  `entityIndex`. A function that RETURNS an id and is named by a noun follows
  the same rule (`editAreaEntityId()`, `nodeEntityId(...)`). A function named by
  a VERB keeps `Entity`, because it names the action on the entity rather than a
  held id: `createEntity`, `noEntity`, `allocEntity`, `findPageRootEntity`,
  `hitTestEntity`, `destroyEntity`. (The whole tree was migrated in two sweeps:
  the bare `entity` bindings, then the role-prefixed `…Entity` names.)
- **Resolve a name conflict by making the name MORE specific, never by
  abbreviating.** Two cameras are `playerCamera` and `debugCamera`, not `cam1`/
  `cam2` or `cam`/`c`. Add words; do not remove them. `io` is doubly wrong — it
  is an abbreviation AND misleading (it reads as filesystem/stream I/O, not an
  input-system state).
- **The ONE exception: an established initialism that IS the thing's real,
  universally-recognized name** — where spelling it out would read as wrong or
  pedantic to any practitioner. `ui`/`Ui` (user interface — `UiSystem`,
  `uiWorld`) is the case that prompted this rule and is explicitly fine. So are
  `id` (identifier — `EntityId`, `nodeId`), the hardware/format/protocol
  initialisms (`gpu`, `cpu`, `api`, `json`, `html`, `css`, `url`, `uri`, `http`,
  `png`, `wgsl`, `sdf`), the color initialisms tied to the already-allowed
  `r`/`g`/`b`/`a` (`rgb`, `rgba`, `hsl`), and the dimensional tags `2d`/`3d`
  (`World3d`, `Gpu2d`), and `ms` for milliseconds, the unit's own SI symbol
  (`timeoutMs`, `frameMs`). Plus the maths coordinates already blessed above
  (`x`/`y`/`z`/`w`, `r`/`g`/`b`/`a`) and loop counters `i`/`j`.
  - **Case an initialism as an ordinary word** (the PascalCase/camelCase rule
    still applies): `Ui`, `Id`, `Gpu`, `Json`, `Html`, `Url` — NEVER `UI`, `ID`,
    `GPU`, `JSON`, `HTML`. So `EntityId` and `Gpu2d`, not `EntityID` / `GPU2D`.
  - This is a **CLOSED set of real names, not a license for short names.** It
    does NOT reopen ad-hoc contractions: `cam`, `ctx`, `cfg`, `tmp`, `btn`,
    `msg`, `idx`, `elem` are still banned — they abbreviate a WORD, they are not
    the thing's name. Two specific bans worth calling out: `io` (spell the intent
    — `input`/`output`; `io` reads as stream I/O AND was misused for an
    input-system state) and `dt` (spell it `deltaTime`; it abbreviates the two
    words "delta time", it is not an initialism-name). And `Sec` for seconds is
    banned too (decision 2026-11-12): it shortens the word, it is not the unit's
    symbol (that is `s`), so write `Seconds` — `delaySeconds`, `periodSeconds`,
    `timeoutSeconds`, also in `.raescene` data keys. `Ms` stays allowed.
  - **The allowed set and its EXACT spelling** (casing follows the
    PascalCase-type / camelCase-everything-else rule — the initialism is one
    word, only its first letter capitalizes in a type):

    | concept | camelCase (value) | PascalCase (in a type) |
    |---|---|---|
    | user interface | `ui`, `uiWorld` | `Ui`, `UiSystem`, `UiWorld` |
    | identifier | `id`, `nodeId` | `Id`, `EntityId` |
    | 2D / 3D | `world2d`, `gpu3d` | `World2d`, `Gpu3d` |
    | GPU / CPU | `gpu`, `cpu` | `Gpu`, `Cpu` |
    | API | `api` | `Api` |
    | JSON | `json` | `Json` |
    | HTML / CSS | `html`, `css` | `Html`, `Css` |
    | URL / URI | `url`, `uri` | `Url`, `Uri` |
    | HTTP | `http` | `Http` |
    | PNG | `png` | `Png` |
    | WGSL | `wgsl` | `Wgsl` |
    | SDF | `sdf` | `Sdf` |
    | RGB / RGBA / HSL | `rgb`, `rgba`, `hsl` | `Rgb`, `Rgba`, `Hsl` |
    | milliseconds (a unit suffix) | `ms`, `timeoutMs`, `frameMs` | `Ms`, `FrameMs` |

    Maths coordinates `x`/`y`/`z`/`w`, color channels `r`/`g`/`b`/`a`, and loop
    counters `i`/`j` stay single-letter (those letters ARE the meaning).
- Same phasing as the single-letter rule: fix it in files you are already
  editing; do not open a mass rename of unrelated code.
- **This rule is for names in code, not for the language's keywords.** It covers
  what a program names: bindings, parameters, fields, functions, types, modules.
  Keywords are a small fixed vocabulary that every reader learns once, and Rae
  already has short ones (`ret`, `mod`, `func`, `opt`, `var`, `const`, `enum`,
  `priv`, `pub`, `shl`, `shr`), so a new keyword may be short too. A keyword of
  more than one word is camelCase (`taskScope`, `parallelLoop`, `mainLoop`,
  `cExport`), never all lowercase or `snake_case` (`cheader` is an older
  lowercase one; do not copy its form).

### NO type inference — every binding is written with its type (by design):
- Rae has **no type inference and it is strictly FORBIDDEN to add it.** Types are
  mandatory. Every `let`/`var`/`const` value binding states its type on the
  left-hand side: `let count: Int = 5`, `let track: Track = loadTrack(...)`,
  `const maxRetries: Int = 5`.
- A binding with no type is a **compile error** (enforced in the parser): the
  spellings `let count = 5` and `let q = makeR()` (type inferred from the RHS)
  are rejected, not accepted as a convenience. Never write them, and never
  "restore" inference to make code shorter.
- This is the same rule as named arguments and parameter modes: the type of a
  local is information the reader (human or tool) needs on the page, not
  reconstructed from the right-hand side or an editor hover. An inferred binding
  also hides a wrong/changed RHS type until it surfaces far away; a written type
  is checked at the binding.
- A **struct is constructed with the type on the LEFT and bare braces on the
  right** — `let p: Point = { x: 1, y: 2 }`, NOT `let p = Point { x: 1, y: 2 }`
  (no LHS type) and NOT `let p: Point = Point { ... }` (type written twice). In a
  `ret`, where there is no LHS, the literal carries the type: `ret Point { ... }`,
  and a list literal likewise: `ret List(Point) { ... }` (a bare `ret { ... }` is an
  error, never inferred from the return type).
- What is written but not "inferred": `if let v: T = opt` (you still write `T`),
  aliases whose `view T`/`mod T` you write (`let v: view T = place`), and
  `loop var i: Int = 0`. The
  ban is specifically on inferring the type of a binding from its initializer.

### `const` / `let` / `var` — and a `let` is FROZEN (docs/let-is-frozen.md):
- Rae has Nim's three bindings (decision 2026-10-07):
  `const` is a compile-time value (literals, other consts, enum cases and
  arithmetic and comparisons of them); `let` is a runtime value that is **frozen as a whole**
  — like Rust's `let` or a Swift struct `let`, nothing in it changes after
  that line: no `x.field = ...`, no `x.list.add(...)`, no `x` or `x.part`
  passed to a `mod` parameter, at any depth; `var` is the only mutable one.
- Enforced since compiler 0.1.200: a write into a `let` is a compile error
  naming the binding's line. If you change it, it is `var`.
- Every VALUE binding has both forms: `let`/`var`, `if let`/`if var`,
  `loop let x: T in`/`loop var x: T in` (a mutable copy of each element).
  Aliases (`view`/`mod`) have only `let`. Write `if var x: T = opt`
  for a payload you change — never `if let tmp ... { var x = own tmp`.
- Edges: a `let` holding a `Ptr`/`Buffer`, a GPU/entity handle or a
  `mod`/`view` alias freezes the HANDLE, not what it points at (writing
  through it is fine); `if let` and alias bindings make new bindings.
- **`=` is the only binder; the mode on the line says what a binding is**
  (decision 2026-10-20, docs/binding-modes-design.md §1). `=`
  initializes a binding of the declared type; `view T` and `mod T` are types
  whose values are aliases, exactly as they already are for parameters and
  `loop let`. Aliasing is marked by the mode keyword everywhere, and nowhere
  else: `let x: T = v` is a fresh deep copy, `let x: view T = place` /
  `let x: mod T = place` an alias, `own y` on the right a move, `copy y` a duplicate that leaves `y` (also
  as an argument to an `own` parameter: `list.add(value: copy path)`, never `"{path}"`). `=>` is a
  compile error since 0.2.96 ("alias bindings use `=`"; `rae format`
  rewrites an old file).
- **`=` on any line after the declaration WRITES into the place the name
  denotes; an alias is never rebound.** After `let m: mod Particle =
  world.a`, the line `m = world.b` deep-copies `world.b` INTO `world.a`, and
  `world.b` stays independent. A `view` on the left of such a line is an
  error. `var x: view T` / `var x: mod T` / `loop var x: mod T in list` are
  errors ("aliases are bind-once"), and a `mod` alias, `mod` loop or `mod`
  argument of a `let` is the frozen-`let` error. One case per row of the
  table: compiler/tests/cases/1173–1183.
- **Prefer `let`.** Write `let` by default and `var` only for a binding the
  code genuinely changes (a loop counter, an accumulator, a value built up
  step by step). A reader sees `let` and knows the value is settled at that
  line; every `var` makes them scan the rest of the function for writes.
- **Keep the `var` small.** When one part of a value needs setting up before
  the whole is built, make the PART the short-lived `var`, set it up, then
  construct the whole as `let` (`var batches: Batches = ...; setup(batch:
  batches.x); let app: App = { batches: batches ... }`) — rather than making
  the whole value a `var` to patch it afterwards.

### Per-platform code: `when` and `Target` (docs/platform-conditional-code.md):
- `when <compile-time Bool> { … } else when … { … } else { … }` selects code
  per target, around statements or around declarations (func, extern, type,
  enum, const). Every branch is parsed and formatted; only the selected one
  is checked and compiled. A declaration in another branch does not exist,
  so naming it is the ordinary unknown-name error. `when` is never a value,
  and its condition is only consts, enum cases, `true`/`false`, numbers,
  `is`, `is not`, `and`, `or`, `not`, arithmetic and `<` `<=` `>` `>=`.
- The target is the prelude module `Target`, always written qualified
  (`Target.os`). Test the narrowest thing that is true:
  - **a capability** you define next to the code that needs it, the
    preferred test: `const hasKqueue: Bool = Target.isApple or Target.isBsd`,
    then `when hasKqueue`;
  - **a family** for a shared API: `Target.isApple`, `isBsd`,
    `isLinuxKernel`, `isUnix`, `isMobileOs`, `isDesktopOs`, `isNative`;
  - **an exact value** only for a genuinely OS-specific API:
    `when Target.os is Os.openbsd`.
- The device a build runs on (touch, screen size, which browser) is never a
  `when`: it is a runtime question, answered with `if`.
- Keep the Rae fallback in the `else` branch (the fastest implementation
  wins, see the runtime C rule). `rae build --target-os <os> --target-arch
  <arch>` type-checks another target without emitting anything, and
  `rae build --check-targets` does it for every real target.
- A lib/ module that starts using `when` must be imported by
  `compiler/tests/checkTargets/Main.rae`. The pre-suite case
  `tools/check-targets.sh` checks that entry for every target and fails if
  a module is missing, so a branch for a platform this machine never
  builds cannot rot.

### NO globals — mutable module-level state is forbidden (see docs/globals-and-app-ownership.md):
- "No globals" means precisely: a module-level **`var`** (mutable global state)
  is **not allowed**, and a module-level VALUE is always a **`const`** — a
  module-level `let` is a compile error ("a module-level value is a `const`,
  not a `let`"). There is no hidden, program-wide, mutable channel between
  functions.
- **A `const` is a compile-time value, not state**: literals, other consts,
  enum cases, arithmetic and comparisons of them, and a **struct literal of them**
  (`const maxRetries: Int = 5`, `const title: String = "Rae"`,
  `const walkerClock: Clock = { daySeconds: 1800.0, startHour: 9.0 }`). A
  `const` may not own heap (a `List`, a `Map`, a struct carrying one); a
  String const is a literal with a static buffer, so it is fine. A value
  computed at run time belongs on its owner, not at module level.
- The replacement is **ownership**, matching the ECS architecture: state a
  program has exactly one of becomes a **resource**, a plain field on the World
  or App that owns it, and is threaded explicitly through
  the `mod`/`view` parameter that already says who may touch it — e.g. a former
  `var activeTheme` becomes `app.theme`, passed to the systems that read it.
- Enforcement is phased: it is a **hard compiler error in `lib/`** (the stdlib is
  globals-clean) and a **warning in app/example code** whose module-level state
  is still being migrated onto its owners. Do not add new module-level `var`/heap-`let`
  anywhere; when you touch a file that still has one, prefer moving it onto its
  owner.

### `pub` is BAD STYLE — do not write it:
- **Everything is cross-file visible by default.** `pub` on a function changes
  nothing: a plain `func f()` in one module is already callable from another.
  `pub` on a type changes nothing either — types are always cross-file visible,
  which is why the compiler rejects the bare `type X pub` spelling outright.
- So `pub` is pure noise. It reads as if it were load-bearing — as if some other
  declaration nearby were private — and no such distinction exists. A reader who
  believes it means something will draw wrong conclusions about the API surface.
- Write `func createThing(...) ret Thing`, NOT `func createThing(...) pub ret Thing`.
- The keyword is still accepted (in the `type Name: pub` position for types), so
  existing occurrences are legal and do not need a sweep. Do not add new ones,
  and drop them from code you are already editing.

### NO `@`-sigil keywords / attributes (strong preference):
- Do NOT propose or add language constructs spelled with a leading `@` (or the
  `#[...]` variant) — `@derive`, `@component`, `@world`, `@inline`, `@test`,
  `#[derive]`, etc. They are strongly disliked, and the reasoning is
  worth carrying, not just the rule:
- **There is no real "logic vs metadata" line that justifies the sigil.** The
  tempting defense — "`@` is for metadata/annotations, real keywords are for
  code that executes" — does not survive contact with actual languages. The SAME
  concept is a sigil in one language and a bare keyword in another: Java
  `@Override` vs Kotlin/Swift `override`. Whether something "is metadata" is not
  a property of the concept; it is a spelling each language picks. `const`,
  `public`, `override`, `derive` are all just declaration MODIFIERS — nothing
  stops any of them being `@const`/`@public`, which is proof the category is
  fake.
- **The split is arbitrary even WITHIN one language.** Java sigils `@Override`
  but not `public`/`static`/`final`; Rust sigils `#[derive]`/`#[inline]` but not
  `pub`/`const`/`mut`. Same syntactic role (a modifier on a declaration), split
  across two spellings by history and taste, not principle. So the programmer
  carries TWO vocabularies and must memorize which modifier lives in which set,
  for no rule and no gain — an "additional layer" bolted on.
- **The ONE case where a sigil is actually earned is an OPEN, user-extensible
  set** — Python decorators apply any callable; Rust attributes/macros are
  library-definable. There the sigil is a NAMESPACE ESCAPE HATCH: it lets an
  open set of declaration-transformers exist without reserving new keywords and
  without stealing identifiers (you can still name a value `derive`). A CLOSED,
  compiler-defined set (Java `@Override`, Swift `@escaping`) has no such excuse —
  it could just be the keyword — and is pure convention.
- **Rae does not want that open extensibility.** An open macro/decorator system
  is exactly the "clever, hard-to-analyze" mechanism Rae's goals (few special
  cases, determinism, machine-analyzability) refuse. So Rae never reaches the one
  case where `@` is justified, and every case it WOULD reach is the arbitrary
  one. Hence: one bare-keyword vocabulary, full stop. If a modifier is worth
  having, it is a REAL keyword in the same namespace as `func`/`type`/`if`/`loop`,
  chosen to read as part of the language — never an annotation stapled on top.
- This applies to design DISCUSSION too: when suggesting a language feature
  (e.g. compile-time field reflection / derive for ECS world helpers), spell it
  as a real keyword, a plain function, or a compile-time construct — never an
  `@attribute` / `#[...]`.

---

## Project overview

Rae is a **minimalistic language designed for both humans and AI agents**.

**Rae is built around the Entity Component System (ECS) as its general
architecture — not just for games, but for programs of any kind.** ECS is the
default way to structure state and behavior: data lives in components on
entities, logic lives in systems that run over them, and state there is one of
per World or App is a resource: a plain field on that owner. This is a
deliberate bet that one small,
explicit, data-oriented model — the same for a UI, a renderer, a simulation, or
a CLI tool — is easier for a person to reason about and for an agent to generate
and refactor than a grab-bag of ad-hoc patterns. Language features (compile-time
field reflection, the no-globals rule, ownership threaded through `mod`
parameters) exist to make that architecture clean rather than to bolt frameworks
on top.

**The Compiled (C backend) target is the ONLY supported, maintained, tested
target. Treat it as "the compiler."**

> ## The Live / VM (bytecode) target has been REMOVED (#957).
>
> The Live target (a.k.a. the VM, the bytecode interpreter, "Hybrid") was
> deleted — its ~10.6K lines of `vm_*.c`, the `--target live`/`hybrid` CLI, and
> the bytecode fixtures are gone. **Compiled (C backend) is the one and only
> target.** Do NOT reintroduce a bytecode VM, a `--target live`/`hybrid` flag,
> or a `vm_*.c` file. Live's former roles (scripting, hot-reload, OTA logic) are
> reassigned to **native-hosted WASM modules** (`docs/raepack-v2-and-packages.md`).
> Older docs may still describe Rae as "two modes"; that is history — it is one
> mode. The deprecated path can be recovered from git history if ever needed.

Historically Rae was pitched as **two complementary modes** — Live (bytecode VM)
for iteration/tooling/hot-reload and Compiled (C backend) for production. Only
the Compiled half was ever real, and the Live half is now removed (#957). The
short labels "Live"/"Hybrid" survive only in old docs; read every such claim as
history, and reach for **WASM modules** for the scripting/OTA role Live once
nominally filled.

The language prioritizes:
- Clear, readable syntax that is easy to reason about
- Semantics that are explicit, stable, and machine-interpretable
- Minimal syntactic noise and few special cases
- Predictable behavior suitable for automated reasoning and transformation

Rae should be:
- Easy for humans to read, review, and maintain
- Easy for AI agents to parse, generate, refactor, and analyze
- Deterministic and structured, avoiding “clever” ambiguity
- Friendly to tooling: linters, formatters, static analysis, and AI assistants

The compiler and interpreter are treated as **two views of the same language**, sharing:
- The same lexer, parser, and AST
- The same semantic rules
- The same error reporting philosophy

This repository focuses on building the **core language infrastructure** that enables this dual nature:
- Lexing and parsing
- AST representation
- Semantic analysis
- Compilation pipeline
- Interpreter / evaluation support
- Tooling interfaces for humans and AI

Language design choices should always be evaluated by asking:
> “Does this make the language easier to understand, analyze, and evolve for both humans and machines?”

Do not introduce features that increase expressive power at the cost of clarity, analyzability, or determinism.

---

## Workflow & task management

- There is a `QUEUE` file (or similarly named task list).
- Codex should generally:
  1. Pick the top item from `QUEUE`
  2. Implement it carefully
  3. Update tests if applicable
  4. Stop and wait for confirmation before starting unrelated work

- **Explaining your work**: Write every explanation in simple international English:
  short plain sentences that name the actual file, function, or thing the user will see,
  with no metaphors, no rhetorical contrasts, and no abstract terms like `idempotent`,
  `converge`, `fail closed`, or `names the cost` unless you replace them with the
  concrete behavior.
- **File size limit**: Aim to keep all source files under 1,000 lines of code (LOC). This helps maintain clarity and reduces LLM context usage. A Rae module that reaches the cap becomes a **module folder** of the same name (`lib/Gpu2d.rae` -> `lib/Gpu2d/`, its files split by topic), never a second module: callers keep their imports and qualifiers (docs/module-model-options.md). Other source files (the compiler's C) are split into smaller, domain-specific files.
- **Git operations**:
  - **Commit frequently**: Always commit meaningful work before moving on to the next task in the `QUEUE`.
  - **Commit messages**: Use good, clear, and descriptive commit messages that explain *why* the change was made.
  - **Co-author every commit**: End every commit message with a
    `Co-authored-by: <exact LLM model name> <GitHub-associated email>` trailer.
    Name the model as precisely as the agent can, rather than using only the
    product or agent name. Codex uses the repository's GitHub co-author identity
    `codex@openai.com`; for example, GPT-5.6 Sol writes
    `Co-authored-by: GPT-5.6 Sol <codex@openai.com>`. Other agents use their
    established GitHub-associated identity and their exact current model name.
  - Suggest committing and/or pushing when there is meaningful work and a good state to push, but do not push unless explicitly told.
  - When asked to push, commit and push first, then continue with the next task without pushing at the end. Push with `git push --follow-tags`, so the version tags go too.
  - **Pull with rebase and autostash before pushing.** Use `git pull --rebase --autostash`
    to replay local commits on the upstream branch and preserve uncommitted edits.
    Resolve rebase or stash-restoration conflicts before pushing; do not discard local
    edits. Autostash preserves edits locally; it does not commit or publish them.
    On each clone, configure the same defaults for plain `git pull`:

    ```bash
    git config --local pull.rebase true
    git config --local rebase.autoStash true
    ```

    These settings live in `.git/config` and are not shared by a push. Keep this
    instruction so agents and new clones apply the same workflow.
  - **Do not commit large temporary or log files**: Files exceeding 10,000 lines of text (e.g., debug logs, trace outputs) must not be committed to the repository. If such a file is generated, stop, re-evaluate its necessity, and consult with a human for approval before proceeding.

If the task reveals a **design ambiguity**, stop and ask instead of guessing.

If the task turns out to be larger than expected, split it and explain.

---

## Coding style & expectations

- Follow existing code style strictly
- Prefer clarity over cleverness
- Avoid unnecessary abstractions
- Avoid premature optimization
- Do not refactor unrelated code “while here”
- Keep commits logically scoped
- **A negative number is written `-1`, never `0 - 1`.** Unary minus works
  everywhere a literal does — `let a: Int = -1`, `index: -1`, `ret -1`,
  `fallback: -1`, `x > -1`. The `0 - 1` spelling was a habit from an era when
  it did not, and it spread to 199 places across 87 files before anyone asked
  why (#61593435); the tree is now clean of it, apart from one fixture where
  folding a constant EXPRESSION is the test's subject. Do not reintroduce it.
- **A literal is not cast to the type it already gets.** A bare numeric
  literal takes its context's type — a binding, an assignment, an argument, a
  return, a struct or list literal field, the typed side of `+ - * / %` — so
  write `var frameEnd: UInt64 = 0`, `takeWide(count: 7)`, `small + 1`, never
  `0 as UInt64` there. The compiler rejects the redundant cast ("the literal
  already is a UInt64 here; drop `as UInt64`", 0.2.19; 213 were swept from the
  tree). A cast that converts (`count as Float`), a literal cast with no
  context (`"{5 as UInt32}"`) and a cast on the LEFT of an operator
  (`(0.0 as Float64) - x`: the expression takes its left operand's type) stay. And a literal must FIT the type it lands
  in (`let big: UInt8 = 300` is an error, 0.2.18).
- **Rule of thumb for packages**: If an app or example doesn't strictly need a `.raepack` file (or isn't specifically demonstrating `.raepack` features), do NOT include one. Default compiler behavior should be preferred whenever possible.

Compiler code should favor:
- Explicit data structures
- Predictable control flow
- Easy-to-debug logic

---

## New code: ECS systems, written in the stdlib

These rules apply to every app and library task. They do not apply to the
compiler's own C.

- **Stateful runtime code is ECS.** Each system is a module of its own: a
  PascalCase file (`RelaySystem.rae`), or a PascalCase module folder
  (`RelaySystem/`, any file names inside) once it needs more than one file —
  imported as `import net/RelaySystem` either way. Older systems still sit in a
  camelCase folder with a PascalCase file (`relaySystem/RelaySystem.rae`) until
  they are moved; do not start new ones that way. Per-thing
  data is components on entities. Data there is exactly one of per World
  or App (a socket, a session table, a clock) is a resource: a plain field
  on that World or App, passed to systems through their `mod`/`view`
  parameters, never a global and never a one-entity component
  (`docs/ecs-resources.md`). When something happens that other systems react to (a player joined,
  a packet was refused, a session ended), send an event and let those
  systems read it, instead of calling across into them. `lib/ecs` and
  `lib/net/ecs` are the models.
- **Per-thing data is components in `ComponentTable` tables that the owning
  system holds.** A thing a program has many of (a layer, a pointer capture,
  a terrain tile, a body of water, a window, a connection) is an entity, and
  its data is components in tables on the system that owns them
  (`lib/app3d/TileStreaming` is the model). **Never a `List` of structs on a
  system, one element per thing, found by an id.** Finding an element is a
  scan of the list, reading it by value copies it (and every `String` in it),
  and nothing records that it changed. A table finds a row in O(1), lends it
  as `view`/`mod`, and stamps each write.
- **Walk components each frame with the query loop**, `loop let ... in
  query(...)` / `query2(...)` ... `query5(...)`, never by calling the query
  functions directly inside a frame. The loop allocates nothing (since Rae
  0.4.236): it walks the smallest table and probes the others. A direct
  `query2(...)` call builds a snapshot `List` each time, which is only for
  code that really wants a list.
  One known entity is `componentView` / `componentMod`.
- **What may stay a `List`:** one frame's events; draw lists and render
  batches; fixed config data; the inputs and results of pure functions; and
  the many small instances inside one thing (a tile's placements, grass blades
  in GPU buffers, vertex arrays), where the entity is the chunk and the
  instances are packed arrays in its component.

  ```rae
  # WRONG: one element per layer, found by a scan; layerOf copies the layer and its name
  type LayerSystem {
    layers: List(Layer)
  }

  func layerOf(layerSystem: view LayerSystem, layerId: view Int) ret Layer {
    loop let layer: view Layer in layerSystem.layers {
      if layer.id is layerId {
        ret layer
      }
    }
    ret Layer {}
  }

  # RIGHT: a layer is an entity, its data components in the system's tables
  type LayerSystem {
    layers: ComponentTable(Layer)
    opacities: ComponentTable(LayerOpacity)
  }

  func fadeLayers(layerSystem: mod LayerSystem, deltaTime: view Float) {
    loop let layer: view Layer, opacity: mod LayerOpacity in query2(
      tableA: layerSystem.layers
      tableB: layerSystem.opacities
    ) {
      opacity.value = opacity.value + (opacity.target - opacity.value) * deltaTime * layer.fadeRate
    }
  }

  # one layer, by its id: O(1), lent, not copied
  let layer: view Layer = componentView(this: layerSystem.layers, entityId: layerEntityId)
  ```
- **Pure functions stay plain.** A codec, a parser, or a protocol step over
  bytes and time (`lib/net/Wire.rae`, `lib/net/Connection.rae`) is a set of
  functions over its data. It is not a system. Systems call these functions.
- **Reusable code goes into `lib/` from the start.** Write anything another
  app could use (a transport, a session layer, a replication system, a test
  tool) in the stdlib, with a fixture. Keep only the app's own wiring,
  settings and content in the app.

## Example families: shared code lives in lib/

Some examples are one program in several forms: the walkers (136 deferred,
137 forward, 143 in a huge forest), the raytracer tutorial steps (40-53), the
physics twins (122/123, 124/125), the renderer twins (132/133, 134/135). 137
and 143 began as copies of 136, and every later 136 improvement (the realistic
sea, the wading splashes, the terrain look, the rocks and bushes) went into
136's own files, so the others silently fell behind until it was noticed by
eye (2026-10-19). The rules:

- **A feature a sibling example would also want goes into `lib/`** and is
  used from every sibling in the same task. If a sibling cannot be updated in
  that task, the task queues the port by name (`- [ ] <sibling>: use lib/...`).
  "It is only an example" is not a reason: the example is where the feature
  is first proved, and a copy is where it is first forgotten.
- **An example never forks a lib file to change it.** No `assets/*.wgsl` copy
  of a lib shader, no copied `.rae` module. Add a parameter, a setting or a
  named variant to the lib one (`lib/terrain_detail_painted.wgsl` beside
  `lib/terrain_detail.wgsl`), and keep in the example only what is truly its
  own (a palette's constants, its scene, its tuning).
- **Lib functions take the app's config, never assume the default.** A lib
  function that needs the terrain takes the app's `BiomeConfig` (and passes
  its island constants to any shader that reads the field); one that calls
  `defaultBiomeConfig()` itself is wrong for every app with another world
  (143's coast was, until #78575707).
- **The gate holds it** (`compiler/tools/example-copy-gate.sh`, one pre-suite
  case of every full run, `make example-copy-gate` alone): an example file that
  shares 40 or more meaningful lines, at least half of the smaller file, with
  another example's file or a `lib/` file fails, unless the pair is in
  `compiler/tools/example-copy-allowlist.txt` with its reason. The list may
  only shrink: a pair that is no longer a copy fails as STALE until its line is
  removed. Moving code into `lib/` is the normal way to make the gate pass;
  adding a line to the allowlist is the reviewable exception, with a reason
  that review would accept (a tutorial step, a deliberate twin).

## UI coordinates: one model (decision 2026-11-16, unit = the point since 2026-11-17)

Every Rae program, app and example uses ONE UI coordinate model, the standard at the top of
`docs/ui-coordinate-and-responsive-layout.md` (an example uses another only when that other model
is what it demonstrates):

- UI is in **design units (du), and a du is a logical point** (`unitScale` = 1, `ui/DesignUnits`):
  the unit of iOS, Android (dp), CSS and Figma. A phone is about 393 wide (the reference frame is
  393x852), a margin 16, body text 17, a touch target 44; `200` is the same physical size
  everywhere. Do not write UI at 3 units per point (1080-wide phone canvases); that was the
  2026-11-16 version of the standard and was dropped the next day.
- The layout **fills the window** (the window in points): a bigger window shows more, never a
  bigger UI. Size classes, safe areas and touch targets are in points.
- A fixed art-directed area (a game table, a splash) is a subtree at its own fixed size under
  `ScaleToFit`; never a global scaled canvas, never a program's own `setDesignResolution` for UI.
- Origin top-left, y down; pixels only at the GPU (`renderScale = dpr`). 3D worlds keep their own
  units (metres); only their UI/HUD is in points.

Convert through `ui/DesignUnits` (not a literal factor), so the user zoom (`1.25x`, `ui/UiZoom`)
changes one place. `compiler/tools/ui-model-gate.sh` (a pre-suite case) fails on a program that
sets its own design resolution outside `compiler/tools/ui-model-allowlist.txt`, a scene that
declares its own unit or design size, and `unitScale` in a program; a fixed area is a stage
(`Gpu2dCanvas canvasPushStage`) or a `ScaleToFit` subtree. An app with a phone page column takes its layout from `ui/ResponsiveExtent` (106 does).
A scene or theme authored at another scale is converted with `tools/scale-ui-lengths.py`. Do not
describe another model in a doc or comment.

## UI rendering loops & performance

Hard-won lesson (full postmortem: `rae/docs/ui-render-loop-performance.md`):

- **A wait-based (event-driven) loop cannot drive smooth continuous
  animation; a busy render loop can.** A loop that sleeps in
  `glfwWaitEventsTimeout` and only renders on wake must predict when to
  wake — fine for discrete input, but it starves continuous motion
  (scroll/drag/transitions). Tell-tale symptom: animation is choppy until
  you wiggle the mouse, which floods wake-up events.
- **For smooth animation, render in a busy loop** (poll with timeout `0`,
  paint every iteration, no FPS cap). For an app that must also idle at
  ~0% CPU, use a **hybrid**: busy-render while interacting/animating,
  blocking event-wait when idle (see `examples/98_mobile_ui/main.rae`).
  Games already do this — classic `setTargetFPS(n)` + busy
  `loop not windowShouldClose()`.
- Each app **owns its render loop** (`lib/ui` provides systems + the
  `nextWaitTimeoutSeconds` policy, not the loop). An app that must run well in
  the browser ends `main` with `mainLoop state { ... }` instead of its own
  `loop` (docs/web-frame-loop.md §5): natively the same loop, in the browser
  a frame callback with no per-frame Asyncify yield. If you add a new animation
  source, feed it into the loop's "is animating" flag or it silently
  starves to the watcher-poll rate.
- **Keep per-frame work O(n), never O(n²).** ECS component lookups are
  O(1) via a sparse set; never add nested per-entity scans to a per-frame
  system. Optimization flags (`-O2`) cannot fix an algorithmic (O(n²)) or
  scheduling (starved wake-loop) problem — profile before tuning `-O`.
- **Allocation work must be worth it (decision 2026-12-11).** Remove allocations when the count
  grows with the content (one per row, entity or String copied a frame), on a real-time thread
  (audio: there an allocation is a bug), or in a hot loop. A small fixed count a frame (a few
  dozen, about a microsecond) is not worth changing a public signature or adding a second way to do
  the same thing. Measure first (`Sys.allocationCount`, docs/profiling.md "Allocations a frame").

---

## Source formatting: `rae format` owns layout (#911)

Rae has ONE canonical layout and the compiler is its authority — there is no
style configuration. The policy (full design: `docs/rae-format-design.md`):

- 2-space indent, 100 columns, LF, one final newline, no trailing whitespace,
  braces on the declaration line; the 1,000-line file cap is unchanged.
- Function parameters and call arguments: 1–3 items may share the line if the
  whole header/call fits in 100 columns; from FOUR items, or whenever it does
  not fit, every item goes on its own line (two spaces deeper, no commas, `)`
  back at the declaration's indentation). Type fields, object and collection
  literals: the same from FIVE items. Never hand-align, never keep personal
  wrapping.
- The compiler formats first: `rae run` / `rae build` / `rae watch` rewrite the
  project's changed `.rae` files canonically BEFORE compiling (atomic, in
  place); `--check-format` / `RAE_FORMAT=check` refuse to write and fail instead
  (what the test suite and the example gate use). A file whose canonical form
  would exceed 1,000 lines is an error to split, never a rewrite.
- **Formatting and the line cap never decide what code does.** A function's parameters, names,
  conditions and structure follow its job, never the line count: do not pass a whole owner instead
  of what a function needs, shorten or merge code, or move logic to keep a call on one line or a file
  under the cap. When the canonical form would exceed 1,000 lines, split the file along a domain
  seam (for a module, a module folder of the same name) and keep the code as its job wants it.
- Clarifications settled by #916 (the formatter implements exactly these): a
  `type` declaration is ALWAYS one field per line (the compact `{ a, b }` form
  is for literals); a lone argument/field/value that is itself a vertical list
  hugs its delimiters (`ret Point {` … `}`, `foo(a: bar(` … `))`); `ret a, b`
  never goes vertical (the grammar ends the statement at the newline);
  parentheses the source wrote are kept, missing ones are added only where
  precedence needs them; `[a, b]` keeps its brackets; at most ONE blank line
  is kept where the source had one, never at the start of a block; a comment
  keeps its place — before the statement/item it precedes, trailing after a
  one-line statement, on its own line below a statement that went vertical;
  `# ` prose is wrapped at 100 columns at a space, comment lines with no break
  point (URLs, diagrams) and `#`-without-space lines are copied verbatim.
- The `rae format` CLI is complete (#917): `rae format <files|dirs>` formats
  IN PLACE by default (atomic temp+rename, permissions preserved, unchanged
  files untouched), `--check` lists unformatted files and exits non-zero,
  `--stdout` prints, `--write`/`-w` are aliases for the in-place default,
  `--stdin` reads stdin, `--json` emits per-file results, `--rules --json`
  prints the width/indent/threshold rules; a canonical form over 1,000 lines
  is REFUSED (never written). Directory traversal takes `.rae`/`.raepack`
  sorted, follows no symlinks, and skips `.git` / `build` / `.rae` dirs. The
  in-memory `rae_format_source` (src/rae_format.{c,h}) is the ONE formatter the
  CLI, tests and the #919 build preflight all call.
- The tree IS canonical since #918 and STAYS so by construction since #919:
  the build's format preflight (`rae run` / `build` / `watch`) canonicalises
  every `.rae` in the program's source closure before lexing it, `rae watch`
  ignores the mtime events of its own writes, and the test suite, the tree
  check (`compiler/tools/format-check-tree.sh`, run first on every full suite
  run) and the example gate all run in CHECK mode (`RAE_FORMAT=check`) — an
  unformatted file fails them instead of being rewritten under the runner.
  The only deliberately non-canonical inputs are the format fixtures (200–208,
  568, 786, 810–813, 829, 830, 1055, 1091, 1267), the expected-parse-error fixtures, the lexer
  fixtures whose token columns are the test (006, 015, 019) and the CRLF /
  missing-final-newline fixtures (345, 346, 348 — the runner sets
  `RAE_FORMAT=off` for them); the generated `lib/webgpu` bindings are a
  file-wide `# raefmt: off` region (bindgen emits it). `rae init` writes this
  section into new projects; the VS Code extension (`tools/editor/vscode`)
  formats on save through `rae format --stdin --stdout`. The preflight costs
  ~0.5 s on the largest example (106_mobile_ui: 8.0 s → 8.6 s emit; ~130
  modules re-rendered and compared in memory) — no content cache is needed.

---

## Renderer C-surface gate (#505 — WebGPU bindings)

The renderer is **Rae over the generated low-level WebGPU bindings**
(`lib/webgpu/*.rae`, `lib/Gpu*.rae`, `lib/Gbuffer*.rae`), NOT a growing set of
renderer-specific C helpers. When you need new renderer functionality (compute
pipelines, indirect draws, storage buffers, texture arrays, query sets,
timestamps, a new pass), reach it **through the bindings** — do NOT add a new
`rae_ext_Gbuffer_*` / `rae_ext_Gpu3d_*` C function.

- New C is allowed only for genuine platform ABI (a new `rae_gb_*` / `rae_sm_*`
  / `rae_g2d_*` handle accessor or frame-derived uniform upload) or unavoidable
  platform glue / WGSL shader source.
- If you legitimately add such a symbol, add it to
  `tools/webgpu-c-surface-allowlist.txt` in the same commit with a one-line
  justification. Adding a line is the reviewable event.
- The gate `make c-surface-gate` (or `sh tools/webgpu-c-surface-gate.sh`) fails
  if a renderer `rae_ext_(Gbuffer|Gpu3d)_*` symbol exists that is not on the
  allowlist. Full rationale + classification: `docs/webgpu-c-surface-audit.md`.

---

## Runtime C rule: C only for platform ABI (decision 2026-10-08)

Rae is dogfooded: **code is written in Rae whenever it can be.** The C in
`compiler/runtime/` is the platform boundary, not a second standard library.
This generalizes the renderer C-surface gate above to the whole runtime.

- **New runtime C is allowed only for genuine platform ABI:**
  - a system, OS or C-library call itself (`socket`, `kevent`, `pthread_create`,
    `localtime_r`, an SDL/WebGPU/Objective-C call);
  - `errno` (a macro over a hidden per-platform function);
  - calling a **variadic** C function (`fcntl`, `ioctl`, `open` with a mode),
    which a plain extern cannot do safely on Apple Silicon;
  - **per-OS struct layouts** (`sockaddr`, `stat`, `kevent`) and per-OS
    **constants** (`O_NONBLOCK`, `SOL_SOCKET`, `EAGAIN`).
- **Each such C function makes ONE call and holds no policy.** It returns the
  result or a negated error code. It has no loops, no retries, no option
  choices, no error mapping and no bookkeeping. The sequence, the retry on
  `EINTR`, which options to set and what an error means are all Rae, over the
  shim. `lib/net` is the model (docs/server-benchmarks-design.md §1.2).
- **Pure algorithms are written in Rae first:** hashing, encoding (base64,
  UTF-8, URL), parsing (JSON, HTTP, numbers), formatting (dates, integers),
  searching and string manipulation. The Rae version is the reference
  implementation, the one tested against the spec, and the portable fallback.
- **But the fastest implementation wins. Rae is a high-performance language,
  and dogfooding never justifies shipping the slow path.** When a platform or
  an established native library is clearly faster (hardware instructions, an
  OS-optimized routine, a tuned upstream library), USE IT on that platform,
  through one binding, and keep the Rae version as the fallback everywhere
  else. Measure; do not assume.
  - **SHA-1 (2026-10-08):** the Rae SHA-1 hashes 16 MB in 100 ms, plain C
    in 77 ms, and macOS's CommonCrypto in 7 ms (the CPU's SHA instructions).
    So `lib/crypto/Sha1.rae` calls CommonCrypto on Apple through one shim
    (`runtime_crypto_platform.c`) and runs its Rae code only where the
    platform has no SHA-1. Nobody should ever pick 100 ms over 7 ms.
  - **Box3D (2026-10-07):** Rae's physics is upstream Box3D's C behind
    bindings, not the Rae port. The C library is 1.1-1.5x faster (the port
    is that much slower), and upstream maintains it: fixes and new features
    arrive without porting them (`docs/physics-two-implementations.md` §7).
  - The order of preference is the one in
    `docs/tech-stack-and-dependencies.md`: Rae, then C (or any language behind
    a C API, Rust prebuilt), then C++ only when interoperability leaves no
    other choice. Performance and maintenance cost override that order.
  - Per-platform code paths are chosen in the C shim with `#if` today. The
    Rae-level construct for them is designed in
    `docs/platform-conditional-code.md`.
- **Existing exceptions, kept for now and not to be grown:**
  - the compiler's own runtime ABI that generated C calls directly: the
    `rae_String` pool and allocation, `Buffer` storage, tasks and channels,
    the worker pool, memory statistics, the crash handler, the `log` entry
    points;
  - vendored C libraries used as libraries (`lodepng`, `stb_image`).

  Logic inside these can still move to Rae when the codegen calls Rae
  instead (see the audit).
- **An extern that only the main thread may call carries `mainThread`**
  (window, input, clipboard, UIKit, a run-loop pump): `func f(...) mainThread
  unsafe extern("...")`. The compiler then refuses a spawned function, a
  `parallelLoop` body, a `realtime` function or a `cExport` function that
  reaches it (docs/realtime-language-design.md §4.3). Do not mark C that is
  merely called from the main thread today; mark what MUST be.
- **A loop that runs until shutdown is started with `spawn thread f(...)`**
  (its own OS thread, never a pool task), and a thread with a deadline
  raises itself with `lib/Realtime`'s `promoteToRealtime` there; the
  compiler refuses that call anywhere else (docs/realtime-language-design.md
  §6.6.1).
- **Before adding a `runtime_*.c` function, name its platform reason** in the
  commit message: one of the reasons above, or a faster platform
  implementation, with the measurement. "It was quicker to write in C" is not
  one. A pure-logic C function that already exists is migration debt, listed in
  `docs/runtime-c-audit.md` in order of value; when you touch one, prefer moving
  it to Rae.

---

## Compiler versioning (#930 — docs/versioning-and-toolchain.md §1)

The compiler has one version, `compiler/VERSION` — a single semver line
(`0.1.0`), baked into the binary at build time together with `git describe`
(`tools/gen-version-header.sh` -> `build/version_gen.h`, included by
`main.c`). `rae --version` (or `-v`) prints it; `rae --version --json` prints
`{ version, tag, commit, date, dirty }` for tooling.

- **Pre-1.0: PATCH is the working axis, MINOR is a named milestone.** While
  the version is `0.x`, the language is moving and breaking changes are
  routine, so they do NOT bump MINOR: a breaking change to the language, the
  CLI or `lib/` bumps **PATCH** (`0.1.7` -> `0.1.8`), the same as a fix or an
  addition. **MINOR moves only when a milestone is named**
  (`0.1` -> `0.2`) — never by an agent on its own. (The earlier rule
  "MINOR per breaking change" took the version from 0.7 to 0.10 in one day
  of 2026-09 queue work; it was reset to 0.1.7 and the rule changed, since
  none of those versions had been tagged.) `1.0.0` is deferred until the
  language stops moving.
  `0.3.0` (2026-11-04) is the first named one: the start of the package manager (the toolchain
  store, `./rae`, exact pins in the `.raepack`, and the first package).
  `0.4.0` (named 2026-11-16) is the next: module folders (a module is a PascalCase file or a
  PascalCase folder, docs/module-model-options.md). The tasks that build it bump PATCH; the
  task `[release: modules, Rae 0.4.0, then push]` sets 0.4.0 once all of it is in.
- **Bump discipline: in the SAME commit as the change, not after.** A commit
  that changes language, `lib/` or CLI behavior in a way users should be
  able to tell apart from the last release bumps `compiler/VERSION`'s PATCH
  component in that same commit and says so in the commit message (routine
  queue work does not need a bump on every commit — use judgment: bump when
  the change is release-notes-worthy, not for every diagnostic tweak; a
  breaking change is always release-notes-worthy).
- **A release is a tag, nothing else, and every version bump is a release.**
  The commit that changes `compiler/VERSION` gets the annotated tag `v<version>`
  automatically (the post-commit, post-merge and post-rewrite hooks, which
  `make install-hooks` installs, so run it once per clone; `tools/version-tags.sh`).
  No release branches, no build artifacts: the toolchain is a source checkout,
  so the tag IS the release, and a project can pin that version
  (docs/toolchain-and-packages-decision.md section 5). A rebase or an amend moves
  an unpushed tag with its commit. A tag on a remote branch never moves, so a
  version must not be used twice: a bump to a published version warns and gets no
  tag. **Pushing is still only when told, and then with `git push --follow-tags`**,
  or the tags stay on this machine. `tools/version-tags.sh --history --apply` adds
  any tag a clone without the hooks missed. `rae --version` reports the version
  on a tagged commit; after it, the same version suffixed `-dev.N` for N commits
  since that tag, and `+dirty` on an uncommitted tree.
- **The `.raepack` is the one file that pins a project's Rae and its packages
  (docs/toolchain-and-packages-decision.md).** `rae.lock` is gone: `rae add`,
  `fetch` and `update` read an old one once into the pack and delete it. **A build
  only reads the pack and writes nothing.**
- **A project pins one exact Rae:** `rae: { version: "0.2.340" }` means the tag
  `v0.2.340`, and `rae: { version: "0.2.340", commit: "55a8ac7e" }` means that commit,
  whose `compiler/VERSION` must be that version. There are no ranges: a bare `"0.2"`
  or `">=A <B"` is an error, and `rae fetch` repairs it with this compiler's own.
  `rae run`/`build`/`watch` compare the pin with this compiler BEFORE the format
  preflight. `RAE_ROOT=<checkout>` builds with this compiler for one command, with one
  line saying so; `RAE_TOOLCHAIN_CHECK=off` skips the check; `--check-toolchain` is the
  strict form, which neither can silence. No pack, or no `rae` block, means no check.
  A pack that does not parse has no check either, and the build says so
  (`--check-toolchain` stops). `rae init` writes this compiler's pin. A dependency's
  own `rae` is the lowest compiler it needs, checked against the project's pin.
- **The store and `./rae` (docs/toolchain-and-packages-decision.md).** There is no
  `rae` on PATH. A project commits a generated `./rae`, written by `rae init` and
  `rae toolchain pin`, which needs only git (with git-lfs), make and a C compiler and runs the pinned
  compiler. `~/.rae` (`RAE_HOME`) holds `repo/` (one clone), `toolchains/<version>` or
  `<version>-<commit>` (sparse checkouts of `compiler lib tools third_party` and the UI editor `examples/121_ui_editor`,
  each with a
  `.ready` marker and a `.lock` while preparing, made by `tools/toolchain-prepare.sh`) and
  `projects`. `RAE_ROOT=<checkout> ./rae ...` uses that checkout for one command and prints
  one line. The source is `RAE_SOURCE`, else the checkout saved in `~/.rae/source` when a
  compiler built in a checkout pins, else the GitHub repo.
- **`rae toolchain`,** run from a pack's folder or from a repo root with packs in subfolders. `status` prints this compiler, the pin with its verdict (exit 1 when
  it does not hold), the store and whether `./rae` is current. `pin <version|commit|main>`
  prepares that Rae first and refuses with the pin unchanged if it cannot, then changes every
  project pack in the repo and writes `./rae`; a project pack has a `rae` block and targets, and
  a library's `rae` stays. `update` moves to the newest version only if the pack's optional
  `rae: { check: "..." }` command passes (run in the repo root, with `RAE_BIN`), or else every
  compiled target builds (`rae build --target compiled`, the flags `rae run` uses). `path` prints the pinned toolchain's folder. `deps [box3d sqlite wamr ios android]` builds those for
  the pinned Rae into `~/.rae/deps/<name>/<pin>`, the pin being a hash of the files that decide
  that build; alone, it says what is built. A toolchain's `.deps` file points `RAE_BOX3D`,
  `RAE_SQLITE`, `RAE_WAMR` and their `_CACHE` forms there, `./rae` reads it, and
  `tools/ios/frameworks` and `tools/android/deps` link there. `gc [--dry-run]` removes the
  toolchains no project in `projects` uses, which come back on demand, and the shared builds no
  kept toolchain names. `list` shows the tags. Packs of one repo that
  pin different Rae stop the build. Checks: `make -C compiler toolchain-store-test`,
  which is not part of the full run.
- **Dependencies (#933).** A `.raepack` may declare
  `dependencies: { dep ui: { path: "../lib-ui" } dep codec: { git: "<url>", subdir: "packages/codec", version: "1.2.0", commit: "<optional>", hash: "<written by the tool>" } }`.
  A dep named `x` owns the import prefix `x/` — `import x/Foo` resolves to
  `<depdir>/Foo.rae`, ahead of `lib/` and the stdlib — and a dep's own modules
  address each other the same way (`import x/Bar`). Path deps resolve in place, and a
  `version` on one, when given, is checked against its `meta.version`. Git deps need
  one exact `version`: it is the tag `v1.2.0`, or with a `subdir` that folder's last
  name first, `codec/v1.2.0`, so one repo can hold several packages. They are cloned
  into `<project>/.rae/deps/<name>` (gitignored). A build checks the files against
  `hash` (`git-tree:`, of the package's folder) and stops if they differ, as when a tag
  moved. A dep's own pack's `meta.version` must be the pinned version. Two packages
  wanting different versions of a third is an error, unless the project declares that
  package: its version wins. Dependency sources are vendored: the format preflight
  neither rewrites nor check-fails them, and the implicit project scan skips every
  dot-directory and every dependency's folder, so a dependency is reached only
  through the resolver. **A package sees only its own files, the stdlib and
  the dependencies its OWN pack declares**: a dependency calling or naming
  anything of the project above it, or of a sibling it does not declare, is a
  compile error in the dependency's file; a dependency's own pack (targets
  optional) has its dependencies resolved too (docs/raepack-v2-and-packages.md
  §12, cases 1276-1279).
- **Packages in this repo: `packages/<name>`.** Each has its own pack with `meta: { version }`
  and the tag `<name>/v<version>`, and this repo's examples and cases use one like any project
  does, by `git` (a relative URL, relative to the pack), `subdir`, `version` and `hash`. So a
  change to a package reaches them only by a release: change it and its `meta.version`, commit,
  `git tag -a <name>/v<version> -m "<name> <version>"`, run `rae update <name>` in each user, and
  commit that. A lib change that breaks a package needs the same, or the users fail at the old
  tag. A package is also not in the sparse toolchain. Do not move a module to a package while a
  `lib/` module imports it. Pushing with `--follow-tags` publishes the tags.
- **A package with its own C: the pack's `native` block** (`build`, `header`, `include`, `link`,
  `linkBrowser`, `linkLinux`, `sourcesDevice`, `definesDevice`, and `sourcesAndroid`/`definesAndroid`
  when Android needs other sources than iOS, as for an Objective-C `.m`; a `.java` there is the package's
  Android Java, compiled with the app's; an Android part, `android/parts/<name>/` in the install folder
  (manifest lines, resources), is added only when the build names it in `RAE_ANDROID_PARTS`;
  `packages/sql` is the model). It builds
  on first need into `~/.rae/packages/<name>/<pin>/install`, and a program links it only when its C
  includes `header`. No compiler code names a library. `lib/box3d` cannot move this way yet: `lib/app3d`
  imports it.
- **A text file a package needs: `embedText(file: "scenes/Hud.raescene")`**, built into the program at
  build time like `shader(files:)`. In a package's module the path is tried next to the file and in the
  package's folder only. `lib/` never holds a package's file.
- **A package's shaders and big files.** `shader(files:)` in its module looks next to the file, in the
  package's folder, then `lib/...` in the stdlib, never the project. `assets: "assets maps"` in its pack
  declares folders for `Sys.readPackageAsset` and `Sys.packageAssetPath(package:, path:)`, staged for a
  device and the browser at `packages/<name>/`. A file not declared is refused on the Mac too.
- **Package CLI (#934).** `rae add <name> --path <dir> | --git <url> --version <v>
  [--subdir <dir>] [--commit <c>]` edits the project's `.raepack` (creating the
  `dependencies` block if absent, refusing a duplicate name); `rae fetch` resolves
  dependencies into `.rae/deps` and writes the hash of any that has none, holding to
  the pack's versions (offline-safe); `rae update [<name>]` moves to the newest tagged
  version, dropping a commit, and rewrites its hash; `rae tree` prints the resolved
  graph (the stdlib `lib` edge + each dep with its version and short commit). All
  four operate on the pack in the current directory, a project's or a package's (a pack with
  no `defaultTarget` or `targets`, since 0.4.212). Checks:
  `compiler/tools/test-packages-cli.sh`.

---
## Copyright: claimed file by file

Copyright is claimed **per file**. The repo's `LICENSE` (MIT) covers every
file that is Rae's own work, and such files carry NO copyright header. Do not
add one.

A file that is a **direct port** of someone else's code keeps the original
author's copyright and license, stated in ONE line at the top of the file. It is
one line because every line counts against the 1,000-line cap, and the full
license text lives once, beside the code:

- **The Box3D port** is every `lib/physics/**` module except `lib/physics/ecs/`,
  plus `benchmarks/physics/rae/`. Its first line is:
  `# Ported from Box3D: Copyright (c) 2025 Erin Catto, MIT License (lib/physics/LICENSE-box3d.md)`
- **The generated `lib/box3d/Box3d*.rae` bindings** get a "Derived from Box3D's
  headers" line from `tools/gen_box3d_bindings.sh` (`--module-comment`). Never
  hand-edit it in; regenerate.
- **Rae-side new work built on top keeps no notice.** That covers
  `lib/physics/ecs/`, `lib/box3d/Box3dGlue.rae` and `lib/box3d/ecs/`,
  `tools/box3d/rae_glue.c`, the oracle drivers, `packages/physicsScenes/`, the
  examples and the tests. This holds even when they reuse a sample's numbers.
- A new file you port line for line from Box3D gets the line. A new file you
  write gets nothing. A port of some other project adds its own one-line notice,
  naming the holder and the license, plus a `LICENSE-<project>.md` beside it.

---
## No composed music, and audio files stay small

- **No AI-composed music in this repository.** A sound an example, a check or a test needs is a
  technical signal: tones, sweeps, clicks, decays, noise, a pitch that tells the second. Never a
  melody, a chord progression or a beat written to sound like music. Creative audio belongs in
  other repos.
- **Audio files are generated and small.** A sound file is made by a script beside it from simple
  math (`examples/150_audioPlayground/makeSounds.py` is the model), at a low rate (mono, 22 050 Hz,
  a low bit rate for MP3/AAC), so the committed result stays at tens of KB per file. Commit the
  output only so the example runs from a fresh checkout without the encoders.
- **Binary files are in Git LFS** (`.gitattributes`, since 0.3.123): images, `.raw` atlases,
  `.glb`, sounds, fonts and video. A new binary type gets its line there in the same commit as
  the first file. `make setup` / `make install-hooks` set a clone up (the `pre-push` hook uploads
  the LFS files; without git-lfs it refuses the push). The whole history was moved into LFS on
  2026-11-14 (`git lfs migrate`; old to new commit hashes in
  `docs/history/rae-lfs-migrate-commit-map.txt`), so a clone is about 26 MB of history.

---
## Interaction rules

- Assume the human may not be at the keyboard
- Summaries must make sense **without seeing the screen**
- If unsure, ask instead of continuing silently
- If something seems wrong, stop and report it

---

## Scope boundaries

Codex MAY:
- Implement queued tasks
- Fix obvious bugs related to the task
- Add or update tests related to the task

Codex MUST NOT:
- Redesign the language
- Introduce new syntax or semantics without approval
- Perform large refactors unless explicitly asked
- Change unrelated parts of the compiler

---

## Completion behavior

- **Completion behavior**:
  When a task is complete:
  1. Ensure code builds/tests
  2. Stop and wait

## Testing

**Always run the suite through the official script `compiler/tools/watch-tests.sh`,
NOT a bare `make test`.** The script streams `make test` into the checkout's live
log (`compiler/tools/test-log-path.sh` prints it; `RAE_TEST_LOG` overrides it): in the
repository's main checkout that is `/tmp/rae-test-live.log`, the file the devtools web
UI tails, and in a linked worktree (`git worktree add`, several agents at once) it is
`/tmp/rae-test-live-<folder>-<hash>.log`, so suites in different worktrees run side
by side; devtools shows the main checkout's runs only. It wraps the run in `@@RAE_RUN_START@@` / `@@RAE_RUN_END exit=N@@` sentinels, so the
"Test log" tab AND the Compiler tab's Test Runner both show the run live — with
exact start/end boundaries and the real exit code. This matters for subagents
too: a subagent that runs tests MUST use the script so the human can see the run.
A bare `make test > /tmp/some-other-file.log` is invisible to the UI (wrong file)
— that is the single most common reason a run "doesn't show up".

```bash
# From the repo root (the script cd's into rae/compiler itself). Use a timeout
# so a hung test can't block forever (perl form works when `timeout` is absent,
# common on macOS):
perl -e 'alarm shift; exec @ARGV' 600 bash "$PWD/compiler/tools/watch-tests.sh"
```

**Run it in the FOREGROUND.** The run takes ~5 minutes (843 cases
in ~130 s parallel on 10 cores, plus the gates) and the tool call
simply returns when it is done. That is the whole recipe; everything below is
only for the case where you truly cannot block. Every run ends with "Stage
times, slowest first" and the 15 slowest unit cases: when the suite gets slow
again, read those lines before guessing (2026-10-20 they showed that each case
walked all 843 case directories to find itself, ~5 s per case). The compiled
C runtime is built once per compile command and runtime source, and kept in
`~/.cache/rae/runtime/` (`compiler/src/runtime_cache.c`): a small case's C
build is ~0.2 s, not ~1.9 s. Delete that directory to start over.

**Which tests a task runs.** The full suite is the gate for a change that can
reach any program. For a change that cannot, run the narrow check instead,
and say in the commit message which one you ran:

| the change touches | run |
|---|---|
| `compiler/src/`, `compiler/runtime/`, `lib/core/`, the Makefile or the test runners | the full suite |
| a `lib/` module that many programs use (`ecs/`, `collections/`, `Math`, `Vec3`, `ui/`), or `run_cases.sh --grep` finds 50+ cases | the full suite |
| any other `lib/` module | `bash compiler/tools/run_cases.sh --grep '<its import path>'` (the cases that import it, in parallel), plus `rae build --emit-c` of every example that imports it (`grep -rl '<its import path>' examples`) |
| one example | build it (`rae build --emit-c`), run it if the change shows on screen, `make example-copy-gate` |
| `compiler/src/rae_toolchain.c`, `tools/toolchain-prepare.sh`, the `./rae` text | the check for the change, and `make -C compiler toolchain-store-test` (about 2 minutes, not in the full run) |
| `packages/<name>` | `bash compiler/tools/run_cases.sh --grep '<name>/'`, plus `rae build --emit-c` of the examples that use it |
| one gate or tool script | that gate alone (`make -C compiler tsan`, `bash compiler/tools/wasm_webgpu_smoke.sh`, ...) |
| docs, `QUEUE.md`, comments, `tools/devtools-web` | no unit tests (the commit hooks run the banned-terms gate) |

`--grep` finds the cases that name the module directly. A module that other
`lib/` modules import reaches further: grep for those importers too, or run
the full suite. When you are not sure the narrow check covers the change, run
the full suite. In a series of queued steps on the same area, run the narrow
check on each step and the full suite on the last one.

**If you background it, watch the RIGHT marker.** This has cost hours, three
times: a background run was waited on with

```bash
# WRONG — this can never match, and burns the entire bound every time.
until grep -q 'RAE_RUN_END' "$f"; do sleep 5; done
```

`RAE_RUN_END` is written by `watch-tests.sh` into **the checkout's live log**
(`compiler/tools/test-log-path.sh`; `/tmp/rae-test-live.log` in the main checkout) —
never to stdout, so it is never in the background task's
output file. Piping through `| tail -3` makes it worse: nothing at all reaches
that file until the pipeline ends. The marker that IS in the task file is the
runner's own `[exited with code N]`. Wait like this:

```bash
# RIGHT — ends the moment the run ends, gives up if the run dies, bounded.
log="$(compiler/tools/test-log-path.sh)"        # this checkout's live log
for t in $(seq 1 110); do
  grep -q '\[exited with code' "$f" && break   # the task wrapper's end marker
  grep -q 'RAE_RUN_END' "$log" && break         # the script's own
  kill -0 "$pid" 2>/dev/null || break           # producer gone: stop waiting
  sleep 6
done
```

Three rules behind it: bound every wait, check the producer is still alive, and
grep a marker that is actually written to the file you are grepping. A wait that
cannot end freezes the whole queue, not just your task.

**Killing a previous run: scope the pattern.** `pkill -9 -f 'make test'` matches
`make test` in EVERY repo on the machine, not just this one — it has killed
unrelated work. Match this repo's path, and give the process a chance to exit
cleanly before SIGKILL (a SIGKILLed `run_tests.sh` can leave a half-written
build cache, which is the corruption the one-run-at-a-time rule exists to
prevent):

```bash
pkill -f "$PWD/compiler/tools/(watch-tests|run_tests)" ; sleep 2
pkill -9 -f "$PWD/compiler/tools/(watch-tests|run_tests)" 2>/dev/null || true
```

**The unit cases run in PARALLEL by default** (`tools/run_tests_parallel.sh`,
#824/#846 — byte-identical verdicts to the serial runner at ~2.7x on 10 cores).
You do not need any flag. The old sequential runner is a debugging-only
fallback: `RAE_TEST_SEQUENTIAL=1 … watch-tests.sh` forces it. See
`docs/parallel-tests.md`.

**Every `run` case is leak-checked at exit (2026-09-30).** The runner runs
compiled `run` cases under `RAE_MEM_STATS=1` and FAILS one that exits with
Strings or buffers still allocated, even when its output matches
(`FAIL: name (leak at exit: …)`). A case that calls a `rae_ext_rae_mem_stats_*`
native gets the counters automatically — never rely on a name list, which is
how 429/918/921 passed while leaking. `RAE_TEST_MEMCHECK=0` turns the
exit check off for a quick local run; the full suite keeps it on. The
121_ui_editor example gate also runs `leaks --atExit`, which sees C/wgpu mallocs
that the Rae counters do not. Neither sees memory piling up in a container the
app still holds (it is freed at teardown): `RAE_MEM_STATS_EVERY_MS=N` prints
`[mem:live]` outstanding counts every N ms from the frame loop, and the 121 gate
fails when they grow during a 25 s pointer sweep.

**The VISUAL example smoke tests are NOT part of the unit suite, but you MAY
run them when a change warrants a visual check.** `run_examples.sh` builds and
renders every example in a real SDL/GPU window and takes screenshots — minutes
of wall time, and a window that briefly takes focus. `make test` /
`watch-tests.sh` run the non-visual unit suite only and print "Example smoke
tests (visual) not run"; they stay the fast default gate. When a renderer/UI
change genuinely needs pixels verified, it is fine to run the visual gate
(`make test-examples`, or `RAE_EXAMPLE_FILTER="106_mobile_ui" make test-examples`
to scope it, or a single `bin/rae run examples/...`) — use a timeout, and
narrow to the affected example(s) rather than rendering all of them. Prefer the
headless `rae build --emit-c` compile-check for pure type/signature changes
(no window, catches the same build errors); reach for the windowed gate when
the change could actually alter what is drawn. If you would rather the user run
it, ending with a note asking them to is still fine — but it is no longer
required, and "NO VISUAL TESTS" in an older task brief is not a hard bar.

**Example-copy gate.** `compiler/tools/example-copy-gate.sh` (`make
example-copy-gate`) fails on an example file that is a copy of another
example's file or of a `lib/` file and is not in
`compiler/tools/example-copy-allowlist.txt`, or on an allowlist line that is
no longer a copy (see "Example families" above). It runs as one pre-suite case
of every full run, right after the banned-terms gate, in well under a second.

**Banned-terms gate (#1016).** A handful of external project/product names
must never appear in this repository — not in code, docs, `QUEUE.md`, or
commit messages (three history rewrites so far). The gate
`compiler/tools/banned-terms-gate.sh` greps every tracked text file and the
messages of `origin/main..HEAD` against a term list that lives OUTSIDE the
repo (`$RAE_BANNED_TERMS_FILE`, default `~/.config/rae/banned-terms.txt`, one
case-insensitive term per line — never commit that list). It runs as the
second pre-suite case of every full run, right after `format-check-tree`; on
a machine without the list it prints `SKIP` and passes. Standalone:
`make banned-terms-gate`. Install the opt-in git hooks once per clone with
`make install-hooks` (`pre-commit` checks the staged changes, `commit-msg`
the message) so a slip is refused before it becomes a commit. Refer to such
a project as "game proto1" (or similar) instead.

**Warning-free C gate.** The C the compiler generates must compile without
warnings, although `rae run` compiles it with `-w`.
`compiler/tools/c-warnings-gate.sh` (`make c-warnings-gate`) emits the C of
121, 106, 122 and the browser-smoke apps (132, 134, 125) and compiles it with
`-Wall -Wextra -Werror` (unused-*, sign-compare and
missing-field-initializers off); it runs as one pre-suite case of every full
run. The rules it holds: a `view` is `const` in every position (parameter,
local, return, the `rae_View_*` wrappers), and a typed `Buffer(T)` handed to
a `Ptr` is cast to `void*` at that C boundary.

**TSan gate (docs/concurrency-model.md §5).** `compiler/tools/tsan-check.sh`
(`make tsan`) builds every threaded fixture (and 106_mobile_ui with its
Spotify poller) with `-fsanitize=thread` and fails on any ThreadSanitizer
report; it runs as one pre-suite case of every full run. A new fixture that
starts a thread goes on its CASES list. A new mutable static in the runtime
needs a lock, an `_Atomic`, or `__thread` — the gate is what notices.

**RealtimeSanitizer gate (docs/realtime-language-design.md §5).**
`compiler/tools/realtime-sanitize-check.sh` (`make -C compiler realtime-check`)
compiles the real-time fixtures' C with `-Werror=function-effects` (the
`realtime` / `noAlloc` promises, as clang's `nonblocking` / `nonallocating`)
and runs them under `rae run --sanitize realtime` (RealtimeSanitizer, LLVM's
clang: Homebrew's, which `make setup` installs; Apple's has none, and the gate
SKIPs that part without it). A new fixture with `realtime` functions goes on
its CASES list. Runtime C that `lib/` marks `realtime` carries
`RAE_NONBLOCKING` on its prototype in the runtime header.

**Type matrix (docs/generic-instances-design.md section 8).**
`compiler/tools/typeMatrix.py` (`make -C compiler type-matrix`) generates every
type x source x position as a function, plain and inside a generic function,
and checks values, leaks and AddressSanitizer; it runs as one pre-suite case of
every full run (about 10 s). `compiler/tools/type-matrix-known.txt` lists what
fails today and only gets shorter: a line that names something that passes
fails as STALE. A compiler change that makes a new combination fail is fixed,
not listed. `--only plain/Int` runs some programs, `--find` tries each function
alone.

**Stress cases (docs/stress-tests.md).** `stress/NN_name/` holds small
foot-gun programs on two shelves: `handles` (Rae does the right thing) and
`footgun` (Rae still gets it wrong — the case asserts the CURRENT bad
behavior verbatim). `stress/run.sh` (`make stress`, `RAE_STRESS_FILTER` to
scope) runs as one pre-suite case of every full run right after the
banned-terms gate; a `footgun` that stops reproducing FAILS as `FIXED?` on
purpose — flip it to `handles` in the same commit as the compiler fix, with
`fixedBy` filled in. Never "fix" a FIXED? by loosening its expect.

**Hardware checks (checks/README.md).** `checks/<name>/Main.rae` holds
programs that test one part of the GPU layer on a real GPU (or the browser
runtime) and exit 0 when they pass — they are not examples and do not go in
`examples/`. `checks/run.sh` (`make -C compiler checks`, `RAE_CHECK_FILTER`
to scope) runs them; a full `make test-examples` runs them too, and the
devtools page lists them in its Checks tab.

**naga is a test-suite dependency (2026-09-19).** A declared shader
(`shader(files: [...])`, docs/shaders-and-the-compiler.md) is validated with
the `naga` CLI at build time, and `run_tests.sh` / `run_examples.sh` set
`RAE_SHADER_VALIDATE=require`, so a machine without it FAILS every shader
fixture instead of silently skipping. `make setup` installs it
(`cargo install naga-cli`); `rae toolchain status` shows which one is found.

**Python 3 is a test-suite dependency.** The tree format check, the type matrix, the stress cases,
the server checks and the screenshot checks are Python scripts that use only its standard library
(web builds use one too). macOS has it with the Xcode command line tools; on Windows it is MSYS2's
`mingw-w64-clang-x86_64-python`. `make setup` says when it is missing. A script that writes a file
Rae reads writes it with `encoding="utf-8", newline="\n"`.

**The suite on Windows** runs in an MSYS2 CLANG64 shell with the same command. Two files in a
case's folder are read there only:

- `expected.windows.txt`: the output where Windows answers differently by design (its paths, its
  GPU backend, a part Rae does not have there yet). The plain `expected.txt` passes too.
- `notOnWindows.txt`: one line naming what Rae has no Windows part for (the WASM engine, ONNX
  Runtime, whisper.cpp). The case is skipped with that reason; delete the file when the part exists.

Never use either for a bug. A case that runs longer than `RAE_TEST_CASE_SECONDS` is ended and fails.
A check that compiles generated C itself takes its link flags from `compiler/tools/c-link-flags.sh`.

**Only ONE test run at a time IN A CHECKOUT.** Concurrent `make test` /
`watch-tests.sh` processes in one checkout corrupt each other's build files and
interleave its live log, which shows up as spurious failures. Runs in DIFFERENT
worktrees are fine side by side: each has its own log, lock and build files (the
shared runtime cache in `~/.cache/rae/runtime` is written atomically). Before
starting a run, KILL any earlier one of THIS checkout only, matched by its path, so
another worktree's run (another agent's) is left alone:

```bash
pkill -f "$PWD/compiler/tools/(watch-tests|run_tests)" ; sleep 2
pkill -9 -f "$PWD/compiler/tools/(watch-tests|run_tests)" 2>/dev/null || true
```

Then start the single run. If you need to re-run, kill first, then re-launch —
never launch a second run on top of a live one. `watch-tests.sh` also enforces
this itself: a run holds a lock next to its log (`<log>.lock`), and a
second `watch-tests.sh` prints "another test run (pid N) is writing ...;
waiting" and WAITS for the first to end (up to `RAE_TEST_LOCK_WAIT` seconds,
default 3600) instead of emptying the shared log under it. A killed run's
lock is cleared by the next run.

**Leave no app running (2026-10-08).** Every program you start — an example,
a scratch test, a screenshot capture — must be gone when you are done with it.
Seventeen orphaned `rae_compiled.bin` apps (window apps never exit by
themselves) once ran for hours, kept the fans at full speed and made the suite
take 34 minutes instead of 14. Prefer a run that ends by itself
(`RAE_AUTO_EXIT_SEC`, `RAE_HEADLESS_FRAMES`, `RAE_SDL_HEADLESS_MS`, a test
frame env); wrap every run in a timeout. Since 0.1.213 `rae run` passes a
timeout / `kill` / hang-up on to the app and the app ends when its `rae run`
dies, but a binary started directly (`.rae/build/app`, a gate's `$TMP_OUT/app`)
has no such guard. After any session that ran apps, check — and when the
machine feels slow, look here first:

```bash
pgrep -fl 'rae_compiled.bin|/rae_run_' || echo "no Rae apps running"
```

---

End of instructions.

<!-- SUMU_QUEUE_NOTE -->
## SUMU AI
SUMU AI is a voice-first desktop AI assistant app for running project tools and agent workflows.

## QUEUE.md
`QUEUE.md` is the shared task list for this project. The assistant
(you, running through SUMU) is the one that implements queue items
— so you are also expected to **add** new items when the user
identifies follow-up work that doesn't fit the current turn.

- **THE QUEUE IS THIS ONE FILE ONLY: the monorepo-root `QUEUE.md`.** It is
  the single source of truth. Do NOT create, read, or write a `QUEUE.md`
  anywhere else. SUMU only shows the root file, so another queue would be
  invisible and silently rot. If you find a second `QUEUE.md`, move any
  still-open tasks into the root queue and delete the duplicate.

- SUMU may create this file when queue features are used.
- SUMU writes the RUNNING marker (`[>sumu]` / `[>claude]`) when it
  dispatches a task; the agent that ran it writes the OUTCOME marker on
  the same line as its last act (`[x]` / `[failed]` / `[question]` /
  `[postponed]`, in the same commit as the work) — see the per-task brief.
- **You may freely append new items — WITHOUT an id.** A task's `#id`
  is an 8-digit number SUMU mints when it next loads the file; never
  guess a `#<next id>` (a guessed number collides with one guessed
  elsewhere, and a collision deletes a task). Use the `[ ]` marker and
  keep each item to a single line so SUMU's regex-style edits don't
  fight you. Line order is queue order (top = next). Example:

    `- [ ] Implement docs/ownership-model.md: …`

- **Insert a new item where it belongs, not at the end by default.** The end
  of the queue is the back of the line, behind every big design-sized task.
  Place by priority, among the open `[ ]` items:
  - a bug found while doing other work (a codegen failure, a leak, a silent
    wrong result, a flaky test) goes near the FRONT, ahead of the large
    multi-step work, because it is small and everything built on top of it
    inherits it;
  - a follow-up step of a series goes right after the series' other steps;
  - only genuinely later, larger or blocked work (needs a machine you do not
    have, waits on a decision) goes at the end.
  Moving open `[ ]` lines is fine. Never move or rewrite a line with a
  running marker of another agent, and keep `#id`s and `{d<n>}` intact.

- Keep manual edits simple (single-line items, no multi-line
  formatting) to avoid merge conflicts with SUMU's status updates.
