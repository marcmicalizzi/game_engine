// **Test only**: the deformed-vertex pool pass at the group width it had before R303, 128 threads
// a group, compiled from the same source as the shipped module (deform.slang, `k_deform_group`).
// `deform_tests.cpp` dispatches it and the shipped module of 64 over the same entries, a cluster
// wider than either group among them, and requires the same pool and normal-pool bytes. It ships
// in no renderer.
#define DEFORM_GROUP_THREADS 128
#include "deform.slang"
