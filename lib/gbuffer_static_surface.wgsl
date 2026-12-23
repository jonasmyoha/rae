// The static mesh's vertex stage and material patterns (brick, roof tiles,
// emblem), shared by the G-buffer fragment (gbuffer_static.wgsl) and the
// forward one (forward_static.wgsl): both compute the surface with
// staticSurface, so the two main passes see the same albedo and normal.
struct Frame {
  viewProj: mat4x4<f32>,
  prevViewProj: mat4x4<f32>,
  jitter: vec4<f32>,    // xy the TAA jitter, z the wind's time last frame, w the toon relief
                        // (Gbuffer setGbufferToonRelief)
  wind: vec4<f32>,      // the wind (lib/wind.wgsl): direction * strength, gustiness, time
  previousWind: vec4<f32>,
  // x: the snow depth (m; lib/snow.wgsl, Gbuffer setGbufferSnow)
  scene: vec4<f32>,
  weather: vec4<f32>,
  // the air's drift (m) now (xy) and last frame (zw): the gust field's
  // (lib/wind.wgsl windGustAt)
  windDrift: vec4<f32>,
  // the surface details (RendererImages rendererAddSurfaceDetail), three each:
  // their color and normal layers and repeats over the picture (u, v); how
  // strongly their color, normal and roughness show; their mask layer + 1 and
  // alternate detail + 1 (0 none)
  surfaceDetails: array<vec4<f32>, 24>,
};
struct DrawU {
  model: mat4x4<f32>,
  prevModel: mat4x4<f32>,
  albedoMetallic: vec4<f32>,
  params: vec4<f32>,
  fade: vec4<f32>,     // the level cross-fade (GbufferRecord [40..42]); 0 when not fading;
                       // w the prop's sway in the wind (0: rigid)
};
@group(0) @binding(0) var<uniform> F: Frame;
@group(0) @binding(1) var<storage, read> draws: array<DrawU>;
@group(0) @binding(2) var surfaceImages: texture_2d_array<f32>;
@group(0) @binding(3) var surfaceSampler: sampler;
// The large pictures (SurfaceImages surfaceLargeSide: a road's whole pavement): a material's layer
// from 500 (surfaceLargeLayerBase) is this array's layer - 500
@group(0) @binding(31) var surfaceImagesLarge: texture_2d_array<f32>;

// A material picture's texel at `uv` with these gradients: layers from 500 the large array's
fn surfacePictureGrad(layer: i32, uv: vec2<f32>, dx: vec2<f32>, dy: vec2<f32>) -> vec4<f32> {
  if (layer >= 500) {
    let large = clamp(layer - 500, 0, i32(textureNumLayers(surfaceImagesLarge)) - 1);
    return textureSampleGrad(surfaceImagesLarge, surfaceSampler, uv, large, dx, dy);
  }
  let small = clamp(layer, 0, i32(textureNumLayers(surfaceImages)) - 1);
  return textureSampleGrad(surfaceImages, surfaceSampler, uv, small, dx, dy);
}
struct VsOut {
  @builtin(position) pos: vec4<f32>,
  @location(0) nrm: vec3<f32>,
  @location(1) @interpolate(flat) inst: u32,
  @location(2) clipNow: vec4<f32>,
  @location(3) clipPrev: vec4<f32>,
  @location(4) wpos: vec3<f32>,
  @location(5) uv: vec2<f32>,
  // the surface's metallic; 0 on a leaf card, whose record carries its
  // tree's leaf loss there instead (GbufferRecord setInstanceLeafLoss)
  @location(6) @interpolate(flat) metallic: f32,
  // a round leaf card's place on it (a crown card: TreeLevels addLeafCard,
  // its card.w 2): the camera's right and up times -1..1 from its middle to
  // its edges, so its pixels are lit as a ball's (staticSurface); zero on
  // every other surface
  @location(7) cardBend: vec3<f32>,
};
// How far a round leaf card's normal turns toward its edge (1: a whole ball,
// the card's edge lit as a ball's rim)
const leafCardRoundness: f32 = 0.85;
// (roughnessCut: how much less rough than the material the surface is here, a
// surface detail's; 0 as the material, negative rougher)
// (relief: how steeply a normal picture or surface detail tilts it here, 0 flat .. 1;
// toonReliefShade)
struct BrickOut { albedo: vec3<f32>, nrm: vec3<f32>, roughnessCut: f32, relief: f32 };
// A toon surface's shade from its relief: its normal picture's or detail's steep slopes darker
// by up to F.jitter.w, so a board's groove or a rivet's rim reads as a line in any light (a toon
// band changes only where the bent normal crosses its edge, deferred_shade.wgsl)
fn toonReliefShade(relief: f32) -> f32 {
  return 1.0 - F.jitter.w * smoothstep(0.2, 0.6, relief);
}
// The normal `n` bent by `bend` along a picture's u and v at `uv` (a normal
// map's red and green, -1..1): the frame of the surface's directions along u
// and v from the screen's derivatives of the coordinates and of the position
// (no mesh tangents), scaled alike so the picture's own proportions stay
fn surfaceBendAlong(n: vec3<f32>, uv: vec2<f32>, wpos: vec3<f32>, bend: vec2<f32>) -> vec3<f32> {
  let gx = dpdx(uv);
  let gy = dpdy(uv);
  let px = dpdx(wpos);
  let py = dpdy(wpos);
  // (the cotangent frame as in GLSL, turned round: WGSL's dpdy runs down the screen,
  // which turns it; before 0.4.320 a picture's normals were bent the wrong way)
  let pyPerp = cross(n, py);
  let pxPerp = cross(px, n);
  let alongU = pyPerp * gx.x + pxPerp * gy.x;
  let alongV = pyPerp * gx.y + pxPerp * gy.y;
  let size = max(dot(alongU, alongU), dot(alongV, alongV));
  if (size <= 1e-20) {
    return n;
  }
  let scale = inverseSqrt(size);
  let up = sqrt(max(1.0 - dot(bend, bend), 0.0));
  return normalize(alongU * scale * bend.x + alongV * scale * bend.y + n * up);
}
// A static draw's shading mode and its material's normal picture (GbufferRecord
// setInstanceNormalPicture): the record's params.z is the mode (0..1) plus 2 x
// (the normal picture's layer + 1, 0 none) plus 2048 x its projection's length in
// tenths of a meter (0: over the mesh's coordinates)
fn staticModeField(d: DrawU) -> f32 {
  return d.params.z - 2048.0 * floor(d.params.z / 2048.0);
}
fn staticShadingMode(d: DrawU) -> f32 {
  let field = staticModeField(d);
  return field - 2.0 * floor(field * 0.5);
}
fn staticNormalLayer(d: DrawU) -> i32 {
  return i32(floor(staticModeField(d) * 0.5)) - 1;
}
fn staticNormalProjected(d: DrawU) -> f32 {
  return floor(d.params.z / 2048.0) * 0.1;
}
// A material's own normal picture projected along its object's own axes, a repeat
// every `meters` (Material3d normalTextureProjected: a mesh with no usable
// coordinates, a vehicle's body): from the axis the surface faces most, so it
// moves with the object and needs no mesh coordinates; laid onto `o` as
// surfaceNormalOnto lays it
fn surfaceProjectedNormalOnto(o: BrickOut, layer: i32, wpos: vec3<f32>, d: DrawU,
    meters: f32) -> BrickOut {
  let axisX = normalize(d.model[0].xyz);
  let axisY = normalize(d.model[1].xyz);
  let axisZ = normalize(d.model[2].xyz);
  let offset = wpos - d.model[3].xyz;
  let place = vec3<f32>(dot(offset, axisX), dot(offset, axisY), dot(offset, axisZ)) / meters;
  let n = o.nrm;
  let facing = abs(vec3<f32>(dot(n, axisX), dot(n, axisY), dot(n, axisZ)));
  var uv = place.xy;
  var alongU = axisX;
  var alongV = axisY;
  if (facing.x >= facing.y && facing.x >= facing.z) {
    uv = place.yz;
    alongU = axisY;
    alongV = axisZ;
  } else if (facing.y >= facing.z) {
    uv = place.xz;
    alongV = axisZ;
  }
  let packed = surfacePictureGrad(layer, uv, dpdx(uv), dpdy(uv));
  let bend = packed.xy * 2.0 - vec2<f32>(1.0);
  let u = alongU - n * dot(alongU, n);
  let v = alongV - n * dot(alongV, n);
  let up = sqrt(max(1.0 - dot(bend, bend), 0.0));
  var r = o;
  r.nrm = normalize(normalize(u) * bend.x + normalize(v) * bend.y + n * up);
  r.relief = max(o.relief, length(bend));
  r.roughnessCut = 1.0 - (1.0 - o.roughnessCut) * packed.z * 2.0;
  return r;
}
// A material's own normal picture (Material3d normalTextureLayer, small or
// large) at `uv` with these gradients, laid onto `o`: its red and green bend the
// normal along the picture's u and v (0.5 flat), its blue scales the roughness
// (0.5 as the material), as a surface detail's normal map is packed
fn surfaceNormalOnto(o: BrickOut, layer: i32, uv: vec2<f32>, dx: vec2<f32>, dy: vec2<f32>,
    frameUv: vec2<f32>, wpos: vec3<f32>) -> BrickOut {
  let packed = surfacePictureGrad(layer, uv, dx, dy);
  var r = o;
  let bend = packed.xy * 2.0 - vec2<f32>(1.0);
  r.nrm = surfaceBendAlong(o.nrm, frameUv, wpos, bend);
  r.relief = max(o.relief, length(bend));
  r.roughnessCut = 1.0 - (1.0 - o.roughnessCut) * packed.z * 2.0;
  return r;
}
// One surface detail's look at `uv` (its picture's 0..1 coordinates): how it
// scales the albedo, how it bends the normal along u and v, and its roughness
// factor, each by its strength
struct DetailLook { colorScale: vec3<f32>, bend: vec2<f32>, rough: f32 };
fn surfaceDetailLook(detail: i32, uv: vec2<f32>) -> DetailLook {
  let a = F.surfaceDetails[detail * 3];
  let b = F.surfaceDetails[detail * 3 + 1];
  let last = i32(textureNumLayers(surfaceImages)) - 1;
  let duv = uv * a.zw;
  let gx = dpdx(duv);
  let gy = dpdy(duv);
  let color = textureSampleGrad(surfaceImages, surfaceSampler, duv,
    clamp(i32(round(a.x)), 0, last), gx, gy);
  let normalTexel = textureSampleGrad(surfaceImages, surfaceSampler, duv,
    clamp(i32(round(a.y)), 0, last), gx, gy);
  var look: DetailLook;
  look.colorScale = mix(vec3<f32>(1.0), color.rgb * 2.0, b.x);
  look.bend = (normalTexel.xy * 2.0 - vec2<f32>(1.0)) * b.y;
  look.rough = mix(1.0, normalTexel.z * 2.0, b.z);
  return look;
}
// A surface detail over a picture at `uv` (its 0..1 coordinates): its color,
// normal and roughness factor laid onto `o` (the normal map's red along u and
// green along v, in a frame from the screen's derivatives: no mesh tangents).
// With a mask picture (at the picture's own scale): its red scales the
// roughness (0.5 as it is: a road's polished wheel paths), its green blends to
// the detail's alternate (a repair's asphalt over a concrete deck).
fn surfaceDetailOnto(o: BrickOut, detail: i32, uv: vec2<f32>, wpos: vec3<f32>) -> BrickOut {
  let a = F.surfaceDetails[detail * 3];
  let c = F.surfaceDetails[detail * 3 + 2];
  let last = i32(textureNumLayers(surfaceImages)) - 1;
  // the mask: (its layer + 1, the alternate + 1; 0 none)
  var mask = vec4<f32>(0.5, 0.0, 0.0, 1.0);
  if (c.x > 0.5) {
    mask = textureSampleGrad(surfaceImages, surfaceSampler, uv,
      clamp(i32(round(c.x)) - 1, 0, last), dpdx(uv), dpdy(uv));
  }
  let alternate = i32(round(c.y)) - 1;
  var share = 0.0;
  if (alternate >= 0 && alternate < 8) {
    share = clamp(mask.g, 0.0, 1.0);
  }
  var look = surfaceDetailLook(detail, uv);
  if (share > 0.001) {
    let other = surfaceDetailLook(alternate, uv);
    look.colorScale = mix(look.colorScale, other.colorScale, share);
    look.bend = mix(look.bend, other.bend, share);
    look.rough = mix(look.rough, other.rough, share);
  }
  var r = o;
  r.albedo = o.albedo * look.colorScale;
  // (the detail's own repeats scale u and v alike, so the main detail's
  // coordinates give the frame)
  r.nrm = surfaceBendAlong(o.nrm, uv * a.zw, wpos, look.bend);
  r.relief = max(o.relief, length(look.bend));
  r.roughnessCut = 1.0 - (1.0 - o.roughnessCut) * look.rough * mask.r * 2.0;
  return r;
}
fn gbBrick(wpos: vec3<f32>, n: vec3<f32>, base: vec3<f32>) -> BrickOut {
  let an = abs(n);
  if (n.z > 0.6) { var top: BrickOut; top.albedo = base * 0.9; top.nrm = n; return top; }
  var u: f32; var v: f32; var tU: vec3<f32>; var tV: vec3<f32>;
  if (an.z >= an.x && an.z >= an.y) { u = wpos.x; v = wpos.y; tU = vec3<f32>(1.0,0.0,0.0); tV = vec3<f32>(0.0,1.0,0.0); }
  else if (an.x >= an.y) { u = wpos.y; v = wpos.z; tU = vec3<f32>(0.0,1.0,0.0); tV = vec3<f32>(0.0,0.0,1.0); }
  else { u = wpos.x; v = wpos.z; tU = vec3<f32>(1.0,0.0,0.0); tV = vec3<f32>(0.0,0.0,1.0); }
  let bw = 1.35; let bh = 0.58;
  let row = floor(v / bh);
  let stagger = (row - 2.0 * floor(row * 0.5)) * (bw * 0.5);
  let uu = u + stagger;
  let cu = fract(uu / bw);
  let cv = fract(v / bh);
  let du = min(cu, 1.0 - cu) * bw;
  let dv = min(cv, 1.0 - cv) * bh;
  let dm = min(du, dv);
  let mortarHalf = 0.05;
  let bevel = 0.14;
  let mortar = 1.0 - smoothstep(mortarHalf, mortarHalf + bevel, dm);
  let bid = floor(uu / bw) * 3.0 + row * 7.0;
  let vary = fract(sin(bid * 12.9898) * 43758.5453);
  let brickCol = base * (0.92 + 0.14 * vary);
  let mortarCol = base * vec3<f32>(0.70, 0.68, 0.66);
  var o: BrickOut;
  o.albedo = mix(brickCol, mortarCol, mortar);
  let bevelAmt = mortar * (1.0 - mortar) * 4.0;
  var perturb = vec3<f32>(0.0);
  if (du <= dv) { let dir = select(1.0, -1.0, cu < 0.5); perturb = tU * dir; }
  else { let dir = select(1.0, -1.0, cv < 0.5); perturb = tV * dir; }
  o.nrm = normalize(n + perturb * (bevelAmt * 0.55));
  return o;
}
fn gbRoofTiles(wpos: vec3<f32>, n: vec3<f32>, base: vec3<f32>) -> BrickOut {
  let hl = max(length(vec2<f32>(n.x, n.y)), 1e-4);
  let horizN = vec2<f32>(n.x, n.y) / hl;
  let tU = vec3<f32>(-horizN.y, horizN.x, 0.0);
  let tV = normalize(cross(tU, n));
  let hu = dot(wpos, tU);
  let hv = dot(wpos, tV);
  let tw = 0.72; let th = 0.55;
  let row = floor(hv / th);
  let stag = (row - 2.0 * floor(row * 0.5)) * 0.5;
  let cu = fract(hu / tw + stag) - 0.5;
  let cv = fract(hv / th) - 0.32;
  let dxs = cu;
  let dys = cv * 0.92;
  let rr = sqrt(dxs * dxs + dys * dys);
  let edge = smoothstep(0.33, 0.47, rr);
  let dome = 1.0 - edge;
  let bid = floor(hu / tw + stag) * 5.0 + row * 11.0;
  let vary = fract(sin(bid * 34.11) * 4113.7);
  var o: BrickOut;
  o.albedo = base * (0.74 + 0.30 * dome + 0.14 * vary) * (1.0 - 0.34 * edge);
  let slope = smoothstep(0.04, 0.40, rr) * dome;
  var dir = vec2<f32>(dxs, dys);
  if (rr > 1e-4) { dir = dir / rr; }
  let perturb = tU * dir.x + tV * dir.y;
  o.nrm = normalize(n + perturb * (slope * 0.95));
  return o;
}
fn gbEmblem(uv: vec2<f32>, base: vec3<f32>, codeF: f32) -> vec3<f32> {
  let vc = 0.17; let ru = 0.34; let rv = 0.085;
  let a = (uv.x - 0.5) / ru;
  let b = (uv.y - vc) / rv;
  let r = length(vec2<f32>(a, b));
  if (r > 1.18) { return base; }
  let white = vec3<f32>(0.95, 0.95, 0.92);
  if (abs(r - 0.92) < 0.13) { return white; }
  if (r >= 0.80) { return base; }
  var em = false;
  let code = i32(round(codeF));
  if (code >= 12) {
    em = (abs(r - 0.58) < 0.15) && !(b > 0.28 && abs(a) < 0.44);
  } else if (code == 11) {
    em = (abs(a - b) < 0.16 || abs(a + b) < 0.16) && r < 0.70;
  } else {
    let bd = length(vec2<f32>(a + 0.70, b * 0.9));
    let bow = (abs(bd - 0.55) < 0.12) && a < 0.05;
    let shaft = (abs(b) < 0.11) && a > -0.55 && a < 0.55;
    let hu = (abs(b - (0.55 - a)) < 0.13) && a > 0.12 && a < 0.55;
    let hd = (abs(b + (0.55 - a)) < 0.13) && a > 0.12 && a < 0.55;
    em = bow || shaft || hu || hd;
  }
  if (em) { return white; }
  return base;
}
fn staticVertex(ii: u32, p: vec3<f32>, n: vec3<f32>, uv: vec2<f32>, pivot: vec4<f32>, card: vec4<f32>) -> VsOut {
  let d = draws[ii];
  var o: VsOut;
  let normal = normalize((d.model * vec4<f32>(n, 0.0)).xyz);
  var rest = select(p, card.xyz, card.w > 0.0);
  // a grass blade (the meadow's turf and tufts, pattern 3) sinks under the
  // snow (lib/snow.wgsl): its height times what still shows
  if (d.params.w > 2.5 && d.params.w < 3.5) {
    rest.z = snowSunkGrass(rest.z, F.scene.x);
  }
  let flexibility = pivot.w * d.fade.w * windLeafScale;
  let pivotWorld = (d.model * vec4<f32>(pivot.xyz, 1.0)).xyz;
  // the gust at the patch, once for both poses (a frame's change is tiny)
  var gust = 0.0;
  if (flexibility != 0.0) {
    gust = windGustAt(pivotWorld.xy, F.wind, F.windDrift.xy);
  }
  var current = windLeaf((d.model * vec4<f32>(rest, 1.0)).xyz, normal,
    pivotWorld, d.model[3].xyz, flexibility, F.wind, gust);
  var previous = windLeaf((d.prevModel * vec4<f32>(rest, 1.0)).xyz, normal,
    (d.prevModel * vec4<f32>(pivot.xyz, 1.0)).xyz, d.prevModel[3].xyz, flexibility, F.previousWind, gust);
  o.cardBend = vec3<f32>(0.0);
  if (card.w > 1.5) {
    let corner = p - card.xyz;
    let side = max(max(abs(corner.x), abs(corner.z)), 1e-6);
    o.cardBend = leafCameraRight(F.viewProj) * (corner.x / side)
      + leafCameraUp(F.viewProj) * (corner.z / side);
  }
  if (card.w > 0.0) {
    current.position += leafCardOffset(p, card.xyz, vec2<f32>(length(d.model[0].xyz), length(d.model[2].xyz)),
      leafCameraRight(F.viewProj), leafCameraUp(F.viewProj));
    previous.position += leafCardOffset(p, card.xyz, vec2<f32>(length(d.prevModel[0].xyz), length(d.prevModel[2].xyz)),
      leafCameraRight(F.prevViewProj), leafCameraUp(F.prevViewProj));
  }
  o.wpos = current.position;
  o.pos = F.viewProj * vec4<f32>(current.position, 1.0);
  o.nrm = current.normal;
  o.uv = uv;
  o.inst = ii;
  o.clipNow = o.pos;
  o.clipPrev = F.prevViewProj * vec4<f32>(previous.position, 1.0);
  o.pos = vec4<f32>(o.pos.xy + F.jitter.xy * o.pos.w, o.pos.zw);
  o.metallic = d.albedoMetallic.a;
  if (card.w > 0.0) {
    o.metallic = 0.0;
    // a card its tree has lost: all its corners to one point outside the
    // clip volume, so it draws nothing (lib/wind.wgsl leafCardKept)
    if (!leafCardKept(card.xyz, pivot.xyz, d.model[3].xyz, d.albedoMetallic.a)) {
      o.pos = vec4<f32>(0.0, 0.0, -2.0, 1.0);
    }
  }
  return o;
}
@vertex
fn vs(@builtin(instance_index) ii: u32,
      @location(0) p: vec3<f32>, @location(1) n: vec3<f32>, @location(2) uv: vec2<f32>) -> VsOut {
  return staticVertex(ii, p, n, uv, vec4<f32>(0.0), vec4<f32>(0.0));
}
@vertex
fn vsFoliage(@builtin(instance_index) ii: u32,
      @location(0) p: vec3<f32>, @location(1) n: vec3<f32>, @location(2) uv: vec2<f32>,
      @location(3) pivot: vec4<f32>, @location(4) card: vec4<f32>) -> VsOut {
  return staticVertex(ii, p, n, uv, pivot, card);
}
// The pattern-modified albedo and normal of a static draw at this fragment
fn staticSurface(in: VsOut, d: DrawU) -> BrickOut {
  var n = normalize(in.nrm);
  // A round leaf card (a crown card, standing for a cluster of leaf masses):
  // its normal bent over a ball, the card's own at its middle and turned out
  // toward its edge, so its leaves are lit and shadowed in a round gradation
  // as the full cards' masses are (each card of those takes its mass's
  // ellipsoid normal)
  let bendSize = dot(in.cardBend, in.cardBend);
  if (bendSize > 0.0) {
    let out = in.cardBend * leafCardRoundness;
    let facing = sqrt(max(1.0 - min(dot(out, out), 1.0), 0.0));
    n = normalize(n * facing + out);
  }
  var o: BrickOut;
  o.albedo = d.albedoMetallic.rgb;
  o.nrm = n;
  if (d.params.w < -0.5) {
    // the image code: its layer, whether it paints grass and its tile
    // (surface_image_code.wgsl; Scene3d surfaceImageCode)
    let image = surfaceImageRef(d.params.w, in.uv);
    let paintsGrass = image.paintsGrass;
    let texel = surfacePictureGrad(image.layer, image.uv,
      dpdx(in.uv) * image.scale, dpdy(in.uv) * image.scale);
    if (texel.a < 0.5) { discard; }
    // the material's own normal picture, in the same part of its layer
    let normalLayer = staticNormalLayer(d);
    if (normalLayer >= 0 && staticNormalProjected(d) > 0.0) {
      o = surfaceProjectedNormalOnto(o, normalLayer, in.wpos, d, staticNormalProjected(d));
    } else if (normalLayer >= 0) {
      o = surfaceNormalOnto(o, normalLayer, image.uv, dpdx(in.uv) * image.scale,
        dpdy(in.uv) * image.scale, in.uv, in.wpos);
    }
    // On a material that paints grass, the material's color tints only the
    // texels painted as grass (a ground's season: its grass turns, its sand
    // and rock do not); elsewhere it tints the whole picture
    let tint = o.albedo;
    o.albedo *= texel.rgb;
    if (image.detail >= 0 && image.detail < 8) {
      o = surfaceDetailOnto(o, image.detail, in.uv, in.wpos);
    }
    // On a material that paints grass (a ground's), a texel of alpha about 0.75
    // is ground painted as grass: its color is the grass's base color, painted
    // here with the painted grass's own field and palette at this point
    // (grass_field.wgsl), as the blades' roots are, and lit by the blades' up
    // normal, so the blades melt into it. Alpha 1 is a plain texel; the filtered
    // alpha between them blends the two at the edge. Only there: a leaf's soft
    // cut-out edge passes through the same alphas, and was painted as a light
    // outline round every leaf.
    let painted = select(0.0, 1.0 - smoothstep(0.78, 0.95, texel.a), paintsGrass);
    if (paintsGrass) {
      o.albedo = texel.rgb;
    }
    if (painted > 0.0) {
      let paint = grassPaintAt(in.wpos.xy);
      // with the wind's shimmer rolling over it, as over the blades' roots
      let shimmer = grassPaintShimmer(windGustAt(in.wpos.xy, F.wind, F.windDrift.xy)) * F.weather.y;
      let ground = grassPaintColor(grassPaintRootValue(paint) + F.weather.w + shimmer, paint.y, tint * texel.rgb, 1.0, F.weather.z);
      o.albedo = mix(texel.rgb, ground, painted);
      o.nrm = normalize(mix(n, vec3<f32>(0.0, 0.0, 1.0), painted));
    }
  } else if (d.params.w > 9.5) {
    o.albedo = gbEmblem(in.uv, o.albedo, d.params.w);
  } else if (d.params.w > 2.5 && d.params.w < 3.5) {
    // A grass blade (GbufferRecord grassBladePattern): at its root the
    // terrain's own color where it stands (the painted ground's field,
    // grass_field.wgsl grassGroundColor round the instance color, which is
    // the ground there: its grass and any sand, mud or rock), lighter to
    // its tip by the factor the code carries, as the GPU grass
    // (grass_render.wgsl), so it grows out of the ground. The blade's
    // height is 1 - uv.y.
    let tip = 1.0 + (d.params.w - 3.0) * 10.0;
    let height = clamp(1.0 - in.uv.y, 0.0, 1.0);
    let ground = grassGroundColor(d.albedoMetallic.rgb, in.wpos.xy, RAE_GRASS_PATCH_SCALE,
      RAE_GRASS_PATCH_COVERAGE);
    // the tip leans toward green as it brightens, so a blade rooted in
    // paler ground (partly sand or mud, app3d/WalkerMeadow meadowEarth)
    // grows to a green tip, not a whitish one
    o.albedo = ground * mix(vec3<f32>(1.0), vec3<f32>(0.92, 1.06, 0.80) * tip, height);
    return o;
  } else if (d.params.w > 1.5) {
    o = gbRoofTiles(in.wpos, n, o.albedo);
  } else if (d.params.w > 0.5) {
    o = gbBrick(in.wpos, n, o.albedo);
  } else {
    // a plain material (no picture, no pattern) with its own normal picture,
    // over the mesh's coordinates
    let normalLayer = staticNormalLayer(d);
    if (normalLayer >= 0 && staticNormalProjected(d) > 0.0) {
      o = surfaceProjectedNormalOnto(o, normalLayer, in.wpos, d, staticNormalProjected(d));
    } else if (normalLayer >= 0) {
      o = surfaceNormalOnto(o, normalLayer, in.uv, dpdx(in.uv), dpdy(in.uv), in.uv, in.wpos);
    }
  }
  // snow on what faces up (lib/snow.wgsl): branches, trunks, the spruce's
  // tiers, rocks, roofs (a grass blade returned above: it sinks instead)
  o.albedo = snowOnTop(o.albedo, o.nrm, F.scene.x);
  return o;
}
