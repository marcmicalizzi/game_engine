// The spaces under a terrain (terrain_spaces.h; docs/subsystems/terrain.md, "Spaces under the
// ground"; roadmap W323).
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/terrain_spaces.h>
#include <domain/scene_gen/water_outline.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace engine::scene_gen {

namespace {

constexpr i64 k_cell_mm = static_cast<i64>(k_world_cell_m) * 1000;

i64 cell_of(i64 mm) noexcept {
  const i64 q = mm / k_cell_mm;
  return mm % k_cell_mm < 0 ? q - 1 : q;
}

u64 cell_key(i64 cx, i64 cz) noexcept {
  return (static_cast<u64>(static_cast<u32>(static_cast<i32>(cx))) << 32) |
         static_cast<u64>(static_cast<u32>(static_cast<i32>(cz)));
}

// Which side of ab the point c is on, in f64 from a: a sentence at the load rests on it, and no
// question asked on a tick does.
f64 side(const WorldPos& a, const WorldPos& b, const WorldPos& c) noexcept {
  return (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x);
}

bool edges_cross(const WorldPos& a, const WorldPos& b, const WorldPos& c,
                 const WorldPos& d) noexcept {
  const f64 s0 = side(a, b, c), s1 = side(a, b, d);
  const f64 s2 = side(c, d, a), s3 = side(c, d, b);
  return ((s0 > 0.0 && s1 < 0.0) || (s0 < 0.0 && s1 > 0.0)) &&
         ((s2 > 0.0 && s3 < 0.0) || (s2 < 0.0 && s3 > 0.0));
}

bool polygons_meet(std::span<const WorldPos> a, std::span<const WorldPos> b) noexcept {
  for (const WorldPos& p : a)
    if (water_polygon_signed_distance(b, p.x, p.z) >= 0.0) return true;
  for (const WorldPos& p : b)
    if (water_polygon_signed_distance(a, p.x, p.z) >= 0.0) return true;
  for (usize i = 0; i < a.size(); ++i)
    for (usize j = 0; j < b.size(); ++j)
      if (edges_cross(a[i], a[(i + 1) % a.size()], b[j], b[(j + 1) % b.size()])) return true;
  return false;
}

// Whether the body's outline, as far as the scene file says it, reaches the footprint.
bool reaches(const scene::WaterBody& body, std::span<const WorldPos> footprint) noexcept {
  if (body.open) return true;
  if (body.shape.circle.has_value()) {
    const scene::WaterCircle& circle = *body.shape.circle;
    return water_polygon_signed_distance(footprint, circle.center.x, circle.center.z) >
           -static_cast<f64>(circle.radius_m);
  }
  if (body.shape.polygon.size() >= 3)
    return polygons_meet({body.shape.polygon.data(), body.shape.polygon.size()}, footprint);
  return true;  // a fill or a live grid: its shore is the ground's to say, and not read yet
}

}  // namespace

void TerrainSpaces::clear() noexcept {
  prisms_.clear();
  points_.clear();
  names_.clear();
  water_.clear();
  wide_.clear();
  binned_.clear();
  bins_.clear();
  x0_ = x1_ = y0_ = y1_ = z0_ = z1_ = 0.0;
}

bool TerrainSpaces::build(std::span<const scene::TerrainSpace> spaces,
                          std::span<const scene::WaterBody> water, std::string* error) {
  clear();
  const auto fail = [&](const scene::TerrainSpace& space, usize index, const std::string& why) {
    if (error != nullptr) {
      *error = "terrain space " + std::to_string(index) +
               (space.name.empty() ? std::string() : " (\"" + space.name + "\")") + ": " + why;
    }
    clear();
    return false;
  };
  struct Binned {
    u64 cell = 0;
    u32 space = 0;
  };
  Vector<Binned> binned;
  i64 lo_x = 0, hi_x = 0, lo_y = 0, hi_y = 0, lo_z = 0, hi_z = 0;
  for (usize k = 0; k < spaces.size(); ++k) {
    const scene::TerrainSpace& space = spaces[k];
    const std::span<const WorldPos> footprint(space.polygon.data(), space.polygon.size());
    std::string why;
    if (!water_polygon_check(footprint, "polygon", &why)) return fail(space, k, why);
    for (const WorldPos& p : footprint) {
      if (!world_cell_valid(WorldPos{p.x, 0.0, p.z}))
        return fail(space, k, "its polygon has a point outside the world");
    }
    // A comparison with a number that is not one is false, so this refuses a NaN too.
    if (!world_cell_valid(WorldPos{0.0, space.floor_m, 0.0}) ||
        !world_cell_valid(WorldPos{0.0, space.roof_m, 0.0}))
      return fail(space, k, "its floor_m or its roof_m is not a height in the world");
    Prism p;
    p.floor = nearest_mm(space.floor_m);
    p.roof = nearest_mm(space.roof_m);
    if (p.floor >= p.roof) return fail(space, k, "its floor_m is not under its roof_m");
    p.first = points_.size();
    p.corners = static_cast<u32>(footprint.size());
    for (usize i = 0; i < footprint.size(); ++i) {
      const PointMm at{nearest_mm(footprint[i].x), nearest_mm(footprint[i].z)};
      p.x0 = i == 0 ? at.x : std::min(p.x0, at.x);
      p.x1 = i == 0 ? at.x : std::max(p.x1, at.x);
      p.z0 = i == 0 ? at.z : std::min(p.z0, at.z);
      p.z1 = i == 0 ? at.z : std::max(p.z1, at.z);
      points_.push_back(at);
    }
    constexpr i64 k_most_side_mm = static_cast<i64>(k_most_side_m) * 1000;
    if (p.x1 - p.x0 > k_most_side_mm || p.z1 - p.z0 > k_most_side_mm)
      return fail(space, k, "its polygon is more than 2000 km across");
    // Strictly inside, in whole millimetres: a footprint one wide holds no point at all.
    if (p.x1 - p.x0 < 2 || p.z1 - p.z0 < 2)
      return fail(space, k, "its polygon is under two millimetres across, so nothing is inside it");
    Vector<std::string> named;
    for (const std::string& body : space.water) {
      bool known = false;
      bool here = false;
      for (const scene::WaterBody& b : water) {
        if (b.name.empty() || b.name != body) continue;
        known = true;
        here = here || reaches(b, footprint);
      }
      if (!known)
        return fail(space, k,
                    "it names the water body \"" + body + "\", which the scene does not have");
      if (!here)
        return fail(space, k,
                    "it names the water body \"" + body +
                        "\", whose outline does not reach the space's polygon");
      named.push_back(body);
    }
    const u32 index = prisms_.size();
    const i64 cx0 = cell_of(p.x0), cx1 = cell_of(p.x1);
    const i64 cz0 = cell_of(p.z0), cz1 = cell_of(p.z1);
    if ((cx1 - cx0 + 1) * (cz1 - cz0 + 1) > k_most_cells) {
      wide_.push_back(index);
    } else {
      for (i64 cz = cz0; cz <= cz1; ++cz)
        for (i64 cx = cx0; cx <= cx1; ++cx)
          binned.push_back(Binned{cell_key(cx, cz), index});
    }
    lo_x = index == 0 ? p.x0 : std::min(lo_x, p.x0);
    hi_x = index == 0 ? p.x1 : std::max(hi_x, p.x1);
    lo_y = index == 0 ? p.floor : std::min(lo_y, p.floor);
    hi_y = index == 0 ? p.roof : std::max(hi_y, p.roof);
    lo_z = index == 0 ? p.z0 : std::min(lo_z, p.z0);
    hi_z = index == 0 ? p.z1 : std::max(hi_z, p.z1);
    prisms_.push_back(p);
    names_.push_back(space.name);
    water_.push_back(std::move(named));
  }
  // The runs, by cell and then by the scene's order, so the first a cell finds is the scene's.
  std::sort(binned.begin(), binned.end(), [](const Binned& a, const Binned& b) {
    return a.cell != b.cell ? a.cell < b.cell : a.space < b.space;
  });
  binned_.reserve(binned.size());
  for (u32 i = 0; i < binned.size();) {
    Run run;
    run.first = i;
    const u64 cell = binned[i].cell;
    for (; i < binned.size() && binned[i].cell == cell; ++i)
      binned_.push_back(binned[i].space);
    run.count = i - run.first;
    bins_.insert(cell, run);
  }
  if (!prisms_.empty()) {
    x0_ = static_cast<f64>(lo_x) / 1000.0 - 1.0;
    x1_ = static_cast<f64>(hi_x) / 1000.0 + 1.0;
    y0_ = static_cast<f64>(lo_y) / 1000.0 - 1.0;
    y1_ = static_cast<f64>(hi_y) / 1000.0 + 1.0;
    z0_ = static_cast<f64>(lo_z) / 1000.0 - 1.0;
    z1_ = static_cast<f64>(hi_z) / 1000.0 + 1.0;
  }
  return true;
}

// Strictly inside. The crossings are the half-open even-odd rule the holes use, which puts a point
// on an edge inside or outside by which side the interior is; so an edge the point stands on is
// looked for first and answers "outside". The differences are at most the footprint's side
// (`k_most_side_m`), so each product fits an i64 and the comparison is exact.
bool TerrainSpaces::inside(const Prism& p, i64 x, i64 z) const noexcept {
  if (x <= p.x0 || x >= p.x1 || z <= p.z0 || z >= p.z1) return false;
  const PointMm* at = points_.data() + p.first;
  bool in = false;
  for (u32 a = 0, b = p.corners - 1; a < p.corners; b = a++) {
    const i64 xa = at[a].x, za = at[a].z;
    const i64 xb = at[b].x, zb = at[b].z;
    const i64 lhs = (x - xa) * (zb - za);
    const i64 rhs = (xb - xa) * (z - za);
    if (lhs == rhs && x >= std::min(xa, xb) && x <= std::max(xa, xb) && z >= std::min(za, zb) &&
        z <= std::max(za, zb))
      return false;
    if ((za > z) == (zb > z)) continue;
    if (zb > za ? lhs < rhs : lhs > rhs) in = !in;
  }
  return in;
}

template <typename Admits, typename Take>
void TerrainSpaces::over(f64 x, f64 z, u32* bins, Admits&& admits, Take&& take) const noexcept {
  if (prisms_.empty() || !(x > x0_ && x < x1_ && z > z0_ && z < z1_)) return;
  const i64 xm = nearest_mm(x);
  const i64 zm = nearest_mm(z);
  const auto look = [&](u32 index) {
    const Prism& p = prisms_[index];
    if (admits(p) && inside(p, xm, zm)) take(index);
  };
  for (const u32 index : wide_)
    look(index);
  if (bins != nullptr) ++*bins;
  const Run* run = bins_.find_value(cell_key(cell_of(xm), cell_of(zm)));
  if (run == nullptr) return;
  for (u32 i = 0; i < run->count; ++i)
    look(binned_[run->first + i]);
}

u32 TerrainSpaces::find(WorldPos at, u32* bins) const noexcept {
  u32 found = k_none;
  if (!(at.y > y0_ && at.y < y1_)) return found;
  const i64 y = nearest_mm(at.y);
  over(
      at.x, at.z, bins, [&](const Prism& p) { return y >= p.floor && y <= p.roof; },
      [&](u32 index) { found = std::min(found, index); });
  return found;
}

bool TerrainSpaces::names_body(WorldPos at, std::string_view body) const noexcept {
  bool named = false;
  if (!(at.y > y0_ && at.y < y1_)) return named;
  const i64 y = nearest_mm(at.y);
  over(
      at.x, at.z, nullptr, [&](const Prism& p) { return y >= p.floor && y <= p.roof; },
      [&](u32 index) {
        for (const std::string& name : water_[index])
          named = named || std::string_view(name) == body;
      });
  return named;
}

bool TerrainSpaces::roofs(f64 x, f64 z, f64 top_y) const noexcept {
  bool under = false;
  if (!world_cell_valid(WorldPos{0.0, top_y, 0.0})) return under;
  const i64 top = nearest_mm(top_y);
  over(
      x, z, nullptr, [&](const Prism& p) { return top <= p.roof; }, [&](u32) { under = true; });
  return under;
}

}  // namespace engine::scene_gen
