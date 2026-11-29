# Why Rae has no default parameter values: a report

Asked 2026-11-29. Status: approved the same day and built in 0.4.189, with these rules; the language
doc is `docs/default-parameters.md`.

## What happened in the game

During its task #67182589 (letting go of the match's textures), game proto4's agent wanted the
loader to take an optional flag:

```rae
func loadTexturesWithPrefix(
  canvas: mod Gpu2dCanvas
  prefix: view String
  cardFacesOnly: view Bool = false
) ret Int {
```

The parser refused it: `expected parameter name` at the `=`. The agent then wrote "Rae has no
default parameter values, so I'll use two named functions": `loadTexturesWithPrefix(canvas:,
prefix:)` and `loadCardFaceTextures(canvas:)`, both calling a third, `loadMappedTextures(canvas:,
prefix:, cardFacesOnly:)` (its session, and src/ui/GameUi.rae). It worked, but it took three
functions and two names to say "the flag is usually false".

## Why Rae has none

No document, commit or queue task ever decided against default parameters. The docs, the release
notes and the history have no word on them. They were simply never added. What the language does
have:

- **Struct fields have defaults** (`type EditStep { label: String, changes: List(EditChange) = {} }`),
  and a struct literal leaves them out. So the idea of a default is not foreign to Rae.
- **Calls name their arguments, in order.** After the first argument every one is named, and the
  names must match the parameters in their order: `area(h: 2, w: 3)` is an error, "arguments are
  positional and their names must match the parameters". The C backend matches arguments by
  position.
- **Overloads by the number of parameters work.** `func load(prefix:)` next to
  `func load(prefix:, facesOnly:)` resolves by arity (tested: `load(prefix: "match.")` and
  `load(prefix: "match.", facesOnly: true)` both pick the right one). So the game could have kept
  one name.
- **The goals** (docs/GOALS.md, AGENTS.md) favor explicit, readable calls. An argument a call does
  not show can be read as hiding information, and that may be why nobody pushed for defaults. But
  nobody wrote that down as a reason either.

## What their absence costs

In `lib/` alone, **223 functions** are forwarders: their whole body calls another function with a
literal filled in for one of its parameters. That is a default parameter written by hand. A few of
them:

- `createDeferredRenderer` and `createDeferredRendererWithUi`, both calling `buildDeferredGraph`;
- `sunDirForHour`, calling `sunDirForHourAt`;
- `sunHeightForHour`, calling `sunHeightForHourAt`;
- `daylightFactorForHour`, calling `daylightFactorForHourAt`;
- `queueImage`, calling `queueImageEx`.

**None of the 223 is a same-name overload.** Each invents a second name (`...At`, `...Ex`,
`...With...`; there are 6 `...Ex`, 33 `...With...` and 49 `...Or...` functions in `lib/`). So every
optional parameter costs:

- a second (or third) function to read and keep in step;
- a second name to choose, and later to find;
- the reader's work of telling two names apart.

Game code does the same. It is also how an agent meets the language: it tries the default every
other language has, and the parse error teaches it to write wrappers.

## Opinion

Default parameter values would be a good fit for Rae, with tight rules. The arguments for them:

- **The forwarders are noise of the kind Rae tries to avoid.** One declaration with `= false` says
  in one place what three functions say in three. A reader sees the default where the parameter is
  declared, instead of guessing it from a wrapper's name.
- **Rae's named arguments make defaults safer than in most languages.** A call that gives a
  defaulted parameter names it (`facesOnly: true`), so no call silently shifts its arguments into
  the wrong slot. The classic problem, a positional default changing meaning after an edit, cannot
  happen.
- **Struct fields already have defaults**, with the same "left out means the default" reading.

The argument against is that a call no longer shows every value it passes. That is real, but small
when the rules below keep the default a constant written once, next to the parameter.

## The rules I would suggest

1. **Only a value parameter can have a default:** `copy`, `own`, or `view` of a value. A `mod`
   parameter cannot, because it needs a place.
2. **The default is a compile-time value,** under the same rules as a `const`: literals, consts,
   enum cases, arithmetic on them, and a struct literal of them (`= {}`, `= Rect {}`). No calls, no
   other parameters. That keeps it deterministic and visible, and the same at every call.
3. **A call may leave out any defaulted parameter,** since names identify the parameters. The
   arguments it gives stay in the parameters' order, as today. So `load(prefix: "x")` and
   `load(prefix: "x", facesOnly: true)` are the only two spellings.
4. **Overloads and defaults must not overlap.** If a call could match an overload of fewer
   parameters and a defaulted one, the declarations are an error ("`load(prefix:)` is both this
   overload and `load(prefix:, facesOnly:)` with its default").
5. **Sema fills the default in at the call site.** The call's argument list gets the default's
   expression, so the backend, generics, the instance check and the C are unchanged. A generic
   parameter's default may name `T` only as `T.default()`, or not at all at first.
6. **`rae format` keeps the default on the parameter's line;** docs and the editor show it at the
   declaration.

The changes: the parser (a `= <expr>` after a parameter's type), sema (checking the default as a
const, filling it in, the overload rule), the formatter, and cases for each rule. A later
cleanup could merge the 223 forwarders where they are only a default, one area at a time.

## Until then

Write a same-name overload with fewer parameters that calls the full one. It works today, and it
keeps one name:

```rae
func loadTextures(canvas: mod Gpu2dCanvas, prefix: view String, cardFacesOnly: view Bool) ret Int {
  ...
}

func loadTextures(canvas: mod Gpu2dCanvas, prefix: view String) ret Int {
  ret loadTextures(canvas: canvas, prefix: prefix, cardFacesOnly: false)
}
```

## Decision

Approved on 2026-11-29 and built in 0.4.189 (`docs/default-parameters.md`). A generic parameter's
default does not take `T.default()` yet.
