// What the compiler makes of exact arithmetic (tests/exact_arithmetic_tests.cpp, which reads this
// module's SPIR-V and never runs it; docs/subsystems/gfx.md, "Exact arithmetic"; R237). One entry
// a question, so the test counts each apart.

#include "exact.slang"

struct ExactProbeParams {
  uint64_t values;   // float[4]
  uint64_t written;  // float[1]
};

[[vk::push_constant]] ConstantBuffer<ExactProbeParams> g_params;

// exact.slang's three functions, each fed by the one before: three operations, all decorated.
[shader("compute")]
[numthreads(1, 1, 1)]
void exact_main() {
  float* v = (float*)g_params.values;
  float* written = (float*)g_params.written;
  written[0] = exact_sub(exact_add(exact_mul(v[0], v[1]), v[2]), v[3]);
}

// Two products that share a factor, which an optimizer free to reassociate makes one of: they stay
// two, and the sum stays theirs.
[shader("compute")]
[numthreads(1, 1, 1)]
void shared_factor_main() {
  float* v = (float*)g_params.values;
  float* written = (float*)g_params.written;
  written[0] = exact_add(exact_mul(v[0], v[1]), exact_mul(v[0], v[2]));
}

// The keyword on every line, and nothing else.
[shader("compute")]
[numthreads(1, 1, 1)]
void keyword_main() {
  float* v = (float*)g_params.values;
  float* written = (float*)g_params.written;
  precise const float product = v[0] * v[1];
  precise const float sum = product + v[2];
  written[0] = sum;
}
