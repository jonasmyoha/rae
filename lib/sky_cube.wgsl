// The sky cube's first level (lib/SkyCube): the sky as a surface reflects it,
// toward every texel's direction. The sky model (sky_hosek.wgsl) with the
// night sky, without the sun's and the moons' discs (the sun's highlight is
// the direct light's, and a disc in a 64-texel face would be a blot), the
// clouds over it: the baked ones where the frame has them (cloud_baked_read.wgsl,
// lib/CloudBake), else the 2D layer with the same cover and wind (the marched
// clouds are a screen-space picture, with nothing to read along a direction);
// the ground's light below the horizon. Composed after precision_f32.wgsl,
// reads_single.wgsl, sky_hosek.wgsl, deferred_uniforms.wgsl,
// cloud_baked_read.wgsl and sky_cube_dir.wgsl.
@group(0) @binding(0) var<uniform> L: LightU;
// the baked clouds' map (lib/CloudBake), or any 2D texture when there is none
@group(0) @binding(1) var cloudSlabTex: texture_2d<f32>;
@group(0) @binding(2) var readSamp: sampler;
@group(0) @binding(3) var cubeLevel: texture_storage_2d_array<rgba16float, write>;
const PI = 3.14159265;

// The sky's own light toward `dir` (the models are fitted above the horizon:
// a ray under it reads the horizon's), exposed, faded with the daylight
fn skyCubeClear(dir: vec3<f32>, toSun: vec3<f32>) -> vec3<f32> {
  let kind = L.skyParams.x;
  let up = normalize(vec3<f32>(dir.x, dir.y, max(dir.z, 0.02)));
  var c = L.clearColor.rgb;
  if (kind > 1.5 && kind < 2.5) { c = skyProcedural(up, toSun, L.skyParams.y) * L.camPos.w; }
  if (kind > 2.5 && kind < 3.5) { c = skyStylized(up, toSun); }
  if (kind > 3.5) { c = skyHosek(up, toSun) * L.camPos.w; }
  return c * L.skyParams.z;
}

// The sky reflected toward `dir`, the clouds over it, the ground below
fn skyCubeRadiance(dir: vec3<f32>) -> vec3<f32> {
  let kind = L.skyParams.x;
  var toSun = normalize(-L.sunDir.xyz);
  if (dot(L.skySun.xyz, L.skySun.xyz) > 0.25) { toSun = normalize(L.skySun.xyz); }
  let clearSky = skyCubeClear(dir, toSun);
  var c = clearSky;
  if (kind > 1.5) {
    let night = 1.0 - clamp(L.skyParams.z, 0.0, 1.0);
    let height = clamp(dir.z, 0.0, 1.0);
    let nightSky = mix(vec3<f32>(400.0, 560.0, 1000.0), vec3<f32>(120.0, 200.0, 520.0), height)
      * (0.35 + 2.4 * L.night.x) * L.camPos.w;
    c = c + nightSky * night;
    let cover = clamp(L.clouds.x, 0.0, 1.0);
    if (L.clouds.w > 1.5 && L.cloudOptions.z > 0.5) {
      let baked = cloudBakedAt(dir);
      c = c * (1.0 - baked.w) + baked.rgb;
    } else if (L.clouds.w > 0.5) {
      let cloud = skyClouds(dir, clearSky, toSun);
      c = mix(c, cloud.rgb, cloud.w);
    } else {
      c = c * (1.0 - 0.5 * cover);
    }
  }
  return mix(L.ambGround.rgb, c, smoothstep(-0.08, 0.03, dir.z));
}

@compute @workgroup_size(8, 8, 1)
fn drawLevel(@builtin(global_invocation_id) id: vec3<u32>) {
  let size = textureDimensions(cubeLevel).x;
  if (id.x >= size || id.y >= size || id.z >= 6u) { return; }
  let dir = skyCubeDir(id.z, id.xy, size);
  // only finite light goes in: one NaN texel would spread through the filtered
  // levels to every rough surface, and the bloom would carry it over the frame
  let raw = skyCubeRadiance(dir);
  let finite = (raw == raw) & (abs(raw) < vec3<f32>(1e30));
  let c = clamp(select(vec3<f32>(0.0), raw, finite), vec3<f32>(0.0), vec3<f32>(60000.0));
  textureStore(cubeLevel, id.xy, id.z, vec4<f32>(c, 1.0));
}
