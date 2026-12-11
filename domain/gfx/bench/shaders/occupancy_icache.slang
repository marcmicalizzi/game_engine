// The instruction kind (roadmap R290; docs/experiments/occupancy-reference-loads.md, "R290: the
// control, the hot path too large for the instruction cache, and the missing kinds (2026-12-10)"):
// one hot path of long straight-line code that every thread walks, its footprint a compile-time
// step, under the control that moves occupancy without changing the code (occupancy_common.slang). Included by one small module a step (occupancy_icache_k*.slang),
// each of which names its copies with OCCUPANCY_ICACHE_BODY(ICOPIES_<K>(0)) and its two entry points.
//
// A copy is the same few instructions with constants of its own, made from the copy's index by the
// preprocessor (the doubling macros below), so the copies cannot be folded into one another: four
// FMA recurrences whose multipliers differ by copy (no two the same float up to 16,384 copies), an
// integer xor-shift-multiply whose multiplier differs by copy (a multiply after a shift does not
// compose into one), and a loop whose trip count, 0 to 3, is the copy's own two bits of a word that
// is uniform in a warp and differs between warps. That loop is what lets warps drift: every lane of
// a warp takes the same count, so a warp does not diverge, but the warps on an SM take different
// counts at each copy and walk apart through the code, which is what grows the set of instructions
// live at once (NVIDIA's post, cited on the page). Whether the optimizer kept the copies apart is read
// from the driver's binary size, which must grow with K; the registers are read beside it.
//
// The measured run walks the same number of copies a thread at every step (`steps` rounds of K
// copies, steps * K = 16,384), so the work is the same and only the hot path's footprint moves.

#include "occupancy_common.slang"

#define ICOPY(c)                                                    \
  a = fma(a, 0.99930f - float(c) * 2.0e-7f, 0.0007f);               \
  b = fma(b, 0.99910f - float(c) * 2.0e-7f, 0.0011f);               \
  cc = fma(cc, 0.99890f - float(c) * 2.0e-7f, 0.0013f);             \
  d = fma(d, 0.99870f - float(c) * 2.0e-7f, 0.0017f);               \
  h = (h ^ (h >> 15u)) * ((uint(c) * 0x9e3779b9u) | 1u);           \
  for (uint j = (w >> ((uint(c) * 2u) & 30u)) & 3u; j != 0u; --j) { \
    e = fma(e, 0.75f, a);                                           \
  }

#define ICOPIES_2(c) ICOPY(c) ICOPY((c) + 1)
#define ICOPIES_4(c) ICOPIES_2(c) ICOPIES_2((c) + 2)
#define ICOPIES_8(c) ICOPIES_4(c) ICOPIES_4((c) + 4)
#define ICOPIES_16(c) ICOPIES_8(c) ICOPIES_8((c) + 8)
#define ICOPIES_32(c) ICOPIES_16(c) ICOPIES_16((c) + 16)
#define ICOPIES_64(c) ICOPIES_32(c) ICOPIES_32((c) + 32)

// Every step is written as blocks of 64 copies, a function each marked [noinline], called in order
// (IBLOCKS_<n>(name, c) defines n blocks named name0..., ICALLS_<n>(name) calls them), so the steps
// differ by the number of blocks and nothing else. Why: slangc overflowed its stack (exit
// 0xC00000FD) when spirv-opt's exhaustive inlining made one function of 4,096 copies (with either
// optimizer list) and on one of 16,384 even at -O0, and the NVIDIA driver would not parse the -O0
// module (2026-12-11). Whether the driver inlines the blocks or calls them, each is distinct code
// walked once a round, so the hot path's footprint is all of them; its binary size shows it.
#define IBLOCK(NAME, c)                                                                          \
  [noinline] void NAME(inout float a, inout float b, inout float cc, inout float d, inout float e,          \
            inout uint h, uint w) {                                                              \
    ICOPIES_64(c)                                                                                \
  }
#define IBLOCKS_1(N, c) IBLOCK(N##0, c)
#define IBLOCKS_2(N, c) IBLOCK(N##0, c) IBLOCK(N##1, (c) + 64)
#define IBLOCKS_4(N, c) IBLOCKS_2(N##0, c) IBLOCKS_2(N##1, (c) + 128)
#define IBLOCKS_8(N, c) IBLOCKS_4(N##0, c) IBLOCKS_4(N##1, (c) + 256)
#define IBLOCKS_16(N, c) IBLOCKS_8(N##0, c) IBLOCKS_8(N##1, (c) + 512)
#define IBLOCKS_32(N, c) IBLOCKS_16(N##0, c) IBLOCKS_16(N##1, (c) + 1024)
#define IBLOCKS_64(N, c) IBLOCKS_32(N##0, c) IBLOCKS_32(N##1, (c) + 2048)
#define IBLOCKS_128(N, c) IBLOCKS_64(N##0, c) IBLOCKS_64(N##1, (c) + 4096)
#define IBLOCKS_256(N, c) IBLOCKS_128(N##0, c) IBLOCKS_128(N##1, (c) + 8192)
#define ICALL(N) N(a, b, cc, d, e, h, w);
#define ICALLS_1(N) ICALL(N##0)
#define ICALLS_2(N) ICALL(N##0) ICALL(N##1)
#define ICALLS_4(N) ICALLS_2(N##0) ICALLS_2(N##1)
#define ICALLS_8(N) ICALLS_4(N##0) ICALLS_4(N##1)
#define ICALLS_16(N) ICALLS_8(N##0) ICALLS_8(N##1)
#define ICALLS_32(N) ICALLS_16(N##0) ICALLS_16(N##1)
#define ICALLS_64(N) ICALLS_32(N##0) ICALLS_32(N##1)
#define ICALLS_128(N) ICALLS_64(N##0) ICALLS_64(N##1)
#define ICALLS_256(N) ICALLS_128(N##0) ICALLS_128(N##1)
// The body: `steps` rounds of the copies. `w` is new each round and the same in every lane of a
// warp (it hashes the warp's index), so the warps' trip counts differ from round to round too.
#define OCCUPANCY_ICACHE_BODY(COPIES)                                   \
  uint icache_body(uint seed, uint tid) {                               \
    float a = unit_float(seed);                                         \
    float b = unit_float(mix(seed + 1u));                               \
    float cc = unit_float(mix(seed + 2u));                              \
    float d = unit_float(mix(seed + 3u));                               \
    float e = 0.5f;                                                     \
    uint h = seed;                                                      \
    const uint n = g_push.steps;                                        \
    for (uint i = 0; i < n; ++i) {                                      \
      const uint w = mix((tid >> 5u) + i * 0x632be5abu + g_push.salt);  \
      COPIES                                                            \
    }                                                                   \
    return asuint(a) ^ asuint(b) ^ asuint(cc) ^ asuint(d) ^ asuint(e) ^ h; \
  }
