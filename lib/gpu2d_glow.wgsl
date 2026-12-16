// gpu2d_glow.wgsl — the 2D canvas's glow halo (lib/Gpu2dCanvasGlow.rae): the blurred glow layer added
// over the whole frame. One full-screen triangle in the frame's pass; the output is the layer's
// (premultiplied) color times the intensity with alpha 0, so the canvas's premultiplied blend
// (src + dst * (1 - src.a)) adds it. Only a bilinear read a pixel: the general image shader's
// rounding, clip, mask and nine-slice work over every pixel of a phone's screen cost a Mali-G57 more
// than the rest of the glow together.
@group(0) @binding(0) var<uniform> u: vec4<f32>;  // x: the intensity
@group(0) @binding(1) var src: texture_2d<f32>;
@group(0) @binding(2) var samp: sampler;
struct VsOut {
  @builtin(position) pos: vec4<f32>,
  @location(0) uv: vec2<f32>,
};
@vertex
fn vs(@builtin(vertex_index) vi: u32) -> VsOut {
  let p = vec2<f32>(f32((vi << 1u) & 2u), f32(vi & 2u));
  var o: VsOut;
  o.pos = vec4<f32>(p * 2.0 - 1.0, 0.0, 1.0);
  o.uv = vec2<f32>(p.x, 1.0 - p.y);
  return o;
}
@fragment
fn fs(in: VsOut) -> @location(0) vec4<f32> {
  let c = textureSample(src, samp, in.uv);
  return vec4<f32>(c.rgb * u.x, 0.0);
}
