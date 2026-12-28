// The impostor bake (lib/ImpostorBake.rae, docs/tree-lod-design.md §2.2):
// a prop's mesh parts drawn into every view cell of its atlas layer at once.
// Each part is one instanced draw of views x views instances; the instance
// is the view, and the vertex is placed in that view's cell of the layer
// (impostor_octahedral.wgsl). The bounding sphere fills each cell, so no
// triangle reaches a neighbor's cell. Two targets: the part's unlit albedo
// with alpha 1, and its normal and depth.
struct BakeU {
  // x = views per side
  a: vec4<f32>,
};
@group(0) @binding(0) var<uniform> U: BakeU;
// Per part (by instance / views^2): its albedo and the layer it bakes into
// (its image code, 1 for camera-facing cards, its leaf loss), and its material (its normal
// picture's layer or -1, its roughness, 1 for a metal)
struct Part { albedoLayer: vec4<f32>, surface: vec4<f32>, material: vec4<f32> };
@group(0) @binding(1) var<storage, read> parts: array<Part>;
// Per layer: the bounding sphere's center (mesh units) and radius
@group(0) @binding(2) var<storage, read> frames: array<vec4<f32>>;

@group(0) @binding(3) var surfaceImages: texture_2d_array<f32>;
@group(0) @binding(4) var surfaceSampler: sampler;
// The large pictures (SurfaceImages surfaceLargeSide): a material's layer from 500
// (surfaceLargeLayerBase) is this array's layer - 500, as in the static passes
@group(0) @binding(31) var surfaceImagesLarge: texture_2d_array<f32>;
fn bakePictureGrad(layer: i32, uv: vec2<f32>, dx: vec2<f32>, dy: vec2<f32>) -> vec4<f32> {
  if (layer >= 500) {
    let large = clamp(layer - 500, 0, i32(textureNumLayers(surfaceImagesLarge)) - 1);
    return textureSampleGrad(surfaceImagesLarge, surfaceSampler, uv, large, dx, dy);
  }
  return textureSampleGrad(surfaceImages, surfaceSampler, uv, layer, dx, dy);
}

struct VsOut {
  @builtin(position) pos: vec4<f32>,
  @location(0) normal: vec3<f32>,
  @location(1) @interpolate(flat) albedo: vec3<f32>,
  @location(2) @interpolate(flat) direction: vec3<f32>,
  // How near the eye the point is: -1 at the sphere's back, 1 at its front
  @location(3) depth: f32,
  @location(4) uv: vec2<f32>,
  @location(5) @interpolate(flat) imageCode: f32,
  // 1: a leaf card whose normal turns toward the eye where it faces away
  @location(6) @interpolate(flat) cardToEye: f32,
  // A round card's place on its ball (leaf_round.wgsl), 0 for anything else
  @location(7) cardBend: vec3<f32>,
  // Its place on the mesh (mesh units), and its material (Part)
  @location(8) place: vec3<f32>,
  @location(9) @interpolate(flat) material: vec4<f32>,
};

fn bakeVertex(ii: u32, position: vec3<f32>, normal: vec3<f32>, imageUv: vec2<f32>, pivot: vec4<f32>,
              card: vec4<f32>) -> VsOut {
  let views = u32(U.a.x);
  let viewCount = views * views;
  let part = parts[ii / viewCount];
  let index = ii % viewCount;
  let cell = vec2<f32>(f32(index % views), f32(index / views));
  let frame = frames[u32(part.albedoLayer.w)];
  let direction = impostorViewDirection(cell, f32(views));
  var posed = position;
  if (card.w > 0.0) {
    posed = card.xyz + leafCardOffset(position, card.xyz, vec2<f32>(1.0),
      impostorRight(direction), impostorUp(direction));
  }
  let local = (posed - frame.xyz) / frame.w;
  let x = dot(local, impostorRight(direction));
  let y = dot(local, impostorUp(direction));
  let depth = dot(local, direction);
  let uv = impostorAtlasUv(cell, f32(views), vec2<f32>(x, y));
  var o: VsOut;
  // Nearer the eye is a smaller depth (cleared to 1, test Less)
  o.pos = vec4<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.5 - 0.5 * depth, 1.0);
  o.normal = normal;
  o.place = posed;
  o.material = part.material;
  o.albedo = part.albedoLayer.xyz;
  o.uv = imageUv;
  o.imageCode = part.surface.x;
  // a camera-facing card's (surface.y); fixed cards keep their normals, as
  // the near pass draws them (a conifer's shelves), and round ones are bent over their ball
  o.cardToEye = select(0.0, part.surface.y, card.w > 0.0 && card.w < 1.5);
  o.cardBend = vec3<f32>(0.0);
  if (card.w > 1.5) {
    o.cardBend = leafRoundBend(position - card.xyz, impostorRight(direction), impostorUp(direction));
  }
  o.direction = direction;
  o.depth = depth;
  // a card the season has dropped (surface.z: the part's leaf loss,
  // lib/wind.wgsl leafCardKept, as the near trees drop it): all its corners
  // to one point outside the picture
  if (card.w > 0.0 && !leafCardKept(card.xyz, pivot.xyz, vec3<f32>(0.0), part.surface.z)) {
    o.pos = vec4<f32>(0.0, 0.0, -2.0, 1.0);
  }
  return o;
}

@vertex
fn vs(@builtin(instance_index) ii: u32, @location(0) position: vec3<f32>,
      @location(1) normal: vec3<f32>, @location(2) uv: vec2<f32>) -> VsOut {
  return bakeVertex(ii, position, normal, uv, vec4<f32>(0.0), vec4<f32>(0.0));
}
@vertex
fn vsFoliage(@builtin(instance_index) ii: u32, @location(0) position: vec3<f32>,
      @location(1) normal: vec3<f32>, @location(2) uv: vec2<f32>, @location(3) pivot: vec4<f32>,
      @location(4) card: vec4<f32>) -> VsOut {
  return bakeVertex(ii, position, normal, uv, pivot, card);
}

struct FsOut {
  // The albedo, unlit, and alpha 1 where the prop is
  @location(0) albedo: vec4<f32>,
  // The normal (object space), turned to the eye (leaves are two-sided),
  // its roughness and metalness (impostorPackSurface) and the depth (0.5 + 0.5 * depth:
  // 1 at the sphere's front); impostorPackNormal's layout
  @location(1) normalDepth: vec4<f32>,
};

@fragment
fn fs(in: VsOut) -> FsOut {
  let uvDx = dpdx(in.uv);
  let uvDy = dpdy(in.uv);
  var albedo = in.albedo;
  var roughness = in.material.y;
  if (in.imageCode < -0.5) {
    let image = surfaceImageRef(in.imageCode, in.uv);
    let texel = bakePictureGrad(image.layer, image.uv, uvDx * image.scale, uvDy * image.scale);
    if (texel.a < 0.5) { discard; }
    albedo *= texel.rgb;
  }
  var n = leafRoundNormal(normalize(in.normal), in.cardBend);
  if (in.imageCode >= -0.5 && dot(n, in.direction) < 0.0) {
    n = -n;
  }
  // a leaf card facing away from the eye, or nearly: its normal turns toward
  // the eye until it faces it by 0.6. The leaf pass turns its cards by 0.15
  // and darkens the deep ones (leaf_cards.wgsl); the impostor has no
  // per-card occlusion, and seen from above the cards on a mass's far side
  // lit it in the sky's color
  if (in.cardToEye > 0.5) {
    let away = dot(n, in.direction);
    if (away < 0.6) { n = normalize(n + in.direction * (0.6 - away)); }
  }
  // the material's own normal and roughness picture, as the mesh pass reads it
  // (gbuffer_static_surface.wgsl surfaceNormalOnto)
  if (in.material.x > -0.5) {
    let packed = bakePictureGrad(i32(round(in.material.x)), in.uv, uvDx, uvDy);
    n = surfaceBendAlong(n, in.uv, in.place, packed.xy * 2.0 - vec2<f32>(1.0));
    roughness = clamp(roughness * packed.z * 2.0, 0.045, 1.0);
  }
  var o: FsOut;
  o.albedo = vec4<f32>(albedo, 1.0);
  o.normalDepth = vec4<f32>(
    impostorPackNormal(n), impostorPackSurface(roughness, in.material.z), clamp(0.5 + 0.5 * in.depth, 0.0, 1.0));
  return o;
}
