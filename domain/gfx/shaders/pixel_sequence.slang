// **Two numbers for a pixel and a phase** (roadmap R456; docs/experiments/glossy-reflections.md,
// "The sequence"): what a term that settles under the engine's own accumulation draws its frame's
// sample from. A pure function of the pixel, the phase and which pair of dimensions the term takes,
// so the same pixel at the same phase draws the same sample every run. No bindings and no entry
// points; domain/gfx/tests/glossy_reference.h mirrors it.
//
// **One sequence for the terms that draw from this file.** Phase k's point is k steps of a
// four-dimensional additive recurrence, (offset + k a) mod 1 a dimension, whose steps are the
// powers of 1/g with g the positive root of g^5 = g + 1 (the golden ratio's equation raised to four
// dimensions): low discrepancy in the four together, for any count of phases. Two terms of one
// frame take two different pairs, so their samples cover the square of squares; two terms that took
// one pair would draw the same two numbers and sum their errors in step. A term that needs a third
// pair takes the recurrence to six dimensions, which moves every pair's steps: here, once, for all
// of them. The glossy lobe is the one term here today. A term with numbers of its own (from the
// sub-pixel offsets, or from noise over the pixels) shares none of these, and nothing here says how
// well the two sets cover their product together.
//
// The offset is a hash of the pixel and the dimension, a rotation of the whole cycle: neighbours
// hold unrelated parts of the cycle, so what a cycle leaves out is grain between pixels rather than
// a pattern the eye follows. The sub-pixel offsets of the same phase are Halton(2, 3)
// (renderer/view_set.h), which no step here is a multiple of.

#ifndef ENGINE_PIXEL_SEQUENCE_SLANG
#define ENGINE_PIXEL_SEQUENCE_SLANG

#include "sampling.slang"

static const uint k_sequence_pair_free = 0u;   // dimensions 0 and 1: no term takes them yet
static const uint k_sequence_pair_lobe = 1u;   // dimensions 2 and 3: a glossy reflection's lobe

// 1/g, 1/g^2, 1/g^3, 1/g^4, g = 1.1673039782614187.
static const float4 k_sequence_steps =
    float4(0.8566748838545029, 0.7338918566271260, 0.6287067210378087, 0.5385972572236101);

// The offset of dimension `dimension` at `pixel`, in [0, 1). 24 bits, so the float is exact and
// never rounds up to 1.
float sequence_offset(uint2 pixel, uint dimension) {
  const uint mixed = pcg_hash(pixel.x * 73856093u ^ pixel.y * 19349663u);
  return float(pcg_hash(mixed + dimension * 2654435761u) >> 8u) * (1.0 / 16777216.0);
}

// The two numbers, each in [0, 1), of pair `pair` (0 or 1) at `pixel` and `phase` (under 64, the
// most phases a cycle holds, so the product keeps its fraction's bits).
float2 pixel_sequence(uint2 pixel, uint phase, uint pair) {
  const uint first = 2u * (pair & 1u);
  const float k = float(phase & 63u);
  return float2(frac(sequence_offset(pixel, first) + k * k_sequence_steps[first]),
                frac(sequence_offset(pixel, first + 1u) + k * k_sequence_steps[first + 1u]));
}

#endif  // ENGINE_PIXEL_SEQUENCE_SLANG
