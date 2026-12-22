// A material's image code taken apart (Scene3d surfaceImageCode): the code is
// -(layer + 1 + 1000 when it paints grass + 2000 x its tile + 50000 x (its surface
// detail + 1), none: 0). A detail is a tiling picture over the layer's
// (RendererImages rendererAddSurfaceDetail; -1 none). A tile is a part of
// the layer a small picture has (SurfaceImages rendererQueueSurfaceImageTile):
// 0 the whole layer, 1 to 4 a quarter (2 x 2, row by row from the top left),
// 5 to 20 a sixteenth (4 x 4). The mesh's 0..1 coordinates are mapped into
// that part (clamped to it: a tiled picture does not repeat) and the
// coordinates' gradients scaled with them.
struct SurfaceImageRef {
  layer: i32,
  paintsGrass: bool,
  uv: vec2<f32>,
  // the coordinates' scale, for their gradients
  scale: f32,
  // the surface detail's index, -1 none
  detail: i32,
}

fn surfaceImageRef(codeF: f32, uv: vec2<f32>) -> SurfaceImageRef {
  let whole = -codeF - 1.0;
  let detailStep = floor((whole + 0.5) / 50000.0);
  let code = whole - detailStep * 50000.0;
  let tile = floor((code + 0.5) / 2000.0);
  let rest = code - tile * 2000.0;
  var r: SurfaceImageRef;
  r.detail = i32(round(detailStep)) - 1;
  r.paintsGrass = rest > 999.5;
  r.layer = i32(round(select(rest, rest - 1000.0, r.paintsGrass)));
  r.uv = uv;
  r.scale = 1.0;
  if (tile > 0.5) {
    let grid = select(4.0, 2.0, tile < 4.5);
    let slot = select(tile - 5.0, tile - 1.0, tile < 4.5);
    let cell = vec2<f32>(slot - floor(slot / grid) * grid, floor(slot / grid));
    r.uv = (cell + clamp(uv, vec2<f32>(0.0), vec2<f32>(1.0))) / grid;
    r.scale = 1.0 / grid;
  }
  return r;
}
