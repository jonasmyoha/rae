// compose-after: lib/gpu/computeBounds.wgsl
struct DrawU {
  model: mat4x4<f32>,
  prevModel: mat4x4<f32>,
  albedoMetallic: vec4<f32>,
  params: vec4<f32>,
  fade: vec4<f32>,     // the level cross-fade (GbufferRecord [40..43]); 0 when not fading
};
struct GrassU {
  a: vec4<f32>,
  b: vec4<f32>,
  c: vec4<f32>,
  d: vec4<f32>,
  e: vec4<f32>,
  f: vec4<f32>,
  g: vec4<f32>,
  h: vec4<f32>,
  i: vec4<f32>,
  // the ground palette's dry grass and how dry (app3d/GroundPalette)
  j: vec4<f32>,
  // the air's drift (xy) and the unscaled wind (zw): the gust field's
  k: vec4<f32>,
  // a ring's inner edge (x, m) and the band it fades in over (y, m); 0: none;
  // z the wind shimmer's strength (GrassViewSettings shimmer); w the painted
  // grass's warmth (GrassViewSettings paintWarmth)
  l: vec4<f32>,
  // the painted grass's root lift (x; GrassViewSettings paintRootLift) and how
  // far its blades lighten from root to tip (y; paintGradient); zw unused
  m: vec4<f32>,
  // what bends the blades near it (GrassCompute grassSetBenders): x, y, the
  // radius (m) and the strength (0 to 1); a radius of 0 is none
  bend: array<vec4<f32>, 8>,
};
struct Indirect {
  vertexCount: u32,
  instanceCount: atomic<u32>,
  firstVertex: u32,
  firstInstance: u32,
};
// Binding 0 is the bounds uniform of lib/gpu/computeBounds.wgsl (the blade
// count), which every composition lists before this file
// (lib/gpu/GpuCompute.rae, docs/shaders-and-the-compiler.md).
@group(0) @binding(1) var<uniform> G: GrassU;
@group(0) @binding(2) var<storage, read_write> outBuf: array<DrawU>;
@group(0) @binding(3) var<storage, read_write> indirect: Indirect;
// The tufts' share of the blades' places, and a card's width in blades (GrassShape.tufts)
const grassTuftKeep: f32 = 0.125;
const grassTuftAcross: f32 = 9.0;
// Was a private two-octave Perlin here, unrelated to the terrain the CPU builds.
// Now the shared field from world_biome.wgsl, which is prepended.

fn terrainHeight(x: f32, y: f32, groundZ: f32) -> f32 {
  return raeTerrainHeight(vec2<f32>(x, y), groundZ);
}

// Blades grow only where the ground LOOKS like grass. The classify weight alone
// is a near-step at the beach line, but the terrain shader re-splits the
// sand+grass weight over a wide elevation band (terrain_detail.wgsl, #83) so
// the beach dissolves into the meadow — and blades placed by the raw weight
// stood on ground painted as sand. This applies the same band (keep
// GRASS_SANDGRASS_BLUR equal to RAE_SANDGRASS_BLUR) and asks for a clear
// majority of grass, so no blade stands on the sand texture.
const GRASS_MIN_WEIGHT: f32 = 0.70;
const GRASS_SANDGRASS_BLUR: f32 = 0.10;
fn grassDrawnWeight(s: RaeBiome) -> f32 {
  let sandHi = RAE_BIOME_WATER_LEVEL + RAE_BIOME_BEACH_BAND;
  let sgMix = smoothstep(sandHi - GRASS_SANDGRASS_BLUR, sandHi + GRASS_SANDGRASS_BLUR, s.elevation);
  return (s.wSand + s.wGrass) * sgMix;
}
// The meadow's own green where a blade stands: the grass field of
// grass_field.wgsl round the frame's ground palette (G.e), mixed toward its
// dry grass by the soil's moisture (G.j). The blade's tip brightens toward
// it; on the plain ground it is the root too (grass_root_field.wgsl).
fn grassFieldGreen(position: vec2<f32>, biome: RaeBiome) -> vec3<f32> {
  var base = G.e.rgb;
  if (G.j.w > 0.0) {
    base = groundPaletteGrass(G.e.rgb, G.j.rgb, G.j.w, biome.moisture);
  }
  return grassGroundColor(base, position, G.h.x, G.h.y);
}
fn mTranslate(t: vec3<f32>) -> mat4x4<f32> {
  return mat4x4<f32>(vec4<f32>(1.0,0.0,0.0,0.0), vec4<f32>(0.0,1.0,0.0,0.0), vec4<f32>(0.0,0.0,1.0,0.0), vec4<f32>(t.x,t.y,t.z,1.0));
}
fn mScale3(s: vec3<f32>) -> mat4x4<f32> {
  return mat4x4<f32>(vec4<f32>(s.x,0.0,0.0,0.0), vec4<f32>(0.0,s.y,0.0,0.0), vec4<f32>(0.0,0.0,s.z,0.0), vec4<f32>(0.0,0.0,0.0,1.0));
}
fn mRotX(a: f32) -> mat4x4<f32> {
  let c = cos(a); let s = sin(a);
  return mat4x4<f32>(vec4<f32>(1.0,0.0,0.0,0.0), vec4<f32>(0.0,c,s,0.0), vec4<f32>(0.0,-s,c,0.0), vec4<f32>(0.0,0.0,0.0,1.0));
}
fn mRotY(a: f32) -> mat4x4<f32> {
  let c = cos(a); let s = sin(a);
  return mat4x4<f32>(vec4<f32>(c,0.0,-s,0.0), vec4<f32>(0.0,1.0,0.0,0.0), vec4<f32>(s,0.0,c,0.0), vec4<f32>(0.0,0.0,0.0,1.0));
}
fn mRotZ(a: f32) -> mat4x4<f32> {
  let c = cos(a); let s = sin(a);
  return mat4x4<f32>(vec4<f32>(c,s,0.0,0.0), vec4<f32>(-s,c,0.0,0.0), vec4<f32>(0.0,0.0,1.0,0.0), vec4<f32>(0.0,0.0,0.0,1.0));
}
fn swayModel(pos: vec3<f32>, yaw: f32, tiltX: f32, tiltY: f32, scale: vec3<f32>) -> mat4x4<f32> {
  return mTranslate(pos) * (mRotZ(yaw) * (mRotX(tiltX) * (mRotY(tiltY) * mScale3(scale))));
}
@compute @workgroup_size(computeWorkgroupSize)
fn main(@builtin(global_invocation_id) gid: vec3<u32>) {
  if (!computeElementInRange(gid)) { return; }
  let i = computeElementIndex(gid);
  let side = u32(sqrt(G.b.x));
  let gx = i % side;
  let gy = i / side;
  let extent = G.b.y;
  let spacing = extent / f32(side);
  // The grid's center: what the camera looks at (G.a.xy)
  let centerCellX = i32(floor(G.a.x / spacing));
  let centerCellY = i32(floor(G.a.y / spacing));
  let worldCellX = centerCellX + i32(gx) - i32(side) / 2;
  let worldCellY = centerCellY + i32(gy) - i32(side) / 2;
  let cellI = vec2<i32>(worldCellX, worldCellY);
  let hp = hash2u(cellI, 29u);
  let clusterStrength = clamp(G.e.w, 0.0, 1.0);
  let bladePosition = grassCandidatePosition(cellI, spacing, clusterStrength);
  let bx = bladePosition.x;
  let by = bladePosition.y;
  // one biome sample per blade: its grass weight here, its moisture for the
  // ground palette's dry grass below (only the surface's raeBiomeSample is
  // needed, so an app's own surface keeps working)
  let bladeBiome = raeBiomeSample(vec2<f32>(bx, by));
  if (grassDrawnWeight(bladeBiome) < GRASS_MIN_WEIGHT) { return; }
  // Roads overlay the grass biome. Reject their painted footprint outright;
  // shrinking blades leaves conspicuous stubble on dirt. Keep only a narrow
  // fringe where the road overlay is below ten percent.
  if (raeBiomePath(bladePosition) > 0.10) { return; }
  if (raeGrassObstacle(bladePosition) > 0.0) { return; }
  if (clusterStrength > 0.0) {
    let patchValue = grassPatchValue(bladePosition, G.h.x);
    let threshold = 1.0 - clamp(G.h.y, 0.05, 0.95);
    let feather = max(G.h.z, 0.001);
    let patchKeep = smoothstep(threshold - feather, threshold + feather, patchValue);
    if (hash2u(cellI, 179u) > mix(1.0, patchKeep, clusterStrength)) { return; }
  }
  let bz = terrainHeight(bx, by, G.a.z);
  let yaw = hp * 6.2831853;
  let hHeight = hash2u(cellI, 61u);
  let hWidth = hash2u(cellI, 71u);
  // Keep broad variation inside each tuft. The four-segment ribbon supplies
  // the close silhouette; density is deliberately unchanged.
  let variation = clamp(G.h.w, 0.0, 1.5);
  // Height varies across the meadow, not only blade by blade: a broad field
  // about 9 m across makes low lawn in one place and tall grass in another
  // (0.35x to 1.65x), and each blade varies within it (0.75x to 1.25x).
  let tallField = smoothstep(-0.55, 0.55, perlin2(bladePosition / 9.0, 601u) * 0.75
    + perlin2(bladePosition / 3.7, 607u) * 0.25);
  let fieldHeight = mix(1.0, mix(0.35, 1.65, tallField), clamp(variation, 0.0, 1.0));
  let bladeHeight = mix(1.0, 0.75 + hHeight * 0.5, variation);
  let baseHeight = 0.50 * fieldHeight * bladeHeight * G.g.x;
  let width = mix(0.079, 0.052 + hWidth * 0.054, variation) * G.g.y;
  let distToCenter = distance(vec2<f32>(bx, by), G.a.xy);
  let radius = extent * 0.5;
  let edgeFade = 1.0 - smoothstep(radius * 0.6, radius * 0.98, distToCenter);
  // A ring (GrassViewSettings innerRadius): no blades inside its inner edge,
  // and they grow in over the band round it, so another field inside can
  // shrink out where this one grows in, with no line between them
  let innerFade = select(1.0, smoothstep(G.l.x - G.l.y, G.l.x + G.l.y, distToCenter), G.l.x > 0.0);
  let patchBody = smoothstep(0.36, 0.61, grassPatchValue(bladePosition, G.h.x));
  var patchHeight = mix(0.62, 1.08, patchBody);
  if (clusterStrength < 1.0) { patchHeight = mix(1.0, patchHeight, clusterStrength); }
  let pos = vec3<f32>(bx, by, bz);
  if (G.g.z < 0.999 && hash2u(cellI, 131u) > G.g.z) { return; }
  // The tufts (GrassShape.tufts, i.w 5): one card, a clump of blades, for about
  // grassTuftKeep of the blades, as wide as grassTuftAcross of them
  let tufts = G.i.w > 4.5;
  if (tufts && hash2u(cellI, 241u) > grassTuftKeep) { return; }
  let toBlade = pos - G.c.xyz;
  let dist = length(toBlade);
  let cosA = dot(toBlade / max(dist, 0.0001), normalize(G.d.xyz));
  // No blade appears or vanishes in one frame as the camera moves: every cut
  // below (the view cone past the near field, the distance thinning) SHRINKS
  // a blade to nothing over a band instead, so it grows in and out smoothly.
  // The cone: whole inside it or within the near field, gone a little
  // outside it (off screen) or beyond.
  let inCone = smoothstep(G.d.w - 0.12, G.d.w, cosA);
  let inNear = 1.0 - smoothstep(G.c.w, G.c.w + 2.0, dist);
  let viewShrink = max(inCone, inNear);
  // Thin only after the near field. Patch membership stays unchanged, while
  // surviving far ribbons widen a little so the painted ground still reads as
  // meadow instead of a uniformly empty ring. A blade's own threshold is its
  // hash: as the share kept falls past it the blade shrinks over the next
  // 0.15 of the share rather than going at once.
  let distanceShare = dist / max(radius, 0.001);
  let lodT = smoothstep(clamp(G.i.x, 0.0, 0.9), 0.96, distanceShare);
  let keepProb = mix(1.0, clamp(G.i.y, 0.05, 1.0), lodT);
  let thinShrink = clamp((keepProb + 0.15 - hash2u(cellI, 151u)) / 0.15, 0.0, 1.0);
  let height = baseHeight * patchHeight * edgeFade * innerFade * viewShrink * thinShrink;
  if (height < 0.01) { return; }
  let distanceWidth = mix(1.0, max(G.i.z, 1.0), lodT);
  let across = select(1.0, grassTuftAcross, tufts);
  let scale = vec3<f32>(width * distanceWidth * across, width * distanceWidth, height);
  let slot = atomicAdd(&indirect.instanceCount, 1u);
  let m = swayModel(pos, yaw, 0.0, 0.0, scale);
  outBuf[slot].model = m;
  // The blade's bend, worked out once here rather than in every vertex,
  // twice (grass_render.wgsl grassBend reads it). It rides in prevModel,
  // which the grass needs no more of: a blade does not move between frames
  // but by its bend, so the render takes the previous position from model.
  // [0].x and .y: the wind's gust band now and a frame ago (the band that
  // lightens the painted grass, grass_field.wgsl grassPaintShimmer, at the
  // shimmer's strength); [0].z: how much it is pushed aside; [1].xy: the
  // way away from what pushes it (GW.bend's circles).
  // The gust at the blade (the trees' gust field, lib/wind.wgsl windGustAt,
  // as this file's grassGustAt copy), now and a frame ago: the air then stood
  // the wind's travel of one frame (G.k.zw, 5 m/s a unit, lib/Wind) upwind
  let gust = grassGustAt(pos.xy, vec4<f32>(G.k.zw, 0.0, G.f.w), G.k.xy);
  let gustBefore = grassGustAt(pos.xy, vec4<f32>(G.k.zw, 0.0, G.f.w - G.b.w), G.k.xy - G.k.zw * 5.0 * G.b.w);
  var bend = mat4x4<f32>(vec4<f32>(0.0), vec4<f32>(0.0), vec4<f32>(0.0), vec4<f32>(0.0));
  if (length(G.k.zw) > 0.05 && G.l.z > 0.0) {
    let bandScale = G.l.z / grassShimmerLight;
    bend[0].x = grassPaintShimmer(gust) * bandScale;
    bend[0].y = grassPaintShimmer(gustBefore) * bandScale;
  }
  for (var index = 0u; index < 8u; index = index + 1u) {
    let circle = G.bend[index];
    if (circle.z <= 0.0) { continue; }
    let fromMiddle = pos.xy - circle.xy;
    let distance = length(fromMiddle);
    if (distance >= circle.z) { continue; }
    let amount = (1.0 - distance / circle.z) * (1.0 - distance / circle.z) * circle.w;
    if (amount > bend[0].z) {
      bend[0].z = amount;
      let away = fromMiddle / max(distance, 0.05);
      bend[1].x = away.x;
      bend[1].y = away.y;
    }
  }
  // [1].z: how far the painted blade's steady lean turns from the wind
  // (grass_field.wgsl grassPaintLeanTurn)
  if (G.i.w > 3.5) { bend[1].z = grassPaintLeanTurn(pos.xy); }
  outBuf[slot].prevModel = bend;
  // The terrain's own grass color where the blade stands (the painted
  // ground's field, terrain_grass_painted.wgsl), with no tint of its own:
  // the blade's root is the ground's color, so the grass grows out of the
  // ground instead of standing on it (grass_render.wgsl lightens the tip)
  // (the frame's ground palette, mixed toward its dry grass where the soil
  // is dry: grass_field.wgsl groundPaletteGrass, as the terrain does)
  // (the composition's grassRootColor: grass_root_field.wgsl by default,
  // grass_root_painted.wgsl on the walkers' painted ground)
  let groundColor = grassRootColor(bladePosition, bladeBiome);
  outBuf[slot].albedoMetallic = vec4<f32>(groundColor, 0.0);
  let mode = select(0.0, 1.0, G.b.z > 0.5);
  let curve = (hash2u(cellI, 113u) * 2.0 - 1.0) * (0.24 + hash2u(cellI, 127u) * 0.42) * variation;
  outBuf[slot].params = vec4<f32>(0.88, 1.0, mode, curve);
  // x: the gust at the blade (above), once per blade, for grass_render.wgsl's
  // sway (the grass draws no level fade)
  // y, z, w: the blade's own tip color, before grass_render.wgsl brightens it
  // (tipLighten): the meadow's green here, at the blade's own brightness
  // (0.86 to 1.12) and warmth (cooler and bluer, or warmer and yellower), so
  // a meadow is not two flat greens. The blade runs from its root, the
  // ground's color, to this.
  let tipBrightness = 0.86 + hash2u(cellI, 211u) * 0.26;
  let tipWarmth = hash2u(cellI, 223u) * 2.0 - 1.0;
  let warmTint = select(vec3<f32>(0.93, 0.99, 1.08), vec3<f32>(1.08, 1.02, 0.84), tipWarmth > 0.0);
  let tipColor = grassFieldGreen(bladePosition, bladeBiome) * tipBrightness
    * mix(vec3<f32>(1.0), warmTint, abs(tipWarmth));
  outBuf[slot].fade = vec4<f32>(gust, tipColor);
  // The painted blade (GrassShape.painted, i.w 4): its look is a value that
  // runs from dark at the root to light at the tip, which the patch it stands
  // in, the wind on it, its height and its bend each push up or down by their
  // own amount; grass_field.wgsl's palette turns the value into color. All of
  // it is the blade's own, read at its ROOT, so a ground shader asking
  // grass_field.wgsl at the same point gets the root's color. The palette is
  // linear in the value, so the root's and the tip's colors are all the
  // render pass needs (grass_render.wgsl blends between them).
  if (G.i.w > 3.5) {
    let paint = grassPaintAt(bladePosition);
    let windLight = gust * 0.30 + length(G.f.xy) * 0.03;
    let heightLight = (fieldHeight * bladeHeight - 1.0) * 0.18;
    let bendLight = abs(curve) * 0.12;
    let offset = (paint.x - 0.5) * 1.10 + windLight + heightLight + bendLight;
    // The root is the ground's own value there, nothing of the blade's: a
    // ground painted with grass_field.wgsl at this point has its color
    // the wind's shimmer, the same as on the ground painted as grass
    let shimmer = grassPaintShimmer(gust) * G.l.z;
    // lifted toward the blade's middle (paintRootLift), the ground's the same
    let rootValue = grassPaintRootValue(paint) + G.m.x + shimmer;
    // toward the tip by paintGradient: 0 keeps the whole blade its root's,
    // the ground's, color
    let tipValue = mix(rootValue, max(clamp(0.90 + offset + shimmer, 0.0, 1.25), rootValue), G.m.y);
    // Its base: the frame's grass, toward its dry grass by the soil's moisture
    // there, as grassFieldGreen's, so a dry ground's painted blades are dry
    var paintBase = G.e.xyz;
    if (G.j.w > 0.0) {
      paintBase = groundPaletteGrass(G.e.rgb, G.j.rgb, G.j.w, bladeBiome.moisture);
    }
    outBuf[slot].albedoMetallic = vec4<f32>(grassPaintColor(rootValue, paint.y, paintBase, G.g.w, G.l.w), 0.0);
    outBuf[slot].fade = vec4<f32>(gust, grassPaintColor(tipValue, paint.y, paintBase, G.g.w, G.l.w));
  }
}

// --- gust field begin: lib/wind.wgsl's gust field (windGustAt), renamed
// grassGust*, so an app's own grass composition needs no extra file; case
// 1280_grass_gust_copy holds the two copies equal
fn grassGustPcg(value: u32) -> u32 {
  let state = value * 747796405u + 2891336453u;
  let word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}
fn grassGustHash(column: i32, row: i32, seed: u32) -> f32 {
  let inner = grassGustPcg(u32(row & 255) + seed * 256u);
  let mixed = grassGustPcg(u32(column & 255) + inner);
  return f32(mixed & 16777215u) * 0.000000059604645;
}
fn grassGustSmooth(low: f32, scale: f32, value: f32) -> f32 {
  let t = clamp((value - low) * scale, 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}
fn grassGustNoise(p: vec2<f32>, seed: u32) -> f32 {
  let cell = floor(p);
  let f = p - cell;
  let u = f * f * (3.0 - 2.0 * f);
  let column = i32(cell.x);
  let row = i32(cell.y);
  let a = grassGustHash(column, row, seed);
  let b = grassGustHash(column + 1, row, seed);
  let c = grassGustHash(column, row + 1, seed);
  let d = grassGustHash(column + 1, row + 1, seed);
  let bottom = a + (b - a) * u.x;
  let top = c + (d - c) * u.x;
  return bottom + (top - bottom) * u.y;
}
fn grassGustAt(xy: vec2<f32>, wind: vec4<f32>, drift: vec2<f32>) -> f32 {
  let strength = sqrt(wind.x * wind.x + wind.y * wind.y);
  let air = xy - drift;
  let blend = 0.5 + 0.5 * sin(wind.w * 0.05235988);
  let first = grassGustNoise(air * 0.020833334, 1u);
  let second = grassGustNoise(air * 0.020833334, 2u);
  let fine = grassGustNoise(air * 0.041666668, 3u);
  let field = 0.65 * (first + (second - first) * blend) + 0.35 * fine;
  let ordinary = grassGustSmooth(0.42, 2.631579, field) * grassGustSmooth(0.15, 2.857143, strength);
  let threshold = 0.88 - 0.05 * clamp(strength - 1.0, 0.0, 2.0);
  let storm = grassGustSmooth(threshold, 12.5, grassGustNoise(air * 0.010416667, 4u))
            * grassGustSmooth(0.8, 1.25, strength);
  return max(0.65 * ordinary, storm);
}
// --- gust field end
