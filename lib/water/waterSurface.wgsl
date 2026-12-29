// waterSurface.wgsl — the stylized (toon) water surface (#830), the Roystan
// recipe over a Gerstner grid. Composed AFTER lib/noise.wgsl (raeNoiseValue2).
//
// Vertex: a unit grid scaled to the body's extent, displaced by 1-2 Gerstner
// waves that also give the normal; TAA jitter applied last like the G-buffer.
// Fragment (all toon, no refraction on this tier):
//   * water depth under the pixel = linear(sceneDepth) - linear(surfaceDepth),
//     from the G-buffer depth bound as a texture (the same texture is the
//     pass's read-only depth attachment);
//   * depth-gradient color shallow -> deep, alpha rising with depth;
//   * shoreline foam + toon ripples: value noise panned in world space, warped
//     by a second octave, POSTERISED by a cutoff that goes to zero at the shore
//     (so the bank is all foam) and to `rippleCutoff` in deep water (sparse
//     ripple flecks);
//   * sky tint through a Fresnel term: the stylized sky's own hemisphere
//     (horizon -> zenith by reflect(v, n).z — what Sky.radiance does on the CPU);
//   * a STEPPED sun highlight (Blinn-Phong thresholded, not smooth).
struct Frame {
  viewProj: mat4x4<f32>,
  prevViewProj: mat4x4<f32>,
  jitter: vec4<f32>,
};
struct Water {
  centerExtent: vec4<f32>,  // xyz = still-surface center, w = extent
  shallow: vec4<f32>,       // rgb = shallow color, w = depthMax
  deep: vec4<f32>,          // rgb = deep color, w = absorb
  foam: vec4<f32>,          // x = foamDistance, y = rippleScale, z = rippleSpeed, w = rippleCutoff
  camera: vec4<f32>,        // xyz = camera position, w = time
  sun: vec4<f32>,           // xyz = sun direction (FROM the sun), w = highlightStep
  sunColor: vec4<f32>,      // rgb, w = highlightPower
  zenith: vec4<f32>,        // rgb, w = nearZ
  horizon: vec4<f32>,       // rgb, w = farZ
  wave0: vec4<f32>,         // dir.xy (unit), amplitude, wavelength
  wave0b: vec4<f32>,        // steepness, speed
  wave1: vec4<f32>,
  wave1b: vec4<f32>,
  tuning: vec4<f32>,        // x = distortion, y = waveCount (0..2), z = river mode, w = flow speed (m/s)
  refract: vec4<f32>,       // x = refraction on (1) / off (0), y = strength, zw = lit target size
  absorb: vec4<f32>,        // rgb = Beer-Lambert absorption per meter, w = daylight (0 night .. 1 day)
  cascades: vec4<f32>,      // xyz = cascade tile sizes (m), w = realistic path (1) / toon (0)
  center: vec4<f32>,        // xy = camera position snapped to meters (mesh mode 2), z = cascade count, w = grid cell (m, lakes)
  ssr: vec4<f32>,           // x = screen-space reflections on (1) / off (0), y = march steps, z = hit thickness (m), w = max ray distance (m)
  grid: vec4<f32>,          // x = radial cell per meter (mesh mode 2), y = its first cell (m), z = cascade map size (texels), w = band hand-over bins
  bounds: vec4<f32>,        // world xy the body exists in (mesh mode 2): min x, min y, max x, max y
  mist: vec4<f32>,          // the renderer's height mist: density, falloff, base height, on (1) / off (0)
  mistTint: vec4<f32>,      // rgb = the mist's light from all round (exposed), w unused
  shore: vec4<f32>,         // default biome: full-wave depth (0 disables), terrain ground Z, FFT amplitude
  ice: vec4<f32>,           // the freeze (water/WaterIce): x = lakes, y = the sea's shore, z = snow depth (m),
                            // w = how hard it rains (0 .. 1; setWaterRain): its rings (lib/rain_ripples.wgsl)
};

// Ice (water/WaterIce, docs/seasons-and-weather-design.md §4.3): the share
// of ice on the water at `xy`, growing out from the shore by the water's
// depth: a lake (well inside the island, or any water of a world with no
// island) out to 5 m deep at a full freeze, the sea only its 1.2 m fringe.
// MUST match WaterIce.waterIceCoverAt.
fn waterIceCover(xy: vec2<f32>) -> f32 {
  if (W.ice.x <= 0.02 && W.ice.y <= 0.02) { return 0.0; }
  let depth = W.centerExtent.z - raeTerrainHeight(xy, W.shore.y);
  var reach = W.ice.y * 1.2;
  var freeze = W.ice.y;
  if (raeBiomeIslandMask(xy) >= 0.999) {
    reach = W.ice.x * 5.0;
    freeze = W.ice.x;
  }
  if (freeze <= 0.02 || depth <= 0.0) { return 0.0; }
  return 1.0 - smoothstep(reach - 0.3, reach, depth);
}

// The ice's lit color at `xy`: white-blue, with a network of cracks, under
// the scene's snow (W.ice.z), lit by the sky and the sun from above
fn waterIceColor(xy: vec2<f32>) -> vec3<f32> {
  let wide = abs(raeNoiseValue2(xy * 0.45, 7121u) - 0.5);
  let fine = abs(raeNoiseValue2(xy * 1.6 + vec2<f32>(3.1, 7.7), 7129u) - 0.5);
  let crack = max(1.0 - smoothstep(0.0, 0.03, wide), 0.7 * (1.0 - smoothstep(0.0, 0.025, fine)));
  let mottle = raeNoiseValue2(xy * 0.15, 7133u);
  // dark clear ice with paler frosted patches, the cracks white where they
  // caught the frost
  var albedo = mix(vec3<f32>(0.26, 0.38, 0.47), vec3<f32>(0.5, 0.6, 0.67), smoothstep(0.35, 0.75, mottle));
  albedo = mix(albedo, vec3<f32>(0.72, 0.8, 0.86), crack * 0.85);
  let snow = smoothstep(0.002, 0.03, W.ice.z) * (0.75 + 0.25 * mottle);
  albedo = mix(albedo, vec3<f32>(0.84, 0.86, 0.9), snow);
  let sunUp = max(-W.sun.z, 0.0);
  return albedo * (W.zenith.rgb * 0.8 + W.horizon.rgb * 0.2 + W.sunColor.rgb * sunUp);
}
@group(0) @binding(0) var<uniform> F: Frame;
@group(0) @binding(1) var<uniform> W: Water;
@group(0) @binding(2) var depthTex: texture_depth_2d;
@group(0) @binding(3) var litCopyTex: texture_2d<f32>;   // the opaque frame (#842 snapshot)
@group(0) @binding(4) var litSampler: sampler;
// The FFT cascades (#851): displacement (xyz, w = Jacobian) and normal per cascade.
@group(0) @binding(5) var cascadeDisp0: texture_2d<f32>;
@group(0) @binding(6) var cascadeNorm0: texture_2d<f32>;
@group(0) @binding(7) var cascadeDisp1: texture_2d<f32>;
@group(0) @binding(8) var cascadeNorm1: texture_2d<f32>;
@group(0) @binding(9) var cascadeDisp2: texture_2d<f32>;
@group(0) @binding(10) var cascadeNorm2: texture_2d<f32>;
@group(0) @binding(11) var cascadeSampler: sampler;   // repeat: the cascades tile

const oceanFogStartFarRatio: f32 = 0.65;
const oceanFogEndFarRatio: f32 = 0.92;
// An open ocean has no idea where the land is, so its waves would roll on over
// a low beach or meadow and stand there as puddles. Water is never drawn on
// ground higher than the still sea plus this run-up (m)...
const oceanRunUp: f32 = 0.08;
// ...judged only where that ground lies this close to the water fragment
// along the ground (m): the ground under shallow water, seen at a low angle,
// not a far shore seen past a crest.
const oceanLandReach: f32 = 20.0;
const oceanMacroBroadScale: f32 = 1.0 / 1400.0;
const oceanMacroDetailScale: f32 = 1.0 / 500.0;

// The cascade maps carry a mip chain (#1002, WaterFftMips): level L is the
// 2x2 box average of level L-1. Sampling the level whose texel matches the
// footprint of the sample is the band-limit that keeps the sum of cascades
// honest at every distance — a vertex sees the average of the waves its grid
// cell cannot carry (so the pattern no longer re-phases when the centered mesh
// snaps to the camera), and a far pixel averages texels instead of picking one.
fn cascadeTile(cascade: i32) -> f32 {
  if (cascade == 1) { return W.cascades.y; }
  if (cascade == 2) { return W.cascades.z; }
  return W.cascades.x;
}
// The mip level whose texel is `footprint` world meters wide, for a map of
// W.grid.z texels across `tile` meters. Level 0 is the full map; the chain
// ends at the 1x1 mean (log2 of the map size).
fn cascadeLod(cascade: i32, footprint: f32) -> f32 {
  if (W.grid.z <= 0.0 || footprint <= 0.0) { return 0.0; }
  let texel = cascadeTile(cascade) / W.grid.z;
  return clamp(log2(footprint / texel), 0.0, log2(W.grid.z));
}
// Sum the cascades' displacement at world xy (each tiles its own size), each
// at the level a `cell`-meter grid cell can sample.
fn cascadeDisplacement(xy: vec2<f32>, cell: f32) -> vec3<f32> {
  var d = textureSampleLevel(cascadeDisp0, cascadeSampler, xy / W.cascades.x, cascadeLod(0, cell)).xyz;
  if (W.center.z > 1.5) { d += textureSampleLevel(cascadeDisp1, cascadeSampler, xy / W.cascades.y, cascadeLod(1, cell)).xyz; }
  if (W.center.z > 2.5) { d += textureSampleLevel(cascadeDisp2, cascadeSampler, xy / W.cascades.z, cascadeLod(2, cell)).xyz; }
  return d;
}
// Slopes add across cascades (a normal is -slope, 1). Whitecaps come from the
// Jacobian of the horizontal displacement: J = 1 is flat, J -> 0 is the
// surface folding over itself, so foam starts near J = 0.5 and is full at 0.
fn foamFromJacobian(j: f32) -> f32 {
  return clamp((0.5 - j) * 2.0, 0.0, 1.0);
}
fn cascadeSlopeFoam(xy: vec2<f32>) -> vec4<f32> {
  var slope = vec2<f32>(0.0);
  var foam = 0.0;
  // Toksvig: an averaged normal is shorter than 1 by the slope variance its
  // mip level hides; the sum of those shortfalls widens the sun glint so far
  // water reads as a calm, matte field rather than a mirror.
  var hidden = 0.0;
  // The pixel's footprint on the still surface picks the level, explicitly,
  // so the three cascades and the two maps agree on it.
  let footprint = max(length(dpdx(xy)), length(dpdy(xy)));
  let n0 = textureSampleLevel(cascadeNorm0, cascadeSampler, xy / W.cascades.x, cascadeLod(0, footprint)).xyz;
  slope += -n0.xy / max(n0.z, 0.05);
  hidden += 1.0 - clamp(length(n0), 0.0, 1.0);
  foam += foamFromJacobian(textureSampleLevel(cascadeDisp0, cascadeSampler, xy / W.cascades.x, cascadeLod(0, footprint)).w);
  if (W.center.z > 1.5) {
    let n1 = textureSampleLevel(cascadeNorm1, cascadeSampler, xy / W.cascades.y, cascadeLod(1, footprint)).xyz;
    slope += -n1.xy / max(n1.z, 0.05);
    hidden += 1.0 - clamp(length(n1), 0.0, 1.0);
    foam += foamFromJacobian(textureSampleLevel(cascadeDisp1, cascadeSampler, xy / W.cascades.y, cascadeLod(1, footprint)).w);
  }
  if (W.center.z > 2.5) {
    let n2 = textureSampleLevel(cascadeNorm2, cascadeSampler, xy / W.cascades.z, cascadeLod(2, footprint)).xyz;
    slope += -n2.xy / max(n2.z, 0.05);
    hidden += 1.0 - clamp(length(n2), 0.0, 1.0);
    foam += foamFromJacobian(textureSampleLevel(cascadeDisp2, cascadeSampler, xy / W.cascades.z, cascadeLod(2, footprint)).w);
  }
  return vec4<f32>(slope, foam, clamp(hidden, 0.0, 1.0));
}

struct VsOut {
  @builtin(position) pos: vec4<f32>,
  @location(0) world: vec3<f32>,
  @location(1) nrm: vec3<f32>,
  // Noise lookup coordinates panned in the VERTEX shader (the Roystan mobile
  // trick, #847): the world->noise scaling and the time pan are per-vertex
  // work, the fragment only samples. Built from the UNDISPLACED grid position
  // so the pattern does not swim with the Gerstner motion.
  @location(2) rippleUv: vec2<f32>,
  @location(3) distortUvA: vec2<f32>,
  @location(4) distortUvB: vec2<f32>,
  @location(5) bakedFoam: f32,   // river: curvature foam baked into the mesh (#833)
  @location(6) gridXy: vec2<f32>, // undisplaced world xy (cascade lookups in the fragment)
  @location(7) macroEnergy: f32,  // broad calm/rough weather regions for the FFT ocean
};

const TAU: f32 = 6.28318530718;

// One Gerstner wave: accumulates displacement + the normal's partial sums.
fn gerstner(w: vec4<f32>, wb: vec4<f32>, xy: vec2<f32>, t: f32,
            disp: ptr<function, vec3<f32>>, dNormal: ptr<function, vec3<f32>>) {
  let d = w.xy;
  let amplitude = w.z;
  let k = TAU / max(w.w, 0.01);
  let steepness = wb.x;
  let f = k * (dot(d, xy) - wb.y * t);
  let c = cos(f);
  let s = sin(f);
  (*disp) += vec3<f32>(steepness * amplitude * d.x * c, steepness * amplitude * d.y * c, amplitude * s);
  // GPU Gems 1 ch.1: n = (-sum d.x k A cos, -sum d.y k A cos, 1 - sum Q k A sin)
  (*dNormal) += vec3<f32>(d.x * k * amplitude * c, d.y * k * amplitude * c, steepness * k * amplitude * s);
}

fn waveGridFactor(wavelength: f32) -> f32 {
  let cell = W.center.w;
  if (cell <= 0.0) { return 1.0; }
  return smoothstep(2.0, 4.0, wavelength / cell);
}

// A slowly drifting, world-space weather field. Two broad value-noise scales
// are enough to break the FFT tiles into kilometer-sized calm and rough areas;
// evaluating it per vertex keeps the cost independent of screen resolution.
fn oceanMacroEnergy(xy: vec2<f32>, time: f32) -> f32 {
  let drift = vec2<f32>(time * 0.35, time * 0.12);
  let broad = raeNoiseValue2((xy + drift) * oceanMacroBroadScale, 1301u);
  let detail = raeNoiseValue2((xy - drift * 0.4) * oceanMacroDetailScale, 2909u);
  let weather = broad * 0.72 + detail * 0.28;
  return mix(0.25, 1.35, smoothstep(0.28, 0.72, weather));
}

@vertex
fn vs(@location(0) p: vec3<f32>, @location(1) n: vec3<f32>, @location(2) uv: vec2<f32>) -> VsOut {
  var o: VsOut;
  let extent = W.centerExtent.w;
  let mode = W.tuning.z;
  let river = mode > 0.5 && mode < 1.5;
  let centered = mode > 1.5;
  let realistic = W.cascades.w > 0.5;
  // Mesh modes: a lake is the unit grid scaled to the body; a river is its own
  // baked world-space ribbon (#833); an ocean is a camera-centered meters mesh
  // (#851) placed at the snapped camera position every frame.
  var base = vec3<f32>(W.centerExtent.x + p.x * extent, W.centerExtent.y + p.y * extent, W.centerExtent.z);
  if (river) { base = p; }
  if (centered) { base = vec3<f32>(W.center.x + p.x, W.center.y + p.y, W.centerExtent.z); }
  let t = W.camera.w;
  var disp = vec3<f32>(0.0, 0.0, 0.0);
  var dn = vec3<f32>(0.0, 0.0, 0.0);
  var macroEnergy = 1.0;
  // A wave the grid cannot sample (under ~2 cells) aliases into wide bands,
  // so its amplitude fades out (Water.waveGridFactor is the CPU mirror, #857).
  var wave0 = W.wave0;
  var wave1 = W.wave1;
  wave0.z *= waveGridFactor(wave0.w);
  wave1.z *= waveGridFactor(wave1.w);
  if (!river && !realistic && W.tuning.y > 0.5) { gerstner(wave0, W.wave0b, base.xy, t, &disp, &dn); }
  if (!river && !realistic && W.tuning.y > 1.5) { gerstner(wave1, W.wave1b, base.xy, t, &disp, &dn); }
  // Realistic: the FFT cascades displace the vertex (world-space lookup, so
  // the waves stay put while the centered mesh moves under them).
  // The grid cell under this vertex: a lake's fixed cell, or on the centered
  // radial grid the ring spacing, which grows with the distance from the center.
  var cell = W.center.w;
  if (centered) { cell = max(W.grid.y, length(p.xy) * W.grid.x); }
  if (realistic) {
    if (centered) { macroEnergy = oceanMacroEnergy(base.xy, t); }
    if (W.shore.x > 0.0) {
      let bed = raeTerrainHeight(base.xy, W.shore.y);
      macroEnergy *= smoothstep(0.0, W.shore.x, W.centerExtent.z - bed);
    }
    macroEnergy *= W.shore.z;
    disp = cascadeDisplacement(base.xy, cell) * macroEnergy;
  }
  // frozen water lies still (water/WaterIce)
  disp = disp * (1.0 - waterIceCover(base.xy));
  let world = base + disp;
  o.world = world;
  o.gridXy = base.xy;
  // Noise coordinates: a lake pans in world space; a river ADVECTS along its
  // own u (arc length) at the flow speed — the spline parameter is the flow
  // map, so there is no texture and no phase reset to hide.
  var noiseXy = base.xy;
  var pan = vec2<f32>(t * W.foam.z, t * W.foam.z * 0.7);
  if (river) {
    noiseXy = vec2<f32>(uv.x - t * W.tuning.w, uv.y);
    pan = vec2<f32>(0.0, 0.0);
  }
  o.rippleUv = noiseXy * W.foam.y + pan;
  o.distortUvA = noiseXy * 0.08 + vec2<f32>(t * 0.05, -t * 0.03);
  o.distortUvB = noiseXy * 0.08 + vec2<f32>(-t * 0.04, t * 0.06);
  o.bakedFoam = select(0.0, n.z, river);
  o.macroEnergy = macroEnergy;
  o.nrm = normalize(vec3<f32>(-dn.x, -dn.y, 1.0 - dn.z));
  var clip = F.viewProj * vec4<f32>(world, 1.0);
  // Jitter LAST, matching the G-buffer pass (#397), so the surface sits in the
  // same sub-pixel frame as the depth it tests and TAA does not smear it.
  clip = vec4<f32>(clip.xy + F.jitter.xy * clip.w, clip.zw);
  o.pos = clip;
  return o;
}

// Reverse-Z perspective (Math3d.mat4PerspectiveReverseZ): ndc 1 at near, 0 at far.
fn linearDepth(ndc: f32) -> f32 {
  let near = W.zenith.w;
  let far = W.horizon.w;
  return near * far / (ndc * (far - near) + near);
}

// Screen-space reflection (#854, desktop only): march the reflected ray in
// WORLD space, project each step through the frame's view-projection and
// compare its view depth (clip.w) with the G-buffer depth under that pixel.
// A step that lands behind the scene by less than the thickness is a hit,
// refined by a short bisection and sampled from the opaque lit snapshot
// (litCopy, the frame BEFORE the water — reflections are of the opaque scene,
// never of the water itself). Returns rgb + a confidence: 0 for a miss, a ray
// leaving the screen or going down, fading toward the screen edges so the
// sky fallback takes over smoothly instead of cutting.
fn ssrProject(p: vec3<f32>) -> vec3<f32> {
  // (uv, view depth) of a world point; depth <= 0 means behind the camera.
  let clip = F.viewProj * vec4<f32>(p, 1.0);
  let ndc = clip.xy / max(clip.w, 0.001);
  return vec3<f32>(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, clip.w);
}

fn ssrSceneDepth(uv: vec2<f32>, depthDims: vec2<f32>) -> f32 {
  let px = clamp(vec2<i32>(uv * depthDims), vec2<i32>(0), vec2<i32>(depthDims) - vec2<i32>(1));
  return linearDepth(textureLoad(depthTex, px, 0));
}

fn ssrTrace(origin: vec3<f32>, dir: vec3<f32>) -> vec4<f32> {
  if (W.ssr.x < 0.5 || dir.z <= 0.0) { return vec4<f32>(0.0); }
  let steps = i32(max(W.ssr.y, 4.0));
  let thickness = max(W.ssr.z, 0.05);
  let maxDistance = max(W.ssr.w, 1.0);
  let depthDims = vec2<f32>(textureDimensions(depthTex));
  var prevT = 0.0;
  var crossT = -1.0;
  for (var k = 1; k <= steps; k = k + 1) {
    // Steps grow quadratically: fine near the surface, coarse far away.
    let f = f32(k) / f32(steps);
    let t = maxDistance * f * f;
    let proj = ssrProject(origin + dir * t);
    if (proj.z <= 0.05) { return vec4<f32>(0.0); }
    if (proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0) { return vec4<f32>(0.0); }
    // The first step that is BEHIND the scene marks a crossing; the bisection
    // below finds where the ray actually entered, so a thick object (the
    // island) is a hit even when this step landed deep inside it.
    if (proj.z > ssrSceneDepth(proj.xy, depthDims) + 0.02) {
      crossT = t;
      break;
    }
    prevT = t;
  }
  if (crossT < 0.0) { return vec4<f32>(0.0); }
  var lo = prevT;
  var hi = crossT;
  for (var b = 0; b < 6; b = b + 1) {
    let mid = (lo + hi) * 0.5;
    let proj = ssrProject(origin + dir * mid);
    if (proj.z > ssrSceneDepth(proj.xy, depthDims) + 0.02) { hi = mid; } else { lo = mid; }
  }
  let hit = ssrProject(origin + dir * hi);
  let sceneLinear = ssrSceneDepth(hit.xy, depthDims);
  // A ray that passed BEHIND something (the refined point still floats well
  // off the surface) is a miss, not a smear of that thing.
  if (hit.z - sceneLinear > thickness * (1.0 + hi * 0.05)) { return vec4<f32>(0.0); }
  // Fade at the screen edges and with ray length so a hit never pops.
  let edge = min(min(hit.x, 1.0 - hit.x), min(hit.y, 1.0 - hit.y));
  let edgeFade = smoothstep(0.0, 0.08, edge);
  let lengthFade = 1.0 - smoothstep(maxDistance * 0.7, maxDistance, hi);
  let color = textureSampleLevel(litCopyTex, litSampler, hit.xy, 0.0).rgb;
  return vec4<f32>(color, edgeFade * lengthFade);
}

// The renderer's height mist (RendererMist; deferred_shade.wgsl's applyMist,
// same maths): the mist's light from all round (mistTint.rgb here, the
// renderer's) plus the sun's by the same phase function, so the sea meets
// the misted ground and the sky with no seam.
const WATER_MIST_FORWARD: f32 = 0.6;
fn waterMistPhase(cosAngle: f32) -> f32 {
  let g2 = WATER_MIST_FORWARD * WATER_MIST_FORWARD;
  let d = max(1.0 + g2 - 2.0 * WATER_MIST_FORWARD * cosAngle, 0.0001);
  return (1.0 - g2) / (12.566371 * d * sqrt(d));
}
fn waterMist(color: vec3<f32>, wpos: vec3<f32>) -> vec3<f32> {
  let toP = wpos - W.camera.xyz;
  let d = max(length(toP), 0.001);
  let dir = toP / d;
  let falloff = max(W.mist.y, 0.00001);
  let atEye = W.mist.x * exp(clamp(-falloff * (W.camera.z - W.mist.z), -40.0, 20.0));
  let climb = clamp(falloff * toP.z, -20.0, 40.0);
  var depth = atEye * d;
  if (abs(climb) > 0.0001) {
    depth = atEye * d * (1.0 - exp(-climb)) / climb;
  }
  let amount = 1.0 - exp(-max(depth, 0.0));
  let mistColor = W.mistTint.rgb + W.sunColor.rgb * waterMistPhase(dot(dir, normalize(-W.sun.xyz)));
  return mix(color, mistColor, amount);
}

@fragment
fn fs(i: VsOut) -> @location(0) vec4<f32> {
  // the rain's rings where its drops fall (lib/rain_ripples.wgsl), first: it takes the pixel's
  // footprint, so it is called in uniform control flow
  let rainRings = rainRipples(i.world.xy, W.camera.w, W.ice.w);
  // Outside its bounds (an ocean off one coast) the body is not there.
  if (i.gridXy.x < W.bounds.x || i.gridXy.y < W.bounds.y || i.gridXy.x > W.bounds.z || i.gridXy.y > W.bounds.w) {
    discard;
  }
  let px = vec2<i32>(i32(i.pos.x), i32(i.pos.y));
  let sceneNdc = textureLoad(depthTex, px, 0);
  let sceneLinear = linearDepth(sceneNdc);
  let surfaceLinear = linearDepth(i.pos.z);
  let waterDepth = max(sceneLinear - surfaceLinear, 0.0);
  // Land above the sea (an open ocean only): the ground just behind this
  // fragment, along the same view ray, scaled out from the surface by the
  // ratio of the two view depths. Where it is above the still sea plus the
  // run-up, the water is not there.
  var land = 0.0;
  let ground = W.camera.xyz + (i.world - W.camera.xyz) * (sceneLinear / max(surfaceLinear, 0.0001));
  if (W.cascades.w > 0.5 && W.tuning.z > 1.5 && length(ground.xy - i.world.xy) < oceanLandReach) {
    land = smoothstep(oceanRunUp * 0.5, oceanRunUp, ground.z - W.centerExtent.z);
    if (land > 0.999) {
      discard;
    }
  }

  // Depth-gradient body color.
  let depthT = clamp(waterDepth / max(W.shallow.w, 0.01), 0.0, 1.0);
  var color = mix(W.shallow.rgb, W.deep.rgb, depthT);
  var alpha = mix(0.7, 0.97, depthT) * W.deep.w;

  // Toon ripples + shoreline foam: world-space value noise, panned, warped by a
  // second octave, then posterised by a depth-driven cutoff.
  // Distortion (world units) warps the vertex-panned ripple coordinate; the
  // ripple scale (W.foam.y) converts it, so this equals the old per-fragment
  // ((uvW + distortion) * scale + pan) exactly, minus the per-pixel maths.
  let distortion = vec2<f32>(
    raeNoiseValue2(i.distortUvA, 11u) - 0.5,
    raeNoiseValue2(i.distortUvB, 23u) - 0.5) * W.tuning.x;
  // Toon ripples are LINES, not blobs: a ridged two-octave noise (1 - |2n-1|)
  // peaks along thin curves, and only its highest values pass the cutoff, so
  // the surface carries sparse cel crests rather than white patches.
  let rippleXy = i.rippleUv + distortion * W.foam.y;
  let ridged = 1.0 - abs(2.0 * raeNoiseValue2(rippleXy, 7u) - 1.0);
  let ridged2 = 1.0 - abs(2.0 * raeNoiseValue2(rippleXy * 2.3 + vec2<f32>(3.1, 7.7), 19u) - 1.0);
  let ripple = ridged * 0.65 + ridged2 * 0.35;
  let foamT = clamp(waterDepth / max(W.foam.x, 0.01), 0.0, 1.0);
  // Shoreline: a solid foam band where the water is shallower than a third of
  // foamDistance, broken up by the noise as it thins out; deep water keeps
  // only the crest lines above rippleCutoff (0.86..0.92 reads well).
  let shorelineBand = 1.0 - smoothstep(0.1, 0.5, foamT);
  let shoreline = max(shorelineBand * smoothstep(0.2, 0.35, ripple), 1.0 - smoothstep(0.05, 0.18, foamT));
  // Crests thin out with distance: the cutoff rises and the lines fade, so the
  // far water is a calm color field instead of a moire strip at the horizon.
  let viewDistance = length(W.camera.xyz - i.world);
  let crestFade = 1.0 - smoothstep(20.0, 140.0, viewDistance);
  let crestCutoff = W.foam.w + (1.0 - crestFade) * 0.1;
  let crests = smoothstep(crestCutoff - 0.015, crestCutoff + 0.015, ripple) * crestFade;
  var foam = max(shoreline, crests);
  // River rapids: the baked curvature foam, streaked by the same noise.
  foam = max(foam, i.bakedFoam * smoothstep(0.45, 0.8, ripple));
  // Realistic (#851): no toon ripples — whitecaps where a cascade folds
  // (Jacobian < 1 -> foam), streaked by the noise; the shoreline depth foam
  // (cutoff ~0 in the shallows) stays.
  let realisticPath = W.cascades.w > 0.5;
  var cascade = vec4<f32>(0.0);
  if (realisticPath) {
    cascade = cascadeSlopeFoam(i.gridXy);
    cascade = vec4<f32>(
      cascade.xy * i.macroEnergy,
      cascade.z * i.macroEnergy * i.macroEnergy,
      cascade.w * i.macroEnergy
    );
    // Shoreline: broken foam that thickens toward the waterline, not a solid
    // white line along it.
    let shoreBand = 1.0 - smoothstep(0.0, 0.45, foamT);
    // It goes with the water where the water fades off the land.
    let shoreStrength = select(0.8, 0.12, W.shore.x > 0.0);
    let shoreline = shoreBand * smoothstep(0.5, 0.85, ripple + shoreBand * 0.2) * shoreStrength * (1.0 - land);
    let whitecap = clamp(cascade.z, 0.0, 1.0) * smoothstep(0.25, 0.65, ripple);
    foam = max(shoreline, whitecap);
  }
  color = mix(color, vec3<f32>(0.96, 0.98, 1.0), foam * 0.85);
  alpha = max(alpha, foam * 0.9);
  // The body color and the foam are paint lit by the day: they darken with
  // the sky at sunset (the reflected sky and the sun glint below already do).
  color *= W.absorb.w;

  // Reflection: the two-sample sky approximation along the reflected view ray,
  // weighted by Schlick Fresnel (F0 = 0.02, water's normal-incidence reflectance).
  var n = normalize(i.nrm);
  if (realisticPath) { n = normalize(vec3<f32>(-cascade.xy, 1.0)); }
  // Toon: the Gerstner normal flattens with distance, or the two waves tile a
  // checkerboard through the Fresnel rim and the glint along the horizon.
  if (!realisticPath) { n = normalize(mix(n, vec3<f32>(0.0, 0.0, 1.0), 1.0 - crestFade)); }
  // (stronger than on the wet ground: the sea's own waves would hide them)
  n = normalize(n + vec3<f32>(rainRings * 1.8, 0.0));
  let toCamera = normalize(W.camera.xyz - i.world);
  let r = reflect(-toCamera, n);
  var skyTint = mix(W.horizon.rgb, W.zenith.rgb, clamp(r.z, 0.0, 1.0));
  // Desktop SSR (#854): a mirrored opaque scene where the reflected ray hits
  // it on screen; the sampled sky stays the fallback for misses, rays that
  // leave the screen and the mobile tier (W.ssr.x = 0 skips the march).
  if (W.ssr.x > 0.5) {
    // Trace from a normal flattened toward up: the full FFT normal scatters
    // the mirror into per-pixel speckle, a calmer ray keeps the reflected
    // object readable while the shading normal still carries the waves.
    let nReflect = normalize(mix(n, vec3<f32>(0.0, 0.0, 1.0), 0.6));
    let hit = ssrTrace(i.world + nReflect * 0.02, reflect(-toCamera, nReflect));
    skyTint = mix(skyTint, hit.rgb, hit.a);
  }
  let ndv = clamp(dot(n, toCamera), 0.0, 1.0);
  let fresnel = 0.02 + 0.98 * pow(1.0 - ndv, 5.0);

  // Refraction (#832): read the opaque scene through the surface, offset by the
  // normal. DEPTH MASK: if the pixel the offset lands on is ABOVE the water
  // (closer than the surface), it is an object out of the water and must not
  // bleed into it — fall back to the unrefracted pixel (the Boat Attack/Crest
  // trick). Then Beer-Lambert: light traveling `refrDepth` meters of water is
  // absorbed per channel, the lost part replaced by scattered deep color.
  let litSize = W.refract.zw;
  let screenUv = i.pos.xy / litSize;
  var refrUv = screenUv + n.xy * W.refract.y;
  refrUv = clamp(refrUv, vec2<f32>(0.001), vec2<f32>(0.999));
  let depthDims = vec2<f32>(textureDimensions(depthTex));
  let refrPx = clamp(vec2<i32>(refrUv * depthDims), vec2<i32>(0), vec2<i32>(depthDims) - vec2<i32>(1));
  var refrSceneLinear = linearDepth(textureLoad(depthTex, refrPx, 0));
  if (refrSceneLinear < surfaceLinear) {
    refrUv = screenUv;
    refrSceneLinear = sceneLinear;
  }
  let refrDepth = max(refrSceneLinear - surfaceLinear, 0.0);
  let sceneColor = textureSample(litCopyTex, litSampler, refrUv).rgb;
  let absorption = exp(-refrDepth * W.absorb.rgb);
  // The scattered deep color is paint lit by the day, like the body color
  // Coastal water has a shallow scattering color as well as the deep one.
  // Transmission still reveals the actual bed; it vanishes with zero depth.
  var scatterColor = W.deep.rgb;
  if (W.shore.x > 0.0) {
    scatterColor = mix(W.shallow.rgb, W.deep.rgb, clamp(refrDepth / max(W.shallow.w, 0.01), 0.0, 1.0));
  }
  let underwater = sceneColor * absorption + scatterColor * W.absorb.w * (1.0 - absorption) * 0.7;
  if (W.refract.x > 0.5) {
    // Refracting surface: it composes its own background, so it is opaque.
    let foamMix = foam * 0.85;
    color = mix(mix(underwater, skyTint, fresnel), vec3<f32>(0.96, 0.98, 1.0) * W.absorb.w, foamMix);
    alpha = 1.0;
  } else if (realisticPath) {
    color = mix(color, skyTint, fresnel);
  } else {
    // Toon: the sky is a RIM at grazing angles, never a wash over the body color.
    color = mix(color, skyTint, fresnel * 0.35);
  }

  // Shading. Toon: a two-band diffuse and a STEPPED Blinn-Phong sun highlight.
  // Realistic: smooth diffuse and a sharp smooth Blinn-Phong sun glint.
  let toSun = normalize(-W.sun.xyz);
  let ndl = clamp(dot(n, toSun), 0.0, 1.0);
  let h = normalize(toSun + toCamera);
  // Realistic: Toksvig — the slope the sampled mip level averaged away
  // (cascade.w) lowers the Blinn-Phong exponent and the glint's energy, so a
  // distant, band-limited pixel gets a broad soft highlight, not a mirror.
  var shininess = W.sunColor.w;
  var glintScale = 1.0;
  if (realisticPath) {
    let keep = 1.0 - cascade.w;
    shininess = max(W.sunColor.w * keep / (1.0 + W.sunColor.w * cascade.w), 2.0);
    glintScale = shininess / W.sunColor.w;
  }
  let spec = pow(clamp(dot(n, h), 0.0, 1.0), shininess);
  var highlight = smoothstep(W.sun.w - 0.03, W.sun.w + 0.03, spec);
  if (realisticPath) {
    color *= 0.85 + 0.15 * ndl;
    highlight = spec * glintScale;
  } else {
    color *= 0.78 + 0.22 * smoothstep(0.25, 0.32, ndl);
    // The stepped glint on the Gerstner normals tiles into a checkerboard at
    // the horizon; let it fade with the crests.
    highlight *= crestFade;
  }
  color += W.sunColor.rgb * highlight * 0.7;
  alpha = max(alpha, highlight * 0.8);

  // Open-ocean aerial perspective: the radial grid reaches beyond the far
  // plane, then dissolves into the sampled sky before clipping can expose its
  // edge. Keeping this in the surface pass also fades distant FFT repetition,
  // refraction, whitecaps and glints together. Lakes and rivers stay crisp.
  if (realisticPath && W.tuning.z > 1.5) {
    let viewDistance = length(i.world.xy - W.camera.xy);
    let fog = smoothstep(
      W.horizon.w * oceanFogStartFarRatio,
      W.horizon.w * oceanFogEndFarRatio,
      viewDistance
    );
    color = mix(color, W.horizon.rgb, fog);
    alpha = max(alpha, fog);
  }
  if (W.mist.w > 0.5) {
    color = waterMist(color, i.world);
  }
  // Land above the sea (see oceanRunUp): the water fades to the scene behind it
  if (land > 0.0) {
    if (W.refract.x > 0.5) {
      color = mix(color, textureSampleLevel(litCopyTex, litSampler, screenUv, 0.0).rgb, land);
    } else {
      alpha *= 1.0 - land;
    }
  }

  // Ice over the water (water/WaterIce): opaque where it is frozen
  let ice = waterIceCover(i.gridXy);
  if (ice > 0.0) {
    var iceColor = waterIceColor(i.gridXy);
    if (W.mist.w > 0.5) {
      iceColor = waterMist(iceColor, i.world);
    }
    color = mix(color, iceColor, ice);
    alpha = max(alpha, ice);
  }
  return vec4<f32>(color, alpha);
}
