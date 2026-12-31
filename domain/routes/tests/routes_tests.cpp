// The routes capability (docs/subsystems/routes.md): the grade cap and where it cannot hold, two
// routes merging, the plan's determinism and its file, the tread as the tile set writes it, the
// band footprints, the wear, and the refusals.
#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/routes/routes.h>
#include <domain/scene_gen/exclusion.h>
#include <domain/tileset/cuts.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_left_files.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

using namespace engine;
using namespace engine::routes;

namespace {

// Grounds of products, sums and one division, so the heights are the same bits on every toolchain.
// A plane climbing 40 % toward +z: steeper than the cap, so a route straight up it must traverse.
f64 steep_plane(const void*, i64 x, i64 z) noexcept {
  (void)x;
  return .4 * static_cast<f64>(z) / 1000.0;
}
// A side slope: 30 % falling toward -x, level along z.
f64 side_slope(const void*, i64 x, i64) noexcept { return .3 * static_cast<f64>(x) / 1000.0; }
// Gentle ground with a rounded hill: what the merge and the pins stand on.
f64 hill(const void*, i64 x, i64 z) noexcept {
  const f64 xx = static_cast<f64>(x) / 1000.0, zz = static_cast<f64>(z) / 1000.0;
  const f64 r2 = (xx - 30) * (xx - 30) + (zz - 20) * (zz - 20);
  return .03 * xx + 6.0 / (1.0 + r2 / 300.0);
}

scene_gen::Ground ground(scene_gen::HeightFn fn) {
  scene_gen::Ground g;
  g.surface_fn = fn;
  return g;
}

Route route(const char* name, f64 x0, f64 z0, f64 x1, f64 z1) {
  Route r;
  r.name = name;
  r.waypoints.push_back(WorldPos{x0, 0.0, z0});
  r.waypoints.push_back(WorldPos{x1, 0.0, z1});
  return r;
}

RouteLayer region(f64 x0, f64 z0, f64 x1, f64 z1) {
  RouteLayer p;
  p.name = "test";
  p.region_min = {x0, z0};
  p.region_max = {x1, z1};
  return p;
}

// Every stretch between stations of a line, its rise against the cap times its run.
f64 worst_excess(const RouteNetwork& n, f64 cap, u32* steep_stretches = nullptr) {
  f64 worst = -1e30;
  for (const RouteLine& l : n.lines)
    for (u32 k = 0; k + 1 < l.stations.size(); ++k) {
      const Station& a = l.stations[k];
      const Station& b = l.stations[k + 1];
      const f64 run =
          std::sqrt((b.at.x - a.at.x) * (b.at.x - a.at.x) + (b.at.z - a.at.z) * (b.at.z - a.at.z));
      const f64 e = std::fabs(b.at.y - a.at.y) - cap * run;
      if (a.flags & k_station_steep) {
        if (steep_stretches) ++*steep_stretches;
        continue;
      }
      worst = std::max(worst, e);
    }
  return worst;
}

}  // namespace

// **The grade cap** (routes.md, "The plan"): straight up a 40 % plane under a 25 % cap the route
// traverses and turns back, and no stretch of its tread climbs more than the cap; in a region too
// narrow to traverse, the leg is planned again with steep steps allowed, and they are counted.
TEST_CASE("routes: a route keeps under the grade cap, and says where it cannot") {
  RouteLayer p = region(-40, -4, 40, 44);
  p.routes.push_back(route("up", 0, 0, 0, 40));
  RouteNetwork n;
  std::string error;
  REQUIRE_MESSAGE(plan_routes(p, ground(steep_plane), nullptr, n, error), error);
  CHECK(n.legs == 1);
  CHECK(n.steep_legs == 0);
  CHECK(n.unreached == 0);
  CHECK(n.over_cap_m == 0.0);
  REQUIRE(!n.lines.empty());
  CHECK(worst_excess(n, .25) <= 1e-9);
  // 16 m of rise at 25 % is at least 64 m of path, against 40 m straight up.
  CHECK(n.length_m >= 64.0);
  CHECK(n.switchbacks >= 1);
  for (const RouteLine& l : n.lines)
    CHECK(l.steep_steps == 0);
  MESSAGE("up a 40 % plane under a 25 % cap: " << n.length_m << " m, " << n.switchbacks
                                               << " switchbacks, held at most "
                                               << n.lines[0].max_hold_m << " m");

  // Two spacings wide and a 10 % cap: no step up the plane is under it.
  RouteLayer narrow = region(-2, -4, 2, 44);
  narrow.grade_cap = .1f;
  narrow.routes.push_back(route("up", 0, 0, 0, 40));
  RouteNetwork m;
  REQUIRE_MESSAGE(plan_routes(narrow, ground(steep_plane), nullptr, m, error), error);
  CHECK(m.steep_legs == 1);
  CHECK(m.unreached == 0);
  CHECK(m.over_cap_m > 0.0);
  u32 steep_stretches = 0;
  worst_excess(m, .1, &steep_stretches);
  CHECK(steep_stretches > 0);
}

// **Two routes to one place merge** (routes.md, "The plan"): the second walks the first's steps
// for half their time, so the two share a trunk, the network has a junction, and it is shorter than
// the two planned alone.
TEST_CASE("routes: two routes to one place merge") {
  RouteLayer p = region(-50, -30, 50, 50);
  p.routes.push_back(route("a", -44, -20, 40, 40));
  p.routes.push_back(route("b", -44, 10, 40, 40));
  RouteNetwork both;
  std::string error;
  REQUIRE_MESSAGE(plan_routes(p, ground(hill), nullptr, both, error), error);
  f64 alone = 0;
  for (u32 k = 0; k < 2; ++k) {
    RouteLayer one = p;
    one.routes.clear();
    one.routes.push_back(p.routes[k]);
    RouteNetwork n;
    REQUIRE_MESSAGE(plan_routes(one, ground(hill), nullptr, n, error), error);
    alone += n.length_m;
  }
  CHECK(both.lines.size() == 3);  // two branches and the trunk they share
  CHECK(both.length_m < .85 * alone);
  MESSAGE("merged " << both.length_m << " m against " << alone << " m alone");
}

// **The same plan from any thread count and any host** (routes.md, "Determinism"): the file's bytes
// with no jobs and with six workers, through `ensure_plan` from contexts that differ in everything
// but the ground and the layer; and pinned, so the containers reproduce MSVC's bytes.
TEST_CASE("routes: the plan is the same bytes from any thread count and any host, and pinned") {
  RouteLayer p = region(-50, -30, 50, 50);
  p.routes.push_back(route("a", -44, -20, 40, 40));
  p.routes.push_back(route("b", -44, 10, 40, 40));
  p.routes.push_back(route("c", 40, -24, -10, 46));
  std::string error;
  RoutePlan serial, parallel;
  REQUIRE_MESSAGE(plan_routes(p, ground(hill), nullptr, serial.network, error), error);
  jobs::JobSystemConfig config;
  config.performance_workers = 6;
  config.efficiency_workers = 0;
  jobs::JobSystem js(config);
  REQUIRE_MESSAGE(plan_routes(p, ground(hill), &js, parallel.network, error), error);
  const std::string a = plan_bytes(serial), b = plan_bytes(parallel);
  CHECK(a == b);

  test::TempDir scratch;
  std::string dir;
  REQUIRE_MESSAGE(derived_dir(scratch.path(), dir, error), error);
  scene_gen::Context near_origin, elsewhere;
  near_origin.ground = elsewhere.ground = ground(hill);
  near_origin.tile_size = 32;
  elsewhere.tile_size = 64;
  elsewhere.ring = 2;
  elsewhere.where = "another host";
  RoutePlan one, two;
  REQUIRE_MESSAGE(ensure_plan(p, near_origin, dir, one, error), error);
  test::TempDir other;
  std::string dir2;
  REQUIRE_MESSAGE(derived_dir(other.path(), dir2, error), error);
  REQUIRE_MESSAGE(ensure_plan(p, elsewhere, dir2, two, error), error);
  CHECK(one.planned);
  CHECK(two.planned);
  CHECK(one.key == two.key);
  CHECK(plan_bytes(one) == plan_bytes(two));

  // The pins: the plan's bytes and the treads' edits as JSON, taken on MSVC (x86-64-v3).
  JsonWriteOptions compact;
  compact.pretty = false;
  const std::string edits = write_json(tread_edits_json(p, serial.network), compact);
  const u64 plan_hash = hash_bytes(a.data(), a.size());
  const u64 edit_hash = hash_bytes(edits.data(), edits.size());
  MESSAGE("plan " << plan_hash << " edits " << edit_hash << " key " << plan_key_text(one.key) << " "
                  << serial.network.length_m << " m");
  CHECK(plan_hash == 9261413012588863944ull);
  CHECK(edit_hash == 8388828807951059492ull);
}

// **One plan** (routes.md, "One plan"): made once and written; asked again, read; named, read
// whatever the ground; named and missing, or made from another layer, refused with the command.
TEST_CASE("routes: one plan, read again and named on its own treads") {
  test::TempDir scratch;
  std::string dir, error;
  REQUIRE_MESSAGE(derived_dir(scratch.path(), dir, error), error);
  scene_gen::Context c;
  c.ground = ground(hill);
  RouteLayer p = region(-50, -30, 50, 50);
  p.routes.push_back(route("a", -44, -20, 40, 40));
  const u64 before = plans_made();
  RoutePlan first, again, named;
  REQUIRE_MESSAGE(ensure_plan(p, c, dir, first, error), error);
  CHECK(first.planned);
  CHECK(plans_made() == before + 1);
  CHECK(io::exists(plan_path(dir, first.key)));
  REQUIRE_MESSAGE(ensure_plan(p, c, dir, again, error), error);
  CHECK_FALSE(again.planned);
  CHECK(plans_made() == before + 1);
  CHECK(plan_bytes(again) == plan_bytes(first));
  // Named, on another ground (the treads changed it): read, never planned.
  RouteLayer on_treads = p;
  on_treads.plan = plan_key_text(first.key);
  scene_gen::Context cut = c;
  cut.ground = ground(side_slope);
  REQUIRE_MESSAGE(ensure_plan(on_treads, cut, dir, named, error), error);
  CHECK_FALSE(named.planned);
  CHECK(plans_made() == before + 1);
  CHECK(plan_bytes(named) == plan_bytes(first));
  // Made from another layer, or missing, or not a key: refused with a sentence.
  RoutePlan refused;
  RouteLayer wider = on_treads;
  wider.tread_width_m = 1.0f;
  CHECK_FALSE(ensure_plan(wider, cut, dir, refused, error));
  CHECK(error.find("another layer") != std::string::npos);
  RouteLayer missing = p;
  missing.plan = "0123456789abcdef";
  CHECK_FALSE(ensure_plan(missing, cut, dir, refused, error));
  CHECK(error.find("engine-content routes") != std::string::npos);
  missing.plan = "nonsense";
  CHECK_FALSE(ensure_plan(missing, cut, dir, refused, error));
  // A torn file is refused, not misread.
  const std::string bytes = plan_bytes(first);
  CHECK(read_plan(bytes, refused, error));
  CHECK_FALSE(read_plan(std::string_view(bytes).substr(0, bytes.size() / 2), refused, error));
}

// **A host that keeps nothing** (`Context::keep`; W459; scene_gen.md, "The derived-data root"): the
// generator plans the treads a keeping host is handed, and neither reads a plan of its own nor
// leaves one, nor a directory for one. A plan the entry names is an input made ahead: still read,
// and still refused by name where the root does not hold it.
TEST_CASE("routes: a host that keeps nothing is handed the same treads and no file is left") {
  const test::TempDir scratch("routes_keeps_nothing");
  const scene_gen::PlacementGeneratorDesc* generator =
      scene_gen::GeneratorRegistry::global().find_placement("routes");
  REQUIRE(generator != nullptr);
  RouteLayer p = region(-50, -30, 50, 50);
  p.routes.push_back(route("a", -44, -20, 40, 40));
  std::string error;
  // The treads an entry hands the ground, as text; empty when the entry was refused.
  const auto treads = [&](const RouteLayer& entry, const std::string& root, bool keep) {
    scene_gen::Context c;
    c.ground = ground(hill);
    c.ddc = root;
    c.keep = keep;
    c.tile_size = 16.0f;
    void* state = nullptr;
    std::string text;
    if (!generator->open(schema::to_json(entry), c, &state, &error)) return text;
    scene_gen::GroundPlan plan;
    const bool planned = generator->plan_ground(state, c, plan, &error);
    generator->close(state);
    REQUIRE_MESSAGE(planned, error);
    for (const scene::TerrainEdit& edit : plan.edits)
      text += write_json(schema::to_json(edit));
    return text;
  };
  const std::string kept = scratch.file("kept"), none = scratch.file("none");
  const std::string written = treads(p, kept, true);
  REQUIRE_MESSAGE(!written.empty(), error);
  REQUIRE(test::left_under(kept, ".route-plan") == 1u);  // the premise: a keeping host's file

  const u64 before = plans_made();
  CHECK((treads(p, none, false) == written));
  CHECK(plans_made() == before + 1);
  CHECK(test::left_under(none) == 0u);
  CHECK_FALSE(io::exists(none));  // nor a directory made for one
  // It does not look either: over the file the keeping host left, it plans again.
  CHECK((treads(p, kept, false) == written));
  CHECK(plans_made() == before + 2);
  // Nor does it write where the directory stands already: a write makes no directory of its own.
  const std::string standing = scratch.file("standing");
  REQUIRE(io::make_directories(standing + "/routes") == io::Status::Ok);
  CHECK((treads(p, standing, false) == written));
  CHECK(test::left_under(standing, ".route-plan") == 0u);

  // Named by its key: read where the root holds it, refused where it does not.
  scene_gen::Context c;
  c.ground = ground(hill);
  c.keep = false;
  RoutePlan made;
  REQUIRE_MESSAGE(ensure_plan(p, c, none, made, error), error);
  RouteLayer named = p;
  named.plan = plan_key_text(made.key);
  const u64 planned = plans_made();
  CHECK((treads(named, kept, false) == written));
  CHECK(treads(named, none, false).empty());
  CHECK(error.find("the entry names is not in") != std::string::npos);
  CHECK(plans_made() == planned);
  CHECK(test::left_under(none) == 0u);
}

// Hostile (T198, fuzzing-design.md's fifth list): a plan's closing hash is not a MAC, and its
// stations were read from the cache as they were. A station moved 10^6 m off the lattice made one
// thinned band about 10^6 m long, filed under every tile of its disc: about (10^6 / 32)^2, 10^9
// entries on 32 m tiles (that arithmetic, never run). Now a named plan whose stations leave its
// lattice, or stand further apart than the stationing spaces them, is refused, and an unnamed hit
// that does so is a miss planned again. Before the mend both named files read back.
TEST_CASE("routes hostile: a cached plan's stations are held to its lattice and its stationing") {
  test::TempDir scratch;
  std::string dir, error;
  REQUIRE_MESSAGE(derived_dir(scratch.path(), dir, error), error);
  scene_gen::Context c;
  c.ground = ground(hill);
  RouteLayer p = region(-50, -30, 50, 50);
  p.routes.push_back(route("a", -44, -20, 40, 40));
  RoutePlan first;
  REQUIRE_MESSAGE(ensure_plan(p, c, dir, first, error), error);
  REQUIRE_FALSE(first.network.lines.empty());
  REQUIRE(first.network.lines[0].stations.size() >= 4);
  RouteLayer named = p;
  named.plan = plan_key_text(first.key);
  auto rewrite = [&](RoutePlan plan) {  // the writer's own closing hash
    REQUIRE(io::write_file(plan_path(dir, first.key), plan_bytes(plan)) == io::Status::Ok);
  };
  RoutePlan read;
  RoutePlan off = first;
  off.network.lines[0].stations[1].at.x = 1.0e6;
  rewrite(off);
  CHECK_FALSE(ensure_plan(named, c, dir, read, error));
  CHECK(error.find("station off its lattice") != std::string::npos);

  RoutePlan apart = first;  // inside the lattice, but a whole region from the station before
  apart.network.lines[0].stations[1].at.x = 49.0;
  apart.network.lines[0].stations[1].at.z = 49.0;
  apart.network.lines[0].stations[2].at.x = -49.0;
  apart.network.lines[0].stations[2].at.z = -29.0;
  rewrite(apart);
  CHECK_FALSE(ensure_plan(named, c, dir, read, error));
  CHECK(error.find("further apart") != std::string::npos);

  // Unnamed, the same file is a miss: planned again, to the honest bytes.
  const u64 before = plans_made();
  REQUIRE_MESSAGE(ensure_plan(p, c, dir, read, error), error);
  CHECK(read.planned);
  CHECK(plans_made() == before + 1);
  CHECK(plan_bytes(read) == plan_bytes(first));
}

// Hostile (T198): a layer's legs were not counted, and each is a search over up to `max_samples`
// cells that adds its path to the edges: a route of a million waypoints was a million searches.
// 1,025 waypoints are 1,024 legs; one more is refused. Before the mend both layers were in range.
TEST_CASE("routes hostile: a layer's legs are counted") {
  std::string error;
  RouteLayer many = region(-50, -30, 50, 50);
  many.routes.push_back(route("a", -44, -20, 40, 40));
  many.routes[0].waypoints.clear();
  for (u32 k = 0; k < 1025; ++k)
    many.routes[0].waypoints.push_back(WorldPos{-40.0 + 0.05 * k, 0.0, 0.0});
  CHECK(layer_in_range(many, error));
  many.routes[0].waypoints.push_back(WorldPos{0.0, 0.0, 10.0});
  CHECK_FALSE(layer_in_range(many, error));
  CHECK(error.find("1,024 legs") != std::string::npos);
}

// **The generator hands the plan over** (routes.md, "In a scene"; R144): through the registry, as
// a host calls it. The edits it plans for the ground are `tread_edits_json`'s, field for field;
// the plan stands on the ground before any edit, so an entry opened on a ground that carries its
// treads (another surface, with the unedited one behind `uncut()`) makes the same plan and plans
// nothing again; a whole read is handed every band, and the tiles between them hand each band to
// every tile it stands on or within the wear's reach of, and to no other.
TEST_CASE("routes: the generator hands its treads to the ground and its bands to the next entry") {
  test::TempDir scratch;
  const scene_gen::PlacementGeneratorDesc* generator =
      scene_gen::GeneratorRegistry::global().find_placement("routes");
  REQUIRE(generator != nullptr);
  REQUIRE(generator->plan_ground != nullptr);
  RouteLayer p = region(-50, -30, 50, 50);
  p.routes.push_back(route("a", -44, -20, 40, 40));
  p.routes.push_back(route("b", -44, 40, 40, 40));
  const JsonValue params = schema::to_json(p);
  const std::string root = scratch.path();
  scene_gen::Context c;
  c.ground = ground(hill);
  c.ddc = root;
  c.tile_size = 16.0f;
  std::string error;
  void* state = nullptr;
  const u64 before = plans_made();
  REQUIRE_MESSAGE(generator->open(params, c, &state, &error), error);
  CHECK(plans_made() == before + 1);
  scene_gen::GroundPlan plan;
  REQUIRE_MESSAGE(generator->plan_ground(state, c, plan, &error), error);
  generator->close(state);
  CHECK(plan.holes.empty());

  // The same network, planned here: its edits are the generator's.
  RouteNetwork n;
  REQUIRE_MESSAGE(plan_routes(p, c.ground, nullptr, n, error), error);
  const JsonValue expected = tread_edits_json(p, n);
  REQUIRE(expected.is_array());
  REQUIRE(plan.edits.size() == expected.as_array().size());
  REQUIRE_FALSE(plan.edits.empty());
  JsonWriteOptions compact;
  compact.pretty = false;
  for (u32 k = 0; k < plan.edits.size(); ++k) {
    scene::TerrainEdit read;
    schema::ReadContext reader;
    REQUIRE(schema::from_json(read, expected.as_array()[k], reader));
    CHECK(write_json(schema::to_json(plan.edits[k]), compact) ==
          write_json(schema::to_json(read), compact));
    CHECK(plan.edits[k].mode == scene::TerrainEditMode::Bench);
  }

  // Opened again on a ground that carries the treads: the plan is the unedited ground's, read.
  struct Before {
    static bool get(void*, scene_gen::Ground& out) {
      out = ground(hill);
      return true;
    }
  };
  scene_gen::Context benched = c;
  benched.ground = ground(side_slope);
  benched.uncut_ground.fn = &Before::get;
  const u64 planned = plans_made();
  REQUIRE_MESSAGE(generator->open(params, benched, &state, &error), error);
  CHECK(plans_made() == planned);
  scene_gen::Placements whole;
  REQUIRE_MESSAGE(generator->expand(state, benched, whole, &error), error);
  CHECK(whole.instances.empty());
  Vector<scene_gen::Footprint> bands;
  tread_footprints(p, n, bands);
  REQUIRE(whole.shapes.size() == bands.size());
  REQUIRE_FALSE(bands.empty());
  for (u32 k = 0; k < bands.size(); ++k) {
    CHECK(whole.shapes[k].shape == scene_gen::FootprintShape::band);
    CHECK(whole.shapes[k].ax_mm == bands[k].ax_mm);
    CHECK(whole.shapes[k].bz_mm == bands[k].bz_mm);
    CHECK(whole.shapes[k].half_mm == bands[k].half_mm);
  }
  // By tile, 16 m: a band is handed to a tile exactly when its disc, grown by the wear's 2 m,
  // touches the tile's square; `occupies` says which tiles hand any.
  Vector<u32> handed;
  handed.resize(bands.size(), 0u);
  u32 occupied = 0;
  for (i32 tz = -4; tz <= 4; ++tz)
    for (i32 tx = -5; tx <= 4; ++tx) {
      scene_gen::Placements placed;
      const scene_gen::TileCoord tile{tx, tz};
      REQUIRE(generator->tile(state, tile, benched, placed, &error));
      CHECK(generator->occupies(state, tile) == !placed.shapes.empty());
      occupied += placed.shapes.empty() ? 0u : 1u;
      const i64 x0 = tx * i64{16000}, z0 = tz * i64{16000};
      u32 expected_here = 0;
      for (u32 k = 0; k < bands.size(); ++k) {
        const i64 r = static_cast<i64>(bands[k].radius * 1000.0) + 1 + 2000;
        const bool near_tile = bands[k].x_mm + r >= x0 && bands[k].x_mm - r < x0 + 16000 &&
                               bands[k].z_mm + r >= z0 && bands[k].z_mm - r < z0 + 16000;
        expected_here += near_tile ? 1u : 0u;
        handed[k] += near_tile ? 1u : 0u;
      }
      CHECK(placed.shapes.size() == expected_here);
    }
  generator->close(state);
  CHECK(occupied > 4);
  CHECK(occupied < 90);
  for (u32 k = 0; k < bands.size(); ++k)
    CHECK(handed[k] >= 1);
}

// **The tread on the ground** (routes.md, "The tread"): a route along the contour of a 30 % side
// slope, its edits built by the tile set as the scene would build them. Across the tread the
// edited ground is flat at the station's top to the millimetre (a full bench: the top is the
// downhill edge's ground, sunk); the uphill face is cut and the downhill edge filled no more than
// the sink; and two metres past the tread's edges the ground is the ground.
TEST_CASE("routes: the tread is benched flat across a side slope and meets the ground") {
  RouteLayer p = region(-10, -6, 10, 66);
  p.routes.push_back(route("contour", 0, 0, 0, 60));
  RouteNetwork n;
  std::string error;
  REQUIRE_MESSAGE(plan_routes(p, ground(side_slope), nullptr, n, error), error);
  REQUIRE(n.lines.size() == 1);
  const JsonValue list = tread_edits_json(p, n);
  REQUIRE(list.as_array().size() == 1);
  Vector<scene::TerrainEdit> edits;
  for (const JsonValue& e : list.as_array()) {
    scene::TerrainEdit edit;
    schema::ReadContext reader;
    REQUIRE(schema::from_json(edit, e, reader));
    REQUIRE(reader.ok());
    edits.push_back(edit);
  }
  CHECK(edits[0].mode == scene::TerrainEditMode::Bench);
  CHECK(edits[0].points.size() < n.lines[0].stations.size());  // thinned on the straight
  tileset::TerrainEdits built;
  REQUIRE_MESSAGE(built.build({edits.data(), edits.size()}, &error), error);
  const f64 half = .5 * static_cast<f64>(p.tread_width_m);
  const auto edited = [&](f64 x, f64 z) {
    const f64 g = side_slope(nullptr, scene_gen::nearest_mm(x), 0) * 1000.0;
    f64 v = g;
    if (!built.edited_mm(x * 1000.0, z * 1000.0, 50, g, v)) v = g;
    return v / 1000.0;
  };
  u32 checked = 0;
  for (const Station& s : n.lines[0].stations) {
    if (s.at.z < 5 || s.at.z > 55) continue;  // away from the caps at the ends
    // The tread: flat at the top, which is the downhill edge's ground sunk 4 cm.
    CHECK(std::fabs(s.at.y - (.3 * (s.at.x - half) - .04)) <= .0011);
    for (f64 across = -half + .02; across <= half - .02; across += .05)
      CHECK(std::fabs(edited(s.at.x + across, s.at.z) - s.at.y) <= .0011);
    // Cut uphill, filled downhill by no more than the sink.
    CHECK(edited(s.at.x + half + .2, s.at.z) <
          side_slope(nullptr, scene_gen::nearest_mm(s.at.x + half + .2), 0));
    CHECK(edited(s.at.x - half, s.at.z) >= .3 * (s.at.x - half) - .0411);
    // Two metres past each edge, the ground as it was; and no step of a wall between.
    for (const f64 side : {-1.0, 1.0}) {
      const f64 x = s.at.x + side * (half + 2.0);
      CHECK(std::fabs(edited(x, s.at.z) - .3 * x) <= .0011);
      f64 prev = edited(s.at.x, s.at.z);
      for (f64 d = .05; d <= half + 2.0; d += .05) {
        const f64 v = edited(s.at.x + side * d, s.at.z);
        CHECK(std::fabs(v - prev) <= .06);  // at most 1.2 rise over run across 5 cm
        prev = v;
      }
    }
    ++checked;
  }
  CHECK(checked > 50);
}

// **The band footprints** (routes.md, "The tread"): the tread and nothing else. A point a few
// millimetres inside either edge is covered, one a centimetre outside is not, on every station of a
// curving line; and the exclusion that holds the bands excludes the same.
TEST_CASE("routes: the band footprints exclude the tread and nothing else") {
  RouteLayer p = region(-50, -30, 50, 50);
  p.routes.push_back(route("a", -44, -20, 40, 40));
  RouteNetwork n;
  std::string error;
  REQUIRE_MESSAGE(plan_routes(p, ground(hill), nullptr, n, error), error);
  Vector<scene_gen::Footprint> bands;
  tread_footprints(p, n, bands);
  REQUIRE(!bands.empty());
  scene_gen::Exclusion exclusion;
  REQUIRE(exclusion.build({}, {}, {}, &error));
  REQUIRE_MESSAGE(exclusion.add_footprints({bands.data(), bands.size()}, &error), error);
  const scene_gen::Ground g = ground(hill);
  const f64 half = .5 * static_cast<f64>(p.tread_width_m);
  const auto covered = [&](f64 x, f64 z) {
    const i64 xm = scene_gen::nearest_mm(x), zm = scene_gen::nearest_mm(z);
    bool any = false;
    for (const scene_gen::Footprint& f : bands)
      any = any || f.covers_mm(xm, zm);
    CHECK(any == exclusion.excluded_mm(g, xm, zm, scene_gen::k_exclude_footprints));
    return any;
  };
  u32 inside = 0, outside = 0;
  for (const RouteLine& l : n.lines)
    for (u32 k = 1; k + 1 < l.stations.size(); ++k) {
      const Station& a = l.stations[k - 1];
      const Station& b = l.stations[k + 1];
      f64 tx = b.at.x - a.at.x, tz = b.at.z - a.at.z;
      const f64 tl = std::sqrt(tx * tx + tz * tz);
      tx /= tl;
      tz /= tl;
      const Station& s = l.stations[k];
      for (const f64 side : {-1.0, 1.0}) {
        // The bands are chords within 5 mm of the line, their ends rounded to the millimetre.
        const f64 in = half - .008, out = half + .012;
        inside += covered(s.at.x - side * tz * in, s.at.z + side * tx * in) ? 1u : 0u;
        outside += covered(s.at.x - side * tz * out, s.at.z + side * tx * out) ? 0u : 1u;
      }
    }
  const u32 stations = n.lines[0].stations.size();
  CHECK(inside == 2 * (stations - 2));
  CHECK(outside == 2 * (stations - 2));
}

// **Wear** (routes.md, "Wear"): the cover left falls monotonically toward the tread, is the
// tread's own on it and whole past the reach; and a network asked at a point answers the same.
TEST_CASE("routes: the trampling gradient is monotone and reaches the tread") {
  for (const f64 floor : {0.0, .2})
    for (const f64 reach : {.5, 2.0, 6.0}) {
      f64 prev = wear_factor(-1.0, reach, floor);
      CHECK(prev == floor);
      for (f64 d = -1.0; d <= reach + 1.0; d += .01) {
        const f64 w = wear_factor(d, reach, floor);
        CHECK(w >= prev);
        CHECK(w >= floor);
        CHECK(w <= 1.0);
        prev = w;
      }
      CHECK(wear_factor(reach, reach, floor) == 1.0);
    }
  CHECK(wear_factor(1.0, 0.0, .3) == 1.0);  // no reach: the cover stops at the edge

  RouteLayer p = region(-10, -6, 10, 66);
  p.routes.push_back(route("contour", 0, 0, 0, 60));
  RouteNetwork n;
  std::string error;
  REQUIRE_MESSAGE(plan_routes(p, ground(side_slope), nullptr, n, error), error);
  RouteWear wear;
  wear.build(p, n);
  REQUIRE(!wear.empty());
  const f64 x0 = n.lines[0].stations[n.lines[0].stations.size() / 2].at.x;
  f64 prev = -1;
  for (f64 d = 0; d <= 4.0; d += .05) {
    const f64 c = wear.cover_mm(scene_gen::nearest_mm(x0 + d), 30000);
    CHECK(c >= prev);
    prev = c;
  }
  CHECK(wear.cover_mm(scene_gen::nearest_mm(x0), 30000) == 0.0);
  CHECK(wear.cover_mm(scene_gen::nearest_mm(x0 + 2.5), 30000) == 1.0);
  CHECK(wear.edge_distance_mm(scene_gen::nearest_mm(x0 + 1.3), 30000, 5.0) ==
        doctest::Approx(1.0).epsilon(.01));
  CHECK(wear.edge_distance_mm(scene_gen::nearest_mm(x0 + 40), 30000, 5.0) > 1e20);
}

// **Water** (routes.md, "Water"): a stream across the way is forded where the route crosses its
// corridor, square to it when fording costs more than walking, and the crossing is listed where a
// bridge would stand; a planned exclusion enters the key.
TEST_CASE("routes: a route fords a stream short and lists the crossing") {
  scene::WaterChannel stream;
  stream.name = "stream";
  stream.points.push_back(WorldPos{-60, 0, 20});
  stream.points.push_back(WorldPos{60, 0, 20});
  stream.width_m = {3.0f, 3.0f};
  stream.depth_m = {.5f, .5f};
  stream.slope = {.01f, .01f};
  scene_gen::Exclusion water;
  std::string error;
  REQUIRE_MESSAGE(water.build({}, {}, {&stream, 1}, &error), error);
  const auto plan = [&](f32 ford, RouteNetwork& n) {
    RouteLayer p = region(-50, -4, 50, 44);
    p.ford_penalty = ford;
    p.routes.push_back(route("across", -36, 0, 36, 40));
    REQUIRE_MESSAGE(plan_routes(p, ground(hill), nullptr, n, error, &water), error);
  };
  RouteNetwork wading, square;
  plan(1.0f, wading);
  plan(4.0f, square);
  CHECK(square.fords == 1);
  CHECK(wading.fords == 1);
  // The corridor is 5.3 m across (the stream's 3 m and a bank of 0.25 widths and 0.4 m each side);
  // a ford counts the stretch on each side that touches it (a station, 0.5 m). Within 30 degrees of
  // square: at most 5.3 / cos 30 + 1 m.
  CHECK(square.ford_m < wading.ford_m);
  CHECK(square.ford_m <= 5.3 / .8660 + 1.0);
  const JsonValue crossings = crossings_json(square);
  REQUIRE(crossings.as_array().size() == 1);
  const JsonValue& at = *crossings[0].find("at");
  CHECK(std::fabs(at[2].as_float() - 20.0) <= 3.0);
  MESSAGE("fording: " << square.ford_m << " m at 4x, " << wading.ford_m << " m at 1x");
  // A pond on the way: gone round, never entered (a 6 m circle whose level stands over the ground).
  scene::WaterBody pond;
  pond.name = "pond";
  pond.level_m = 100;
  pond.shape.circle = scene::WaterCircle{};
  pond.shape.circle->center = WorldPos{0, 0, 10};
  pond.shape.circle->radius_m = 6.0f;
  scene_gen::Exclusion lake;
  REQUIRE_MESSAGE(lake.build({}, {&pond, 1}, {}, &error), error);
  RouteNetwork round;
  {
    RouteLayer p = region(-50, -4, 50, 44);
    p.routes.push_back(route("past", -36, 10, 36, 10));
    REQUIRE_MESSAGE(plan_routes(p, ground(hill), nullptr, round, error, &lake), error);
  }
  CHECK(round.unreached == 0);
  f64 nearest = 1e30;
  for (const RouteLine& l : round.lines)
    for (const Station& s : l.stations)
      nearest = std::min(nearest, std::sqrt(s.at.x * s.at.x + (s.at.z - 10) * (s.at.z - 10)));
  CHECK(nearest >= 6.0);
  MESSAGE("nearest station to the pond's centre: " << nearest << " m");
  // No water handed: no ford, and the stream is crossed as dry ground.
  RouteNetwork dry;
  RouteLayer p = region(-50, -4, 50, 44);
  p.routes.push_back(route("across", -36, 0, 36, 40));
  REQUIRE_MESSAGE(plan_routes(p, ground(hill), nullptr, dry, error), error);
  CHECK(dry.fords == 0);
  CHECK(dry.wet.empty());
}

TEST_CASE("routes: a layer out of range is refused with the field") {
  std::string error;
  RouteLayer p = region(-10, -10, 10, 10);
  p.routes.push_back(route("a", -5, -5, 5, 5));
  CHECK(layer_in_range(p, error));
  const auto refused = [&](RouteLayer q, const char* field) {
    CHECK_FALSE(layer_in_range(q, error));
    CHECK_MESSAGE(error.find(field) != std::string::npos, error);
  };
  RouteLayer q = p;
  q.grade_cap = 0;
  refused(q, "grade_cap");
  q = p;
  q.tread_width_m = 3;
  refused(q, "tread_width_m");
  q = p;
  q.region_max = {11, 10};
  refused(q, "region");
  q = p;
  q.routes[0].waypoints.pop_back();
  refused(q, "routes");
  q = p;
  q.max_samples = 10;
  RouteNetwork n;
  CHECK_FALSE(plan_routes(q, ground(hill), nullptr, n, error));
  CHECK(error.find("max_samples") != std::string::npos);
  CHECK_FALSE(plan_routes(p, scene_gen::Ground{}, nullptr, n, error));
}

// **The host's root and nothing else** (T119; scene_gen.md, "The derived-data root"): an entry
// opened with no root is refused by name; a named plan under the host's root is read; one that is
// only under the working directory's `ddc/` (where a host before T119 looked) is refused with a
// sentence that names where it is, and is not read from there. The working directory is a scratch
// directory that holds an `AGENTS.md`, as the forest's checkout does.
TEST_CASE("routes: the plan is read under the host's root, never the working directory's") {
  test::TempDir scratch;
  const std::string working = scratch.file("working"), host = scratch.file("host-ddc");
  std::filesystem::create_directories(working + "/scenes");
  REQUIRE(io::write_file_atomic(working + "/AGENTS.md", "x") == io::Status::Ok);
  const scene_gen::PlacementGeneratorDesc* generator =
      scene_gen::GeneratorRegistry::global().find_placement("routes");
  REQUIRE(generator != nullptr);
  RouteLayer p = region(-50, -30, 50, 50);
  p.routes.push_back(route("a", -44, -20, 40, 40));
  // The plan made under the working directory's root, as `engine-content routes` with no `--ddc`
  // run there wrote it before T119.
  std::string stale, error;
  REQUIRE_MESSAGE(derived_dir(working + "/ddc", stale, error), error);
  scene_gen::Context make;
  make.ground = ground(hill);
  RoutePlan made;
  REQUIRE_MESSAGE(ensure_plan(p, make, stale, made, error), error);
  RouteLayer named = p;
  named.plan = plan_key_text(made.key);
  const JsonValue params = schema::to_json(named);

  const std::filesystem::path before = std::filesystem::current_path();
  std::filesystem::current_path(working);
  struct Back {
    std::filesystem::path to;
    ~Back() {
      std::error_code ec;
      std::filesystem::current_path(to, ec);
    }
  } back{before};
  scene_gen::Context c;
  c.ground = ground(hill);
  c.tile_size = 16.0f;
  c.dir = "scenes";  // the scene, relative to the working directory, inside its checkout
  c.where = "scene.json: placements 0";
  void* state = nullptr;
  // No root: refused by name, and nothing is made anywhere.
  CHECK_FALSE(generator->open(params, c, &state, &error));
  CHECK(error.find("scene.json: placements 0: routes: no derived-data root") == 0);
  // The host's root, which does not hold the plan: refused, and the sentence says where it is.
  c.ddc = host;
  CHECK_FALSE(generator->open(params, c, &state, &error));
  CHECK(error.find("is not in " + io::normalize_path(host + "/routes")) != std::string::npos);
  CHECK(error.find("it is in " + io::normalize_path(working + "/ddc/routes")) != std::string::npos);
  MESSAGE(error);
  // Moved under the host's root: read, and planned nowhere.
  std::filesystem::copy_file(plan_path(stale, made.key), plan_path(host + "/routes", made.key));
  const u64 planned = plans_made();
  REQUIRE_MESSAGE(generator->open(params, c, &state, &error), error);
  CHECK(plans_made() == planned);
  generator->close(state);
}
