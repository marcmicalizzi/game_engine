// The Loop limit operator's masks through core/math's deterministic ports against the C library
// (roadmap T248, T370; docs/subsystems/geometry.md, "The same bytes from every toolchain").
//
// `limit_surface.cpp` takes every transcendental it calls from the masks of a vertex's fan: Loop's
// beta for an interior vertex of valence n (cos 2 pi / n), the cross-boundary tangent mask of a
// boundary vertex with k faces (cos, sin and the cotangent of half of pi / k), and the eigenvector
// masks (cos and sin of 2 pi i / n around an interior fan, sin of pi i / k along a boundary one).
// Positions are not an input, so the masks are a function of n or k alone, and the only bound the
// code puts on a valence is the face count (a vertex has at most as many faces as the mesh, and
// the mesh fits 32-bit indices). The enumeration below covers every valence a mask is computed
// for up to k_scalar_cap (the scalar masks) and k_fan_cap (the fans, whose arguments grow as the
// square of the cap), far past any cage the engine builds (the fixture's pole is 24).
//
// It answers one question, bit for bit on the toolchain that runs it: does the C library's value
// equal engine::det's for every input of the domain? If it does everywhere, moving the file to
// engine::det moves no byte this toolchain builds. If not, the move changes built bytes, which is
// a cache version and the determinism pins (T370). The libm side is printed, never asserted: it is
// the platform's and differs between toolchains. What is asserted is the det side, whose hash is
// the same bits on every toolchain and is what the operator computes once it is moved.
//
// Measured on MSVC on 2026-12-11: 63,695 of 1,901,054 values differ, by up to 7 ulp (beta and the
// limit weights only from n = 51,497; at valences up to 64, 166 values of the cross-boundary masks
// and the fans, by 1 to 4 ulp, the first at k = 3). The move changes built bytes, so the file stays
// on the C library, on the libm rule's Pending list, until T370 moves it with a cache version.
#include <core/hash/hash.h>
#include <core/math/deterministic.h>

#include <doctest/doctest.h>

#include <bit>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>

using namespace engine;

namespace {

constexpr u32 k_scalar_cap = 65536;
constexpr u32 k_fan_cap = 1024;
// The valences a cage has in practice: the count of differences at or under it is printed apart.
constexpr u32 k_small_cap = 64;

u64 ulps(f64 a, f64 b) {
  if (std::bit_cast<u64>(a) == std::bit_cast<u64>(b)) return 0;
  auto ordered = [](f64 x) {
    const i64 i = std::bit_cast<i64>(x);
    return i < 0 ? std::numeric_limits<i64>::min() - i : i;
  };
  const i64 ia = ordered(a);
  const i64 ib = ordered(b);
  return ia > ib ? static_cast<u64>(ia - ib) : static_cast<u64>(ib - ia);
}

// One mask's comparison over its part of the domain: how many values, how many differ, by how many
// ulps at most, the first valence and index that differs, and the hash of the det side.
struct Tally {
  explicit Tally(const char* label) : name(label) {}

  const char* name;
  u64 count = 0;
  u64 differ = 0;
  u64 differ_small = 0;
  u64 max_ulps = 0;
  u32 first_n = 0;
  u32 first_i = 0;
  u64 hash = k_hash_seed;

  void at(u32 n, u32 i, f64 lib_value, f64 det_value) {
    ++count;
    hash = hash_combine(hash, std::bit_cast<u64>(det_value));
    const u64 d = ulps(lib_value, det_value);
    if (d == 0) return;
    if (differ == 0) {
      first_n = n;
      first_i = i;
    }
    ++differ;
    if (n <= k_small_cap) ++differ_small;
    if (d > max_ulps) max_ulps = d;
  }

  void report() const {
    std::printf(
        "limit mask %-22s %9llu values, %7llu differ from the C library (%llu at n <= %u), "
        "max %llu ulp, first at n = %u, i = %u; det hash 0x%016llx\n",
        name, static_cast<unsigned long long>(count), static_cast<unsigned long long>(differ),
        static_cast<unsigned long long>(differ_small), k_small_cap,
        static_cast<unsigned long long>(max_ulps), first_n, first_i,
        static_cast<unsigned long long>(hash));
  }
};

// Loop's beta as limit_surface.cpp writes it, with the cosine passed in.
template <class Cos>
f64 loop_beta(u32 n, Cos cosine) {
  const f64 c = 0.375 + 0.25 * cosine(2.0 * std::numbers::pi / static_cast<f64>(n));
  return (0.625 - c * c) / static_cast<f64>(n);
}

struct CrossBoundary {
  f64 a = 0.0;
  f64 b = 0.0;
};

// cross_boundary_mask: the C library's form (1 / tan) and det's (cos / sin: det has no tangent).
CrossBoundary cross_boundary_lib(u32 k) {
  const f64 theta = std::numbers::pi / static_cast<f64>(k);
  const f64 c = std::cos(theta);
  const f64 s = std::sin(theta);
  const f64 cot_half = 1.0 / std::tan(0.5 * theta);
  CrossBoundary m;
  m.b = (3.0 * cot_half + s * (2.0 * c - 3.0)) / ((2.0 * c - 5.0) * (2.0 * c + 1.0));
  m.a = m.b * (2.0 * c - 1.0) - s;
  return m;
}

CrossBoundary cross_boundary_det(u32 k) {
  const f64 theta = std::numbers::pi / static_cast<f64>(k);
  const f64 c = det::cos(theta);
  const f64 s = det::sin(theta);
  const f64 cot_half = det::cos(0.5 * theta) / det::sin(0.5 * theta);
  CrossBoundary m;
  m.b = (3.0 * cot_half + s * (2.0 * c - 3.0)) / ((2.0 * c - 5.0) * (2.0 * c + 1.0));
  m.a = m.b * (2.0 * c - 1.0) - s;
  return m;
}

f64 lib_cos(f64 x) { return std::cos(x); }
f64 det_cos(f64 x) { return det::cos(x); }

}  // namespace

TEST_CASE("limit masks: engine::det against the C library over the operator's domain") {
  Tally beta("beta (interior)");
  Tally limit("limit weights");
  Tally cross_a("cross-boundary a");
  Tally cross_b("cross-boundary b");
  Tally fan_cos("interior fan cos");
  Tally fan_sin("interior fan sin");
  Tally edge_sin("boundary fan sin");

  for (u32 n = 1; n <= k_scalar_cap; ++n) {
    const f64 beta_lib = loop_beta(n, lib_cos);
    const f64 beta_det = loop_beta(n, det_cos);
    beta.at(n, 0, beta_lib, beta_det);
    // limit_rows' two weights, from beta: equal betas give equal weights, so these count only
    // where a differing beta reaches the operator's output.
    const f64 k_lib = 3.0 / (8.0 * beta_lib);
    const f64 k_det = 3.0 / (8.0 * beta_det);
    limit.at(n, 0, k_lib / (k_lib + static_cast<f64>(n)), k_det / (k_det + static_cast<f64>(n)));
    limit.at(n, 1, 1.0 / (k_lib + static_cast<f64>(n)), 1.0 / (k_det + static_cast<f64>(n)));
    if (n >= 2) {
      const CrossBoundary ml = cross_boundary_lib(n);
      const CrossBoundary md = cross_boundary_det(n);
      cross_a.at(n, 0, ml.a, md.a);
      cross_b.at(n, 0, ml.b, md.b);
    }
  }
  for (u32 n = 1; n <= k_fan_cap; ++n) {
    const f64 step = 2.0 * std::numbers::pi / static_cast<f64>(n);
    for (u32 i = 0; i < n; ++i) {
      const f64 x = step * static_cast<f64>(i);
      fan_cos.at(n, i, std::cos(x), det::cos(x));
      fan_sin.at(n, i, std::sin(x), det::sin(x));
    }
    if (n >= 2) {
      const f64 theta = std::numbers::pi / static_cast<f64>(n);
      for (u32 i = 1; i < n; ++i) {
        const f64 x = theta * static_cast<f64>(i);
        edge_sin.at(n, i, std::sin(x), det::sin(x));
      }
    }
  }

  const Tally* all[] = {&beta, &limit, &cross_a, &cross_b, &fan_cos, &fan_sin, &edge_sin};
  u64 values = 0;
  u64 differ = 0;
  u64 hash = k_hash_seed;
  for (const Tally* t : all) {
    t->report();
    values += t->count;
    differ += t->differ;
    hash = hash_combine(hash, t->hash);
  }
  std::printf("limit masks: %llu values, %llu differ from the C library; det hash 0x%016llx\n",
              static_cast<unsigned long long>(values), static_cast<unsigned long long>(differ),
              static_cast<unsigned long long>(hash));
  // The det side over the whole enumeration, taken on MSVC on 2026-12-11: what the operator
  // computes once T370 moves it, the same bits on every toolchain (core/math/deterministic.h).
  CHECK(values == 1901054);
  CHECK(hash == 0x9fa676b3703aed9bull);
}
