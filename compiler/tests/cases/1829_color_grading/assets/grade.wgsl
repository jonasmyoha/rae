// The case's kernel: lib/color_grading.wgsl on one color an invocation. The buffer holds 24
// parameter words, then the input colors (four floats each), then as many outputs. Mode (word
// 23) 0: the primaries (words 0-22: lift, exponent, gain, offset, balance, contrast, pivot,
// saturation, shadows, highlights, color boost, hue, luminance mix); 1: the curves' hue step
// (byHue in words 0-2, luma vs saturation in word 15).
@group(0) @binding(1) var<storage, read_write> words: array<f32>;

fn word3(at: u32) -> vec3<f32> {
  return vec3<f32>(words[at], words[at + 1u], words[at + 2u]);
}

@compute @workgroup_size(computeWorkgroupSize)
fn main(@builtin(global_invocation_id) globalId: vec3<u32>) {
  if (!computeElementInRange(globalId)) { return; }
  let index = computeElementIndex(globalId);
  let count = computeBounds.count;
  let color = word3(24u + index * 4u);
  var result = vec3<f32>(0.0);
  if (words[23] == 0.0) {
    let channels = colorPrimaryChannels(color, word3(0u), word3(3u), word3(6u), word3(9u), word3(12u), words[15], words[16]);
    result = colorPrimariesFinish(channels, color, words[17], word3(18u), words[21], words[22]);
  } else {
    result = colorCurvesHueStep(color, vec4<f32>(word3(0u), 0.0), words[15]);
  }
  let out = 24u + count * 4u + index * 4u;
  words[out] = result.x;
  words[out + 1u] = result.y;
  words[out + 2u] = result.z;
  words[out + 3u] = 1.0;
}
