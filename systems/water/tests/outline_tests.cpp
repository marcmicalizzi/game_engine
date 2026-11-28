// A water body's outline of any shape (docs/subsystems/water.md, "A polygon of any shape", "A fill
// bounded by a polygon", "Where the outline is cut"; roadmap W188), no device. The fixture is an
// invented harbour: an L-shaped basin with two slips off its east arm and a pier off its west quay,
// open to a lake through a 30 m gap in its south side, with an island in the basin, all 2 km out
// on the world's x so the f64 path is used. The basin is drawn two ways — as a polygon, and as a
// fill bounded by a rectangle whose south side runs across the gap — and each is held to the
// polygon's own area, to its edge, to the point queries, and to what its cut edge carries.
#include <core/hash/hash.h>
#include <core/math/deterministic.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/water_outline.h>
#include <systems/water/water.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <thread>
#include <vector>

using namespace engine;

namespace {

// An f32 widened to f64, said where it happens (GCC and Clang warn on the implicit promotion).
constexpr f64 wide(f32 v) noexcept { return static_cast<f64>(v); }

constexpr f64 k_x0 = 2000.0;
constexpr f64 k_z0 = -1500.0;

// The basin, counter-clockwise, from the gap's west end: the gap (the cut), the east quay, the east
// arm with its two slips, the north quay, the west quay round the pier.
const f64 k_basin[][2] = {{-10, 0}, {20, 0},   {20, 30},  {60, 30}, {60, 50}, {54, 50},
                          {54, 62}, {50, 62},  {50, 50},  {42, 50}, {42, 62}, {38, 62},
                          {38, 50}, {-10, 50}, {-10, 24}, {5, 24},  {5, 20},  {-10, 20}};
constexpr f64 k_basin_area = 1500.0 + 800.0 + 96.0 - 60.0;  // channel, arm, slips, less the pier
// The water the ground holds: the basin opened at its gap into a lake to the south, 600 m across,
// wider than the fill's extent.
const f64 k_water[][2] = {{-300, -400}, {300, -400}, {300, 0}, {20, 0},   {20, 30},  {60, 30},
                          {60, 50},     {54, 50},    {54, 62}, {50, 62},  {50, 50},  {42, 50},
                          {42, 62},     {38, 62},    {38, 50}, {-10, 50}, {-10, 24}, {5, 24},
                          {5, 20},      {-10, 20},   {-10, 0}, {-300, 0}};
constexpr f64 k_island_x = 5.0, k_island_z = 38.0, k_island_r = 3.0;

Vector<WorldPos> points(const f64 (*pts)[2], u32 n) {
  Vector<WorldPos> out;
  for (u32 i = 0; i < n; ++i)
    out.push_back(WorldPos{k_x0 + pts[i][0], 0.0, k_z0 + pts[i][1]});
  return out;
}

const Vector<WorldPos>& basin() {
  static const Vector<WorldPos> b = points(k_basin, sizeof(k_basin) / sizeof(k_basin[0]));
  return b;
}
const Vector<WorldPos>& water_region() {
  static const Vector<WorldPos> w = points(k_water, sizeof(k_water) / sizeof(k_water[0]));
  return w;
}

// The ground: 0 on the water's edge, falling 2 m a metre into it to a floor 4 m down and rising as
// fast onto the quays to 1.5 m, with the island rising to 1 m over the level in the basin.
f64 harbour_ground(const void*, i64 x_mm, i64 z_mm) noexcept {
  const f64 x = static_cast<f64>(x_mm) / 1000.0, z = static_cast<f64>(z_mm) / 1000.0;
  const f64 d = scene_gen::water_polygon_signed_distance(water_region(), x, z);
  const f64 floor = std::clamp(-2.0 * d, -4.0, 1.5);
  const f64 dx = x - (k_x0 + k_island_x), dz = z - (k_z0 + k_island_z);
  const f64 island = 1.0 - (dx * dx + dz * dz) / (k_island_r * k_island_r);
  return std::max(floor, island);
}

scene_gen::Ground ground() {
  scene_gen::Ground g;
  g.surface_fn = &harbour_ground;
  return g;
}

scene::WaterBody polygon_block() {
  scene::WaterBody b;
  b.name = "harbour";
  b.level_m = 0.0;
  b.shape.polygon = basin();
  return b;
}

// The fill: seeded in the basin, bounded by a rectangle whose south side is the gap's line.
scene::WaterBody fill_block(bool bounded) {
  scene::WaterBody b;
  b.name = "harbour";
  b.level_m = 0.0;
  scene::WaterFill f;
  f.seed = WorldPos{k_x0 + 5.3, 0.0, k_z0 + 10.2};
  f.max_extent_m = 100.0f;
  if (bounded)
    f.bound = {WorldPos{k_x0 - 15, 0, k_z0}, WorldPos{k_x0 + 65, 0, k_z0},
               WorldPos{k_x0 + 65, 0, k_z0 + 70}, WorldPos{k_x0 - 15, 0, k_z0 + 70}};
  b.shape.fill = f;
  return b;
}

f64 mesh_area(const water::Mesh& mesh) {
  f64 area = 0.0;
  for (u32 t = 0; t + 2 < mesh.indices.size(); t += 3) {
    const Vec3 a = mesh.positions[mesh.indices[t]];
    const Vec3 b = mesh.positions[mesh.indices[t + 1]];
    const Vec3 c = mesh.positions[mesh.indices[t + 2]];
    area += 0.5 * (static_cast<f64>(c.x - a.x) * static_cast<f64>(b.z - a.z) -
                   static_cast<f64>(b.x - a.x) * static_cast<f64>(c.z - a.z));
  }
  return area;
}

// The mesh's boundary: the edges one triangle has. Their summed length, and whether every triangle
// edge is had by at most two triangles (watertight, no T in the inside).
struct Boundary {
  f64 length = 0.0;
  u32 open_edges = 0;
  u32 overused = 0;
};
Boundary boundary_of(const water::Mesh& mesh) {
  std::vector<std::pair<u64, u32>> edges;  // (a << 32 | b with a < b, count)
  for (u32 t = 0; t + 2 < mesh.indices.size(); t += 3)
    for (u32 k = 0; k < 3; ++k) {
      u32 a = mesh.indices[t + k], b = mesh.indices[t + (k + 1) % 3];
      if (a > b) std::swap(a, b);
      edges.emplace_back((u64{a} << 32) | b, 1u);
    }
  std::sort(edges.begin(), edges.end());
  Boundary out;
  for (u64 i = 0; i < edges.size();) {
    u64 j = i;
    while (j < edges.size() && edges[j].first == edges[i].first)
      ++j;
    const u64 count = j - i;
    if (count == 1) {
      const Vec3 a = mesh.positions[static_cast<u32>(edges[i].first >> 32)];
      const Vec3 b = mesh.positions[static_cast<u32>(edges[i].first & 0xffffffffu)];
      out.length +=
          std::sqrt(wide(b.x - a.x) * wide(b.x - a.x) + wide(b.z - a.z) * wide(b.z - a.z));
      ++out.open_edges;
    }
    if (count > 2) ++out.overused;
    i = j;
  }
  return out;
}

f64 perimeter(const Vector<WorldPos>& p) {
  f64 sum = 0.0;
  for (u32 i = 0; i < p.size(); ++i) {
    const WorldPos& a = p[i];
    const WorldPos& b = p[(i + 1) % p.size()];
    sum += std::sqrt((b.x - a.x) * (b.x - a.x) + (b.z - a.z) * (b.z - a.z));
  }
  return sum;
}

Vector<u8> glb_of(const water::Body& body, const scene_gen::Ground& g) {
  water::Mesh mesh;
  water::build_mesh(body, g, mesh);
  return water::mesh_glb(mesh, Vec3{0.3f, 0.55f, 0.5f}, 0.08f);
}

// **The clip's general paths** (W188, 2026-11-27): a polygon mesh held to the outline it was made
// from — the f32 `outline`, in f64 — on every measure that an overlap, a gap or a crack would move:
// the area against the shoelace (an overlap adds, a gap takes away), the open edges' length against
// the perimeter (an overlap and a gap can cancel in area; a crack, or two vertices at one place,
// adds open edge), no edge had by three triangles, no triangle's middle outside the outline by more
// than f32's rounding of it, every triangle facing up, and the same bytes twice.
struct Clipped {
  f64 area = 0.0, shoelace = 0.0, open = 0.0, perimeter = 0.0;
  u32 triangles = 0, outside = 0, down = 0, overused = 0;
  bool same = false;
};
Clipped clip_of(const water::Body& body) {
  water::Mesh mesh, again;
  water::build_polygon_mesh(body, scene_gen::Ground{}, mesh);
  water::build_polygon_mesh(body, scene_gen::Ground{}, again);
  Clipped out;
  const u32 n = body.outline.size();
  Vector<WorldPos> poly;
  for (u32 i = 0; i < n; ++i) {
    const Vec2 a = body.outline[i], b = body.outline[(i + 1) % n];
    out.shoelace += 0.5 * (wide(a.x) * wide(b.y) - wide(b.x) * wide(a.y));
    out.perimeter +=
        std::sqrt(wide(b.x - a.x) * wide(b.x - a.x) + wide(b.y - a.y) * wide(b.y - a.y));
    poly.push_back(WorldPos{wide(a.x), 0.0, wide(a.y)});
  }
  out.area = mesh_area(mesh);
  const Boundary edge = boundary_of(mesh);
  out.open = edge.length;
  out.overused = edge.overused;
  out.triangles = mesh.indices.size() / 3;
  for (u32 t = 0; t + 2 < mesh.indices.size(); t += 3) {
    const Vec3 a = mesh.positions[mesh.indices[t]], b = mesh.positions[mesh.indices[t + 1]],
               c = mesh.positions[mesh.indices[t + 2]];
    const f64 mx = (wide(a.x) + wide(b.x) + wide(c.x)) / 3.0;
    const f64 mz = (wide(a.z) + wide(b.z) + wide(c.z)) / 3.0;
    if (scene_gen::water_polygon_signed_distance(poly, mx, mz) < -1e-5) ++out.outside;
    if ((c.x - a.x) * (b.z - a.z) - (b.x - a.x) * (c.z - a.z) < 0.0f) ++out.down;
  }
  const Vector<u8> one = water::mesh_glb(mesh, Vec3{0.3f, 0.55f, 0.5f}, 0.08f);
  const Vector<u8> two = water::mesh_glb(again, Vec3{0.3f, 0.55f, 0.5f}, 0.08f);
  out.same = one.size() == two.size() && std::equal(one.begin(), one.end(), two.begin());
  return out;
}
// Held: the area to `area_m2` (f32's rounding of each boundary point moves the edge by half a unit
// in the last place, 0.2 to 0.5 micrometres a few metres from the centre and about 2 at the turned
// basin's 40, times the perimeter), the open edge to a
// millionth of the perimeter, and the rest exactly.
void check_clipped(const char* what, const water::Body& body, f64 area_m2) {
  const Clipped c = clip_of(body);
  MESSAGE(std::string(what) << ": " << c.triangles << " triangles, area " << c.area
                            << " m2 against " << c.shoelace << " (" << c.area - c.shoelace
                            << "), open edge " << c.open << " m against " << c.perimeter << " ("
                            << c.open - c.perimeter << "), " << c.outside << " middles outside, "
                            << c.down << " facing down, " << c.overused << " edges overused");
  CHECK(c.triangles > 0u);
  CHECK(std::fabs(c.area - c.shoelace) < area_m2);
  CHECK(c.open == doctest::Approx(c.perimeter).epsilon(1e-6));
  CHECK(c.overused == 0u);
  CHECK(c.outside == 0u);
  CHECK(c.down == 0u);
  CHECK(c.same);
}

// A body read from local points (x, z) turned by `angle` radians about the origin (the engine's
// own sine and cosine, never the C library's) and moved 2 km out, as the harbour is.
water::Body turned_body(const std::vector<std::pair<f64, f64>>& pts, f64 angle) {
  const f64 c = det::cos(angle), s = det::sin(angle);
  scene::WaterBody b;
  b.name = "turned";
  for (const auto& [x, z] : pts)
    b.shape.polygon.push_back(WorldPos{k_x0 + c * x - s * z, 0.0, k_z0 + s * x + c * z});
  water::Body body;
  std::string error;
  REQUIRE_MESSAGE(water::read_body(b, body, &error), error);
  return body;
}

std::vector<std::pair<f64, f64>> basin_points() {
  std::vector<std::pair<f64, f64>> out;
  for (const auto& p : k_basin)
    out.emplace_back(p[0], p[1]);
  return out;
}

// A comb, counter-clockwise: a strip of water 12 m by 2 m with fingers of water 4 m long standing
// on it, and the fingers and the dry gaps between them narrower than a 0.667 m cell or about one.
std::vector<std::pair<f64, f64>> comb_points() {
  const f64 widths[] = {0.3, 0.12, 0.5, 0.21, 0.8, 0.05};
  const f64 gaps[] = {0.25, 0.07, 0.6, 0.33, 0.9, 0.4};
  std::vector<std::pair<f64, f64>> out = {{0.0, 0.0}, {12.0, 0.0}, {12.0, 2.0}};
  f64 x = 11.6;
  for (u32 k = 0; k < 6; ++k) {
    out.emplace_back(x, 2.0);
    out.emplace_back(x, 6.0);
    out.emplace_back(x - widths[k], 6.0);
    out.emplace_back(x - widths[k], 2.0);
    x -= widths[k] + gaps[k];
  }
  out.emplace_back(0.0, 2.0);
  return out;
}

// A body made from its f32 outline directly, at the origin — so the lattice's lines are known to
// the case — for the edges built through and beside a node.
water::Body local_body(const Vector<Vec2>& outline) {
  water::Body body;
  body.name = "node";
  body.outline = outline;
  for (const Vec2& p : outline)
    body.polygon.push_back(WorldPos{wide(p.x), 0.0, wide(p.y)});
  return body;
}

// The lines `build_polygon_mesh` lays first along one axis (outline_mesh.cpp, `lay`: from a
// 0.381966 fraction of a cell below the box's low side, each line rounded to f32), which it keeps
// when no point of the polygon lies on one; a case that relies on them checks that the mesh has a
// vertex on the node it aimed at.
Vector<f32> first_lines(f32 lo, f32 spacing, u32 count) {
  const f64 s = wide(spacing), o = wide(lo) - 0.381966011250105 * s;
  Vector<f32> lines;
  for (u32 i = 0; i < count; ++i)
    lines.push_back(static_cast<f32>(o + static_cast<f64>(i) * s));
  return lines;
}

bool on_a_line(const Vector<f32>& lines, f32 v) {
  return std::find(lines.begin(), lines.end(), v) != lines.end();
}

f32 ulps(f32 v, i32 k) {
  while (k > 0) {
    v = std::nextafter(v, 1e30f);
    --k;
  }
  while (k < 0) {
    v = std::nextafter(v, -1e30f);
    ++k;
  }
  return v;
}

// A pentagon whose box's low corner is (x0, z0), so the lattice is `first_lines` of it, with its
// edge from A up and to the left to B: (x0, z0), (A.x, z0), A, B, (x0, B.z).
Vector<Vec2> pentagon(f32 x0, f32 z0, Vec2 a, Vec2 b) {
  return {Vec2{x0, z0}, Vec2{a.x, z0}, a, b, Vec2{x0, b.y}};
}

// Where an edge from a to b crosses the x line `line` and the z line `zline`, as the mesher finds
// them (f64 + - * / on the f32 points): the crossings' other coordinates.
void crossings_of(Vec2 a, Vec2 b, f32 line, f32 zline, f64& z_at_line, f64& x_at_zline) {
  const f64 ax = wide(a.x), az = wide(a.y), bx = wide(b.x), bz = wide(b.y);
  z_at_line = az + (bz - az) * ((wide(line) - ax) / (bx - ax));
  x_at_zline = ax + (bx - ax) * ((wide(zline) - az) / (bz - az));
}

bool has_vertex(const water::Body& body, f32 x, f32 z) {
  water::Mesh mesh;
  water::build_polygon_mesh(body, scene_gen::Ground{}, mesh);
  for (const Vec3& p : mesh.positions)
    if (p.x == x && p.z == z) return true;
  return false;
}

}  // namespace

TEST_CASE("water outline: a harbour as a polygon, meshed to its own edge") {
  const scene_gen::Ground g = ground();
  water::Body body;
  std::string error;
  REQUIRE_MESSAGE(water::read_body(polygon_block(), body, &error), error);
  CHECK_FALSE(body.star);  // the slips and the pier: until W188, refused
  water::Mesh mesh;
  water::build_mesh(body, g, mesh);
  REQUIRE(mesh.positions.size() > 1000u);
  CHECK(mesh.edge == 0u);
  CHECK(mesh.rim == 0u);
  // The area is the polygon's own (the shoelace), to f32's rounding of a mesh 2 km out.
  const f64 shoelace = 0.5 * scene_gen::water_polygon_area2(basin());
  CHECK(shoelace == doctest::Approx(k_basin_area));
  const f64 area = mesh_area(mesh);
  MESSAGE("harbour polygon: spacing " << mesh.spacing << " m, " << mesh.positions.size()
                                      << " vertices, " << mesh.indices.size() / 3
                                      << " triangles, area " << area << " m2 against " << shoelace);
  CHECK(std::fabs(area - shoelace) < 1e-3);
  // Watertight, and its boundary the polygon's perimeter: the edge is the polygon's, corners and
  // all, not a lattice's rounding of it.
  const Boundary edge = boundary_of(mesh);
  CHECK(edge.overused == 0u);
  CHECK(edge.length == doctest::Approx(perimeter(basin())).epsilon(1e-6));
  // Every corner of the polygon is a vertex; no vertex is outside the outline (f32's rounding at
  // 2 km is under a millimetre); every triangle's middle is inside it.
  for (const WorldPos& corner : basin()) {
    bool found = false;
    for (const Vec3& p : mesh.positions)
      found = found || (std::fabs(body.center.x + wide(p.x) - corner.x) < 1e-3 &&
                        std::fabs(body.center.z + wide(p.z) - corner.z) < 1e-3);
    CHECK(found);
  }
  for (const Vec3& p : mesh.positions)
    CHECK(scene_gen::water_polygon_signed_distance(basin(), body.center.x + wide(p.x),
                                                   body.center.z + wide(p.z)) > -1e-3);
  u32 outside = 0;
  for (u32 t = 0; t + 2 < mesh.indices.size(); t += 3) {
    const Vec3 a = mesh.positions[mesh.indices[t]], b = mesh.positions[mesh.indices[t + 1]],
               c = mesh.positions[mesh.indices[t + 2]];
    const f64 mx = body.center.x + (wide(a.x) + wide(b.x) + wide(c.x)) / 3.0;
    const f64 mz = body.center.z + (wide(a.z) + wide(b.z) + wide(c.z)) / 3.0;
    if (!scene_gen::water_polygon_contains(basin(), mx, mz)) ++outside;
    const f32 ny = (c.x - a.x) * (b.z - a.z) - (b.x - a.x) * (c.z - a.z);
    CHECK(ny >= 0.0f);
  }
  CHECK(outside == 0u);
  // Every point query agrees with the outline: in_outline, the signed distance's sign and depth_at.
  const water::Body bodies[] = {body};
  u32 asked = 0, disagreed = 0;
  for (f64 z = -8.0; z <= 70.0; z += 0.73) {
    for (f64 x = -18.0; x <= 68.0; x += 0.71) {
      const WorldPos at{k_x0 + x, 0.0, k_z0 + z};
      const bool in = scene_gen::water_polygon_contains(basin(), at.x, at.z);
      const f32 lx = static_cast<f32>(at.x - body.center.x),
                lz = static_cast<f32>(at.z - body.center.z);
      ++asked;
      if (water::in_outline(body, lx, lz) != in) ++disagreed;
      if ((water::inside_distance(body, lx, lz) > 0.0f) != in &&
          std::fabs(water::inside_distance(body, lx, lz)) > 1e-4f)
        ++disagreed;
      const f64 under = -g.surface(at);
      if ((water::depth_at(bodies, g, at) > 0.0f) != (in && under > 0.0)) ++disagreed;
    }
  }
  MESSAGE("point queries: " << asked << " points, " << disagreed << " disagreeing");
  CHECK(disagreed == 0u);
  // **The cut** (water.md, "Where the outline is cut"): the gap's edge stands over the lake's
  // floor, so what is derived there is water and not a shore — the vertices along it carry the
  // floor's depth, the depth map reads that depth at its texels, and the walker is in 4 m of water
  // at the line. The quays' edges stand on the ground at the level: depth 0, a shore.
  u32 cut = 0, quay = 0;
  for (u32 v = 0; v < mesh.positions.size(); ++v) {
    const f64 x = body.center.x + wide(mesh.positions[v].x) - k_x0;
    const f64 z = body.center.z + wide(mesh.positions[v].z) - k_z0;
    if (std::fabs(z) < 1e-3 && x > -6.0 && x < 16.0) {
      ++cut;
      CHECK(mesh.uvs[v].y == doctest::Approx(4.0).epsilon(1e-3));
    }
    if (std::fabs(x - 60.0) < 1e-3 && z > 31.0 && z < 49.0) {
      ++quay;
      CHECK(mesh.uvs[v].y < 1e-3f);
    }
  }
  CHECK(cut > 20u);
  CHECK(quay > 20u);
  water::DepthMap map;
  water::build_depth_map(body, mesh, g, map);
  REQUIRE(map.size > 0u);
  u32 texels = 0;
  for (u32 i = 0; i < map.size; ++i) {
    const f64 x =
        body.center.x + wide(map.origin.x) + wide(static_cast<f32>(i) * map.texel_m) - k_x0;
    // The row nearest the gap's line, a texel inside it.
    const f64 row = (k_z0 + 0.1 - body.center.z - wide(map.origin.y)) / wide(map.texel_m);
    const u32 j = static_cast<u32>(std::ceil(row));
    if (x < -6.0 || x > 16.0) continue;
    ++texels;
    CHECK(water::depth_map_depth(map, i, j) > 3.9f);
  }
  CHECK(texels > 20u);
  CHECK(water::depth_at(bodies, g, WorldPos{k_x0 + 5.0, 0.0, k_z0 + 0.01}) ==
        doctest::Approx(4.0).epsilon(1e-3));
  // The island: a polygon's water is where its shape says, so the mesh goes over it, at a depth
  // of 0 there (the ground stands above the level and hides it); the fill below meshes round it.
  bool over_island = false;
  for (u32 v = 0; v < mesh.positions.size(); ++v) {
    const f64 dx = body.center.x + wide(mesh.positions[v].x) - (k_x0 + k_island_x);
    const f64 dz = body.center.z + wide(mesh.positions[v].z) - (k_z0 + k_island_z);
    if (dx * dx + dz * dz < 1.0) {
      over_island = true;
      CHECK(mesh.uvs[v].y == 0.0f);
    }
  }
  CHECK(over_island);
}

TEST_CASE("water outline: the harbour as a fill bounded across its gap, round its island") {
  const scene_gen::Ground g = ground();
  water::Body body;
  std::string error;
  // With no bound the flood runs out through the gap to the lake and is refused at its extent.
  REQUIRE(water::read_body(fill_block(false), body, &error));
  CHECK_FALSE(water::fill_body(body, g, &error));
  CHECK(error.find("max_extent_m (100 m)") != std::string::npos);
  // Bounded, it fills the basin from its seed and stops at the gap's line.
  REQUIRE_MESSAGE(water::read_body(fill_block(true), body, &error), error);
  REQUIRE_MESSAGE(water::fill_body(body, g, &error), error);
  CHECK(body.region.loop_starts.size() == 2u);  // the basin's edge and the island's
  water::Mesh mesh;
  water::build_mesh(body, g, mesh);
  const f64 island = 3.14159265358979 * k_island_r * k_island_r;
  const f64 expected = k_basin_area - island;
  const f64 area = mesh_area(mesh);
  const Boundary edge = boundary_of(mesh);
  MESSAGE("harbour fill: spacing " << body.region.spacing << " m, " << mesh.positions.size()
                                   << " vertices, " << mesh.indices.size() / 3
                                   << " triangles, area " << area << " m2 against " << expected
                                   << ", boundary " << edge.length << " m");
  // The quays' contour is marching squares' on the lattice, so the corners of the slips and the
  // pier are cut by a fraction of a cell: within 1.5 % of the polygon's own area less the island.
  CHECK(area == doctest::Approx(expected).epsilon(0.015));
  CHECK(edge.overused == 0u);
  // No vertex outside the bound (an edge point is kept a 64th of a cell off a node, a centimetre
  // here), and none outside the basin by more than a quarter cell (the quays' contour).
  const scene::WaterBody bounded = fill_block(true);
  const Vector<WorldPos>& bound = bounded.shape.fill->bound;
  const f64 margin = wide(body.region.spacing) / 64.0 + 1e-3;
  for (const Vec3& p : mesh.positions) {
    const f64 x = body.center.x + wide(p.x), z = body.center.z + wide(p.z);
    CHECK(scene_gen::water_polygon_signed_distance(bound, x, z) > -margin);
    CHECK(scene_gen::water_polygon_signed_distance(basin(), x, z) >
          -0.25 * wide(body.region.spacing));
  }
  // Round the island: no triangle's middle on the island a quarter cell in from where its flank
  // meets the level. **And under every middle the ground stands at most the wall's 2 m a metre
  // times a third of a cell over the level** (W188, 2026-11-27): the contour is exact on a quay's
  // straight face (the ground is linear along a lattice edge there) and inside the water near a
  // corner (the ground rises as the distance to the corner, faster than the face's line), so only a
  // triangle in the one cell holding a convex corner of a quay stands its middle on the quay — two
  // vertices on the corner's two faces, each within a cell of it, and the third a wet node — and
  // the middle, a third of the way from each, is at most a third of a cell in from either face.
  // A quarter cell would be 0.333 m at 0.667 m cells, and a quay's corner reaches 0.408 m. The
  // bound is derived for corners along the lattice's axes, as the harbour's are: at a corner
  // oblique to them the middle can stand √2/3 of a cell in from a face, a bound √2 times as high
  // (0.629 m), which no fixture with an oblique quay holds yet.
  u32 on_island = 0;
  f64 highest = 0.0;
  for (u32 t = 0; t + 2 < mesh.indices.size(); t += 3) {
    const Vec3 a = mesh.positions[mesh.indices[t]], b = mesh.positions[mesh.indices[t + 1]],
               c = mesh.positions[mesh.indices[t + 2]];
    const WorldPos mid{body.center.x + (wide(a.x) + wide(b.x) + wide(c.x)) / 3.0, 0.0,
                       body.center.z + (wide(a.z) + wide(b.z) + wide(c.z)) / 3.0};
    highest = std::max(highest, g.surface(mid));
    const f64 dx = mid.x - (k_x0 + k_island_x), dz = mid.z - (k_z0 + k_island_z);
    if (std::sqrt(dx * dx + dz * dz) < k_island_r - 0.25 * wide(body.region.spacing)) ++on_island;
  }
  MESSAGE("the highest ground under a triangle's middle: " << highest << " m over the level");
  CHECK(on_island == 0u);
  CHECK(highest <= 2.0 * wide(body.region.spacing) / 3.0);
  // **The cut**: the vertices on the gap's line lie on the bound's line (to the 64th of a cell)
  // and carry the floor's depth, not a shore's zero.
  u32 cut = 0;
  for (u32 v = 0; v < mesh.positions.size(); ++v) {
    const f64 x = body.center.x + wide(mesh.positions[v].x) - k_x0;
    const f64 z = body.center.z + wide(mesh.positions[v].z) - k_z0;
    if (z < margin && x > -6.0 && x < 16.0) {
      ++cut;
      CHECK(z > -1e-3);
      CHECK(mesh.uvs[v].y == doctest::Approx(4.0).epsilon(1e-2));
    }
  }
  CHECK(cut > 20u);
  // Every point query agrees with the outline, a lattice cell clear of the quays, the island and
  // the bound: the basin's inside, less the island, above the gap's line.
  const water::Body bodies[] = {body};
  u32 asked = 0, disagreed = 0;
  for (f64 z = -8.0; z <= 70.0; z += 0.73) {
    for (f64 x = -18.0; x <= 68.0; x += 0.71) {
      const WorldPos at{k_x0 + x, 0.0, k_z0 + z};
      const f64 to_quay = scene_gen::water_polygon_signed_distance(basin(), at.x, at.z);
      const f64 di =
          std::sqrt((x - k_island_x) * (x - k_island_x) + (z - k_island_z) * (z - k_island_z));
      if (std::fabs(to_quay) < wide(body.region.spacing) ||
          std::fabs(di - k_island_r) < 2.0 * wide(body.region.spacing))
        continue;
      const bool in = to_quay > 0.0 && di > k_island_r;
      const f32 lx = static_cast<f32>(at.x - body.center.x),
                lz = static_cast<f32>(at.z - body.center.z);
      ++asked;
      if (water::in_outline(body, lx, lz) != in) ++disagreed;
      if ((water::depth_at(bodies, g, at) > 0.0f) != in) ++disagreed;
    }
  }
  MESSAGE("point queries: " << asked << " points, " << disagreed << " disagreeing");
  CHECK(disagreed == 0u);
  // Unflooded (a holder with no ground), the body answers its square within the bound alone.
  water::Body loose;
  REQUIRE(water::read_body(fill_block(true), loose, nullptr));
  CHECK(water::in_outline(loose, 0.0f, 0.0f));
  CHECK_FALSE(water::in_outline(loose, 0.0f, -10.3f - 1.0f));  // south of the gap's line
}

TEST_CASE("water outline: refused with a sentence that names the edge") {
  water::Body out;
  std::string error;
  const auto refused = [&](std::vector<std::pair<f64, f64>> pts, const char* words) {
    scene::WaterBody b;
    b.name = "pond";
    for (const auto& [x, z] : pts)
      b.shape.polygon.push_back(WorldPos{x, 0.0, z});
    error.clear();
    CHECK_FALSE(water::read_body(b, out, &error));
    MESSAGE(error);
    CHECK(error.find(words) != std::string::npos);
  };
  refused({{0, 0}, {10, 10}, {10, 0}, {0, 10}},
          "water body \"pond\": its polygon crosses itself: edge 0 (points 0 to 1) meets edge 2 "
          "(points 2 to 3)");
  refused({{0, 0}, {10, 0}, {10, 10}, {10, 0}, {0, 10}}, "repeats a point: point 3 is point 1");
  refused({{0, 0}, {5, 0}, {10, 0}}, "folds back on itself");
  refused({{0, 0}, {10, 0}, {5, 0}, {5, 5}}, "folds back on itself: edge 1 (points 1 to 2)");
  refused({{0, 0}, {10, 0}, {10, 10}, {0, 10}, {10, 5}},
          "crosses itself");  // a point on another edge
  refused({{0, 0}, {10, 0}}, "its polygon has fewer than three points");
  // Two points distinct in f64 and one in the f32 the mesh is made of, 2 km out (W188, 2026-11-27).
  {
    scene::WaterBody b;
    b.name = "pond";
    for (const auto& [x, z] : std::vector<std::pair<f64, f64>>{
             {0, 0}, {10, 0}, {10, 10}, {10 - 1e-9, 10 + 1e-9}, {0, 10}})
      b.shape.polygon.push_back(WorldPos{k_x0 + x, 0.0, k_z0 + z});
    error.clear();
    CHECK_FALSE(water::read_body(b, out, &error));
    MESSAGE(error);
    CHECK(error ==
          "water body \"pond\": its polygon, in the f32 its mesh is made of, repeats a point: "
          "point 3 is point 2");
  }
  // A bound is refused as a polygon is, and must hold its seed.
  scene::WaterBody fill = fill_block(true);
  fill.shape.fill->bound = {WorldPos{0, 0, 0}, WorldPos{10, 0, 10}, WorldPos{10, 0, 0},
                            WorldPos{0, 0, 10}};
  CHECK_FALSE(water::read_body(fill, out, &error));
  CHECK(error.find("its fill's bound crosses itself: edge 0 (points 0 to 1)") != std::string::npos);
  fill = fill_block(true);
  for (WorldPos& p : fill.shape.fill->bound)
    p.z += 200.0;
  CHECK_FALSE(water::read_body(fill, out, &error));
  CHECK(error.find("its fill's seed is outside its bound") != std::string::npos);
  // Either winding reads, to the same centre.
  scene::WaterBody cw = polygon_block();
  std::reverse(cw.shape.polygon.begin(), cw.shape.polygon.end());
  water::Body a, b;
  REQUIRE(water::read_body(polygon_block(), a, nullptr));
  REQUIRE(water::read_body(cw, b, nullptr));
  CHECK(std::fabs(a.center.x - b.center.x) < 1e-9);
  CHECK(std::fabs(a.center.z - b.center.z) < 1e-9);
}

TEST_CASE("water outline: the clip's general paths, on a turned basin, a comb and a slit") {
  // The basin turned by a radian, no rational multiple of a right angle: every edge oblique, each
  // crossing both lattice lines inside one cell somewhere, and the slips' and the pier's reflex
  // corners between oblique edges.
  const water::Body basin = turned_body(basin_points(), 1.0);
  CHECK_FALSE(basin.star);
  check_clipped("the basin turned by a radian", basin, 1e-3);
  // The comb: fingers of water 0.05 m to 0.8 m wide and dry gaps 0.07 m to 0.9 m, against 0.667 m
  // cells, so a cell holds two chains of one finger or of two, as laid and turned by 0.3 radians.
  check_clipped("the comb", turned_body(comb_points(), 0.0), 1e-4);
  check_clipped("the comb turned by 0.3 radians", turned_body(comb_points(), 0.3), 1e-4);
  // A dry slit 0.06 m wide and 6.5 m deep into a pond, square-ended and as a V, turned by 0.7.
  check_clipped(
      "a square slit",
      turned_body(
          {{0, 0}, {10, 0}, {10, 8}, {5.03, 8}, {5.03, 1.5}, {4.97, 1.5}, {4.97, 8}, {0, 8}}, 0.7),
      1e-4);
  check_clipped(
      "a V slit",
      turned_body({{0, 0}, {10, 0}, {10, 8}, {5.03, 8}, {5.0, 1.5}, {4.97, 8}, {0, 8}}, 0.7), 1e-4);
}

TEST_CASE("water outline: an edge through a node, and one within f32's rounding of a node") {
  // A pentagon whose box's low corner sets the lattice (`first_lines`), with an edge from A up and
  // to the left to B built through or beside a chosen node N.
  const f32 x0 = -6.1f, z0 = -5.3f;
  const f32 s = water::spacing_for(water::Body{});
  const Vector<f32> lx = first_lines(x0, s, 24), lz = first_lines(z0, s, 24);
  const auto clear = [&](Vec2 a, Vec2 b) {
    return !on_a_line(lx, a.x) && !on_a_line(lx, b.x) && !on_a_line(lz, a.y) && !on_a_line(lz, b.y);
  };
  // Through N exactly: A and B at N plus and less (1.75, -1.25), at a node where both are exact in
  // f32 (and on no line: 2 m would be three cells to f32's rounding), so the edge's two crossings
  // there have one t and are the node.
  bool through = false;
  for (u32 i = 4; i < 15 && !through; ++i)
    for (u32 j = 4; j < 15 && !through; ++j) {
      const f32 nx = lx[i], nz = lz[j];
      const Vec2 a{nx + 1.75f, nz - 1.25f}, b{nx - 1.75f, nz + 1.25f};
      if (wide(a.x) - wide(nx) != 1.75 || wide(a.y) - wide(nz) != -1.25 ||
          wide(b.x) - wide(nx) != -1.75 || wide(b.y) - wide(nz) != 1.25 || !clear(a, b))
        continue;
      MESSAGE("through node (" << i << ", " << j << ") at (" << nx << ", " << nz << ")");
      through = true;
      const water::Body body = local_body(pentagon(x0, z0, a, b));
      CHECK(has_vertex(body, nx, nz));
      check_clipped("an edge through a node", body, 1e-4);
    }
  CHECK(through);
  // Beside N, within half an f32 unit of it: A and B moved by units in the last place until the
  // edge's crossings of N's two lines both round to N in f32 while neither is on it — so they have
  // two t's — the edge passing below and to the left of N (N dry: the cell up and to the right of
  // N is not the edge's) and above and to the right of it (N wet).
  for (const i32 side : {-1, 1}) {
    bool found = false;
    for (u32 i = 4; i < 9 && !found; ++i)
      for (u32 j = 4; j < 9 && !found; ++j)
        for (i32 da = -48; da <= 48 && !found; ++da)
          for (i32 db = -48; db <= 48 && !found; ++db) {
            const f32 nx = lx[i], nz = lz[j];
            const Vec2 a{ulps(nx + 2.0f, da), nz - 1.5f}, b{nx - 2.0f, ulps(nz + 1.5f, db)};
            f64 z_at, x_at;
            crossings_of(a, b, nx, nz, z_at, x_at);
            if (static_cast<f32>(z_at) != nz || static_cast<f32>(x_at) != nx) continue;
            if (side < 0 ? !(z_at < wide(nz) && x_at < wide(nx))
                         : !(z_at > wide(nz) && x_at > wide(nx)))
              continue;
            if (!clear(a, b)) continue;
            found = true;
            const water::Body body = local_body(pentagon(x0, z0, a, b));
            MESSAGE("node (" << i << ", " << j << ") at (" << nx << ", " << nz << "), the edge "
                             << (side < 0 ? "below" : "above") << " it by " << (z_at - wide(nz))
                             << " m in z and " << (x_at - wide(nx)) << " m in x");
            CHECK(has_vertex(body, nx, nz));
            check_clipped(side < 0 ? "an edge within f32's rounding below a node"
                                   : "an edge within f32's rounding above a node",
                          body, 1e-4);
          }
    CHECK(found);
  }
}

TEST_CASE(
    "water outline: an edge whose crossing of one of a node's lines rounds onto it, the other "
    "not") {
  // **The partial snap** (W188, 2026-11-27): an edge of slope 1/16 (or 16) passing within half an
  // f32 unit of a node N crosses N's two lines a hair apart, and its crossing of the line it meets
  // steeply (the x line for slope 1/16) rounds onto N while its crossing of the line it meets at
  // the shallow angle, 16 times as far off N, does not. A and B are N plus and less (1.5, -0.09375)
  // (or (0.09375, -1.5)), each an f32 sum IEEE rounds the same on every toolchain, moved by units
  // in the last place along the shallow axis until the crossings fall so; on either side of N, at
  // both slopes. Until the mend of that day the walk ran along a cell's side from N to the crossing
  // that did not round, and the ear clip left a T there.
  const f32 x0 = -6.1f, z0 = -5.3f;
  const f32 s = water::spacing_for(water::Body{});
  const Vector<f32> lx = first_lines(x0, s, 24), lz = first_lines(z0, s, 24);
  const auto clear = [&](Vec2 a, Vec2 b) {
    return !on_a_line(lx, a.x) && !on_a_line(lx, b.x) && !on_a_line(lz, a.y) && !on_a_line(lz, b.y);
  };
  for (const bool steep : {false, true})
    for (const i32 side : {-1, 1}) {
      bool found = false;
      for (u32 i = 4; i < 9 && !found; ++i)
        for (u32 j = 4; j < 9 && !found; ++j)
          for (i32 da = -48; da <= 48 && !found; ++da)
            for (i32 db = -48; db <= 48 && !found; ++db) {
              const f32 nx = lx[i], nz = lz[j];
              const Vec2 a = steep ? Vec2{ulps(nx + 0.09375f, da), nz - 1.5f}
                                   : Vec2{nx + 1.5f, ulps(nz - 0.09375f, da)};
              const Vec2 b = steep ? Vec2{ulps(nx - 0.09375f, db), nz + 1.5f}
                                   : Vec2{nx - 1.5f, ulps(nz + 0.09375f, db)};
              f64 z_at, x_at;
              crossings_of(a, b, nx, nz, z_at, x_at);
              // The steep crossing's other coordinate rounds onto N and is not on it; the shallow
              // one's does not round onto N.
              const f64 steep_at = steep ? x_at : z_at, shallow_at = steep ? z_at : x_at;
              const f32 steep_n = steep ? nx : nz, shallow_n = steep ? nz : nx;
              if (static_cast<f32>(steep_at) != steep_n || steep_at == wide(steep_n) ||
                  static_cast<f32>(shallow_at) == shallow_n)
                continue;
              if (side < 0 ? !(z_at < wide(nz) && x_at < wide(nx))
                           : !(z_at > wide(nz) && x_at > wide(nx)))
                continue;
              if (!clear(a, b)) continue;
              found = true;
              const water::Body body = local_body(pentagon(x0, z0, a, b));
              MESSAGE("slope " << std::string(steep ? "16" : "1/16") << ", node (" << i << ", " << j
                               << ") at (" << nx << ", " << nz << "), the edge "
                               << (side < 0 ? "below" : "above") << " it by " << (z_at - wide(nz))
                               << " m in z and " << (x_at - wide(nx)) << " m in x");
              CHECK(has_vertex(body, nx, nz));
              check_clipped(steep ? (side < 0 ? "slope 16, the crossings below a node"
                                              : "slope 16, the crossings above a node")
                                  : (side < 0 ? "slope 1/16, the crossings below a node"
                                              : "slope 1/16, the crossings above a node"),
                            body, 1e-4);
            }
      CHECK(found);
    }
}

TEST_CASE(
    "water outline: a point within units in the last place of a node, both edges through it") {
  // A polygon's point P one to four units in the last place up and to the right of node N (i, i),
  // its two edges leaving it towards the box's low corner — one to the left side, one to the
  // bottom, half a metre from the corner — each crossing both of N's lines within half an f32 unit
  // of N, so the walk meets N, P and N again (W188, 2026-11-27). Twice: the wedge between the edges
  // as the water (P a spit's tip, the cell up and to the right of N dry), and as a dry slit into a
  // square of water (P the slit's head, that cell wet). Until that day the boundary's run N, P, N
  // was a chain of that cell entering and leaving at one corner, its piece nothing, so the slit's
  // cell was a hole.
  const f32 x0 = -6.1f, z0 = -5.3f;
  const f32 s = water::spacing_for(water::Body{});
  const Vector<f32> lx = first_lines(x0, s, 24), lz = first_lines(z0, s, 24);
  const auto clear = [&](Vec2 a, Vec2 b) {
    return !on_a_line(lx, a.x) && !on_a_line(lx, b.x) && !on_a_line(lz, a.y) && !on_a_line(lz, b.y);
  };
  const Vec2 left{x0, z0 + 0.5f}, bottom{x0 + 0.5f, z0}, top{x0 + 7.0f, z0 + 7.0f};
  for (const bool slit : {false, true}) {
    bool found = false;
    for (u32 i = 4; i < 9 && !found; ++i)
      for (i32 px = 1; px <= 4 && !found; ++px)
        for (i32 pz = 1; pz <= 4 && !found; ++pz) {
          const f32 nx = lx[i], nz = lz[i];
          const Vec2 p{ulps(nx, px), ulps(nz, pz)};
          // The two edges at P in the polygon's own order, as the mesher walks them.
          const Vec2 into = slit ? left : bottom, out_of = slit ? bottom : left;
          bool snaps = true;
          for (const auto& [a, b] : {std::pair{into, p}, std::pair{p, out_of}}) {
            f64 z_at, x_at;
            crossings_of(a, b, nx, nz, z_at, x_at);
            snaps = snaps && static_cast<f32>(z_at) == nz && static_cast<f32>(x_at) == nx;
          }
          if (!snaps || !clear(left, bottom) || !clear(p, top)) continue;
          found = true;
          const Vector<Vec2> outline =
              slit ? Vector<Vec2>{bottom, Vec2{top.x, z0}, top, Vec2{x0, top.y}, left, p}
                   : Vector<Vec2>{Vec2{x0, z0}, bottom, p, left};
          MESSAGE("node (" << i << ", " << i << ") at (" << nx << ", " << nz << "), the point "
                           << px << " and " << pz << " units up and to the right of it");
          // As laid, P is the polygon's last point (the slit) or its third (the spit); turned so
          // that P is point 0, the walk starts at P between its two visits of N, and the point
          // goes by the walk's wrap-around (outline_mesh.cpp, "The walk's first point").
          for (const bool first : {false, true}) {
            Vector<Vec2> ring = outline;
            if (first) {
              const u32 at = slit ? 5u : 2u;
              std::rotate(ring.begin(), ring.begin() + at, ring.end());
              REQUIRE(ring[0].x == p.x);
              REQUIRE(ring[0].y == p.y);
            }
            const water::Body body = local_body(ring);
            CHECK(has_vertex(body, nx, nz));
            check_clipped(slit ? (first ? "a dry slit's head beside a node, as point 0"
                                        : "a dry slit's head beside a node")
                               : (first ? "a spit's tip beside a node, as point 0"
                                        : "a spit's tip beside a node"),
                          body, 1e-4);
          }
        }
    CHECK(found);
  }
}

TEST_CASE("water outline: a fill bounded wider than its extent is still refused at its extent") {
  // Seeded in the lake, 200 m south of the gap, inside a bound 500 m by 450 m that is 190 m from
  // the seed at its nearest: the flood reaches its 100 m extent first, and the bound does not
  // stand in for it.
  scene::WaterBody b = fill_block(true);
  b.shape.fill->seed = WorldPos{k_x0, 0.0, k_z0 - 200.0};
  b.shape.fill->bound = {
      WorldPos{k_x0 - 250.0, 0.0, k_z0 - 390.0}, WorldPos{k_x0 + 250.0, 0.0, k_z0 - 390.0},
      WorldPos{k_x0 + 250.0, 0.0, k_z0 + 60.0}, WorldPos{k_x0 - 250.0, 0.0, k_z0 + 60.0}};
  water::Body body;
  std::string error;
  REQUIRE_MESSAGE(water::read_body(b, body, &error), error);
  CHECK_FALSE(water::fill_body(body, ground(), &error));
  MESSAGE(error);
  CHECK(error.find("max_extent_m (100 m)") != std::string::npos);
}

TEST_CASE("water outline: a polygon no spacing can mesh is refused with a sentence") {
  // More points than the mesh's budget of vertices: every one of the 64 spacings is too fine.
  Vector<Vec2> ring;
  for (u32 k = 0; k < 70000; ++k) {
    const f64 a = 6.283185307179586 * static_cast<f64>(k) / 70000.0;
    ring.push_back(
        Vec2{static_cast<f32>(10.0 * det::cos(a)), static_cast<f32>(10.0 * det::sin(a))});
  }
  water::Body body = local_body(ring);
  body.name = "fine";
  water::Mesh mesh;
  std::string error;
  CHECK_FALSE(water::build_mesh(body, scene_gen::Ground{}, mesh, &error));
  CHECK(mesh.positions.empty());
  MESSAGE(error);
  CHECK(error ==
        "water body \"fine\": its polygon's mesh keeps under 65536 vertices at no spacing from "
        "0.666667 m (it has 70000 points)");
}

TEST_CASE("water outline: the same bytes twice, at one and four threads, and pinned") {
  const scene_gen::Ground g = ground();
  water::Body poly, fill;
  REQUIRE(water::read_body(polygon_block(), poly, nullptr));
  REQUIRE(water::read_body(fill_block(true), fill, nullptr));
  REQUIRE(water::fill_body(fill, g, nullptr));
  const Vector<u8> poly_glb = glb_of(poly, g);
  const Vector<u8> fill_glb = glb_of(fill, g);
  // Four threads at once, each reading, flooding and meshing both bodies again from the blocks.
  std::vector<Vector<u8>> polys(4), fills(4);
  std::vector<std::thread> threads;
  for (u32 t = 0; t < 4; ++t)
    threads.emplace_back([&, t] {
      water::Body p, f;
      if (!water::read_body(polygon_block(), p, nullptr)) return;
      if (!water::read_body(fill_block(true), f, nullptr) || !water::fill_body(f, g, nullptr))
        return;
      polys[t] = glb_of(p, g);
      fills[t] = glb_of(f, g);
    });
  for (std::thread& t : threads)
    t.join();
  for (u32 t = 0; t < 4; ++t) {
    REQUIRE(polys[t].size() == poly_glb.size());
    CHECK(std::equal(poly_glb.begin(), poly_glb.end(), polys[t].begin()));
    REQUIRE(fills[t].size() == fill_glb.size());
    CHECK(std::equal(fill_glb.begin(), fill_glb.end(), fills[t].begin()));
  }
  water::Mesh mesh;
  water::build_mesh(poly, g, mesh);
  water::DepthMap map;
  water::build_depth_map(poly, mesh, g, map);
  const Vector<u8> map_bytes = water::depth_map_bytes(map);
  const u64 hp = hash_bytes(poly_glb.data(), poly_glb.size(), 0);
  const u64 hf = hash_bytes(fill_glb.data(), fill_glb.size(), 0);
  const u64 hm = hash_bytes(map_bytes.data(), map_bytes.size(), 0);
  MESSAGE("harbour GLBs: polygon " << poly_glb.size() << " bytes, hash " << std::hex << hp
                                   << "; fill " << std::dec << fill_glb.size() << " bytes, hash "
                                   << std::hex << hf << "; polygon's map hash " << hm);
  // Taken on MSVC (2026-11-26); GCC and Clang must reproduce them (water.md, "Determinism").
  CHECK(hp == 3681236067540021720ull);
  CHECK(hf == 6978226830836723924ull);
  CHECK(hm == 17042699399074280579ull);
  // The harbour's edges lie along the axes, so no crossing of them snaps, drops or splits a chain.
  // The basin turned by a radian takes those paths (every edge oblique, crossings of both lines in
  // one cell, reflex corners between oblique edges): its mesh pinned too (W188, 2026-11-27).
  const water::Body turned = turned_body(basin_points(), 1.0);
  const Vector<u8> turned_glb = glb_of(turned, scene_gen::Ground{});
  const Vector<u8> turned_again = glb_of(turned, scene_gen::Ground{});
  REQUIRE(turned_again.size() == turned_glb.size());
  CHECK(std::equal(turned_glb.begin(), turned_glb.end(), turned_again.begin()));
  const u64 ht = hash_bytes(turned_glb.data(), turned_glb.size(), 0);
  MESSAGE("the basin turned by a radian: " << std::dec << turned_glb.size() << " bytes, hash " << ht
                                           << " (decimal)");
  // Taken on MSVC (2026-11-27); GCC and Clang must reproduce it.
  CHECK(ht == 7615048285525100456ull);
}
