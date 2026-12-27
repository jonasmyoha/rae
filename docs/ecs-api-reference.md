# lib/ecs — API reference

The reusable ECS core, extracted out of `lib/ui/` so every Rae program (UI, 3D,
gameplay, headless) builds on the same entities, component tables, queries,
systems, registry and serialization. Rationale and the "ECS is Rae's default
architecture" argument live in `ecs-general-architecture.md`; this file is the
practical API surface, verified against `lib/ecs/*`.

Conventions: a component is any plain `type`; a **table** stores one component
kind for many entities; a **World** is an app-defined struct that embeds one
`EntityAllocator` plus one `ComponentTable(T)` field per component (`UiWorld`,
`World3d`, the 116 `GameWorld` are all this shape). Generic functions take the
element type as a leading `T: type` argument that is inferred from the table at
the call site — you write `componentView(this: table, entityId: e)`, not the `T`.

## Entities & handles — `lib/ecs/entity.rae`, `lib/ecs/world.rae`

An entity is a generational handle, never a bare index:

```rae
type EntityId { index: Int, generation: Int }
func noEntity() ret EntityId                 # the null handle (index -1)
func entityId(v: view Int) ret EntityId      # wrap a raw index (generation 0)
func isNone(this: view EntityId) ret Bool
```

`EntityAllocator` is the whole lifecycle core — index recycling, the generation
table, and an O(1) dense live-set:

```rae
func createEntityAllocator() ret EntityAllocator
func allocEntity(this: mod EntityAllocator) ret EntityId    # reuse a freed slot (bumped gen) or a fresh index
func freeEntity(this: mod EntityAllocator, entityId: view EntityId)   # bump generation, recycle index, O(1) drop from alive
func allocatorIsAlive(this: view EntityAllocator, entityId: view EntityId) ret Bool
func allocatorAliveCount(this: view EntityAllocator) ret Int
func allocatorGeneration(this: view EntityAllocator, index: view Int) ret Int
```

Iterate live entities via `world.allocator.alive` (a dense `List(EntityId)`).
Recycling + generation is what lets a freed handle compare unequal to any future
entity reusing its slot (`687`, `681`, `682`).

## Component tables — `lib/ecs/component_table.rae`

A sparse set: O(1) add / get / remove by `EntityId`, dense contiguous storage for
iteration, a table-level `generation` counter, and per-entity modify stamps.

```rae
type ComponentTable(T: type) { ... }
func createComponentTable(T: type) ret ComponentTable(T)

func componentSet(this: mod ComponentTable(T), entityId: view EntityId, data: own T)
func componentHas(this: view ComponentTable(T), entityId: view EntityId) ret Bool
func componentCopy(this: view ComponentTable(T), entityId: view EntityId) ret opt T    # owned deep copy; none if missing
func componentView(this: view ComponentTable(T), entityId: view EntityId) ret view T    # read-only alias; the zero value if missing
func componentMod(this: mod ComponentTable(T), entityId: view EntityId) ret mod T        # write-through alias
func componentRemove(this: mod ComponentTable(T), entityId: view EntityId)               # ordered? no — swap-remove
func componentCount(this: view ComponentTable(T)) ret Int

# Dense iteration (index 0..count):
func componentEntityAt(this: view ComponentTable(T), i: view Int) ret EntityId
func componentCopyAtDefault(this: view ComponentTable(T), i: view Int) ret T          # owned deep copy by dense index

# Change tracking:
func componentTableGeneration(this: view ComponentTable(T)) ret Int    # bumped on any set/mod/remove
func componentModStamp(this: view ComponentTable(T), entityId: view EntityId) ret Int
```

`componentMod` returning a live `mod T` is the #1 ECS ergonomic — drive an entity
in place, no copy-out/mutate/set-back. Dense order is insertion order UNTIL the
first non-tail `componentRemove` — see the iteration-order contract below.

**Read with `componentView`, change with `componentMod`; copy only when a value
must be independent of the table.** `componentView` is a read-only reference into
the table's storage (no copy), `componentMod` a writable one (writes land in the
row; no `componentSet` write-back). For an entity without the component,
`componentView` lends the type's zero value (`T.default()`, from storage the
program keeps; since 0.4.342), never another entity's row; `componentMod` has no
such answer (a shared zero value must not be written), so check `componentHas`
first. By dense index the same pair is
`queryViewAt` / `queryModAt` (ecs/Query). To change one field of a component,
write it through `componentMod` — never copy it out, edit, and `componentSet` it
back.

`componentCopy` and `componentCopyAtDefault` return independent owned values,
including recursive copies of String/List/Map fields; mutating that copy never
writes back to the table. They are the exception, named for what they do (the
read that looked cheap used to be called `componentGet`). `componentCopy`
returns `opt T`, so a missing component is `none` and can never pass for another
entity's row. A copy is right only when the value must outlive or be
independent of its row: duplicating a component onto another entity in the same
table (adding a row may move storage a view points into), a snapshot into
another table (previous-frame transforms), a value an API returns with a default
fallback, or locals that are stepped and written back whole.

### Iteration-order contract (#810)

`componentRemove` is a **swap-remove**: the LAST dense row moves into the removed
row's slot (its data and its change stamp move with it), the sparse map is
repointed, and the array stays dense. That is the deliberate data-oriented choice
— O(1) remove, no holes — and order instability is its honest cost. The exact
guarantee, pinned by test `738_ecs_dense_order`:

- **Dense order is insertion order until the first non-tail `componentRemove`.**
- **After a non-tail remove, order is UNSPECIFIED** — the moved tail row now sits
  where the removed row was. Removing the TAIL row leaves the rest untouched.
- **Dense indices are valid only for the current walk**: never store a dense
  index (or a `QueryNMatch`) across a structural mutation or across frames.
  Look the entity up again.
- **Do not derive draw order, pool slots, or "the first one" from dense order.**
  Carry the key you mean as a component field (`PropKind.slot`, `LayerRoot.order`,
  a `cluster` id) or pick by a stable key (lowest `EntityId.index`), and let the
  iteration be in any order.

There is deliberately NO order-preserving remove and NO ordered index: both would
pay memory or O(n) on every table to buy back a convenience no system needs (the
audit below found none). If a future system genuinely cannot be made
order-independent, the smallest opt-in is an O(n) order-preserving remove used
by THAT table alone — never a general ordered structure.

**Audit (#810) — every dense-order consumer, and why it holds:**

| System | Iterates | Why order does not matter |
|---|---|---|
| UI paint (`ui/RenderSystem`) | paintable roots | explicit `LayerRoot.order` + parent-before-child hierarchy traversal; never dense draw order |
| Deferred G-buffer (`GbufferWorld`) | `meshRenderers` | depth-resolved — submit order does not change the image |
| Forward meshes (`Gpu3d`) | `meshRenderers` | opaque + depth-tested |
| SDF clusters (`Gpu3dWorld` scene + shadow) | `sdfs` | membership is the explicit `cluster` id; the cluster HEAD is the lowest `EntityId.index` (stable key — was dense-first, fixed in #810) |
| 114 grass field | `grassBlades` | each blade carries its own `slot` |
| 114 terrain props / tiles | `propKinds`, `tileMeshes` | each entity carries `PropKind.slot`; pool slot is a component field, never the dense index |
| UI layers (`ui/Layer`) | `LayerRoot` | explicit `order` field |
| 106 hero widgets | `heroWidgets`, `sprites` | key lookup / rename-all — position irrelevant |
| 106 debug anchor | `debugAnchors` | first-of-one (only one entity, by design) |
| Query joins (`query2`..`query5`) | dense indices | valid only during the walk, by contract |
| Cross-frame cached dense indices | — | none exist in the tree |

## Borrowing rules — disjoint fields and element references (#812)

Every system leans on these rules; until now they were folklore. This is the
checked, precise story — including what is *permitted because nothing checks it*,
which is not the same as *proven safe*.

### What the checker actually enforces (the complete list)

1. **Reference bindings are bind-once.** `let name: view T = place` /
   `let name: mod T = place`; never `var` (*"aliases are bind-once; declare with
   'let', not 'var'"*). Collection-loop and field-loop bindings are aliases too.
2. **`view` never promotes to `mod`.** You cannot bind `mod` to a `view`, nor
   assign through a `view` (*"cannot assign through read-only view"*).
3. **A reference cannot alias a copy.** `copyAt` returns a detached value; to alias
   storage use `viewAt`/`modAt` (*"`copyAt` returns a copy; use `viewAt` or `modAt`
   to alias storage"*).
4. **A reference cannot be bound to a call that returns ownership.** Take the value
   with `let name: T = …`, or use a reference-returning accessor.
5. **The one aliasing rule (#658):** while an `if let p: view/mod T =
   list.viewAt/modAt(index:)` binding is live, the **same** `List` may not be
   structurally mutated in that branch — `add`, `set`, `insert`, `remove`,
   `swapRemove`, `clear`, `drop`, `grow`, `pop` — because `add` past capacity
   reallocates the storage the pointer aliases. The same rule guards a
   collection-loop body against its source List. Mutating a **different** List is
   fine. It is a conservative, lexical check: it matches those method names on that
   place; it does not do lifetime inference.

6. **The ECS element-reference rule (#814):** the same guard for
   `componentMod`/`componentView`/`queryModAt`/`queryViewAt` (and the
   `queryNViewX`/`queryView` accessors) against `componentSet`/`componentRemove`/
   `clearEntityComponents` on the *same* table — detailed under "Element
   references" below.

That is all of it. There is **no rule about struct fields**.

### What is allowed — permissive by design

- **Two `mod` borrows of disjoint fields of one struct/world at once.**
  `world.controllers` and `world.animStates` both `mod` in one system is the
  everyday shape; no rule fires. A `mod T` parameter is a borrow of the argument
  place for the call, so passing two fields as two `mod` args is two disjoint
  borrows, and the callee may hold element refs into its `mod` table and write
  through them.
- **An element ref held across several calls.** The 114 pattern — one borrowed
  `ThirdPersonController` threaded through `updateWalkerMovement` and then
  `groundWalker` — is allowed and correct.
- **An element ref into one table plus a `mod` element ref into another** at the
  same time.
- **The same field passed twice as `mod`.** Also allowed — but only because the
  checker has no struct-field aliasing rule at all. Two live mutable references to
  one table are the programmer's responsibility; the compiler will not object.

Why this is sound in the common case: a field reference is a pointer into the
struct, and a field borrow never moves or reallocates the struct, so disjoint
field refs stay valid for their whole scope. What CAN move is a table's dense
storage — which is exactly the element-reference rule next.

### Element references: the exact validity rule — and today's hole

`componentView` / `componentMod` (by entity) and `queryViewAt` / `queryModAt` (by
dense index) return a pointer into the table's dense storage. It is valid until
the table is **structurally mutated**:

- `componentSet` of a **new** entity appends — past capacity it reallocates, and
  the ref **dangles**;
- `componentRemove` swap-removes — the ref's slot may now hold a **different
  entity's** data;
- `componentSet` of an entity that is **already present** overwrites in place and
  does not move storage.

**This is enforced (#814), with the same shape as rule 5.** Taking a
`view`/`mod` binding through any of those accessors makes the table the
accessor's first argument names the *aliased table* for the rest of the
enclosing block (nested blocks included) and for an `if let` branch; a structural
mutation of that same table while the reference is live is rejected:
`componentSet` (any — the append-vs-overwrite case cannot be told statically),
`componentRemove`, and `clearEntityComponents` on the *owning world* (which
reaches every table inside it). Diagnostic: *"cannot mutate a ComponentTable while
a componentMod/queryModAt reference ('p') aliases one of its rows — finish with
the reference first, or mutate before taking it."* A different table stays legal,
and so does passing the aliased table on as an argument (parity with the List
rule). Because the query loop binds its rows through `queryModAt`/`queryViewAt`,
mutating a **joined** table inside a query-loop body is caught too.

The fix is always the same:

> Finish with the reference, then mutate — or mutate first and take the
> reference afterwards. To hold a value across a mutation, copy it out.

### Worked ECS examples

```rae
# ALLOWED — two disjoint tables of one world, both written, in one system:
func movementSystem(world: mod GameWorld, dt: view Float) {
  loop let entityId: EntityId, controller: mod ThirdPersonController, anim: mod AnimationState
       in query2(tableA: world.controllers, tableB: world.animStates) {
    updateWalkerMovement(controller: controller, intent: intent, cameraYaw: yaw, dt: dt)
    groundWalker(controller: controller, groundZ: groundZ)   # same borrowed ref, next call
    anim.phase = anim.phase + dt
  }
}

# ALLOWED — one element ref threaded through several calls (114):
let controller: mod ThirdPersonController = componentMod(this: world.controllers, entityId: hero)
updateWalkerMovement(controller: controller, intent: intent, cameraYaw: yaw, dt: dt)
groundWalker(controller: controller, groundZ: groundZ)

# ALLOWED — a ref into one table plus a ref into another:
let pos: mod Position = componentMod(this: world.positions, entityId: e)
let vel: view Velocity = componentView(this: world.velocities, entityId: e)
pos.x = pos.x + vel.v * dt

# REJECTED (#814) — structural mutation of the table you hold a ref into:
let pos: mod Position = componentMod(this: world.positions, entityId: e)
componentSet(this: world.positions, entityId: other, data: Position { x: 0 })   # may realloc -> pos dangles
pos.x = 1
# -> error: cannot mutate a ComponentTable while a componentMod/queryModAt reference ('pos') aliases one of its rows
# Fix: do the componentSet first, THEN take the ref; or copy the value out.
```

## Queries — `lib/ecs/Query.rae`

Join tables on the entities they share, probing the smallest table:

```rae
type Query2Match { entityId: EntityId, indexA: Int, indexB: Int }
func query2(A: type, B: type, tableA: view ComponentTable(A), tableB: view ComponentTable(B)) ret List(Query2Match)
type Query3Match { entityId: EntityId, indexA: Int, indexB: Int, indexC: Int }
func query3(A: type, B: type, C: type, tableA: ..., tableB: ..., tableC: view ComponentTable(C)) ret List(Query3Match)
func query4(A, B, C, D: type, tableA: ..., tableD: view ComponentTable(D)) ret List(Query4Match)
func query5(A, B, C, D, E: type, tableA: ..., tableE: view ComponentTable(E)) ret List(Query5Match)
```

Each match carries the dense indices, so you fetch the row with the accessors
without a second lookup:

```rae
loop let hit: view Query2Match in query2(tableA: world.positions, tableB: world.velocities) {
  let pos: mod Position = queryModAt(table: world.positions, denseIndex: hit.indexA)
  let vel: view Velocity = queryViewAt(table: world.velocities, denseIndex: hit.indexB)
  pos.x = pos.x + vel.dx
}
func queryModAt(table: mod ComponentTable(T), denseIndex: view Int) ret mod T
func queryViewAt(table: view ComponentTable(T), denseIndex: view Int) ret view T
func queryCount(table: view ComponentTable(T)) ret Int                          # packed row count
func queryEntityAt(table: view ComponentTable(T), denseIndex: view Int) ret EntityId
```

`queryCount` / `queryEntityAt` are the two reads the single-table query LOOP is
lowered onto (below); they are `componentCount` / `componentEntityAt` under the
query spelling.

`tagged(D, T, dataTable, tagTable)` is `query2` specialized to "data table
filtered by a zero-field tag" — the **with T** filter. `query` / `queryView`
iterate one table.

The query ladder is FIXED at `query2`..`query5` (each hand-written in the same
smallest-table-probe style; no variadic generics — declined, see the wishlist).
Each `queryNViewX(tableX, hit)` reads slot X of an N-way match through a `view`
ref without bumping the generation; `queryModAt(table, hit.indexX)` writes.

Filters are PLAIN FUNCTIONS, not a builder (#807):

```rae
func tagged(D, T: type, dataTable: view ComponentTable(D), tagTable: view ComponentTable(T)) ret List(Query2Match)   # with T
func without(D, T: type, dataTable: view ComponentTable(D), tagTable: view ComponentTable(T)) ret List(QueryMatch)  # without T
func changedSince(T: type, table: view ComponentTable(T), sinceGeneration: view Int) ret List(QueryMatch)         # changed
```

`without` walks the data table (a negation has no smaller set to drive off) with
one O(1) probe per entity; its matches index the DATA table. `changedSince`
returns only entities written after `sinceGeneration`, read straight off the
per-entity stamps the table already keeps — a system records
`componentTableGeneration(table)` after a run and passes it next time to touch
only what moved. It complements `Schedule`'s table-level skip with an
entity-level filter.

### The query loop — Rae's native join walk (#807)

A system's core statement is "for every entity that has these components, give
me those components". Rae spells that directly:

```rae
loop let entityId: EntityId, p: mod Pos, v: view Vel in query2(tableA: pos, tableB: vel) {
  p.x = p.x + v.v
}
```

- Iterates a `query` or `query2`..`query5` call (bare, or `Query.`-qualified).
- An optional leading `name: EntityId` binding receives the entity.
- The remaining bindings map POSITIONALLY to the joined tables (binding 1 ↔
  `tableA`, …) and must be `mod` or `view`: a `mod` binding writes through to the
  table and bumps its change stamp exactly like `queryModAt`; a `view` binding
  reads without dirtying anything.
- Each table argument must be a table name or field path (`pos`,
  `world.positions`) — the loop aliases each component back into that same table.

It is PURE SUGAR, resolved in the parser: the statement expands to ordinary
Rae — the storage-aliasing accessor bindings systems used to write by hand — so
sema and codegen see plain code and the compiled C is the hand-written idiom
exactly. A JOIN hoists its match list and walks it:

```rae
let raeQueryHits0: List(Query2Match) = query2(tableA: pos, tableB: vel)
loop let raeQueryHit0: view Query2Match in raeQueryHits0 {
  let entityId: EntityId = raeQueryHit0.entityId
  let p: mod Pos = queryModAt(table: pos, denseIndex: raeQueryHit0.indexA)
  let v: view Vel = queryViewAt(table: vel, denseIndex: raeQueryHit0.indexB)
  p.x = p.x + v.v
}
```

A SINGLE table builds no list at all: the loop walks the table's packed rows
by index, so a per-frame system over one table allocates nothing (the
`query(table: t)` call in the source is never made):

```rae
loop let entityId: EntityId, fade: view HoverFade in query(table: fades) { … }
# lowers to
let raeQueryCount0: Int = queryCount(table: fades)
loop var raeQueryIndex0: Int = 0, raeQueryIndex0 < raeQueryCount0, ++raeQueryIndex0 {
  let entityId: EntityId = queryEntityAt(table: fades, denseIndex: raeQueryIndex0)
  let fade: view HoverFade = queryViewAt(table: fades, denseIndex: raeQueryIndex0)
  …
}
```

The count is read once, before the loop, exactly as the list was; the
no-structural-mutation rule (`componentSet` of a new entity / `componentRemove`
on a table a live binding aliases is rejected, see the borrow rule above) is
what keeps the indices valid in both forms. The explicit forms stay valid — they
are what the loop means. Nested query loops each own their own hidden
count/counter or result list.

## Tags — `lib/ecs/tag.rae`

A tag is a zero-field marker component (`type FooTag {}`); its table stores
presence only:

```rae
func addTag(table: mod ComponentTable(T), entityId: view EntityId)
func removeTag(table: mod ComponentTable(T), entityId: view EntityId)
func hasTag(table: view ComponentTable(T), entityId: view EntityId) ret Bool
func tagCount(table: view ComponentTable(T)) ret Int
func taggedEntities(table: view ComponentTable(T)) ret List(EntityId)
```

## Hierarchy — `lib/ecs/hierarchy.rae`, `lib/ecs/HierarchySystem/`

`Children` (the ordered child list on the parent) is AUTHORITATIVE and serialized;
`Parent` is the DERIVED reverse index (#769). Callers never edit either table by
hand — `setParent` (append) and `insertChild` (explicit index) are the only
mutation entries and keep both sides consistent:

```rae
type Children { ids: List(EntityId) }     # authoritative, ordered
type Parent { parent: EntityId }          # derived reverse index

func setParent(parents: mod ComponentTable(Parent), childrens: mod ComponentTable(Children), child: view EntityId, parent: view EntityId)
func insertChild(parents: ..., childrens: ..., parent: view EntityId, child: view EntityId, index: view Int)
func getChildren(childrens: view ComponentTable(Children), parent: view EntityId) ret List(EntityId)   # a COPY
func rebuildParentsFromChildren(parents: mod ComponentTable(Parent), childrens: mod ComponentTable(Children))  # after a bulk load / self-heal
func detachForDestroy(parents: ..., childrens: ..., entityId: view EntityId)     # unlink one node, orphan its children
func destroySubtree(allocator: mod EntityAllocator, parents: ..., childrens: ..., root: view EntityId)
```

`HierarchyOrder` caches a parent-before-child topological order, dirty-tracked on
the Children table generation, so systems iterate a flat list once instead of
pointer-chasing the tree:

```rae
func createHierarchyOrder() ret HierarchyOrder
func depthOrder(state: mod HierarchyOrder, parents: view ComponentTable(Parent), childrens: view ComponentTable(Children)) ret view List(EntityId)
```

## Transforms — `lib/ecs/transform.rae`, `lib/ecs/TransformSystem/`

`Transform2D`/`Transform3D` are the local transforms; `WorldTransform2D`/`3D` the
composed world transforms a system derives:

```rae
func transformSystem3D(orderState: mod HierarchyOrder,
                       transforms: view ComponentTable(Transform3D),
                       worldTransforms: mod ComponentTable(WorldTransform3D),
                       parents: view ComponentTable(Parent),
                       childrens: view ComponentTable(Children))
func transformSystem2D(...)   # same shape for the 2D pair
```

Pass 1 sets every root's world = local; pass 2 walks `depthOrder` composing each
child onto its parent's world transform. `PrevTransformSystem/` keeps the
previous-frame transforms (motion vectors / TAA) without manual lockstep.

## Registry & serialization — `lib/ecs/registry.rae`, `lib/ecs/serialize.rae`

The registry maps a component/resource NAME to its flags; the flags decide what a
generic serializer does — NOT a per-name switch and NOT a type annotation:

```rae
const serialize: Int = 1     # persist to save files
const replicate: Int = 2     # send over the network
const editorOnly: Int = 4    # exists only in the editor
const resource: Int = 8

func createComponentRegistry() ret ComponentRegistry
func registerComponent(reg: mod ComponentRegistry, name: view String, flags: view Int)
func registerResource(reg: mod ComponentRegistry, name: view String, flags: view Int)
func registeredHasFlag(reg: view ComponentRegistry, name: view String, flag: view Int) ret Bool
```

Serialize a world to JSON, one fragment per table, each gated by the registry
flag and written through the compiler-generated per-struct `toJson()`/`fromJson()`
(which recurse into nested structs and List fields, #768):

```rae
func createWorldJson() ret WorldJson
func addComponentTable(writer: mod WorldJson, table: view ComponentTable(T), name: view String, registry: view ComponentRegistry)
func finishWorldJson(writer: view WorldJson) ret String
func loadComponentTable(table: mod ComponentTable(T), name: view String, registry: view ComponentRegistry, doc: view JsonDoc)
func addResource(writer: mod WorldJson, name: view String, valueJson: view String, registry: view ComponentRegistry)
func resourceJson(name: view String, registry: view ComponentRegistry, doc: view JsonDoc) ret String
```

## Whole-world helpers via field reflection (#760)

The per-table sweeps a whole-world op needs — clear an entity from every table,
serialize every table — are written ONCE, generically, with the compile-time
field loop (`docs/compile-time-reflection.md`), NOT a compiler-synthesised builtin
and NOT an `@`-attribute:

```rae
# lib/ecs/world.rae — one definition for every World.
func clearEntityComponents(W: type, world: mod W, entityId: view EntityId) {
  loop let table: mod ComponentTable(any) in fields(world) {
    componentRemove(this: table, entityId: entityId)
  }
}
```

`fields(world)` unrolls at compile time to one statement per `ComponentTable`
field (non-table fields — the allocator, hierarchy caches, resources — are skipped
by the `ComponentTable(any)` filter); `W` is inferred from the argument. The same
form drives registry-gated serialize (`worldToJson` = `loop ... in fields(world) {
addComponentTable(name: fieldName(table), ...) }`). `destroyEntity` (UiWorld) and
the per-system despawn helpers call `clearEntityComponents`; UiWorld's machine
snapshot (`lib/ui/serialize.rae`) and the 116 `GameWorld` snapshot use the loop.
There is **no** compiler-synthesised per-World helper — the capability is expressed
in Rae via a general reflection primitive.

## Resources — `lib/ecs/world.rae`, `docs/ecs-resources.md`

A resource is what a World has exactly one of (one Clock, one input snapshot), so
it is a PLAIN FIELD on the World struct, not a per-entity component — no id, no table, no
query. It serializes as a single top-level value (`addResource`/`resourceJson`),
gated by the same registry rule (`registerResource(reg, name, serialize)` for an
authored resource; `flags: 0` for a runtime one that is rebuilt each run).

## Events & queues — `lib/ecs/event.rae`, `lib/ecs/queue.rae`

```rae
func createEventQueue(T: type) ret EventQueue(T)
func eventSend(this: mod EventQueue(T), value: own T)
func eventCount(this: view EventQueue(T)) ret Int
func eventAt(this: view EventQueue(T), i: view Int) ret T
func eventFrameAdvance(this: mod EventQueue(T))   # double-buffer: this frame reads last frame's events
```

`Queue(T)` is a plain FIFO (`enqueue`/`queueAt`/`clearQueue`). Events are never
persisted.

## Schedule — `lib/ecs/schedule.rae`

An ordered list of named systems with a per-system dirty-gate, so a system runs
only when the generation it reads has moved:

```rae
func createSchedule() ret Schedule
func addSystem(schedule: mod Schedule, name: view String) ret Int
func scheduleShouldRun(schedule: mod Schedule, index: view Int, readGeneration: view Int) ret Bool
```

The manual per-frame call order in the examples is the seam a richer scheduler
would own (see the wishlist).

## Systems own their tables — `lib/ui/UiSystems.rae`, the outboxes, bundles (2026-09-22)

The ECS split (`docs/ecs-systems-own-their-tables.md`) added this surface:

```rae
# lib/ui/UiSystems.rae — the lib's derived tables, on the system that derives them
type UiSystems { layout: LayoutSystem, safeArea: SafeAreaSystem, hierarchy: HierarchySystem,
                 transform2d: Transform2dSystem, animation: AnimationSystem,
                 heroTransition: HeroTransitionSystem, button: ButtonSystem }
func createUiSystems() ret UiSystems
func clearUiSystemsEntity(uiSystems: mod UiSystems, entityId: view EntityId)
# every lib system / reader: `world: mod UiWorld, uiSystems: view | mod UiSystems`
func uiShouldRun(schedule: mod Schedule, world: view UiWorld, uiSystems: view UiSystems, index: view Int) ret Bool
#   = declared world generation + uiSystemsReadGeneration (Pipeline.rae lists per stage)

# lib/ui/Registry.rae — the pending-components outbox
type PendingComponent { entityId: EntityId, name: String, json: String, sceneId: String, nodeId: String }
#   world.pendingComponents: what the loader had no UiWorld table for
func applyComponentInto(S: type, system: mod S, world: mod UiWorld, pending: view PendingComponent) ret Bool
func reportUnknownComponent(world: mod UiWorld, pending: view PendingComponent)   # fail / diagnostic
func reportPendingComponents(world: mod UiWorld)                                   # apps with no tables
func uiFrameEnd(world: mod UiWorld, uiSystems: mod UiSystems)                      # report + release

# lib/ui/Ecs.rae — the dead-entities outbox
#   destroyEntity / destroyEntitySubtree / unmountPage RETIRE the entity (isAlive false at once)
#   and queue it on world.deadEntities; the index is recycled only by
func releaseDeadEntities(world: mod UiWorld, uiSystems: mod UiSystems)
# lib/ecs/World.rae: freeEntity = retireEntity + recycleEntityIndex

# lib/ui/ButtonSystem/ — the button behavior, gathered (one type, three phases)
func buttonInteractionClear / buttonInteractionMark   # from the hit test (stage input)
func buttonStyleUpdate(world, uiSystems)               # StateStyle swap (stage widgetStyle)
func buttonHoverScaleUpdate(world, uiSystems, hovered, deltaTime) ret Bool   # stage hoverScale

# lib/ui/SceneBundles.rae + BundleApply.rae — named component sets (ui-scene-format.md §9)
type BundleSet; type BundleRefs { names, inherited, overridden }   # BundleRefs: loader-written, never authored
func parseBundlesInto(out: mod BundleSet, scene: view Scene)
func sceneImportedBundles(entry: view Scene, assets: view SceneAssets, registry: view SceneRegistry) ret BundleSet
#   -> world.bundles, seeded by the host before a mount, like the theme
func applyBundle(world: mod UiWorld, entityId: view EntityId, name: view String)   # on a live entityId
```

The apps' hand-written aggregates: `examples/106_mobile_ui/MusicSystems.rae`
(`applyMusicComponents`, `sweepMusicEntities`, `musicFrameEnd`) and
`examples/121_ui_editor/EditorSystems.rae` (`applyEditorComponents`,
`sweepEditorEntities`) — one line per system that owns tables.

## See also

- `ecs-general-architecture.md` — why ECS is Rae's default architecture.
- `compile-time-reflection.md` — the `fields()` / `fieldName()` language feature.
- `ecs-resources.md`, `ecs-systems-and-data-observation.md` — resources and change observation.
- `ecs-language-wishlist.md` — the language features that would make ECS in Rae cleaner still.
