struct CompositeU {
  p0: vec4<f32>,
  p1: vec4<f32>,
  p2: vec4<f32>,
  p3: vec4<f32>,
  // The color lookup table: p4.x its strength (0 none), p4.y its size; p5.xyz and p6.xyz the
  // domain as scale and offset (a display color's place in the table: color * p5 + p6)
  p4: vec4<f32>,
  p5: vec4<f32>,
  p6: vec4<f32>,
};
@group(0) @binding(0) var<uniform> P: CompositeU;
@group(0) @binding(1) var litTex: texture_2d<f32>;
@group(0) @binding(2) var litSamp: sampler;
// The half-size bloom (GbufferBloom, render-perf-8), added before exposure
// with strength P.p2.w; 0 means bloom is off and the texture is not read.
@group(0) @binding(3) var bloomTex: texture_2d<f32>;
// The color lookup table as one strip (lib/ColorLut): size*size wide and size high, blue slice b
// at x from b*size, red along x inside it, green down y. A 1 x 1 placeholder while there is none.
@group(0) @binding(4) var lutTex: texture_2d<f32>;
@vertex
fn vs(@builtin(vertex_index) vi: u32) -> @builtin(position) vec4<f32> {
  var points = array<vec2<f32>, 3>(
    vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));
  return vec4<f32>(points[vi], 0.0, 1.0);
}
// The tone curves and the grading in `half` (the precision prelude): their input is the exposed
// color held under toneTop, where both curves are already at 1, so nothing passes a half float
fn aces(x: half3) -> half3 {
  return clamp((x * (half(2.51) * x + half3(0.03))) / (x * (half(2.43) * x + half3(0.59)) + half3(0.14)),
               half3(0.0), half3(1.0));
}
fn pbrNeutral(color: half3) -> half3 {
  let startCompression = half(0.8 - 0.04);
  let desaturation = half(0.04);
  var c = color;
  let x = min(c.r, min(c.g, c.b));
  var offset = half(0.04);
  if (x < half(0.08)) { offset = x - half(6.25) * x * x; }
  c = c - half3(offset);
  let peak = max(c.r, max(c.g, c.b));
  if (peak < startCompression) { return clamp(c, half3(0.0), half3(1.0)); }
  let d = half(1.0) - startCompression;
  let newPeak = half(1.0) - d * d / (peak + d - startCompression);
  c = c * (newPeak / peak);
  let g = half(1.0) - half(1.0) / (desaturation * (peak - newPeak) + half(1.0));
  return clamp(mix(c, half3(newPeak), g), half3(0.0), half3(1.0));
}
fn luma(c: half3) -> half { return dot(c, half3(0.2126, 0.7152, 0.0722)); }
fn vibrance(c: half3, amount: half) -> half3 {
  let mx = max(c.r, max(c.g, c.b));
  let mn = min(c.r, min(c.g, c.b));
  let w = half(1.0) - (mx - mn);
  return mix(half3(luma(c)), c, half(1.0) + amount * w);
}
// The exposed color's brightest channel at most toneTop, its hue kept (f32 in, `half` out)
const toneTop: f32 = 64.0;
fn toneInput(exposed: vec3<f32>) -> half3 {
  let most = max(exposed.r, max(exposed.g, exposed.b));
  return half3(exposed * min(1.0, toneTop / max(most, 1.0e-6)));
}
// The scene's exposed color at `uv` (the hardware's bilinear read), in half precision: exposure
// brings it near 1, well inside a half float's range (the lit target is held under HDR_TOP)
fn exposedAt(uv: vec2<f32>, exposure: f32) -> half3 {
  let c = hdrFinite(textureSampleLevel(litTex, litSamp, uv, 0.0).rgb) * exposure;
  return half3(min(c, vec3<f32>(30000.0)));
}
// The spatial upscale of the scene to native pixel `pos`: a Catmull-Rom bicubic, sharper than a
// bilinear stretch, in five bilinear reads (its 4x4 texels with the corners left out, each pair of
// middle texels read as one by placing the read between them), a light sharpening, and the result
// kept between the five reads' darkest and brightest so it does not ring. Weights and blending in
// `half` (the precision prelude: f16 with shader-f16, else f32), on the exposed color.
fn upscaled(pos: vec2<f32>) -> vec3<f32> {
  let size = vec2<f32>(textureDimensions(litTex));
  let src = pos * P.p0.y;
  let t1 = floor(src - vec2<f32>(0.5)) + vec2<f32>(0.5);
  let f = half2(src - t1);
  let w0 = f * (half2(-0.5) + f * (half2(1.0) - half2(0.5) * f));
  let w1 = half2(1.0) + f * f * (half2(-2.5) + half2(1.5) * f);
  let w2 = f * (half2(0.5) + f * (half2(2.0) - half2(1.5) * f));
  let w3 = f * f * (half2(-0.5) + half2(0.5) * f);
  let w12 = w1 + w2;
  let inv = vec2<f32>(1.0) / size;
  let uv0 = (t1 - vec2<f32>(1.0)) * inv;
  let uv3 = (t1 + vec2<f32>(2.0)) * inv;
  let uv12 = (t1 + vec2<f32>(w2 / w12)) * inv;
  let e = max(P.p0.x, 1.0e-6);
  let cN = exposedAt(vec2<f32>(uv12.x, uv0.y), e);
  let cW = exposedAt(vec2<f32>(uv0.x, uv12.y), e);
  let cC = exposedAt(uv12, e);
  let cE = exposedAt(vec2<f32>(uv3.x, uv12.y), e);
  let cS = exposedAt(vec2<f32>(uv12.x, uv3.y), e);
  let wN = w12.x * w0.y;
  let wW = w0.x * w12.y;
  let wC = w12.x * w12.y;
  let wE = w3.x * w12.y;
  let wS = w12.x * w3.y;
  var c = (cN * wN + cW * wW + cC * wC + cE * wE + cS * wS) / (wN + wW + wC + wE + wS);
  c = c + (c - cC) * half(upscaleSharpen);
  let low = min(min(min(cN, cW), min(cE, cS)), cC);
  let high = max(max(max(cN, cW), max(cE, cS)), cC);
  return vec3<f32>(clamp(c, low, high)) / e;
}
// How much the upscale sharpens beyond its kernel (0 none)
const upscaleSharpen: f32 = 0.15;
// The scene at native pixel `pos`: the spatial upscale (P.p3.w 1) or the one
// bilinear sample it replaced (0, RAE_UPSCALE=bilinear), or the texel itself
// at full resolution
fn sceneAt(pos: vec2<f32>, uv: vec2<f32>) -> vec3<f32> {
  if (P.p3.w > 0.5 && P.p0.y < 0.999) {
    return upscaled(pos);
  }
  return hdrFinite(textureSampleLevel(litTex, litSamp, uv, 0.0).rgb);
}
// The display encoding the lookup table is made in (sRGB), to and from linear light
fn srgbEncode(l: vec3<f32>) -> vec3<f32> {
  let c = clamp(l, vec3<f32>(0.0), vec3<f32>(1.0));
  return select(1.055 * pow(c, vec3<f32>(1.0 / 2.4)) - 0.055, 12.92 * c, c <= vec3<f32>(0.0031308));
}
fn srgbDecode(s: vec3<f32>) -> vec3<f32> {
  let c = clamp(s, vec3<f32>(0.0), vec3<f32>(1.0));
  return select(pow((c + 0.055) / 1.055, vec3<f32>(2.4)), c / 12.92, c <= vec3<f32>(0.04045));
}
// A display color (sRGB) through the table: a bilinear read in each of the two blue slices round
// it, mixed by blue (the trilinear lookup of a 3D texture). Both reads stay on texel centers of
// their own slice, so a slice never blends into its neighbor.
fn lutLookup(color: vec3<f32>) -> vec3<f32> {
  let size = P.p4.y;
  let last = size - 1.0;
  let uvw = clamp(color * P.p5.xyz + P.p6.xyz, vec3<f32>(0.0), vec3<f32>(1.0));
  let blue = uvw.b * last;
  let slice0 = floor(blue);
  let slice1 = min(slice0 + 1.0, last);
  let x = uvw.r * last + 0.5;
  let y = (uvw.g * last + 0.5) / size;
  let width = size * size;
  let a = textureSampleLevel(lutTex, litSamp, vec2<f32>((slice0 * size + x) / width, y), 0.0).rgb;
  let b = textureSampleLevel(lutTex, litSamp, vec2<f32>((slice1 * size + x) / width, y), 0.0).rgb;
  return mix(a, b, blue - slice0);
}
// The graded display color (gamma 2.2, as the composite writes it) through the lookup table at
// its strength, mixed in linear light
fn applyLut(c: vec3<f32>) -> vec3<f32> {
  if (P.p4.x <= 0.0) {
    return c;
  }
  let linear = pow(c, vec3<f32>(2.2));
  let mapped = srgbDecode(lutLookup(srgbEncode(linear)));
  return pow(mix(linear, mapped, P.p4.x), vec3<f32>(1.0 / 2.2));
}
// The lit target has one mip, so the explicit level 0 samples exactly what
// textureSample would, without derivatives.
fn shade(pos: vec2<f32>, uv: vec2<f32>) -> vec3<f32> {
  var hdr = sceneAt(pos, uv);
  if (P.p2.w > 0.0) {
    hdr = hdr + textureSampleLevel(bloomTex, litSamp, uv, 0.0).rgb * P.p2.w;
  }
  let exposed = toneInput(hdr * P.p0.x);
  var c = aces(exposed);
  if (P.p0.z > 0.5) { c = pbrNeutral(exposed); }
  c = pow(c, half3(1.0 / 2.2));
  c = clamp((c - half3(0.5)) * half(P.p0.w) + half3(0.5), half3(0.0), half3(1.0));
  c = vibrance(c, half(P.p1.x));
  c = mix(half3(luma(c)), c, half(P.p1.y));
  let l = luma(c);
  let sw = half(1.0) - smoothstep(half(0.0), half(0.5), l);
  let hw = smoothstep(half(0.5), half(1.0), l);
  c = c + half3(P.p2.rgb) * (sw * half(P.p1.z)) + half3(P.p3.rgb) * (hw * half(P.p1.w));
  return vec3<f32>(clamp(c, half3(0.0), half3(1.0)));
}
// Anti-aliasing ran before this, at the scene resolution (the antialias pass,
// deferred_antialias.wgsl); the composite only upscales, tone-maps and grades,
// one shade() per native pixel.
@fragment
fn fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
  let dims = vec2<f32>(textureDimensions(litTex));
  let uv = (pos.xy * P.p0.y) / dims;
  return vec4<f32>(applyLut(shade(pos.xy, uv)), 1.0);
}
