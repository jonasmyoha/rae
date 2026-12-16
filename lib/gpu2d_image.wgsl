// gpu2d_image.wgsl — the 2D image draw (one textured, rounded, tinted quad per
// draw), a Rae asset since #908 (was the C constant G2D_IMG_WGSL). Output is
// premultiplied. uImg = rect, tint (straight, premultiplied here),
// params (radius, rotation about the quad center in radians, tile flag, premultiplied source),
// uv (origin + size), clip (origin in design units, size in its node's units), clip (radius,
// enabled), the clip's frame (uImg[6], Gpu2dCanvasClip), the saturation (uImg[7].x), the mask
// (uImg[7].y its kind, uImg[8] its rect), additive (uImg[7].z 1: the output's alpha 0, so the
// premultiplied blend src + dst * (1 - src.a) adds the color: Gpu2dCanvas canvasSetAdditive) —
// the last two are the rounded clip the box pass has always had (#1003),
// written per draw from the clip active when the image was queued; the clip's
// vec4 ends with the color change (hue turn in radians, brightness less 1;
// 0, 0 none: Gpu2dCanvasImage canvasSetImageColor). A nine-slice (canvasDrawImageKeyNineSlice) is
// one quad: uImg[9] its drawn borders (left, top, right, bottom, in the quad's own units), uImg[10]
// the source's (as fractions of the image); all 0 for any other image, which maps as before.
@group(0) @binding(0) var<uniform> uXform: array<vec4<f32>, 2>;
// uImg[11]: the share of its texture the image fills (xy) and the mask's (zw), 1, 1 unless the
// texture is larger than the image (a compressed one, whole blocks)
// The frame's images, one block each (Gpu2dCanvasImage imageFlushWith): consecutive images on one
// texture are one instanced draw, and each instance reads its own block (the instance index is
// its slot in the frame); uImg is that block, copied at the start of each stage
struct ImageBlock { v: array<vec4<f32>, 12> };
@group(0) @binding(1) var<storage, read> uImgs: array<ImageBlock>;
var<private> uImg: array<vec4<f32>, 12>;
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
@group(0) @binding(2) var tex: texture_2d<f32>;
@group(0) @binding(3) var samp: sampler;
// the mask (Gpu2dCanvasImage canvasSetImageMask): a second image stretched over the rect uImg[8]
// (design units), its alpha (uImg[7].y 1) or luminance (2) letting the image through; 0: none, and
// the image's own texture is bound here unread
@group(0) @binding(4) var maskTex: texture_2d<f32>;
struct VsOut {
  @builtin(position) pos: vec4<f32>,
  @location(0) uv: vec2<f32>,
  @location(1) local: vec2<f32>,
  @location(2) posD: vec2<f32>,
  @location(3) @interpolate(flat) inst: u32,
};
@vertex
fn vs(@builtin(vertex_index) vi: u32, @builtin(instance_index) ii: u32) -> VsOut {
  uImg = uImgs[ii].v;
  var corners = array<vec2<f32>, 6>(
    vec2<f32>(0.0,0.0), vec2<f32>(1.0,0.0), vec2<f32>(0.0,1.0),
    vec2<f32>(0.0,1.0), vec2<f32>(1.0,0.0), vec2<f32>(1.0,1.0));
  let c = corners[vi];
  let rect = uImg[0];
  let phys = uXform[0].xy;
  // Rotate the quad about its center (#1003); uv and the rounding SDF stay in
  // the unrotated local frame.
  // uXform[1].z: pixels the quad grows by on every side (0 in the frame; the glow layer's, see
  // gpu2d_box.wgsl); the uv and the rounding follow local, from -pad to size + pad
  let pad = uXform[1].z / max(uXform[0].z, 0.0001);
  let local = c * (rect.zw + vec2<f32>(2.0 * pad)) - vec2<f32>(pad);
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
  o.uv = uv.xy + local / max(rect.zw, vec2<f32>(0.0001, 0.0001)) * uv.zw;
  o.local = local;
  o.posD = posDesign;
  o.inst = ii;
  return o;
}
// Where `t` (0..size along one axis of the quad) falls in the image (0..1), for a nine-slice whose
// borders are d0, d1 drawn and s0, s1 in the image: the borders keep their size, the middle
// stretches. One quad, so no edge inside it is smoothed and the slices cannot seam. With all four
// 0 it is t / size, the plain mapping.
fn sliceAxis(t: f32, size: f32, d0: f32, d1: f32, s0: f32, s1: f32) -> f32 {
  let middle = max(size - d0 - d1, 0.0001);
  let inFirst = t / max(d0, 0.0001) * s0;
  let inLast = 1.0 - s1 + (t - (size - d1)) / max(d1, 0.0001) * s1;
  let inMiddle = s0 + (t - d0) / middle * (1.0 - s0 - s1);
  return select(select(inMiddle, inLast, t > size - d1), inFirst, t < d0);
}
fn sdRoundBox(p: vec2<f32>, b: vec2<f32>, r: f32) -> f32 {
  let q = abs(p) - b + vec2<f32>(r, r);
  return min(max(q.x, q.y), 0.0) + length(max(q, vec2<f32>(0.0, 0.0))) - r;
}
// The color turned about the gray axis by `angle` (Pixi's ColorMatrixFilter.hue) and scaled by
// `brightness`, held to 0..1; the same as Gpu2dCanvasImage imageColorOf. Linear in rgb, so it
// applies to a premultiplied color as well.
fn imageColor(rgb: vec3<f32>, angle: f32, brightness: f32) -> vec3<f32> {
  let c = cos(angle);
  let s = sin(angle);
  let third = 1.0 / 3.0;
  let rootThird = sqrt(third);
  let same = c + (1.0 - c) * third;
  let ahead = third * (1.0 - c) - rootThird * s;
  let behind = third * (1.0 - c) + rootThird * s;
  let turned = vec3<f32>(
    rgb.r * same + rgb.g * ahead + rgb.b * behind,
    rgb.r * behind + rgb.g * same + rgb.b * ahead,
    rgb.r * ahead + rgb.g * behind + rgb.b * same);
  return clamp(turned * brightness, vec3<f32>(0.0), vec3<f32>(1.0));
}
@fragment
fn fs(in: VsOut) -> @location(0) vec4<f32> {
  uImg = uImgs[in.inst].v;
  // A tiled draw (params.z) repeats the source: uv beyond 1 wraps, which the
  // clamp sampler alone would not do (no mips, so the derivative seam is moot).
  var uv = in.uv;
  // a nine-slice: the uv window's 0..1 through its borders (uImg[9], uImg[10])
  let drawn = uImg[9];
  let source = uImg[10];
  let sliced = vec2<f32>(
    sliceAxis(in.local.x, uImg[0].z, drawn.x, drawn.z, source.x, source.z),
    sliceAxis(in.local.y, uImg[0].w, drawn.y, drawn.w, source.y, source.w));
  let isSlice = drawn.x + drawn.y + drawn.z + drawn.w > 0.0;
  uv = select(uv, uImg[3].xy + sliced * uImg[3].zw, isSlice);
  if (uImg[2].z > 0.5) { uv = fract(uv); }
  var texel = textureSample(tex, samp, cornerUv(uv, uImg[11].xy, vec2<f32>(textureDimensions(tex))));
  if (uImg[5].z != 0.0 || uImg[5].w != 0.0) {
    texel = vec4<f32>(imageColor(texel.rgb, uImg[5].z, 1.0 + uImg[5].w), texel.a);
  }
  // the saturation of the node's subtree (uImg[7].x: 1 unchanged, 0 grey): each channel mixed
  // toward the BT.601 luminance, the same for a premultiplied source, alpha kept
  if (uImg[7].x != 1.0) {
    let luminance = dot(texel.rgb, vec3<f32>(0.299, 0.587, 0.114));
    texel = vec4<f32>(mix(vec3<f32>(luminance), texel.rgb, uImg[7].x), texel.a);
  }
  // sampled in uniform control flow (as fwidth below), used only with a mask
  let maskUv = (in.posD - uImg[8].xy) / max(uImg[8].zw, vec2<f32>(0.0001, 0.0001));
  let maskTexel = textureSample(maskTex, samp, cornerUv(clamp(maskUv, vec2<f32>(0.0), vec2<f32>(1.0)), uImg[11].zw, vec2<f32>(textureDimensions(maskTex))));
  let tint = uImg[1];
  let half = uImg[0].zw * 0.5;
  let rad = uImg[2].x;
  let d = sdRoundBox(in.local - half, half, rad);
  let aa = max(fwidth(d), 0.0001);
  var cov = 1.0 - smoothstep(-aa, aa, d);
  if (uImg[5].y > 0.5) {  // rounded clip coverage (#1003)
    let cd = clipShapeDistance(in.posD, uImg[4].xy, uImg[4].zw, uImg[6], uImg[5].x);
    let caa = max(fwidth(cd), 0.0001);
    cov = cov * (1.0 - smoothstep(-caa, caa, cd));
  }
  if (uImg[7].y > 0.5) {
    let inside = all(maskUv >= vec2<f32>(0.0)) && all(maskUv <= vec2<f32>(1.0));
    var through = maskTexel.a;
    if (uImg[7].y > 1.5) {
      through = dot(maskTexel.rgb, vec3<f32>(0.299, 0.587, 0.114)) * maskTexel.a;
    }
    cov = cov * select(0.0, through, inside);
  }
  // A source that is premultiplied already (uImg[2].w: a cached drawing, Gpu2dCanvasCache)
  if (uImg[2].w > 0.5) {
    let k = tint.a * cov;
    return vec4<f32>(texel.rgb * tint.rgb * k, texel.a * k * (1.0 - uImg[7].z));
  }
  let a = texel.a * tint.a * cov;
  return vec4<f32>(texel.rgb * tint.rgb * a, a * (1.0 - uImg[7].z));  // premultiplied
}
