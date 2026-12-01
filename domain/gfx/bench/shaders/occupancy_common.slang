// What the occupancy reference loads share (roadmap R286; docs/experiments/
// occupancy-reference-loads.md): the push block, the mixers, and the two forms every load comes in.
// No entry points: `occupancy_loads.slang` holds the arithmetic and the dependent reads,
// `occupancy_rays.slang` the ray queries, in a module of its own because a device without ray
// queries cannot make a pipeline from a module that declares them.
//
// Every load comes in two forms that run **the same instructions** and differ only in what is
// alive across the costly step:
//
//   few:  the K state values are made and folded into the step's seed before the step, so they are
//         dead while it runs;
//   many: the K values are made before the step — each the next link of one hash chain whose last
//         link seeds the step, so none can be sunk past the step or rebuilt after it without
//         computing the chain twice — and folded into the step's result after it, so all K are
//         alive across it.
//
// Both forms run K `mix` and K `fold` links and one step; only the order differs, so the driver's
// register count (ENGINE_PIPELINE_STATISTICS=1) is what moves, and the bench reads it back. The
// warps an SM holds follow from that count; nothing here asks for an occupancy.

// Mirrors LoadPush in occupancy_bench.cpp (40 bytes).
struct LoadPush {
  uint64_t out;   // uint[threads]: one word a thread, so no step is dead code
  uint64_t data;  // uint[mask + 1]: the dependent reads' buffer
  uint mask;      // a power of two minus one
  uint steps;     // the costly step's length: FMA rounds, reads, or rays
  uint scene;     // bindless slot of the top-level structure
  uint salt;
  float extent;   // the ray loads' box, metres
  uint threads;
};

[[vk::push_constant]] ConstantBuffer<LoadPush> g_push;

// A bijective 32-bit mixer (the "lowbias32" constants, Chris Wellons' hash-prospector, public
// domain, as in hex_lattice.slang); the compiler cannot fold it.
uint mix(uint h) {
  h ^= h >> 16;
  h *= 0x7feb352du;
  h ^= h >> 15;
  h *= 0x846ca68bu;
  h ^= h >> 16;
  return h;
}

// One link of the fold: not associative with the step's result, so a fold after the step cannot
// be hoisted before it.
uint fold(uint r, uint v) { return (r ^ v) * 0x9e3779b1u + (r >> 13); }

float unit_float(uint h) { return float(h >> 8) * (1.0 / 16777216.0); }

// The live state's sizes. Each load's own K (OCCUPANCY_LOAD's second argument) aims its many form
// at the forest resolve's 168 registers — twelve warps of 128-thread groups on a 65,536-register
// SM — and K_MOST at the 255 a thread may hold. The driver chooses; the bench prints what it chose,
// and the K were set from its counts (RTX 5090, driver 621.24: 88 values gave the arithmetic 188
// registers, the reads 168 and the rays 226).
static const int K_MOST = 150;

// The few form of STEP with K links, as the entry point FEW.
#define OCCUPANCY_FEW(FEW, STEP, K)                    \
  [shader("compute")]                                  \
  [numthreads(128, 1, 1)]                              \
  void FEW(uint3 id : SV_DispatchThreadID) {           \
    const uint tid = id.x;                             \
    if (tid >= g_push.threads) return;                 \
    const uint s = mix(tid ^ g_push.salt);             \
    uint h = s;                                        \
    uint r = s;                                        \
    [ForceUnroll]                                      \
    for (int i = 0; i < K; ++i) {                      \
      h = mix(h + uint(i));                            \
      r = fold(r, h);                                  \
    }                                                  \
    ((uint*)g_push.out)[tid] = STEP(r ^ h);            \
  }

// The many form: the same links, the fold after the step, so all K values are alive across it.
#define OCCUPANCY_MANY(MANY, STEP, K)                  \
  [shader("compute")]                                  \
  [numthreads(128, 1, 1)]                              \
  void MANY(uint3 id : SV_DispatchThreadID) {          \
    const uint tid = id.x;                             \
    if (tid >= g_push.threads) return;                 \
    const uint s = mix(tid ^ g_push.salt);             \
    uint h = s;                                        \
    uint v[K];                                         \
    [ForceUnroll]                                      \
    for (int i = 0; i < K; ++i) {                      \
      h = mix(h + uint(i));                            \
      v[i] = h;                                        \
    }                                                  \
    uint r = STEP(s ^ h);                              \
    [ForceUnroll]                                      \
    for (int i = 0; i < K; ++i) {                      \
      r = fold(r, v[i]);                               \
    }                                                  \
    ((uint*)g_push.out)[tid] = r;                      \
  }

// The four entry points of one load: few and many at K, few and many ("most") at K_MOST.
#define OCCUPANCY_LOAD(STEP, K, FEW, MANY, FEW_MOST, MOST) \
  OCCUPANCY_FEW(FEW, STEP, K)                              \
  OCCUPANCY_MANY(MANY, STEP, K)                            \
  OCCUPANCY_FEW(FEW_MOST, STEP, K_MOST)                 \
  OCCUPANCY_MANY(MOST, STEP, K_MOST)
