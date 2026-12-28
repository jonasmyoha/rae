// 162: a lit cube (hosted/GpuList): each vertex its position and its face's normal; the light
// comes from above and in front, a little from the right, and every face has a color of its own.
struct Uniforms {
  mvp: mat4x4<f32>,
  model: mat4x4<f32>,
};

@group(0) @binding(0) var<uniform> uniforms: Uniforms;

struct VertexOut {
  @builtin(position) position: vec4<f32>,
  @location(0) normal: vec3<f32>,
  @location(1) face: vec3<f32>,
};

@vertex
fn vs(@location(0) position: vec3<f32>, @location(1) normal: vec3<f32>) -> VertexOut {
  var out: VertexOut;
  out.position = uniforms.mvp * vec4<f32>(position, 1.0);
  out.normal = (uniforms.model * vec4<f32>(normal, 0.0)).xyz;
  out.face = abs(normal);
  return out;
}

@fragment
fn fs(in: VertexOut) -> @location(0) vec4<f32> {
  let normal: vec3<f32> = normalize(in.normal);
  let light: vec3<f32> = normalize(vec3<f32>(0.35, -0.6, 0.75));
  let base: vec3<f32> = vec3<f32>(0.22, 0.32, 0.5) + in.face * vec3<f32>(0.75, 0.45, 0.3);
  let lit: f32 = 0.22 + 0.78 * max(dot(normal, light), 0.0);
  return vec4<f32>(base * lit, 1.0);
}
