// The whole-island plan (docs/subsystems/city.md, "The plan", "Invariants"): determinism on one
// thread and on a pool, the golden hash every toolchain reproduces, the plan's structure, its
// districts, parks and civic reservations, the per-tile query and the identity between a tile's
// content and the whole plan's restricted to it, authored overrides, and the plan as a file.
#include "city_fixtures.h"

#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/city/city.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstdio>
#include <limits>
#include <string>

using namespace engine;
using namespace engine::city;
using engine::city::test::default_plan;
using engine::city::test::k_golden_seed;
using engine::city::test::make_params;
using engine::city::test::make_plan;
using engine::city::test::small_plan;

namespace {

// The default island at seed 2026: a plan made of integers, the engine's hash and nothing else, so
// the same number on MSVC, GCC and Clang, at x86-64-v2 and v3. A change to the plan's rules or
// draws moves it: say so in the commit, and take the new number from the failure message.
// Taken on Clang 18 and reproduced by GCC 13 on 2026-09-25, and by MSVC (debug) on 2026-12-24.
// PIN-OWED(P26): k_generator_version went from 1 to 2 and hash_plan starts from the key that holds
// it, so this is version 1's value; take the new one from this case's "plan hash" line.
constexpr u64 k_plan_golden = 0x0a734487921d1072ull;

u32 count_if_lots(const Plan& plan, auto&& pred) {
  u32 n = 0;
  for (const Lot& l : plan.lots)
    n += pred(l) ? 1u : 0u;
  return n;
}

}  // namespace

TEST_CASE("city plan: the same parameters are the same plan, on any thread count") {
  const Params p = make_params(k_golden_seed, 1200.0f);
  const u64 once = hash_plan(make_plan(p));
  CHECK(hash_plan(make_plan(p)) == once);
  for (const u32 workers : {1u, 5u}) {
    jobs::JobSystem js(jobs::JobSystemConfig{
        .performance_workers = workers, .efficiency_workers = 1, .pin_threads = false});
    Plan plan;
    std::string error;
    REQUIRE_MESSAGE(generate_plan(p, plan, error, &js), error);
    CHECK_MESSAGE(hash_plan(plan) == once, "on " << workers << " workers and the caller");
  }
  // A different seed is a different island.
  CHECK(hash_plan(make_plan(make_params(k_golden_seed + 1, 1200.0f))) != once);
}

TEST_CASE("city plan: the default island at the golden seed hashes to the committed number") {
  const u64 h = hash_plan(default_plan());
  char text[19];
  std::snprintf(text, sizeof(text), "0x%016llx", static_cast<unsigned long long>(h));
  MESSAGE("plan hash " << text << ", " << default_plan().lots.size() << " lots");
  CHECK_MESSAGE(h == k_plan_golden, "this build's plan hash is " << text);
}

TEST_CASE("city plan: blocks, lots and streets are well formed") {
  const Plan& plan = default_plan();
  REQUIRE(!plan.lots.empty());
  CHECK(std::is_sorted(plan.streets.begin(), plan.streets.end(),
                       [](const Street& a, const Street& b) { return a.id < b.id; }));
  CHECK(std::is_sorted(plan.blocks.begin(), plan.blocks.end(),
                       [](const Block& a, const Block& b) { return a.id < b.id; }));
  CHECK(std::is_sorted(plan.lots.begin(), plan.lots.end(),
                       [](const Lot& a, const Lot& b) { return a.id < b.id; }));
  for (const Block& b : plan.blocks) {
    // A block's id is its superblock's and its place in it.
    CHECK(b.id / 256 == b.superblock);
    CHECK(b.buildable.width() > 0);
    CHECK(b.buildable.depth() > 0);
    // Its lots are inside what the streets leave of it, and never overlap one another.
    for (u32 i = b.first_lot; i < b.first_lot + b.lot_count; ++i) {
      const Lot& l = plan.lots[i];
      CHECK(l.id / 1024 == b.id);
      CHECK(l.rect.x0 >= b.buildable.x0);
      CHECK(l.rect.z0 >= b.buildable.z0);
      CHECK(l.rect.x1 <= b.buildable.x1);
      CHECK(l.rect.z1 <= b.buildable.z1);
      for (u32 j = i + 1; j < b.first_lot + b.lot_count; ++j) {
        const Lot& m = plan.lots[j];
        const bool apart = l.rect.x1 <= m.rect.x0 || m.rect.x1 <= l.rect.x0 ||
                           l.rect.z1 <= m.rect.z0 || m.rect.z1 <= l.rect.z0;
        CHECK_MESSAGE(apart, "lots " << l.id << " and " << m.id << " overlap");
      }
    }
    // Every block is on land; a city block is short of the city limit at every corner, a
    // greenbelt block at one at least short of the mountain.
    CHECK(on_land(plan, b.rect.x0, b.rect.z0));
    CHECK(on_land(plan, b.rect.x1, b.rect.z1));
    i64 nearest = along_mountain(plan, b.rect.x0, b.rect.z0), farthest = nearest;
    for (const i64 m :
         {along_mountain(plan, b.rect.x1, b.rect.z0), along_mountain(plan, b.rect.x0, b.rect.z1),
          along_mountain(plan, b.rect.x1, b.rect.z1)}) {
      nearest = std::min(nearest, m);
      farthest = std::max(farthest, m);
    }
    if (b.park == ParkKind::Greenbelt)
      CHECK(nearest < plan.mountain_start_cm);
    else
      CHECK(farthest < plan.city_limit_cm);
  }
  // Every segment lies along its street's line, between two distinct nodes.
  for (const Segment& s : plan.segments) {
    const Street& st = plan.streets[s.street];
    const Node& a = plan.nodes[s.a];
    const Node& b = plan.nodes[s.b];
    CHECK(s.a != s.b);
    if (st.along_x != 0) {
      CHECK(a.z == st.line_cm);
      CHECK(b.z == st.line_cm);
    } else {
      CHECK(a.x == st.line_cm);
      CHECK(b.x == st.line_cm);
    }
  }
}

TEST_CASE("city plan: the default island has every district, park and civic kind") {
  const Plan& plan = default_plan();
  PlanStats st;
  plan_stats(plan, st);
  for (u32 k = 0; k < k_district_kinds; ++k)
    CHECK_MESSAGE(st.districts_by_kind[k] > 0,
                  std::string(district_kind_name(static_cast<DistrictKind>(k))));
  for (u32 k = 1; k < 7; ++k)
    CHECK_MESSAGE(st.parks_by_kind[k] > 0, std::string(park_kind_name(static_cast<ParkKind>(k))));
  for (u32 k = 1; k < 5; ++k)
    CHECK_MESSAGE(st.civic_by_kind[k] > 0, std::string(civic_kind_name(static_cast<CivicKind>(k))));
  for (u32 a = 0; a < city::test::k_shipped_archetypes; ++a)
    CHECK_MESSAGE(st.lots_by_archetype[a] > 0,
                  std::string(archetype_name(static_cast<Archetype>(a))));
  for (u32 c = 0; c < k_street_classes; ++c)
    CHECK_MESSAGE(st.streets_by_class[c] > 0,
                  std::string(street_class_name(static_cast<StreetClass>(c))));
  // Civic reservations are never subdivided: a hospital, a station or a government building is its
  // block's only lot; a campus's lots are all university.
  for (const Lot& l : plan.lots) {
    if (l.use != LotUse::Civic) continue;
    CHECK(l.archetype == Archetype::CivicShell);
    const Block& b = plan.blocks[l.block];
    if (plan.districts[l.district].kind != DistrictKind::Campus)
      CHECK(b.lot_count == 1);
    else
      CHECK(l.civic == CivicKind::University);
  }
  // The district mix's shares are roughly what the island got: residential the most, downtown a
  // compact core.
  CHECK(st.district_area_cm2[static_cast<u32>(DistrictKind::Residential)] >
        st.district_area_cm2[static_cast<u32>(DistrictKind::Downtown)]);
}

TEST_CASE("city plan: the plan's own validators pass on islands of three sizes and five seeds") {
  for (const f32 radius : {900.0f, 2000.0f, 3000.0f}) {
    for (u64 seed = 1; seed <= 5; ++seed) {
      if (radius > 2500.0f && seed > 2)
        continue;  // the large island twice is enough in a debug run
      const Plan plan = make_plan(make_params(seed, radius));
      Report report;
      validate_plan(plan, report);
      std::string rules;
      for (const Finding& f : report.findings)
        rules += std::string(rule_name(f.rule)) + " " + std::to_string(f.subject) + "; ";
      CHECK_MESSAGE(report.passed(), "radius " << radius << " seed " << seed << ": " << rules);
    }
  }
}

TEST_CASE("city plan: a tile's lots are the lots whose closed rectangle touches it") {
  const Plan& plan = small_plan();
  Vector<u32> got;
  for (const Lot& lot : plan.lots) {
    // Every lot is in its owner tile, and in each tile its corners are in.
    const TileCoord own = owner_tile(plan, lot);
    lots_in_tile(plan, own, got);
    const u32 index = static_cast<u32>(&lot - plan.lots.data());
    CHECK(std::find(got.begin(), got.end(), index) != got.end());
  }
  // And nothing else: a brute-force pass over a band of tiles.
  const i32 t = plan.params.tile_cm;
  for (i32 tz = -3; tz <= 3; ++tz) {
    for (i32 tx = -3; tx <= 3; ++tx) {
      const Rect r = tile_rect(plan, TileCoord{tx, tz});
      Vector<u32> want;
      for (u32 l = 0; l < plan.lots.size(); ++l) {
        const Rect& q = plan.lots[l].rect;
        if (q.x0 <= r.x1 && r.x0 <= q.x1 && q.z0 <= r.z1 && r.z0 <= q.z1) want.push_back(l);
      }
      lots_in_tile(plan, TileCoord{tx, tz}, got);
      CHECK(got == want);
    }
  }
  CHECK(t > 0);
}

TEST_CASE("city plan: a tile's content is the whole plan's content restricted to the tile") {
  const Plan& plan = small_plan();
  for (const Stage detail : {Stage::Massing, Stage::Floors}) {
    // The whole plan's content once: every building's proxies and the ground's.
    Vector<Proxy> whole;
    Grammar grammar(plan);
    Building b;
    std::string error;
    for (u32 l = 0; l < plan.lots.size(); ++l) {
      if (plan.lots[l].use == LotUse::Park) continue;
      REQUIRE_MESSAGE(grammar.generate(l, detail, b, &error), error);
      append_building_proxies(plan, b, detail, whole);
    }
    const Rect everything{-2000000000, -2000000000, 2000000000, 2000000000};
    append_ground_proxies(plan, everything, whole);
    // Every tile the plan touches, materialized alone.
    Rect bounds{0, 0, 0, 0};
    for (const Proxy& p : whole) {
      bounds.x0 = std::min(bounds.x0, p.x);
      bounds.z0 = std::min(bounds.z0, p.z);
      bounds.x1 = std::max(bounds.x1, p.x);
      bounds.z1 = std::max(bounds.z1, p.z);
    }
    const TileCoord lo = tile_of(plan, bounds.x0, bounds.z0);
    const TileCoord hi = tile_of(plan, bounds.x1, bounds.z1);
    u64 total = 0;
    u32 tiles = 0;
    Vector<Proxy> tile, restricted;
    for (i32 tz = lo.z; tz <= hi.z; ++tz) {
      for (i32 tx = lo.x; tx <= hi.x; ++tx) {
        REQUIRE(tile_proxies(plan, TileCoord{tx, tz}, detail, tile, &error));
        // Twice: materializing a tile again yields the same content.
        Vector<Proxy> again;
        REQUIRE(tile_proxies(plan, TileCoord{tx, tz}, detail, again, &error));
        CHECK(hash_proxies(again) == hash_proxies(tile));
        const Rect area = tile_rect(plan, TileCoord{tx, tz});
        restricted.clear();
        for (const Proxy& p : whole) {
          if (proxy_in(p, area)) restricted.push_back(p);
        }
        sort_proxies(tile);
        sort_proxies(restricted);
        CHECK_MESSAGE(
            hash_proxies(tile) == hash_proxies(restricted),
            "tile " << tx << "," << tz << ": " << tile.size() << " against " << restricted.size());
        total += tile.size();
        tiles += tile.empty() ? 0u : 1u;
      }
    }
    // And the tiles together are the whole, piece for piece.
    CHECK(total == whole.size());
    MESSAGE(std::string(stage_name(detail))
            << ": " << whole.size() << " proxies over " << tiles << " tiles");
  }
}

TEST_CASE("city plan: authored overrides are respected, and the rest is generated") {
  const Params base = make_params(k_golden_seed, 1200.0f);
  const Plan plain = make_plan(base);
  // Pick one of each thing to pin, apart from one another: a residential district; outside it, a
  // local street on a block's side, a building block for a park, and a lot of a third block that
  // street does not bound (a district pin renumbers what lies in its superblocks, and a street pin
  // re-cuts the lots along it).
  u32 district = k_no_id;
  for (const District& d : plain.districts) {
    if (d.kind == DistrictKind::Residential && district == k_no_id) district = d.id;
  }
  REQUIRE(district != k_no_id);
  auto elsewhere = [&](const Block& b) {
    return b.district != district && b.park == ParkKind::None && b.civic == CivicKind::None &&
           b.lot_count > 0;
  };
  u32 street = k_no_id, block = k_no_id, lot = k_no_id;
  for (const Block& b : plain.blocks) {
    if (!elsewhere(b) || street != k_no_id) continue;
    for (const u32 id : b.streets) {
      const u32 si = plain.find_street(id);
      if (si != k_no_id && plain.streets[si].cls == StreetClass::Local && street == k_no_id)
        street = id;
    }
    if (street != k_no_id) block = b.id;
  }
  REQUIRE(street != k_no_id);
  for (const Block& b : plain.blocks) {
    if (!elsewhere(b) || b.id == block || lot != k_no_id) continue;
    if (std::find(std::begin(b.streets), std::end(b.streets), street) != std::end(b.streets))
      continue;
    lot = plain.lots[b.first_lot].id;
  }
  REQUIRE(block != k_no_id);
  REQUIRE(lot != k_no_id);

  IslandParams source = base.source;
  auto pin = [&](OverrideKind what, u32 id) -> Override& {
    Override o;
    o.what = what;
    o.id = id;
    source.overrides.push_back(o);
    return source.overrides.back();
  };
  pin(OverrideKind::District, district).district_kind = DistrictKind::OldTown;
  pin(OverrideKind::Street, street).street_class = StreetClass::Pedestrian;
  pin(OverrideKind::Park, block).park = ParkKind::Square;
  pin(OverrideKind::Civic, lot).civic = CivicKind::Hospital;
  Params p;
  std::string error;
  REQUIRE_MESSAGE(params_from_schema(source, p, error), error);
  const Plan pinned = make_plan(p);
  CHECK(pinned.key != plain.key);
  CHECK(pinned.districts[district].kind == DistrictKind::OldTown);
  CHECK(pinned.districts[district].pinned == 1);
  const u32 s = pinned.find_street(street);
  REQUIRE(s != k_no_id);
  CHECK(pinned.streets[s].cls == StreetClass::Pedestrian);
  CHECK(pinned.streets[s].width_cm == pinned.params.street_width_cm[4]);
  const u32 b = pinned.find_block(block);
  REQUIRE(b != k_no_id);
  CHECK(pinned.blocks[b].park == ParkKind::Square);
  CHECK(pinned.blocks[b].lot_count == 0);
  const u32 l = pinned.find_lot(lot);
  REQUIRE(l != k_no_id);
  CHECK(pinned.lots[l].use == LotUse::Civic);
  CHECK(pinned.lots[l].civic == CivicKind::Hospital);
  CHECK(pinned.lots[l].archetype == Archetype::CivicShell);
  // Everything no pin reaches is what the rules made: the same districts elsewhere.
  for (u32 k = 0; k < plain.districts.size(); ++k) {
    if (k != district) CHECK(pinned.districts[k].kind == plain.districts[k].kind);
  }
  // A pin naming nothing is refused with a sentence.
  IslandParams bad = base.source;
  Override o;
  o.what = OverrideKind::Street;
  o.id = 0x7fffffffu;
  bad.overrides.push_back(o);
  REQUIRE(params_from_schema(bad, p, error));
  Plan refused;
  CHECK_FALSE(generate_plan(p, refused, error));
  CHECK(error.find("no street") != std::string::npos);
}

TEST_CASE("city plan: a park pin of None keeps the park rules off a block") {
  const Params base = make_params(k_golden_seed, 1200.0f);
  const Plan plain = make_plan(base);
  u32 park_block = k_no_id;
  for (const Block& b : plain.blocks) {
    if (b.park == ParkKind::District && park_block == k_no_id) park_block = b.id;
  }
  REQUIRE(park_block != k_no_id);
  IslandParams source = base.source;
  Override o;
  o.what = OverrideKind::Park;
  o.id = park_block;
  o.park = ParkKind::None;
  source.overrides.push_back(o);
  Params p;
  std::string error;
  REQUIRE(params_from_schema(source, p, error));
  const Plan pinned = make_plan(p);
  const u32 b = pinned.find_block(park_block);
  REQUIRE(b != k_no_id);
  CHECK(pinned.blocks[b].park == ParkKind::None);
  CHECK(pinned.blocks[b].lot_count > 0);
}

TEST_CASE("city plan: the plan file reads back to the same plan, and refuses a tampered one") {
  const engine::test::TempDir tmp("city_plan_file");
  const Plan& plan = small_plan();
  const std::string path = tmp.file("plan/plan.json");
  std::string error;
  REQUIRE_MESSAGE(write_plan_file(path, plan, &error), error);
  Plan back;
  REQUIRE_MESSAGE(read_plan_file(path, back, error), error);
  CHECK(hash_plan(back) == hash_plan(plan));
  CHECK(back.segments.size() == plan.segments.size());
  CHECK(back.tile_index.size() == plan.tile_index.size());
  // A lot moved by a centimetre no longer hashes to what the file says.
  PlanFile file;
  plan_to_schema(plan, file);
  file.lots[0].rect[0] += 1;
  CHECK_FALSE(plan_from_schema(file, back, error));
  CHECK(error.find("hash") != std::string::npos);
  // Another generator's plan is refused rather than trusted.
  plan_to_schema(plan, file);
  file.generator += 1;
  CHECK_FALSE(plan_from_schema(file, back, error));
  CHECK(error.find("generator") != std::string::npos);
}

// Hostile (T194, fuzzing-design.md's fourth list): the plan's hash is not a MAC, so a plan file a
// writer edits and rehashes is read as it says. A lot's district was an index nobody checked (a
// building read `districts[lot.district]`), and a park's block a name nobody resolved (its trees'
// seed read `blocks[0xFFFFFFFF]`). Before the mend the lot's plan below read back.
TEST_CASE("city plan hostile: a lot's district and a park's block must be the plan's own") {
  const Plan& plan = small_plan();
  REQUIRE_FALSE(plan.lots.empty());
  Plan far = plan;
  far.lots[0].district = 60'000;
  PlanFile file;
  plan_to_schema(far, file);  // carries `far`'s own hash: the rehash a writer would make
  Plan back;
  std::string error;
  CHECK_FALSE(plan_from_schema(file, back, error));
  CHECK(error.find("names district 60000 of the plan's") != std::string::npos);

  if (plan.parks.empty()) return;
  plan_to_schema(plan, file);
  file.parks[0].block = 0xFFFF'FFF0u;  // no block of the plan's
  CHECK_FALSE(plan_from_schema(file, back, error));
  CHECK(error.find("a park names a block or a lot") != std::string::npos);
}

// Hostile (T198, fuzzing-design.md's fifth list): every length the plan keeps is an i32 of
// centimetres, and `to_cm` casts to it unchecked. A tile_size held only from below took 2^30 m to
// 2^30 * 100 = 25 * 2^32 cm, which is 0 in an i32 (the arithmetic below, as the cast made it), and
// every tile lookup then divided by it; a NaN greenbelt passed `< 0`. Before the mend each of
// these read as a valid island.
TEST_CASE("city params hostile: a length past 100 km is refused before it becomes centimetres") {
  const f64 cm = static_cast<f64>(1u << 30) * 100.0;
  CHECK(static_cast<i32>(static_cast<i64>(cm)) == 0);  // the tile the old cast made

  auto refused = [](IslandParams source, const char* what) {
    Params p;
    std::string error;
    INFO(what);
    CHECK_FALSE(params_from_schema(source, p, error));
    CHECK_MESSAGE(error.find("100 km") != std::string::npos, error);
  };
  IslandParams source = default_island_params();
  source.tile_size = static_cast<f32>(1u << 30);
  refused(source, "tile_size 2^30 m");
  source = default_island_params();
  source.greenbelt = std::numeric_limits<f32>::quiet_NaN();
  refused(source, "a NaN greenbelt");
  source = default_island_params();
  source.district_size = 1.0e9f;  // finite, so `positive` let it by; 10^11 cm is no i32
  refused(source, "district_size 10^9 m");
  source = default_island_params();
  source.coastline = {Vec2{0.0f, 0.0f}, Vec2{1000.0f, 0.0f}, Vec2{0.0f, 1.0e30f}};
  refused(source, "a coastline point at 10^30 m");
  source = default_island_params();
  if (source.styles.empty()) source.styles.push_back(DistrictStyle{});
  source.styles[0].block_max = std::numeric_limits<f32>::infinity();
  refused(source, "an infinite block_max");
}

// Hostile (P73): a district's size was asked only to be positive, and 0.004 m is positive and 0 cm.
// The plan divides the city's area by the size's square, so making that island ended the process.
// The least size that is something, 1 cm, makes a plan: every block of the city its own district.
TEST_CASE("city params hostile: a district size that rounds to nothing is refused") {
  IslandParams source = default_island_params();
  source.radius = 900.0f;
  source.district_size = 0.004f;
  Params p;
  std::string error;
  CHECK_FALSE(params_from_schema(source, p, error));
  CHECK(error ==
        "district_size of 0.004 m rounds to zero centimetres, and at least one is needed");

  source.district_size = 0.0051f;
  REQUIRE_MESSAGE(params_from_schema(source, p, error), error);
  CHECK(p.district_size_cm == 1);
  Plan plan;
  REQUIRE_MESSAGE(generate_plan(p, plan, error), error);
  CHECK(plan.districts.size() > small_plan().districts.size());
}

// Hostile (P73): the walk to a park was the one length of the island asked only to be positive, so
// 2^30 m became 0 cm by the arithmetic above: the longest walk allowed no walk at all, and lot after
// lot was given over to pocket parks.
TEST_CASE("city params hostile: a walk to a park past 100 km is refused") {
  IslandParams source = default_island_params();
  Params p;
  std::string error;
  source.parks.walk_distance = 100'000.0f;
  CHECK_MESSAGE(params_from_schema(source, p, error), error);
  CHECK(p.walk_distance_cm == 10'000'000);
  source.parks.walk_distance = 100'001.0f;
  CHECK_FALSE(params_from_schema(source, p, error));
  CHECK(error == "parks: walk_distance of 100001 m is longer than 100 km");
  source.parks.walk_distance = static_cast<f32>(1u << 30);
  CHECK_FALSE(params_from_schema(source, p, error));
}

// Every length and area of the building rules, by the name the schema gives it: its numbers but the
// counts and the one fraction, so a length added to the rules is asked for here without a line.
template <class Fn>
void each_rule(Fn&& fn) {
  const JsonValue rules = schema::to_json(default_building_rules());
  u32 lengths = 0;
  for (const auto [name, value] : rules.as_object()) {
    f64 number = 0.0;
    if (!value.get_f64(number) || name == "stair_separation" || name == "two_stair_floors" ||
        name == "elevator_floors" || name == "units_per_elevator" ||
        name == "workplaces_per_elevator")
      continue;
    ++lengths;
    fn(std::string(name), name.ends_with("_area"));
  }
  CHECK(lengths == 32);  // 28 lengths and 4 areas
}

// The default island with one building rule set, and whether it is taken.
bool takes_rule(const std::string& name, f64 value, std::string& error) {
  JsonValue one = JsonValue::object();
  one.set(name, JsonValue(value));
  IslandParams source = default_island_params();
  schema::ReadContext ctx;
  REQUIRE(schema::from_json(source.building, one, ctx));
  Params p;
  error.clear();
  return params_from_schema(source, p, error);
}

// Hostile (P28): a rule was asked only to be positive, and 0.004 m is positive and 0 cm. The point
// tower's core divided by the elevator's width and a house's rooms by its largest span, so the
// first building of either ended the process; a workplace's area did the same to its floor. Before
// the mend each of these read as a valid island.
TEST_CASE("city params hostile: a building rule that rounds to nothing is refused by name") {
  std::string error;
  each_rule([&](const std::string& name, bool area) {
    CHECK_MESSAGE(!takes_rule(name, area ? 0.00004 : 0.004, error), name);
    CHECK(error ==
          "building: " + name +
              (area ? " rounds to zero square centimetres" : " rounds to zero centimetres"));
    if (name == "elevator_width" || name == "max_span_house" || name == "office_area")
      MESSAGE(error);
    CHECK_MESSAGE(!takes_rule(name, 0.0, error), name);
    CHECK(error == "building: " + name + " must be positive");
  });
  // The least that is something: a centimetre, which half of one rounds up to.
  CHECK_MESSAGE(takes_rule("elevator_width", 0.0051, error), error);
  CHECK_MESSAGE(takes_rule("office_area", 0.0001, error), error);
  // A house's span has a floor above that (P73): a bedroom's least width.
  CHECK_MESSAGE(takes_rule("max_span_house", 2.6, error), error);
  CHECK(!takes_rule("max_span_house", 2.59, error));
  CHECK(error ==
        "building: max_span_house of 2.59 m is shorter than a bedroom's least width, 2.60 m");
}

// Hostile (P28): nor was a rule asked to be short. A floor 1,100 km high is 1.1 x 10^8 cm, and with
// the lowest riser and the deepest tread a tower's limits may give, its stair is the count below,
// which was cast to an `i32`. The top is the one the tower's limits have, 100 km, and 10^10 m2 for
// an area; at it the same stair is under a tenth of what an `i32` holds.
TEST_CASE("city params hostile: a building rule past 100 km is refused by name") {
  const auto stair_cm = [](i64 floor_cm) {
    const i64 risers = floor_cm * 100 / 500;  // 0.05 m, in tenths of a millimetre
    return (risers / 2 - 1) * 20'000 / 100;   // treads of 2 m
  };
  CHECK(stair_cm(110'000'000) > std::numeric_limits<i32>::max());
  CHECK(stair_cm(10'000'000) < std::numeric_limits<i32>::max() / 10);

  std::string error;
  CHECK(!takes_rule("floor_height", 1.1e6, error));
  CHECK(error == "building: floor_height is longer than 100 km");
  MESSAGE(error);
  each_rule([&](const std::string& name, bool area) {
    const std::string past = area ? " is larger than 10^10 m2" : " is longer than 100 km";
    for (const f64 value : {area ? 1.001e10 : 100'001.0, 1.0e30}) {
      CHECK_MESSAGE(!takes_rule(name, value, error), name);
      CHECK(error == "building: " + name + past);
    }
  });
  MESSAGE(error);
  CHECK_MESSAGE(takes_rule("floor_height", 100'000.0, error), error);
  CHECK_MESSAGE(takes_rule("civic_area", 1.0e10, error), error);
  // What no file can write and a caller can set.
  for (const f32 value :
       {std::numeric_limits<f32>::infinity(), std::numeric_limits<f32>::quiet_NaN()}) {
    IslandParams source = default_island_params();
    source.building.max_span_house = value;
    Params p;
    CHECK(!params_from_schema(source, p, error));
    CHECK_MESSAGE(error.find("building: max_span_house") == 0, error);
  }
}

// Hostile (P73): a wall's thickness and an opening's width, sill and head are kept in 16 bits of
// centimetres, and a rule past 655.35 m was cast to them unchecked: an `exterior_wall` of 700 m was
// recorded as 4,464 cm. Each rule that reaches one is refused past what the record holds, and at it
// the record says what the rule said.
TEST_CASE("city params hostile: a wall's or an opening's length past its record is refused") {
  CHECK(static_cast<u16>(70'000) == 4'464);  // the wall the old cast made
  std::string error;
  for (const char* name :
       {"exterior_wall", "core_wall", "party_wall", "partition", "door_width", "entrance_width",
        "loading_width", "window_width", "window_sill", "window_head"}) {
    CHECK_MESSAGE(!takes_rule(name, 655.36, error), std::string(name));
    CHECK(error == "building: " + std::string(name) +
                       " of 655.36 m is longer than 655.35 m, the most a wall's record holds");
    // A sill at the limit has no head above it to go with: it is taken a centimetre under, below.
    if (std::string(name) != "window_sill")
      CHECK_MESSAGE(takes_rule(name, 655.35, error), error);
  }
  // A length no wall's record holds is not held to it.
  CHECK_MESSAGE(takes_rule("max_travel", 700.0, error), error);

  IslandParams source = default_island_params();
  source.radius = 900.0f;
  source.building.exterior_wall = 655.35f;
  source.building.window_sill = 655.34f;
  source.building.window_head = 655.35f;
  Params p;
  REQUIRE_MESSAGE(params_from_schema(source, p, error), error);
  Plan plan;
  REQUIRE_MESSAGE(generate_plan(p, plan, error), error);
  Vector<u32> lots;
  choose_yield_lots(plan, 1, lots);
  REQUIRE(lots.size() == 1);
  Building b;
  REQUIRE_MESSAGE(Grammar(plan).generate(lots[0], Stage::Rooms, b, &error), error);
  u32 walls = 0, windows = 0;
  for (const Wall& w : b.walls) {
    if (w.kind != WallKind::Exterior) continue;
    ++walls;
    CHECK(w.thickness_cm == 65'535);
  }
  for (const Opening& o : b.openings) {
    if (o.kind != OpeningKind::Window) continue;
    ++windows;
    CHECK(o.sill_cm == 65'534);
    CHECK(o.head_cm == 65'535);
  }
  CHECK(walls > 0);
  CHECK(windows > 0);
}

// Hostile (P73): a span of a centimetre was taken and cut a house into about a thousand columns of
// rooms. A house asks its width to take one bedroom and cuts it into columns no wider than the
// span, so under a bedroom's least width no house could pass, whatever its lot.
TEST_CASE("city params hostile: a house's span under a bedroom's least width is refused") {
  std::string error;
  CHECK_MESSAGE(takes_rule("max_span_house", 2.6, error), error);
  CHECK(!takes_rule("max_span_house", 2.59, error));
  CHECK(error ==
        "building: max_span_house of 2.59 m is shorter than a bedroom's least width, 2.60 m");
  CHECK(!takes_rule("max_span_house", 0.0051, error));

  // The bound is the island's own bedroom, not the default's.
  IslandParams source = default_island_params();
  source.building.max_span_house = 2.6f;
  for (RoomMinimum& m : source.building.minimums) {
    if (m.kind == SpaceKind::Bedroom) m.width = 2.7f;
  }
  Params p;
  CHECK(!params_from_schema(source, p, error));
}

// Hostile (P28): inside the range a module can still be too long for its island. One of 100 km took
// an axis' arterials to one line, and the central park's size divided by the superblocks' mean
// area, none. Before the mend making this plan ended the process.
TEST_CASE("city plan hostile: a module that leaves the island no block is refused") {
  IslandParams source = default_island_params();
  source.building.module = 100'000.0f;
  Params p;
  std::string error;
  REQUIRE_MESSAGE(params_from_schema(source, p, error), error);
  Plan plan;
  CHECK(!generate_plan(p, plan, error));
  CHECK(error ==
        "building: module snaps the arterials of an axis to one line, so the island has no block");
  MESSAGE(error);
}

// Hostile (P28): a room's least size is a length of the rules too. One that rounded to nothing was
// kept as a room with no least size. A side that is nothing, no number or without end is refused as
// a side, not as a depth below its width.
TEST_CASE("city params hostile: a room's least size is held to the same range") {
  const f32 k_nan = std::numeric_limits<f32>::quiet_NaN();
  const f32 k_inf = std::numeric_limits<f32>::infinity();
  struct Bad {
    f32 width, depth;
    const char* what;
  };
  for (const Bad& bad :
       {Bad{0.004f, 3.0f, "rounds to zero centimetres"}, Bad{3.0f, 1.0e6f, "is longer than 100 km"},
        Bad{3.0f, k_nan, "must be positive"}, Bad{k_nan, 3.0f, "must be positive"},
        Bad{0.0f, 3.0f, "must be positive"}, Bad{3.0f, 0.0f, "must be positive"},
        Bad{k_inf, 3.0f, "is longer than 100 km"}, Bad{3.0f, k_inf, "is longer than 100 km"}}) {
    IslandParams source = default_island_params();
    for (RoomMinimum& m : source.building.minimums) {
      if (m.kind != SpaceKind::Bedroom) continue;
      m.width = bad.width;
      m.depth = bad.depth;
    }
    Params p;
    std::string error;
    CHECK(!params_from_schema(source, p, error));
    CHECK(error == std::string("building.minimums[bedroom]: a side ") + bad.what);
  }
}

// Hostile (T198): a plan's rectangles were never ranged and its tile index was built, one entry a
// tile each lot touches, before the hash was checked and with no count. Every lot of the small
// island stretched over +/-2^24 cm on its 64 m tiles asks for the count below, about 2.8 x 10^7
// entries a lot and past 10^9 for the plan (16 bytes each): proven by that arithmetic, never by
// building it. A lot at 2^30 cm, past the plan's reach, and a block naming a district the plan
// lacks are refused as well. Before the mend each file below read back (its hash is its own).
TEST_CASE("city plan hostile: rectangles stay in the plan's reach and the tile index is counted") {
  const Plan& plan = small_plan();
  REQUIRE(plan.lots.size() >= 16);
  const i64 t = plan.params.tile_cm;
  auto floor_div = [](i64 a, i64 b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0))); };
  const i64 side = floor_div(1 << 24, t) - floor_div(-(1 << 24), t) + 1;
  const u64 asked = static_cast<u64>(side * side) * plan.lots.size();
  CHECK(asked > (u64{1} << 28));

  Plan wide = plan;
  for (Lot& l : wide.lots)
    l.rect = Rect{-(1 << 24), -(1 << 24), 1 << 24, 1 << 24};
  PlanFile file;
  plan_to_schema(wide, file);  // `wide`'s own hash
  Plan back;
  std::string error;
  CHECK_FALSE(plan_from_schema(file, back, error));
  CHECK(error.find("tiles together") != std::string::npos);

  Plan far = plan;
  far.lots[0].rect.x1 = 1 << 30;
  plan_to_schema(far, file);
  CHECK_FALSE(plan_from_schema(file, back, error));
  CHECK(error.find("outside the plan's reach") != std::string::npos);

  plan_to_schema(plan, file);
  REQUIRE_FALSE(file.blocks.empty());
  file.blocks[0].district = 60'000;
  CHECK_FALSE(plan_from_schema(file, back, error));
  CHECK(error.find("names a district the plan lacks") != std::string::npos);

  plan_to_schema(plan, file);  // and the honest plan still reads back whole
  REQUIRE_MESSAGE(plan_from_schema(file, back, error), error);
  CHECK(back.tile_index.size() == plan.tile_index.size());
}

TEST_CASE("city plan: the key is the parameters' and not their spelling") {
  // A file that leaves the tables empty and one that spells the defaults out are one island.
  IslandParams sparse;
  sparse.format = "engine.city-params.v1";
  sparse.name = "island";
  Params a, b;
  std::string error;
  REQUIRE_MESSAGE(params_from_schema(sparse, a, error), error);
  REQUIRE_MESSAGE(params_from_schema(default_island_params(), b, error), error);
  CHECK(plan_key(a.source) == plan_key(b.source));
  // A changed number is a changed key, and the cache directory follows it.
  IslandParams other = default_island_params();
  other.radius = 2100.0f;
  Params c;
  REQUIRE(params_from_schema(other, c, error));
  CHECK(plan_key(c.source) != plan_key(b.source));
  CHECK(plan_cache_dir("ddc", plan_key(b.source)).find("ddc/city/") == 0);
}

// The keys of the default island at five seeds, from before the building rules had a field for a
// point tower's limits. Fails when a member nobody set reaches the key.
// PIN-OWED(P26): k_generator_version went from 1 to 2 and the key holds it, so these are version
// 1's values; take the new ones from this case's "seed" lines.
TEST_CASE("city plan: a field of the building rules that nobody set does not move the key") {
  struct Kept {
    u64 seed, key;
  };
  for (const Kept& k : {Kept{1, 0x9aead1ec5dfd0ef6ull}, Kept{2, 0xc7006c8a187a8972ull},
                        Kept{7, 0x66767ab8f9991e56ull}, Kept{64, 0x3a1d16e10ef6ae21ull},
                        Kept{2026, 0xf29bbcaf8f017946ull}}) {
    IslandParams source = default_island_params();
    source.seed = k.seed;
    Params p;
    std::string error;
    REQUIRE_MESSAGE(params_from_schema(source, p, error), error);
    // The members are there and unset, so there is something to leave out.
    const JsonValue whole = schema::to_json(p.source);
    const JsonValue* building = whole.find("building");
    REQUIRE(building != nullptr);
    for (const char* member : {"tower", "tower_example"}) {
      REQUIRE(building->find(member) != nullptr);
      CHECK(building->find(member)->is_null());
    }
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx",
                  static_cast<unsigned long long>(plan_key(p.source)));
    MESSAGE("seed " << k.seed << " key " << std::string(text));
    CHECK(plan_key(p.source) == k.key);
  }
}

// The same one level down: a set of limits is hashed as the limits it gives, so a limit the type
// gains later moves no key of a set that does not give it. Written out here from the figures alone.
TEST_CASE("city plan: a limit a set leaves out does not move the key") {
  IslandParams source = default_island_params();
  source.building.tower = PointTowerLimits{};
  source.building.tower->riser_max = 0.1875f;  // figures an f32 holds exactly
  source.building.tower->tread_min = 0.25f;
  source.building.tower->flight_width = 1.5f;
  JsonValue whole = schema::to_json(source);
  JsonValue rules = JsonValue::object();
  for (const auto [name, member] : whole.find("building")->as_object()) {
    if (name != "tower" && name != "tower_example") rules.set(name, member);
    if (name != "tower") continue;
    JsonValue tower = JsonValue::object();
    tower.set("riser_max", JsonValue(0.1875));
    tower.set("tread_min", JsonValue(0.25));
    tower.set("flight_width", JsonValue(1.5));
    rules.set(name, tower);
  }
  *whole.find("building") = rules;
  const std::string text = write_json(whole);
  CHECK(text.find("null") == std::string::npos);
  CHECK(plan_key(source) ==
        hash_combine(hash_bytes(text.data(), text.size()), k_generator_version));
}

// Fails when leaving out what is unset swallows a member that was set.
TEST_CASE("city plan: setting the limits, any one of them, or an example's name moves the key") {
  const IslandParams plain = default_island_params();
  const u64 bare = plan_key(plain);
  IslandParams set = plain;
  set.building.tower_example = "england";
  const u64 england = plan_key(set);
  CHECK(england != bare);
  set.building.tower_example = "new_york_city";
  CHECK(plan_key(set) != bare);
  CHECK(plan_key(set) != england);
  // The limits, given as an empty set and then each limit by itself.
  set = plain;
  set.building.tower = PointTowerLimits{};
  const u64 empty = plan_key(set);
  CHECK(empty != bare);
  Vector<u64> seen;
  const JsonValue limits = schema::to_json(PointTowerLimits{});
  for (const auto [name, unset] : limits.as_object()) {
    JsonValue one = JsonValue::object();
    one.set(name, JsonValue(u64{0}));  // zero is set, too
    schema::ReadContext ctx;
    REQUIRE(schema::from_json(*set.building.tower, one, ctx));
    const u64 key = plan_key(set);
    CHECK_MESSAGE(key != bare, name);
    CHECK_MESSAGE(key != empty, name);
    for (const u64 other : seen)
      CHECK_MESSAGE(key != other, name);
    seen.push_back(key);
    set.building.tower = PointTowerLimits{};
  }
  CHECK(seen.size() >= 14);
  // The key a plan carries covers an example's figures and not its name alone.
  set = plain;
  set.building.tower_example = "new_york_city";
  Params p;
  std::string error;
  REQUIRE_MESSAGE(params_from_schema(set, p, error), error);
  CHECK(p.source.building.tower.has_value());
  CHECK(plan_key(p.source) != plan_key(set));
}

TEST_CASE("city params: out-of-range parameters are refused with a sentence naming them") {
  IslandParams p = default_island_params();
  Params out;
  std::string error;
  p.radius = 10.0f;
  CHECK_FALSE(params_from_schema(p, out, error));
  CHECK(error.find("radius") != std::string::npos);
  p = default_island_params();
  p.styles.push_back(default_style(DistrictKind::Downtown));
  CHECK_FALSE(params_from_schema(p, out, error));
  CHECK(error.find("styles") != std::string::npos);
  p = default_island_params();
  p.styles[0].floors_max = 0;
  CHECK_FALSE(params_from_schema(p, out, error));
  p = default_island_params();
  p.building.unit_depth_max = 1.0f;
  CHECK_FALSE(params_from_schema(p, out, error));
  CHECK(error.find("building") != std::string::npos);
  // And the defaults, written and read, are the defaults.
  const engine::test::TempDir tmp("city_params");
  REQUIRE(write_params_file(tmp.file("params.json"), default_island_params(), &error));
  Params read;
  REQUIRE_MESSAGE(read_params_file(tmp.file("params.json"), read, error), error);
  Params direct;
  REQUIRE(params_from_schema(default_island_params(), direct, error));
  CHECK(plan_key(read.source) == plan_key(direct.source));
  CHECK(count_if_lots(small_plan(), [](const Lot& l) { return l.use == LotUse::Building; }) > 0);
}
