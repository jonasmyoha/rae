// Shared by the mesh pass (gbuffer_static_surface.wgsl) and the impostor bake (impostor_bake.wgsl)
// The normal `n` bent by `bend` along a picture's u and v at `uv` (a normal
// map's red and green, -1..1): the frame of the surface's directions along u
// and v from the screen's derivatives of the coordinates and of the position
// (no mesh tangents), scaled alike so the picture's own proportions stay
fn surfaceBendAlong(n: vec3<f32>, uv: vec2<f32>, wpos: vec3<f32>, bend: vec2<f32>) -> vec3<f32> {
  let gx = dpdx(uv);
  let gy = dpdy(uv);
  let px = dpdx(wpos);
  let py = dpdy(wpos);
  // (the cotangent frame as in GLSL, turned round: WGSL's dpdy runs down the screen,
  // which turns it; before 0.4.320 a picture's normals were bent the wrong way)
  let pyPerp = cross(n, py);
  let pxPerp = cross(px, n);
  let alongU = pyPerp * gx.x + pxPerp * gy.x;
  let alongV = pyPerp * gx.y + pxPerp * gy.y;
  let size = max(dot(alongU, alongU), dot(alongV, alongV));
  if (size <= 1e-20) {
    return n;
  }
  let scale = inverseSqrt(size);
  let up = sqrt(max(1.0 - dot(bend, bend), 0.0));
  return normalize(alongU * scale * bend.x + alongV * scale * bend.y + n * up);
}
