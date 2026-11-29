# An incremental sema and discovery: a design

Status: a design, nothing built (2026-11-29, Rae 0.4.188). It follows
`docs/split-c-compile-experiment.md`: "What one function's emit depends on", "A faster front end"
and "The C written once".

## Where a rebuild after an edit goes today

A dev rebuild after a one-line body edit (`rae run --debug`, measured on 0.4.187/0.4.188):

| | 106_mobile_ui | 136_walker_character |
|---|---|---|
| load (parse every file; the format preflight with its cache) | 0.16 s | 0.32 s |
| sema (the whole program) | 0.31 s | 0.93 s |
| emit (discovery, types, prototypes, every body, the `#line` pass) | 0.64 s | 1.22 s |
| the C: the split, one part (with the PCH), the link | 0.55 s | 0.82 s |
| **total** | **1.67 s** | **3.30 s** |

The front end is the whole program every time. 106 has 382 modules, 97 494 lines and 15 483
functions in its C; 136 has 654 modules and 190 835 lines. After the edit, one module's text
changed, and (measured, "A rebuild after one edit") one module's C. After the profiling of
0.4.186, the front end's samples are spread: no function above 2 %. So making it faster now means
doing less of it, not doing the same faster.

## What is decided per module, and what for the whole program

How the front end works today:

- **Load:** `module_graph_build` parses every file, and `merge_module_graph` links all their
  declarations into one `AstModule`.
- **Sema:** `sema_analyze_module` registers every declaration in one program-wide symbol table,
  analyzes each function body in program order, makes generic instances on demand
  (`specialize_decl`, `sema_analyze_instance`, drained by `sema_drain_instances`), and writes its
  answers **into the AST**: `resolved_type` on expressions and type refs, `decl_link` on calls,
  rewritten bodies (`reflect_instantiate_body`, `sema_rewrite_template_match_lets`).
- **Discovery:** the backend's discovery (`collect_type_refs_module`, `discover_specializations_*`,
  `c_register_sema_instances`) collects the instance list and the generic types from every body.
- **Emit:** the prefix (types, prototypes, module values, helpers, spawn thunks), then every
  body.

Sorted by what decides it:

| decided | by | from |
|---|---|---|
| a declaration's signature, a type's fields, a constant's value, an enum's cases | parse and sema of its module | that module's text, and the types it names |
| the symbol table: which names exist, where, overloads | registration | every module's declarations |
| a body's types, its calls' targets, its errors | sema of the body | its text, plus the **declarations** of everything it names |
| which generic instances exist, and in what order | sema on demand, then discovery | **every body** that names an instance |
| which generic types get a C type | discovery | every body and signature |
| whether a function hands back an alias (`rae_func_returns_alias`) | the backend, from the function's body and its calls | **that function's body**, read by its callers' emit |
| which functions are lent to, and their argument packs (`c_lend.c`) | the backend, before the bodies | **every body** with a lending spawn |
| `__rae_parallel_bodyN` numbering | a counter on `CompilerContext` | **the order** of every parallel loop in the program |
| the instance order in the C | the order sema first made each instance | **the order** of the bodies |
| a body's C | the emit | its own sema plus the declarations, the instance list, the alias answers of what it calls and the lend set |
| the C compile of a part | the C compiler | the header plus the part's text (already cached per part) |

So for a body edit, the whole-program parts are these four:

- the instance and generic-type sets (one body can name a new `List(X)`);
- two answers one body gives to others (its alias answer, its lending spawns);
- two numberings that follow program order (instance order, parallel bodies).

Everything else is local to the edited module, given the declarations.

## What a module's result is kept as, and keyed by

A result here is not a file. Sema writes into the AST, and the AST's nodes point at each other
across modules (a call's `decl_link` is a pointer to another module's `AstDecl`). Writing a
checked AST to disk and reading it back would be a serializer for every node kind, which is much
more work than the rest of this design together. So **the results stay in memory, in a compiler
process that lives across rebuilds**:

- `rae watch` already runs a supervisor and starts a child `rae` per rebuild. Instead, it keeps
  one child alive: the **compile server**. It holds the last build's checked program and gets
  "rebuild" from the supervisor. A crash or a fallback ends it, and the next rebuild starts a new
  one, which is today's build.
- A plain `rae run` stays one process. It gets the emit cache (0.4.185) for an unchanged program,
  and whole builds otherwise. A later `rae serve` daemon could serve it too; that is out of scope
  here.

The server keeps, per module (a source file):

- **its text's hash**, and its parsed and checked AST (already in memory);
- **its declarations' hash**: the text of every declaration header (signature, parameter modes,
  return types, type fields with their defaults, constant values, enum cases), its imports and
  opens, and its `when` conditions. Bodies are left out;
- **what its bodies ask the program for**: the instances (template and type arguments) and generic
  types its bodies name, and its lending spawn sites;
- **what it answers others**: each function's alias answer;
- **its emitted C**: each function body's text, keyed by the function, with the prototypes it
  writes before itself (nested-list drops).

And for the program:

- the prefix's text and its hash;
- the instance list and the generic-type list, each with the modules that ask for each entry;
- the parts' assignment (module to part) and each part's text.

## A body edit re-checks only its module

On "rebuild", the server:

1. **Loads.** It stats every module file. A file whose size and modification time are unchanged is
   left as it is (a hash confirms a changed time). It parses each changed file. If a file was added
   or removed, or the imports changed, it falls back.
2. **Compares declarations.** If a changed module's declarations hash differs, it falls back
   (below).
3. **Swaps bodies.** Each function and method of the changed module keeps its `AstDecl` object,
   because other modules' calls point at it. Its body becomes the new parse's body, and its line
   numbers are updated. Each instance made from a template in this module keeps its `AstDecl` too,
   and gets a new clone of the new template body.
4. **Checks the module's bodies again.** It runs the body part of sema
   (`sema_analyze_decl` for each function of the module, and `sema_analyze_instance` for its
   instances), with the file's scope set as in the whole build. Its errors are reported. If there
   is one, the build fails, and the server keeps the last good program, so the next rebuild
   compares against that.
5. **Checks what it asks the program for.** It collects the new bodies' instance and generic-type
   requests and lending spawns. If the union over all modules is not the same set as before, it
   falls back. (Adding a set entry could be incremental later; see the steps below.)
6. **Checks what it answers.** It recomputes the module's alias answers. If one changed, it emits
   again the bodies of that function's callers, found from the kept call links. They need no new
   sema: only their emitted copy-or-take changes.
7. **Emits.** It emits the module's bodies and its instances' bodies, through the same emitter. It
   puts them in place of the old texts in their parts. The prefix is reused, since its hash is
   unchanged when the sets and declarations are. The parts that changed are written. The `#line`
   pass runs per part on the changed text: its resume directives number the part's own lines (see
   "Preconditions").
8. **Compiles.** As today: the changed parts (PCH, object cache), the link, no `.dSYM`.

## What falls back to the whole program

A whole build (today's), in the server, which then keeps its new state:

- a changed declaration: a signature, a parameter mode, a return type, a type's fields or their
  defaults, a constant's value, an enum's cases, an alias, a `when` condition, an import or an
  `open`;
- a module added, removed or renamed; a package's pin or path changed; a `.raepack` change;
- a changed instance or generic-type set, or lending set;
- a changed `embedText` file or shader part, since these are read during sema;
- a changed compiler binary, command line, or `RAE_*` environment (the emit cache's key);
- a server that holds more than a set amount of memory (the arenas only grow: an old body stays
  allocated), or one that has made 50 incremental rebuilds. Starting a new one is the cheap way to
  stay correct.

The fallback is always right, and today's numbers are its cost.

## Preconditions: the C must not depend on the order bodies are seen

An incremental rebuild must produce the same C as a whole one. Three things follow program order
today, and must stop doing so first:

1. **The instance order.** Instances are written in the order sema first made them. A body edit
   that makes a known instance first in an earlier module would reorder them. Write them in a
   canonical order instead (by template, then mangled name), and the generic types too. This
   changes today's C once. After that, a full and an incremental build agree by construction.
2. **`__rae_parallel_bodyN`.** The counter `parallel_thunk_counter` on `CompilerContext` numbers
   every parallel loop in the program. Name each parallel body by its enclosing function's mangled
   name and an index within the function, as was done for `__rae_nonetmpN` (0.4.185).
3. **The C file's own `#line` resume directives** carry the line numbers of the whole file. With
   parts kept per module they must number the part's own lines, or be left out of the parts, as
   the split already does.

These three are a good first step on their own. `RAE_EMIT_ORDER_CHECK` gets a third mode,
`modules`, which emits the modules' bodies in reverse module order, and must show no difference.

## The check that the C stays byte-identical

- **`RAE_INCREMENTAL_CHECK=1`:** after each incremental rebuild, the server also does a whole build
  in a fresh process and compares the two C files byte for byte (and the parts). On a difference it
  prints the first differing function, and the build fails. It is used by the test below, and by
  hand while developing.
- **An edit test (a gate).** For a set of programs (106, 121, 136 and 20 cases with generics,
  spawns, parallel loops, lending and `embedText`), apply scripted edits one after another in one
  server, and check each rebuild with `RAE_INCREMENTAL_CHECK`. The edits are:
  - add a `log` line to a function;
  - change a literal;
  - swap two independent statements;
  - make a function hand back an alias, or stop doing so;
  - name a new instance (this must fall back);
  - change a signature (this must fall back);
  - break a body with an error and fix it again.
- `RAE_EMIT_ORDER_CHECK` twice, reverse and modules: 0 differences.
- The normal suite and the suite with every case a split dev build stay green. The server is not
  used there: they are fresh processes.

## What it would give

For a body edit with no fallback, the steps cost:

| step | 106 | 136 |
|---|---|---|
| stat the module files, parse the changed one, the preflight for it | ~0.01 s | ~0.01 s |
| sema of one module's bodies and its instances (a module is ~1/300 of the program; a large one maybe 5 %) | 0.01-0.02 s | 0.01-0.05 s |
| the sets and alias answers compared, the callers emitted again if needed | ~0.01 s | ~0.01 s |
| emit of the module's bodies, the changed part written | ~0.02 s | ~0.03 s |
| the changed part's C compile (PCH) and the link | ~0.40 s | ~0.55 s |
| **total** | **~0.45 s** (1.67 s today) | **~0.65 s** (3.30 s today) |

The C compile of one part (about 1/8 of the program) is then most of the rebuild. Making parts
smaller would shrink it. With the server, a part can follow a module bucket of any size, since the
split no longer runs over the whole file. 16 or 32 smaller parts would cost the first build a little
and cut this step about in half. An edit that falls back costs today's time.

## Steps, in order (not queued: the decision to build it comes first)

1. The preconditions: the canonical instance and generic-type order, parallel bodies named per
   function, and `RAE_EMIT_ORDER_CHECK=modules`. This changes today's C once, checked by the
   order check and the suites.
2. Per-module bookkeeping in a whole build: the declarations hash, the requested sets, the alias
   answers, the bodies' emitted texts. Nothing uses it yet; a test compares what it records with
   a second build's.
3. The compile server in `rae watch`: keep the child, rebuild on request, with only the fallback
   path (a whole build in place). Measure that it gives today's numbers.
4. The body path: swap, re-check, emit, write the changed parts, with `RAE_INCREMENTAL_CHECK` and
   the edit test as its gate.
5. Smaller parts for the server's builds, measured.
