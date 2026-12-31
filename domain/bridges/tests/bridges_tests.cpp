// The footbridge solver (docs/subsystems/bridges.md): the form rule at each form's smallest and
// largest crossing, every member seated, nothing in the channel below bankfull but a pier or a
// stone, the freeboard, closed outward-wound solids, the generator's tiles against its whole read,
// the approaches and the footprint, and the bytes pinned.

#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/bridges/bridges.h>
#include <domain/materials/materials.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>

using namespace engine;
using namespace engine::bridges;

namespace {

// A stream `width` wide between banks `depth` over its bed, the bed a V from bank to bank, the
// ground beyond the banks rising `rise` per thousand away from the stream (a valley's side) on the
// far side and level on the near one; the water at half the depth.
Crossing stream(i32 width, i32 depth, u32 d84 = 0, i32 rise = 0, i64 x = 0, i64 z = 0) {
  Crossing c;
  c.route = 0;
  c.line = 1;
  c.station = 40;
  c.x_mm = x;
  c.z_mm = z;
  c.dir_x = 6000;
  c.dir_z = 8000;
  c.width_mm = static_cast<u32>(width);
  c.bed_mm = 1000;
  c.water_mm = 1000 + depth / 2;
  c.d84_mm = d84;
  c.tread_mm = 600;
  c.profile_step_mm = 250;
  const i32 reach = width / 2 + 6000;
  const i32 n = reach / 250 * 2 + 1;
  for (i32 i = 0; i < n; ++i) {
    const i64 px = static_cast<i64>(i - n / 2) * 250;
    const i64 ax = px < 0 ? -px : px;
    i64 y = 0;
    if (2 * ax < width)
      y = static_cast<i64>(depth) * (2 * ax) / width;
    else
      y = depth + (px > 0 ? static_cast<i64>(rise) * (ax - width / 2) / 1000 : 0);
    c.profile_mm.push_back(c.bed_mm + y);
  }
  return c;
}

BridgePlan solved(const Crossing& c) {
  BridgePlan p;
  std::string why;
  REQUIRE_MESSAGE(plan_bridge(c, crossing_seed(7, c), p, why), why);
  return p;
}

bool overlaps(i32 a0, i32 a1, i32 b0, i32 b1) { return a0 < b1 && b0 < a1; }

// What a member carries on: its top, or a hewn log's flat.
i32 top_of(const Member& m) { return m.hewn > 0 ? m.hewn : m.y1; }

// Every member rests on the member it names, or on (in) the ground; a member that spans (a slab, a
// log, a stringer) has a support under each of its ends.
void check_seated(const Crossing& c, const BridgePlan& p) {
  for (u32 i = 0; i < p.members.size(); ++i) {
    const Member& m = p.members[i];
    CAPTURE(i);
    CAPTURE(static_cast<u32>(m.kind));
    if (m.support < 0) {
      i64 lowest = profile_at(c, m.x0);
      for (i32 x = m.x0; x <= m.x1; x += 50)
        lowest = std::min(lowest, profile_at(c, x));
      CHECK(c.bed_mm + m.y0 <= lowest);
    } else {
      REQUIRE(static_cast<u32>(m.support) < i);
      const Member& s = p.members[static_cast<u32>(m.support)];
      CHECK(top_of(s) == m.y0);
      CHECK(overlaps(m.x0, m.x1, s.x0, s.x1));
      CHECK(overlaps(m.z0, m.z1, s.z0, s.z1));
    }
    if (m.kind == MemberKind::slab || m.kind == MemberKind::log || m.kind == MemberKind::stringer) {
      const i32 quarter = (m.x1 - m.x0) / 4;
      bool low = false, high = false;
      for (const Member& s : p.members) {
        if (top_of(s) != m.y0 || !overlaps(m.z0, m.z1, s.z0, s.z1)) continue;
        low = low || overlaps(m.x0, m.x0 + quarter, s.x0, s.x1);
        high = high || overlaps(m.x1 - quarter, m.x1, s.x0, s.x1);
      }
      CHECK(low);
      CHECK(high);
    }
  }
}

// Nothing in the channel below the bankfull level but a pier or a stepping stone, and no abutment
// or sill inside the bankfull width.
void check_channel(const Crossing& c, const BridgePlan& p) {
  const i32 half = static_cast<i32>(c.width_mm) / 2;
  for (const Member& m : p.members) {
    if (m.kind == MemberKind::pier || m.kind == MemberKind::stone) continue;
    CAPTURE(static_cast<u32>(m.kind));
    if (m.kind == MemberKind::abutment || m.kind == MemberKind::sill) {
      CHECK((m.x1 <= -half || m.x0 >= half));
    } else if (overlaps(m.x0, m.x1, -half, half)) {
      CHECK(m.y0 >= p.bankfull);
    }
  }
}

u64 plan_hash(const BridgePlan& p) {
  u64 h = hash_combine(static_cast<u64>(p.form), static_cast<u64>(p.deck));
  for (const Member& m : p.members) {
    const i64 v[9] = {m.x0, m.x1, m.y0, m.y1, m.z0, m.z1, m.support, m.hewn, m.seed};
    h = hash_combine(h, hash_bytes(v, sizeof(v)));
  }
  return h;
}

u64 mesh_hash(const MeshPart (&parts)[k_materials]) {
  u64 h = 0;
  for (const MeshPart& part : parts) {
    h = hash_combine(h, hash_bytes(part.positions.data(), part.positions.size() * sizeof(Vec3)));
    h = hash_combine(h, hash_bytes(part.normals.data(), part.normals.size() * sizeof(Vec3)));
    h = hash_combine(h, hash_bytes(part.uvs.data(), part.uvs.size() * sizeof(Vec2)));
    h = hash_combine(h, hash_bytes(part.indices.data(), part.indices.size() * sizeof(u32)));
  }
  return h;
}

Bridge recipe(const Crossing& c) {
  Bridge b;
  b.crossing = c;
  b.seed = crossing_seed(7, c);
  return b;
}

}  // namespace

TEST_CASE("bridges: the form rule at the smallest and the largest crossing of each form") {
  // Stepping stones: up to 500 mm deep and 4 m wide.
  CHECK(choose_form(stream(300, 300)) == BridgeForm::stones);
  CHECK(choose_form(stream(4000, 500)) == BridgeForm::stones);
  CHECK(choose_form(stream(4000, 501)) != BridgeForm::stones);
  CHECK(choose_form(stream(4002, 400)) != BridgeForm::stones);
  // A clapper where the bed is boulders, up to 8 m.
  CHECK(choose_form(stream(4002, 400, 256)) == BridgeForm::clapper);
  CHECK(choose_form(stream(1500, 800, 256)) == BridgeForm::clapper);
  CHECK(choose_form(stream(8000, 900, 400)) == BridgeForm::clapper);
  CHECK(choose_form(stream(8002, 900, 400)) == BridgeForm::stringers);
  CHECK(choose_form(stream(4002, 400, 255)) == BridgeForm::log);
  // A foot log to a 5 m span (the bankfull width and the setbacks), stringers to 9 m, a ford past.
  CHECK(choose_form(stream(600, 700)) == BridgeForm::log);
  CHECK(choose_form(stream(4200, 700)) == BridgeForm::log);
  CHECK(choose_form(stream(4202, 700)) == BridgeForm::stringers);
  CHECK(choose_form(stream(8200, 900)) == BridgeForm::stringers);
  CHECK(choose_form(stream(8202, 900)) == BridgeForm::none);
  BridgePlan none = solved(stream(12000, 1200));
  CHECK(none.form == BridgeForm::none);
  CHECK(none.members.empty());
}

// P70: the logs' diameter is the handbook's table (footbridges.md, "The stringers' diameter by
// span"), its four rows and straight between them, at the span between the sills' middles, which is
// that page's choice and not the handbook's word. Between the last two rows:
//   9.0 m: 350 + 50 * (9000 - 8000) / (9750 - 8000) = 350 + 28.57 = 379 mm
//   9.3 m: 350 + 50 * (9300 - 8000) / (9750 - 8000) = 350 + 37.14 = 387 mm
// One straight line from 250 mm at 5 m to 400 mm at 10 m, the rule before it, gives 250, 301, 340,
// 370 and 379 mm at 5.0, 6.7, 8.0, 9.0 and 9.3 m: right at the first and wrong at the other four.
TEST_CASE("bridges: the stringers' diameter is the handbook's table read straight between rows") {
  CHECK(stringer_diameter_mm(5000) == 250);
  CHECK(stringer_diameter_mm(6700) == 300);
  CHECK(stringer_diameter_mm(8000) == 350);
  CHECK(stringer_diameter_mm(9000) == 379);
  // Straight inside the first and the last pair of rows too: the shortest stringers built, 250 +
  // 50 * 300 / 1700 = 258.82, and the pinned crossing's, 350 + 50 * 100 / 1750 = 352.86.
  CHECK(stringer_diameter_mm(5300) == 259);
  CHECK(stringer_diameter_mm(8100) == 353);
  // Held at both ends.
  CHECK(stringer_diameter_mm(4000) == 250);
  CHECK(stringer_diameter_mm(9750) == 400);
  CHECK(stringer_diameter_mm(12000) == 400);
  // And in a solved bridge, whose sills' middles stand 1100 mm further apart than the stream is
  // wide (a 400 mm setback and half a 300 mm sill each side). The last is the widest stream
  // stringers cross: a clear span of 9 m, 9.3 m between the sills' middles. A span of 5.0 m is a
  // foot log's, so no plan reaches the first row.
  struct Planned {
    i32 width, span, diameter;
  };
  const Planned planned[] = {
      {5600, 6700, 300}, {6900, 8000, 350}, {7900, 9000, 379}, {8200, 9300, 387}};
  for (const Planned& want : planned) {
    CAPTURE(want.width);
    const BridgePlan p = solved(stream(want.width, 900));
    REQUIRE(p.form == BridgeForm::stringers);
    CHECK(p.span + 300 == want.span);
    u32 stringers = 0;
    for (const Member& m : p.members) {
      if (m.kind != MemberKind::stringer) continue;
      CHECK(m.y1 - m.y0 == want.diameter);
      ++stringers;
    }
    CHECK(stringers == 2);
  }
}

// Hostile (T198, fuzzing-design.md's fifth list): a crossing is a writer's, and its heights were
// held only as water above bed. A clapper's water 10^9 mm over its bed stacks its piers from below
// the bed to the soffit above the water, 10^9 / 300 = 3.3 x 10^6 stones a pier (that arithmetic,
// never solved); 2^40 mm wraps in `water_mm - bed_mm`'s cast to i32, and a profile point far from
// the bed wraps in `ground_rel`'s. Before the mend each crossing below was in range.
TEST_CASE("bridges hostile: a crossing's heights stay within 100 m of its bed") {
  const Crossing honest = stream(1500, 800, 256);
  std::string why;
  REQUIRE_MESSAGE(crossing_in_range(honest, why), why);
  CHECK((honest.bed_mm + 1'000'000'000 - honest.bed_mm) / 300 > 3'000'000);

  Crossing c = honest;
  c.water_mm = c.bed_mm + 1'000'000'000;
  CHECK_FALSE(crossing_in_range(c, why));
  CHECK(why.find("water_mm") != std::string::npos);
  c.water_mm = c.bed_mm + (i64{1} << 40);
  CHECK_FALSE(crossing_in_range(c, why));
  c = honest;
  c.profile_mm[0] = c.bed_mm - 200'000;
  CHECK_FALSE(crossing_in_range(c, why));
  CHECK(why.find("profile_mm") != std::string::npos);
  c = honest;
  c.bed_mm = std::numeric_limits<i64>::min() / 2;
  c.water_mm = c.bed_mm + 500;
  CHECK_FALSE(crossing_in_range(c, why));
  BridgePlan p;
  CHECK_FALSE(plan_bridge(c, 7, p, why));
  CHECK(p.members.empty());
}

TEST_CASE(
    "bridges: every member is seated, the channel is clear and the deck keeps its freeboard") {
  // Each form at its smallest and its largest crossing, on level banks and with the far bank
  // rising 30 % from its edge (one seat higher than the other).
  const Crossing cases[] = {
      stream(300, 300),       stream(4000, 500),      stream(4000, 500, 0, 300),
      stream(4002, 400, 256), stream(8000, 900, 400), stream(8000, 900, 400, 300),
      stream(600, 700),       stream(4200, 700),      stream(4200, 700, 0, 300),
      stream(4202, 700),      stream(8200, 900),      stream(8200, 1500, 0, 300),
  };
  for (const Crossing& c : cases) {
    const BridgePlan p = solved(c);
    CAPTURE(c.width_mm);
    CAPTURE(static_cast<u32>(p.form));
    REQUIRE(!p.members.empty());
    check_seated(c, p);
    check_channel(c, p);
    const i32 depth = bankfull_depth_mm(c);
    if (p.form == BridgeForm::log || p.form == BridgeForm::stringers) {
      // A small bridge's underside 300 mm over the bank, a larger one's over the flood stage
      // (bankfull plus a bankfull depth, at least 300 mm); higher only where a sill's ground asks.
      const bool minor = p.form == BridgeForm::log || p.span <= k_minor_span_mm;
      const i32 over = minor ? p.bankfull + k_bank_clearance_mm
                             : p.bankfull + std::max(k_min_freeboard_mm, depth);
      CHECK(p.soffit >= over);
      bool sill_asks = false;
      for (const Member& m : p.members)
        if (m.kind == MemberKind::sill) {
          i32 g = static_cast<i32>(profile_at(c, m.x0) - c.bed_mm);
          for (i32 x = m.x0 - 300; x <= m.x1 + 300; x += 50)
            g = std::max(g, static_cast<i32>(profile_at(c, x) - c.bed_mm));
          sill_asks = sill_asks || p.soffit <= g + 200;
        }
      CHECK((p.soffit == over || sill_asks));
      CHECK(p.span >= static_cast<i32>(c.width_mm));
      CHECK(p.handrail == (p.form == BridgeForm::stringers && p.deck > k_rail_fall_mm));
    } else if (p.form == BridgeForm::clapper) {
      CHECK(p.soffit >= p.bankfull);
      CHECK(p.span >= static_cast<i32>(c.width_mm));
      for (const Member& m : p.members)
        if (m.kind == MemberKind::slab)
          CHECK(m.x1 - m.x0 <= k_clapper_max_slab_mm + k_clapper_pier_mm);
    } else {
      // A stone's top over the water, and the stones at most a stride apart.
      CHECK(p.deck == p.water + k_stone_rise_mm);
      for (u32 i = 1; i < p.members.size(); ++i)
        CHECK(p.members[i].x0 - p.members[i - 1].x1 <= k_stone_pitch_mm);
    }
  }
}

TEST_CASE("bridges: every member is a closed solid wound outward") {
  const Crossing cases[] = {stream(3000, 400), stream(6000, 800, 400), stream(3000, 800),
                            stream(7000, 900)};
  for (const Crossing& c : cases) {
    MeshPart parts[k_materials];
    BridgePlan plan;
    BridgeReport report;
    std::string error;
    REQUIRE_MESSAGE(solve_bridge(recipe(c), parts, plan, report, error), error);
    CAPTURE(static_cast<u32>(plan.form));
    f64 volume = 0, boxes = 0;
    for (const Member& m : plan.members)
      boxes += static_cast<f64>(m.x1 - m.x0) * (m.y1 - m.y0) * (m.z1 - m.z0) * 1e-9;
    for (const MeshPart& part : parts) {
      // Every directed edge between two positions is matched by its reverse: no hole, no
      // flipped face (a face wound the wrong way doubles its edges' direction).
      std::map<std::pair<std::array<f32, 3>, std::array<f32, 3>>, i32> edges;
      for (u32 t = 0; t < part.indices.size(); t += 3) {
        for (u32 e = 0; e < 3; ++e) {
          const Vec3 a = part.positions[part.indices[t + e]];
          const Vec3 b = part.positions[part.indices[t + (e + 1) % 3]];
          const std::array<f32, 3> ka{a.x, a.y, a.z}, kb{b.x, b.y, b.z};
          if (ka == kb) continue;
          if (ka < kb)
            ++edges[{ka, kb}];
          else
            --edges[{kb, ka}];
        }
        const Vec3 a = part.positions[part.indices[t]], b = part.positions[part.indices[t + 1]],
                   d = part.positions[part.indices[t + 2]];
        const auto w = [](f32 v) { return static_cast<f64>(v); };
        const f64 ax = w(a.x), ay = w(a.y), az = w(a.z), bx = w(b.x), by = w(b.y), bz = w(b.z);
        const f64 dx = w(d.x), dy = w(d.y), dz = w(d.z);
        volume +=
            (ax * (by * dz - bz * dy) - ay * (bx * dz - bz * dx) + az * (bx * dy - by * dx)) / 6.0;
      }
      u32 open = 0;
      for (const auto& [key, count] : edges)
        open += count != 0 ? 1u : 0u;
      CHECK(open == 0);
    }
    // Outward: the signed volume is positive and no more than the members' boxes (a rough stone
    // and a log fill less than theirs, a reversed solid would count negative).
    CHECK(volume > 0.5 * boxes);
    CHECK(volume <= boxes * 1.0001);
    CHECK(report.triangles == report.material_triangles[k_stone] +
                                  report.material_triangles[k_plank] +
                                  report.material_triangles[k_log]);
  }
}

TEST_CASE("bridges: the container is one mesh of three materials with a far form") {
  const Crossing c = stream(7000, 900);
  geometry::ClusterFileData data;
  BridgeReport report;
  std::string error;
  REQUIRE_MESSAGE(build_container(recipe(c), {}, {}, 0, data, report, error), error);
  CHECK(data.materials.size() == k_materials);
  CHECK(data.cluster_material.size() == data.mesh.mesh.clusters.size());
  bool worn[k_materials] = {};
  for (const u32 m : data.cluster_material) {
    REQUIRE(m < k_materials);
    worn[m] = true;
  }
  CHECK(worn[k_stone]);  // the abutments under the sills
  CHECK(worn[k_plank]);  // the deck and the rails
  CHECK(worn[k_log]);    // the stringers and the sills
  CHECK(report.root_triangles > 0);
  CHECK(report.root_triangles < report.triangles);
  CHECK(data.generator == "bridge");
  // A ford has nothing to build.
  geometry::ClusterFileData none;
  CHECK_FALSE(build_container(recipe(stream(12000, 1200)), {}, {}, 0, none, report, error));
}

TEST_CASE("bridges: each material names its role's set through the tile contract") {
  // Stand-in packs parsed from text (no pack on disk): the stone takes the layer's rock and falls
  // back to the generated granite, the sawn and the round timber their own roles, and a timber
  // role the pack lacks draws its constant (bridges.md, "The mesh").
  const auto set = [](const char* role, const char* file) {
    return std::string("\"") + role + R"(":{"tile_m":1,"normal_convention":"opengl","maps":{)" +
           R"("base_color":{"file":")" + file + R"(.png"},"normal":{"file":")" + file +
           R"(n.png"},"roughness":{"file":")" + file + R"(r.png"},"metallic":{"file":")" + file +
           R"(m.png"},"height":{"file":")" + file + R"(h.png"}}})";
  };
  const std::string head =
      R"({"format":"engine.materials.pack/1","name":"stand-in","version":"1","roles":{)";
  materials::Pack full, granite_only;
  std::string error;
  REQUIRE_MESSAGE(
      materials::parse_pack(head + set("rock/basalt", "b") + "," + set("rock/granite", "g") + "," +
                                set("wood/plank", "p") + "," + set("wood/log", "l") + "}}",
                            "C:/stand-in", full, error),
      error);
  REQUIRE(materials::parse_pack(head + set("rock/granite", "g") + "}}", "C:/stand-in", granite_only,
                                error));
  const auto image = [](const geometry::ClusterFileData& d, u8 m) -> std::string {
    const i32 k = d.materials[m].base_color_image;
    return k >= 0 ? d.image_paths[static_cast<u32>(k)] : std::string();
  };
  Bridge b = recipe(stream(7000, 900));  // stringers: stone, planks and logs
  b.stone_role = "rock/basalt";
  geometry::ClusterFileData data;
  BridgeReport report;
  REQUIRE_MESSAGE(
      build_container(b, assets::MeshGeneratorInputs{&full}, {}, 0, data, report, error), error);
  CHECK(image(data, k_stone) == "pack:b.png");
  CHECK(image(data, k_plank) == "pack:p.png");
  CHECK(image(data, k_log) == "pack:l.png");
  // The rock the pack lacks falls back to the granite; the timber it lacks keeps its colour.
  REQUIRE(
      build_container(b, assets::MeshGeneratorInputs{&granite_only}, {}, 0, data, report, error));
  CHECK(image(data, k_stone) == "pack:g.png");
  CHECK(image(data, k_plank).empty());
  CHECK(image(data, k_log).empty());
  CHECK(data.materials[k_plank].base_color.x != data.materials[k_log].base_color.x);
  // Stepping stones wear no timber, and name no timber image.
  REQUIRE(build_container(recipe(stream(2000, 300)), assets::MeshGeneratorInputs{&full}, {}, 0,
                          data, report, error));
  CHECK(image(data, k_stone) == "pack:g.png");
  CHECK(image(data, k_plank).empty());
  CHECK(image(data, k_log).empty());
}

TEST_CASE(
    "bridges: the generator's tiles are its whole read, and a bridge does not depend on its tile") {
  Layer layer;
  layer.seed = 11;
  layer.crossings.push_back(stream(3000, 800, 0, 0, 5000, 7000));
  layer.crossings.push_back(stream(6000, 900, 400, 0, -40000, 3000));
  layer.crossings.push_back(stream(12000, 1200, 0, 0, 70000, -9000));  // a ford: nothing
  const scene_gen::PlacementGeneratorDesc* desc =
      scene_gen::GeneratorRegistry::global().find_placement("bridges");
  REQUIRE(desc != nullptr);
  CHECK(desc->tile_meshes);
  scene_gen::Context context;
  context.tile_size = 32.0f;
  context.ddc = "unused-ddc";
  void* state = nullptr;
  std::string error;
  REQUIRE_MESSAGE(desc->open(schema::to_json(layer), context, &state, &error), error);
  scene_gen::Placements whole;
  REQUIRE(desc->expand(state, context, whole, &error));
  CHECK(whole.instances.size() == 2);
  CHECK(whole.meshes.size() == 2);
  u32 found = 0;
  for (i32 tz = -2; tz <= 1; ++tz)
    for (i32 tx = -2; tx <= 3; ++tx) {
      scene_gen::Placements one;
      REQUIRE(desc->tile(state, {tx, tz}, context, one, &error));
      CHECK(desc->occupies(state, {tx, tz}) == (!one.instances.empty() || !one.shapes.empty()));
      for (u32 k = 0; k < one.instances.size(); ++k) {
        const scene_gen::Placement& p = one.instances[k];
        bool same = false;
        for (u32 w = 0; w < whole.instances.size(); ++w)
          if (whole.instances[w].id == p.id) {
            same = whole.meshes[whole.instances[w].mesh].recipe == one.meshes[p.mesh].recipe &&
                   whole.instances[w].position == p.position;
          }
        CHECK(same);
        ++found;
      }
    }
  CHECK(found == 2);
  desc->close(state);
  // The same crossing moved by 100 m is the same bridge, moved: its members do not read the tile.
  const Crossing a = stream(3000, 800, 0, 0, 5000, 7000);
  const Crossing b = stream(3000, 800, 0, 0, 105000, 7000);
  CHECK(plan_hash(solved(a)) == plan_hash(solved(b)));
}

namespace {
// The steps at one end of a plan: each a riser under the one before it (the deck first), the
// risers equal and at most `k_riser_mm`, each on the ground, and what is left under the last one's
// foot `approach_top`.
void check_steps(const BridgePlan& p, u32 end) {
  CAPTURE(end);
  i32 above = p.deck, rise = -1;
  u32 seen = 0;
  for (const Member& m : p.members) {
    if (m.kind != MemberKind::step || (end == 0) != (m.x1 <= p.x_start)) continue;
    CHECK(m.support == -1);
    CHECK(above - m.y1 <= k_riser_mm);
    if (rise >= 0) CHECK(above - m.y1 == rise);
    rise = above - m.y1;
    CHECK(m.x1 - m.x0 == k_step_going_mm);
    above = m.y1;
    ++seen;
  }
  CHECK(seen == p.steps[end]);
  CHECK(seen <= k_max_steps);
  if (seen > 0) CHECK(p.approach_top[end] == above - rise);
}
}  // namespace

TEST_CASE("bridges: a small bridge sits at its bank, reached by steps and no earthwork") {
  // G147's mound: a foot log over a 3 m brook 0.8 m deep stood with its walk 1.25 m over level
  // banks on two fill humps. At the bank (bridges.md, "The deck's height"): its underside 300 mm
  // over the bank and its walk at most that and the log over it; three or four steps an end, and
  // no fill.
  const Crossing c = stream(3000, 800, 0, 0, 2000, -3000);
  const BridgePlan p = solved(c);
  REQUIRE(p.form == BridgeForm::log);
  CHECK(p.soffit == p.bankfull + k_bank_clearance_mm);
  CHECK(p.deck - p.bankfull <= k_bank_clearance_mm + k_foot_log_mm);
  CHECK(p.steps[0] >= 1);
  CHECK(p.steps[1] >= 1);
  check_steps(p, 0);
  check_steps(p, 1);
  const Approach a = approach_of(c, p, 150);
  CHECK(a.step_mm == 0);
  CHECK(a.length_mm[0] == 0);
  CHECK(a.length_mm[1] == 0);
  Layer layer;
  layer.crossings.push_back(c);
  layer.seed = 7;
  CHECK(approach_edits_json(layer, 150).as_array().empty());
  // Stringers of a 5.4 m span sit at the bank too.
  const Crossing five = stream(4600, 700);
  const BridgePlan q = solved(five);
  REQUIRE(q.form == BridgeForm::stringers);
  REQUIRE(q.span <= k_minor_span_mm);
  CHECK(q.soffit == q.bankfull + k_bank_clearance_mm);
  check_steps(q, 0);
  check_steps(q, 1);
}

TEST_CASE("bridges: the approaches bring the tread up to the deck, and the footprint is its plan") {
  // Stringers over an 8.2 m river, past the minor span: the deck keeps the flood clearance, so four
  // steps an end and a fill past them to the tread.
  const Crossing c = stream(8200, 900, 0, 0, 2000, -3000);
  const BridgePlan p = solved(c);
  REQUIRE(p.form == BridgeForm::stringers);
  REQUIRE(p.span > k_minor_span_mm);
  CHECK(p.soffit >= p.bankfull + std::max(k_min_freeboard_mm, bankfull_depth_mm(c)));
  CHECK(p.steps[0] == k_max_steps);
  CHECK(p.steps[1] == k_max_steps);
  check_steps(p, 0);
  check_steps(p, 1);
  CHECK(p.approach_x[0] == p.x_start - static_cast<i32>(k_max_steps) * k_step_going_mm);
  const Approach a = approach_of(c, p, 150);
  CHECK(a.step_mm == 0);
  CHECK(a.length_mm[0] > 0);
  CHECK(a.length_mm[1] > 0);
  // At 15 %, the fill's top meets the ground where the approach ends and stands over it 100 mm
  // before: the run is the last step's foot over the bank over 0.15, to the 100 mm.
  const i64 top = c.bed_mm + p.approach_top[0];
  const i64 len = a.length_mm[0];
  CHECK(top - 150 * len / 1000 <= profile_at(c, p.approach_x[0] - len));
  CHECK(top - 150 * (len - 100) / 1000 > profile_at(c, p.approach_x[0] - (len - 100)));
  Layer layer;
  layer.crossings.push_back(c);
  layer.seed = 7;
  const JsonValue edits = approach_edits_json(layer, 150);
  REQUIRE(edits.as_array().size() == 2);
  const JsonValue& first = edits.as_array()[0];
  CHECK(first.find("mode")->as_string() == "Fill");
  // Its top where it starts is a riser under the last step: the walker steps up the stones.
  CHECK(first.find("points")->as_array()[0].as_array()[1].as_float() ==
        doctest::Approx(static_cast<f64>(top) / 1000.0).epsilon(1e-12));
  // The footprint is the plan, steps included.
  scene_gen::FootprintPoint corners[4];
  const scene_gen::Footprint shape = bridge_footprint(c, p, corners);
  CHECK(shape.covers_mm(c.x_mm, c.z_mm));
  i64 wx = 0, wz = 0;
  world_mm(c, p.approach_x[1] - 10, 0, wx, wz);
  CHECK(shape.covers_mm(wx, wz));
  world_mm(c, p.approach_x[1] + 20, 0, wx, wz);
  CHECK_FALSE(shape.covers_mm(wx, wz));
  // Stepping stones have no approach.
  const Crossing brook = stream(2000, 300);
  CHECK(approach_of(brook, solved(brook), 150).length_mm[0] == 0);
}

TEST_CASE(
    "bridges: a tile hands the plan of every bridge that reaches it, as the whole read does") {
  // Two bridges, one across a tile's corner so its plan reaches four tiles: a point of any tile is
  // under a deck by the tile's own shapes exactly when it is by the whole read's (scene_gen.md,
  // "The shapes a tile occupies"), so the sward keeps off a streamed tile's deck as off the whole
  // read's.
  Layer layer;
  layer.seed = 5;
  layer.crossings.push_back(stream(6000, 900, 0, 0, 32000, 32000));  // on four tiles' corner
  layer.crossings.push_back(stream(3000, 800, 0, 0, 5000, 7000));
  const scene_gen::PlacementGeneratorDesc* desc =
      scene_gen::GeneratorRegistry::global().find_placement("bridges");
  REQUIRE(desc != nullptr);
  REQUIRE(desc->plan_ground != nullptr);
  scene_gen::Context context;
  context.tile_size = 32.0f;
  context.ddc = "unused-ddc";
  void* state = nullptr;
  std::string error;
  REQUIRE_MESSAGE(desc->open(schema::to_json(layer), context, &state, &error), error);
  scene_gen::Placements whole;
  REQUIRE(desc->expand(state, context, whole, &error));
  REQUIRE(whole.shapes.size() == 2);
  scene_gen::Exclusion all;
  REQUIRE(all.add_footprints(whole.shapes.span(), &error));
  u32 covered = 0, points = 0;
  for (i32 tz = -1; tz <= 1; ++tz)
    for (i32 tx = -1; tx <= 1; ++tx) {
      scene_gen::Placements one;
      REQUIRE(desc->tile(state, {tx, tz}, context, one, &error));
      CHECK(desc->occupies(state, {tx, tz}) == (!one.instances.empty() || !one.shapes.empty()));
      scene_gen::Exclusion here;
      REQUIRE(here.add_footprints(one.shapes.span(), &error));
      // Every 250 mm of the tile within 12 m of either crossing.
      for (i64 z = tz * 32000; z < (tz + 1) * 32000; z += 250)
        for (i64 x = tx * 32000; x < (tx + 1) * 32000; x += 250) {
          bool near = false;
          for (const Crossing& c : layer.crossings)
            near = near || (std::max(x > c.x_mm ? x - c.x_mm : c.x_mm - x,
                                     z > c.z_mm ? z - c.z_mm : c.z_mm - z) < 12000);
          if (!near) continue;
          const scene_gen::Ground none;
          const bool whole_says = all.excluded_mm(none, x, z, scene_gen::k_exclude_footprints);
          CHECK(here.excluded_mm(none, x, z, scene_gen::k_exclude_footprints) == whole_says);
          covered += whole_says ? 1u : 0u;
          ++points;
        }
    }
  CHECK(covered > 100);  // the decks are there to be kept off
  CHECK(points > covered);
  // The hook hands each approach as a `Fill` edit of the ground, one per deck end over the ground.
  scene_gen::GroundPlan plan;
  REQUIRE_MESSAGE(desc->plan_ground(state, context, plan, &error), error);
  CHECK(plan.holes.empty());
  for (const scene::TerrainEdit& edit : plan.edits)
    CHECK(edit.mode == scene::TerrainEditMode::Fill);
  desc->close(state);
  // A grade out of range is refused when the entry is opened.
  layer.approach_grade_permille = 0;
  CHECK_FALSE(desc->open(schema::to_json(layer), context, &state, &error));
  CHECK(error.find("approach_grade_permille") != std::string::npos);
}

TEST_CASE("bridges: a tile is the same in every ring and the generator says so") {
  // T540 (bridges.md, "In a scene"): the world builds a tile again at a ring change where an entry
  // on it has no `representation` or answers the two rings differently. The answer must be one
  // number, and it is right only while a tile is the same in every ring, so both are held here.
  Layer layer;
  layer.seed = 5;
  layer.crossings.push_back(stream(6000, 900, 0, 0, 32000, 32000));  // on four tiles' corner
  layer.crossings.push_back(stream(3000, 800, 0, 0, 5000, 7000));
  const scene_gen::PlacementGeneratorDesc* desc =
      scene_gen::GeneratorRegistry::global().find_placement("bridges");
  REQUIRE(desc != nullptr);
  constexpr u32 k_rings = 3;
  scene::WorldRings rings;
  rings.tile_size = 32.0f;
  for (u32 r = 0; r < k_rings; ++r) {
    scene::WorldRing ring;
    ring.radius = 1.5f + 2.0f * static_cast<f32>(r);
    rings.rings.push_back(ring);
  }
  scene_gen::Context context;
  context.tile_size = 32.0f;
  context.ddc = "unused-ddc";
  context.world = &rings;
  void* state = nullptr;
  std::string error;
  REQUIRE_MESSAGE(desc->open(schema::to_json(layer), context, &state, &error), error);
  // The premise: a tile with a bridge of its own and the plan of another's to hand.
  scene_gen::Placements middle;
  REQUIRE(desc->tile(state, {0, 0}, context, middle, &error));
  REQUIRE(middle.instances.size() == 1);
  REQUIRE(middle.shapes.size() == 2);

  const auto same_shape = [](const scene_gen::Footprint& a, const scene_gen::Footprint& b) {
    if (a.x_mm != b.x_mm || a.z_mm != b.z_mm || a.radius != b.radius || a.shape != b.shape ||
        a.point_count != b.point_count)
      return false;
    for (u32 i = 0; i < a.point_count; ++i)
      if (a.points[i].x_mm != b.points[i].x_mm || a.points[i].z_mm != b.points[i].z_mm)
        return false;
    return true;
  };
  for (i32 tz = -1; tz <= 1; ++tz)
    for (i32 tx = -1; tx <= 1; ++tx) {
      CAPTURE(tx);
      CAPTURE(tz);
      context.ring = scene_gen::k_no_ring;
      scene_gen::Placements none;
      REQUIRE(desc->tile(state, {tx, tz}, context, none, &error));
      for (u32 r = 0; r < k_rings; ++r) {
        CAPTURE(r);
        context.ring = static_cast<u8>(r);
        scene_gen::Placements one;
        REQUIRE(desc->tile(state, {tx, tz}, context, one, &error));
        REQUIRE(one.instances.size() == none.instances.size());
        REQUIRE(one.meshes.size() == none.meshes.size());
        REQUIRE(one.shapes.size() == none.shapes.size());
        CHECK(one.kind == none.kind);
        for (u32 i = 0; i < one.instances.size(); ++i) {
          const scene_gen::Placement& a = one.instances[i];
          const scene_gen::Placement& b = none.instances[i];
          CHECK(a.id == b.id);
          CHECK(a.mesh == b.mesh);
          CHECK(a.position == b.position);
          CHECK(a.rotation == b.rotation);
          CHECK(a.scale == b.scale);
        }
        for (u32 i = 0; i < one.meshes.size(); ++i) {
          CHECK(one.meshes[i].path == none.meshes[i].path);
          CHECK(one.meshes[i].recipe == none.meshes[i].recipe);
          CHECK(one.meshes[i].reach == none.meshes[i].reach);  // a later entry reads it
        }
        for (u32 i = 0; i < one.shapes.size(); ++i)
          CHECK(same_shape(one.shapes[i], none.shapes[i]));
      }
    }

  // Null, as it was, is every ring its own: each ring change then builds the tile again.
  const bool answers = desc->representation != nullptr;
  REQUIRE(answers);
  for (u32 r = 0; r < k_rings; ++r) {
    CAPTURE(r);
    context.ring = static_cast<u8>(r);
    CHECK(desc->representation(state, context) == middle.kind);  // what `tile` says it drew
  }
  desc->close(state);
}

TEST_CASE("bridges: the same bytes on every toolchain, pinned") {
  // Pinned on MSVC (x64, msvc-debug) 2026-11-11; GCC and Clang at v3 and GCC at v2 reproduce them.
  // The fourth, stringers over 7 m, moved with P70 (2026-12-25): its logs are 353 mm through where
  // they were 343, and the deck on them 10 mm higher.
  const Crossing cases[] = {stream(3000, 400), stream(6000, 800, 400, 300), stream(3000, 800),
                            stream(7000, 900, 0, 300)};
  const u64 plan_pins[] = {0x1599dbc7f6e3f185ull, 0xbb3f59df948f2011ull, 0x934862ac4dcaca46ull,
                           0x3534caad1a381c61ull};
  const u64 mesh_pins[] = {0xf63ee472b509b0bdull, 0x4a47a8084a7606a5ull, 0x35f44210eb8fc628ull,
                           0x0491ed3d2d8bca0full};
  for (u32 i = 0; i < 4; ++i) {
    MeshPart parts[k_materials];
    BridgePlan plan;
    BridgeReport report;
    std::string error;
    REQUIRE(solve_bridge(recipe(cases[i]), parts, plan, report, error));
    char line[96];
    std::snprintf(line, sizeof(line), "case %u: plan 0x%016llxull mesh 0x%016llxull", i,
                  static_cast<unsigned long long>(plan_hash(plan)),
                  static_cast<unsigned long long>(mesh_hash(parts)));
    INFO(line);
    CHECK(plan_hash(plan) == plan_pins[i]);
    CHECK(mesh_hash(parts) == mesh_pins[i]);
  }
}
