// The water capability's bodies, meshes and depths (water.h; docs/subsystems/water.md).
#include <core/hash/hash.h>
#include <core/schema/json_reflect.h>
#include <domain/scene_gen/terrain_spaces.h>
#include <domain/scene_gen/water_outline.h>
#include <systems/water/channel.h>
#include <systems/water/water.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace engine::water {

namespace {

constexpr f64 k_two_pi = 6.283185307179586476925286766559;
constexpr f64 k_half_pi = 1.5707963267948966192313216916398;

f32 cross2(Vec2 a, Vec2 b) noexcept { return a.x * b.y - a.y * b.x; }
f32 length2(Vec2 a) noexcept { return std::sqrt(a.x * a.x + a.y * a.y); }

bool finite(f32 v) noexcept { return std::isfinite(v); }

void put_u32(Vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}

void put_f32(Vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  put_u32(out, bits);
}

std::string num(f32 v) {
  char text[32];
  std::snprintf(text, sizeof(text), "%.9g", static_cast<f64>(v));
  return text;
}

// The edge's samples, metres from the centre in (x, z), in the outline's turning order.
void edge_samples(const Body& body, f32 spacing, Vector<Vec2>& out) {
  out.clear();
  if (body.circle()) {
    const f64 r = static_cast<f64>(body.radius_m);
    const u32 n =
        std::max<u32>(8u, static_cast<u32>(std::ceil(k_two_pi * r / static_cast<f64>(spacing))));
    out.reserve(n);
    for (u32 j = 0; j < n; ++j) {
      f64 s = 0.0;
      f64 c = 0.0;
      sin_cos(k_two_pi * static_cast<f64>(j) / static_cast<f64>(n), s, c);
      out.push_back(Vec2{static_cast<f32>(r * c), static_cast<f32>(r * s)});
    }
    return;
  }
  const u32 points = body.outline.size();
  for (u32 i = 0; i < points; ++i) {
    const Vec2 a = body.outline[i];
    const Vec2 b = body.outline[(i + 1) % points];
    const Vec2 d{b.x - a.x, b.y - a.y};
    const u32 n = std::max<u32>(1u, static_cast<u32>(std::ceil(length2(d) / spacing)));
    for (u32 k = 0; k < n; ++k) {
      const f32 t = static_cast<f32>(k) / static_cast<f32>(n);
      out.push_back(Vec2{a.x + d.x * t, a.y + d.y * t});
    }
  }
}

u32 ring_count(const Vector<Vec2>& edge, f32 spacing) noexcept {
  f32 reach = 0.0f;
  for (const Vec2& b : edge)
    reach = std::max(reach, length2(b));
  return std::max<u32>(1u, static_cast<u32>(std::ceil(reach / spacing)));
}

}  // namespace

void sin_cos(f64 radians, f64& s, f64& c) noexcept {
  // To [-pi/4, pi/4] by quarter turns, then the Taylor series to the 15th order, whose error there
  // is below 1e-15.
  const f64 q = std::floor(radians / k_half_pi + 0.5);
  const f64 r = radians - q * k_half_pi;
  const f64 r2 = r * r;
  const f64 sr =
      r *
      (1.0 -
       r2 / 6.0 *
           (1.0 - r2 / 20.0 *
                      (1.0 - r2 / 42.0 *
                                 (1.0 - r2 / 72.0 *
                                            (1.0 - r2 / 110.0 *
                                                       (1.0 - r2 / 156.0 * (1.0 - r2 / 210.0)))))));
  const f64 cr =
      1.0 -
      r2 / 2.0 *
          (1.0 -
           r2 / 12.0 *
               (1.0 - r2 / 30.0 *
                          (1.0 - r2 / 56.0 *
                                     (1.0 - r2 / 90.0 * (1.0 - r2 / 132.0 * (1.0 - r2 / 182.0))))));
  const i64 quadrant = static_cast<i64>(q) & 3;
  switch (quadrant) {
    case 0:
      s = sr;
      c = cr;
      break;
    case 1:
      s = cr;
      c = -sr;
      break;
    case 2:
      s = -sr;
      c = -cr;
      break;
    default:
      s = -cr;
      c = sr;
      break;
  }
}

bool read_body(const scene::WaterBody& block, Body& out, std::string* error) {
  const auto fail = [&](std::string sentence) {
    if (error != nullptr) *error = "water body \"" + block.name + "\": " + std::move(sentence);
    return false;
  };
  out = Body{};
  out.name = block.name;
  out.level_m = block.level_m;
  if (!std::isfinite(block.level_m)) return fail("its level_m is not a number");
  const bool circle = block.shape.circle.has_value();
  const bool polygon = !block.shape.polygon.empty();
  const bool fill = block.shape.fill.has_value();
  const bool grid = block.shape.grid.has_value();
  if (static_cast<int>(circle) + static_cast<int>(polygon) + static_cast<int>(fill) +
          static_cast<int>(grid) !=
      1) {
    return fail(grid ? "its shape must be exactly one of a circle, a polygon, a fill and a grid"
                     : "its shape must be exactly one of a circle and a polygon, or a fill");
  }
  if (grid) {
    // A body drawn from a live state (water.md, "A body drawn from the live state"; W192): centred
    // on its grid, one vertex a cell.
    const scene::WaterGrid& g = *block.shape.grid;
    if (g.nx < 2 || g.nz < 2) return fail("its grid needs at least two cells along each axis");
    if (!(g.cell_m > 0.0f) || !finite(g.cell_m)) return fail("its grid's cell_m must be positive");
    if (u64{g.nx} * u64{g.nz} > k_max_vertices)
      return fail("its grid has " + std::to_string(u64{g.nx} * u64{g.nz}) +
                  " cells, past the mesh's " + std::to_string(k_max_vertices) + " vertices");
    if (!std::isfinite(g.corner.x) || !std::isfinite(g.corner.y) || !std::isfinite(g.corner.z))
      return fail("its grid's corner is not a number");
    out.grid = true;
    out.grid_nx = g.nx;
    out.grid_nz = g.nz;
    out.grid_cell_m = g.cell_m;
    out.grid_corner = g.corner;
    const f64 cell = static_cast<f64>(g.cell_m);
    out.center = WorldPos{g.corner.x + 0.5 * cell * static_cast<f64>(g.nx), block.level_m,
                          g.corner.z + 0.5 * cell * static_cast<f64>(g.nz)};
  } else if (fill) {
    // A body that fills (water.md, "A body that fills"): centred on its seed; the flood needs the
    // ground, so it is `fill_body`'s, when the scene's ground is known.
    const scene::WaterFill& f = *block.shape.fill;
    if (!(f.max_extent_m > 0.0f) || !finite(f.max_extent_m))
      return fail("its fill's max_extent_m must be positive");
    if (!std::isfinite(f.seed.x) || !std::isfinite(f.seed.z))
      return fail("its fill's seed is not a number");
    out.fill = true;
    out.fill_extent_m = f.max_extent_m;
    out.center = WorldPos{f.seed.x, block.level_m, f.seed.z};
    // A fill bounded by a polygon (W188; water.md, "A fill bounded by a polygon"): a simple
    // polygon, as a body's own is, that holds the seed.
    if (!f.bound.empty()) {
      std::string why;
      if (!scene_gen::water_polygon_check(f.bound, "fill's bound", &why)) return fail(why);
      if (!scene_gen::water_polygon_contains(f.bound, f.seed.x, f.seed.z))
        return fail("its fill's seed is outside its bound");
      out.bound.reserve(f.bound.size());
      for (const WorldPos& p : f.bound)
        out.bound.push_back(WorldPos{p.x - f.seed.x, 0.0, p.z - f.seed.z});
    }
  } else if (circle) {
    const scene::WaterCircle& c = *block.shape.circle;
    if (!(c.radius_m > 0.0f) || !finite(c.radius_m))
      return fail("its circle's radius_m must be positive");
    out.radius_m = c.radius_m;
    out.center = WorldPos{c.center.x, block.level_m, c.center.z};
  } else {
    const u32 n = block.shape.polygon.size();
    // Any simple polygon (W188): the one check every reader of a shape takes, which names the
    // point or the edges that break it.
    std::string why;
    if (!scene_gen::water_polygon_check(block.shape.polygon, "polygon", &why)) return fail(why);
    // The area centroid, in f64 from the first point (the points may be far from the origin).
    const WorldPos p0 = block.shape.polygon[0];
    f64 area2 = 0.0;
    f64 cx = 0.0;
    f64 cz = 0.0;
    for (u32 i = 0; i < n; ++i) {
      const WorldPos& a = block.shape.polygon[i];
      const WorldPos& b = block.shape.polygon[(i + 1) % n];
      const f64 ax = a.x - p0.x, az = a.z - p0.z, bx = b.x - p0.x, bz = b.z - p0.z;
      const f64 cross = ax * bz - bx * az;
      area2 += cross;
      cx += (ax + bx) * cross;
      cz += (az + bz) * cross;
    }
    if (!(std::fabs(area2) > 1e-6)) return fail("its polygon has no area");
    out.center = WorldPos{p0.x + cx / (3.0 * area2), block.level_m, p0.z + cz / (3.0 * area2)};
    out.outline.reserve(n);
    for (u32 i = 0; i < n; ++i) {
      const WorldPos& p = block.shape.polygon[i];
      out.outline.push_back(
          Vec2{static_cast<f32>(p.x - out.center.x), static_cast<f32>(p.z - out.center.z)});
    }
    // **The polygon that is meshed is checked too** (W188, 2026-11-27): the mesh is made of the
    // f32 points about the centroid, and two points distinct in f64 can be one in f32, or two edges
    // micrometres apart touch or cross after the rounding. The same check on those points, in the
    // block's order, so the sentence names the block's own point and edge numbers.
    {
      Vector<WorldPos> rounded;
      rounded.reserve(n);
      for (const Vec2& p : out.outline)
        rounded.push_back(WorldPos{static_cast<f64>(p.x), 0.0, static_cast<f64>(p.y)});
      if (!scene_gen::water_polygon_check(rounded, "polygon, in the f32 its mesh is made of,",
                                          &why))
        return fail(why);
    }
    // One turning order: positive area in (x, z).
    if (area2 < 0.0) std::reverse(out.outline.begin(), out.outline.end());
    out.polygon.reserve(n);
    for (u32 i = 0; i < n; ++i) {
      const WorldPos& p = block.shape.polygon[area2 < 0.0 ? n - 1 - i : i];
      out.polygon.push_back(WorldPos{p.x - out.center.x, 0.0, p.z - out.center.z});
    }
    // Star-shaped from its centroid: every edge turning the same way seen from it, which is what
    // the rings to a fan need (and until W188 what every polygon had to be).
    out.star = true;
    for (u32 i = 0; i < n && out.star; ++i)
      out.star = cross2(out.outline[i], out.outline[(i + 1) % n]) > 0.0f;
  }
  if (!(block.shore_m >= 0.0f) || !finite(block.shore_m))
    return fail("its shore_m must not be negative");
  if (!(block.depth_fade_m > 0.0f) || !finite(block.depth_fade_m))
    return fail("its depth_fade_m must be positive");
  if (!(block.wave_amplitude_m >= 0.0f) || !finite(block.wave_amplitude_m))
    return fail("its wave_amplitude_m must not be negative");
  if (!(block.wave_length_m > 0.0f) || !finite(block.wave_length_m))
    return fail("its wave_length_m must be positive");
  if (!(block.chop >= 0.0f && block.chop <= 1.0f)) return fail("its chop must be within [0, 1]");
  if (!(block.roughness >= 0.02f && block.roughness <= 1.0f))
    return fail("its roughness must be within [0.02, 1]");
  if (!finite(block.direction_deg)) return fail("its direction_deg is not a number");
  // The volume tier's optics (water.md, "Translucent by volume"): rates per metre that cannot be
  // negative, a share, and a sediment load.
  const auto per_metre = [](const std::optional<Vec3>& v) {
    return !v.has_value() || (v->x >= 0.0f && v->y >= 0.0f && v->z >= 0.0f && finite(v->x) &&
                              finite(v->y) && finite(v->z));
  };
  if (!per_metre(block.absorption))
    return fail("its absorption must be three rates per metre, none negative");
  if (!per_metre(block.scattering))
    return fail("its scattering must be three rates per metre, none negative");
  if (!(block.transmission >= 0.0f && block.transmission <= 1.0f))
    return fail("its transmission must be within [0, 1]");
  if (!(block.turbidity >= 0.0f) || !finite(block.turbidity))
    return fail("its turbidity must not be negative");
  // The open sea's spectrum (water.md, "The spectrum").
  if (!(block.wind_m_s >= 0.0f) || !finite(block.wind_m_s))
    return fail("its wind_m_s must not be negative");
  if (!(block.fetch_km > 0.0f) || !finite(block.fetch_km))
    return fail("its fetch_km must be positive");
  // The shore (water.md, "The shore").
  if (!(block.wet_m >= 0.0f) || !finite(block.wet_m)) return fail("its wet_m must not be negative");
  if (!(block.foam_m >= 0.0f) || !finite(block.foam_m))
    return fail("its foam_m must not be negative");
  // The swash (water.md, "The shore"; roadmap S94).
  if (!(block.tide_m >= 0.0f) || !finite(block.tide_m))
    return fail("its tide_m must not be negative");
  if (!(block.drain_s > 0.0f) || !finite(block.drain_s))
    return fail("its drain_s must be positive");
  // The swell (water.md, "The swell"; roadmap S102).
  if (!(block.swell_height_m >= 0.0f) || !finite(block.swell_height_m))
    return fail("its swell_height_m must not be negative");
  if (!(block.swell_period_s >= 0.0f && block.swell_period_s <= 30.0f))
    return fail("its swell_period_s must be within [0, 30]");
  if (!finite(block.swell_direction_deg)) return fail("its swell_direction_deg is not a number");
  if (block.swell_height_m > 0.0f && !(block.swell_period_s > 0.0f))
    return fail("its swell has a height and no period (swell_period_s)");
  out.wet_m = block.wet_m;
  out.foam_m = block.foam_m;
  out.wind_m_s = block.wind_m_s;
  out.fetch_km = block.fetch_km;
  out.tide_m = block.open ? block.tide_m : 0.0f;
  out.drain_s = block.drain_s;
  out.swell_height_m = block.open ? block.swell_height_m : 0.0f;
  out.swell_period_s = block.open ? block.swell_period_s : 0.0f;
  out.shore_m = block.shore_m;
  out.open = block.open;
  return true;
}

f32 inside_distance(const Body& body, f32 x, f32 z) noexcept {
  if (body.fill) return fill_value(body, x, z);
  if (body.grid) {
    // The grid's rectangle, about its centre: the nearest side.
    const f32 hx = 0.5f * body.grid_cell_m * static_cast<f32>(body.grid_nx);
    const f32 hz = 0.5f * body.grid_cell_m * static_cast<f32>(body.grid_nz);
    return std::min(hx - std::fabs(x), hz - std::fabs(z));
  }
  if (body.circle()) return body.radius_m - length2(Vec2{x, z});
  // The one answer (scene_gen/water_outline.h, W188): the nearest edge, signed by even-odd.
  return static_cast<f32>(scene_gen::water_polygon_signed_distance(
      body.polygon, static_cast<f64>(x), static_cast<f64>(z)));
}

bool in_outline(const Body& body, f32 x, f32 z) noexcept {
  if (body.fill) {
    if (!body.bound.empty() &&
        !scene_gen::water_polygon_contains(body.bound, static_cast<f64>(x), static_cast<f64>(z)))
      return false;
    // One whose flood its holder has not run (`fill_body` needs the ground) answers its square of
    // the seed, which is the flood's region and any other hollow in it.
    if (!body.filled())
      return std::fabs(x) <= body.fill_extent_m && std::fabs(z) <= body.fill_extent_m;
    return fill_value(body, x, z) > 0.0f;
  }
  // A grid (W192): its rectangle, as a circle is its disc.
  if (body.circle() || body.grid) return inside_distance(body, x, z) >= 0.0f;
  return scene_gen::water_polygon_contains(body.polygon, static_cast<f64>(x), static_cast<f64>(z));
}

namespace {

// Whether `at` is in a space the scene declares under this ground (W323): one test of a pointer
// where it declares none.
bool in_space(const scene_gen::Ground& ground, WorldPos at) noexcept {
  return ground.spaces != nullptr && ground.spaces->contains(at);
}

// **The depth in a space under the ground** (W323; water.md, "Dry under a lake"): only the bodies
// the space names are water there, each in its outline, and the depth is the level less `floor_m`.
// An open body a space names holds the whole of it: what bounds it there is the space, not where
// the ground overhead falls below its level.
f32 depth_in_space(std::span<const Body> bodies, const scene_gen::TerrainSpaces& spaces,
                   WorldPos at, f64 floor_m) noexcept {
  f32 deepest = 0.0f;
  for (const Body& body : bodies) {
    if (!spaces.names_body(at, body.name)) continue;
    const f32 x = static_cast<f32>(at.x - body.center.x);
    const f32 z = static_cast<f32>(at.z - body.center.z);
    if ((body.fill || !body.open) && !in_outline(body, x, z)) continue;
    const f64 depth = body.level_m - floor_m;
    if (depth > static_cast<f64>(deepest)) deepest = static_cast<f32>(depth);
  }
  return deepest;
}

}  // namespace

f32 depth_at(std::span<const Body> bodies, const scene_gen::Ground& ground, WorldPos at) noexcept {
  // In a space the ground's surface is overhead, so the depth is the point's own under the level.
  if (in_space(ground, at)) return depth_in_space(bodies, *ground.spaces, at, at.y);
  f32 deepest = 0.0f;
  for (const Body& body : bodies) {
    const f32 x = static_cast<f32>(at.x - body.center.x);
    const f32 z = static_cast<f32>(at.z - body.center.z);
    // An open body (water.md, "To the horizon") holds every point whose ground is below its level,
    // inside its outline or past it, which is where the resolve draws it; a body that fills, its
    // region (or, unflooded, its square of the seed), as `in_outline` says.
    if (body.fill ? !in_outline(body, x, z) : (!body.open && !in_outline(body, x, z))) continue;
    const f64 depth = body.level_m - ground.surface(at);
    if (depth > static_cast<f64>(deepest)) deepest = static_cast<f32>(depth);
  }
  return deepest;
}

f32 depth_over(std::span<const Body> bodies, const scene_gen::Ground& ground, WorldPos at,
               f64 floor_m) noexcept {
  if (in_space(ground, at)) return depth_in_space(bodies, *ground.spaces, at, floor_m);
  f32 deepest = 0.0f;
  for (const Body& body : bodies) {
    const f32 x = static_cast<f32>(at.x - body.center.x);
    const f32 z = static_cast<f32>(at.z - body.center.z);
    // `depth_at`'s bodies (above): an open body past its outline only where its plane is drawn,
    // over ground below its level; a floor under that level beside it is not the sea's.
    const bool sea = !body.fill && body.open && ground.surface(at) < body.level_m;
    if (!sea && !in_outline(body, x, z)) continue;
    const f64 depth = body.level_m - floor_m;
    if (depth > static_cast<f64>(deepest)) deepest = static_cast<f32>(depth);
  }
  return deepest;
}

f32 spacing_for(const Body& body) noexcept { return std::clamp(body.shore_m / 3.0f, 0.25f, 1.0f); }

namespace {

// **How high the swash's rim must reach** (S100; water.md, "The mesh"): a body with a wind (or an
// open one with a tide) has its mesh grown over the bank to where the ground stands this far above
// its level — twice the wind's fetch-limited significant height (the Coastal Engineering Manual's
// growth law, g H / U^2 = 1.6e-3 (g F / U^2)^(1/2); Stockdon's R2 is under twice H on any foreshore
// the map can give) plus the tide and a quarter metre. 0: no rim, the mesh it always was.
// The wind's wave as this capability can know it without the renderer's spectrum: the growth law's
// height and JONSWAP's peak period (omega_p = 22 (g^2 / (U F))^(1/3)) over the block's fetch — a
// closed body's no longer than its outline's bounding square's diagonal, any body's no longer than
// the fully developed one (g F / U^2 = 2.2e4; gfx::water_grown_fetch).
struct WindWave {
  f64 height = 0.0;
  f64 period = 0.0;
};
WindWave wind_wave(const Body& body, const Vector<Vec2>& edge) {
  WindWave w;
  const f64 u = static_cast<f64>(body.wind_m_s);
  if (!(u > 0.0)) return w;
  f64 fetch = static_cast<f64>(body.fetch_km) * 1000.0;
  if (!body.open) {
    f64 lo_x = 1e30, lo_z = 1e30, hi_x = -1e30, hi_z = -1e30;
    for (const Vec2& b : edge) {
      lo_x = std::min(lo_x, static_cast<f64>(b.x));
      hi_x = std::max(hi_x, static_cast<f64>(b.x));
      lo_z = std::min(lo_z, static_cast<f64>(b.y));
      hi_z = std::max(hi_z, static_cast<f64>(b.y));
    }
    const f64 side = std::max(hi_x - lo_x, hi_z - lo_z);
    fetch = std::min(fetch, side * std::sqrt(2.0));
  }
  const f64 g = 9.81;
  fetch = std::min(fetch, 2.2e4 * u * u / g);
  if (!(fetch > 0.0)) return w;
  w.height = 1.6e-3 * u * u / g * std::sqrt(g * fetch / (u * u));
  // The module's own cube root (channel.h): the C library's is not correctly rounded, and the
  // rings' spacing — the mesh's bytes — is decided from this.
  w.period = k_two_pi / (22.0 * cube_root(g * g / (u * fetch)));
  return w;
}

// The wave that comes ashore (S102): an open body's swell where it has one — it is the train that
// shoals, breaks and runs up (water.md, "The swell") — else the wind's.
WindWave shore_wave(const Body& body, const Vector<Vec2>& edge) {
  if (body.open && body.swell_height_m > 0.0f && body.swell_period_s > 0.0f)
    return WindWave{static_cast<f64>(body.swell_height_m), static_cast<f64>(body.swell_period_s)};
  return wind_wave(body, edge);
}

f64 rim_height(const Body& body, const Vector<Vec2>& edge) {
  const f64 tide = body.open ? static_cast<f64>(body.tide_m) : 0.0;
  const WindWave w = shore_wave(body, edge);
  if (!(w.height > 0.0) && !(tide > 0.0)) return 0.0;
  return 2.0 * w.height + tide + 0.25;
}

// **The rings' spacing at the outline** (S100 stage B; water.md, "The mesh"): a quarter of the
// bore's wavelength where the wind's wave breaks — T sqrt(g d_b), d_b = H / 0.78 — within
// [0.25 m, the spacing the body asked for], and never wider than the budget's `spacing`; a body
// with no wind keeps `spacing`. A ring's gap grows by `k_ring_grade` of its distance from the
// outline, so the gaps are a geometric series, 1.15 to a ring.
inline constexpr f32 k_ring_grade = 0.15f;
f32 near_spacing_for(const Body& body, const Vector<Vec2>& edge, f32 spacing) {
  const WindWave w = shore_wave(body, edge);
  if (!(w.height > 0.0)) return spacing;
  const f64 bore = w.period * std::sqrt(9.81 * w.height / 0.78);
  const f32 wanted = std::clamp(static_cast<f32>(0.25 * bore), 0.25f, spacing_for(body));
  return std::min(wanted, spacing);
}
// Ring k's distance from the outline along the longest ray: 0, then each gap the smaller of
// `near + k_ring_grade * distance` and `spacing`.
f32 ring_step(f32 at, f32 near, f32 spacing) noexcept {
  return std::min(near + k_ring_grade * at, spacing);
}

// How many rings past the outline the rim takes, apart along each sample's ray as the rings inside
// are (`ring_step` from `near`): until every sample whose ground at the outline is not deep water
// (within `height` of the level) has met ground `height` over the level, at most `k_rim_rings_max`
// (twice that when the rings are graded) and 60 m. `offsets` gets each rim ring's distance out.
inline constexpr u32 k_rim_rings_max = 12;
u32 rim_rings(const Body& body, const scene_gen::Ground& ground, const Vector<Vec2>& edge, f32 near,
              f32 spacing, f64 height, Vector<f32>& offsets) {
  offsets.clear();
  if (!(height > 0.0)) return 0;
  const u32 cap = near < spacing ? 2 * k_rim_rings_max : k_rim_rings_max;
  f32 at = 0.0f;
  while (offsets.size() < cap) {
    at += ring_step(at, near, spacing);
    if (at > 60.0f && !offsets.empty()) break;
    offsets.push_back(at);
  }
  const u32 most = offsets.size();
  u32 rings = 0;
  for (const Vec2& b : edge) {
    const f32 len = length2(b);
    if (!(len > 0.0f)) continue;
    const auto above = [&](f32 out) {
      const f32 s = (len + out) / len;
      const WorldPos at_point{body.center.x + static_cast<f64>(b.x * s), body.level_m,
                              body.center.z + static_cast<f64>(b.y * s)};
      return ground.surface(at_point) - body.level_m;
    };
    if (above(0.0f) < -height) continue;  // deep water at the outline: an open sea's far side
    u32 need = 0;
    while (need < most && above(need == 0 ? 0.0f : offsets[need - 1]) < height)
      ++need;
    rings = std::max(rings, need);
  }
  offsets.resize(rings);
  return rings;
}

// **The rings' plan** of a circle or a star-shaped polygon (S100; water.md, "The mesh"): the edge's
// samples, the spacing grown by a quarter until the rings and the rim keep under
// `k_max_vertices`, the graded rings' offsets and the rim's. `build_mesh` lays its vertices from
// it, and `rim_reach` (W249) takes the rim's reach from it without laying them.
struct RingPlan {
  f32 spacing = 0.0f;
  f32 near = 0.0f;
  f32 reach = 0.0f;  // the outline's furthest sample from the centre
  u32 rings = 0;     // inside the outline, the edge's ring included
  u32 rim = 0;
  Vector<Vec2> edge;
  Vector<f32> inner_offsets;  // a graded body's rings' distances from the outline (the longest ray)
  Vector<f32> rim_offsets;
};

void plan_rings(const Body& body, const scene_gen::Ground& ground, RingPlan& p) {
  p.spacing = spacing_for(body);
  p.near = p.spacing;
  for (;;) {
    edge_samples(body, p.spacing, p.edge);
    p.near = near_spacing_for(body, p.edge, p.spacing);
    p.reach = 0.0f;
    for (const Vec2& b : p.edge)
      p.reach = std::max(p.reach, length2(b));
    p.inner_offsets.clear();
    if (p.near < p.spacing) {
      // Graded (S100 stage B): rings from the outline until a quarter of a gap short of the centre.
      for (f32 at = 0.0f; at + 0.25f * p.spacing < p.reach || p.inner_offsets.empty();
           at += ring_step(at, p.near, p.spacing))
        p.inner_offsets.push_back(at);
      p.rings = p.inner_offsets.size();
    } else {
      p.rings = ring_count(p.edge, p.spacing);
    }
    // W249: rings that alone pass the budget pass it with any rim, so the spacing grows without the
    // rim's ground reads; the spacing kept, and so the mesh, is the one it always was.
    if (u64{p.edge.size()} * p.rings + 1 > k_max_vertices) {
      p.spacing *= 1.25f;
      continue;
    }
    // The swash's rim (S100): rings past the outline, over the bank the swash can run up, which
    // the pool's water stage lifts to the sheet or takes under the ground. None without a wind or
    // a tide, so such a body's mesh is the bytes it was.
    p.rim =
        rim_rings(body, ground, p.edge, p.near, p.spacing, rim_height(body, p.edge), p.rim_offsets);
    if (u64{p.edge.size()} * (p.rings + p.rim) + 1 <= k_max_vertices) break;
    p.spacing *= 1.25f;
  }
}

// The rim's outermost ring's point for edge sample `b`, as the mesh lays it.
Vec2 rim_point(Vec2 b, f32 out_m) noexcept {
  const f32 len = length2(b);
  const f32 s = len > 0.0f ? (len + out_m) / len : 1.0f;
  return Vec2{b.x * s, b.y * s};
}

}  // namespace

f32 rim_reach(const Body& body, const scene_gen::Ground& ground) {
  // A fill, a grid and a polygon that is not star-shaped are meshed with no rim (`build_mesh`).
  if (body.fill || body.grid || (!body.circle() && !body.star)) return 0.0f;
  RingPlan p;
  plan_rings(body, ground, p);
  if (p.rim == 0) return 0.0f;
  // `rim_reach(const Mesh&)`'s arithmetic on the vertices the mesh would hold: the outermost rim
  // ring's (first in the vertex order) against the edge's ring, which is the samples themselves.
  f32 reach = 0.0f;
  for (const Vec2& b : p.edge) {
    const Vec2 o = rim_point(b, p.rim_offsets[p.rim - 1]);
    reach = std::max(reach, std::sqrt(o.x * o.x + o.y * o.y) - std::sqrt(b.x * b.x + b.y * b.y));
  }
  return reach;
}

f32 rim_reach_bound(const Body& body) {
  if (body.fill || body.grid || (!body.circle() && !body.star)) return 0.0f;
  // Whether there is a wave or a tide does not depend on the spacing the plan keeps (a closed
  // body's fetch is its outline's square, which every spacing's samples span), so the samples at
  // the body's own spacing say it, and how far out they lie.
  Vector<Vec2> edge;
  edge_samples(body, spacing_for(body), edge);
  if (!(rim_height(body, edge) > 0.0)) return 0.0f;
  constexpr f32 none = std::numeric_limits<f32>::infinity();
  if (!(shore_wave(body, edge).height > 0.0)) return none;  // a tide alone: the plan's spacing
  // A sample further out than this is refused, so the reach's rounding (a few f32 steps of the
  // furthest sample, under a centimetre here) stays inside the bound's metre over 60.
  for (const Vec2& b : edge)
    if (!(length2(b) <= k_rim_bound_far_m)) return none;
  return k_rim_reach_most_m;
}

void body_footprint(const Body& body, const scene_gen::Ground& ground, f64 x0, f64 z0, f64 x1,
                    f64 z1, BodyFootprint& out) {
  out = BodyFootprint{};
  const f32 bound = rim_reach_bound(body);
  if (bound == 0.0f) {
    out.rim_known = true;
  } else if (!(bound <= k_rim_reach_most_m)) {
    out.rim_m = rim_reach(body, ground);
    out.rim_known = true;
    out.rim_plans = 1;
  }
  out.x0 = x0;
  out.z0 = z0;
  out.x1 = x1;
  out.z1 = z1;
  out.index = outline_index(body, out.rim_known ? out.rim_m : bound, x0, z0, x1, z1);
}

bool body_footprint_rim(const Body& body, BodyFootprint& footprint, const scene_gen::Ground& ground,
                        f64 x, f64 z) {
  if (footprint.rim_known || !outline_near(footprint.index, x, z)) return false;
  footprint.rim_m = rim_reach(body, ground);
  footprint.rim_known = true;
  footprint.rim_plans = 1;
  // The index again with the reach itself, so a place the bound marked and the reach does not
  // walks no edge (W246's bound, as tight as it was).
  footprint.index =
      outline_index(body, footprint.rim_m, footprint.x0, footprint.z0, footprint.x1, footprint.z1);
  return true;
}

bool body_footprint_drawn_at(const Body& body, BodyFootprint& footprint,
                             const scene_gen::Ground& ground, f64 x, f64 z) {
  (void)body_footprint_rim(body, footprint, ground, x, z);
  return body_drawn_at(body, footprint.rim_m, ground, &footprint.index, x, z,
                       &footprint.outline_tests);
}

bool build_mesh(const Body& body, const scene_gen::Ground& ground, Mesh& out, std::string* error) {
  if (body.fill) {
    build_fill_mesh(body, ground, out);
    return true;
  }
  if (body.grid) {
    build_grid_mesh(body, ground, out);
    return true;
  }
  if (!body.circle() && !body.star) return build_polygon_mesh(body, ground, out, error);
  out = Mesh{};
  RingPlan plan;
  plan_rings(body, ground, plan);
  const f32 spacing = plan.spacing;
  const Vector<Vec2>& edge = plan.edge;
  u32 rings = plan.rings;
  const u32 rim = plan.rim;
  const f32 near = plan.near;
  const f32 reach = plan.reach;
  const Vector<f32>& inner_offsets = plan.inner_offsets;
  const Vector<f32>& rim_offsets = plan.rim_offsets;
  const u32 m = edge.size();
  out.spacing = spacing;
  out.near_spacing = near;
  out.grade = near < spacing ? k_ring_grade : 0.0f;
  out.edge = m;
  out.rings = rings + rim;
  out.rim = rim;
  rings += rim;
  const u32 vertices = m * rings + 1;
  out.positions.reserve(vertices);
  out.normals.reserve(vertices);
  out.uvs.reserve(vertices);
  const auto add = [&](Vec2 p, f32 from_edge) {
    out.positions.push_back(Vec3{p.x, 0.0f, p.y});
    out.normals.push_back(Vec3{0.0f, 1.0f, 0.0f});
    const WorldPos at{body.center.x + static_cast<f64>(p.x), body.level_m,
                      body.center.z + static_cast<f64>(p.y)};
    const f64 depth = std::max(0.0, body.level_m - ground.surface(at));
    out.max_depth = std::max(out.max_depth, static_cast<f32>(depth));
    out.uvs.push_back(Vec2{from_edge, static_cast<f32>(depth)});
  };
  // The rim first, outermost ring first, each `spacing` further out along its sample's ray than the
  // next (so the first `edge` vertices bound the mesh, as the depth map's square takes them), at
  // an edge distance of 0; then the rings to the fan as they always were.
  for (u32 r = rim; r > 0; --r) {
    for (u32 j = 0; j < m; ++j)
      add(rim_point(edge[j], rim_offsets[r - 1]), 0.0f);
  }
  const u32 inner = rings - rim;
  for (u32 k = 0; k < inner; ++k) {
    const f32 t = inner_offsets.empty() ? 1.0f - static_cast<f32>(k) / static_cast<f32>(inner)
                                        : 1.0f - inner_offsets[k] / reach;
    for (u32 j = 0; j < m; ++j) {
      const Vec2 b = edge[j];
      add(Vec2{b.x * t, b.y * t}, (1.0f - t) * length2(b));
    }
  }
  f32 centre_edge = 0.0f;
  for (const Vec2& b : edge)
    centre_edge = centre_edge == 0.0f ? length2(b) : std::min(centre_edge, length2(b));
  add(Vec2{0.0f, 0.0f}, centre_edge);
  const u32 centre = vertices - 1;
  // Facing +y: the triangle's normal is (b - a) x (c - a), whose y is (c - a).x (b - a).z less
  // (b - a).x (c - a).z; a triangle wound the other way is turned.
  const auto tri = [&](u32 a, u32 b, u32 c) {
    const Vec3 pa = out.positions[a], pb = out.positions[b], pc = out.positions[c];
    const f32 ny = (pc.x - pa.x) * (pb.z - pa.z) - (pb.x - pa.x) * (pc.z - pa.z);
    out.indices.push_back(a);
    if (ny >= 0.0f) {
      out.indices.push_back(b);
      out.indices.push_back(c);
    } else {
      out.indices.push_back(c);
      out.indices.push_back(b);
    }
  };
  out.indices.reserve((rings - 1) * m * 6 + m * 3);
  for (u32 k = 0; k + 1 < rings; ++k) {
    for (u32 j = 0; j < m; ++j) {
      const u32 j1 = (j + 1) % m;
      const u32 a = k * m + j, b = k * m + j1, c = (k + 1) * m + j1, d = (k + 1) * m + j;
      tri(a, b, c);
      tri(a, c, d);
    }
  }
  for (u32 j = 0; j < m; ++j)
    tri((rings - 1) * m + j, (rings - 1) * m + (j + 1) % m, centre);
  return true;
}

Vec2 grid_vertex(const Body& body, u32 i, u32 j) noexcept {
  const f64 cell = static_cast<f64>(body.grid_cell_m);
  const f64 hx = 0.5 * cell * static_cast<f64>(body.grid_nx);
  const f64 hz = 0.5 * cell * static_cast<f64>(body.grid_nz);
  return Vec2{static_cast<f32>((static_cast<f64>(i) + 0.5) * cell - hx),
              static_cast<f32>((static_cast<f64>(j) + 0.5) * cell - hz)};
}

void build_grid_mesh(const Body& body, const scene_gen::Ground& ground, Mesh& out) {
  out = Mesh{};
  const u32 nx = body.grid_nx;
  const u32 nz = body.grid_nz;
  if (nx < 2 || nz < 2 || u64{nx} * u64{nz} > k_max_vertices) return;
  out.spacing = body.grid_cell_m;
  out.near_spacing = body.grid_cell_m;
  const u32 count = nx * nz;
  out.positions.reserve(count);
  out.normals.reserve(count);
  out.uvs.reserve(count);
  for (u32 j = 0; j < nz; ++j) {
    for (u32 i = 0; i < nx; ++i) {
      const Vec2 p = grid_vertex(body, i, j);
      const WorldPos at{body.center.x + static_cast<f64>(p.x), body.level_m,
                        body.center.z + static_cast<f64>(p.y)};
      // The depth under the vertex at the load, as every water mesh carries it: the cluster DAG
      // keeps its detail over relief by it (the live state draws the surface; this is the still
      // body's depth at the block's level).
      const f32 depth = static_cast<f32>(std::max(0.0, body.level_m - ground.surface(at)));
      out.max_depth = std::max(out.max_depth, depth);
      out.positions.push_back(Vec3{p.x, 0.0f, p.y});  // parked below, once the deepest is known
      out.normals.push_back(Vec3{0.0f, 1.0f, 0.0f});
      out.uvs.push_back(Vec2{k_grid_edge_m, depth});
    }
  }
  // **The rest pose is parked** under the deepest ground the grid lies over, by the rim's park:
  // whatever draws the rest pose (an entry the pool had no room for, a pass with no pool) draws
  // nothing above the ground, where a sheet at the level would cover dry ground with still water.
  const f32 rest_y = -(out.max_depth + k_grid_park_m);
  for (Vec3& p : out.positions)
    p.y = rest_y;
  out.indices.reserve((nx - 1) * (nz - 1) * 6);
  for (u32 j = 0; j + 1 < nz; ++j) {
    for (u32 i = 0; i + 1 < nx; ++i) {
      // (x, z), (x, z + 1), (x + 1, z) turns counter-clockwise seen from +y.
      const u32 a = j * nx + i;
      for (const u32 v : {a, a + nx, a + 1, a + 1, a + nx, a + nx + 1})
        out.indices.push_back(v);
    }
  }
}

Vector<u8> mesh_glb(const Mesh& mesh, Vec3 shallow, f32 roughness) {
  Vector<u8> bin;
  Vec3 lo{1e30f, 1e30f, 1e30f};
  Vec3 hi{-1e30f, -1e30f, -1e30f};
  for (const Vec3& p : mesh.positions) {
    lo = min(lo, p);
    hi = max(hi, p);
    put_f32(bin, p.x);
    put_f32(bin, p.y);
    put_f32(bin, p.z);
  }
  const u32 vertices = mesh.positions.size();
  const u32 normal_offset = bin.size();
  for (const Vec3& n : mesh.normals) {
    put_f32(bin, n.x);
    put_f32(bin, n.y);
    put_f32(bin, n.z);
  }
  const u32 uv_offset = bin.size();
  for (const Vec2& uv : mesh.uvs) {
    put_f32(bin, uv.x);
    put_f32(bin, uv.y);
  }
  const u32 index_offset = bin.size();
  for (const u32 i : mesh.indices)
    put_u32(bin, i);
  const u32 index_bytes = bin.size() - index_offset;
  auto n = [](u32 v) { return std::to_string(v); };
  std::string json =
      "{\"asset\":{\"version\":\"2.0\",\"generator\":\"engine water " + n(k_mesh_version) +
      "\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,"
      "\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
      "\"materials\":[{\"name\":\"water\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[" +
      num(shallow.x) + "," + num(shallow.y) + "," + num(shallow.z) +
      ",1],\"metallicFactor\":0,\"roughnessFactor\":" + num(roughness) +
      "}}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":" +
      n(vertices) + ",\"type\":\"VEC3\",\"min\":[" + num(lo.x) + "," + num(lo.y) + "," + num(lo.z) +
      "],\"max\":[" + num(hi.x) + "," + num(hi.y) + "," + num(hi.z) +
      "]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":" +
      n(vertices) +
      ",\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":" +
      n(vertices) +
      ",\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5125,\"count\":" +
      n(mesh.indices.size()) +
      ",\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
      n(normal_offset) + "},{\"buffer\":0,\"byteOffset\":" + n(normal_offset) +
      ",\"byteLength\":" + n(uv_offset - normal_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(uv_offset) +
      ",\"byteLength\":" + n(index_offset - uv_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(index_offset) + ",\"byteLength\":" + n(index_bytes) +
      "}],\"buffers\":[{\"byteLength\":" + n(bin.size()) + "}]}";
  while (json.size() % 4 != 0)
    json += ' ';
  Vector<u8> glb;
  glb.reserve(static_cast<u32>(28 + json.size() + bin.size()));
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(json.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  for (const char c : json)
    glb.push_back(static_cast<u8>(c));
  put_u32(glb, bin.size());
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  for (const u8 byte : bin)
    glb.push_back(byte);
  return glb;
}

std::string mesh_file_name(std::span<const u8> glb) {
  const u64 h = hash_bytes(glb.data(), glb.size(), 0x5741544552ull + k_mesh_version);
  char name[40];
  std::snprintf(name, sizeof(name), "water-%016llx.glb", static_cast<unsigned long long>(h));
  return name;
}

void build_depth_map(const Body& body, const Mesh& mesh, const scene_gen::Ground& ground,
                     DepthMap& out) {
  out = DepthMap{};
  if (mesh.positions.empty()) return;
  // The bounding square of the outline: the edge ring is the first `edge` vertices; a lattice mesh
  // (a body that fills, a polygon that is not star-shaped, a grid) has no ring, and its every
  // vertex is within its edge.
  f32 lo_x = 1e30f, lo_z = 1e30f, hi_x = -1e30f, hi_z = -1e30f;
  const u32 bounding = mesh.edge == 0 ? mesh.positions.size() : mesh.edge;
  for (u32 i = 0; i < bounding; ++i) {
    lo_x = std::min(lo_x, mesh.positions[i].x);
    hi_x = std::max(hi_x, mesh.positions[i].x);
    lo_z = std::min(lo_z, mesh.positions[i].z);
    hi_z = std::max(hi_z, mesh.positions[i].z);
  }
  const f64 side = static_cast<f64>(std::max(hi_x - lo_x, hi_z - lo_z));
  const f64 target = static_cast<f64>(mesh.spacing) * 0.25;
  const f64 wanted = target > 0.0 ? std::ceil(side / target) + 1.0 : 0.0;
  const u32 size = static_cast<u32>(
      std::clamp(wanted, static_cast<f64>(k_depth_map_min), static_cast<f64>(k_depth_map_max)));
  const f64 texel = side / static_cast<f64>(size - 1);
  const f64 x0 = 0.5 * (static_cast<f64>(lo_x) + static_cast<f64>(hi_x)) - 0.5 * side;
  const f64 z0 = 0.5 * (static_cast<f64>(lo_z) + static_cast<f64>(hi_z)) - 0.5 * side;
  out.size = size;
  out.origin = Vec2{static_cast<f32>(x0), static_cast<f32>(z0)};
  out.texel_m = static_cast<f32>(texel);
  out.mesh_far_m = mesh.spacing;
  out.mesh_near_m = mesh.near_spacing > 0.0f ? mesh.near_spacing : mesh.spacing;
  out.mesh_grade = mesh.grade;
  // The depths in f64 first, signed (the bank negative, down to the bank the map stores), then the
  // range they are quantized over. A grid body's bank is all of its ground (R265, 2026-11-29): its
  // live surface can stand anywhere over the grid, and the resolve lifts this map to it, so ground
  // clipped at a bank would read as water metres deep; the range is held to
  // `k_grid_depth_map_range_m` below instead. Every other body takes the bank rule it had, so its
  // map is the bytes it was.
  const f64 bank_cap = body.grid ? std::numeric_limits<f64>::infinity()
                                 : std::max(static_cast<f64>(k_depth_map_bank_min),
                                            2.0 * static_cast<f64>(body.tide_m) + 1.0);
  Vector<f64> depth(size * size);
  f64 deepest = 0.0;
  f64 highest = 0.0;
  for (u32 j = 0; j < size; ++j) {
    for (u32 i = 0; i < size; ++i) {
      // The texel's centre as the reader computes it, from the stored f32 frame.
      const f64 x =
          static_cast<f64>(out.origin.x) + static_cast<f64>(i) * static_cast<f64>(out.texel_m);
      const f64 z =
          static_cast<f64>(out.origin.y) + static_cast<f64>(j) * static_cast<f64>(out.texel_m);
      const WorldPos at{body.center.x + x, body.level_m, body.center.z + z};
      const f64 d = std::max(-bank_cap, body.level_m - ground.surface(at));
      depth[j * size + i] = d;
      deepest = std::max(deepest, d);
      highest = std::max(highest, -d);
    }
  }
  // A grid's range is held where a step of the 16 bits is a centimetre: ground higher than that
  // over the level is clipped there, as every body's bank is at its own cap.
  if (body.grid && deepest + highest > static_cast<f64>(k_grid_depth_map_range_m)) {
    highest = std::max(static_cast<f64>(k_grid_depth_map_range_m) - deepest, 0.0);
    for (f64& d : depth)
      d = std::max(d, -highest);
  }
  out.depth_max = static_cast<f32>(deepest);
  out.bank_max = static_cast<f32>(highest);
  out.texels.resize(size * size);
  const f64 bank = static_cast<f64>(out.bank_max);
  const f64 range = static_cast<f64>(out.depth_max) + bank;
  const f64 scale = range > 0.0 ? 65535.0 / range : 0.0;
  for (u32 t = 0; t < size * size; ++t)
    out.texels[t] =
        static_cast<u16>(std::clamp(std::floor((depth[t] + bank) * scale + 0.5), 0.0, 65535.0));
}

f32 depth_map_depth(const DepthMap& map, u32 i, u32 j) noexcept {
  const f64 range = static_cast<f64>(map.depth_max) + static_cast<f64>(map.bank_max);
  return static_cast<f32>(static_cast<f64>(map.texels[j * map.size + i]) / 65535.0 * range -
                          static_cast<f64>(map.bank_max));
}

Vector<u8> depth_map_bytes(const DepthMap& map) {
  Vector<u8> out;
  out.reserve(44 + map.texels.size() * 2);
  put_u32(out, 0x4d445745u);  // "EWDM"
  put_u32(out, k_depth_map_version);
  put_u32(out, map.size);
  put_f32(out, map.bank_max);
  put_f32(out, map.origin.x);
  put_f32(out, map.origin.y);
  put_f32(out, map.texel_m);
  put_f32(out, map.depth_max);
  put_f32(out, map.mesh_far_m);
  put_f32(out, map.mesh_near_m);
  put_f32(out, map.mesh_grade);
  for (const u16 t : map.texels) {
    out.push_back(static_cast<u8>(t & 0xffu));
    out.push_back(static_cast<u8>(t >> 8));
  }
  return out;
}

bool read_depth_map(std::span<const u8> bytes, DepthMap& out, std::string* error) {
  out = DepthMap{};
  auto u32_at = [&](usize at) {
    return u32{bytes[at]} | (u32{bytes[at + 1]} << 8) | (u32{bytes[at + 2]} << 16) |
           (u32{bytes[at + 3]} << 24);
  };
  auto f32_at = [&](usize at) {
    const u32 bits = u32_at(at);
    f32 v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
  };
  if (bytes.size() < 32 || u32_at(0) != 0x4d445745u) {
    if (error != nullptr) *error = "not a water depth map";
    return false;
  }
  const u32 version = u32_at(4);
  if (version < 1u || version > k_depth_map_version) {
    if (error != nullptr) *error = "a water depth map of version " + std::to_string(u32_at(4));
    return false;
  }
  const usize head = version >= 3u ? 44 : 32;
  const u32 size = u32_at(8);
  if (size < 2 || size > k_depth_map_max || bytes.size() != head + usize{size} * size * 2) {
    if (error != nullptr) *error = "a water depth map whose size does not match its bytes";
    return false;
  }
  out.size = size;
  out.origin = Vec2{f32_at(16), f32_at(20)};
  out.texel_m = f32_at(24);
  out.depth_max = f32_at(28);
  // Before version 3 the map said nothing of the mesh: its texel is a quarter of the spacing.
  out.mesh_far_m = version >= 3u ? f32_at(32) : 4.0f * out.texel_m;
  out.mesh_near_m = version >= 3u ? f32_at(36) : 4.0f * out.texel_m;
  out.mesh_grade = version >= 3u ? f32_at(40) : 0.0f;
  if (!finite(out.mesh_far_m) || !finite(out.mesh_near_m) || !finite(out.mesh_grade) ||
      out.mesh_far_m < 0.0f || out.mesh_near_m < 0.0f || out.mesh_grade < 0.0f) {
    if (error != nullptr) *error = "a water depth map whose mesh spacing is not a length";
    return false;
  }
  // Version 1's word 3 was 0 and its depths clamped at zero: no bank.
  out.bank_max = version == 1u ? 0.0f : f32_at(12);
  if (!finite(out.bank_max) || out.bank_max < 0.0f) {
    if (error != nullptr) *error = "a water depth map whose bank is not a height";
    return false;
  }
  out.texels.resize(size * size);
  for (u32 t = 0; t < size * size; ++t)
    out.texels[t] = static_cast<u16>(u32{bytes[head + usize{t} * 2]} |
                                     (u32{bytes[head + 1 + usize{t} * 2]} << 8));
  return true;
}

std::string body_file_stem(std::span<const u8> glb, std::span<const u8> map) {
  u64 h = hash_bytes(glb.data(), glb.size(), 0x5741544552ull + k_mesh_version);
  h = hash_bytes(map.data(), map.size(), h ^ (0x4445505448ull + k_depth_map_version));
  char name[40];
  std::snprintf(name, sizeof(name), "water-%016llx", static_cast<unsigned long long>(h));
  return name;
}

JsonValue generator_params(std::span<const scene::WaterBody> bodies, u32 claimed) {
  JsonValue list = JsonValue::array();
  for (const scene::WaterBody& body : bodies)
    list.push_back(schema::to_json(body));
  JsonValue params = JsonValue::object();
  params.set("bodies", std::move(list));
  if (claimed < bodies.size()) params.set("claimed", claimed);  // W227
  return params;
}

}  // namespace engine::water
