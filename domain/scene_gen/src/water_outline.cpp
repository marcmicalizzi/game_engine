// A water body's polygon (water_outline.h; docs/subsystems/water.md, "The outline"; roadmap W188).
#include <domain/scene_gen/water_outline.h>

#include <algorithm>
#include <cmath>

namespace engine::scene_gen {

namespace {

// The orientation of (a, b, c): positive counter-clockwise, in f64 from the polygon's first point.
f64 orient(f64 ax, f64 az, f64 bx, f64 bz, f64 cx, f64 cz) noexcept {
  return (bx - ax) * (cz - az) - (bz - az) * (cx - ax);
}

f64 sign_of(f64 v) noexcept { return v > 0.0 ? 1.0 : (v < 0.0 ? -1.0 : 0.0); }

// Whether c, collinear with a and b, lies within their box.
bool within(f64 ax, f64 az, f64 bx, f64 bz, f64 cx, f64 cz) noexcept {
  return std::min(ax, bx) <= cx && cx <= std::max(ax, bx) && std::min(az, bz) <= cz &&
         cz <= std::max(az, bz);
}

// Whether segments ab and cd share any point (a touch counts).
bool meet(f64 ax, f64 az, f64 bx, f64 bz, f64 cx, f64 cz, f64 dx, f64 dz) noexcept {
  const f64 o1 = sign_of(orient(ax, az, bx, bz, cx, cz));
  const f64 o2 = sign_of(orient(ax, az, bx, bz, dx, dz));
  const f64 o3 = sign_of(orient(cx, cz, dx, dz, ax, az));
  const f64 o4 = sign_of(orient(cx, cz, dx, dz, bx, bz));
  if (o1 != o2 && o3 != o4 && o1 != 0.0 && o2 != 0.0 && o3 != 0.0 && o4 != 0.0) return true;
  if (o1 == 0.0 && within(ax, az, bx, bz, cx, cz)) return true;
  if (o2 == 0.0 && within(ax, az, bx, bz, dx, dz)) return true;
  if (o3 == 0.0 && within(cx, cz, dx, dz, ax, az)) return true;
  if (o4 == 0.0 && within(cx, cz, dx, dz, bx, bz)) return true;
  return o1 * o2 < 0.0 && o3 * o4 < 0.0;
}

std::string point_text(u32 i) { return "point " + std::to_string(i); }

std::string edge_text(u32 i, u32 n) {
  return "edge " + std::to_string(i) + " (points " + std::to_string(i) + " to " +
         std::to_string((i + 1) % n) + ")";
}

}  // namespace

f64 water_polygon_area2(std::span<const WorldPos> points) noexcept {
  const u32 n = static_cast<u32>(points.size());
  if (n < 3) return 0.0;
  const WorldPos p0 = points[0];
  f64 area2 = 0.0;
  for (u32 i = 0; i < n; ++i) {
    const WorldPos& a = points[i];
    const WorldPos& b = points[(i + 1) % n];
    area2 += (a.x - p0.x) * (b.z - p0.z) - (b.x - p0.x) * (a.z - p0.z);
  }
  return area2;
}

bool water_polygon_check(std::span<const WorldPos> points, std::string_view what,
                         std::string* error) {
  const auto fail = [&](std::string sentence) {
    if (error != nullptr) *error = "its " + std::string(what) + " " + std::move(sentence);
    return false;
  };
  const u32 n = static_cast<u32>(points.size());
  if (n < 3) return fail("has fewer than three points");
  for (u32 i = 0; i < n; ++i)
    if (!std::isfinite(points[i].x) || !std::isfinite(points[i].z))
      return fail("has a " + point_text(i) + " that is not a number");
  // In f64 from the first point, so a polygon a long way from the origin keeps its digits.
  const WorldPos p0 = points[0];
  const auto x = [&](u32 i) { return points[i % n].x - p0.x; };
  const auto z = [&](u32 i) { return points[i % n].z - p0.z; };
  for (u32 i = 0; i < n; ++i)
    for (u32 j = i + 1; j < n; ++j)
      if (x(i) == x(j) && z(i) == z(j))
        return fail("repeats a point: " + point_text(j) + " is " + point_text(i));
  for (u32 i = 0; i < n; ++i) {
    const f64 ax = x(i), az = z(i), bx = x(i + 1), bz = z(i + 1);
    const f64 lo_x = std::min(ax, bx), hi_x = std::max(ax, bx);
    const f64 lo_z = std::min(az, bz), hi_z = std::max(az, bz);
    // Its next neighbour shares point i + 1 and may not fold back along it.
    {
      const f64 cx = x(i + 2), cz = z(i + 2);
      if (orient(ax, az, bx, bz, cx, cz) == 0.0 &&
          (cx - bx) * (ax - bx) + (cz - bz) * (az - bz) > 0.0)
        return fail("folds back on itself: " + edge_text((i + 1) % n, n) + " runs back along " +
                    edge_text(i, n));
    }
    for (u32 j = i + 2; j < n; ++j) {
      if (i == 0 && j == n - 1) continue;  // neighbours through point 0
      const f64 cx = x(j), cz = z(j), dx = x(j + 1), dz = z(j + 1);
      if (std::max(cx, dx) < lo_x || std::min(cx, dx) > hi_x || std::max(cz, dz) < lo_z ||
          std::min(cz, dz) > hi_z)
        continue;
      if (meet(ax, az, bx, bz, cx, cz, dx, dz))
        return fail("crosses itself: " + edge_text(i, n) + " meets " + edge_text(j, n));
    }
  }
  if (!(std::fabs(water_polygon_area2(points)) > 1e-6)) return fail("has no area");
  return true;
}

bool water_polygon_contains(std::span<const WorldPos> points, f64 x, f64 z) noexcept {
  const u32 n = static_cast<u32>(points.size());
  if (n < 3) return false;
  bool in = false;
  for (u32 i = 0, j = n - 1; i < n; j = i++) {
    const f64 zi = points[i].z, zj = points[j].z;
    if ((zi > z) != (zj > z)) {
      const f64 xi = points[i].x, xj = points[j].x;
      const f64 cross = xj + (z - zj) * (xi - xj) / (zi - zj);
      if (x < cross) in = !in;
    }
  }
  return in;
}

f64 water_polygon_signed_distance(std::span<const WorldPos> points, f64 x, f64 z) noexcept {
  const u32 n = static_cast<u32>(points.size());
  if (n < 3) return -1e30;
  f64 best = 1e300;
  for (u32 i = 0, j = n - 1; i < n; j = i++) {
    const f64 ax = points[j].x, az = points[j].z;
    const f64 dx = points[i].x - ax, dz = points[i].z - az;
    const f64 len2 = dx * dx + dz * dz;
    f64 t = len2 > 0.0 ? ((x - ax) * dx + (z - az) * dz) / len2 : 0.0;
    t = std::clamp(t, 0.0, 1.0);
    const f64 ex = x - (ax + dx * t), ez = z - (az + dz * t);
    best = std::min(best, ex * ex + ez * ez);
  }
  const f64 d = std::sqrt(best);
  return water_polygon_contains(points, x, z) ? d : -d;
}

}  // namespace engine::scene_gen
