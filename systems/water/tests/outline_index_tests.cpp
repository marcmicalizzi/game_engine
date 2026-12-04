// A body's outline bounded beside a live domain (roadmap W246; docs/subsystems/water_live.md,
// "Beside baked water"): `body_drawn_at` with the outline's index answers as without it, place for
// place, and asks the outline far less. No device.
#include <core/math/world.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/water/water.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <schemas/scene.h>
#include <string>
#include <vector>

using namespace engine;

namespace {

// W249's plan: the seven bodies' meshes, hashed (ody mesh below), taken on MSVC at 51cec2fdd,
// before the plan was shared with the rim's reach.
constexpr u64 k_mesh_pin = 0x19d23854cee7235bull;

// The plain at 0 and two bowls in it, as W246's end-to-end scene's terrain lays them: under the sea
// round (170, 12), 4 m deep and 70 m across the rim's radius, and under the lake round (16, -60),
// 2 m deep and 18 m out.
f64 bowl_depth(f64 x, f64 z, f64 cx, f64 cz, f64 radius, f64 depth) {
  const f64 r2 = ((x - cx) * (x - cx) + (z - cz) * (z - cz)) / (radius * radius);
  return r2 < 1.0 ? -depth * (1.0 - r2) : 0.0;
}

f64 plain_with_bowls(const void*, i64 x_mm, i64 z_mm) noexcept {
  const f64 x = static_cast<f64>(x_mm) / 1000.0;
  const f64 z = static_cast<f64>(z_mm) / 1000.0;
  return std::min(bowl_depth(x, z, 170.0, 12.0, 70.0, 4.0),
                  bowl_depth(x, z, 16.0, -60.0, 18.0, 2.0));
}

// The outline W246's end-to-end case writes: `n` points about (cx, cz) at
// r(t) = r + a sin 7t + a/2 sin 23t, star-shaped about its centre.
scene::WaterBody jagged(const char* name, f64 level, bool open, f64 cx, f64 cz, f64 r, f64 a,
                        u32 n) {
  scene::WaterBody b;
  b.name = name;
  b.level_m = level;
  b.open = open;
  b.wind_m_s = 7.0f;
  b.wind_follow = false;
  for (u32 i = 0; i < n; ++i) {
    const f64 t = 6.283185307179586 * static_cast<f64>(i) / static_cast<f64>(n);
    const f64 radius = r + a * std::sin(7.0 * t) + 0.5 * a * std::sin(23.0 * t);
    b.shape.polygon.push_back(WorldPos{cx + radius * std::cos(t), 0.0, cz + radius * std::sin(t)});
  }
  return b;
}

// One body as the live domain's host holds it: read, its rim from its mesh over the ground, and
// its outline's index over the places the rule asks.
struct Held {
  water::Body body;
  f32 rim = 0.0f;
  water::OutlineIndex index;
};

void hold(const scene::WaterBody& block, const scene_gen::Ground& ground, f64 x0, f64 z0, f64 x1,
          f64 z1, Held& out) {
  std::string error;
  REQUIRE_MESSAGE(water::read_body(block, out.body, &error), error);
  water::Mesh mesh;
  REQUIRE_MESSAGE(water::build_mesh(out.body, ground, mesh, &error), error);
  out.rim = water::rim_reach(mesh);
  out.index = water::outline_index(out.body, out.rim, x0, z0, x1, z1);
}

// Places asked both ways, those answered drawn, those that differ, and the outline's questions
// each way made.
struct Tally {
  u64 asked = 0;
  u64 drawn = 0;
  u64 differ = 0;
  u64 tests_full = 0;
  u64 tests_bounded = 0;
};

void ask(const Held& h, const scene_gen::Ground& ground, f64 x, f64 z, Tally& t) {
  const bool full = water::body_drawn_at(h.body, h.rim, ground, nullptr, x, z, &t.tests_full);
  const bool bounded =
      water::body_drawn_at(h.body, h.rim, ground, &h.index, x, z, &t.tests_bounded);
  ++t.asked;
  if (full) ++t.drawn;
  if (full != bounded) ++t.differ;
}

// Every centre of a lattice of `step` metres over [x0, x1) x [z0, z1).
void ask_lattice(const Held& h, const scene_gen::Ground& ground, f64 x0, f64 z0, f64 x1, f64 z1,
                 f64 step, Tally& t) {
  const u32 nx = static_cast<u32>(std::round((x1 - x0) / step));
  const u32 nz = static_cast<u32>(std::round((z1 - z0) / step));
  for (u32 j = 0; j < nz; ++j)
    for (u32 i = 0; i < nx; ++i)
      ask(h, ground, x0 + (i + 0.5) * step, z0 + (j + 0.5) * step, t);
}

}  // namespace

TEST_CASE("outline index: the sea and the windy lake answer beside the domain as without it") {
  scene_gen::Ground ground;
  ground.surface_fn = &plain_with_bowls;
  // W246's domain: 128 x 100 cells of 0.25 m at the origin; the places the rule asks are its
  // centres and its open edges' two rows past it, so the index covers it grown by half a metre.
  const f64 ax0 = -0.5, az0 = -0.5, ax1 = 32.5, az1 = 25.5;
  Held sea;
  Held lake;
  hold(jagged("sea", -1.0, true, 170.0, 12.0, 45.0, 3.0, 1500), ground, ax0, az0, ax1, az1, sea);
  hold(jagged("lake", -0.5, false, 16.0, -60.0, 12.0, 1.5, 400), ground, ax0, az0, ax1, az1, lake);
  REQUIRE(sea.rim > 0.0f);  // a wind: both draw a rim, so a full question asks the outline twice
  REQUIRE(lake.rim > 0.0f);
  for (const Held* h : {&sea, &lake}) {
    // The places the rule asks: the domain's centres, and its edges' rows a half and one and a
    // half cells past them (the meets).
    Tally rule;
    ask_lattice(*h, ground, 0.0, 0.0, 32.0, 25.0, 0.25, rule);
    for (u32 i = 0; i < 128; ++i)
      for (const f64 z : {-0.125, -0.375, 25.125, 25.375})
        ask(*h, ground, (i + 0.5) * 0.25, z, rule);
    for (u32 j = 0; j < 100; ++j)
      for (const f64 x : {-0.125, -0.375, 32.125, 32.375})
        ask(*h, ground, x, (j + 0.5) * 0.25, rule);
    // A step outside the index all round, where the outline is asked as it was.
    Tally outside;
    for (u32 i = 0; i < 128; ++i)
      for (const f64 z : {az0 - 0.125, az1 + 0.125})
        ask(*h, ground, (i + 0.5) * 0.25, z, outside);
    for (u32 j = 0; j < 100; ++j)
      for (const f64 x : {ax0 - 0.125, ax1 + 0.125})
        ask(*h, ground, x, (j + 0.5) * 0.25, outside);
    // The index's corners, and a hair either side of them.
    Tally corners;
    for (const f64 x : {ax0, ax1})
      for (const f64 z : {az0, az1})
        for (const f64 e : {-1e-9, 0.0, 1e-9})
          ask(*h, ground, x + e, z - e, corners);
    CHECK(rule.differ == 0);
    CHECK(outside.differ == 0);
    CHECK(corners.differ == 0);
    // Nothing of either is drawn here: the domain loads beside both.
    CHECK(rule.drawn + outside.drawn + corners.drawn == 0);
    CHECK(rule.tests_full == 2 * rule.asked);
    // Both outlines lie tens of metres off: no place the rule asks comes within reach of either.
    // A step past the index's low edges asks as before; past its high edges the grid, a whole
    // number of its cells, still covers the place.
    CHECK(rule.tests_bounded == 0);
    CHECK(outside.tests_full == 2 * outside.asked);
    CHECK(outside.tests_bounded == outside.tests_full / 2);
    MESSAGE(h->body.name << ": " << rule.asked << " places the rule asks, the outline asked "
                         << rule.tests_full << " times without the index and " << rule.tests_bounded
                         << " with it");
  }
}
// The same ground, counting the reads made of it (`Ground::context` is the count).
f64 counted_plain(const void* context, i64 x_mm, i64 z_mm) noexcept {
  ++*static_cast<u64*>(const_cast<void*>(context));
  return plain_with_bowls(nullptr, x_mm, z_mm);
}

TEST_CASE("rim reach: from the body and its ground, the built mesh's to the bit, fewer reads") {
  // W249 (water_live.md, "Beside baked water"): the host takes a body's rim's reach from the rings'
  // plan without building the mesh. For a body of every kind the rule meets, the reach is the
  // built mesh's to the bit, and it reads the ground less: none for a body meshed with no rim, and
  // for a body whose rings pass the budget, only at the spacing that keeps under it.
  u64 reads = 0;
  scene_gen::Ground ground;
  ground.surface_fn = &counted_plain;
  ground.context = &reads;
  std::vector<scene::WaterBody> blocks;
  blocks.push_back(jagged("sea", -1.0, true, 170.0, 12.0, 45.0, 3.0, 1500));
  blocks.push_back(jagged("lake", -0.5, false, 16.0, -60.0, 12.0, 1.5, 400));
  {  // a circle with a wind, its outline on the lake's bowl's bank (the ground within the rim's
     // height of its level there, so the rim is laid)
    scene::WaterBody b;
    b.name = "round";
    b.level_m = -0.5;
    b.wind_m_s = 7.0f;
    b.wind_follow = false;
    scene::WaterCircle c;
    c.center = WorldPos{16.0, 0.0, -60.0};
    c.radius_m = 15.5f;
    b.shape.circle = c;
    blocks.push_back(b);
  }
  {  // an open circle with a tide and no wind, its outline on the sea's bowl's bank
    scene::WaterBody b;
    b.name = "tidal";
    b.level_m = -1.0;
    b.open = true;
    b.wind_m_s = 0.0f;
    b.tide_m = 0.8f;
    scene::WaterCircle c;
    c.center = WorldPos{170.0, 0.0, 12.0};
    c.radius_m = 55.0f;
    b.shape.circle = c;
    blocks.push_back(b);
  }
  {  // the forest's kind of sea: an open rectangle 900 x 3,600 m with a wind, whose rings pass the
     // budget at its own spacing many times over
    scene::WaterBody b;
    b.name = "wide";
    b.level_m = -1.0;
    b.open = true;
    b.wind_m_s = 7.0f;
    b.wind_follow = false;
    b.shape.polygon = {WorldPos{120.0, 0.0, -1800.0}, WorldPos{1020.0, 0.0, -1800.0},
                       WorldPos{1020.0, 0.0, 1800.0}, WorldPos{120.0, 0.0, 1800.0}};
    blocks.push_back(b);
  }
  {  // calm: no wind, no tide, no rim
    scene::WaterBody b = jagged("calm", -0.5, false, 16.0, -60.0, 12.0, 1.5, 400);
    b.wind_m_s = 0.0f;
    blocks.push_back(b);
  }
  {  // a C, not star-shaped from its centroid, with a wind: meshed by the polygon mesher, no rim
    scene::WaterBody b;
    b.name = "c";
    b.level_m = -0.5;
    b.wind_m_s = 7.0f;
    b.wind_follow = false;
    b.shape.polygon = {WorldPos{6, 0, -70},  WorldPos{26, 0, -70}, WorldPos{26, 0, -66},
                       WorldPos{10, 0, -66}, WorldPos{10, 0, -54}, WorldPos{26, 0, -54},
                       WorldPos{26, 0, -50}, WorldPos{6, 0, -50}};
    blocks.push_back(b);
  }
  u32 with_rim = 0;
  for (const scene::WaterBody& block : blocks) {
    CAPTURE(block.name);
    water::Body body;
    std::string error;
    REQUIRE_MESSAGE(water::read_body(block, body, &error), error);
    reads = 0;
    water::Mesh mesh;
    REQUIRE_MESSAGE(water::build_mesh(body, ground, mesh, &error), error);
    const u64 mesh_reads = reads;
    reads = 0;
    const f32 reach = water::rim_reach(body, ground);
    const u64 reach_reads = reads;
    const f32 built = water::rim_reach(mesh);
    CHECK(std::bit_cast<u32>(reach) == std::bit_cast<u32>(built));
    if (built > 0.0f) ++with_rim;
    // Fewer reads than the mesh's; none where the mesh has no rim to plan.
    CHECK(reach_reads < mesh_reads);
    if (mesh.rim == 0 && (body.fill || !(body.circle() || body.star))) CHECK(reach_reads == 0);
    // A ring body's mesh reads the ground for its plan and once a vertex; the reach reads for the
    // plan alone, the same reads, and none for a vertex.
    if (body.circle() || body.star) CHECK(reach_reads == mesh_reads - mesh.positions.size());
    // The plan reads a rim only at spacings whose rings alone keep under the budget: for the wide
    // sea, whose samples shrink as the spacing grows, that is the kept spacing and one or two
    // before it, each with at most 1.25 times the samples of the next, a sample read at most 26
    // times. Reading the rim at every spacing the budget refused read it 151 times as often
    // (1,439,932 reads against 9,520, with the skip taken out).
    if (block.name == "wide") CHECK(reach_reads <= u64{mesh.edge} * 4 * 26);
    MESSAGE(block.name << ": reach " << reach << " m, " << mesh.edge << " samples a ring, "
                       << mesh.rings << " rings (" << mesh.rim << " rim), the ground read "
                       << mesh_reads << " times for the mesh and " << reach_reads
                       << " for the reach");
  }
  CHECK(with_rim == 5);  // the sea, the lake, the round, the tidal and the wide
}

// W273's ground: the plain and its two bowls, and a third under the domain's west half, 3 m deep,
// so the sea past its outline is drawn over part of the domain; counting its reads.
f64 mix_ground(const void* context, i64 x_mm, i64 z_mm) noexcept {
  ++*static_cast<u64*>(const_cast<void*>(context));
  const f64 x = static_cast<f64>(x_mm) / 1000.0;
  const f64 z = static_cast<f64>(z_mm) / 1000.0;
  return std::min(plain_with_bowls(nullptr, x_mm, z_mm), bowl_depth(x, z, 6.0, 12.0, 9.0, 3.0));
}

TEST_CASE(
    "body footprint: the cells found baked are the cell-by-cell answer's, the rim planned "
    "only where a place needs it") {
  // W273 (water_live.md, "Beside baked water"): the host prepares a body's question once over the
  // places the rule asks (`water::body_footprint`) and plans the rim's reach only when a place
  // within the most it can reach is asked. On the forest's mix at a small size (W246's domain, 128
  // x 100 cells of 0.25 m and its meets' rows), the set of places found drawn is, body by body, the
  // set the full question finds (the rim from the built mesh, no index), and a body whose outline
  // cannot come near reads no ground for its rim at all.
  u64 reads = 0;
  scene_gen::Ground ground;
  ground.surface_fn = &mix_ground;
  ground.context = &reads;
  std::vector<scene::WaterBody> blocks;
  {  // the forest's kind of sea, 88 m east of the domain: drawn over the bowl, never by its outline
    scene::WaterBody b;
    b.name = "wide";
    b.level_m = -1.0;
    b.open = true;
    b.wind_m_s = 7.0f;
    b.wind_follow = false;
    b.shape.polygon = {WorldPos{120.0, 0.0, -1800.0}, WorldPos{1020.0, 0.0, -1800.0},
                       WorldPos{1020.0, 0.0, 1800.0}, WorldPos{120.0, 0.0, 1800.0}};
    blocks.push_back(b);
  }
  {  // a pond with a wind 7 m east of the domain on the plain, its level the plain's: its rim
     // runs all its rings out (14 m) over the domain's east side
    scene::WaterBody b;
    b.name = "pond";
    b.level_m = 0.0;
    b.wind_m_s = 7.0f;
    b.wind_follow = false;
    scene::WaterCircle c;
    c.center = WorldPos{45.0, 0.0, 12.0};
    c.radius_m = 6.0f;
    b.shape.circle = c;
    blocks.push_back(b);
  }
  blocks.push_back(jagged("lake", -0.5, false, 16.0, -60.0, 12.0, 1.5, 400));
  {  // an open circle with a tide and no wind: no bound, its rim planned at once
    scene::WaterBody b;
    b.name = "tidal";
    b.level_m = -1.0;
    b.open = true;
    b.wind_m_s = 0.0f;
    b.tide_m = 0.8f;
    scene::WaterCircle c;
    c.center = WorldPos{170.0, 0.0, 12.0};
    c.radius_m = 55.0f;
    b.shape.circle = c;
    blocks.push_back(b);
  }
  {  // calm: no wind, no tide, no rim
    scene::WaterBody b = jagged("calm", -0.5, false, 16.0, -60.0, 12.0, 1.5, 400);
    b.wind_m_s = 0.0f;
    blocks.push_back(b);
  }
  const f64 ax0 = -0.5, az0 = -0.5, ax1 = 32.5, az1 = 25.5;
  std::vector<std::pair<f64, f64>> places;
  for (u32 j = 0; j < 100; ++j)
    for (u32 i = 0; i < 128; ++i)
      places.emplace_back((i + 0.5) * 0.25, (j + 0.5) * 0.25);
  for (u32 i = 0; i < 128; ++i)
    for (const f64 z : {-0.125, -0.375, 25.125, 25.375})
      places.emplace_back((i + 0.5) * 0.25, z);
  for (u32 j = 0; j < 100; ++j)
    for (const f64 x : {-0.125, -0.375, 32.125, 32.375})
      places.emplace_back(x, (j + 0.5) * 0.25);
  for (u32 i = 0; i < 128; ++i)  // a step outside the index, asked as before
    places.emplace_back((i + 0.5) * 0.25, az1 + 0.125);
  for (const scene::WaterBody& block : blocks) {
    CAPTURE(block.name);
    water::Body body;
    std::string error;
    REQUIRE_MESSAGE(water::read_body(block, body, &error), error);
    water::Mesh mesh;
    REQUIRE_MESSAGE(water::build_mesh(body, ground, mesh, &error), error);
    const f32 rim = water::rim_reach(mesh);
    reads = 0;
    water::BodyFootprint footprint;
    water::body_footprint(body, ground, ax0, az0, ax1, az1, footprint);
    const u64 prepared = reads;
    u64 drawn = 0;
    u64 differ = 0;
    for (const auto& [x, z] : places) {
      const bool full = water::body_drawn_at(body, rim, ground, nullptr, x, z);
      const bool held = water::body_footprint_drawn_at(body, footprint, ground, x, z);
      if (full) ++drawn;
      if (full != held) ++differ;
    }
    CHECK(differ == 0);
    if (footprint.rim_known) CHECK(std::bit_cast<u32>(footprint.rim_m) == std::bit_cast<u32>(rim));
    CHECK(rim <= water::k_rim_reach_most_m);
    MESSAGE(block.name << ": " << drawn << " of " << places.size() << " places drawn, rim " << rim
                       << " m, planned " << footprint.rim_plans << ", the ground read " << prepared
                       << " times to prepare");
    if (block.name == "wide") {
      CHECK(drawn > 0);  // over the bowl, the sea past its outline
      CHECK(footprint.rim_plans == 0);
      CHECK(prepared == 0);
    } else if (block.name == "pond") {
      CHECK(drawn > 0);  // its rim over the domain's east half
      CHECK(footprint.rim_plans == 1);
    } else if (block.name == "lake") {  // its rows within 61 m of its outline: planned, not drawn
      CHECK(drawn == 0);
      CHECK(footprint.rim_plans == 1);
      CHECK(prepared == 0);
    } else if (block.name == "calm") {
      CHECK(drawn == 0);
      CHECK(footprint.rim_plans == 0);
      CHECK(prepared == 0);
    } else {
      CHECK(footprint.rim_plans == 1);  // the tidal: a tide alone has no bound
    }
  }
}

TEST_CASE("outline index: over the outline, its rim and the sea past it, place for place") {
  // The same bodies, each indexed over a rectangle round its own shore and asked on a lattice
  // across it: inside the outline, on it, in the rim and past it, the sea where the bowl is below
  // its level and the plain where it is not.
  scene_gen::Ground ground;
  ground.surface_fn = &plain_with_bowls;
  struct Area {
    const char* name;
    f64 x0, z0, x1, z1, step;
  };
  const Area areas[2] = {{"sea", 60.0, -80.0, 250.0, 100.0, 0.5},
                         {"lake", -15.0, -90.0, 47.0, -30.0, 0.25}};
  Held sea;
  Held lake;
  hold(jagged("sea", -1.0, true, 170.0, 12.0, 45.0, 3.0, 1500), ground, areas[0].x0, areas[0].z0,
       areas[0].x1, areas[0].z1, sea);
  hold(jagged("lake", -0.5, false, 16.0, -60.0, 12.0, 1.5, 400), ground, areas[1].x0, areas[1].z0,
       areas[1].x1, areas[1].z1, lake);
  const Held* held[2] = {&sea, &lake};
  for (u32 k = 0; k < 2; ++k) {
    Tally t;
    const Area& a = areas[k];
    ask_lattice(*held[k], ground, a.x0, a.z0, a.x1, a.z1, a.step, t);
    // A step outside the index all round.
    for (f64 s = a.x0; s <= a.x1; s += 1.0) {
      ask(*held[k], ground, s, a.z0 - a.step, t);
      ask(*held[k], ground, s, a.z1 + a.step, t);
    }
    for (f64 s = a.z0; s <= a.z1; s += 1.0) {
      ask(*held[k], ground, a.x0 - a.step, s, t);
      ask(*held[k], ground, a.x1 + a.step, s, t);
    }
    CHECK(t.differ == 0);
    CHECK(t.drawn > 0);
    CHECK(t.drawn < t.asked);
    CHECK(t.tests_bounded < t.tests_full);
    MESSAGE(std::string(a.name) << ": " << t.asked << " places, " << t.drawn
                                << " drawn, the outline asked " << t.tests_full
                                << " times without the index and " << t.tests_bounded
                                << " with it");
  }
}
