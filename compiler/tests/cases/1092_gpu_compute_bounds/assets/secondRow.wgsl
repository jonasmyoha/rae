// The elements past the first row of 65535 workgroups (of one invocation):
// results[index - 65535] = index
@group(0) @binding(1) var<storage, read_write> results: array<u32>;

@compute @workgroup_size(computeWorkgroupSize)
fn main(@builtin(global_invocation_id) globalId: vec3<u32>) {
  if (!computeElementInRange(globalId)) { return; }
  let index = computeElementIndex(globalId);
  if (index >= 65535u) {
    results[index - 65535u] = index;
  }
}
