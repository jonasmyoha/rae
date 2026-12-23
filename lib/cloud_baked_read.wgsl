// The baked clouds' map read along a direction, shared by the lighting pass (deferred_light.wgsl:
// the sky behind everything) and the sky cube (sky_cube.wgsl: the sky reflected). The file that
// composes it declares `L`, `cloudSlabTex` (the map) and `readSamp`, and a reads prelude
// (reads_gathered.wgsl or reads_single.wgsl) says whether the map is read four texels at a time.
// The baked clouds (lib/CloudBake; the map's two halves side by side in
// cloudSlabTex) along `dir`: each half is looked up at the point of the clouds'
// plane the ray meets, carried back by the wind to where it was as the half
// was baked, as seen from the eye it was baked from. So the clouds drift, and
// stand still as the eye moves, between two bakes.
fn cloudMapHalf(uv: vec2<f32>, part: i32) -> vec4<f32> {
  let side = textureDimensions(cloudSlabTex, 0).y;
  let at = uv * f32(side) - 0.5;
  let cell = clamp(vec2<i32>(floor(at)), vec2<i32>(0), vec2<i32>(i32(side) - 2));
  let f = clamp(at - vec2<f32>(cell), vec2<f32>(0.0), vec2<f32>(1.0));
  if (gatherReads) {
    // the same four texels' blend in one bilinear read (the map is rgba16float, filterable): the
    // read sits f past the cell's texel, never past the half's last texel, so never in the other half
    let mapSize = vec2<f32>(textureDimensions(cloudSlabTex, 0));
    let texelAt = vec2<f32>(cell + vec2<i32>(part * i32(side), 0)) + vec2<f32>(0.5) + f;
    return textureSampleLevel(cloudSlabTex, readSamp, texelAt / mapSize, 0.0);
  }
  let corner = cell + vec2<i32>(part * i32(side), 0);
  // the blend in `half` (the precision prelude): the map holds 16-bit floats and a blend never
  // passes its brightest corner
  let a = half4(textureLoad(cloudSlabTex, corner, 0));
  let b = half4(textureLoad(cloudSlabTex, corner + vec2<i32>(1, 0), 0));
  let c = half4(textureLoad(cloudSlabTex, corner + vec2<i32>(0, 1), 0));
  let d = half4(textureLoad(cloudSlabTex, corner + vec2<i32>(1, 1), 0));
  let hf = half2(f);
  return vec4<f32>(mix(mix(a, b, hf.x), mix(c, d, hf.x), hf.y));
}
fn cloudBakedHalf(dir: vec3<f32>, part: i32) -> vec4<f32> {
  let eyeThen = L.cloudBake[part];
  let base = max(L.cloudBake[2][part], 100.0);
  let drift = (L.clouds.z - eyeThen.w) * 1600.0 * max(L.cloudShape.w, 0.1);
  let plane = L.camPos.xyz + dir * max((base - L.camPos.z) / dir.z, 0.0);
  let was = vec3<f32>(plane.xy + vec2<f32>(drift, drift * 0.35), max(base, plane.z)) - eyeThen.xyz;
  if (was.z <= 0.0) { return vec4<f32>(0.0); }
  // its light as exposed now (it was exposed as the bake began)
  let baked = cloudMapHalf(cloudMapUv(normalize(was)), part);
  return vec4<f32>(baked.rgb * L.cloudBake[3][part], baked.w);
}
fn cloudBakedAt(dir: vec3<f32>) -> vec4<f32> {
  if (dir.z <= 0.005 || L.cloudBake[2].z <= 0.0) { return vec4<f32>(0.0); }
  let second = L.cloudOptions.w;
  var c = vec4<f32>(0.0);
  if (second < 0.999) { c = c + cloudBakedHalf(dir, 0) * (1.0 - second); }
  if (second > 0.001) { c = c + cloudBakedHalf(dir, 1) * second; }
  return c * L.cloudBake[2].z;
}
