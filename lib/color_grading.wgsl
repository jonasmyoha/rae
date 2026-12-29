// lib/ColorGrading on the GPU: the primaries and the curves' hue step, the same formulas as its
// CPU reference (lib/ColorGrading.rae says them). A shader lists this file before its own (as
// lib/gpu/computeBounds.wgsl is listed) and calls these with its own numbers; it samples the
// curves' tables itself (colorCurvesTables' layout), where it binds them. Display colors, 0..1.

const colorGradingLumaWeights = vec3<f32>(0.2126, 0.7152, 0.0722);

// A color's hue (a fraction of a turn), saturation and value (HSV)
fn colorRgbToHsv(c: vec3<f32>) -> vec3<f32> {
  let most = max(c.r, max(c.g, c.b));
  let least = min(c.r, min(c.g, c.b));
  let delta = most - least;
  var s = 0.0;
  if (most > 0.0) {
    s = delta / most;
  }
  var h = 0.0;
  if (delta > 0.0) {
    if (most == c.r) {
      h = (c.g - c.b) / delta;
    } else if (most == c.g) {
      h = (c.b - c.r) / delta + 2.0;
    } else {
      h = (c.r - c.g) / delta + 4.0;
    }
    h = h / 6.0;
    h = h - floor(h);
  }
  return vec3<f32>(h, s, most);
}

fn colorHsvToRgb(hsv: vec3<f32>) -> vec3<f32> {
  let h6 = (hsv.x - floor(hsv.x)) * 6.0;
  let r = clamp(abs(h6 - 3.0) - 1.0, 0.0, 1.0);
  let g = clamp(2.0 - abs(h6 - 2.0), 0.0, 1.0);
  let b = clamp(2.0 - abs(h6 - 4.0), 0.0, 1.0);
  return hsv.z * (vec3<f32>(1.0 - hsv.y) + hsv.y * vec3<f32>(r, g, b));
}

// The channels: offset, lift and gain, gamma as its exponent (2^(-2 gamma)), contrast about the
// pivot, then the balance (temperature and tint as a factor a channel)
fn colorPrimaryChannels(
  color: vec3<f32>,
  lift: vec3<f32>,
  exponent: vec3<f32>,
  gain: vec3<f32>,
  offset: vec3<f32>,
  balance: vec3<f32>,
  contrast: f32,
  pivot: f32
) -> vec3<f32> {
  var x = color + offset;
  x = gain * (x + lift * (vec3<f32>(1.0) - x));
  x = pow(max(x, vec3<f32>(0.0)), exponent);
  x = (x - vec3<f32>(pivot)) * contrast + vec3<f32>(pivot);
  return x * balance;
}

// After the channels: shadows and highlights (extra.x, extra.y), saturation, color boost
// (extra.z), hue (a turn) and luminance mix (against `input`'s luma), clamped; each skipped at
// its neutral value
fn colorPrimariesFinish(
  graded: vec3<f32>,
  input: vec3<f32>,
  saturation: f32,
  extra: vec3<f32>,
  hue: f32,
  lumaMix: f32
) -> vec3<f32> {
  var x = graded;
  if (extra.x != 0.0 || extra.y != 0.0) {
    let l = clamp(dot(x, colorGradingLumaWeights), 0.0, 1.0);
    x = x + vec3<f32>(extra.x * 0.25 * (1.0 - l) * (1.0 - l) + extra.y * 0.25 * l * l);
  }
  let luma = dot(x, colorGradingLumaWeights);
  x = vec3<f32>(luma) + saturation * (x - vec3<f32>(luma));
  if (extra.z != 0.0) {
    let s = colorRgbToHsv(clamp(x, vec3<f32>(0.0), vec3<f32>(1.0))).y;
    let boost = 1.0 + extra.z * (1.0 - s);
    let boostLuma = dot(x, colorGradingLumaWeights);
    x = vec3<f32>(boostLuma) + boost * (x - vec3<f32>(boostLuma));
  }
  if (hue != 0.0) {
    var hsv = colorRgbToHsv(clamp(x, vec3<f32>(0.0), vec3<f32>(1.0)));
    hsv.x = hsv.x + hue;
    x = colorHsvToRgb(hsv);
  }
  if (lumaMix != 1.0) {
    x = x + vec3<f32>((dot(input, colorGradingLumaWeights) - dot(x, colorGradingLumaWeights)) * (1.0 - lumaMix));
  }
  return clamp(x, vec3<f32>(0.0), vec3<f32>(1.0));
}

// The hue and luma curves' step (the curves' values already read at the color's hue and luma):
// the hue turned by byHue.x, the saturation times byHue.y and lumaSaturation (luma vs saturation's
// factor times saturation vs saturation's, colorCurvesSaturationTable), the value times
// 1 + (byHue.z - 1) * saturation; clamped
fn colorCurvesHueStep(custom: vec3<f32>, byHue: vec4<f32>, lumaSaturation: f32) -> vec3<f32> {
  let hsv = colorRgbToHsv(custom);
  let turned = vec3<f32>(hsv.x + byHue.x, clamp(hsv.y * byHue.y * lumaSaturation, 0.0, 1.0), hsv.z * (1.0 + (byHue.z - 1.0) * hsv.y));
  return clamp(colorHsvToRgb(turned), vec3<f32>(0.0), vec3<f32>(1.0));
}
