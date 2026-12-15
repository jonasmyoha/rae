// The composed switch of the shaders that may read neighboring texels four at a time (a
// textureGather, or one bilinear read between texels): on. RAE_GATHER=0 composes
// reads_single.wgsl instead (gpu/DeviceFeatures gatherReadsWanted), the reads one at a time.
const gatherReads: bool = true;
