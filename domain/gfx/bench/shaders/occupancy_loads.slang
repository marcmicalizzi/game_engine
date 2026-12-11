// The arithmetic and dependent-read reference loads (roadmap R286; occupancy_common.slang says
// what the two forms of each are).

#include "occupancy_common.slang"

// Arithmetic: four independent FMA recurrences, so a thread has four instructions in flight
// (instruction-level parallelism 4), the shape of a shading loop's arithmetic.
uint step_arith(uint seed) {
  float a = unit_float(seed);
  float b = unit_float(mix(seed + 1u));
  float c = unit_float(mix(seed + 2u));
  float d = unit_float(mix(seed + 3u));
  const uint n = g_push.steps;
  for (uint i = 0; i < n; ++i) {
    a = fma(a, 0.9993f, 0.0007f);
    b = fma(b, 0.9991f, 0.0011f);
    c = fma(c, 0.9989f, 0.0013f);
    d = fma(d, 0.9987f, 0.0017f);
  }
  return asuint(a) ^ asuint(b) ^ asuint(c) ^ asuint(d) ^ seed;
}

// Dependent reads: each address is the last value read, through a buffer far larger than the
// caches, so every step waits a memory latency with one load in flight a thread.
uint step_reads(uint seed) {
  uint* data = (uint*)g_push.data;
  const uint mask = g_push.mask;
  uint index = seed & mask;
  const uint n = g_push.steps;
  for (uint i = 0; i < n; ++i) {
    index = (data[index] + i) & mask;
  }
  return index ^ seed;
}

// Fills the dependent reads' buffer, each word a hash of its own index: `threads` threads, each
// every `threads`-th word, since a gigabyte of words is more groups than one dispatch may have.
[shader("compute")]
[numthreads(128, 1, 1)]
void fill_chain(uint3 id : SV_DispatchThreadID) {
  uint* data = (uint*)g_push.data;
  for (uint i = id.x; i <= g_push.mask; i += g_push.threads) {
    data[i] = mix(i ^ 0x2545f491u);
  }
}

OCCUPANCY_LOAD(step_arith, 76, arith_few, arith_many, arith_few_most, arith_most)
OCCUPANCY_LOAD(step_reads, 88, reads_few, reads_many, reads_few_most, reads_most)

// The arithmetic's sweep (the watts against the issue rate, R286): its many form at three more
// amounts of live state, which the driver gave 36, 61 and 120 registers on the RTX 5090 (48, 32 and
// 16 warps an SM), so the board's power can be read against the issue rate as the slots fill.
// The K links are a fraction of a percent of the step's instructions, so the work is the step's.
OCCUPANCY_MANY(arith_sweep_a, step_arith, 12)
OCCUPANCY_MANY(arith_sweep_b, step_arith, 25)
OCCUPANCY_MANY(arith_sweep_c, step_arith, 54)

// R290's first missing kind: dependent reads through a working set the L2 holds and the L1 does
// not (`near_mask + 1` words: 16 MiB in the measured run, against the card's 96 MiB of L2 and the
// 28 KiB of L1 the control leaves), so a read waits a cache's latency instead of queueing at DRAM,
// with one read in flight a thread: the kind where the sources predict warps matter most. The
// buffer is the reads' own, each word a hash of its index, so a chain stays inside the mask.
uint near_body(uint seed, uint tid) {
  uint* data = (uint*)g_push.data;
  const uint mask = g_push.near_mask;
  uint index = seed & mask;
  const uint n = g_push.steps;
  for (uint i = 0; i < n; ++i) {
    index = (data[index] + i) & mask;
  }
  return index ^ seed;
}

OCCUPANCY_CAPPED(near_w48, near_body, 48)
OCCUPANCY_CAPPED(near_w12, near_body, 12)
