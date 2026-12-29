// Rain's rings on water (lib/app3d/Precipitation's rain): where a drop falls on a puddle, a wet
// deck or the sea, a ring runs out from it and fades. What the ground (terrain_splat.wgsl,
// terrain_kinds.wgsl), the up-facing meshes (gbuffer_static.wgsl, by Gbuffer setGbufferRain) and
// the water (water/waterSurface.wgsl, by WaterSystem setWaterRain) tilt their normals by.
// Composed before the shader that uses it.

// The drops fall on a grid of cells this wide (m), one drop in each at a time at a place of
// its own, again every rainRipplePeriod seconds; its ring runs out this far (m) in that time
const rainRippleCell: f32 = 0.55;
const rainRipplePeriod: f32 = 0.85;
const rainRippleReach: f32 = 0.42;

fn rainRippleHash(cell: vec2<i32>, salt: u32) -> f32 {
  var h = u32(cell.x) * 1664525u + u32(cell.y) * 1013904223u + salt * 2654435761u;
  h = h ^ (h >> 16u);
  h = h * 2246822519u;
  h = h ^ (h >> 13u);
  h = h * 3266489917u;
  h = h ^ (h >> 16u);
  return f32(h & 0xffffu) / 65535.0;
}

// The tilt of the water's normal (x, y in the world) at `p` (m) by the rings at `time` (s): the
// rain's `strength` (0 none .. 1 heavy) is how many cells have a drop and how strong their rings
// are. Fades out where a pixel covers more than a ring's crest, so the far ground does not
// shimmer. Call it in uniform control flow (it takes the pixel's footprint).
fn rainRipples(p: vec2<f32>, time: f32, strength: f32) -> vec2<f32> {
  let footprint = length(fwidth(p));
  if (strength <= 0.0) { return vec2<f32>(0.0); }
  let near = 1.0 - smoothstep(0.012, 0.05, footprint);
  if (near <= 0.0) { return vec2<f32>(0.0); }
  let scaled = p / rainRippleCell;
  let home = vec2<i32>(floor(scaled));
  var tilt = vec2<f32>(0.0);
  for (var dy = -1; dy <= 1; dy = dy + 1) {
    for (var dx = -1; dx <= 1; dx = dx + 1) {
      let cell = home + vec2<i32>(dx, dy);
      // a drop in this cell's turn only as often as the rain is heavy
      let phase = rainRippleHash(cell, 3u);
      let cycle = time / rainRipplePeriod + phase;
      let turn = vec2<i32>(i32(floor(cycle)), 0);
      if (rainRippleHash(cell + turn * 7919, 5u) > 0.25 + 0.75 * strength) { continue; }
      let place = vec2<f32>(rainRippleHash(cell + turn * 104729, 7u), rainRippleHash(cell + turn * 15485863, 11u));
      let center = (vec2<f32>(cell) + 0.15 + 0.7 * place) * rainRippleCell;
      let age = fract(cycle);
      let away = p - center;
      let gap = length(away);
      let radius = age * rainRippleReach;
      let off = gap - radius;
      // a crest and a trough about 4 cm wide, round the ring, fading as it spreads
      let band = 1.0 - smoothstep(0.0, 0.05, abs(off));
      let fade = (1.0 - age) * (1.0 - age);
      let wave = sin(off * 120.0) * band * fade;
      tilt = tilt + away / max(gap, 0.001) * wave;
    }
  }
  return tilt * (0.6 * near * (0.5 + 0.5 * strength));
}
