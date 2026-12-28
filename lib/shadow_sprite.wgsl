// Billboard SPRITES as shadow casters (ShadowMapsSprite.rae). The same
// pictures the G-buffer sprite pass draws (sprite_billboard.wgsl, one layer of
// the sprite array per prop kind), but each quad is turned to face the SUN
// rather than the camera: it stands on world +Z and turns only about Z, so its
// width runs along the light view's horizontal right axis and the sun sees its
// whole picture. Depth only; a texel below the alpha cutoff is discarded, so
// the shadow has the picture's outline, not the quad's.
//
// The sun's right axis comes from the cascade matrix itself (row 0 of the
// light view-projection is the world gradient of the map's x), the same trick
// the G-buffer sprite takes the camera's from, so it cannot disagree with the
// cascade fit.
//
// Impostor mode (P.a.z = views per side > 0, lib/ImpostorAtlas): the array
// is an octahedral impostor atlas and the layer's frame (binding 5) places
// the prop's bounding sphere. The sun's direction, turned into the prop's
// frame by its yaw, picks the baked view nearest it, and the quad is that
// view's picture plane through the sphere's center: the sun sees the prop as
// the view saw it.
struct SU { lightViewProj: mat4x4<f32> };
// a.x = picture aspect (width over height), a.y = alpha cutoff, a.z = the
// impostor grid's views per side (0: plain pictures)
struct SpriteShadowU { a: vec4<f32> };
// Per sprite, three vec4: (foot x, y, z, world height), (layer, fade
// threshold, fading in, fade seed) — the level cross-fade of fade_dither.wgsl
// — and (yaw about z, 0, 0, 0)
@group(0) @binding(0) var<uniform> S: SU;
@group(0) @binding(1) var<storage, read> sprites: array<vec4<f32>>;
@group(0) @binding(2) var<uniform> P: SpriteShadowU;
@group(0) @binding(3) var spriteTex: texture_2d_array<f32>;
@group(0) @binding(4) var spriteSamp: sampler;
// Impostor mode: per subject three vec4, the bounding sphere's center and
// radius over the prop's height, its page (texture layer, origin u, v, size)
// and its framing (impostorExtents) (an unread buffer otherwise)
@group(0) @binding(5) var<storage, read> impostorFrames: array<vec4<f32>>;
// Impostor mode: the atlas's normal and depth (the plain pictures again otherwise)
@group(0) @binding(6) var impostorNormalDepth: texture_2d_array<f32>;
// How far behind its surface an impostor casts from (over its radius): the surface it shows is
// another view's, a little off the sun's, and must not lie in its own caster's shadow
const impostorCasterBehind: f32 = 0.06;

struct VsOut {
  @builtin(position) pos: vec4<f32>,
  @location(0) uv: vec2<f32>,
  @location(1) @interpolate(flat) layer: i32,
  @location(2) @interpolate(flat) fade: vec4<f32>,
  // Impostor mode: the light's depth over a depth unit toward the view's eye, and the casting
  // distance behind; 0 for a plain picture
  @location(3) @interpolate(flat) depthPer: vec2<f32>,
};

@vertex
fn vs(@builtin(instance_index) ii: u32, @builtin(vertex_index) vi: u32) -> VsOut {
  var corner = array<vec2<f32>, 6>(
    vec2<f32>(0.0, 0.0), vec2<f32>(1.0, 0.0), vec2<f32>(0.0, 1.0),
    vec2<f32>(1.0, 0.0), vec2<f32>(1.0, 1.0), vec2<f32>(0.0, 1.0));
  let c = corner[vi];
  let foot = sprites[ii * 3u];
  let extra = sprites[ii * 3u + 1u];
  let yaw = sprites[ii * 3u + 2u].x;
  let height = foot.w;
  let width = height * P.a.x;
  let rc = vec3<f32>(S.lightViewProj[0].x, S.lightViewProj[1].x, S.lightViewProj[2].x);
  var rightH = vec3<f32>(rc.x, rc.y, 0.0);
  if (length(rightH) < 0.000001) {
    rightH = vec3<f32>(1.0, 0.0, 0.0);
  }
  rightH = normalize(rightH);
  var world = foot.xyz + rightH * ((c.x - 0.5) * width) + vec3<f32>(0.0, 0.0, c.y * height);
  var uv = vec2<f32>(c.x, 1.0 - c.y);
  var layer = i32(max(extra.x, 0.0));
  let views = P.a.z;
  var depthPer = vec2<f32>(0.0);
  if (views > 0.5) {
    let subject = u32(max(extra.x, 0.0));
    let frame = impostorFrames[subject * 3u];
    let pageOf = impostorFrames[subject * 3u + 1u];
    let box = impostorFrames[subject * 3u + 2u];
    layer = i32(pageOf.x);
    let center = foot.xyz + impostorTurn(frame.xyz, yaw) * height;
    let radius = frame.w * height;
    // Depth grows away from the sun (row 2 is its world gradient)
    var towardSun = -vec3<f32>(S.lightViewProj[0].z, S.lightViewProj[1].z, S.lightViewProj[2].z);
    if (length(towardSun) < 0.000001) {
      towardSun = vec3<f32>(0.0, 0.0, 1.0);
    }
    let sun = impostorUnturn(normalize(towardSun), yaw);
    let cell = impostorNearestView(sun, views);
    let viewDirection = impostorViewDirection(cell, views);
    let local = c * 2.0 - vec2<f32>(1.0);
    let extents = impostorExtents(viewDirection, box);
    let offset = impostorRight(viewDirection) * (local.x * extents.x) + impostorUp(viewDirection) * (local.y * extents.y);
    // The view's plane through the center; each fragment casts from the prop's surface there (fs),
    // so the shadow starts at the prop's foot
    world = center + impostorTurn(offset, yaw) * radius;
    let lightDepth = vec3<f32>(S.lightViewProj[0].z, S.lightViewProj[1].z, S.lightViewProj[2].z);
    depthPer = vec2<f32>(
      dot(lightDepth, impostorTurn(viewDirection, yaw)) * radius * extents.z,
      length(lightDepth) * radius * impostorCasterBehind);
    uv = impostorPageUv(pageOf.yzw, impostorAtlasUv(cell, views, local));
  }
  var o: VsOut;
  o.pos = S.lightViewProj * vec4<f32>(world, 1.0);
  // The picture's top row (v = 0) is the prop's top
  o.uv = uv;
  o.layer = layer;
  o.depthPer = depthPer;
  o.fade = vec4<f32>(extra.y, extra.z, extra.w, 0.0);
  return o;
}

@fragment
fn fs(in: VsOut) -> @builtin(frag_depth) f32 {
  let texel = textureSampleLevel(spriteTex, spriteSamp, in.uv, in.layer, 0.0);
  if (texel.a < P.a.y || !fadeKeeps(in.fade, in.pos.xy, vec2<f32>(0.0))) {
    discard;
  }
  if (P.a.z < 0.5) {
    return in.pos.z;
  }
  let normalDepth = textureSampleLevel(impostorNormalDepth, spriteSamp, in.uv, in.layer, 0.0);
  return clamp(in.pos.z + impostorDepthOf(normalDepth, texel.a) * in.depthPer.x + in.depthPer.y, 0.0, 1.0);
}
