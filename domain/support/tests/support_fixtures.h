#pragma once

// Fixtures for the support tests: a small description builder, a timber frame, and a seeded
// random number generator whose sequence is the same on every toolchain.
#include <domain/support/support.h>

#include <initializer_list>
#include <vector>

namespace support_test {

using namespace engine;

/// splitmix64: integers only, so a seeded fixture is the same bytes everywhere.
struct Rng {
  u64 state;
  u64 next() noexcept {
    u64 z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
  u32 below(u32 n) noexcept { return static_cast<u32>(next() % n); }
};

/// An object's description under construction.
struct Object {
  std::vector<support::ElementDesc> elements;
  std::vector<support::PathDesc> paths;
  bool indestructible = false;

  void element(u32 id, u32 mass_kg, bool grounded = false,
               support::Category category = support::Category::timber_softwood,
               bool fixed = false) {
    support::ElementDesc e;
    e.id = id;
    e.tag.category = category;
    e.tag.mass_kg = mass_kg;
    e.tag.grounded = grounded;
    e.tag.indestructible = fixed;
    elements.push_back(e);
  }
  void path(u32 from, u32 to, i64 capacity_n) {
    paths.push_back(support::PathDesc{from, to, capacity_n});
  }
  support::ObjectDesc desc() const {
    support::ObjectDesc d;
    d.elements = elements;
    d.paths = paths;
    d.indestructible = indestructible;
    return d;
  }
};

/// How many elements `add_frame` adds.
inline constexpr u32 k_frame_elements = 14;

/// A timber frame, ids `base` to `base + 13`: four posts on the ground (0 to 3), two plates
/// each on two posts (4 on 0 and 1, 5 on 2 and 3), four rafters each on both plates (6 to 9),
/// three battens each on two neighbouring rafters (10 to 12), and a covering on all three (13).
/// Every path's capacity is that of a softwood bearing of `bearing_cm2`, compression
/// perpendicular to the grain: the member on top pressed across its grain where it sits. That
/// holds for a plate on a post too; it is the contact's capacity, never the post's own strength
/// along its grain, which is several times more and which no path here stands for.
inline void add_frame(Object& o, u32 base, u32 bearing_cm2 = 100) {
  const i64 cap = support::bearing_capacity_n(support::Category::timber_softwood, bearing_cm2);
  for (u32 i = 0; i < 4; ++i)
    o.element(base + i, 40, true);
  o.element(base + 4, 60);
  o.element(base + 5, 60);
  o.path(base + 4, base + 0, cap);
  o.path(base + 4, base + 1, cap);
  o.path(base + 5, base + 2, cap);
  o.path(base + 5, base + 3, cap);
  for (u32 i = 0; i < 4; ++i) {
    o.element(base + 6 + i, 25);
    o.path(base + 6 + i, base + 4, cap);
    o.path(base + 6 + i, base + 5, cap);
  }
  for (u32 i = 0; i < 3; ++i) {
    o.element(base + 10 + i, 10);
    o.path(base + 10 + i, base + 6 + i, cap);
    o.path(base + 10 + i, base + 7 + i, cap);
  }
  o.element(base + 13, 300);
  for (u32 i = 0; i < 3; ++i)
    o.path(base + 13, base + 10 + i, cap);
}

inline std::vector<u32> ids(std::span<const u32> s) { return std::vector<u32>(s.begin(), s.end()); }

}  // namespace support_test
