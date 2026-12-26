#pragma once

// The light a drop sends on, as shaders/rain.slang has it (`rain_phase`), for the tests: change one
// and the other in the same commit. The engine keeps no copy of it on the CPU. A case with no
// device integrates it over the sphere (rain_model_tests.cpp) and one on a GPU holds the shader to
// it (rain_gpu_tests.cpp).

#include <core/base/types.h>

namespace engine::precipitation::rain_ref {

inline constexpr f64 k_lobe_edge = 0.13052619;     // cos 82.5 degrees
inline constexpr f64 k_lobe_inside = 0.17683923;   // 0.94 over the cone and 0.06 over the sphere
inline constexpr f64 k_lobe_outside = 0.00477465;  // 0.06 over the sphere alone

// Per steradian; `cosine` is between the way to the light and the way the eye looks.
inline f64 rain_phase(f64 cosine) noexcept {
  return cosine > k_lobe_edge ? k_lobe_inside : k_lobe_outside;
}

}  // namespace engine::precipitation::rain_ref
