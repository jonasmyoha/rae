// The static G-buffer fragment: writes the surface attributes (composed after
// gbuffer_static_surface.wgsl).
struct FsOut {
  @location(0) gba: vec4<f32>,
  @location(1) gbb: vec4<f32>,
  @location(2) gbc: vec4<f32>,
};
@fragment
fn fs(in: VsOut) -> FsOut {
  let d = draws[in.inst];
  // a negative roughness marks a material asking for the sky's rim light
  // (GbufferRecord packedRoughness): z 0.1 tells the lighting so
  let rimZ = select(0.5, 0.1, d.params.x < 0.0);
  let now = in.clipNow.xy / in.clipNow.w;
  let prev = in.clipPrev.xy / in.clipPrev.w;
  let motion = (now - prev) * vec2<f32>(0.5, -0.5);
  let mEnc = clamp(motion, vec2<f32>(-0.5), vec2<f32>(0.5)) + vec2<f32>(0.50196078);
  let surface = staticSurface(in, d);
  // (a surface detail's roughness factor: gbuffer_static_surface.wgsl)
  // Wet in the rain (Gbuffer setGbufferWetness, F.weather.x): a surface facing up (a deck, a road, a
  // roof) under a film of water, its roughness toward the water's (0.12) and a little darker, as the
  // ground is (terrain_kinds.wgsl), so it takes the sky's and the screen's reflections
  // (ScreenReflections)
  let wet = F.weather.x * clamp((surface.nrm.z - 0.5) / 0.4, 0.0, 1.0);
  // and the rain's rings on that film where its drops fall (lib/rain_ripples.wgsl)
  let rings = rainRipples(in.wpos.xy, F.rain.y, F.rain.x) * wet;
  let wetNormal = normalize(surface.nrm + vec3<f32>(rings, 0.0));
  let dryRough = abs(d.params.x) * (1.0 - surface.roughnessCut);
  let rough = clamp(mix(dryRough, 0.12, 0.7 * wet), 0.045, 1.0);
  // A level of detail fading in or out (fade_dither.wgsl)
  if (!fadeKeeps(d.fade, in.pos.xy, fadeFrameOffset(F.jitter.xy))) {
    discard;
  }
  let octB = octEncode(wetNormal);
  var o: FsOut;
  o.gba = vec4<f32>(octB.x, octB.y, rimZ, staticShadingMode(d));
  // a toon surface's relief (toonReliefShade): its normal picture's grooves as lines
  var albedo = surface.albedo;
  if (staticShadingMode(d) > 0.66) {
    albedo *= toonReliefShade(surface.relief);
  }
  o.gbb = vec4<f32>(albedo * mix(1.0, 0.8, wet), rough);
  o.gbc = vec4<f32>(mEnc.x, mEnc.y,
                     clamp(in.metallic, 0.0, 1.0), d.params.y);
  return o;
}
