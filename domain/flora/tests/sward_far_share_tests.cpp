#include <core/schema/json_reflect.h>
#include <domain/flora/flora.h>
#include <domain/flora/sward.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/scene_gen/scene_gen.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

// G275, the far card's steps (docs/experiments/grass-sward.md, "The far card's steps (G275)"): a
// class's card cooked at shares of itself, and the placement that draws the step nearest the paint
// where no pose can thin a card. No case here needs a driver: they hold what is cooked and what is
// placed, and nothing of how it looks.
using namespace engine;

namespace {
struct Mask {
  scene_gen::GroundMaskInfo info;
  Vector<u32> words;
};
const scene_gen::GroundMaskOps k_mask_ops{
    .present = [](const void*, i32, i32) noexcept { return true; },
    .info =
        [](const void* state, scene_gen::GroundMaskInfo& out) noexcept {
          out = static_cast<const Mask*>(state)->info;
          return true;
        },
    .tile =
        [](const void* state, i32, i32, std::span<u32> out) noexcept {
          const auto& mask = *static_cast<const Mask*>(state);
          for (u32 i = 0; i < mask.words.size(); ++i)
            out[i] = mask.words[i];
          return true;
        }};
f64 flat(const void*, i64, i64) noexcept { return 3.0; }

// The walked meadow's four classes, two variants each, and the steps `tools/sward-cook.ps1
// -CardSteps` cooks for them: every sixteenth between a class and the one below it.
constexpr u32 k_classes = 4;
constexpr u32 k_variants = 2;
constexpr u32 k_steps[k_classes] = {15, 7, 5, 3};
constexpr f64 k_class_density[k_classes] = {.25, .5, .75, 1.0};

flora::SwardPlacements four_classes(flora::SwardFarShare far, bool steps = true) {
  flora::SwardPlacements p;
  p.layer = 1;
  p.far_share = far;
  for (u32 c = 0; c < k_classes; ++c) {
    flora::SwardFamily family;
    family.density = static_cast<f32>(k_class_density[c]);
    for (u32 v = 0; v < k_variants; ++v) {
      const std::string name = "d" + std::to_string(c) + "-v" + std::to_string(v);
      family.near.push_back(name + "/patch.clusters");
      family.cards.push_back(name + "/distance.clusters");
      for (u32 k = 16 - k_steps[c]; steps && k < 16; ++k)
        family.steps.push_back(name + "/distance-s" + std::to_string(k) + ".clusters");
    }
    p.families.push_back(family);
  }
  return p;
}

// One 64 m tile of 1 m cells on level ground, painted by column.
struct Field {
  Mask mask;
  scene_gen::Context ctx;
  void* state = nullptr;
  const scene_gen::PlacementGeneratorDesc* gen = nullptr;

  explicit Field(const flora::SwardPlacements& p) {
    mask.info.cells = 64;
    mask.info.spacing_mm = 1000;
    mask.info.palette = 2;
    mask.info.tile_max_x = 0;
    mask.info.tile_max_z = 0;
    mask.words.resize(scene_gen::mask_tile_words(64), 0);
    mask.words[0] = 0xffff0001u;  // the grass is palette 1, channel 0
    ctx.tile_size = 64;
    ctx.ground.context = &mask;
    ctx.ground.surface_fn = &flat;
    ctx.ground.masks_fn = [](const void* s, scene_gen::GroundMasks& out, std::string*) {
      out = {&k_mask_ops, s};
      return true;
    };
    gen = scene_gen::GeneratorRegistry::global().find_placement("sward");
    REQUIRE(gen != nullptr);
    std::string error;
    REQUIRE_MESSAGE(gen->open(schema::to_json(p), ctx, &state, &error), error);
  }
  Field(const Field&) = delete;
  Field& operator=(const Field&) = delete;
  ~Field() {
    if (state != nullptr) gen->close(state);
  }
  template <typename Paint>
  void paint(Paint value) {
    for (u32 m = 0; m < scene_gen::mask_mips(64); ++m) {
      const u32 side = scene_gen::mask_mip_side(64, m), base = scene_gen::mask_mip_offset(64, m);
      for (u32 i = 0; i < side * side; ++i)
        mask.words[base + i + 1] = value(i % side, side);
    }
  }
  // Column `x`'s painted density at its cells' centres, half way between two mask points.
  f64 painted(u32 x) const {
    return static_cast<f64>(mask.words[1 + x] + mask.words[2 + x]) / 510.0;
  }
  scene_gen::Placements tile(u8 ring) {
    ctx.ring = ring;
    scene_gen::Placements out;
    std::string error;
    REQUIRE_MESSAGE(gen->tile(state, {0, 0}, ctx, out, &error), error);
    return out;
  }
  Vector<scene_gen::PlacementMesh> meshes() {
    Vector<scene_gen::PlacementMesh> out;
    std::string error;
    REQUIRE_MESSAGE(gen->meshes(state, ctx, out, &error), error);
    return out;
  }
};

// The density a card's mesh draws, by its place in the entry's list: each class's near forms, then
// its cards; the steps after every class, card by card and ascending.
f64 card_density(u32 mesh) {
  if (mesh < 2 * k_variants * k_classes) {
    CHECK(mesh % (2 * k_variants) >= k_variants);  // a card, never a near form
    return k_class_density[mesh / (2 * k_variants)];
  }
  u32 at = mesh - 2 * k_variants * k_classes;
  for (u32 c = 0; c < k_classes; ++c) {
    if (at < k_variants * k_steps[c])
      return k_class_density[c] * static_cast<f64>(16 - k_steps[c] + at % k_steps[c]) / 16.0;
    at -= k_variants * k_steps[c];
  }
  FAIL("a mesh the entry does not hold: " << mesh);
  return 0;
}

struct Gradient {
  f64 column[64] = {};  // the drawn density's mean over the column's cells and the worlds
  f64 contrast = 0;     // the mean of |a - b| over their mean, neighbours along the gradient
};
constexpr u32 k_worlds = 16;
Gradient measure(Field& field) {
  Gradient out;
  u32 pairs = 0;
  for (u32 world = 0; world < k_worlds; ++world) {
    field.ctx.world_seed = 100 + world;
    f64 grid[64][64] = {};
    for (const auto& placed : field.tile(1).instances) {
      CHECK(placed.handoff == 0);  // past the pool's reach: no share and no role
      const u32 cell = placed.id - 1;
      grid[cell / 64][cell % 64] = card_density(placed.mesh);
    }
    for (u32 z = 0; z < 64; ++z) {
      for (u32 x = 0; x < 64; ++x) {
        out.column[x] += grid[z][x] / (64.0 * k_worlds);
        // Past the thinnest metres, where a mean of nearly nothing makes any step a large one
        // (G272's own case leaves out the same).
        if (x < 8 || x == 63) continue;
        const f64 a = grid[z][x], b = grid[z][x + 1];
        out.contrast += a + b > 0 ? std::fabs(a - b) / ((a + b) / 2) : 0.0;
        ++pairs;
      }
    }
  }
  out.contrast /= pairs;
  return out;
}

bool same_placement(const scene_gen::Placement& a, const scene_gen::Placement& b) {
  return a.id == b.id && a.mesh == b.mesh && a.handoff == b.handoff &&
         a.position.x == b.position.x && a.position.y == b.position.y &&
         a.position.z == b.position.z &&
         std::memcmp(&a.rotation, &b.rotation, sizeof(a.rotation)) == 0;
}

// Even paints either side of and on the classes, the walked meadow's blob (42) among them.
constexpr u32 k_even_paints[] = {3, 10, 42, 64, 100, 150, 200, 254, 255};
}  // namespace

// The brief's measure: a field painted from nothing to full over 64 m. In every metre strip the far
// cards draw the paint's density within 1 % (of the paint, or of an eighth where it is thinner),
// so no strip is lighter or darker than its paint, and a cell and its neighbour differ by less than
// the bound the page sets, which the pick between whole classes does not meet.
//
// The spread the bound leaves room for, by hand: a cell's draw lies between two rungs a sixteenth
// of its class apart, so its deviation is at most a thirty-second of the class, and the mean of the
// 1,024 cells of a column at most 0.1 % of the class; a cell painted within half a mask code of a
// class snaps to it (G257), 0.8 % of the quarter class at worst.
TEST_CASE("sward: a far field painted thick to thin fades as the paint does (G275)") {
  Field stepped(four_classes(flora::SwardFarShare::centred));
  Field picked(four_classes(flora::SwardFarShare::off));
  const auto climb = [](u32 x, u32 side) { return x * 255u / (side - 1); };
  stepped.paint(climb);
  picked.paint(climb);
  const Gradient steps = measure(stepped), pick = measure(picked);
  f64 worst = 0;
  for (u32 x = 0; x < 64; ++x) {
    const f64 paint = stepped.painted(x);
    CAPTURE(x);
    CAPTURE(paint);
    CAPTURE(steps.column[x]);
    CHECK(std::fabs(steps.column[x] - paint) < .01 * std::max(paint, .125));
    worst = std::max(worst, std::fabs(steps.column[x] - paint) / std::max(paint, .125));
  }
  MESSAGE("neighbours' contrast along the gradient: the steps ", steps.contrast, ", the pick ",
          pick.contrast, "; the worst strip's miss ", worst);
  // SOURCE-OWED: 0.1 is the crowns' page's bound (sward-crowns-grounding.md, worked there for a
  // repeat a standing view cannot tell from chance, and no source's number there), borrowed; the
  // contrast of neighbouring squares the eye does not see at the far cards' distance has not been
  // read. G272's case holds the inner ring's to 0.08 by the same measure (sward_tests.cpp).
  CHECK(steps.contrast < .1);
  CHECK(pick.contrast > .1);
}

// The ring's edge: a cell painted evenly draws the same card, at the same place and turn, as the
// inner ring's far form and as ring 1's, so its groups do not change as a tile crosses the edge;
// and a cell that draws none in one draws none in the other.
TEST_CASE("sward: a cell's card is one mesh on both sides of the ring's edge (G275)") {
  for (const auto far : {flora::SwardFarShare::centred, flora::SwardFarShare::quartered}) {
    Field field(four_classes(far));
    for (const u32 paint : k_even_paints) {
      CAPTURE(paint);
      field.paint([paint](u32, u32) { return paint; });
      const auto inner = field.tile(0), outer = field.tile(1);
      Vector<scene_gen::Placement> cards;
      u32 nears = 0;
      for (const auto& placed : inner.instances) {
        if (scene_gen::handoff_role(placed.handoff) != scene_gen::k_handoff_far) {
          ++nears;
          continue;
        }
        CHECK(placed.handoff == scene_gen::k_handoff_far);  // the step is the share: no code
        cards.push_back(placed);
        cards.back().handoff = 0;
      }
      CHECK(nears >= cards.size());  // a card stands beside its near form, never alone
      REQUIRE(cards.size() == outer.instances.size());
      u32 different = 0;
      for (u32 i = 0; i < cards.size(); ++i)
        different += same_placement(cards[i], outer.instances[i]) ? 0u : 1u;
      CHECK(different == 0);
    }
  }
}

// Where a card stands, by the switch: `moved` keeps the pick's place and turn, so the steps can be
// judged apart from the place; `quartered` takes the near form's turn.
TEST_CASE("sward: the far card's place and turn are the switch's (G275)") {
  Field off(four_classes(flora::SwardFarShare::off));
  Field moved(four_classes(flora::SwardFarShare::moved));
  Field centred(four_classes(flora::SwardFarShare::centred));
  Field quartered(four_classes(flora::SwardFarShare::quartered));
  for (Field* field : {&off, &moved, &centred, &quartered})
    field->paint([](u32, u32) { return 200u; });  // between the classes at .75 and 1
  const auto a = off.tile(1), b = moved.tile(1), c = centred.tile(1), d = quartered.tile(1);
  // Every cell draws one of the two classes under the pick, and a card under each of the others.
  REQUIRE(a.instances.size() == 4096);
  REQUIRE(b.instances.size() == 4096);
  REQUIRE(c.instances.size() == 4096);
  REQUIRE(d.instances.size() == 4096);
  u32 wrong = 0;
  for (u32 i = 0; i < 4096; ++i) {
    const Quat pick = a.instances[i].rotation, move = b.instances[i].rotation;
    const Quat centre = c.instances[i].rotation, quarter = d.instances[i].rotation;
    const f64 x = i % 64 + .5, z = i / 64 + .5;
    wrong += a.instances[i].position.x == b.instances[i].position.x ? 0u : 1u;
    wrong += a.instances[i].position.z == b.instances[i].position.z ? 0u : 1u;
    wrong += std::memcmp(&pick, &move, sizeof(pick)) == 0 ? 0u : 1u;
    wrong += std::memcmp(&pick, &centre, sizeof(pick)) == 0 ? 0u : 1u;
    wrong += c.instances[i].position.x == x && c.instances[i].position.z == z ? 0u : 1u;
    wrong += d.instances[i].position.x == x && d.instances[i].position.z == z ? 0u : 1u;
    // A whole number of quarter turns about the vertical: |y| is 0, sin 45, 1 or sin 45.
    const f64 y = std::fabs(static_cast<f64>(quarter.y));
    wrong += y < 1e-5 || std::fabs(y - .7071067811865476) < 1e-5 || y > 1 - 1e-5 ? 0u : 1u;
  }
  CHECK(wrong == 0);
}

// Off, an entry that names steps is the entry that names none: its meshes, and every placement of
// every ring and of a read outside a world.
TEST_CASE("sward: with far_share off the steps are not read (G275)") {
  Field named(four_classes(flora::SwardFarShare::off));
  Field none(four_classes(flora::SwardFarShare::off, false));
  const auto a = named.meshes(), b = none.meshes();
  REQUIRE(a.size() == b.size());
  CHECK(a.size() == 2 * k_variants * k_classes);
  for (u32 i = 0; i < a.size(); ++i)
    CHECK(a[i].path == b[i].path);
  const auto climb = [](u32 x, u32 side) { return x * 255u / (side - 1); };
  named.paint(climb);
  none.paint(climb);
  for (const u8 ring : {u8{0}, u8{1}, u8{2}, scene_gen::k_no_ring}) {
    CAPTURE(ring);
    const auto left = named.tile(ring), right = none.tile(ring);
    REQUIRE(left.instances.size() == right.instances.size());
    u32 different = 0;
    for (u32 i = 0; i < left.instances.size(); ++i)
      different += same_placement(left.instances[i], right.instances[i]) ? 0u : 1u;
    CHECK(different == 0);
  }
  // On, the steps follow every mesh the entry had, and the near forms are the ones they were.
  Field on(four_classes(flora::SwardFarShare::centred));
  const auto c = on.meshes();
  CHECK(c.size() == a.size() + k_variants * (15 + 7 + 5 + 3));
  for (u32 i = 0; i < a.size(); ++i)
    CHECK(c[i].path == a[i].path);
  on.paint(climb);
  const auto was = named.tile(0), is = on.tile(0);
  Vector<scene_gen::Placement> before, after;
  for (const auto& placed : was.instances)
    if (scene_gen::handoff_role(placed.handoff) == scene_gen::k_handoff_near)
      before.push_back(placed);
  for (const auto& placed : is.instances)
    if (scene_gen::handoff_role(placed.handoff) == scene_gen::k_handoff_near)
      after.push_back(placed);
  REQUIRE(before.size() == after.size());
  for (u32 i = 0; i < before.size(); ++i)
    CHECK(same_placement(before[i], after[i]));
}

TEST_CASE("sward: far_share refuses steps it cannot read (G275)") {
  const auto refused = [](const flora::SwardPlacements& p) {
    Field ground(four_classes(flora::SwardFarShare::off));
    void* state = nullptr;
    std::string error;
    const bool opened = ground.gen->open(schema::to_json(p), ground.ctx, &state, &error);
    if (opened) ground.gen->close(state);
    return !opened && !error.empty();
  };
  CHECK_FALSE(refused(four_classes(flora::SwardFarShare::centred)));
  CHECK(refused(four_classes(flora::SwardFarShare::centred, false)));  // no family names any
  auto odd = four_classes(flora::SwardFarShare::centred);
  odd.families[1].steps.pop_back();
  CHECK(refused(odd));
  auto empty = four_classes(flora::SwardFarShare::centred);
  empty.families[2].steps[0].clear();
  CHECK(refused(empty));
  auto many = four_classes(flora::SwardFarShare::centred);
  many.families[0].steps.clear();
  for (u32 i = 0; i < 16 * k_variants; ++i)
    many.families[0].steps.push_back("step.clusters");
  CHECK(refused(many));
  // One family with steps is enough: the others keep the pick between whole classes.
  auto one = four_classes(flora::SwardFarShare::centred, false);
  one.families[0].steps = four_classes(flora::SwardFarShare::centred).families[0].steps;
  CHECK_FALSE(refused(one));
}

// The steps of a patch are nested and hold their share: each one's groups are among the next one's,
// the sixteenth is the whole card, and a step's leaves are its sixteenths of the patch's to within
// half the fullest group's.
TEST_CASE("sward: a far card's steps nest and hold their share of the leaves (G275)") {
  for (const f32 cell : {1.0f, 2.0f}) {
    flora::Sward p;
    p.seed = 8801;
    p.blades_m2 = 128;
    p.card_px = 32;
    p.fit_lods = false;
    p.cell_m = cell;
    CAPTURE(cell);
    assets::MeshData mesh;
    flora::TreeLevels levels;
    std::string error;
    REQUIRE_MESSAGE(flora::solve_sward(p, mesh, nullptr, &error, nullptr, &levels), error);
    const flora::TreeLevel& cards = levels.levels.back();
    f64 leaves = 0, fullest = 0;
    for (u32 g = 0; g < cards.groups; ++g) {
      const f64 held = static_cast<f64>(cards.jobs[3 * g].ranges.size());
      leaves += held;
      fullest = std::max(fullest, held);
    }
    flora::SwardCardStep before;
    for (u32 k = 1; k <= flora::k_sward_card_sixteenths; ++k) {
      CAPTURE(k);
      flora::SwardCardStep step;
      REQUIRE_MESSAGE(flora::sward_card_step(p, levels, k, step, &error), error);
      CHECK(step.groups.size() >= before.groups.size());
      CHECK(std::includes(step.groups.begin(), step.groups.end(), before.groups.begin(),
                          before.groups.end()));
      CHECK(step.indices.size() == step.groups.size() * 18);
      // The first step keeps at least one group, however few leaves a sixteenth is.
      if (step.groups.size() > 1)
        CHECK(std::fabs(step.share - k / 16.0) <= .5 * fullest / leaves + 1e-12);
      before = step;
    }
    CHECK(before.groups.size() == cards.groups);
    CHECK(before.share == 1.0);
    CHECK((before.indices == cards.indices));
    flora::SwardCardStep none;
    CHECK_FALSE(flora::sward_card_step(p, levels, 0, none, &error));
    CHECK_FALSE(flora::sward_card_step(p, levels, 17, none, &error));
  }
}

// A step's container: the patch's materials, texture records and images, so a class has one built
// atlas; its own mesh of the kept cards at one level, its own key; and the file reads back.
TEST_CASE("sward: a far card's step shares its patch's atlas (G275)") {
  flora::FloraFile file;
  file.species = "sward";
  file.sward.blades_m2 = 64;
  file.sward.card_px = 32;
  file.sward.fit_lods = false;
  std::string error;
  geometry::ClusterFileData patch;
  const geometry::ClusterLodOptions lod{};
  REQUIRE_MESSAGE(flora::build_flora_container(file, lod, 0, patch, nullptr, error), error);
  assets::MeshData mesh;
  flora::Motion motion;
  flora::TreeLevels levels;
  Vector<geometry::ClusterFileSwardVertex> attributes;
  REQUIRE_MESSAGE(
      flora::solve_sward(file.sward, mesh, nullptr, &error, &motion, &levels, &attributes), error);
  u64 last_key = patch.build_key;
  test::TempDir temp("sward_far_steps");
  for (const u32 k : {1u, 9u, 15u}) {
    CAPTURE(k);
    geometry::ClusterFileData step;
    flora::SwardCardStep kept;
    REQUIRE_MESSAGE(flora::build_sward_card_step(file.sward, patch, mesh, motion, levels,
                                                 attributes, k, lod, step, &kept, &error),
                    error);
    REQUIRE(step.textures.size() == patch.textures.size());
    for (u32 i = 0; i < step.textures.size(); ++i)
      CHECK(step.textures[i].key == patch.textures[i].key);
    CHECK(step.materials.size() == patch.materials.size());
    CHECK(step.images.size() == patch.images.size());
    CHECK(step.build_key != last_key);
    last_key = step.build_key;
    const u32 clusters = step.mesh.mesh.clusters.size();
    const u32 vertices = step.mesh.mesh.vertices.size();
    REQUIRE(clusters > 0);
    u32 triangles = 0;
    for (u32 c = 0; c < clusters; ++c) {
      triangles += step.mesh.mesh.clusters[c].triangle_count;
      CHECK(step.cluster_material[c] == patch.impostors[0].material);
      // Drawn at every distance: its own error is none and nothing coarser stands over it.
      CHECK(step.mesh.lod[c].own_error == 0.0f);
      CHECK(step.mesh.lod[c].parent_error == geometry::k_lod_terminal_error);
      CHECK(geometry::lod_coverage_own(step.lod_coverage[c]) == 0.0f);
    }
    CHECK(triangles == 6 * kept.groups.size());
    CHECK(step.motion_vertices.size() == vertices);
    CHECK(step.sward_vertices.size() == vertices);
    const std::string path = temp.file("step.clusters");
    geometry::ClusterFileData back;
    REQUIRE_MESSAGE(geometry::write_cluster_file(path, step, &error), error);
    REQUIRE_MESSAGE(geometry::read_cluster_file(path, back, &error), error);
    CHECK(back.mesh.mesh.clusters.size() == clusters);
    CHECK(back.build_key == step.build_key);
  }
}

// `card_steps` enters the recipe's key only where it is named, so every recipe before it keeps the
// key, and the derived data, it had; the patch's own mesh is the same bytes either way.
TEST_CASE("sward: card_steps is out of the key at none and out of range past fifteen (G275)") {
  flora::FloraFile file;
  file.species = "sward";
  CHECK(file.sward.card_steps == 0);
  CHECK(flora::canonical_flora_json(file).find("card_steps") == std::string::npos);
  file.sward.card_steps = 15;
  CHECK(flora::canonical_flora_json(file).find("\"card_steps\":15") != std::string::npos);
  std::string error;
  CHECK(flora::sward_in_range(file.sward, error));
  file.sward.card_steps = 16;
  CHECK_FALSE(flora::sward_in_range(file.sward, error));
  CHECK(error.find("card_steps") != std::string::npos);

  flora::Sward none, some;
  none.blades_m2 = some.blades_m2 = 32;
  none.card_px = some.card_px = 32;
  some.card_steps = 7;
  assets::MeshData a, b;
  REQUIRE_MESSAGE(flora::solve_sward(none, a, nullptr, &error, nullptr), error);
  REQUIRE_MESSAGE(flora::solve_sward(some, b, nullptr, &error, nullptr), error);
  REQUIRE(a.positions.size() == b.positions.size());
  CHECK(std::memcmp(a.positions.data(), b.positions.data(), a.positions.size() * sizeof(Vec3)) ==
        0);
  CHECK((a.indices == b.indices));
}
