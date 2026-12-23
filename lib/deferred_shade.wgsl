// The surface shading both main passes run (forward-rae-1): the deferred
// lighting pass (deferred_light.wgsl) calls shadeSurface with what the G-buffer
// holds for a pixel, a forward material's fragment entry (forward_static.wgsl)
// with what it just computed, so the two paths shade the same. A PART of a
// composition: the includer declares the bindings these functions read, `L`
// (LightU), `SH` (ShadowU), `shadowTex` and `shadowSamp`, at its own binding
// numbers, and composes the precision prelude, gbuffer_octahedral.wgsl,
// sky_hosek.wgsl and deferred_uniforms.wgsl in front. It also declares
// `cloudShadowTex`, the clouds' shadow map (lib/CloudShadow).
fn shadowCascadeIndex(viewDepth: f32, count: i32) -> i32 {
  var c = 0;
  if (viewDepth > SH.splitFar.x) { c = 1; }
  if (viewDepth > SH.splitFar.y) { c = 2; }
  if (viewDepth > SH.splitFar.z) { c = 3; }
  return c;
}
fn cascadeTexel(c: i32) -> f32 {
  if (c == 1) { return SH.texelWorld.y; }
  if (c == 2) { return SH.texelWorld.z; }
  if (c == 3) { return SH.texelWorld.w; }
  return SH.texelWorld.x;
}
fn cascadeDepthRange(c: i32) -> f32 {
  if (c == 1) { return SH.depthRange.y; }
  if (c == 2) { return SH.depthRange.z; }
  if (c == 3) { return SH.depthRange.w; }
  return SH.depthRange.x;
}
// The receiving surface's light-space depth slope (render-perf-7): the plane
// through the pixel with its G-buffer normal, mapped by the cascade's
// orthographic (so linear) view-projection, as d(depth)/d(uv). Each PCF tap
// compares against the depth of that plane under the tap rather than the
// pixel's own depth, so a slope does not shadow itself and no normal offset
// is needed: contacts stay attached. (dpdx/dpdy would give the same plane,
// but the lighting's early returns make the control flow non-uniform.)
fn receiverSlope(c: i32, N: vec3<f32>, maxSlope: f32) -> vec2<f32> {
  var t1 = cross(N, vec3<f32>(0.0, 0.0, 1.0));
  if (dot(t1, t1) < 1e-6) { t1 = cross(N, vec3<f32>(1.0, 0.0, 0.0)); }
  t1 = normalize(t1);
  let t2 = cross(N, t1);
  let m = SH.lightViewProj[c];
  let a = (m * vec4<f32>(t1, 0.0)).xyz;
  let b = (m * vec4<f32>(t2, 0.0)).xyz;
  let n = cross(a, b);
  if (abs(n.z) < 1e-8) { return vec2<f32>(0.0); }
  // ndc.x = 2u - 1 and ndc.y = 1 - 2v
  let slope = vec2<f32>(-2.0 * n.x / n.z, 2.0 * n.y / n.z);
  let length2 = dot(slope, slope);
  if (length2 > maxSlope * maxSlope) { return slope * (maxSlope / sqrt(length2)); }
  return slope;
}
// The fraction of each cascade's depth range over which it hands over to the
// next one (or, for the last, fades out to unshadowed)
const CASCADE_BLEND_BAND = 0.12;
// Where cascade c's depth range starts: the previous split, 0 for the first
fn cascadeStartAt(c: i32) -> f32 {
  if (c == 1) { return SH.splitFar.x; }
  if (c == 2) { return SH.splitFar.y; }
  if (c == 3) { return SH.splitFar.z; }
  return 0.0;
}
// How far into cascade c's hand-over band `viewDepth` is: 0 before the band,
// 1 at the split. The band is the last CASCADE_BLEND_BAND of the cascade's
// range, so a near cascade blends over a short distance and a far one over a
// long one.
fn cascadeBlend(c: i32, viewDepth: f32) -> f32 {
  let far = cascadeSplitAt(c);
  let band = (far - cascadeStartAt(c)) * CASCADE_BLEND_BAND;
  return clamp((viewDepth - (far - band)) / max(band, 1e-4), 0.0, 1.0);
}
// Four taps of the hardware 2x2 compare, 0.75 texel either side: a smooth
// footprint of about 3.5 texels for 4 lookups (the PCSS filter was 8 blocker
// + 12 PCF taps per pixel). 1 (lit) outside the cascade's map.
fn cascadeVisibility(c: i32, wpos: vec3<f32>, N: vec3<f32>) -> f32 {
  let lp = SH.lightViewProj[c] * vec4<f32>(wpos, 1.0);
  let ndc = lp.xyz / lp.w;
  let uv = vec2<f32>(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
  if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ndc.z > 1.0) { return 1.0; }
  let res = SH.shadowCfg.y;
  // One texel of world size, in this cascade's depth units
  let texelDepth = cascadeTexel(c) / max(cascadeDepthRange(c), 1e-4);
  // At most a slope of 8 texel-depths per texel (grazing light)
  let slope = receiverSlope(c, N, 8.0 * texelDepth * res);
  // The hardware compare reads 2x2 texels around each tap, up to 0.7 texel
  // off the tap, where the plane is already deeper or shallower.
  let bias = 0.5 * texelDepth + 0.75 * length(slope) / res;
  var sum = 0.0;
  for (var i = 0; i < 4; i = i + 1) {
    let d = (vec2<f32>(f32(i & 1), f32(i >> 1u)) * 1.5 - vec2<f32>(0.75)) / res;
    let reference = ndc.z + dot(slope, d) - bias;
    sum = sum + textureSampleCompareLevel(shadowTex, shadowSamp, uv + d, c, reference);
  }
  return sum * 0.25;
}
// The sun's visibility at a surface point: its cascade's lookup, mixed with
// the next cascade's across the hand-over band (a second lookup only there),
// so the change in shadow sharpness at a split is a gradient, not a line. The
// last cascade fades to lit across its band instead of stopping at an edge.
fn sunVisibility(wpos: vec3<f32>, N: vec3<f32>, viewDepth: f32) -> f32 {
  let count = i32(SH.shadowCfg.x);
  if (count <= 0) { return 1.0; }
  let c = shadowCascadeIndex(viewDepth, count);
  if (c >= count) { return 1.0; }
  let visibility = cascadeVisibility(c, wpos, N);
  let blend = cascadeBlend(c, viewDepth);
  if (blend <= 0.0) { return visibility; }
  var next = 1.0;
  if (c + 1 < count) { next = cascadeVisibility(c + 1, wpos, N); }
  return mix(visibility, next, blend);
}
// The cascade debug view (SH.shadowCfg.w, setShadowCascadeDebug): red, green,
// blue and yellow from the camera out
fn cascadeDebugColor(c: i32) -> vec3<f32> {
  if (c == 1) { return vec3<f32>(0.25, 0.95, 0.3); }
  if (c == 2) { return vec3<f32>(0.3, 0.55, 1.0); }
  if (c == 3) { return vec3<f32>(1.0, 0.85, 0.2); }
  return vec3<f32>(1.0, 0.3, 0.25);
}
fn cascadeSplitAt(c: i32) -> f32 {
  if (c == 1) { return SH.splitFar.y; }
  if (c == 2) { return SH.splitFar.z; }
  if (c == 3) { return SH.splitFar.w; }
  return SH.splitFar.x;
}
// Each cascade's area tinted in its color, a line in that color where the
// cascade ends (the cascade switch; the last line is where shadows stop) and
// each shadow map's square outlined in its color, 3 of its texels wide
fn shadowCascadeDebug(radiance: vec3<f32>, wpos: vec3<f32>, viewDepth: f32) -> vec3<f32> {
  let count = i32(SH.shadowCfg.x);
  if (count <= 0) { return radiance; }
  var color = radiance;
  let c = shadowCascadeIndex(viewDepth, count);
  // A color filter, so the shading and the shadows still read under it
  if (c < count) {
    // Across the hand-over band the tint blends into the next cascade's
    // color (into none after the last), as the shadow lookup does
    var tint = cascadeDebugColor(c);
    var nextTint = vec3<f32>(1.0);
    if (c + 1 < count) { nextTint = cascadeDebugColor(c + 1); }
    tint = mix(tint, nextTint, cascadeBlend(c, viewDepth));
    color = radiance * (vec3<f32>(0.15) + 0.85 * tint);
  }
  let lineWidth = max(viewDepth * 0.004, 0.03);
  for (var i = 0; i < 4; i = i + 1) {
    if (i < count && abs(viewDepth - cascadeSplitAt(i)) < lineWidth) { color = cascadeDebugColor(i) * 0.7; }
  }
  let res = SH.shadowCfg.y;
  for (var i = 0; i < 4; i = i + 1) {
    if (i < count) {
      let lp = SH.lightViewProj[i] * vec4<f32>(wpos, 1.0);
      let ndc = lp.xyz / lp.w;
      let uv = vec2<f32>(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
      let edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
      if (edge >= 0.0 && edge * res < 3.0) { color = cascadeDebugColor(i) * 0.7; }
    }
  }
  return color;
}
// render-perf-12: color and shading arithmetic is `half` (the precision
// prelude composed in front: f16 with shader-f16, else f32). Depth, the
// world-position reconstruction, shadows, the AO upsample weights, the sky and
// the GGX specular term stay f32: GGX reaches ~7.8e4 for a smooth surface,
// above f16's 65504, and its small-roughness terms underflow.
const PI = 3.14159265;
const RAE_RIM_STRENGTH = 0.55;
const RAE_RIM_POWER = 3.2;
const RAE_AO_CONTACT = 0.5;
fn dGGX(NoH: f32, rough: f32) -> f32 {
  let a = rough * rough;
  let a2 = a * a;
  let d = NoH * NoH * (a2 - 1.0) + 1.0;
  return a2 / (PI * d * d + 1e-5);
}
fn gSmith(NoV: half, NoL: half, rough: half) -> half {
  let k = (rough + 1.0) * (rough + 1.0) / 8.0;
  let gv = NoV / (NoV * (1.0 - k) + k);
  let gl = NoL / (NoL * (1.0 - k) + k);
  return gv * gl;
}
fn fresnel(VoH: half, f0: half3) -> half3 {
  // (a rounded dot may be a hair over 1, and pow of less than 0 is no number)
  return f0 + (half3(1.0) - f0) * pow(max(1.0 - VoH, 0.0), 5.0);
}
fn envBrdf(f0: half3, rough: half, NoV: half) -> half3 {
  let c0 = half4(-1.0, -0.0275, -0.572, 0.022);
  let c1 = half4(1.0, 0.0425, 1.04, -0.04);
  let r = rough * c0 + c1;
  let a004 = min(r.x * r.x, exp2(-9.28 * NoV)) * r.x + r.y;
  let ab = half2(-1.04, 1.04) * a004 + r.zw;
  return f0 * ab.x + half3(ab.y);
}
// One surface to shade. `mode` is the G-buffer's shading-mode channel (lit,
// emissive, unlit, toon); `ao` is the material occlusion (1 when emissive);
// `ssao` the screen-space AO (1 where there is none, as in the forward pass).
struct ShadedSurface {
  wpos: vec3<f32>,
  N: vec3<f32>,
  albedo: vec3<f32>,
  metallic: f32,
  rough: f32,
  ao: f32,
  emissive: f32,
  mode: f32,
  ssao: f32,
  // 1: the sky's rim light here (the G-buffer's z channel below 0.25, a
  // material asking for it; 0 by default: the image-based light's Fresnel
  // lights the edges now)
  rim: f32,
};
// How much of the key light the clouds let through at `wpos` (the clouds'
// shadow map, lib/CloudShadow; read with four loads and blended between
// them, so the map needs no sampler): the map's average beyond its edge,
// faded to it over the last tenth
fn cloudSunLight(wpos: vec3<f32>) -> f32 {
  if (L.clouds.x <= 0.001) { return 1.0; }
  let average = textureLoad(cloudShadowTex, vec2<i32>(0, i32(cloudShadowTexels)), 0).x;
  let at = (cloudShadowPlane(wpos) - cloudShadowOrigin()) / cloudShadowSpan() * cloudShadowTexels - 0.5;
  let edge = min(min(at.x, at.y), min(cloudShadowTexels - 1.0 - at.x, cloudShadowTexels - 1.0 - at.y));
  if (edge <= 0.0) { return average; }
  let cell = vec2<i32>(floor(at));
  let f = at - floor(at);
  let a = textureLoad(cloudShadowTex, cell, 0).x;
  let b = textureLoad(cloudShadowTex, cell + vec2<i32>(1, 0), 0).x;
  let c = textureLoad(cloudShadowTex, cell + vec2<i32>(0, 1), 0).x;
  let d = textureLoad(cloudShadowTex, cell + vec2<i32>(1, 1), 0).x;
  let here = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
  return mix(average, here, smoothstep(0.0, cloudShadowTexels * 0.1, edge));
}
// The light the clouds let through on the map's average (1 with no clouds)
fn cloudSunAverage() -> f32 {
  if (L.clouds.x <= 0.001) { return 1.0; }
  return textureLoad(cloudShadowTex, vec2<i32>(0, i32(cloudShadowTexels)), 0).x;
}
// The share of the sky's light under the clouds: it falls less than the
// sun's (half under a full cover), by the cloud the map holds on average
fn cloudSkyLight() -> f32 {
  if (L.clouds.x <= 0.001) { return 1.0; }
  return 1.0 - 0.5 * textureLoad(cloudShadowTex, vec2<i32>(0, i32(cloudShadowTexels)), 0).y;
}
// The sky's diffuse light round `n` (lib/SkyIrradiance: nine coefficients
// summed by the normal's products), the cosine-weighted mean radiance there in
// the ambient's units; false in `.w` when the app gave none
fn skyIrradianceAt(n: vec3<f32>) -> vec4<f32> {
  let given = dot(abs(L.irradiance[0].xyz), vec3<f32>(1.0)) > 0.0;
  let e = L.irradiance[0].xyz
    + L.irradiance[1].xyz * n.y + L.irradiance[2].xyz * n.z + L.irradiance[3].xyz * n.x
    + L.irradiance[4].xyz * (n.x * n.y) + L.irradiance[5].xyz * (n.y * n.z)
    + L.irradiance[6].xyz * (3.0 * n.z * n.z - 1.0) + L.irradiance[7].xyz * (n.x * n.z)
    + L.irradiance[8].xyz * (n.x * n.x - n.y * n.y);
  return vec4<f32>(max(e, vec3<f32>(0.0)), select(0.0, 1.0, given));
}
// The sky as a mirror sees it along `dir` (the image-based light's specular):
// the sky model's own light and the night sky, as skyColor has them but
// without the sun's and the moon's discs (their light comes as the key
// light); below the horizon the ground's light
fn skyReflection(dir: vec3<f32>) -> vec3<f32> {
  let kind = L.skyParams.x;
  var toSun = normalize(-L.sunDir.xyz);
  if (dot(L.skySun.xyz, L.skySun.xyz) > 0.25) { toSun = normalize(L.skySun.xyz); }
  // (the models are fitted above the horizon: a ray under it reads the horizon's)
  let up = normalize(vec3<f32>(dir.x, dir.y, max(dir.z, 0.02)));
  var c = L.clearColor.rgb;
  if (kind > 1.5 && kind < 2.5) { c = skyProcedural(up, toSun, L.skyParams.y) * L.camPos.w; }
  if (kind > 2.5 && kind < 3.5) { c = skyStylized(up, toSun); }
  if (kind > 3.5) { c = skyHosek(up, toSun) * L.camPos.w; }
  c = c * L.skyParams.z;
  if (kind > 1.5) {
    let night = 1.0 - clamp(L.skyParams.z, 0.0, 1.0);
    let height = clamp(up.z, 0.0, 1.0);
    let nightSky = mix(vec3<f32>(400.0, 560.0, 1000.0), vec3<f32>(120.0, 200.0, 520.0), height)
      * (0.35 + 2.4 * L.night.x) * L.camPos.w;
    c = c + nightSky * night;
  }
  return mix(L.ambGround.rgb, c, smoothstep(-0.08, 0.03, dir.z));
}
// How rough a surface is before its reflection is the sky's diffuse light
// round the reflected ray rather than a mirror's (a stand-in for a filtered
// environment's mip levels)
const RAE_ENV_BLUR = 0.75;
// The radiance of a surface (linear HDR), fog included
fn shadeSurface(s: ShadedSurface) -> vec3<f32> {
  let mode = s.mode;
  let isUnlit = mode > 0.5 && mode < 0.83;
  let isToon = mode > 0.83;
  if (isUnlit) {
    return s.albedo;
  }
  let albedo = half3(s.albedo);
  let wpos = s.wpos;
  let N = s.N;
  let metallic = half(clamp(s.metallic, 0.0, 1.0));
  let roughF = clamp(s.rough, 0.045, 1.0);
  let rough = half(roughF);
  let ao = half(s.ao);
  let emissive = half(s.emissive);
  let ssao = half(s.ssao);
  let V = normalize(L.camPos.xyz - wpos);
  let Ldir = normalize(-L.sunDir.xyz);
  let H = normalize(V + Ldir);
  let NoVf = max(dot(N, V), 1e-4);
  let NoLf = max(dot(N, Ldir), 0.0);
  let NoV = half(NoVf);
  let NoL = half(NoLf);
  let NoH = max(dot(N, H), 0.0);
  let VoH = half(max(dot(V, H), 0.0));
  let Nh = half3(N);
  let f0 = mix(half3(0.04), albedo, metallic);
  let Fs = fresnel(VoH, f0);
  // The specular lobe in f32 (see above), clamped like the radiance before
  // it joins the half sum
  let specF = dGGX(NoH, roughF) * f32(gSmith(NoV, NoL, rough)) * vec3<f32>(Fs) / max(4.0 * NoVf * NoLf, 1e-4);
  let kd = (half3(1.0) - Fs) * (1.0 - metallic);
  let sunVisF = sunVisibility(wpos, N, length(L.camPos.xyz - wpos));
  let sunVis = half(sunVisF);
  // the clouds' shadow and their dimming of the sky's light
  let cloudSun = cloudSunLight(wpos);
  let skyUnder = half(cloudSkyLight());
  let directF = (vec3<f32>(kd * albedo) / PI + specF) * L.sunColor.rgb * NoLf * sunVisF * cloudSun;
  let direct = half3(min(directF, vec3<f32>(60000.0)));
  let hemi = mix(half3(L.ambGround.rgb), half3(L.ambSky.rgb), Nh.z * 0.5 + 0.5) * skyUnder;
  let ambF = envBrdf(f0, rough, NoV);
  let hl = half(dot(N, Ldir) * 0.5 + 0.5);
  let toonT1 = smoothstep(half(0.0), half(0.03), clamp(hl - 0.50, 0.0, 1.0));
  let toonT2 = smoothstep(half(0.0), half(0.07), clamp(hl - 0.62, 0.0, 1.0));
  let shadeTint = mix(half3(1.0), half3(normalize(max(L.ambSky.rgb, vec3<f32>(0.001))) * 1.732), half(0.5));
  let toonLit = albedo;
  let toonMid = albedo * 0.62 * shadeTint;
  let toonDeep = albedo * 0.34 * shadeTint;
  var toonCol = mix(toonMid, toonLit, toonT2);
  toonCol = mix(toonDeep, toonCol, toonT1);
  // a toon band is in a cloud's shadow only where it is darker than the
  // clouds are on average: an even overcast keeps its lit bands
  let cloudBand = half(clamp(cloudSun / max(cloudSunAverage(), 0.05), 0.0, 1.0));
  toonCol = mix(toonDeep, toonCol, mix(half(1.0), sunVis * cloudBand, half(0.85)));
  let toonLight = half3(L.sunColor.rgb * cloudSun) * 0.34 + hemi * 0.75;
  let toonShaded = toonCol * toonLight;
  // The image-based light (lib/SkyIrradiance): the sky's diffuse light round
  // the normal, and its specular along the reflected ray by roughness (a
  // mirror sees the sky there, a rough surface the sky's light round it),
  // through the split-sum term (envBrdf, Fresnel); the two-colour hemisphere
  // where the app gave no coefficients
  let shN = skyIrradianceAt(N);
  var diffuseEnv = hemi;
  var specularEnv = hemi;
  if (shN.w > 0.5) {
    let R = reflect(-V, N);
    let shR = skyIrradianceAt(R).xyz;
    let blur = smoothstep(0.0, RAE_ENV_BLUR, roughF);
    diffuseEnv = half3(min(shN.xyz, vec3<f32>(60000.0))) * skyUnder;
    specularEnv = half3(min(mix(skyReflection(R), shR, blur), vec3<f32>(60000.0))) * skyUnder;
  }
  let ambient = (diffuseEnv * albedo * (1.0 - metallic) + specularEnv * ambF) * ao * ssao;
  let emit = albedo * emissive;
  let rimF = pow(clamp(1.0 - NoV, half(0.0), half(1.0)), half(RAE_RIM_POWER));
  let rimUp = 1.0 - clamp(Nh.z, half(0.0), half(1.0));
  let rim = half3(L.ambSky.rgb) * skyUnder * (rimF * rimUp * RAE_RIM_STRENGTH) * half(s.rim);
  let contactAO = mix(half(1.0), ao * ssao, half(RAE_AO_CONTACT));
  let castShadowAmb = mix(half(1.0), sunVis, half(SH.shadowCfg.z));
  var lit = direct * contactAO + ambient * castShadowAmb + emit + rim;
  if (isToon) { lit = toonShaded * mix(half(1.0), ao * ssao, half(0.6)); }
  var radiance = clamp(vec3<f32>(lit), vec3<f32>(0.0), vec3<f32>(64000.0));
  if (SH.shadowCfg.w > 0.5) {
    radiance = shadowCascadeDebug(radiance, wpos, length(L.camPos.xyz - wpos));
  }
  if (L.clearColor.w > 0.5) {
    let fogDist = length(L.camPos.xyz - wpos);
    let fogT = clamp((fogDist - L.sunColor.w) / max(L.ambSky.w - L.sunColor.w, 0.001), 0.0, 1.0);
    radiance = mix(radiance, L.clearColor.rgb, fogT);
  }
  if (L.mist.w > 0.5) {
    radiance = applyMist(radiance, wpos);
  }
  return radiance;
}
// How much of the light arriving from `cosAngle` (the cosine between the
// way to the eye's ray and the way to the light) the mist scatters along
// the ray: Henyey-Greenstein, mostly forward (g 0.6), so the mist glows
// toward the sun and is darker away from it; per steradian
const MIST_FORWARD: f32 = 0.6;
fn mistPhase(cosAngle: f32) -> f32 {
  let g2 = MIST_FORWARD * MIST_FORWARD;
  let d = max(1.0 + g2 - 2.0 * MIST_FORWARD * cosAngle, 0.0001);
  return (1.0 - g2) / (12.566371 * d * sqrt(d));
}
// Height mist (RendererMist): its density falls off exponentially with
// height above a base, so the optical depth along the ray from the eye to
// `wpos` has a closed form. The mist hides what is behind it and adds the
// light it scatters toward the eye: the light from all round (the sky above
// and the lit ground below, tinted and paled; L.night.yzw, computed with
// each sky model's own light) and the key light's (the sun, or the moon at
// night) by its phase function. All of it is exposed, so the same mist
// looks the same under every sky.
fn applyMist(radiance: vec3<f32>, wpos: vec3<f32>) -> vec3<f32> {
  let toP = wpos - L.camPos.xyz;
  let d = max(length(toP), 0.001);
  let dir = toP / d;
  let falloff = max(L.mist.y, 0.00001);
  let atEye = L.mist.x * exp(clamp(-falloff * (L.camPos.z - L.mist.z), -40.0, 20.0));
  let climb = clamp(falloff * toP.z, -20.0, 40.0);
  var depth = atEye * d;
  if (abs(climb) > 0.0001) {
    depth = atEye * d * (1.0 - exp(-climb)) / climb;
  }
  let amount = 1.0 - exp(-max(depth, 0.0));
  let toLight = normalize(-L.sunDir.xyz);
  // under the clouds the mist is lit by the light they let through on average
  let mistLight = L.night.yzw * cloudSkyLight() + L.sunColor.rgb * cloudSunLight(L.camPos.xyz) * mistPhase(dot(dir, toLight));
  return mix(radiance, mistLight, amount);
}
