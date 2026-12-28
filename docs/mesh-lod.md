# Levels of detail for any model

`tools/meshLod` reads a `.glb` model and writes smaller versions of it, for a game to draw when the
model is farther away. It is Rae from end to end: no Blender and no paid tool.

```
./rae run --release tools/meshLod/Main.rae -- [--goals 40%,10%] [--out folder] model.glb ...
```

A goal is a number of triangles (`8000`) or a share of the model's (`40%`). `crate.glb` gives
`crate_lod1.glb`, `crate_lod2.glb` and so on, one per goal, beside the model or in `folder`. Pictures
in files of their own keep their relative paths, so a level in another folder needs them there too.

## What a level keeps

Everything but the triangles that are gone: nodes and their names, materials, pictures, skins,
animations and morph targets. A vertex only ever moves onto another vertex, so its colors, texture
coordinates and bone weights are bytes of the original. A mesh too small to see is left out, and its
node stays, so code that finds nodes by name still finds them.

## Part by part

A model is seldom one surface: a bicycle is a frame, tires, 72 spokes, a chain and hundreds of bolts.
Each connected part is judged on its own (`lib/mesh/MeshLod`):

- **Too small to see**: left out. The limit is a share of the model's size and follows from the goal:
  0.6% at 8000 triangles, 1.7% at 2500, 5% from 800 down.
- **Many small parts that cover a lot** (gravel, chain links), and **leaves** (small parts whose
  material has the alpha mode `MASK`): a share of them stays, and grows to cover what all did.
- **Long, straight and thin** (a spoke, a cable, a leg): a rod of three sides or a flat bar.
- **Anything else**: reduced by `lib/mesh/MeshSimplify`, with one queue for all parts, so triangles
  are taken where it shows least. A tube is not pressed flat, a frame does not web over, a closed
  part stays closed, and borders between materials and texture islands hold.

## A goal is not a promise

A level stops above its goal when the next step would move the surface by more than 1% of the
model's size (less at larger goals). Boxy low-poly models get there soon: a house of 500 triangles
that are nearly all corners may keep two thirds of them at a goal of 10%. For such a model, draw
fewer of them or use a picture (a billboard) far away. The tool prints the goal and the result.

Look at the farthest level at the size it will have on screen, not up close: wheels get corners.

## In code

```rae
open mesh/GltfLod

let gltfLod: GltfLod = openGltfLod(path: "crate.glb")
let level: GltfLodFile = gltfLodFile(gltfLod: gltfLod, triangleGoal: 500)
```

`mesh/MeshLod` does the same for a mesh made in code (`meshLodLevel`, or `createLodBuilder` once and
`builtLevel` per level). It is work for a build step, not for a frame: a model of 480,000 triangles
takes about 11 seconds for three levels on an M-series Mac, one of 8,000 a fraction of a second.

`app3d/PartModel` takes the levels as they are, one file each, since the node names are the same.

## Not read

Draco, meshopt and quantized files, GPU instancing, sparse accessors, and a `.gltf` with its data in
other files. Each is refused with a message that says why.

## Tests

Cases 1816 (the shapes: goals, closed surfaces, borders, spokes, tubes, leaves) and 1817 (a file
written, reduced and read back, and a character with its bones). All meshes are made in the tests.
