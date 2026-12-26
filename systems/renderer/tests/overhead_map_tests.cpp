// The overhead map's filler (systems/renderer/overhead_map.h; docs/subsystems/precipitation.md,
// "The overhead map"), with no device: the fill against a vertical line up from every sub-cell
// through every triangle, the same words however the eye came, a scene moved by whole cells, a tail
// that changes, and what is left out.
#include <core/math/math.h>
#include <core/math/world.h>
#include <core/memory/memory.h>
#include <systems/renderer/overhead_map.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::renderer;

namespace {

// Two meshes by hand: a unit slab (its top and bottom, two triangles each, and one wall) and a
// tilted triangle.
OverheadSource shapes() {
  OverheadSource s;
  const auto mesh = [&](std::initializer_list<Vec3> corners) {
    OverheadSource::Mesh m;
    m.first_index = static_cast<u32>(s.indices.size());
    m.lo = *corners.begin();
    m.hi = *corners.begin();
    for (const Vec3& p : corners) {
      m.lo = Vec3{std::fmin(m.lo.x, p.x), std::fmin(m.lo.y, p.y), std::fmin(m.lo.z, p.z)};
      m.hi = Vec3{std::fmax(m.hi.x, p.x), std::fmax(m.hi.y, p.y), std::fmax(m.hi.z, p.z)};
      s.indices.push_back(static_cast<u32>(s.vertices.size()));
      s.vertices.push_back(p);
    }
    m.index_count = static_cast<u32>(s.indices.size()) - m.first_index;
    s.meshes.push_back(m);
  };
  const Vec3 a{-0.5f, 0.5f, -0.5f}, b{0.5f, 0.5f, -0.5f}, c{0.5f, 0.5f, 0.5f}, d{-0.5f, 0.5f, 0.5f};
  const Vec3 e{-0.5f, -0.5f, -0.5f}, f{0.5f, -0.5f, -0.5f}, g{0.5f, -0.5f, 0.5f},
      h{-0.5f, -0.5f, 0.5f};
  mesh({a, b, c, a, c, d, e, g, f, e, h, g, a, e, f});
  mesh({Vec3{0.0f, 0.0f, 0.0f}, Vec3{3.0f, 1.0f, 0.5f}, Vec3{0.7f, 2.0f, 2.9f}});
  return s;
}

gfx::InstanceDesc placed(u32 mesh, WorldPos at, Vec3 scale, f32 yaw = 0.0f) {
  gfx::InstanceDesc out;
  const WorldCell cell = to_cell(at);
  const f32 cs = std::cos(yaw), sn = std::sin(yaw);
  out.rows[0] = Vec4{cs * scale.x, 0.0f, sn * scale.z, cell.local.x};
  out.rows[1] = Vec4{0.0f, scale.y, 0.0f, cell.local.y};
  out.rows[2] = Vec4{-sn * scale.x, 0.0f, cs * scale.z, cell.local.z};
  out.cell = cell.cell;
  out.mesh = mesh;
  out.scale_max = std::fmax(scale.x, std::fmax(scale.y, scale.z));
  return out;
}

// A small street's worth: slabs of every size, a long roof over many blocks, tilted triangles.
void furnish(OverheadSource& s, DVec3 shift) {
  const auto add = [&](u32 mesh, WorldPos at, Vec3 scale, f32 yaw) {
    s.instances.push_back(placed(mesh, at + shift, scale, yaw));
  };
  add(0, WorldPos{3.0, 3.1, 2.0}, Vec3{6.0f, 0.2f, 3.0f}, 0.3f);
  add(0, WorldPos{-7.9, 5.0, 0.1}, Vec3{0.3f, 0.3f, 0.3f}, 0.0f);
  add(0, WorldPos{0.0, 9.0, 24.0}, Vec3{600.0f, 1.0f, 2.0f}, 0.05f);
  add(1, WorldPos{-20.0, 1.0, -13.0}, Vec3{2.0f, 2.0f, 2.0f}, 1.1f);
  add(1, WorldPos{40.0, -3.0, 30.0}, Vec3{4.0f, 1.0f, 4.0f}, 2.0f);
}

// The highest geometry over a point, by every triangle of every instance in f64.
bool line_up(const OverheadSource& s, f64 x, f64 z, f64& top) {
  bool any = false;
  for (const gfx::InstanceDesc& i : s.instances) {
    const OverheadSource::Mesh& m = s.meshes[i.mesh];
    for (u32 t = m.first_index; t < m.first_index + m.index_count; t += 3) {
      DVec3 v[3];
      for (u32 k = 0; k < 3; ++k) {
        const Vec3 p = s.vertices[s.indices[t + k]];
        const auto row = [&](u32 r, i32 cell) {
          const Vec4& w = i.rows[r];
          return static_cast<f64>(w.x) * static_cast<f64>(p.x) +
                 static_cast<f64>(w.y) * static_cast<f64>(p.y) +
                 static_cast<f64>(w.z) * static_cast<f64>(p.z) + static_cast<f64>(w.w) +
                 static_cast<f64>(cell) * 64.0;
        };
        v[k] = DVec3{row(0, i.cell.x), row(1, i.cell.y), row(2, i.cell.z)};
      }
      const f64 area =
          (v[1].x - v[0].x) * (v[2].z - v[0].z) - (v[1].z - v[0].z) * (v[2].x - v[0].x);
      if (std::fabs(area) < 1.0e-9) continue;
      const f64 a = ((v[1].x - x) * (v[2].z - z) - (v[1].z - z) * (v[2].x - x)) / area;
      const f64 b = ((v[2].x - x) * (v[0].z - z) - (v[2].z - z) * (v[0].x - x)) / area;
      const f64 c = 1.0 - a - b;
      if (a < 0.0 || b < 0.0 || c < 0.0) continue;
      const f64 y = a * v[0].y + b * v[1].y + c * v[2].y;
      top = any ? std::fmax(top, y) : y;
      any = true;
    }
  }
  return any;
}

bool same_window(const OverheadMap& a, const OverheadMap& b, WorldPos eye) {
  const gfx::OverheadParams p = a.params(eye, 1);
  const gfx::OverheadParams q = b.params(eye, 1);
  if (std::memcmp(&p, &q, sizeof(p)) != 0) return false;
  for (i32 z = 0; z < static_cast<i32>(gfx::k_overhead_window_cells); ++z) {
    for (i32 x = 0; x < static_cast<i32>(gfx::k_overhead_window_cells); ++x) {
      const u32 tx = static_cast<u32>(p.eye_cell[0] + p.first[0] + x) & (gfx::k_overhead_cells - 1);
      const u32 tz = static_cast<u32>(p.eye_cell[1] + p.first[1] + z) & (gfx::k_overhead_cells - 1);
      const u32 at = tz * gfx::k_overhead_cells + tx;
      if (a.words()[at] != b.words()[at]) return false;
    }
  }
  return true;
}

}  // namespace

TEST_CASE("overhead map: every sub-cell agrees with a line up through every triangle") {
  OverheadSource source = shapes();
  furnish(source, DVec3{});
  const OverheadSource kept = source;
  OverheadMap map;
  map.create(std::move(source));
  const WorldPos eye{1.3, 1.7, -2.2};
  REQUIRE(map.update(eye));
  const gfx::OverheadParams p = map.params(eye, 1);
  u32 covered = 0;
  u32 wrong = 0;
  f64 worst = 0.0;
  // A cell keeps its highest height, so a cell's four by four are read together.
  const f64 half = 40.0;
  for (f64 z = -half; z < half; z += 0.5) {
    for (f64 x = -half; x < half; x += 0.5) {
      f64 cell_top = -1.0e30;
      bool cell_any = false;
      bool expected[16] = {};
      for (u32 s = 0; s < 16; ++s) {
        f64 top = 0.0;
        expected[s] = line_up(kept, x + 0.0625 + 0.125 * static_cast<f64>(s & 3u),
                              z + 0.0625 + 0.125 * static_cast<f64>(s >> 2), top);
        if (expected[s]) {
          cell_top = cell_any ? std::fmax(cell_top, top) : top;
          cell_any = true;
        }
      }
      for (u32 s = 0; s < 16; ++s) {
        const WorldPos at{x + 0.0625 + 0.125 * static_cast<f64>(s & 3u), 0.0,
                          z + 0.0625 + 0.125 * static_cast<f64>(s >> 2)};
        const Vec3 rel = relative(at, eye);
        f32 top = 0.0f;
        const bool got = gfx::overhead_top(p, map.words().data(), Vec2{rel.x, rel.z}, top);
        wrong += got != expected[s] ? 1u : 0u;
        covered += got ? 1u : 0u;
        if (got && expected[s])
          worst = std::fmax(worst, std::fabs(static_cast<f64>(top) + eye.y - cell_top));
      }
    }
  }
  MESSAGE("covered " << covered << " sub-cells, " << wrong << " wrong, heights within " << worst);
  CHECK(covered > 1000);
  // A centre within a float's rounding of an edge may fall either side of it: two in ten thousand.
  CHECK(wrong * 5000 <= covered);
  CHECK(worst <= 0.5 / 32.0 + 0.002);  // half a step, and a float's rounding on a steep one
}

TEST_CASE("overhead map: the window is the same words however the eye came") {
  OverheadSource source = shapes();
  furnish(source, DVec3{});
  OverheadMap walked;
  OverheadMap jumped;
  walked.create(source);
  jumped.create(source);
  // One walks 90 m in steps under a block, through a height that moves the base, the other appears.
  WorldPos eye{-60.0, 1.7, -30.0};
  for (u32 i = 0; i < 60; ++i) {
    eye = WorldPos{-60.0 + 1.5 * static_cast<f64>(i), i < 40 ? 70.0 : 1.7,
                   -30.0 + 0.9 * static_cast<f64>(i)};
    walked.update(eye);
  }
  jumped.update(eye, 0);
  CHECK(same_window(walked, jumped, eye));
  // Standing still once the ring ahead is filled, nothing is filled and nothing is allocated.
  for (u32 i = 0; i < 20; ++i)
    walked.update(eye);
  const u64 allocations = mem::allocations_on_thread();
  CHECK_FALSE(walked.update(eye));
  CHECK(walked.stats().filled == 0);
  CHECK(mem::allocations_on_thread() == allocations);
}

TEST_CASE("overhead map: a scene and its eye moved by whole cells read the same words") {
  const DVec3 shift{64.0 * 6562.0, 64.0 * 3.0, -64.0 * 911.0};
  OverheadSource here = shapes();
  furnish(here, DVec3{});
  OverheadSource there = shapes();
  furnish(there, shift);
  OverheadMap a;
  OverheadMap b;
  a.create(std::move(here));
  b.create(std::move(there));
  // Placements and an eye a float and a double hold exactly, so the move is whole cells to the bit.
  const WorldPos eye{1.25, 1.75, -2.5};
  a.update(eye);
  b.update(eye + shift);
  const gfx::OverheadParams p = a.params(eye, 1);
  gfx::OverheadParams q = b.params(eye + shift, 1);
  // The map is two world cells a side, so this move, an even number of them in x and an odd one in
  // z, puts the words and the eye's cell half a map along in z and nowhere else.
  constexpr u32 k_wrap = gfx::k_overhead_cells - 1;
  constexpr u32 k_half = gfx::k_overhead_cells / 2;
  CHECK(q.eye_cell[0] == p.eye_cell[0]);
  CHECK(static_cast<u32>(q.eye_cell[1]) == ((static_cast<u32>(p.eye_cell[1]) + k_half) & k_wrap));
  q.eye_cell[1] = p.eye_cell[1];
  CHECK(std::memcmp(&p, &q, sizeof(p)) == 0);
  u32 differ = 0;
  for (u32 z = 0; z < gfx::k_overhead_cells; ++z) {
    for (u32 x = 0; x < gfx::k_overhead_cells; ++x) {
      const u32 moved = ((z + k_half) & k_wrap) * gfx::k_overhead_cells + x;
      differ += a.words()[z * gfx::k_overhead_cells + x] != b.words()[moved] ? 1u : 0u;
    }
  }
  // `furnish` places at decimals, whose locals round alike to within a float's step of the edge.
  CHECK(differ <= 4);
}

TEST_CASE("overhead map: a tail fills what it moved over and nothing else") {
  OverheadSource source = shapes();
  OverheadMap map;
  map.create(std::move(source));
  const WorldPos eye{0.0, 1.0, 0.0};
  map.update(eye, 1000);
  const auto over = [&](f64 x, f64 z) {
    const gfx::OverheadParams p = map.params(eye, 1);
    return gfx::overhead_covered(p, map.words().data(), relative(WorldPos{x, 0.0, z}, eye), 0.25f);
  };
  CHECK_FALSE(over(12.0, 12.0));
  gfx::InstanceDesc tail[2] = {placed(0, WorldPos{12.0, 3.0, 12.0}, Vec3{2.0f, 0.2f, 2.0f}),
                               placed(0, WorldPos{-20.0, 3.0, 4.0}, Vec3{2.0f, 0.2f, 2.0f})};
  map.set_tail(tail);
  CHECK(map.update(eye, 1000));
  CHECK(over(12.0, 12.0));
  CHECK(over(-20.0, 4.0));
  // The same tail in another order is the same map.
  std::swap(tail[0], tail[1]);
  map.set_tail(tail);
  CHECK_FALSE(map.update(eye, 1000));
  // One slab moved inside its own block: that block alone.
  tail[1] = placed(0, WorldPos{12.5, 3.0, 12.0}, Vec3{2.0f, 0.2f, 2.0f});
  map.set_tail(tail);
  CHECK(map.update(eye, 1000));
  CHECK(map.stats().filled == 1);
  map.set_tail({});
  CHECK(map.update(eye, 1000));
  CHECK_FALSE(over(12.5, 12.0));
}

TEST_CASE("overhead map: a scene's own ground and a skinned body are not overhead") {
  // The heightfield alone: its mesh is the terrain's or it is an ordinary mesh, and the block it
  // names says which.
  SceneData data;
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 17;
  desc.cache = false;
  std::string error;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  REQUIRE(data.instances.size() >= 1);
  OverheadSource plain;
  REQUIRE_MESSAGE(build_overhead_source(data, {}, plain, &error), error);
  CHECK(plain.instances.size() == data.instances.size());
  CHECK(plain.indices.size() > 0);
  CHECK(plain.bytes() <= OverheadSourceOptions{}.budget_bytes);
  CHECK(plain.meshes_missing == 0);
  // The same mesh declared the ground.
  data.terrain_mesh = data.instances[0].mesh;
  OverheadSource ground;
  REQUIRE_MESSAGE(build_overhead_source(data, {}, ground, &error), error);
  CHECK(ground.instances.size() == 0);
  data.terrain_mesh = ~0u;
  // An instance of a terrain level, and one with joints.
  data.instances[0].terrain = 1;
  OverheadSource level;
  REQUIRE_MESSAGE(build_overhead_source(data, {}, level, &error), error);
  CHECK(level.instances.size() == data.instances.size() - 1);
  data.instances[0].terrain = 0;
  data.instance_joints.clear();
  data.instance_joints.resize(data.instances.size());
  data.instance_joints[0] = 4;
  OverheadSource body;
  REQUIRE_MESSAGE(build_overhead_source(data, {}, body, &error), error);
  CHECK(body.instances.size() == data.instances.size() - 1);
  data.instance_joints.clear();
  // A budget it cannot meet is met as near as the coarsest cut comes, and says the cut.
  OverheadSourceOptions tight;
  tight.budget_bytes = 1;
  OverheadSource coarse;
  REQUIRE_MESSAGE(build_overhead_source(data, tight, coarse, &error), error);
  CHECK(coarse.error_m > tight.error_m);
  CHECK(coarse.indices.size() <= plain.indices.size());
  CHECK(coarse.indices.size() > 0);
}
