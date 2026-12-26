// Hi-Z occlusion culling of instance batches (lib/HiZCull.rae): each instance a batch uploaded
// into the draws buffer is tested against the last frame's depth pyramid (a MIN chain: with the
// renderer's reverse Z, the farthest depth of each texel's area) through the view-projection
// that depth was drawn with. An instance whose mesh sphere's nearest point is behind the farthest
// depth over its whole screen rectangle is hidden; the rest are copied, packed, into the batch's
// survivors' range and counted into its DrawIndexedIndirect instance count. Anything the last
// frame could not judge (behind its camera, off its screen) is kept.

// The DrawU record (gbuffer_static_surface.wgsl), as 11 vec4: the model's columns first
struct Draw { v: array<vec4<f32>, 11> };
// A batch: its records' first slot and count, its survivors' first slot, its five indirect words'
// index; its mesh's bounding sphere (center, radius) in mesh units
struct Job { counts: vec4<u32>, sphere: vec4<f32> };
struct CullU {
  viewProj: mat4x4<f32>,
  // the pyramid's level 0 size, its levels, how much larger the spheres are tested
  size: vec4<f32>,
  // x: metres more on every sphere
  more: vec4<f32>,
};
@group(0) @binding(0) var<uniform> U: CullU;
@group(0) @binding(1) var<storage, read_write> draws: array<Draw>;
@group(0) @binding(2) var<storage, read> jobs: array<Job>;
@group(0) @binding(3) var<storage, read_write> args: array<atomic<u32>>;
@group(0) @binding(4) var pyramid: texture_2d<f32>;

fn hizSees(center: vec3<f32>, radius: f32) -> bool {
  var low = vec2<f32>(1e9);
  var high = vec2<f32>(-1e9);
  var nearest = 0.0;
  for (var corner = 0u; corner < 8u; corner = corner + 1u) {
    let side = vec3<f32>(
      select(-1.0, 1.0, (corner & 1u) != 0u),
      select(-1.0, 1.0, (corner & 2u) != 0u),
      select(-1.0, 1.0, (corner & 4u) != 0u));
    let clip = U.viewProj * vec4<f32>(center + side * radius, 1.0);
    // a corner at or behind the last camera: it cannot judge
    if (clip.w <= 1e-4) {
      return true;
    }
    let ndc = clip.xyz / clip.w;
    let uv = vec2<f32>(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    low = min(low, uv);
    high = max(high, uv);
    nearest = max(nearest, ndc.z);
  }
  // off the last frame's screen, or reaching the near plane: kept
  if (high.x < 0.0 || high.y < 0.0 || low.x > 1.0 || low.y > 1.0 || nearest >= 1.0) {
    return true;
  }
  low = clamp(low, vec2<f32>(0.0), vec2<f32>(1.0));
  high = clamp(high, vec2<f32>(0.0), vec2<f32>(1.0));
  let texels = (high - low) * U.size.xy;
  let levels = i32(U.size.z);
  // the level where the rectangle is at most one texel across, so four texels cover it
  let level = clamp(i32(ceil(log2(max(max(texels.x, texels.y), 1.0)))), 0, levels - 1);
  let dims = vec2<i32>(textureDimensions(pyramid, level));
  let last = dims - vec2<i32>(1);
  let a = clamp(vec2<i32>(low * vec2<f32>(dims)), vec2<i32>(0), last);
  let b = clamp(vec2<i32>(high * vec2<f32>(dims)), vec2<i32>(0), last);
  let farthest = min(
    min(textureLoad(pyramid, a, level).r, textureLoad(pyramid, vec2<i32>(b.x, a.y), level).r),
    min(textureLoad(pyramid, vec2<i32>(a.x, b.y), level).r, textureLoad(pyramid, b, level).r));
  // reverse Z: nearer is larger. Seen when its nearest point is not behind the farthest depth
  return nearest >= farthest;
}

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) id: vec3<u32>) {
  let job = jobs[id.y];
  if (id.x >= job.counts.y) {
    return;
  }
  let record = draws[job.counts.x + id.x];
  let model = mat4x4<f32>(record.v[0], record.v[1], record.v[2], record.v[3]);
  let center = (model * vec4<f32>(job.sphere.xyz, 1.0)).xyz;
  let scale = max(length(record.v[0].xyz), max(length(record.v[1].xyz), length(record.v[2].xyz)));
  // (a swaying instance, its record's sway [43] above 0, leans with the wind: its sphere a
  // little larger again)
  let sway = select(1.0, 1.15, record.v[10].w > 0.0);
  let radius = job.sphere.w * scale * U.size.w * sway + U.more.x;
  if (hizSees(center, radius)) {
    let slot = atomicAdd(&args[job.counts.w * 5u + 1u], 1u);
    draws[job.counts.z + slot] = record;
  }
}
