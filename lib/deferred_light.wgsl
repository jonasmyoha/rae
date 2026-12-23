// The deferred lighting pass: reads the G-buffer, depth and the half-size SSAO
// for each pixel and shades it with shadeSurface (deferred_shade.wgsl, composed
// in front of this file).
@group(0) @binding(0) var<uniform> L: LightU;
@group(0) @binding(1) var gbaTex: texture_2d<f32>;
@group(0) @binding(2) var gbbTex: texture_2d<f32>;
@group(0) @binding(3) var gbcTex: texture_2d<f32>;
@group(0) @binding(4) var depthTex: texture_depth_2d;
@group(0) @binding(5) var aoTex: texture_2d<f32>;
@group(0) @binding(6) var<uniform> SH: ShadowU;
@group(0) @binding(7) var shadowTex: texture_depth_2d_array;
@group(0) @binding(8) var shadowSamp: sampler_comparison;
// The SSAO's half-resolution depth (deferred_ao_depth.wgsl), for the upsample.
@group(0) @binding(9) var aoDepthTex: texture_2d<f32>;
// The clouds' shadow map (lib/CloudShadow; cloudSunLight in deferred_shade.wgsl)
@group(0) @binding(10) var cloudShadowTex: texture_2d<f32>;
// The slab tier's half-resolution clouds (lib/CloudSlab): premultiplied light
// and how much of the sky they hide, upsampled over the sky; with the baked
// clouds (lib/CloudBake) the map of the sky, its two halves side by side
@group(0) @binding(11) var cloudSlabTex: texture_2d<f32>;
// A clamp-to-edge sampler for the reads of neighboring texels four at a time (gatherReads:
// reads_gathered.wgsl): the AO's gather (ssao_upsample_gather.wgsl) and the cloud map's bilinear read
@group(0) @binding(12) var readSamp: sampler;
// The sky as surfaces reflect it, its levels filtered for roughness (lib/SkyCube;
// shadeSurface's image-based specular)
@group(0) @binding(13) var envCube: texture_cube<f32>;
@group(0) @binding(14) var envSamp: sampler;
// The lit image as the lighting left it (a copy: lib/ScreenReflections), for fsReflect's hits
@group(0) @binding(15) var litCopyTex: texture_2d<f32>;
fn cloudSlabAt(uv: vec2<f32>) -> vec4<f32> {
  let size = vec2<f32>(textureDimensions(cloudSlabTex, 0));
  let at = uv * size - 0.5;
  let cell = clamp(vec2<i32>(floor(at)), vec2<i32>(0), vec2<i32>(size) - vec2<i32>(2));
  let f = clamp(at - vec2<f32>(cell), vec2<f32>(0.0), vec2<f32>(1.0));
  let a = textureLoad(cloudSlabTex, cell, 0);
  let b = textureLoad(cloudSlabTex, cell + vec2<i32>(1, 0), 0);
  let c = textureLoad(cloudSlabTex, cell + vec2<i32>(0, 1), 0);
  let d = textureLoad(cloudSlabTex, cell + vec2<i32>(1, 1), 0);
  return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}
// The baked clouds along a direction: cloudBakedAt (cloud_baked_read.wgsl, composed in front)
@vertex
fn vs(@builtin(vertex_index) vi: u32) -> @builtin(position) vec4<f32> {
  var points = array<vec2<f32>, 3>(
    vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));
  return vec4<f32>(points[vi], 0.0, 1.0);
}
@fragment
fn fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
  let px = vec2<i32>(pos.xy);
  let depth = textureLoad(depthTex, px, 0);
  if (depth <= 0.0) {
    let uvF = (vec2<f32>(px) + vec2<f32>(0.5)) / vec2<f32>(textureDimensions(gbbTex, 0));
    let ndcF = vec4<f32>(uvF.x * 2.0 - 1.0, 1.0 - uvF.y * 2.0, 0.0, 1.0);
    if (L.clearColor.w > 0.5) { return vec4<f32>(L.clearColor.rgb, 1.0); }
    let farW = L.invViewProj * ndcF;
    let dirF = normalize(farW.xyz / farW.w - L.camPos.xyz);
    // the slab tier (L.clouds.w 2 and up): its clouds over the sky
    skySlabActive = L.clouds.w > 1.5 && L.clouds.x > 0.001;
    var skyLit = skyColor(dirF);
    if (skySlabActive) {
      var slab = vec4<f32>(0.0);
      if (L.cloudOptions.z > 0.5) {
        slab = cloudBakedAt(dirF);
      } else {
        slab = cloudSlabAt(uvF);
      }
      skyLit = skyLit * (1.0 - slab.w) + slab.rgb;
    }
    return vec4<f32>(skyLit, 1.0);
  }
  let gbb = textureLoad(gbbTex, px, 0);
  let gba = textureLoad(gbaTex, px, 0);
  let mode = gba.w;
  let isEmissive = mode > 0.16 && mode < 0.5;
  if (mode > 0.5 && mode < 0.83) {
    return vec4<f32>(gbb.rgb, 1.0);
  }
  let dim = vec2<f32>(textureDimensions(gbbTex, 0));
  let uv = (vec2<f32>(px) + vec2<f32>(0.5)) / dim;
  let ndc = vec4<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
  let wpos4 = L.invViewProj * ndc;
  let gbc = textureLoad(gbcTex, px, 0);
  var surface: ShadedSurface;
  surface.wpos = wpos4.xyz / wpos4.w;
  surface.N = octDecode(gba.xy);
  surface.albedo = gbb.rgb;
  surface.metallic = gbc.z;
  surface.rough = gbb.a;
  surface.ao = gbc.w;
  surface.mode = mode;
  surface.rim = select(0.0, 1.0, gba.z < 0.25);
  surface.emissive = 0.0;
  if (isEmissive) {
    surface.emissive = exp(gbc.w * 6.91) - 1.0;
    surface.ao = 1.0;
  }
  if (gatherReads) {
    surface.ssao = ssaoAtGathered(px, depth);
  } else {
    surface.ssao = ssaoAt(px, depth);
  }
  return vec4<f32>(shadeSurface(surface), 1.0);
}

// Screen-space reflections on the opaque surfaces (lib/ScreenReflections, after the lighting, added
// into the lit target): each smooth enough pixel marches its reflected ray in world space, each
// step projected through the frame's view-projection and compared with the depth there (as the
// water's ssrTrace), a crossing bisected; a hit is read from the lit image's copy, faded toward
// the screen's edges and the ray's end. Where it hits, the sky cube's reflection the lighting gave
// (shadeSurface's specularEnv x envBrdf x the material's AO) is traded for the hit's light: the pass
// adds (hit - cube) x envBrdf x AO x its confidence x a fade with roughness, so a miss leaves the
// cube's reflection as it was. A toon surface (no sky reflection in its own light) smooth enough
// gets the whole reflection, the hit's or the cube's. Not the sky, not unlit or emissive surfaces,
// nothing rougher than RAE_SSR_ROUGH_OUT. No temporal accumulation (each frame alone).
const RAE_SSR_ROUGH_FULL: f32 = 0.25;
const RAE_SSR_ROUGH_OUT: f32 = 0.55;
const RAE_SSR_STEPS: i32 = 24;
const RAE_SSR_DISTANCE: f32 = 60.0;
const RAE_SSR_THICKNESS: f32 = 0.6;

// (uv, view depth) of a world point; a view depth near 0 or below is behind the eye
fn reflectProject(p: vec3<f32>) -> vec3<f32> {
  let clip = L.viewProj * vec4<f32>(p, 1.0);
  let ndc = clip.xy / max(clip.w, 0.001);
  return vec3<f32>(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, clip.w);
}

// The scene's view depth under uv (the depth target's point there, through the view-projection);
// the sky: far off
fn reflectSceneDepth(uv: vec2<f32>, dims: vec2<f32>) -> f32 {
  let px = clamp(vec2<i32>(uv * dims), vec2<i32>(0), vec2<i32>(dims) - vec2<i32>(1));
  let d = textureLoad(depthTex, px, 0);
  if (d <= 0.0) { return 1e9; }
  let ndc = vec4<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0);
  let w4 = L.invViewProj * ndc;
  return (L.viewProj * vec4<f32>(w4.xyz / w4.w, 1.0)).w;
}

// The ray's hit: rgb and its confidence (0: none)
fn reflectTrace(origin: vec3<f32>, dir: vec3<f32>, dims: vec2<f32>) -> vec4<f32> {
  var prevT = 0.0;
  var crossT = -1.0;
  for (var k = 1; k <= RAE_SSR_STEPS; k = k + 1) {
    let f = f32(k) / f32(RAE_SSR_STEPS);
    let t = RAE_SSR_DISTANCE * f * f;
    let proj = reflectProject(origin + dir * t);
    if (proj.z <= 0.05) { return vec4<f32>(0.0); }
    if (proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0) { return vec4<f32>(0.0); }
    if (proj.z > reflectSceneDepth(proj.xy, dims) + 0.02) {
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
    let proj = reflectProject(origin + dir * mid);
    if (proj.z > reflectSceneDepth(proj.xy, dims) + 0.02) { hi = mid; } else { lo = mid; }
  }
  let hit = reflectProject(origin + dir * hi);
  let scene = reflectSceneDepth(hit.xy, dims);
  // passed behind something rather than into it: a miss
  if (hit.z - scene > RAE_SSR_THICKNESS * (1.0 + hi * 0.05)) { return vec4<f32>(0.0); }
  let edge = min(min(hit.x, 1.0 - hit.x), min(hit.y, 1.0 - hit.y));
  let edgeFade = smoothstep(0.0, 0.1, edge);
  let lengthFade = 1.0 - smoothstep(RAE_SSR_DISTANCE * 0.6, RAE_SSR_DISTANCE, hi);
  let color = textureSampleLevel(litCopyTex, readSamp, hit.xy, 0.0).rgb;
  return vec4<f32>(color, edgeFade * lengthFade);
}

@fragment
fn fsReflect(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
  let px = vec2<i32>(pos.xy);
  let depth = textureLoad(depthTex, px, 0);
  if (depth <= 0.0) { return vec4<f32>(0.0); }
  let gba = textureLoad(gbaTex, px, 0);
  let mode = gba.w;
  // lit and toon surfaces (not unlit or emissive)
  let isToon = mode > 0.83;
  if (mode > 0.16 && !isToon) { return vec4<f32>(0.0); }
  let gbb = textureLoad(gbbTex, px, 0);
  let rough = clamp(gbb.a, 0.045, 1.0);
  let smoothness = 1.0 - smoothstep(RAE_SSR_ROUGH_FULL, RAE_SSR_ROUGH_OUT, rough);
  if (smoothness <= 0.0) { return vec4<f32>(0.0); }
  let dims = vec2<f32>(textureDimensions(depthTex));
  let uv = (vec2<f32>(px) + vec2<f32>(0.5)) / dims;
  let ndc = vec4<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
  let w4 = L.invViewProj * ndc;
  let wpos = w4.xyz / w4.w;
  let N = octDecode(gba.xy);
  // (the image-based light on: the lighting's reflection is the cube's)
  if (skyIrradianceAt(N).w < 0.5) { return vec4<f32>(0.0); }
  let V = normalize(L.camPos.xyz - wpos);
  let R = reflect(-V, N);
  let NoV = max(dot(N, V), 1e-4);
  let hit = reflectTrace(wpos + N * 0.05, R, dims);
  if (hit.w <= 0.0 && !isToon) { return vec4<f32>(0.0); }
  let gbc = textureLoad(gbcTex, px, 0);
  let metallic = clamp(gbc.z, 0.0, 1.0);
  let f0 = mix(vec3<f32>(0.04), gbb.rgb, metallic);
  let ambF = vec3<f32>(envBrdf(half3(f0), half(rough), half(NoV)));
  let cube = min(textureSampleLevel(envCube, envSamp, R, rough * 4.0).rgb, vec3<f32>(60000.0));
  // A toon surface's light has no sky reflection of its own (shadeSurface's toon light): smooth
  // enough (a painted ground wet in the rain), it gets the whole reflection, the hit's where the
  // ray found something, else the sky cube's
  if (isToon) {
    let seen = mix(cube, min(hit.rgb, vec3<f32>(60000.0)), hit.w);
    return vec4<f32>(seen * ambF * gbc.w * smoothness, 0.0);
  }
  let traded = (min(hit.rgb, vec3<f32>(60000.0)) - cube) * ambF * gbc.w * hit.w * smoothness;
  return vec4<f32>(traded, 0.0);
}
