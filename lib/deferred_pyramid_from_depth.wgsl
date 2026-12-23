// The depth pyramid (GbufferPasses buildDepthPyramid): a MIN chain, each texel the least of the
// four under it: with the renderer's reverse Z the farthest depth of its area, what the Hi-Z
// occlusion culling (lib/hiz_cull.wgsl) tests against.
@group(0) @binding(0) var srcTex: texture_depth_2d;
// For the gather of the four depths (gatherReads: reads_gathered.wgsl), clamp-to-edge
@group(0) @binding(1) var readSamp: sampler;
@vertex
fn vs(@builtin(vertex_index) vi: u32) -> @builtin(position) vec4<f32> {
  var points = array<vec2<f32>, 3>(
    vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));
  return vec4<f32>(points[vi], 0.0, 1.0);
}
@fragment
fn fs(@builtin(position) pos: vec4<f32>) -> @location(0) f32 {
  let px = vec2<i32>(pos.xy) * 2;
  let dim = vec2<i32>(textureDimensions(srcTex, 0)) - vec2<i32>(1);
  if (gatherReads) {
    // the four depths in one gather at the corner they share; the sampler clamps to the edge as
    // min() did for an odd size's last texel
    let corner = vec2<f32>(px + vec2<i32>(1)) / vec2<f32>(textureDimensions(srcTex, 0));
    let four = textureGather(srcTex, readSamp, corner);
    return min(min(four.x, four.y), min(four.z, four.w));
  }
  let a = textureLoad(srcTex, min(px,                  dim), 0);
  let b = textureLoad(srcTex, min(px + vec2<i32>(1,0), dim), 0);
  let c = textureLoad(srcTex, min(px + vec2<i32>(0,1), dim), 0);
  let d = textureLoad(srcTex, min(px + vec2<i32>(1,1), dim), 0);
  return min(min(a, b), min(c, d));
}
