// The direction a texel of a cube face looks along (lib/SkyCube), as WebGPU's
// cube sampling picks faces: 0 +x, 1 -x, 2 +y, 3 -y, 4 +z, 5 -z, a face's
// texel (0, 0) at its (sc, tc) = (-1, -1) corner (the cube map table every
// API shares). Rae's world is z-up; a cube does not care which way is up.
fn skyCubeDir(face: u32, texel: vec2<u32>, size: u32) -> vec3<f32> {
  let st = (vec2<f32>(texel) + vec2<f32>(0.5)) / f32(size) * 2.0 - vec2<f32>(1.0);
  let sc = st.x;
  let tc = st.y;
  var dir = vec3<f32>(sc, -tc, 1.0);
  if (face == 0u) { dir = vec3<f32>(1.0, -tc, -sc); }
  if (face == 1u) { dir = vec3<f32>(-1.0, -tc, sc); }
  if (face == 2u) { dir = vec3<f32>(sc, 1.0, tc); }
  if (face == 3u) { dir = vec3<f32>(sc, -1.0, -tc); }
  if (face == 5u) { dir = vec3<f32>(-sc, -tc, -1.0); }
  return normalize(dir);
}
