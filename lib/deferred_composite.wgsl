struct CompositeU {
  p0: vec4<f32>,
  p1: vec4<f32>,
  p2: vec4<f32>,
  p3: vec4<f32>,
};
@group(0) @binding(0) var<uniform> P: CompositeU;
@group(0) @binding(1) var litTex: texture_2d<f32>;
@group(0) @binding(2) var litSamp: sampler;
// The half-size bloom (GbufferBloom, render-perf-8), added before exposure
// with strength P.p2.w; 0 means bloom is off and the texture is not read.
@group(0) @binding(3) var bloomTex: texture_2d<f32>;
@vertex
fn vs(@builtin(vertex_index) vi: u32) -> @builtin(position) vec4<f32> {
  var points = array<vec2<f32>, 3>(
    vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));
  return vec4<f32>(points[vi], 0.0, 1.0);
}
fn aces(x: vec3<f32>) -> vec3<f32> {
  return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14),
               vec3<f32>(0.0), vec3<f32>(1.0));
}
fn pbrNeutral(color: vec3<f32>) -> vec3<f32> {
  let startCompression = 0.8 - 0.04;
  let desaturation = 0.04;
  var c = color;
  let x = min(c.r, min(c.g, c.b));
  var offset = 0.04;
  if (x < 0.08) { offset = x - 6.25 * x * x; }
  c = c - vec3<f32>(offset);
  let peak = max(c.r, max(c.g, c.b));
  if (peak < startCompression) { return clamp(c, vec3<f32>(0.0), vec3<f32>(1.0)); }
  let d = 1.0 - startCompression;
  let newPeak = 1.0 - d * d / (peak + d - startCompression);
  c = c * (newPeak / peak);
  let g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
  return clamp(mix(c, vec3<f32>(newPeak), g), vec3<f32>(0.0), vec3<f32>(1.0));
}
fn luma(c: vec3<f32>) -> f32 { return dot(c, vec3<f32>(0.2126, 0.7152, 0.0722)); }
fn vibrance(c: vec3<f32>, amount: f32) -> vec3<f32> {
  let mx = max(c.r, max(c.g, c.b));
  let mn = min(c.r, min(c.g, c.b));
  let w = 1.0 - (mx - mn);
  return mix(vec3<f32>(luma(c)), c, 1.0 + amount * w);
}
// The scene's HDR color at texel `p`, clamped into the lit target
fn litAt(p: vec2<i32>, last: vec2<i32>) -> vec3<f32> {
  return hdrFinite(textureLoad(litTex, clamp(p, vec2<i32>(0), last), 0).rgb);
}
// A brightness for finding edges in HDR: luma, squeezed into 0..1 so a bright
// sky does not hide every edge beside it
fn edgeLuma(c: vec3<f32>) -> f32 {
  let l = luma(c);
  return l / (1.0 + l);
}
// How strong an edge is across three texels in a row (a, the middle b, c): 1
// for one clean step, near 0 for a smooth slope or flat ground
fn edgeLength(a: f32, b: f32, c: f32) -> f32 {
  let across = abs(c - a);
  let most = max(abs(b - a), abs(c - b));
  let len = clamp(across / max(most, 1.0 / 4096.0), 0.0, 1.0);
  return len * len;
}
// One tap of the edge-aware kernel: offset `v` from the sample point turned
// into the edge's frame (`dir`) and stretched (`stretch`), a Lanczos-2-like
// weight with its negative lobe `lobe`, cut at `clip`
fn upscaleWeight(v: vec2<f32>, dir: vec2<f32>, stretch: vec2<f32>, lobe: f32, clip: f32) -> f32 {
  var turned = vec2<f32>(v.x * dir.x + v.y * dir.y, v.y * dir.x - v.x * dir.y);
  turned = turned * stretch;
  let d2 = min(dot(turned, turned), clip);
  var wb = 2.0 / 5.0 * d2 - 1.0;
  var wa = lobe * d2 - 1.0;
  wb = wb * wb;
  wa = wa * wa;
  wb = 25.0 / 16.0 * wb - (25.0 / 16.0 - 1.0);
  return wb * wa;
}
// The spatial upscale of the scene to native pixel `pos` (after the ideas of
// AMD's FSR 1 EASU, written new): 12 texels round the sample point, the local
// edge's direction and strength from their brightness, a kernel stretched
// along the edge and sharper across it, a light sharpening against the four
// nearest texels' blend, and the result kept between the four nearest texels'
// darkest and brightest so it does not ring.
fn upscaled(pos: vec2<f32>) -> vec3<f32> {
  let last = vec2<i32>(textureDimensions(litTex)) - vec2<i32>(1);
  let src = pos * P.p0.y - vec2<f32>(0.5);
  let base = floor(src);
  let f = src - base;
  let b = vec2<i32>(base);
  // the 4x4 square round the sample point without its corners
  let cB = litAt(b + vec2<i32>(0, -1), last);
  let cC = litAt(b + vec2<i32>(1, -1), last);
  let cE = litAt(b + vec2<i32>(-1, 0), last);
  let cF = litAt(b + vec2<i32>(0, 0), last);
  let cG = litAt(b + vec2<i32>(1, 0), last);
  let cH = litAt(b + vec2<i32>(2, 0), last);
  let cI = litAt(b + vec2<i32>(-1, 1), last);
  let cJ = litAt(b + vec2<i32>(0, 1), last);
  let cK = litAt(b + vec2<i32>(1, 1), last);
  let cL = litAt(b + vec2<i32>(2, 1), last);
  let cN = litAt(b + vec2<i32>(0, 2), last);
  let cO = litAt(b + vec2<i32>(1, 2), last);
  let lB = edgeLuma(cB);
  let lC = edgeLuma(cC);
  let lE = edgeLuma(cE);
  let lF = edgeLuma(cF);
  let lG = edgeLuma(cG);
  let lH = edgeLuma(cH);
  let lI = edgeLuma(cI);
  let lJ = edgeLuma(cJ);
  let lK = edgeLuma(cK);
  let lL = edgeLuma(cL);
  let lN = edgeLuma(cN);
  let lO = edgeLuma(cO);
  // the edge at each of the four nearest texels, blended by nearness
  let wF = (1.0 - f.x) * (1.0 - f.y);
  let wG = f.x * (1.0 - f.y);
  let wJ = (1.0 - f.x) * f.y;
  let wK = f.x * f.y;
  var dir = vec2<f32>(lG - lE, lJ - lB) * wF;
  dir = dir + vec2<f32>(lH - lF, lK - lC) * wG;
  dir = dir + vec2<f32>(lK - lI, lN - lF) * wJ;
  dir = dir + vec2<f32>(lL - lJ, lO - lG) * wK;
  var len = (edgeLength(lE, lF, lG) + edgeLength(lB, lF, lJ)) * wF;
  len = len + (edgeLength(lF, lG, lH) + edgeLength(lC, lG, lK)) * wG;
  len = len + (edgeLength(lI, lJ, lK) + edgeLength(lF, lJ, lN)) * wJ;
  len = len + (edgeLength(lJ, lK, lL) + edgeLength(lG, lK, lO)) * wK;
  len = len * 0.5;
  len = len * len;
  let dir2 = dot(dir, dir);
  var unit = vec2<f32>(1.0, 0.0);
  if (dir2 > 1.0 / 32768.0) {
    unit = dir * inverseSqrt(dir2);
  }
  let most = max(abs(unit.x), abs(unit.y));
  let square = 1.0 / (most * most);
  let stretch = vec2<f32>(1.0 + (square - 1.0) * len, 1.0 - 0.5 * len);
  let lobe = 0.5 + (1.0 / 4.0 - 0.04 - 0.5) * len;
  let clip = 1.0 / lobe;
  var sum = vec3<f32>(0.0);
  var weights = 0.0;
  var w = upscaleWeight(vec2<f32>(0.0, -1.0) - f, unit, stretch, lobe, clip);
  sum = sum + cB * w; weights = weights + w;
  w = upscaleWeight(vec2<f32>(1.0, -1.0) - f, unit, stretch, lobe, clip);
  sum = sum + cC * w; weights = weights + w;
  w = upscaleWeight(vec2<f32>(-1.0, 0.0) - f, unit, stretch, lobe, clip);
  sum = sum + cE * w; weights = weights + w;
  w = upscaleWeight(vec2<f32>(0.0, 0.0) - f, unit, stretch, lobe, clip);
  sum = sum + cF * w; weights = weights + w;
  w = upscaleWeight(vec2<f32>(1.0, 0.0) - f, unit, stretch, lobe, clip);
  sum = sum + cG * w; weights = weights + w;
  w = upscaleWeight(vec2<f32>(2.0, 0.0) - f, unit, stretch, lobe, clip);
  sum = sum + cH * w; weights = weights + w;
  w = upscaleWeight(vec2<f32>(-1.0, 1.0) - f, unit, stretch, lobe, clip);
  sum = sum + cI * w; weights = weights + w;
  w = upscaleWeight(vec2<f32>(0.0, 1.0) - f, unit, stretch, lobe, clip);
  sum = sum + cJ * w; weights = weights + w;
  w = upscaleWeight(vec2<f32>(1.0, 1.0) - f, unit, stretch, lobe, clip);
  sum = sum + cK * w; weights = weights + w;
  w = upscaleWeight(vec2<f32>(2.0, 1.0) - f, unit, stretch, lobe, clip);
  sum = sum + cL * w; weights = weights + w;
  w = upscaleWeight(vec2<f32>(0.0, 2.0) - f, unit, stretch, lobe, clip);
  sum = sum + cN * w; weights = weights + w;
  w = upscaleWeight(vec2<f32>(1.0, 2.0) - f, unit, stretch, lobe, clip);
  sum = sum + cO * w; weights = weights + w;
  var c = sum / max(weights, 1.0 / 4096.0);
  // a light sharpening against the four nearest texels' blend
  let blend = cF * wF + cG * wG + cJ * wJ + cK * wK;
  c = c + (c - blend) * upscaleSharpen;
  let low = min(min(cF, cG), min(cJ, cK));
  let high = max(max(cF, cG), max(cJ, cK));
  return clamp(c, low, high);
}
// How much the upscale sharpens beyond its kernel (0 none)
const upscaleSharpen: f32 = 0.25;
// The scene at native pixel `pos`: the spatial upscale (P.p3.w 1) or the one
// bilinear sample it replaced (0, RAE_UPSCALE=bilinear), or the texel itself
// at full resolution
fn sceneAt(pos: vec2<f32>, uv: vec2<f32>) -> vec3<f32> {
  if (P.p3.w > 0.5 && P.p0.y < 0.999) {
    return upscaled(pos);
  }
  return hdrFinite(textureSampleLevel(litTex, litSamp, uv, 0.0).rgb);
}
// The lit target has one mip, so the explicit level 0 samples exactly what
// textureSample would, without derivatives.
fn shade(pos: vec2<f32>, uv: vec2<f32>) -> vec3<f32> {
  var hdr = sceneAt(pos, uv);
  if (P.p2.w > 0.0) {
    hdr = hdr + textureSampleLevel(bloomTex, litSamp, uv, 0.0).rgb * P.p2.w;
  }
  let exposed = hdr * P.p0.x;
  var c = aces(exposed);
  if (P.p0.z > 0.5) { c = pbrNeutral(exposed); }
  c = pow(c, vec3<f32>(1.0 / 2.2));
  c = clamp((c - vec3<f32>(0.5)) * P.p0.w + vec3<f32>(0.5), vec3<f32>(0.0), vec3<f32>(1.0));
  c = vibrance(c, P.p1.x);
  c = mix(vec3<f32>(luma(c)), c, P.p1.y);
  let l = luma(c);
  let sw = 1.0 - smoothstep(0.0, 0.5, l);
  let hw = smoothstep(0.5, 1.0, l);
  c = c + P.p2.rgb * (sw * P.p1.z) + P.p3.rgb * (hw * P.p1.w);
  return clamp(c, vec3<f32>(0.0), vec3<f32>(1.0));
}
// Anti-aliasing ran before this, at the scene resolution (the antialias pass,
// deferred_antialias.wgsl); the composite only upscales, tone-maps and grades,
// one shade() per native pixel.
@fragment
fn fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
  let dims = vec2<f32>(textureDimensions(litTex));
  let uv = (pos.xy * P.p0.y) / dims;
  return vec4<f32>(shade(pos.xy, uv), 1.0);
}
