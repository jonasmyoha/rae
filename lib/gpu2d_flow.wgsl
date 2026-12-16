// gpu2d_flow.wgsl — a frame animation blended along precomputed flow (Gpu2dCanvasImage Flow.rae,
// docs/flow-frames.md): one quad that shows the position i + t of a frame sequence, frame A = i and
// B = i + 1. The uniform is the image draw's (gpu2d_image.wgsl: rect, tint, rotation, uv, the
// rounded clip, the saturation), and uImg[9] = (t, the pair's mode, the frame's width and height in
// pixels), uImg[10].x = 1 when the pair has a mask. Mode 0 flow: A sampled where its content comes
// from, uv - t * flow(A to B) / size, B at uv - (1 - t) * flow(B to A) / size, both premultiplied,
// mixed with A's weight (1 - t) m / ((1 - t) m + t (1 - m)), m the mask (0.5 without one): the
// frames themselves at t = 0 and 1. Mode 1 crossfade: no warp, A's weight 1 - t. Mode 2 hold: A.
@group(0) @binding(0) var<uniform> uXform: array<vec4<f32>, 2>;
// uImg[11]: the share of their textures frames A (xy) and B (zw) fill (a compressed frame's is
// padded to whole blocks)
@group(0) @binding(1) var<uniform> uImg: array<vec4<f32>, 12>;
// `uv` (0..1 of the image) in a texture of which the image fills `share` from its top-left (a
// compressed image's texture is whole blocks): kept between the image's edge texels' centers, so
// filtering never reaches the padding, as the clamp sampler keeps an unpadded texture to its edge
fn cornerUv(uv: vec2<f32>, share: vec2<f32>, size: vec2<f32>) -> vec2<f32> {
  if (share.x >= 1.0 && share.y >= 1.0) { return uv; }
  let edge = vec2<f32>(0.5) / size;
  return clamp(uv * share, edge, share - edge);
}

// The clip in its node's own frame (Gpu2dCanvasClip): the design offset from its origin
// taken into the frame by the 2x2, then the rounded box there, so a turned or scaled
// node's corners stay round and the smoothing (fwidth in that frame) is about a pixel
fn clipShapeDistance(posD: vec2<f32>, origin: vec2<f32>, size: vec2<f32>, frame: vec4<f32>, radius: f32) -> f32 {
  let offset = posD - origin;
  let local = vec2<f32>(frame.x * offset.x + frame.y * offset.y, frame.z * offset.x + frame.w * offset.y);
  return sdRoundBoxClip(local - size * 0.5, size * 0.5, radius);
}
fn sdRoundBoxClip(p: vec2<f32>, b: vec2<f32>, r: f32) -> f32 {
  let rr = min(r, min(b.x, b.y));
  let q = abs(p) - b + vec2<f32>(rr, rr);
  return min(max(q.x, q.y), 0.0) + length(max(q, vec2<f32>(0.0, 0.0))) - rr;
}
// frame A (the position's whole part), the sampler, frame B (the next), the flows (rg16float,
// the displacement in frame pixels) A to B and B to A, and the pair's mask (red: RIFE's merge
// weight of A's warp; frame A again, unread, when the pair has none)
@group(0) @binding(2) var frameA: texture_2d<f32>;
@group(0) @binding(3) var samp: sampler;
@group(0) @binding(4) var frameB: texture_2d<f32>;
@group(0) @binding(5) var flowForward: texture_2d<f32>;
@group(0) @binding(6) var flowBackward: texture_2d<f32>;
@group(0) @binding(7) var flowMask: texture_2d<f32>;
struct VsOut {
  @builtin(position) pos: vec4<f32>,
  @location(0) uv: vec2<f32>,
  @location(1) local: vec2<f32>,
  @location(2) posD: vec2<f32>,
};
@vertex
fn vs(@builtin(vertex_index) vi: u32) -> VsOut {
  var corners = array<vec2<f32>, 6>(
    vec2<f32>(0.0,0.0), vec2<f32>(1.0,0.0), vec2<f32>(0.0,1.0),
    vec2<f32>(0.0,1.0), vec2<f32>(1.0,0.0), vec2<f32>(1.0,1.0));
  let c = corners[vi];
  let rect = uImg[0];
  let phys = uXform[0].xy;
  // Rotate the quad about its center (#1003); uv and the rounding SDF stay in
  // the unrotated local frame.
  let local = c * rect.zw;
  let center = rect.zw * 0.5;
  let a = uImg[2].y;
  let ca = cos(a); let sa = sin(a);
  let rel = local - center;
  let rot = vec2<f32>(rel.x * ca - rel.y * sa, rel.x * sa + rel.y * ca);
  let posDesign = rect.xy + center + rot;
  let posPx = posDesign * uXform[0].zw + uXform[1].xy;
  let ndc = vec2<f32>(posPx.x / phys.x * 2.0 - 1.0, 1.0 - posPx.y / phys.y * 2.0);
  var o: VsOut;
  o.pos = vec4<f32>(ndc, 0.0, 1.0);
  let uv = uImg[3];
  o.uv = uv.xy + c * uv.zw;
  o.local = local;
  o.posD = posDesign;
  return o;
}
fn sdRoundBox(p: vec2<f32>, b: vec2<f32>, r: f32) -> f32 {
  let q = abs(p) - b + vec2<f32>(r, r);
  return min(max(q.x, q.y), 0.0) + length(max(q, vec2<f32>(0.0, 0.0))) - r;
}
@fragment
fn fs(in: VsOut) -> @location(0) vec4<f32> {
  let uv = in.uv;
  let t = clamp(uImg[9].x, 0.0, 1.0);
  let mode = uImg[9].y;
  let size = max(uImg[9].zw, vec2<f32>(1.0, 1.0));
  // every texture sampled in uniform control flow; the mode only chooses among the results
  let forward = textureSample(flowForward, samp, uv).xy;
  let backward = textureSample(flowBackward, samp, uv).xy;
  let warped = mode < 0.5;
  let uvA = select(uv, uv - t * forward / size, warped);
  let uvB = select(uv, uv - (1.0 - t) * backward / size, warped);
  let texelA = textureSample(frameA, samp, cornerUv(uvA, uImg[11].xy, vec2<f32>(textureDimensions(frameA))));
  let texelB = textureSample(frameB, samp, cornerUv(uvB, uImg[11].zw, vec2<f32>(textureDimensions(frameB))));
  let maskTexel = textureSample(flowMask, samp, uv);
  let a = vec4<f32>(texelA.rgb * texelA.a, texelA.a);
  let b = vec4<f32>(texelB.rgb * texelB.a, texelB.a);
  var m = 0.5;
  if (uImg[10].x > 0.5) { m = clamp(maskTexel.r, 0.001, 0.999); }
  var weightA = (1.0 - t) * m / max((1.0 - t) * m + t * (1.0 - m), 0.00001);
  if (mode > 0.5) { weightA = 1.0 - t; }
  if (mode > 1.5) { weightA = 1.0; }
  var color = mix(b, a, weightA);
  if (uImg[7].x != 1.0) {
    let luminance = dot(color.rgb, vec3<f32>(0.299, 0.587, 0.114));
    color = vec4<f32>(mix(vec3<f32>(luminance), color.rgb, uImg[7].x), color.a);
  }
  let tint = uImg[1];
  let half = uImg[0].zw * 0.5;
  let d = sdRoundBox(in.local - half, half, uImg[2].x);
  let aa = max(fwidth(d), 0.0001);
  var cov = 1.0 - smoothstep(-aa, aa, d);
  if (uImg[5].y > 0.5) {
    let cd = clipShapeDistance(in.posD, uImg[4].xy, uImg[4].zw, uImg[6], uImg[5].x);
    let caa = max(fwidth(cd), 0.0001);
    cov = cov * (1.0 - smoothstep(-caa, caa, cd));
  }
  let k = tint.a * cov;
  // premultiplied; uImg[7].z 1 additive (alpha 0: the blend adds the color)
  return vec4<f32>(color.rgb * tint.rgb * k, color.a * k * (1.0 - uImg[7].z));
}
