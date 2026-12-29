// An app's own terrain, painted by its ground kinds (docs/open-world-tiles.md (b),
// app3d/TerrainPatch, app3d/TerrainTiles createAppTerrainTiles): the same bindings and
// G-buffer output as terrain_splat.wgsl, but no WorldBiome. Each pixel reads its eight kinds'
// weights from the wrapping kind map (the terrain texture array's layers 0 and 1, a texel a
// lattice point, RAE_KINDS_SPACING m apart), sampled with linear filtering at a point moved a
// little by a noise, so the edge between two kinds is soft and never a straight texel edge, and
// paints each kind by its look (RAE_KIND<n>_R, _G, _B, _STYLE: app3d/TerrainPatch
// terrainKindConstants): 0 bare (its color), 1 grass, painted as the painted grass's root (the
// field, the frame's ground palette, its root lift, warmth and wind shimmer: so the blades and the
// ground are one color), 2 dry grass (the palette's straw). The grass is lit by the up normal as
// the blades' roots are. Wet ground darkens; snow lies by its depth and the slope.
//
// PICTURES (app3d/TerrainPatch TerrainKindLook picture, app3d/TerrainPictures): a kind can carry a
// tiling color-and-height picture and a normal-and-roughness one, laid in meters over the world.
// The color's mean is 0.5 and multiplies the kind's own color at twice its value, so a kind keeps
// its color, the season's grass its tint, and the far ground needs no picture to match. The
// draw's albedoMetallic.x is the detail (terrainSetBlend): 0 none, 1 plain (a color and a normal
// read a kind, edges by height, steep ground from the side), 2 rich (the repeats broken by a
// second, turned read where a noise says so, and relief close to the camera).
//
// Compose after lib/grass_field.wgsl (the painted grass's field and palette), lib/wind.wgsl (the
// gust for the shimmer) and lib/snow.wgsl (GbufferTerrain terrainKindsShader).

override RAE_TERRAIN_TOON: f32 = 0.0;
// The kind map's texel spacing (the tiles' cellSize / segments) and how far (m) the noise
// moves a pixel's sample point, for soft, ragged edges between kinds
override RAE_KINDS_SPACING: f32 = 0.75;
override RAE_KINDS_WARP: f32 = 0.6;
override RAE_KIND0_R: f32 = 0.0;
override RAE_KIND0_G: f32 = 0.0;
override RAE_KIND0_B: f32 = 0.0;
override RAE_KIND0_STYLE: f32 = 0.0;
override RAE_KIND1_R: f32 = 0.0;
override RAE_KIND1_G: f32 = 0.0;
override RAE_KIND1_B: f32 = 0.0;
override RAE_KIND1_STYLE: f32 = 0.0;
override RAE_KIND2_R: f32 = 0.0;
override RAE_KIND2_G: f32 = 0.0;
override RAE_KIND2_B: f32 = 0.0;
override RAE_KIND2_STYLE: f32 = 0.0;
override RAE_KIND3_R: f32 = 0.0;
override RAE_KIND3_G: f32 = 0.0;
override RAE_KIND3_B: f32 = 0.0;
override RAE_KIND3_STYLE: f32 = 0.0;
override RAE_KIND4_R: f32 = 0.0;
override RAE_KIND4_G: f32 = 0.0;
override RAE_KIND4_B: f32 = 0.0;
override RAE_KIND4_STYLE: f32 = 0.0;
override RAE_KIND5_R: f32 = 0.0;
override RAE_KIND5_G: f32 = 0.0;
override RAE_KIND5_B: f32 = 0.0;
override RAE_KIND5_STYLE: f32 = 0.0;
override RAE_KIND6_R: f32 = 0.0;
override RAE_KIND6_G: f32 = 0.0;
override RAE_KIND6_B: f32 = 0.0;
override RAE_KIND6_STYLE: f32 = 0.0;
override RAE_KIND7_R: f32 = 0.0;
override RAE_KIND7_G: f32 = 0.0;
override RAE_KIND7_B: f32 = 0.0;
override RAE_KIND7_STYLE: f32 = 0.0;

// Each kind's pictures: its color layer (-1 none; its normal picture is the next layer), how many
// meters it covers, how strongly it shows (0 .. 1) and how deep its relief is (m, 0 none)
override RAE_KIND0_LAYER: f32 = -1.0;
override RAE_KIND0_METERS: f32 = 2.0;
override RAE_KIND0_STRENGTH: f32 = 1.0;
override RAE_KIND0_RELIEF: f32 = 0.0;
override RAE_KIND1_LAYER: f32 = -1.0;
override RAE_KIND1_METERS: f32 = 2.0;
override RAE_KIND1_STRENGTH: f32 = 1.0;
override RAE_KIND1_RELIEF: f32 = 0.0;
override RAE_KIND2_LAYER: f32 = -1.0;
override RAE_KIND2_METERS: f32 = 2.0;
override RAE_KIND2_STRENGTH: f32 = 1.0;
override RAE_KIND2_RELIEF: f32 = 0.0;
override RAE_KIND3_LAYER: f32 = -1.0;
override RAE_KIND3_METERS: f32 = 2.0;
override RAE_KIND3_STRENGTH: f32 = 1.0;
override RAE_KIND3_RELIEF: f32 = 0.0;
override RAE_KIND4_LAYER: f32 = -1.0;
override RAE_KIND4_METERS: f32 = 2.0;
override RAE_KIND4_STRENGTH: f32 = 1.0;
override RAE_KIND4_RELIEF: f32 = 0.0;
override RAE_KIND5_LAYER: f32 = -1.0;
override RAE_KIND5_METERS: f32 = 2.0;
override RAE_KIND5_STRENGTH: f32 = 1.0;
override RAE_KIND5_RELIEF: f32 = 0.0;
override RAE_KIND6_LAYER: f32 = -1.0;
override RAE_KIND6_METERS: f32 = 2.0;
override RAE_KIND6_STRENGTH: f32 = 1.0;
override RAE_KIND6_RELIEF: f32 = 0.0;
override RAE_KIND7_LAYER: f32 = -1.0;
override RAE_KIND7_METERS: f32 = 2.0;
override RAE_KIND7_STRENGTH: f32 = 1.0;
override RAE_KIND7_RELIEF: f32 = 0.0;

const RAE_KIND_MAP_SIDE: f32 = 512.0;

struct Frame {
  viewProj: mat4x4<f32>,
  prevViewProj: mat4x4<f32>,
  jitter: vec4<f32>,
  wind: vec4<f32>,
  previousWind: vec4<f32>,
  // x: the snow depth (m; lib/snow.wgsl, Gbuffer setGbufferSnow)
  scene: vec4<f32>,
  // x: how wet the ground is; y the painted grass's wind shimmer, z its warmth, w its root lift
  weather: vec4<f32>,
  // the air's drift (m) now (xy) and last frame (zw), for the gust field (lib/wind.wgsl)
  windDrift: vec4<f32>,
  // the rain's rings (lib/rain_ripples.wgsl, Gbuffer setGbufferRain): x how hard it rains (0 .. 1),
  // y the time (s)
  rain: vec4<f32>,
};
struct DrawU {
  model: mat4x4<f32>,
  prevModel: mat4x4<f32>,
  albedoMetallic: vec4<f32>,
  params: vec4<f32>,   // x = roughness, y = emissive(enc), z = mode
  fade: vec4<f32>,
};
@group(0) @binding(0) var<uniform> F: Frame;
@group(0) @binding(1) var<storage, read> draws: array<DrawU>;
// The kind map: layer 0 kinds 0 - 3, layer 1 kinds 4 - 7 (RGBA8, wrapping)
@group(0) @binding(2) var terrainTex: texture_2d_array<f32>;
@group(0) @binding(3) var terrainSamp: sampler;

// The kinds' pictures: a kind's color and height at its layer, its normal and roughness at the next
@group(0) @binding(4) var kindPictures: texture_2d_array<f32>;
@group(0) @binding(5) var kindPictureSamp: sampler;

struct VsOut {
  @builtin(position) pos: vec4<f32>,
  @location(0) nrm: vec3<f32>,
  @location(1) @interpolate(flat) inst: u32,
  @location(2) clipNow: vec4<f32>,
  @location(3) clipPrev: vec4<f32>,
  @location(4) worldXY: vec2<f32>,
  @location(5) worldZ: f32,
  @location(6) toCamera: vec3<f32>,  // from the ground to the camera (m)
};

// Where the camera is: the point whose clip x, y and w are 0 (three planes' crossing)
fn kindsCamera() -> vec3<f32> {
  let m = transpose(F.viewProj);
  let bc = cross(m[1].xyz, m[3].xyz);
  let ca = cross(m[3].xyz, m[0].xyz);
  let ab = cross(m[0].xyz, m[1].xyz);
  let volume = dot(m[0].xyz, bc);
  if (abs(volume) < 1e-9) { return vec3<f32>(0.0, 0.0, 1e6); }
  return -(bc * m[0].w + ca * m[1].w + ab * m[3].w) / volume;
}


@vertex
fn vs(@builtin(instance_index) ii: u32,
      @location(0) p: vec3<f32>, @location(1) n: vec3<f32>, @location(2) uv: vec2<f32>) -> VsOut {
  let d = draws[ii];
  var o: VsOut;
  let world = d.model * vec4<f32>(p, 1.0);
  o.pos = F.viewProj * world;
  o.nrm = normalize((d.model * vec4<f32>(n, 0.0)).xyz);
  o.inst = ii;
  o.clipNow = o.pos;
  o.clipPrev = F.prevViewProj * (d.prevModel * vec4<f32>(p, 1.0));
  o.worldXY = world.xy;
  o.worldZ = world.z;
  o.toCamera = kindsCamera() - world.xyz;
  o.pos = vec4<f32>(o.pos.xy + F.jitter.xy * o.pos.w, o.pos.zw);
  return o;
}

struct FsOut {
  @location(0) gba: vec4<f32>,
  @location(1) gbb: vec4<f32>,
  @location(2) gbc: vec4<f32>,
};

fn kindsOctWrap(v: vec2<f32>) -> vec2<f32> {
  let s = vec2<f32>(select(-1.0, 1.0, v.x >= 0.0), select(-1.0, 1.0, v.y >= 0.0));
  return (vec2<f32>(1.0) - abs(v.yx)) * s;
}
fn kindsOctEncode(n: vec3<f32>) -> vec2<f32> {
  var p = n.xy * (1.0 / (abs(n.x) + abs(n.y) + abs(n.z)));
  if (n.z < 0.0) { p = kindsOctWrap(p); }
  return p * 0.5 + vec2<f32>(0.5);
}

// The look of kind `style` with color `color` at `position`, `paintValue` the painted grass's
// root value here (lift and shimmer in), `hue` its hue; a bare kind a little lighter or darker in
// big soft patches (`tone`, 0.88 .. 1.12), so sand and rock are not one flat color
fn kindColor(style: f32, color: vec3<f32>, grass: vec3<f32>, dry: vec3<f32>, paintValue: f32, hue: f32,
             warmth: f32, tone: f32) -> vec3<f32> {
  if (style > 1.5) { return dry * color; }
  if (style > 0.5) { return grassPaintColor(paintValue, hue, grass * color, 1.0, warmth); }
  return color * tone;
}

// One read of a kind's pictures: how it scales the color, its height (0 .. 1), the normal's bend in
// the world and the roughness factor
struct KindPicture { scale: vec3<f32>, height: f32, bend: vec3<f32>, rough: f32 };

// A plane the pictures lie on: the ground seen from above, or steep ground from its side
struct KindPlane { at: vec2<f32>, dx: vec2<f32>, dy: vec2<f32>, along: vec3<f32>, down: vec3<f32>, up: vec3<f32> };

fn kindPictureAt(layer: i32, at: vec2<f32>, dx: vec2<f32>, dy: vec2<f32>, plane: KindPlane) -> KindPicture {
  let color = textureSampleGrad(kindPictures, kindPictureSamp, at, layer, dx, dy);
  let packed = textureSampleGrad(kindPictures, kindPictureSamp, at, layer + 1, dx, dy);
  let bend = packed.xy * 2.0 - vec2<f32>(1.0);
  return KindPicture(color.rgb * 2.0, clamp(color.a * 2.0 - 1.0, 0.0, 1.0),
    plane.along * bend.x + plane.down * bend.y, packed.z * 2.0);
}

fn kindPictureMix(a: KindPicture, b: KindPicture, share: f32) -> KindPicture {
  return KindPicture(mix(a.scale, b.scale, share), mix(a.height, b.height, share),
    mix(a.bend, b.bend, share), mix(a.rough, b.rough, share));
}

// Where the ray from the camera meets the relief `depth` (picture widths) under the surface: a few
// even steps, then between the last two
fn kindReliefAt(layer: i32, at: vec2<f32>, dx: vec2<f32>, dy: vec2<f32>, slide: vec2<f32>) -> vec2<f32> {
  let steps = 10.0;
  var under = 0.0;
  var before = 0.0;
  for (var i = 1.0; i <= steps; i = i + 1.0) {
    let depth = i / steps;
    let height = clamp(textureSampleGrad(kindPictures, kindPictureSamp, at - slide * depth, layer, dx, dy).a * 2.0 - 1.0, 0.0, 1.0);
    under = depth - (1.0 - height);
    if (under >= 0.0) {
      return at - slide * (depth - under / max(under - before, 1e-4) / steps);
    }
    before = under;
  }
  return at - slide;
}

// A kind's picture on one plane. Rich: the relief near the camera, and a second read, turned and
// moved, taking over in soft patches, so the repeats do not line up
fn kindPictureOn(layer: i32, plane: KindPlane, meters: f32, relief: f32, toCamera: vec3<f32>, rich: bool, patches: f32) -> KindPicture {
  let dx = plane.dx / meters;
  let dy = plane.dy / meters;
  var at = plane.at / meters;
  if (relief > 0.0) {
    let above = max(dot(toCamera, plane.up), 0.001);
    // (at most 1.5 times the depth sideways: a grazing look would smear)
    var lean = vec2<f32>(dot(toCamera, plane.along), dot(toCamera, plane.down)) / above;
    lean = lean * min(1.0, 1.5 / max(length(lean), 1e-4));
    at = kindReliefAt(layer, at, dx, dy, lean * relief / meters);
  }
  if (!rich || patches <= 0.0) { return kindPictureAt(layer, at, dx, dy, plane); }
  // turned a quarter and moved: the bend turns with it
  var other = plane;
  other.along = -plane.down;
  other.down = plane.along;
  let turned = vec2<f32>(-at.y, at.x) + vec2<f32>(0.37, 0.71);
  let second = kindPictureAt(layer, turned, vec2<f32>(-dx.y, dx.x), vec2<f32>(-dy.y, dy.x), other);
  if (patches >= 1.0) { return second; }
  return kindPictureMix(kindPictureAt(layer, at, dx, dy, plane), second, patches);
}

fn gbufferSurface(in: VsOut) -> FsOut {
  let d = draws[in.inst];
  let grass = d.albedoMetallic.yzw;
  let dry = d.fade.xyz;
  // the kinds here, from the map at a point the noise moves a little
  let warp = vec2<f32>(perlin2(in.worldXY * 0.55, 911u), perlin2(in.worldXY * 0.55 + vec2<f32>(37.0, 11.0), 929u))
    * RAE_KINDS_WARP;
  let uv = ((in.worldXY + warp) / RAE_KINDS_SPACING + vec2<f32>(0.5)) / RAE_KIND_MAP_SIDE;
  let low = textureSample(terrainTex, terrainSamp, uv, 0);
  let high = textureSample(terrainTex, terrainSamp, uv, 1);
  let weights = array<f32, 8>(low.r, low.g, low.b, low.a, high.r, high.g, high.b, high.a);
  let colors = array<vec3<f32>, 8>(
    vec3<f32>(RAE_KIND0_R, RAE_KIND0_G, RAE_KIND0_B),
    vec3<f32>(RAE_KIND1_R, RAE_KIND1_G, RAE_KIND1_B),
    vec3<f32>(RAE_KIND2_R, RAE_KIND2_G, RAE_KIND2_B),
    vec3<f32>(RAE_KIND3_R, RAE_KIND3_G, RAE_KIND3_B),
    vec3<f32>(RAE_KIND4_R, RAE_KIND4_G, RAE_KIND4_B),
    vec3<f32>(RAE_KIND5_R, RAE_KIND5_G, RAE_KIND5_B),
    vec3<f32>(RAE_KIND6_R, RAE_KIND6_G, RAE_KIND6_B),
    vec3<f32>(RAE_KIND7_R, RAE_KIND7_G, RAE_KIND7_B)
  );
  let styles = array<f32, 8>(RAE_KIND0_STYLE, RAE_KIND1_STYLE, RAE_KIND2_STYLE, RAE_KIND3_STYLE, RAE_KIND4_STYLE, RAE_KIND5_STYLE, RAE_KIND6_STYLE, RAE_KIND7_STYLE);
  // the painted grass's root here, as its blades take it (grass_compute.wgsl)
  let paint = grassPaintAt(in.worldXY);
  var shimmer = 0.0;
  if (F.weather.y > 0.0) {
    shimmer = grassPaintShimmer(windGustAt(in.worldXY, F.wind, F.windDrift.xy)) * F.weather.y;
  }
  let paintValue = grassPaintRootValue(paint) + F.weather.w + shimmer;
  let tone = 0.88 + 0.24 * clamp(0.5 + 0.5 * perlin2(in.worldXY / 30.0, 977u), 0.0, 1.0);
  var albedo = vec3<f32>(0.0);
  var total = 0.0;
  var grassShare = 0.0;
  // the pictures' planes: from above, and steep ground from the side it faces most
  let detail = d.albedoMetallic.x;
  let slopeN = normalize(in.nrm);
  let away = length(in.toCamera);
  let world = vec3<f32>(in.worldXY, in.worldZ);
  let worldDx = dpdx(world);
  let worldDy = dpdy(world);
  let top = KindPlane(world.xy, worldDx.xy, worldDy.xy, vec3<f32>(1.0, 0.0, 0.0), vec3<f32>(0.0, 1.0, 0.0), slopeN);
  var side = KindPlane(vec2<f32>(world.y, -world.z), vec2<f32>(worldDx.y, -worldDx.z), vec2<f32>(worldDy.y, -worldDy.z),
    vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(0.0, 0.0, -1.0), slopeN);
  if (abs(slopeN.y) > abs(slopeN.x)) {
    side = KindPlane(vec2<f32>(world.x, -world.z), vec2<f32>(worldDx.x, -worldDx.z), vec2<f32>(worldDy.x, -worldDy.z),
      vec3<f32>(1.0, 0.0, 0.0), vec3<f32>(0.0, 0.0, -1.0), slopeN);
  }
  let steep = smoothstep(0.2, 0.35, 1.0 - slopeN.z);
  let rich = detail > 1.5;
  // (patches of several meters, mostly one read or the other)
  var patches = 0.0;
  if (rich) { patches = smoothstep(-0.12, 0.12, perlin2(in.worldXY * 0.31, 1201u)); }
  let reliefShare = 1.0 - smoothstep(6.0, 12.0, away);
  // a pixel this wide on the ground (m): past a quarter of a picture its mips are one color
  let pixel = max(length(worldDx), length(worldDy));
  let layers = array<f32, 8>(RAE_KIND0_LAYER, RAE_KIND1_LAYER, RAE_KIND2_LAYER, RAE_KIND3_LAYER, RAE_KIND4_LAYER, RAE_KIND5_LAYER, RAE_KIND6_LAYER, RAE_KIND7_LAYER);
  let meters = array<f32, 8>(RAE_KIND0_METERS, RAE_KIND1_METERS, RAE_KIND2_METERS, RAE_KIND3_METERS, RAE_KIND4_METERS, RAE_KIND5_METERS, RAE_KIND6_METERS, RAE_KIND7_METERS);
  let strengths = array<f32, 8>(RAE_KIND0_STRENGTH, RAE_KIND1_STRENGTH, RAE_KIND2_STRENGTH, RAE_KIND3_STRENGTH, RAE_KIND4_STRENGTH, RAE_KIND5_STRENGTH, RAE_KIND6_STRENGTH, RAE_KIND7_STRENGTH);
  let reliefs = array<f32, 8>(RAE_KIND0_RELIEF, RAE_KIND1_RELIEF, RAE_KIND2_RELIEF, RAE_KIND3_RELIEF, RAE_KIND4_RELIEF, RAE_KIND5_RELIEF, RAE_KIND6_RELIEF, RAE_KIND7_RELIEF);
  var bend = vec3<f32>(0.0);
  var roughFactor = 0.0;
  for (var k = 0; k < 8; k = k + 1) {
    var w = weights[k];
    if (w > 0.002) {
      var look = KindPicture(vec3<f32>(1.0), 0.5, vec3<f32>(0.0), 1.0);
      let shown = strengths[k] * (1.0 - smoothstep(0.12, 0.25, pixel / meters[k]));
      if (detail > 0.5 && layers[k] > -0.5 && shown > 0.0) {
        let layer = i32(round(layers[k]));
        var relief = 0.0;
        if (rich && w > 0.5) { relief = reliefs[k] * reliefShare; }
        if (steep < 0.999) {
          look = kindPictureOn(layer, top, meters[k], relief, in.toCamera, rich, patches);
        }
        if (steep > 0.001) {
          let fromSide = kindPictureOn(layer, side, meters[k], relief, in.toCamera, rich, patches);
          if (steep < 0.999) { look = kindPictureMix(look, fromSide, steep); } else { look = fromSide; }
        }
        look = kindPictureMix(KindPicture(vec3<f32>(1.0), 0.5, vec3<f32>(0.0), 1.0), look, shown);
      }
      // where two kinds meet, the higher one covers: stones stand out of the sand between them
      w = w * pow(0.1 + look.height, 3.0);
      albedo = albedo + w * look.scale * kindColor(styles[k], colors[k], grass, dry, paintValue, paint.y, F.weather.z, tone);
      bend = bend + w * look.bend;
      roughFactor = roughFactor + w * look.rough;
      total = total + w;
      if (styles[k] > 0.5 && styles[k] < 1.5) { grassShare = grassShare + w; }
    }
  }
  if (total > 0.0) {
    albedo = albedo / total;
    grassShare = grassShare / total;
    bend = bend / total;
    roughFactor = roughFactor / total;
  }
  // snow by the depth and the slope, patchy at its edge; it fills the pictures' relief
  var snow = 0.0;
  if (F.scene.x > 0.0) {
    let snowNoise = clamp(0.5 + 0.5 * perlin2(in.worldXY * 0.18, 4111u), 0.0, 1.0);
    snow = snowGroundCover(F.scene.x, 1.0 - slopeN.z, snowNoise);
  }
  // the grass lit by the up normal, as its blades' roots are
  let n = normalize(mix(slopeN, vec3<f32>(0.0, 0.0, 1.0), grassShare) + bend * (1.0 - snow));
  // the rain's rings where its drops fall on the wet ground (lib/rain_ripples.wgsl)
  let rings = rainRipples(in.worldXY, F.rain.y, F.rain.x * F.weather.x);
  let oct = kindsOctEncode(normalize(n + vec3<f32>(rings, 0.0)));
  let rough = clamp(d.params.x * mix(roughFactor, 1.0, snow), 0.045, 1.0);
  var wetRough = rough;
  if (F.weather.x > 0.0) {
    albedo = albedo * mix(1.0, 0.62, F.weather.x);
    // a film of water: toward its own roughness (0.12), so wet ground takes reflections
    // (ScreenReflections; gbuffer_static.wgsl wets the up-facing meshes the same way)
    wetRough = mix(rough, 0.12, 0.7 * F.weather.x);
  }
  albedo = mix(albedo, snowAlbedo, snow);
  let now = in.clipNow.xy / in.clipNow.w;
  let prev = in.clipPrev.xy / in.clipPrev.w;
  let motion = (now - prev) * vec2<f32>(0.5, -0.5);
  let mEnc = clamp(motion, vec2<f32>(-0.5), vec2<f32>(0.5)) + vec2<f32>(0.50196078);
  var o: FsOut;
  o.gba = vec4<f32>(oct.x, oct.y, 0.5, max(d.params.z, RAE_TERRAIN_TOON));
  o.gbb = vec4<f32>(albedo, wetRough);
  o.gbc = vec4<f32>(mEnc.x, mEnc.y, 0.0, d.params.y);
  return o;
}
@fragment
fn fs(in: VsOut) -> FsOut {
  return gbufferSurface(in);
}
