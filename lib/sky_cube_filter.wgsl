// The sky cube's rougher levels (lib/SkyCube): level k is level k - 1 blurred
// by the spread that brings it to roughness k / 4's (the lighting reads level
// roughness x 4: deferred_shade.wgsl). The spread of a roughness is taken as
// its GGX width (alpha = roughness squared, in radians round the reflected
// ray), and as blurs add in squares, each level adds the square root of the
// difference. A disc of points round the texel's direction out to twice the
// spread, weighted as a Gaussian, read from the level above with the cube's
// own filtering (seamless across faces). Composed after sky_cube_dir.wgsl.
@group(0) @binding(0) var cubeAbove: texture_cube<f32>;
@group(0) @binding(1) var cubeSamp: sampler;
@group(0) @binding(2) var cubeLevel: texture_storage_2d_array<rgba16float, write>;
const skyCubeSamples: i32 = 48;
// The first level's size (lib/SkyCube skyCubeSize)
const skyCubeSize: f32 = 64.0;

// The level a size is: 0 the first, each half the one above
fn skyCubeLevel(size: u32) -> f32 {
  return round(log2(skyCubeSize / f32(size)));
}

// The spread (radians) level `level` adds to the one above it
fn skyCubeSpread(level: f32) -> f32 {
  let now = (level / 4.0) * (level / 4.0);
  let above = ((level - 1.0) / 4.0) * ((level - 1.0) / 4.0);
  return sqrt(max(now * now - above * above, 1e-6));
}

@compute @workgroup_size(8, 8, 1)
fn filterLevel(@builtin(global_invocation_id) id: vec3<u32>) {
  let size = textureDimensions(cubeLevel).x;
  if (id.x >= size || id.y >= size || id.z >= 6u) { return; }
  let n = skyCubeDir(id.z, id.xy, size);
  var helper = vec3<f32>(0.0, 0.0, 1.0);
  if (abs(n.z) > 0.9) { helper = vec3<f32>(1.0, 0.0, 0.0); }
  let t = normalize(cross(helper, n));
  let b = cross(n, t);
  let spread = skyCubeSpread(skyCubeLevel(size));
  var sum = vec3<f32>(0.0);
  var weight = 0.0;
  for (var i = 0; i < skyCubeSamples; i = i + 1) {
    let rho = 2.0 * spread * sqrt((f32(i) + 0.5) / f32(skyCubeSamples));
    let phi = f32(i) * 2.39996323;
    let w = exp(-0.5 * (rho / spread) * (rho / spread));
    let d = n * cos(rho) + (t * cos(phi) + b * sin(phi)) * sin(rho);
    sum = sum + textureSampleLevel(cubeAbove, cubeSamp, d, 0.0).rgb * w;
    weight = weight + w;
  }
  textureStore(cubeLevel, id.xy, id.z, vec4<f32>(sum / max(weight, 1e-6), 1.0));
}
