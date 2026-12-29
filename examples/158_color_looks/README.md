# Color looks

The forest walker seen through a **look**: a color lookup table (a `.cube` file) the renderer maps
every displayed color through, after the tone curve and before the UI (docs/color-lut.md).

```sh
./rae run examples/158_color_looks/Main.rae
```

- **G** opens the grading panel: four trackballs (Lift, Gamma, Gain, Offset; drag a ball's point
  or its master bar, Shift for finer, double-click to reset) and scrub fields (Contrast,
  Saturation, Temperature, Tint). The scene is graded live (lib/ColorGrading, ui/ColorControls),
  the grade baked into a table in place of the look while the panel is open.
  `RAE_GRADE_DEMO=1` opens it with a grade set.
- **L** turns the look on and off.
- **J** and **K** step to the previous and the next look in the folder.
- `RAE_LUT=<file.cube>` shows that table; `RAE_LUT=<folder>` steps through the folder's `.cube`
  files. Export looks from any photo or video tool into a folder to compare them on the same scene.
- `RAE_LUT_STRENGTH=0.5` mixes a look in at half strength (1 by default).

## Looks made from settings

The two looks in `looks/` are not painted: each is made from its `.look` text by
`tools/colorLook` (lib/ColorLook), so a look is kept in git as a few lines and changed by editing
one. A `.look` sets:

- `grey <in> <r> <g> <b>`: what a grey (0 to 255) becomes. A few steps from black to white set the
  tint and contrast of shadows, midtones and highlights.
- `gain <r> <g> <b>`: how far each channel of a color stays from its grey.
- `protect <0..1>`: how much of a vivid color is kept, so lamps, paint and signs keep their color
  under a strong tint.
- `yellow <amount>`: yellows moved toward orange.
- `size <n>`: the table's grid (33 by default).

After changing one, bake it again:

```sh
./rae run tools/colorLook/Main.rae -- examples/158_color_looks/looks/teal.look examples/158_color_looks/looks/teal.cube
```

## Before and after

No look (`RAE_LUT_STRENGTH=0`):

![No look](references/none.png)

**Teal** (`looks/teal.look`), a sci-fi daylight: shadows and midtones deep teal, highlights almost
white, vivid colors kept, yellows toward orange:

![Teal](references/teal.png)

**Warm dusk** (`looks/warmDusk.look`): violet shadows, amber highlights, softer colors:

![Warm dusk](references/warmDusk.png)
