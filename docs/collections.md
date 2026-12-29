# Collections (`lib/collections/`)

Rae draws a deliberate line between the **core** package and the **collections**
package.

- **core** is what the *language itself* understands. `List(T)` lives here
  (`lib/core/List.rae`) because the compiler knows it by name: collection loops
  require a `List(T)`, `ComponentTable` and the ECS queries are built on it, and
  it is the type an array literal produces. It is auto-loaded and auto-opened —
  always available, bare, no import.
- **collections** is a library of data structures written in ordinary Rae over
  the core primitives (`List`, `Buffer`). Nothing in the compiler knows their
  names. They are things you *ask for*.

That difference is the whole rule of thumb:

> core = the types the compiler itself understands; collections = pure-Rae
> libraries built over `List` / `Buffer`.

## What is in `collections/`

| Module | Type | Notes |
|---|---|---|
| `collections/StringMap` | `StringMap(V)` | open-addressing, `String` keys |
| `collections/IntMap`    | `IntMap(V)`    | open-addressing, `Int` keys |
| `collections/MergeSort` | (functions) | a stable O(n log n) sort of an order of indexes by keys: structs, text, several keys (see Sorting below) |
| `collections/SpscRing`  | `SpscRing(T)`  | fixed-size, lock-free, one producer thread to one consumer thread; `T` owns no heap (docs/realtime-language-design.md §4.1) |

More will land here as they are written — `Set`, `Queue`, `RingBuffer`,
`SparseSet` and friends — without any compiler change, because a collection is
just Rae code over `Buffer`.

## Using a collection

A collection is **not** in the prelude, so you name it explicitly. Use `open` to
call its constructors and helpers bare (the maps are written for bare/UFCS use):

```rae
open collections/StringMap
open collections/IntMap

func main() {
  var scores: StringMap(Int) = createStringMap(Int, cap: 16)
  scores.set(k: "alice", value: 10)
  if let v: Int = scores.get(k: "alice") { log("alice={v}") }
}
```

`import collections/StringMap` also works if you prefer the qualified form
(`StringMap.createStringMap(...)`); `open` implies `import`.

`{ }` is the empty map (`var names: StringMap(Int) = {}`), and `create(cap: n)` one with room for
`n`. A `{ }` literal with elements is only ever a List.

## A list of optionals

Rae has no optional of an optional, so in a `List(opt T)` a row that is `none` reads as a row that is not
there: `viewAt`, `modAt` and `copyAt` answer `none` for both, and `length` (with the index) says which it is.
`pop` of an empty list and of a `none` row both answer `none`. A loop has every row:

```rae
var notes: List(opt Note) = { noteOf(text: "a"), none }
loop let note: opt view Note in notes {
  if let there: view Note = note {
    log(there.text)
  }
}
```

`opt mod Note` writes into the rows that hold something, `opt Note` copies each. A row becomes `none`, or holds
something again, by `set`. `contains` and `indexOf` compare as `is` does: two optionals are equal when both are
`none`, or both are there and equal, and a plain value is there. `sort` orders, and `none` has no order: it is an
error on such a list. In JSON a `none` row is `null`. (Fixtures 1635, 1637, 1638, 1639, 1645.)

`StringMap(opt V)` and `IntMap(opt V)` follow the same rule: a value that is `none` reads as a key that is not there
(`get`, `viewGet`, `modGet` answer `none`), and `has`, `keys` and `length` say the key is there. `values` has every
value. `get` and `values` copy, so they are an error for a map that holds tasks. (Fixtures 1651 to 1653.)

The text of a map (`log(map)`, `"{map}"`) is its pairs ordered by key, `{ "a": 1, "b": 2 }`, an empty one `{ }`.
`keys` and `values` are in the order inside the map, which no program should rely on. `a is b` of two maps: the same
keys with equal values, whatever order they were set in. (Fixture 1654.)

## Why maps are not in core

They pass none of the "core" tests: the compiler has no built-in knowledge of
`StringMap`/`IntMap` (the C backend only references the type *name* for the
generated drop/`Any` glue, which is true of any user struct), only a handful of
files use them, and they are the first of a family of containers that will grow.
Keeping them in the prelude would auto-load a map into every compile unit that
never asked for one. `List` earns its prelude seat; a hash map does not.

## Sorting

Rae has no function values, so there is no `sort(by: comparator)`. There are two ways instead:

**A list of numbers: `list.sort()` / `list.sortDesc()`** (the prelude, `lib/core/List.rae`), in place:

```rae
var distances: List(Float) = ...
distances.sort()          # smallest first
scores.sortDesc()         # largest first
```

It is an introsort, the algorithm of C++'s `std::sort`: a quicksort with a median-of-three pivot,
insertion sort for ranges of 16 or fewer, and heap sort when the quicksort goes too deep, so every
input is O(n log n), in place, with no allocation. It works for any type `<` orders: Int, Float and
the other number types, Char, and String (byte order, the order `String.compare` gives: upper case
before lower case, a String before a longer one it starts; since 0.4.373). A struct has no `<`, so
`sort()` on a struct list is refused at the call. It is not stable, which does not matter for
plain numbers. Measured
(release build, Apple M-series): 20,000 random Floats in 2 ms, 2,000,000 in 156 ms; sorted or
reversed input about ten times faster. (Until 0.4.235 it was an insertion sort: 169 ms for 20,000,
and four times as long for each doubling.)

**Anything else (structs, several keys, text in a stable order): `collections/MergeSort`.** It sorts an ORDER, a list
of indexes, by a list of keys you build from the things, then puts the things in that order. It is
a stable merge sort, O(n log n), so equal keys keep their order and you can sort by several keys
one after another, the least important first:

```rae
open collections/MergeSort

# one key
var distances: List(Float) = {}
loop let pickup: view Pickup in pickups {
  distances.add(value: pickup.distance)
}
applyOrder(items: pickups, order: sortedOrder(keys: distances, descending: false))

# several keys: by size, the same size by name
var order: List(Int) = indexOrder(count: files.length)
sortOrderByText(order: order, keys: names, descending: false)
sortOrder(order: order, keys: sizes, descending: true)
applyOrder(items: files, order: order)
```

`sortedOrder(keys:, descending:)` and `sortedOrderByText(keys:, descending:)` return the order in one
call; `sortOrder` / `sortOrderByText` sort an order you already have (the several-keys case).
`applyOrder` moves the items in place with no copies, in O(n) (it walks each cycle of the order
once). An order is also useful on its own: `order.copyAtDefault(index: 0)` is the index of the
smallest, and the things themselves need not move at all. Case 1746 checks all of these.

## Searching: `indexOf` answers `opt Int`

`list.indexOf(value:)` is the index of the first element equal to `value`, or
`none` when the list does not hold it — the same honest reply as a read that
misses, never a `-1` to remember to check (String's `indexOf` / `lastIndexOf`
answer the same way, docs/strings.md):

```rae
if let index: Int = names.indexOf(value: "Outro") {
  log("Outro is at {index}")
}
```

The rest of `lib/` follows the same rule (0.2.9): a lookup a caller must check
— `componentIndexOf`, `sceneNodeIndex`, `sceneRegistryIndex`, the theme
`theme*Index` lookups, `frameIndexByName`, `byteBufferIndexOf`,
`socketLocalPort`, a GPU table's free slot — answers `opt Int`. `-1` stays only
where it is not a missing answer: an ordering (`String.compare`), a status code,
a parser's private helper, or a ported algorithm's internal mark.

## Out-of-range access: reads miss, writes are ignored with a warning

`List` has two answers for an index that does not exist, and they are not the
same answer on purpose:

| call | index out of range |
|---|---|
| `copyAt(index:)`, `viewAt`, `modAt` | return `none` — a read may miss, and the caller says what happens with `if let` |
| `copyAtFallback(index:, fallback:)` | return the fallback |
| `copyAtDefault(index:)` | return the type's zero value (`T.default()`: 0, false, "", an empty List, a zero struct) |
| `viewAtFallback(index:, fallback:)` | lend the fallback (a place of the caller's) |
| `viewAtDefault(index:)` | lend the type's zero value, from storage the program keeps: nothing is allocated, and `list.viewAtDefault(index: i).width` reads one field with no copy |
| `set(index:, value:)`, `insert(index:, value:)`, `remove(index:)`, `swapRemove(index:)` | bounds-checked, **ignored** (the list is unchanged), and reported: `warning: List.set: index 10 is out of range for length 3` on stderr; the program continues |
| `prefetch(index:)` | does nothing (it is only a cache hint: in range it prefetches the element's cache lines for a read soon, so a loop over scattered elements can ask for the one a few iterations ahead; it changes no result) |

A read past the end is a question ("is there something at 10?") and the
optional is the honest reply. A write past the end has no slot to land in,
so it is ignored — but never quietly: `set` used to ignore the write with no
word at all, which stress case `stress/08_silentNoOpWrite` asserted as the
foot gun it was (a bug found by archaeology). Stopping the program instead
(an exception, a panic, a trap) was considered and rejected: a shipped game
or UI that dies on an ignored write is worse for its user than one that
carries on. So: check, ignore, warn — **the same in every build profile**.

The warning is `runtimeWarning(message:)` in `lib/core/Core.rae`; its
sibling `runtimeError(message:)` (one line, exit 70) is for a state the
program cannot continue from, and List does not use it. A write whose index
may be out of range checks `length` first, or `add`s.

**A hot loop that writes a known number of elements** grows the list once
with `addDefaults(count:)` (that many default values: 0, "", a zero-filled
struct; one capacity check, one `memset`) and then writes each element with
`set` at an index it keeps itself. An `add` per element is correct but
slow there: each one's length update must land before the next can be
checked, so the writes run one after another (base64 encoding of 1 MB:
2.4 ms with `add`, 0.9 ms this way).

**Checks in counted loops are paid once.** When a loop counts with
`i < n` / `i + k <= n` and steps its counters by constants, and indexes its
lists (and Strings, through `byteAt`) at `counter + constant`, the compiler
checks the loop's whole index range against the lengths before it starts and
runs a copy without per-element checks when it fits
(`compiler/src/c_loop_versioning.c`). Anything else, including a range that
does not fit, runs the checked loop, with the same answers.

The view reads are the copy reads' twins: `viewAt` / `copyAt`, `viewAtFallback` / `copyAtFallback`,
`viewAtDefault` / `copyAtDefault`. Read one field with a view read: a copy read copies the whole
element first, with every String and List in it.

**`Array(T, cap: N)` has the same API and the same answers** — `copyAt` /
`viewAt` / `modAt` return `none`, `copyAtFallback` / `viewAtFallback` give the fallback,
`copyAtDefault` / `viewAtDefault` the type's zero value (since 0.4.346),
`set` past the cap is ignored with `warning: Array.set: index 20 is out of
range for length 16`, `length()` is the cap, and a collection loop iterates
it in place. There is no `[]` on either collection (docs/array-vs-list-
indexing.md). Array's wrappers are synthesized by the compiler per cap
(`compiler/src/array_methods.c`) rather than written in `lib/core`, because
no Rae signature can range over the cap; they are the same code as List's.
