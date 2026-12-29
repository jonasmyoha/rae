# Color lookup tables (looks)

A look is made the standard way: grade a screenshot in any photo or video tool, export a 3D
`.cube` file, and give it to the renderer. The composite pass maps every displayed color through it,
after the tone curve and the `ColorGrade` settings and before the UI, so the UI keeps its own colors.

## Using one

```rae
renderer.grade.lutPath = "assets/looks/look.cube"
renderer.grade.lutStrength = 1.0   # 0 none .. 1 all of it, mixed in linear light
```

`ColorGrade` (lib/GbufferPasses.rae) holds both; a `SceneLook` (lib/app3d/SceneLook.rae) carries
them in its `grade`. With no path, or strength 0, the image is exactly as without the stage.

To try a look in any app without code:

```sh
RAE_LUT=/path/to/look.cube RAE_LUT_STRENGTH=0.5 ./rae run Main.rae
```

`RAE_LUT` replaces the app's own table and strength (1 by default) for that run. The log says which
table is used: `[grade] color lookup table look.cube (its title, 33 per side)`.

## The file

`lib/ColorLut.rae` reads the common `.cube` text: `TITLE "..."`, `LUT_3D_SIZE n` (2 to 65),
`DOMAIN_MIN r g b` and `DOMAIN_MAX r g b` (or `LUT_3D_INPUT_RANGE low high`), then n³ lines of
three numbers, red changing fastest, then green, then blue. `#` starts a comment, also after the
numbers. The colors are display colors: sRGB in and sRGB out, as a graded screenshot is. A file
that cannot be read is logged once, with its line and what is wrong, and the image stays as without
it; it is not read again until the path changes.

## How it is drawn

The table goes to the GPU as one RGBA8 strip, size × size wide and size high: blue slice `b` from
x = b·size, red along x inside it, green down y. The shader reads one bilinear sample in each of the
two blue slices round the color and mixes them: the same trilinear lookup as a 3D texture, in a 2D
texture every target has (Compiled and WASM). The composite writes gamma-2.2 colors, so the shader
turns the color into exact sRGB for the lookup, turns the table's answer back into linear light,
mixes there by the strength, and encodes again. `colorLutApply` does the same lookup on the CPU,
for tests and tools. Case 1774 checks the reader and the lookup.

## Making a look from settings

A look can also be made from a few numbers instead of in a photo tool: a `.look` text (a grey
ramp, a gain per channel, protection of vivid colors, a yellow shift) baked into a `.cube` by
`tools/colorLook` (lib/ColorLook). Both stay in git, and the look is changed by editing a line.
Example 158 shows two such looks, its README the settings. Case 1775 checks the tool.

## Other table files, and baking (lib/ColorLutFiles)

- **A 1D table** (`LUT_1D_SIZE`, 2 to 65536 points, its range from `DOMAIN_MIN` / `DOMAIN_MAX`
  or `LUT_1D_INPUT_RANGE`) is read as each channel's curve. A file with both sizes is a 1D
  shaper before the 3D table: the shaper's lines first. `colorLutAs3d` folds either into one
  3D table, which is what the renderer uploads.
- **A .3dl** (Autodesk's and Nuke's integer form) is read by `parseColorLut3dl`. Its input line
  gives the grid's places, evenly spaced from 0. Its output range is the `Mesh` line's bits, or
  the smallest of 10, 12, 14 and 16 bits holding every number. Blue changes fastest in the
  file, so it is reordered to red fastest. `colorLut3dlText` writes one, and
  `readColorLutFile` reads a file by its extension; the renderer uses it.
- **Tetrahedral lookup** (`colorLutApplyTetrahedral`, as grading tools sample) sits beside the
  trilinear one, which is the GPU's. On a linear table the two agree.
- **Baking a grade:** Rae has no function values, so `colorLutGridPoints(size)` gives the grid's
  colors. The caller runs its grade on each, and `colorLutFromColors` makes the table, written
  by `colorLutText` or `colorLut3dlText`.

Case 1828 checks all of it on small tables made by its `luts/makeLuts.py` from plain math. No
table there is copied from a product.

## Grading: the primaries and the curves (lib/ColorGrading)

`lib/ColorGrading` grades display colors the way a colorist's tools do. The same numbers give the
same result in any program (a video editor, a game's look, a tool baking a table).
- **The primaries** (`ColorPrimaries`, `colorPrimariesApply`):
  - per channel: lift, gamma, gain and offset;
  - over the whole color: contrast about a pivot, saturation, temperature and tint, shadows and
    highlights, color boost, hue, and luminance mix.
- **The curves** (`ColorCurves`, `colorCurvesApply`):
  - luma, red, green and blue, as monotone cubics;
  - hue vs hue, hue vs saturation, hue vs luminance and luma vs saturation, the hue ones as
    periodic monotone cubics (they never overshoot their points);
  - saturation vs saturation, a factor by the color's own saturation (a grey has none, so it
    stays grey), joined to luma vs saturation's factor.
  - `colorCurvesTables` gives the tables a shader samples them from, and
    `colorCurvesSaturationTable` saturation vs saturation's (apart, so the first's layout stays).
- **The GPU:** `lib/color_grading.wgsl` holds the same formulas. A shader lists it before its own
  file and calls them with its numbers, sampling the curves' tables where it binds them.

Each control is skipped at its neutral value, so a grade of only the first ones gives exactly the
numbers it gave before the others existed. The file's header says every formula. A baked look
goes through lib/ColorLutFiles' grid points. Case 1829 checks the CPU reference on known colors,
and the WGSL against it on the GPU.

## Grading controls (ui/ColorControls, ui/ColorCurveEditor)

The controls a colorist grades with are parts an app paints and feeds. Each is three things: a
plain state, a function that takes this frame's pointer and gives an event back, and a function
that draws it on a Gpu2d canvas in a box (a CustomPaint node's).
- **The trackball:** a disc colored by the hue each place pushes toward, the point and its line,
  the master's bar, and its numbers. `colorTrackballOffsets` turns its point into channel offsets.
- **The scrub field:** a labelled value dragged sideways.
- **The curve editor:** the nine curves of `ColorCurves`.
  - A click adds a point and drags it; a double-click removes one. An empty value curve gets
    its two ends with its first point, so it stays the line it stood for.
  - Red, green and blue can be linked.
  - A hue curve has a strip of hues under it.
  - `colorCurvePick` sets a point from a picked color. On a hue curve it sets three: at its hue
    and a twelfth of the turn either side, so dragging the middle one moves only those hues.

The events are `changing` (each frame of a drag), `changed` (let go: one undo step), `reset`
(a double-click) and `typing` (a click on a number that did not drag). The app turns them into
its own commands; the parts know nothing of it.

Drags are relative and slow. The pointer's motion (`dx`, `dy`) moves the value, not its place,
so an app may hide and hold the pointer while dragging. A ball goes from its middle to its edge
in 600 points, five times finer with Shift. The wheel moves a ball's master. The arrows nudge the
ball in focus. `colorControlsDark` and `colorControlsLight` give their colors.

Example 158's G key shows them grading the 3D scene live: the grade is baked into a table on
each change. Case 1830 checks the parts with scripted drags.

The pointer, typed numbers, the theme and touch:
- **The held pointer:** `Gpu2dGestures.setPointerHeld(on:)` turns on SDL's relative mouse mode,
  which hides the pointer and keeps it in place. `pointerMotionX` and `pointerMotionY` give its
  motion while it is held. Let go, the pointer is put back where it was taken. It is a no-op
  where there is no pointer: the stubs and a hosted module.
- **Building the pointer:** `colorControlPointerFrom` makes the parts' pointer from the raw one:
  - the held motion while held, the place's change otherwise, so a finger's drag is the same
    relative drag;
  - a second click is a double-click, and so is a finger held still for half a second (a
    long press);
  - the parts reset on it during their drag too.
- **When to hold:** `colorControlWantsHold` says when to hold the pointer: while a mouse drags
  a part.
- **Typed numbers:** on a typing event, `colorNumberOpen` opens an entry over the number.
  - `colorNumberKeys` takes the typed text, Backspace, Return and Escape. Return gives the value
    as changed; Escape leaves the value as it was.
  - `drawColorNumberEntry` draws it.
  - It is the parts' own entry, not a lib/ui text field: the parts are not scene nodes.
- **The theme:** `colorControlsFromTheme(theme, scale)` takes a UI theme's slots and scales the
  sizes with the UI.

Example 158's panel uses all of it, along the window's lower edge. Case 1830 checks the held
pointer's motion, a finger's drag, the long press, typed numbers and the theme's style.

