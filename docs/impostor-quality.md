# Impostor quality

An impostor (lib/ImpostorAtlas) is a prop's pictures from many directions, drawn on one quad in
place of its mesh. This is what makes one look like its mesh, how it is measured, and when to
switch to it.

## When to switch

By size on the screen, not by meters. One view of the atlas has `cellSize` texels across; the
impostor stands for its mesh once the prop is no more pixels tall than that: 128 pixels for the
default 128 texel views, 256 for 256 texel views (four times the memory: 43 MB a kind against 11,
at 8 x 8 views). `app3d/PropSize setPropKindSizes` ends a kind's levels at sizes in pixels; call it
again when the picture's height or the view's angle changes. It takes the kind's height at scale 1:
a prop scaled up switches at a size larger by its scale.

In a 1440 pixel high picture of 50 degrees, 128 pixels is a 1 m prop at 12 m and a 10 m tree at
121 m.

A prop with a good LOD2 needs no impostor: a stool's 400 triangles were nearer its LOD0 at every
size, and a bicycle's 800 took less GPU time than its impostor and kept its thin parts. Impostors are
for trees.

## Causes of a bad impostor, as they were found

1. The tree was baked with another leaf picture than its crown cards have: blurred and filled.
   Color was 24 of 255 off its mesh; 15 with its own.
2. Its round crown cards are shaded as balls on the mesh and were baked flat. 10 with the same
   shading (lib/leaf_round.wgsl, one source for both).
3. A model with only large (2048) pictures baked nothing.
4. The shadow's caster was at the back of the prop's sphere, so the ground at its foot was lit.
5. Empty texels were black and faced up, which showed at a filtered edge. The levels now take the
   color and normal of what is beside them.

6. A material's normal picture, roughness and metalness were left out (`impostorSubjectOf`).

All are fixed. What is left is the nature of a flat picture: near the eye it bends a prop and loses
its thin parts. Following each pixel's ray to the baked surface was tried and taken out: right in
perspective, but 5.6 ms for 400 trees where their LOD0 took 1.2.

## Measured (tools/impostorTest)

Against LOD0, mean of six directions at 128 pixels: the share of the outline that differs, and the
color's difference (of 255).

| | tree | bicycle | stool |
| --- | --- | --- | --- |
| LOD1 | 14.6 %, 16 (25 leaf cards for 100) | 17.5 %, 10 (2,500 triangles) | 0.2 %, 1 (1,499 triangles) |
| LOD2 | none | 29 %, 16 (800 triangles) | 0.7 %, 3 (400 triangles) |
| impostor before | 17.5 %, 23 | 49 %, 27 | 24 %, 11 |
| impostor now | 5.3 %, 10 | 41 %, 17 | 18 %, 11 |

The GPU's milliseconds for 400 copies, on an Apple Silicon Mac, over several runs and sizes on the
screen (`--side 20`). Phones are not measured.

| | LOD0 | LOD1 | LOD2 | impostor now |
| --- | --- | --- | --- | --- |
| trees | 1.2 to 1.3 | 0.6 | none | 0.4 to 1.2 |
| bicycles | 1.1 to 3.1 | not measured | 0.2 | 1.2 to 1.7 |

A tree's LOD1 has 3 % fewer triangles and takes half the time: what it saves is leaf cards drawn
over each other, not triangles.
