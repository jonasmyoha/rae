// A round leaf card (a crown card, standing for a cluster of leaf masses): its normal bent over a
// ball, the card's own at its middle and turned out toward its edge, so its leaves are lit and
// shadowed in a round gradation as the full cards' masses are (each card of those takes its mass's
// ellipsoid normal). Shared by the mesh pass (gbuffer_static_surface.wgsl) and the impostor bake
// (impostor_bake.wgsl), so a far tree is shaded as the near one.

// How far the normal turns toward the edge (1: a whole ball, the edge lit as a ball's rim)
const leafCardRoundness: f32 = 0.85;

// Where a card's corner is on its ball: `corner` from the card's center, in the card's own plane
// (x, z), the card facing the eye along `right` and `up`
fn leafRoundBend(corner: vec3<f32>, right: vec3<f32>, up: vec3<f32>) -> vec3<f32> {
  let side = max(max(abs(corner.x), abs(corner.z)), 1e-6);
  return right * (corner.x / side) + up * (corner.z / side);
}

// The card's normal `n` bent by `bend` (0: not a round card)
fn leafRoundNormal(n: vec3<f32>, bend: vec3<f32>) -> vec3<f32> {
  if (dot(bend, bend) <= 0.0) {
    return n;
  }
  let out = bend * leafCardRoundness;
  let facing = sqrt(max(1.0 - min(dot(out, out), 1.0), 0.0));
  return normalize(n * facing + out);
}
