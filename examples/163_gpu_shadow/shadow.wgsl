// 163: a cube over a checked ground, lit by the sun, with its shadow (hosted/GpuList). Two passes a
// frame: the first draws the cube's depth seen from the sun into a shadow map (an RGBA8 texture,
// the depth packed into its four channels, with a depth texture of its size); the second draws the
// scene, each point of the ground looked up in that map (3 x 3 texels) to know whether the sun
// sees it. The ground's checks are a texture of the guest's, sampled with a repeating sampler.
struct Uniforms {
  camera: mat4x4<f32>,
  light: mat4x4<f32>,
  model: mat4x4<f32>,
  // the color; w 1: the ground's texture times it
  tint: vec4<f32>,
};

@group(0) @binding(0) var<uniform> uniforms: Uniforms;
@group(0) @binding(1) var groundTexture: texture_2d<f32>;
@group(0) @binding(2) var groundSampler: sampler;
@group(0) @binding(3) var shadowMap: texture_2d<f32>;

const sun: vec3<f32> = vec3<f32>(0.45, -0.3, 0.84);

fn packDepth(depth: f32) -> vec4<f32> {
  var bits: vec4<f32> = fract(depth * vec4<f32>(1.0, 255.0, 65025.0, 16581375.0));
  bits = bits - bits.yzww * vec4<f32>(1.0 / 255.0, 1.0 / 255.0, 1.0 / 255.0, 0.0);
  return bits;
}

fn unpackDepth(bits: vec4<f32>) -> f32 {
  return dot(bits, vec4<f32>(1.0, 1.0 / 255.0, 1.0 / 65025.0, 1.0 / 16581375.0));
}

struct ShadowOut {
  @builtin(position) position: vec4<f32>,
};

@vertex
fn vsShadow(@location(0) position: vec3<f32>) -> ShadowOut {
  var out: ShadowOut;
  out.position = uniforms.light * uniforms.model * vec4<f32>(position, 1.0);
  return out;
}

@fragment
fn fsShadow(in: ShadowOut) -> @location(0) vec4<f32> {
  return packDepth(in.position.z);
}

struct SceneOut {
  @builtin(position) position: vec4<f32>,
  @location(0) normal: vec3<f32>,
  @location(1) uv: vec2<f32>,
  @location(2) fromSun: vec4<f32>,
};

@vertex
fn vs(
  @location(0) position: vec3<f32>,
  @location(1) normal: vec3<f32>,
  @location(2) uv: vec2<f32>,
) -> SceneOut {
  let world: vec4<f32> = uniforms.model * vec4<f32>(position, 1.0);
  var out: SceneOut;
  out.position = uniforms.camera * world;
  out.normal = (uniforms.model * vec4<f32>(normal, 0.0)).xyz;
  out.uv = uv;
  out.fromSun = uniforms.light * world;
  return out;
}

// How much of the sun reaches a point: 1 lit, 0 in shadow, between at a shadow's edge
fn sunlight(fromSun: vec4<f32>) -> f32 {
  let place: vec3<f32> = fromSun.xyz / fromSun.w;
  let uv: vec2<f32> = vec2<f32>(place.x * 0.5 + 0.5, 0.5 - place.y * 0.5);
  if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
    return 1.0;
  }
  let size: vec2<i32> = vec2<i32>(textureDimensions(shadowMap));
  let texel: vec2<i32> = vec2<i32>(uv * vec2<f32>(size));
  var lit: f32 = 0.0;
  for (var dy: i32 = -1; dy <= 1; dy = dy + 1) {
    for (var dx: i32 = -1; dx <= 1; dx = dx + 1) {
      let at: vec2<i32> = clamp(texel + vec2<i32>(dx, dy), vec2<i32>(0), size - vec2<i32>(1));
      let nearest: f32 = unpackDepth(textureLoad(shadowMap, at, 0));
      if (place.z - 0.004 <= nearest) {
        lit = lit + 1.0;
      }
    }
  }
  return lit / 9.0;
}

@fragment
fn fs(in: SceneOut) -> @location(0) vec4<f32> {
  let normal: vec3<f32> = normalize(in.normal);
  var base: vec3<f32> = uniforms.tint.xyz;
  if (uniforms.tint.w > 0.5) {
    base = base * textureSample(groundTexture, groundSampler, in.uv).xyz;
  }
  let direct: f32 = max(dot(normal, normalize(sun)), 0.0) * sunlight(in.fromSun);
  return vec4<f32>(base * (0.25 + 0.75 * direct), 1.0);
}
