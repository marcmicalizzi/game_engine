#pragma once

// Placements for the search for neighbours, the same on every machine: what is common (a scatter on
// level ground), the three shapes a sort along one axis compares every pair of or near it (roadmap
// G319), beams laid two ways and three, and ones that meet. For tests and benches alone.

#include "../src/neighbours.h"

#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/placement_check/placement_check.h>

namespace engine::placement_check::scenes {

// A deterministic, cheap hash: the same placements every run.
// lowbias32 (Chris Wellons, hash-prospector, The Unlicense): the credit is at `hex_hash` in
// domain/gfx/shaders/hex_lattice.slang.
// engine-credit: hash-prospector
inline u32 mix(u32 x) noexcept {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

// Up to 0.4 m either way.
inline f64 jitter(u32 seed) noexcept { return static_cast<f64>(mix(seed) % 801u) * 0.001 - 0.4; }

// From 0 up to 1 and never 1.
inline f64 unit(u32 seed) noexcept { return static_cast<f64>(mix(seed)) / 4294967296.0; }

// A box `size` across standing on `at`.
inline PlacedBox block(u32 n, WorldPos at, Vec3 size, u32 flags = 0) {
  PlacedBox box;
  box.id = Id128::from_parts(1, n + 1u);
  box.box.min = Vec3(-0.5f * size.x, 0.0f, -0.5f * size.z);
  box.box.max = Vec3(0.5f * size.x, size.y, 0.5f * size.z);
  box.position = at;
  box.flags = flags;
  return box;
}

// Boxes a metre across, one to a cell of a square grid two metres apart and moved within it. No two
// touch.
inline Vector<PlacedBox> square_scatter(u32 count, u32 seed) {
  u32 side = 1;
  while (static_cast<u64>(side) * side < count)
    ++side;
  Vector<PlacedBox> boxes;
  boxes.reserve(count);
  for (u32 n = 0; n < count; ++n) {
    const WorldPos at{2.0 * static_cast<f64>(n / side) + jitter(seed + 2u * n), 0.0,
                      2.0 * static_cast<f64>(n % side) + jitter(seed + 2u * n + 1u)};
    boxes.push_back(block(n, at, Vec3::one()));
  }
  return boxes;
}

// Beams side by side, 0.1 m apart in z: spread the furthest along x, where each is longer than all
// of them are spread, so that every one overlaps every other there. No two touch.
inline Vector<PlacedBox> beams(u32 count, u32 seed) {
  const f32 length = 0.25f * static_cast<f32>(count) + 50.0f;
  Vector<PlacedBox> boxes;
  boxes.reserve(count);
  for (u32 n = 0; n < count; ++n) {
    const WorldPos at{0.25 * static_cast<f64>(n) + jitter(seed + n), 0.0,
                      0.2 * static_cast<f64>(n)};
    boxes.push_back(block(n, at, Vec3(length, 1.0f, 0.1f)));
  }
  return boxes;
}

// Three boxes in ten in one column, over a scatter of the rest that it is far taller than. No two
// touch.
inline Vector<PlacedBox> tall_column(u32 count, u32 seed) {
  const u32 tall = static_cast<u32>(static_cast<u64>(count) * 3u / 10u);
  Vector<PlacedBox> boxes = square_scatter(count - tall, seed);
  boxes.reserve(count);
  for (u32 n = count - tall; n < count; ++n) {
    const f64 height = 2.0 * static_cast<f64>(n - (count - tall) + 1u);
    boxes.push_back(block(n, WorldPos{0.0, height, 0.0}, Vec3::one(), k_may_float));
  }
  return boxes;
}

// Three boxes in five close together, twice as wide in x as they are deep in z, and the rest strung
// out along z on both sides of them, all at one x. No two touch.
inline Vector<PlacedBox> crowd(u32 count, u32 seed) {
  const u32 close_ones = static_cast<u32>(static_cast<u64>(count) * 3u / 5u);
  u32 deep = 1;
  while (2u * static_cast<u64>(deep) * deep < close_ones)
    ++deep;
  Vector<PlacedBox> boxes;
  boxes.reserve(count);
  for (u32 n = 0; n < close_ones; ++n) {
    const WorldPos at{2.0 * static_cast<f64>(n / deep) + jitter(seed + 2u * n), 0.0,
                      2.0 * static_cast<f64>(n % deep) + jitter(seed + 2u * n + 1u)};
    boxes.push_back(block(n, at, Vec3::one()));
  }
  for (u32 n = close_ones; n < count; ++n) {
    const u32 strung = n - close_ones;
    const f64 out = 2.0 * static_cast<f64>(strung / 2u);
    const f64 z = strung % 2u == 0u ? 2.0 * static_cast<f64>(deep) + 2.0 + out : -4.0 - out;
    boxes.push_back(block(n, WorldPos{0.0, 0.0, z}, Vec3::one()));
  }
  return boxes;
}

// Half of them beams along x and half beams along z over those, as a floor's joists are: seen from
// above each of the one kind crosses each of the other. No two touch.
inline Vector<PlacedBox> crossed_beams(u32 count, u32 seed) {
  const u32 half = count / 2u;
  const f32 length = 0.5f * static_cast<f32>(half) + 10.0f;
  const f64 middle = 0.25 * static_cast<f64>(half);
  Vector<PlacedBox> boxes;
  boxes.reserve(count);
  for (u32 n = 0; n < count; ++n) {
    const f64 slid = jitter(seed + n);
    if (n < half) {
      const WorldPos at{middle + slid, 0.0, 0.5 * static_cast<f64>(n)};
      boxes.push_back(block(n, at, Vec3(length, 1.0f, 0.1f)));
    } else {
      const WorldPos at{0.5 * static_cast<f64>(n - half), 1.5, middle + slid};
      boxes.push_back(block(n, at, Vec3(0.1f, 1.0f, length), k_may_float));
    }
  }
  return boxes;
}

// Thin beams along x, along y and along z woven through one another, a third of each: each kind
// stands on a square grid a metre apart, and the three grids are half a metre off one another, so
// that a beam goes through the gaps of both other kinds and meets none. The kind that lies along an
// axis reaches over the first cut along it, and only the axes after it part what is matched.
inline Vector<PlacedBox> woven_beams(u32 count, u32 seed) {
  u32 side = 1;
  while (3u * static_cast<u64>(side) * side < count)
    ++side;
  const f32 length = static_cast<f32>(side) + 1.0f;
  const f64 middle = 0.5 * static_cast<f64>(side);
  Vector<PlacedBox> boxes;
  boxes.reserve(count);
  for (u32 n = 0; n < count; ++n) {
    const f64 on_whole = static_cast<f64>(n / 3u / side);
    const f64 on_half = static_cast<f64>(n / 3u % side) + 0.5;
    const f64 slid = jitter(seed + n);
    if (n % 3u == 0u) {
      const WorldPos at{middle + slid, on_whole, on_half};
      boxes.push_back(block(n, at, Vec3(length, 0.1f, 0.1f), k_may_float));
    } else if (n % 3u == 1u) {
      const WorldPos at{on_half, slid, on_whole};
      boxes.push_back(block(n, at, Vec3(0.1f, length, 0.1f), k_may_float));
    } else {
      const WorldPos at{on_whole, on_half, middle + slid};
      boxes.push_back(block(n, at, Vec3(0.1f, 0.1f, length), k_may_float));
    }
  }
  return boxes;
}

// The same weave with its three grids on the same whole metres, so that the beams meet: one along x
// and one along y where they share z, and so for the other two pairs of kinds. No two of one kind
// do. Of 3 side^2 beams that is side^2 pairs in each of side planes for each of the three pairs of
// kinds, 3 side^3 in all: every beam reaches past both ends of the weave wherever it is slid to.
inline Vector<PlacedBox> meeting_beams(u32 count, u32 seed) {
  u32 side = 1;
  while (3u * static_cast<u64>(side) * side < count)
    ++side;
  const f32 length = static_cast<f32>(side) + 1.0f;
  const f64 middle = 0.5 * static_cast<f64>(side);
  Vector<PlacedBox> boxes;
  boxes.reserve(count);
  for (u32 n = 0; n < count; ++n) {
    const f64 row = static_cast<f64>(n / 3u / side);
    const f64 place = static_cast<f64>(n / 3u % side);
    const f64 slid = jitter(seed + n);
    if (n % 3u == 0u) {
      const WorldPos at{middle + slid, row, place};
      boxes.push_back(block(n, at, Vec3(length, 0.1f, 0.1f), k_may_float));
    } else if (n % 3u == 1u) {
      // A box stands on its position, so this one begins there: half a metre down, or one slid up
      // would begin past the plane at 0.
      const WorldPos at{place, slid - 0.5, row};
      boxes.push_back(block(n, at, Vec3(0.1f, length, 0.1f), k_may_float));
    } else {
      const WorldPos at{row, place, middle + slid};
      boxes.push_back(block(n, at, Vec3(0.1f, 0.1f, length), k_may_float));
    }
  }
  return boxes;
}

// Boxes of half a metre to one and a half in a heap with about their own volume of room: each meets
// several others.
inline Vector<PlacedBox> heap(u32 count, u32 seed) {
  u32 side = 1;
  while (static_cast<u64>(side) * side * side < count)
    ++side;
  const f64 across = static_cast<f64>(side);
  Vector<PlacedBox> boxes;
  boxes.reserve(count);
  for (u32 n = 0; n < count; ++n) {
    const u32 first = seed + 6u * n;
    const WorldPos at{across * unit(first), across * unit(first + 1u), across * unit(first + 2u)};
    const Vec3 size{static_cast<f32>(0.5 + unit(first + 3u)),
                    static_cast<f32>(0.5 + unit(first + 4u)),
                    static_cast<f32>(0.5 + unit(first + 5u))};
    boxes.push_back(block(n, at, size));
  }
  return boxes;
}

// Boxes of one or two metres on whole metres, some of them in one place: they begin where others
// begin, and where others end, on every axis.
inline Vector<PlacedBox> on_whole_metres(u32 count, u32 seed) {
  u32 side = 1;
  while (4u * static_cast<u64>(side) * side < count)
    ++side;
  Vector<PlacedBox> boxes;
  boxes.reserve(count);
  for (u32 n = 0; n < count; ++n) {
    const u32 first = seed + 4u * n;
    // A box of two metres has its middle on a whole metre and one of one its side on a half, so its
    // middle is moved by half: all six bounds are whole.
    const bool two = mix(first) % 2u == 0u;
    const f64 moved = two ? 0.0 : 0.5;
    const WorldPos at{static_cast<f64>(mix(first + 1u) % side) + moved,
                      static_cast<f64>(mix(first + 2u) % 4u),
                      static_cast<f64>(mix(first + 3u) % side) + moved};
    boxes.push_back(block(n, at, two ? Vec3(2.0f) : Vec3::one()));
  }
  return boxes;
}

// A scatter with two records gone wrong: one box a million times too large on every axis and one
// along x alone.
inline Vector<PlacedBox> misscaled(u32 count, u32 seed) {
  Vector<PlacedBox> boxes = square_scatter(count, seed);
  if (count == 0u) return boxes;
  boxes[count / 2u].scale = Vec3(1.0e6f);
  boxes[count / 3u].scale = Vec3(1.0e6f, 1.0f, 1.0f);
  return boxes;
}

// The bounds the check makes of boxes that are not turned and whose scale is not negative.
inline Vector<UprightBounds> upright_bounds(const Vector<PlacedBox>& boxes, f64 float_m) {
  Vector<UprightBounds> bounds;
  bounds.reserve(boxes.size());
  for (u32 i = 0; i < boxes.size(); ++i) {
    const PlacedBox& box = boxes[i];
    const DVec3 least{box.box.min}, most{box.box.max}, scale{box.scale};
    UprightBounds& row = bounds.emplace_back();
    row.lo[0] = box.position.x + least.x * scale.x;
    row.lo[1] = box.position.y + least.y * scale.y;
    row.lo[2] = box.position.z + least.z * scale.z;
    row.hi[0] = box.position.x + most.x * scale.x;
    row.hi[1] = box.position.y + most.y * scale.y + float_m;
    row.hi[2] = box.position.z + most.z * scale.z;
    row.solid = i;
  }
  return bounds;
}

}  // namespace engine::placement_check::scenes
