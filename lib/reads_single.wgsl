// The composed switch of the shaders that may read neighboring texels four at a time: off, the
// reads one at a time (RAE_GATHER=0, for comparing; reads_gathered.wgsl is the default).
const gatherReads: bool = false;
