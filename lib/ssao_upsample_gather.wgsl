// ssao_upsample.wgsl's ssaoAt with the AO's four half texels read in one textureGather (the AO
// is r8unorm, so it can be gathered; its half depth is rg32float, which a sampler cannot read on
// every device, so its four texels are still read one at a time). The same weights and the same
// clamp at the edges (a clamp-to-edge sampler repeats the edge texel as the clamp did). The
// includer declares `aoTex`, `aoDepthTex` and `readSamp` (a clamp-to-edge sampler).
fn ssaoAtGathered(px: vec2<i32>, depth: f32) -> f32 {
  let dims = vec2<i32>(textureDimensions(aoTex));
  let halfPos = (vec2<f32>(px) + vec2<f32>(0.5)) * 0.5 - vec2<f32>(0.5);
  let halfBase = vec2<i32>(floor(halfPos));
  let halfFrac = halfPos - floor(halfPos);
  // the gather at the corner the four texels share: x is (0, 1), y (1, 1), z (1, 0), w (0, 0)
  let corner = (vec2<f32>(halfBase) + vec2<f32>(1.0)) / vec2<f32>(dims);
  let ao4 = textureGather(0, aoTex, readSamp, corner);
  let last = dims - vec2<i32>(1);
  let d00 = textureLoad(aoDepthTex, clamp(halfBase, vec2<i32>(0), last), 0).x;
  let d10 = textureLoad(aoDepthTex, clamp(halfBase + vec2<i32>(1, 0), vec2<i32>(0), last), 0).x;
  let d01 = textureLoad(aoDepthTex, clamp(halfBase + vec2<i32>(0, 1), vec2<i32>(0), last), 0).x;
  let d11 = textureLoad(aoDepthTex, clamp(halfBase + vec2<i32>(1, 1), vec2<i32>(0), last), 0).x;
  let d4 = vec4<f32>(d01, d11, d10, d00);
  let fx = halfFrac.x;
  let fy = halfFrac.y;
  let bilinear = vec4<f32>((1.0 - fx) * fy, fx * fy, fx * (1.0 - fy), (1.0 - fx) * (1.0 - fy));
  let near = vec4<f32>(1.0) / (vec4<f32>(1.0) + abs(d4 - vec4<f32>(depth)) / depth * 40.0);
  let w = select(vec4<f32>(0.0), (bilinear + vec4<f32>(1e-3)) * near, d4 > vec4<f32>(0.0));
  let total = dot(w, vec4<f32>(1.0));
  if (total > 0.0) { return dot(ao4, w) / total; }
  return 1.0;
}
