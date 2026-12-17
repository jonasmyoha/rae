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
