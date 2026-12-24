// G192: a deposits layer that tiles itself (docs/subsystems/rocks.md, "A layer that tiles itself";
// docs/experiments/rockfall-deposits.md, G192).
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/rocks/deposits.h>
#include <foundation/tunables/tunables.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

using namespace engine;
using namespace engine::rocks;
namespace {
// A stack 12 m high with 63-degree sides standing on the corner of four 32 m cells (64, 32), on a
// floor that drains along z = 20 m toward -x: piles, blocks and a channel's sediment all cross the
// cells' edges. Its faces and feet are at x 54 to 75 m and its piles and blocks within some 25 m of
// them, so only the cells at x 32 to 64 and 64 to 96 hold any, and with 48 m of apron those two see
// x 0 to 111 and 16 to 143 over the region's whole depth: all that any pile or block depends on.
// The other cells hold the floor and its channel.
f64 stack(const void*, i64 x_mm, i64 z_mm) noexcept {
  const f64 x = static_cast<f64>(x_mm) / 1000.0, z = static_cast<f64>(z_mm) / 1000.0;
  const f64 d = std::max(std::abs(x - 64.0), std::abs(z - 32.0));
  return .03 * x + .05 * std::abs(z - 20.0) + std::clamp(2.0 * (10.0 - d), 0.0, 12.0);
}
// A mountainside: a face at 55 degrees 60 m across from its foot at x = 64 m, on a cell's edge, to
// a plateau at x = 124 m. Its foot is fed by the whole of it.
f64 mountainside(const void*, i64 x_mm, i64) noexcept {
  const f64 x = static_cast<f64>(x_mm) / 1000.0;
  return .04 * x + 1.428 * std::clamp(x - 64.0, 0.0, 60.0);
}
scene_gen::Ground ground_of(scene_gen::HeightFn fn) {
  scene_gen::Ground g;
  g.surface_fn = fn;
  return g;
}
DepositLayer stack_layer() {
  DepositLayer p;
  p.seed = 192;
  p.region_min = {0, 0};
  p.region_max = {160, 64};
  p.spacing_m = 1;
  p.patch.fragments = 8;
  p.patch.fragment_m = .2f;
  p.patch.triangle_budget = 20000;
  p.blocks_per_100m2 = 40;
  p.far_rings = 3;
  p.near_rings = 1;
  p.runout_m = 20;  // past where any of its piles meets the floor, and under half the apron
  p.cell_m = 32;
  p.apron_m = 48;
  return p;
}
DepositLayer mountain_layer() {
  DepositLayer p = stack_layer();
  p.supply_m = .1f;
  p.runout_m = 15;  // the pile at its foot is some 5 m high and reaches about 8
  p.sediment_depth_m = 0;
  p.blocks_per_100m2 = 0;
  p.apron_m = 64;
  return p;
}
struct Tiled {
  DepositCells cells;
  Vector<DepositPlan> plans;  // `cells.columns` a row
  u32 open_feet = 0;
};
Tiled tiled_of(const DepositLayer& p, const scene_gen::Ground& g) {
  Tiled out;
  std::string error;
  REQUIRE_MESSAGE(deposit_cells(p, out.cells, error), error);
  for (u32 row = 0; row < out.cells.rows; ++row)
    for (u32 column = 0; column < out.cells.columns; ++column) {
      DepositPlan plan;
      DepositCellReport report;
      REQUIRE_MESSAGE(plan_deposits_cell(p, g, out.cells, column, row, plan, report, error), error);
      CHECK(report.window_samples <= p.max_samples);
      out.open_feet += report.open_feet;
      out.plans.push_back(std::move(plan));
    }
  return out;
}
// What a cell's plan says of its own samples against the whole region's: how many differ in a bit
// of what a patch reads, and the most a bed's thickness does.
struct Differs {
  u32 samples = 0;
  u32 differ = 0;
  f64 thickness_m = 0;
};
Differs against(const Tiled& tiled, const DepositPlan& whole) {
  Differs out;
  for (const DepositPlan& cell : tiled.plans) {
    REQUIRE(cell.ground.size() == cell.width * cell.depth);
    const u32 ix = static_cast<u32>((cell.x_mm - whole.x_mm) / whole.spacing_mm);
    const u32 iz = static_cast<u32>((cell.z_mm - whole.z_mm) / whole.spacing_mm);
    for (u32 z = 0; z < cell.depth; ++z)
      for (u32 x = 0; x < cell.width; ++x) {
        const u32 i = z * cell.width + x, j = (iz + z) * whole.width + ix + x;
        ++out.samples;
        const bool same = cell.ground[i] == whole.ground[j] &&
                          cell.thickness[i] == whole.thickness[j] &&
                          cell.coarse[i] == whole.coarse[j] && cell.sink[i] == whole.sink[j] &&
                          cell.slope[2 * i] == whole.slope[2 * j] &&
                          cell.slope[2 * i + 1] == whole.slope[2 * j + 1];
        out.differ += same ? 0u : 1u;
        out.thickness_m = std::max(
            out.thickness_m, std::abs(static_cast<f64>(cell.thickness[i]) -
                                      static_cast<f64>(whole.thickness[j])));
      }
  }
  return out;
}
// What a tile hands, in order: each placement's name and place, and its mesh's recipe.
std::string text_of(const scene_gen::Placements& out) {
  std::string text = std::to_string(static_cast<u32>(out.kind)) + "\n";
  for (const auto& at : out.instances) {
    text += std::to_string(at.id) + " " + std::to_string(at.position.x) + " " +
            std::to_string(at.position.y) + " " + std::to_string(at.position.z) + " ";
    text += at.mesh < out.meshes.size() ? out.meshes[at.mesh].recipe : std::string("no mesh");
    text += "\n";
  }
  return text;
}
// An entry of the generator over a ground, closed with the scope.
struct Opened {
  scene_gen::Context c;
  const scene_gen::PlacementGeneratorDesc* desc = nullptr;
  void* state = nullptr;
  Opened(const std::string& dir, const scene_gen::Ground& g, const DepositLayer& p) {
    c.dir = dir;
    c.ddc = dir;
    c.ground = g;
    c.tile_size = 16;
    desc = scene_gen::GeneratorRegistry::global().find_placement("deposits");
    REQUIRE(desc != nullptr);
    std::string error;
    REQUIRE_MESSAGE(desc->open(schema::to_json(p), c, &state, &error), error);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  ~Opened() {
    if (state != nullptr) desc->close(state);
  }
  // Empty when the tile was refused, which no text of a tile is; never a doctest macro, so a
  // thread may call it.
  std::string tile(i32 x, i32 z, u8 ring) const {
    scene_gen::Context here = c;
    here.ring = ring;
    scene_gen::Placements out;
    std::string error;
    if (!desc->tile(state, {x, z}, here, out, &error)) return {};
    return text_of(out);
  }
};
// The stack's region in 16 m tiles.
constexpr i32 k_tiles_x = 10;
constexpr i32 k_tiles_z = 4;
}  // namespace

TEST_CASE("deposits tiled: the cells together are the region's plan, every sample once") {
  const DepositLayer p = stack_layer();
  const scene_gen::Ground g = ground_of(&stack);
  DepositPlan whole;
  std::string error;
  REQUIRE_MESSAGE(plan_deposits(p, g, whole, error), error);
  const Tiled tiled = tiled_of(p, g);
  CHECK(tiled.cells.columns == 5);
  CHECK(tiled.cells.rows == 2);
  // What the equality rests on, checked before it: a cell that has a pile sees every pile of the
  // region whole. One that did not could differ rightly (rocks.md, "A layer that tiles itself").
  for (u32 row = 0; row < tiled.cells.rows; ++row)
    for (u32 column = 0; column < tiled.cells.columns; ++column) {
      if (tiled.plans[row * tiled.cells.columns + column].piles.empty()) continue;
      const DepositWindow seen = tiled.cells.window(column, row);
      const DepositWindow& all = tiled.cells.region;
      for (const auto& pile : whole.piles) {
        const i64 reach = static_cast<i64>(pile.reach_m * 1000.0) + 1;
        REQUIRE(std::max(all.x0, pile.x_mm - reach) >= seen.x0);
        REQUIRE(std::min(all.x1, pile.x_mm + reach) <= seen.x1);
        REQUIRE(std::max(all.z0, pile.z_mm - reach) >= seen.z0);
        REQUIRE(std::min(all.z1, pile.z_mm + reach) <= seen.z1);
      }
    }
  const Differs d = against(tiled, whole);
  CHECK(d.samples == whole.ground.size());
  CHECK(d.differ == 0);
  CHECK(tiled.open_feet == 0);
  // The case holds something in every kind it compares, on both sides of the cells' edges.
  u32 talus = 0, sediment = 0;
  for (u32 i = 0; i < whole.thickness.size(); ++i) {
    if (whole.thickness[i] <= 0.0f) continue;
    if (whole.coarse[i] > 0.0f)
      ++talus;
    else
      ++sediment;
  }
  usize piles = 0, blocks = 0;
  u32 with_piles = 0, with_blocks = 0;
  for (const auto& plan : tiled.plans) {
    piles += plan.piles.size();
    blocks += plan.blocks.size();
    with_piles += plan.piles.empty() ? 0u : 1u;
    with_blocks += plan.blocks.empty() ? 0u : 1u;
  }
  MESSAGE(talus, " talus samples, ", sediment, " of sediment, ", whole.piles.size(), " piles, ",
          whole.blocks.size(), " blocks");
  CHECK(talus > 0);
  CHECK(sediment > 0);
  CHECK(with_piles >= 4);
  CHECK(with_blocks >= 4);
  CHECK(piles == whole.piles.size());
  CHECK(blocks == whole.blocks.size());
  // Each cell's blocks are the whole plan's, in its order and to the bit: their heights are read at
  // a place counted from the region's corner, whichever window reads them.
  for (u32 row = 0; row < tiled.cells.rows; ++row)
    for (u32 column = 0; column < tiled.cells.columns; ++column) {
      const DepositPlan& plan = tiled.plans[row * tiled.cells.columns + column];
      u32 k = 0, differ = 0;
      for (const auto& b : whole.blocks) {
        if (tiled.cells.column_of(b.x_mm) != column || tiled.cells.row_of(b.z_mm) != row) continue;
        REQUIRE(k < plan.blocks.size());
        const DepositPlanBlock& own = plan.blocks[k++];
        const bool same = own.x_mm == b.x_mm && own.z_mm == b.z_mm && own.seed == b.seed &&
                          own.y_m == b.y_m && own.slope[0] == b.slope[0] &&
                          own.slope[1] == b.slope[1] && own.half[0] == b.half[0] &&
                          own.half[1] == b.half[1] && own.half[2] == b.half[2] &&
                          own.yaw == b.yaw && own.buried == b.buried && own.type == b.type;
        differ += same ? 0u : 1u;
      }
      CHECK(k == plan.blocks.size());
      CHECK(differ == 0);
      // A pile's foot is a sample of the cell that has it.
      for (const auto& pile : plan.piles)
        CHECK(pile.foot < plan.ground.size());
    }
}

TEST_CASE("deposits tiled: an apron shorter than the face is seen, one as long is the region's") {
  // The case above would pass a tiling whose cells hardly needed their aprons. Here a cell's edge
  // runs along the foot, so the cell the talus lies in holds none of the face: with an apron the
  // face fits in, it lays what the region's plan lays; with one it does not, the pile is smaller,
  // and the report says a face was cut.
  DepositLayer p = mountain_layer();
  const scene_gen::Ground g = ground_of(&mountainside);
  DepositPlan whole;
  std::string error;
  REQUIRE_MESSAGE(plan_deposits(p, g, whole, error), error);
  REQUIRE_FALSE(whole.piles.empty());
  const Tiled held = tiled_of(p, g);
  const Differs same = against(held, whole);
  CHECK(same.differ == 0);
  CHECK(held.open_feet == 0);
  p.apron_m = 32;  // the cell the talus lies in sees 31 m of the face's 60
  const Tiled cut = tiled_of(p, g);
  const Differs short_apron = against(cut, whole);
  MESSAGE("an apron of 32 m under a face of 60: ", short_apron.differ, " of ", short_apron.samples,
          " samples differ, by up to ", short_apron.thickness_m, " m, and ", cut.open_feet,
          " feet are reported fed over a window's edge");
  CHECK(short_apron.differ > 0);
  CHECK(short_apron.thickness_m > .5);
  CHECK(cut.open_feet > 0);
}

TEST_CASE("deposits tiled: two patches either side of a cell's edge share its samples") {
  // By construction and not by the apron: with the short apron too, where the two cells' plans
  // disagree along the edge, the shared border is read from the one cell that owns it. Both
  // patches' tops there are the same heights in the world, so no crack opens however the apron was
  // chosen.
  test::TempDir scratch;
  const std::string dir = scratch.path();
  DepositLayer p = mountain_layer();
  p.apron_m = 32;
  const Opened tiled(dir, ground_of(&mountainside), p);
  // Every patch by the world millimetre of its corner.
  struct Patch {
    DepositPatch patch;
    f64 y = 0;
  };
  std::vector<Patch> patches;
  for (i32 z = 0; z < k_tiles_z; ++z)
    for (i32 x = 0; x < k_tiles_x; ++x) {
      scene_gen::Context here = tiled.c;
      here.ring = 0;
      scene_gen::Placements out;
      std::string error;
      REQUIRE_MESSAGE(tiled.desc->tile(tiled.state, {x, z}, here, out, &error), error);
      for (const auto& at : out.instances) {
        JsonValue json;
        REQUIRE(at.mesh < out.meshes.size());
        REQUIRE(parse_json(out.meshes[at.mesh].recipe, json).ok);
        Patch made;
        schema::ReadContext ctx;
        REQUIRE(schema::from_json(made.patch, json, ctx));
        made.y = at.position.y;
        patches.push_back(std::move(made));
      }
    }
  REQUIRE_FALSE(patches.empty());
  const i64 cell = 32000;
  u32 edges = 0, shared = 0, thick = 0;
  f64 worst = 0;
  for (const Patch& a : patches)
    for (const Patch& b : patches) {
      const i64 width = static_cast<i64>(a.patch.width - 1) * 1000;
      if (b.patch.origin_mm[0] != a.patch.origin_mm[0] + width ||
          b.patch.origin_mm[1] != a.patch.origin_mm[1] || b.patch.depth != a.patch.depth ||
          b.patch.origin_mm[0] % cell != 0)
        continue;
      ++edges;
      for (u32 z = 0; z < a.patch.depth; ++z) {
        const u32 i = z * a.patch.width + a.patch.width - 1, j = z * b.patch.width;
        ++shared;
        thick += a.patch.thickness[i] > 0.0f ? 1u : 0u;
        CHECK(a.patch.thickness[i] == b.patch.thickness[j]);
        CHECK(a.patch.sink[i] == b.patch.sink[j]);
        CHECK(a.patch.slope[2 * i] == b.patch.slope[2 * j]);
        worst = std::max(worst, std::abs((a.y + static_cast<f64>(a.patch.ground[i])) -
                                         (b.y + static_cast<f64>(b.patch.ground[j]))));
      }
    }
  MESSAGE(edges, " pairs of patches meet across a cell's edge, ", shared, " samples, ", thick,
          " under a bed; the ground's heights part by at most ", worst, " m");
  CHECK(edges > 0);
  CHECK(thick > 0);
  // Each patch's heights are f32 from its own corner.
  CHECK(worst < 1e-4);
}

TEST_CASE("deposits tiled: a tile hands what the region's plan does, in any order, on threads") {
  test::TempDir scratch;
  const std::string dir = scratch.path();
  const scene_gen::Ground g = ground_of(&stack);
  DepositLayer p = stack_layer();
  DepositLayer at_once = p;
  at_once.cell_m = 0;
  const Opened whole(dir, g, at_once);
  std::vector<std::string> expected;  // the patches (ring 0), the far tile (1), nothing (3)
  u32 patches = 0;
  for (u8 ring : {u8{0}, u8{1}, u8{3}})
    for (i32 z = 0; z < k_tiles_z; ++z)
      for (i32 x = 0; x < k_tiles_x; ++x) {
        expected.push_back(whole.tile(x, z, ring));
        REQUIRE_FALSE(expected.back().empty());
        if (ring == 0) patches += expected.back().size() > 2 ? 1u : 0u;
      }
  CHECK(patches >= 4);
  const u32 count = static_cast<u32>(k_tiles_x * k_tiles_z);
  // Four threads over one entry, each starting elsewhere, so cells are asked for while planned:
  // first, before any other entry's cells are in the process's plans to be found.
  const Opened threaded(dir, g, p);
  u32 wrong[4] = {};
  std::vector<std::thread> threads;
  for (u32 t = 0; t < 4; ++t)
    threads.emplace_back([&, t] {
      for (u32 n = 0; n < count; ++n) {
        const u32 k = (n + t * count / 4) % count;
        if (threaded.tile(static_cast<i32>(k) % k_tiles_x, static_cast<i32>(k) / k_tiles_x, 0) !=
            expected[k])
          ++wrong[t];
      }
    });
  for (std::thread& t : threads)
    t.join();
  CHECK(wrong[0] + wrong[1] + wrong[2] + wrong[3] == 0);
  // One thread, the last tile first, in every ring.
  const Opened tiled(dir, g, p);
  const u8 rings[] = {0, 1, 3};
  for (u32 k = 3 * count; k-- > 0;) {
    const i32 at = static_cast<i32>(k % count);
    CAPTURE(k);
    const bool same = tiled.tile(at % k_tiles_x, at / k_tiles_x, rings[k / count]) == expected[k];
    CHECK(same);
  }
  // A whole read hands the same patches, tile by tile.
  std::string error;
  scene_gen::Placements a, b;
  REQUIRE_MESSAGE(tiled.desc->expand(tiled.state, tiled.c, a, &error), error);
  REQUIRE_MESSAGE(whole.desc->expand(whole.state, whole.c, b, &error), error);
  CHECK(a.things == b.things);
  auto recipes = [](const scene_gen::Placements& out) {
    std::vector<std::string> all;
    for (const auto& at : out.instances)
      all.push_back(std::to_string(at.id) + " " + out.meshes[at.mesh].recipe);
    std::sort(all.begin(), all.end());
    return all;
  };
  const bool same_whole = recipes(a) == recipes(b);
  CHECK(same_whole);
}

TEST_CASE("deposits tiled: a layer keeps the cells asked for last and plans the others again") {
  test::TempDir scratch;
  const std::string dir = scratch.path();
  const scene_gen::Ground g = ground_of(&stack);
  tunables::Tunable* limit = tunables::find("rocks.deposits.resident_samples");
  REQUIRE(limit != nullptr);
  struct Reset {
    tunables::Tunable* t;
    ~Reset() { t->reset(); }
  } reset{limit};
  DepositLayer p = stack_layer();
  p.seed = 19205;  // no other case's cells are in the process's plans
  const u32 count = static_cast<u32>(k_tiles_x * k_tiles_z);
  auto walk = [&](const Opened& entry, std::vector<std::string>& out) {
    for (u32 k = 0; k < count; ++k)
      out.push_back(
          entry.tile(static_cast<i32>(k) % k_tiles_x, static_cast<i32>(k) / k_tiles_x, 0));
  };
  std::vector<std::string> kept, again, dropped;
  u64 before = deposit_plans_made();
  {
    const Opened entry(dir, g, p);
    CHECK(deposit_plans_made() == before);  // nothing is planned at the open
    walk(entry, kept);
    walk(entry, again);
    CHECK(deposit_plans_made() == before + 10);  // five cells by two, once each
  }
  const bool steady = kept == again;
  CHECK(steady);
  p.max_samples = 262143;  // another key, the same plan: nothing above is found again
  REQUIRE(limit->set_from_text("4096"));  // room for three cells of 1,024 samples and over
  before = deposit_plans_made();
  {
    const Opened entry(dir, g, p);
    walk(entry, dropped);
  }
  MESSAGE("ten cells, room for three or four: ", deposit_plans_made() - before,
          " plans over one walk");
  CHECK(deposit_plans_made() - before > 10);
  const bool same = kept == dropped;
  CHECK(same);

  // Which cells go: the ones asked for longest ago. Each tile here lies inside one cell, and the
  // room is four cells of the first row or three with one of the second, whose last row of samples
  // makes it 1,056.
  p.max_samples = 262142;  // another key again
  {
    const Opened entry(dir, g, p);
    // The plans an ask makes. A cell let go may be found in the process's plans until another is
    // made, so what was let go is asked for only after that.
    auto plans = [&](i32 x, i32 z) {
      const u64 made = deposit_plans_made();
      CHECK_FALSE(entry.tile(x, z, 0).empty());
      return deposit_plans_made() - made;
    };
    CHECK(plans(0, 0) + plans(2, 0) + plans(4, 0) + plans(6, 0) == 4);
    CHECK(plans(0, 0) == 0);  // held, and now the last asked for of the four
    CHECK(plans(2, 2) == 1);  // lets go the cells of tiles 2 and 4
    CHECK(plans(4, 2) == 1);  // and of tile 6
    CHECK(plans(0, 0) == 0);  // asked for again before those, so still held
    CHECK(plans(2, 0) == 1);  // let go, so planned again
  }
}

TEST_CASE("deposits tiled: a region past max_samples keeps its faces on their feet") {
  // The forest's gap 45: a region was one plan of at most `max_samples`, so a world was cut into
  // layers, and a seam through a face left the part above it in a layer with no foot to stand it
  // on.
  const scene_gen::Ground g = ground_of(&mountainside);
  DepositLayer p = mountain_layer();
  DepositPlan whole;
  std::string error;
  REQUIRE_MESSAGE(plan_deposits(p, g, whole, error), error);
  auto fed = [](const DepositPlan& plan) {
    f64 sum = 0;
    for (const auto& pile : plan.piles)
      sum += pile.face_m2;
    return sum;
  };
  // Two layers that meet at x = 96 m, half way up the face.
  DepositLayer below = p, above = p;
  below.region_max[0] = 96;
  above.region_min[0] = 96;
  DepositPlan foot, face;
  REQUIRE_MESSAGE(plan_deposits(below, g, foot, error), error);
  REQUIRE_MESSAGE(plan_deposits(above, g, face, error), error);
  CHECK(fed(foot) < .7 * fed(whole));
  CHECK(face.piles.empty());
  CHECK_FALSE(face.refused.empty());
  // One layer in cells, each window within a budget the region is over.
  p.max_samples = 161 * 65 - 1;
  DepositPlan refused;
  CHECK_FALSE(plan_deposits(p, g, refused, error));
  CHECK(error.find("max_samples") != std::string::npos);
  const Tiled tiled = tiled_of(p, g);
  f64 sum = 0;
  for (const auto& plan : tiled.plans)
    sum += fed(plan);
  MESSAGE("face fed to feet: ", fed(whole), " m2 planned at once, ", fed(foot),
          " with a seam through the face, ", sum, " in cells");
  CHECK(sum == doctest::Approx(fed(whole)));
}

TEST_CASE("deposits tiled: a layer that cannot be tiled is refused when it opens, by name") {
  test::TempDir scratch;
  const std::string dir = scratch.path();
  scene_gen::Context c;
  c.dir = dir;
  c.ddc = dir;
  c.ground = ground_of(&stack);
  c.tile_size = 16;
  const auto* desc = scene_gen::GeneratorRegistry::global().find_placement("deposits");
  REQUIRE(desc != nullptr);
  auto refusal = [&](const DepositLayer& p) {
    void* state = nullptr;
    std::string error;
    const bool ok = desc->open(schema::to_json(p), c, &state, &error);
    if (state != nullptr) desc->close(state);
    return ok ? std::string("opened") : error;
  };
  CHECK(refusal(stack_layer()) == "opened");
  DepositLayer p = stack_layer();
  p.cell_m = -32;
  CHECK(refusal(p).find("cell_m") != std::string::npos);
  p.cell_m = 32.5f;
  CHECK(refusal(p).find("whole spacings") != std::string::npos);
  p.cell_m = 40;  // whole spacings, not whole tiles
  CHECK(refusal(p).find("tile_size") != std::string::npos);
  p = stack_layer();
  p.apron_m = 40;  // twice the run-out, and not the spacing past it
  CHECK(refusal(p).find("runout_m") != std::string::npos);
  p.apron_m = 41;
  CHECK(refusal(p) == "opened");
  p = stack_layer();
  p.channel_area_m2 = 100;  // a flow could reach a cell from past its window and be missed
  CHECK(refusal(p).find("channel_area_m2") != std::string::npos);
  p = stack_layer();
  p.max_samples = 128 * 65 - 1;  // one under the widest window
  CHECK(refusal(p).find("max_samples") != std::string::npos);
  p.max_samples = 128 * 65;
  CHECK(refusal(p) == "opened");
  p = stack_layer();
  p.region_max[0] = 32.0 * 70000;
  p.region_max[1] = 32;
  CHECK(refusal(p).find("65,536 cells") != std::string::npos);
  p = stack_layer();
  p.patch.triangle_budget = 1000;  // a covered patch of eight stones needs 1,856
  CHECK(refusal(p).find("triangle_budget") != std::string::npos);
  // A tile outside the region may be asked and holds nothing; one inside is said to be occupied
  // before anything is planned.
  const Opened entry(dir, c.ground, stack_layer());
  CHECK(entry.desc->occupies(entry.state, {0, 0}));
  CHECK(entry.desc->occupies(entry.state, {9, 3}));
  CHECK_FALSE(entry.desc->occupies(entry.state, {10, 0}));
  CHECK_FALSE(entry.desc->occupies(entry.state, {-1, 0}));
  CHECK(entry.tile(10, 0, 0) == "0\n");
}
