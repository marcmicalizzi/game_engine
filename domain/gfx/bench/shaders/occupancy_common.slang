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

// Mirrors LoadPush in occupancy_bench.cpp (56 bytes).
struct LoadPush {
  uint64_t out;   // uint[threads]: one word a thread, so no step is dead code
  uint64_t data;  // uint[mask + 1]: the dependent reads' buffer
  uint mask;      // a power of two minus one
  uint steps;     // the costly step's length: FMA rounds, reads, rays, or rounds of the hot path
  uint scene;     // bindless slot of the top-level structure
  uint salt;
  float extent;   // the ray loads' box, metres
  uint threads;
  uint near_mask;    // R290: the cached reads' working set, words (a power of two minus one)
  uint scene_large;  // R290: bindless slot of the structure larger than the L2
  float extent_large;  // R290: that structure's side, metres
  uint pad;
};

[[vk::push_constant]] ConstantBuffer<LoadPush> g_push;

// A bijective 32-bit mixer (the "lowbias32" constants, Chris Wellons' hash-prospector, public
// domain, as in hex_lattice.slang); the compiler cannot fold it.
// engine-credit: hash-prospector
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

// **The control that moves occupancy without changing the code** (R290). Few and many above move
// the warps an SM holds by moving the registers, and with them the schedule the compiler chooses,
// which moved the arithmetic by ±10 % on its own (the page's sweep). Here one body is compiled twice
// with nothing different but the size of a groupshared array, so the registers and the instructions
// are the same and shared memory, not registers, caps the groups an SM holds. The GB20x SM has 100
// KiB of shared memory for groups (CUDA's table for compute capability 12.0; 1 KiB of it is kept a
// group): CAP_WORDS_48 asks 7 KiB a group, so twelve groups of four warps (48 warps) fit in 96 KiB;
// CAP_WORDS_12 asks 28 KiB, so three fit (87 KiB) and four do not (116 KiB): twelve warps. Both ask
// enough that the driver gives shared memory its largest carve-out of the SM's 128 KiB, so the L1
// data cache left beside it is the same in both forms. That the caps hold is read from the counters'
// warps in flight, not assumed. Each thread writes one word of its own slice and reads another word of
// it whose place depends on its result, so the array cannot be removed or shrunk.
static const uint CAP_WORDS_48 = 1792;
static const uint CAP_WORDS_12 = 7168;
groupshared uint g_cap48[CAP_WORDS_48];
groupshared uint g_cap12[CAP_WORDS_12];

// BODY(seed, tid) is the load; CAP is 48 or 12, the warps an SM the array leaves room for.
#define OCCUPANCY_CAPPED(NAME, BODY, CAP)                                     \
  [shader("compute")]                                                         \
  [numthreads(128, 1, 1)]                                                     \
  void NAME(uint3 id : SV_DispatchThreadID, uint3 gt : SV_GroupThreadID) {    \
    const uint tid = id.x;                                                    \
    const uint s = mix(tid ^ g_push.salt);                                    \
    const uint per = CAP_WORDS_##CAP / 128u;                                  \
    const uint base = gt.x * per;                                             \
    g_cap##CAP[base + s % per] = s;                                           \
    uint r = s;                                                               \
    if (tid < g_push.threads) r = BODY(s, tid);                               \
    r = fold(r, g_cap##CAP[base + (r >> 7) % per]);                           \
    if (tid < g_push.threads) ((uint*)g_push.out)[tid] = r;                   \
  }
