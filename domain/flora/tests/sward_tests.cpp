#include <core/hash/hash.h>
#include <core/schema/json_reflect.h>
#include <domain/flora/flora.h>
#include <domain/flora/sward.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/texture/texture_build.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

namespace {
// The card's coverage against the near form's, at any elevation in the coverage test (G136).
constexpr double k_card_share = 0.10;
// G257: the mean of the ground image's four texels along each edge within this share of its
// middle's, and the step across its wrap under this many times the mean step between neighbouring
// texels — for the drawn leaves' cover from above and for the colour the cook writes. Set after the
// result, between the two states it tells apart: cut at the cell the test recipe's cover read 0.80
// and 0.74 of its middle along its edges and 1.28 and 1.33 inner steps across its wrap; wrapped,
// 0.997 and 0.936, and 0.98 and 1.00 (2026-12-05). The 6 % left on the rows is the patch's own, a
// wrap cannot mend it: 0.96 at the first edge and 0.91 at the last, where the crown lattice's last
// row holds 34 crowns of 37 (grass-sward.md, "Cells that tile and a ground image that wraps").
constexpr double k_seam_band = 0.10;
constexpr double k_seam_step = 1.15;
// The cooked colour's luma, whose floor under the leaves keeps its edge band near the middle's even
// when the leaves are cut: 0.969 and 0.961 cut, 0.9997 and 0.994 wrapped (2026-12-05), so its band
// is held at this share, set after the result between the two.
constexpr double k_seam_luma_band = 0.02;
// G312_PIN_OWED: the four pins below that hash section 41 moved with the cards' ages. Each is 0 and
// its check fails until the value a build gives is written here. The values before stand beside each
// check. The cook's version for it is 13.
constexpr engine::u64 k_g312_records_least_owed = 0;  // G312_PIN_OWED
constexpr engine::u64 k_g312_records_owed = 0;        // G312_PIN_OWED
constexpr engine::u64 k_g312_family_least_owed = 0;   // G312_PIN_OWED
constexpr engine::u64 k_g312_family_owed = 0;         // G312_PIN_OWED
constexpr engine::u32 k_g312_version_owed = 13;       // the version G312 was given
}  // namespace

using namespace engine;

TEST_CASE("sward: source dimensions, finite cell bounds, budget and parentless motion") {
  for (const auto& profile : flora::sward_profiles()) {
    flora::Sward p;
    p.species = profile.name;
    p.fit_lods = false;  // dimensions/bounds are independent of the separate LOD-fit checks
    assets::MeshData mesh;
    flora::Motion motion;
    flora::TreeReport report;
    flora::TreeLevels levels;
    Vector<geometry::ClusterFileSwardVertex> attrs;
    std::string error;
    REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, &motion, &levels, &attrs), error);
    CHECK(report.triangles <= 2400);
    // G265: a profile finer than the near leaf's floor draws one leaf in its scale, the first and
    // then the first past each multiple, at its range times the scale; the others all 256 as
    // measured. G302: the floor is the recipe's (bent's default recipe is short, so 5 mm).
    const f64 scale = flora::sward_drawn_width_scale(p);
    CHECK(report.sprays == (scale > 1 ? static_cast<u32>(std::floor(255 / scale)) + 1 : 256u));
    REQUIRE(levels.levels.size() == 2);
    REQUIRE(attrs.size() == mesh.positions.size());
    REQUIRE(motion.vertex_part.size() == mesh.positions.size());
    for (u32 i = 0; i < report.sprays; ++i) {
      CHECK(motion.parts[i].parent == geometry::k_motion_no_parent);
      CHECK(motion.parts[i].length >= profile.length_min_m);
      CHECK(motion.parts[i].length <= profile.length_max_m);
      CHECK(std::abs(motion.parts[i].pivot.x) <= .500001f);
      CHECK(std::abs(motion.parts[i].pivot.z) <= .500001f);
      // Each ribbon has seven vertices; its base span is the botanical width (times the scale).
      const f32 width = length(mesh.positions[i * 7] - mesh.positions[i * 7 + 1]);
      CHECK(width >= static_cast<f32>(scale) * profile.width_min_m - 1e-7f);
      CHECK(width <= static_cast<f32>(scale) * profile.width_max_m + 1e-7f);
      CHECK(motion.vertex_weight[i * 7] == 0);
      CHECK(motion.vertex_weight[i * 7 + 6] == doctest::Approx(1));
    }
    for (const auto& v : mesh.positions) {
      CHECK(std::isfinite(v.x));
      CHECK(std::isfinite(v.y));
      CHECK(std::isfinite(v.z));
      const f32 bound =
          .500001f + profile.length_max_m + static_cast<f32>(scale) * profile.width_max_m;
      CHECK(std::abs(v.x) <= bound);
      CHECK(std::abs(v.z) <= bound);
    }
    for (const auto& part : motion.structure)
      CHECK(part.flags == 0);
  }
}

TEST_CASE("sward: invalid external recipes and insufficient total budgets are refused") {
  flora::Sward p;
  std::string error;
  p.density = std::numeric_limits<f32>::quiet_NaN();
  CHECK_FALSE(flora::sward_in_range(p, error));
  p = {};
  p.leaves_per_tiller = 0;
  CHECK_FALSE(flora::sward_in_range(p, error));
  p = {};
  p.growth_min = .9f;
  p.growth = .5f;
  CHECK_FALSE(flora::sward_in_range(p, error));
  p = {};
  p.cut_height_m = std::numeric_limits<f32>::infinity();
  CHECK_FALSE(flora::sward_in_range(p, error));
  p = {};
  p.species = "not_a_grass";
  CHECK_FALSE(flora::sward_in_range(p, error));
  p = {};
  p.triangle_budget = 20;
  assets::MeshData mesh;
  CHECK_FALSE(flora::solve_sward(p, mesh, nullptr, &error, nullptr));
  CHECK(mesh.positions.empty());
}

TEST_CASE("sward: dense cover groups leaves into shoots and clips rather than shrinks them") {
  flora::Sward p;
  p.species = "tall_fescue";
  p.fit_lods = false;
  p.blades_m2 = 1024;
  p.growth_min = .45f;
  p.triangle_budget = 11000;
  assets::MeshData natural, clipped;
  flora::Motion natural_motion, cut_motion;
  flora::TreeReport report;
  flora::TreeLevels levels;
  std::string error;
  REQUIRE(flora::solve_sward(p, natural, &report, &error, &natural_motion, &levels));
  CHECK(report.leaf_area_m2 > 2);
  CHECK(report.triangles <= p.triangle_budget);
  u32 overhang[4]{};
  for (const auto& v : natural.positions) {
    overhang[0] += v.x < -.5f ? 1u : 0u;
    overhang[1] += v.x > .5f ? 1u : 0u;
    overhang[2] += v.z < -.5f ? 1u : 0u;
    overhang[3] += v.z > .5f ? 1u : 0u;
  }
  for (u32 vertices : overhang)
    CHECK(vertices > 16);  // no bald cell-edge confinement
  for (u32 i = 0; i < p.blades_m2; ++i) {
    const auto& root = natural_motion.parts[i].pivot;
    const auto& shared = natural_motion.parts[i - i % p.leaves_per_tiller].pivot;
    CHECK(root.x == shared.x);
    CHECK(root.y == shared.y);
    CHECK(root.z == shared.z);
  }
  p.cut_height_m = .05f;
  REQUIRE(flora::solve_sward(p, clipped, &report, &error, &cut_motion, &levels));
  CHECK(report.triangles <= p.triangle_budget);
  REQUIRE(clipped.primitives[0].index_count == 1024 * 6 * 3);
  for (u32 i = 0; i < p.blades_m2; ++i) {
    // Eight vertices per clipped ribbon: the end keeps two distinct vertices at the cut plane.
    CHECK(clipped.positions[i * 8 + 6].y == doctest::Approx(.05));
    CHECK(clipped.positions[i * 8 + 7].y == doctest::Approx(.05));
    CHECK(length(clipped.positions[i * 8 + 6] - clipped.positions[i * 8 + 7]) > .0029f);
    CHECK(length(clipped.positions[i * 8] - clipped.positions[i * 8 + 1]) ==
          doctest::Approx(length(natural.positions[i * 7] - natural.positions[i * 7 + 1]))
              .epsilon(.0001));
    CHECK(cut_motion.vertex_weight[i * 8 + 6] == doctest::Approx(1));
    CHECK(cut_motion.parts[i].length < natural_motion.parts[i].length);
  }
  p.cut_variation = .5f;
  REQUIRE(flora::solve_sward(p, clipped, &report, &error, &cut_motion, &levels));
  f32 min_height = 1, max_height = 0;
  for (u32 i = 0; i < p.blades_m2; ++i) {
    const f32 height = (clipped.positions[i * 8 + 6].y + clipped.positions[i * 8 + 7].y) * .5f;
    min_height = std::min(min_height, height);
    max_height = std::max(max_height, height);
  }
  CHECK(min_height >= .025f - 1e-6f);
  CHECK(max_height <= .075f + 1e-6f);
  CHECK(max_height - min_height > .045f);
}

TEST_CASE("sward: full-density reference patch holds four-view projected coverage") {
  flora::Sward p;
  p.seed = 8801;
  assets::MeshData mesh;
  flora::TreeLevels levels;
  std::string error;
  REQUIRE(flora::solve_sward(p, mesh, nullptr, &error, nullptr, &levels));
  const auto coverage = flora::measure_sward_coverage(mesh, levels);
  // This pins the measured reference, not acceptance of every species/density/variant.
  for (u32 view = 0; view < 4; ++view) {
    REQUIRE(coverage.fraction[0][view] > 0);
    CHECK(std::abs(coverage.fraction[1][view] / coverage.fraction[0][view] - 1) < .01f);
    CHECK(std::abs(coverage.fraction[2][view] / coverage.fraction[0][view] - 1) < .05f);
  }
}

// G136 (grass-sward.md, "Coverage against elevation"): the card form stands in for the near form
// past the hand-off band at every elevation the camera sees a meadow at, not only the 30 degrees
// the cook fits it at. The table is the measurement; the bound is what the hand-off relies on.
TEST_CASE("sward: the card covers what the near form does at 10, 30 and 60 degrees") {
  flora::Sward p;
  p.seed = 8801;
  assets::MeshData mesh;
  flora::TreeLevels levels;
  std::string error;
  REQUIRE(flora::solve_sward(p, mesh, nullptr, &error, nullptr, &levels));
  for (const f64 elevation : {10.0, 30.0, 60.0}) {
    const auto coverage = flora::measure_sward_coverage_at(mesh, levels, elevation);
    f64 near = 0, card = 0;
    for (u32 view = 0; view < 4; ++view) {
      near += static_cast<f64>(coverage.fraction[0][view]);
      card += static_cast<f64>(coverage.fraction[2][view]);
    }
    REQUIRE(near > 0);
    MESSAGE(elevation << " degrees: near " << near / 4 << ", card " << card / 4 << ", ratio "
                      << card / near);
    CHECK(std::abs(card / near - 1) < k_card_share);
  }
}

TEST_CASE("sward: section 41 survives container roundtrip in cluster vertex order") {
  flora::FloraFile file;
  file.species = "sward";
  file.sward.blades_m2 = 32;
  file.sward.card_px = 32;
  geometry::ClusterFileData data, back;
  std::string error;
  REQUIRE_MESSAGE(flora::build_flora_container(file, {}, 0, data, nullptr, error), error);
  REQUIRE(data.sward_vertices.size() == data.mesh.mesh.vertices.size());
  REQUIRE(!data.sward_vertices.empty());
  CHECK_FALSE(flora::flora_collides(file));
  CHECK(data.impostors.size() == 1);
  test::TempDir temp("sward");
  REQUIRE(geometry::write_cluster_file(temp.file("patch.clusters"), data, &error));
  REQUIRE_MESSAGE(geometry::read_cluster_file(temp.file("patch.clusters"), back, &error), error);
  REQUIRE(back.sward_vertices.size() == data.sward_vertices.size());
  CHECK(std::memcmp(back.sward_vertices.data(), data.sward_vertices.data(),
                    data.sward_vertices.size() * sizeof(geometry::ClusterFileSwardVertex)) == 0);
  const u64 pin = hash_bytes(data.sward_vertices.data(), data.sward_vertices.size() * 4);
  // G302: the default patch (perennial ryegrass, 4 mm at its mean) is drawn at the engine's 8 mm
  // floor since G302, one leaf in two at twice the width, and the same bytes as 8 mm named; at
  // G265's 2.5 mm, named, it draws the bytes the engine's floor drew before (ryegrass was not
  // widened).
  const auto pin_at = [&](f32 mm) {
    flora::FloraFile at = file;
    at.sward.leaf_floor_mm = mm;
    geometry::ClusterFileData d;
    REQUIRE_MESSAGE(flora::build_flora_container(at, {}, 0, d, nullptr, error), error);
    return hash_bytes(d.sward_vertices.data(), d.sward_vertices.size() * 4);
  };
  CHECK(pin_at(8) == pin);
  // G312: 17776286994892990127 until the cards carried their leaves' mean age.
  CHECK(pin_at(flora::k_sward_leaf_floor_min_mm) == k_g312_records_least_owed);
  // G302 moved this value from the 2.5 mm one above: the default patch's 32 leaves drawn as 16 at
  // twice the width. G312: 14609510320605866024 until the cards carried their leaves' mean age.
  CHECK(pin == k_g312_records_owed);
  // Before G302 (the pin above at 2.5 mm):
  // G90 v5: tillered arched blades, coarse curve rung and remapped card vertices.
  // v4: 17839441404926445449; new arc stations change the flex/AO bytes and cluster ordering.
  // v9 (G236): 8707601967473198806 until the levels nested by bake group. The patch was
  // re-clustered (the near rung undecimated and clustered by group: 5,471 cluster vertices in the
  // default patch before, 3,288 after), so the records (one per cluster vertex, in cluster order)
  // are the new clusters' vertices'; each is still its source vertex's ao, thickness, hue and age.
  // The cards as one element (G236's mend, four card clusters to three) moved only card vertices,
  // whose records repeat card by card, and left this value as it was.
}

// G236 (grass-sward.md, "The steps between the sward's levels (G236)"): the default patch's DAG is
// three levels nested by bake group, never decimated, and the coarse rung's coverage error is its
// geometric error times the foliage threshold's default, so the blades hand over to it where its
// geometric error says and not five times nearer. The card rung is one element, so it clusters as
// the patch's three clusters did before the levels nested: the card rung is every far patch.
TEST_CASE("sward: the levels nest, and the coarse rung's coverage is five times its error") {
  flora::FloraFile file;
  file.species = "sward";
  file.sward.species = "perennial_ryegrass";
  file.sward.seed = 8801;
  geometry::ClusterFileData data;
  std::string error;
  REQUIRE_MESSAGE(flora::build_flora_container(file, {}, 0, data, nullptr, error), error);
  const flora::SwardProfile* profile = flora::sward_profile("perennial_ryegrass");
  REQUIRE(profile != nullptr);
  const f32 coarse_error = profile->width_max_m * 2;  // solve_sward's coarse rung
  // Five times that error as the container keeps it, a half float: 0.0599976 for the 12 mm here.
  const f32 coarse_coverage = geometry::lod_coverage_own(
      geometry::pack_lod_coverage(coarse_error * geometry::k_default_foliage_px, 0.0f));
  CHECK(coarse_coverage == doctest::Approx(0.0599976).epsilon(1e-6));
  const geometry::ClusterLodMesh& mesh = data.mesh;
  const u32 clusters = static_cast<u32>(mesh.lod.size());
  REQUIRE(clusters > 0);
  REQUIRE(data.lod_coverage.size() == clusters);
  u32 levels = 0;
  u32 count[3]{}, triangles[3]{};
  for (u32 c = 0; c < clusters; ++c) {
    const geometry::ClusterLodDesc& lod = mesh.lod[c];
    CAPTURE(c);
    CAPTURE(lod.level);
    levels = std::max(levels, lod.level + 1);
    // No decimated level between the blades and the coarse ribbons.
    CHECK_FALSE((lod.own_error > 0.0f && lod.own_error < coarse_error));
    if (lod.level < 3) {
      ++count[lod.level];
      triangles[lod.level] += mesh.mesh.clusters[c].triangle_count;
    }
    const u32 word = data.lod_coverage[c];
    if (lod.level == 0) {
      CHECK(lod.own_error == 0.0f);
      CHECK(lod.parent_error == coarse_error);
      CHECK(geometry::lod_coverage_parent(word) == coarse_coverage);
    }
    if (lod.level == 1) {
      CHECK(lod.own_error == coarse_error);
      CHECK(geometry::lod_coverage_own(word) == coarse_coverage);
    }
  }
  MESSAGE("the default patch: " << clusters << " clusters (" << count[0] << "/" << count[1] << "/"
                                << count[2] << "), triangles " << triangles[0] << "/"
                                << triangles[1] << "/" << triangles[2] << ", "
                                << mesh.mesh.vertices.size() << " cluster vertices");
  CHECK(levels == 3);
  // The card rung as main's sward clustered it before the levels nested (3 clusters, 96
  // triangles): one more cluster here is one more pair for every card-form instance of a world.
  CHECK(count[2] == 3);
  CHECK(triangles[2] == 96);
}

namespace {
u64 family_pin(f32 leaf_floor_mm) {
  u64 pin = k_hash_seed;
  for (u32 variant = 0; variant < 8; ++variant) {
    flora::Sward p;
    p.variant = variant;
    p.leaf_floor_mm = leaf_floor_mm;
    assets::MeshData mesh;
    flora::Motion motion;
    flora::TreeLevels levels;
    Vector<geometry::ClusterFileSwardVertex> attrs;
    std::string error;
    REQUIRE_MESSAGE(flora::solve_sward(p, mesh, nullptr, &error, &motion, &levels, &attrs), error);
    pin =
        hash_combine(pin, hash_bytes(mesh.positions.data(), mesh.positions.size() * sizeof(Vec3)));
    pin = hash_combine(pin, hash_bytes(mesh.indices.data(), mesh.indices.size() * sizeof(u32)));
    pin = hash_combine(pin, hash_bytes(attrs.data(), attrs.size() * 4));
    for (const auto& level : levels.levels) {
      pin = hash_combine(pin, hash_bytes(level.indices.data(), level.indices.size() * sizeof(u32)));
      pin = hash_combine(pin, hash_bytes(&level.alpha_cutoff, sizeof(level.alpha_cutoff)));
    }
  }
  return pin;
}
struct MaskGround {
  scene_gen::GroundMaskInfo info;
  Vector<u32> words;
  const scene_gen::GroundMaskOps* ops = nullptr;  // G308: a Meadow's own ops, `k_masks` when null
};
const scene_gen::GroundMaskOps k_masks{
    .present = [](const void*, i32, i32) noexcept { return true; },
    .info =
        [](const void* state, scene_gen::GroundMaskInfo& out) noexcept {
          out = static_cast<const MaskGround*>(state)->info;
          return true;
        },
    .tile =
        [](const void* state, i32, i32, std::span<u32> out) noexcept {
          const auto& g = *static_cast<const MaskGround*>(state);
          for (u32 i = 0; i < g.words.size(); ++i)
            out[i] = g.words[i];
          return true;
        }};
}  // namespace
TEST_CASE("sward: eight-variant geometry and attribute family is deterministic") {
  // G302: at G265's 2.5 mm, named, the family is the bytes the engine's floor drew before G302.
  const u64 least = family_pin(flora::k_sward_leaf_floor_min_mm);
  // V5 adds fitted card cutoff to positions, all three index streams and source attributes.
  // v4 before the tiller/fan model and LOD fit: 3702055350956951526. G312: 2792296357357641801
  // until the cards carried their leaves' mean age.
  CHECK(least == k_g312_family_least_owed);
  // At the engine's 8 mm since G302 (the default ryegrass one leaf in two at twice the width),
  // moved from the value above by G302 alone. G312: 21275750413617169 until the cards carried
  // their leaves' mean age.
  CHECK(family_pin(0) == k_g312_family_owed);
}
// G312 (grass-sward.md, "The cards' straw (G312)"): a group's cards carry the mean age of the
// leaves they stand for, by leaf area, found here a second time from the mesh, its levels and the
// leaves' own records. A sward with no straw keeps the records it had.
TEST_CASE("sward: a group's cards carry their leaves' mean age by leaf area") {
  // A container cooked before the cards' ages is another version's, so its key is another.
  CHECK(k_g312_version_owed != 0u);
  CHECK(flora::k_sward_version == k_g312_version_owed);
  for (const f32 straw : {0.0f, 0.25f, 1.0f}) {
    CAPTURE(straw);
    flora::Sward p;
    p.seed = 8801;
    p.straw_share = straw;
    p.fit_lods = false;  // the ages do not wait for the cards' coverage
    assets::MeshData mesh;
    flora::Motion motion;
    flora::TreeReport report;
    flora::TreeLevels levels;
    Vector<geometry::ClusterFileSwardVertex> attrs;
    std::string error;
    REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, &motion, &levels, &attrs), error);
    REQUIRE(attrs.size() == mesh.positions.size());
    REQUIRE(motion.vertex_part.size() == mesh.positions.size());
    REQUIRE(levels.levels.size() == 2);
    const u32 triangles = (levels.leaf_index_end - levels.leaf_first_index) / 3;
    REQUIRE(levels.leaf_element.size() == triangles);
    const u32 drawn = report.sprays;  // the leaves' parts first, then a part a group's cards
    REQUIRE(motion.parts.size() > drawn + 1);
    const u32 groups = motion.parts.size() - drawn;
    Vector<f64> area, aged;
    area.resize(groups, 0.0);
    aged.resize(groups, 0.0);
    Vector<f64> leaf_area;  // of each drawn leaf, by its motion part
    leaf_area.resize(drawn, 0.0);
    f64 all_area = 0.0, all_aged = 0.0;
    for (u32 t = 0; t < triangles; ++t) {
      const u32 group = levels.leaf_element[t];
      REQUIRE(group < groups);
      const u32* corner = &mesh.indices[levels.leaf_first_index + t * 3];
      const Vec3 a = mesh.positions[corner[0]];
      const Vec3 u = mesh.positions[corner[1]] - a, v = mesh.positions[corner[2]] - a;
      const f64 one = 0.5 * static_cast<f64>(length(cross(u, v)));
      const f64 age = attrs[corner[0]].age;
      CHECK((attrs[corner[0]].age == 0 || attrs[corner[0]].age == 255));
      area[group] += one;
      aged[group] += one * age;
      REQUIRE(motion.vertex_part[corner[0]] < drawn);
      leaf_area[motion.vertex_part[corner[0]]] += one;
      all_area += one;
      all_aged += one * age;
    }
    const f64 share = all_aged / all_area / 255.0;
    u32 card_vertices = 0, low = 255, high = 0;
    f64 worst = 0.0;
    for (u32 v = 0; v < attrs.size(); ++v) {
      if (motion.vertex_part[v] < drawn) continue;
      const u32 group = motion.vertex_part[v] - drawn;
      REQUIRE(group < groups);
      REQUIRE(area[group] > 0.0);
      worst = std::max(worst, std::abs(aged[group] / area[group] - static_cast<f64>(attrs[v].age)));
      low = std::min(low, u32{attrs[v].age});
      high = std::max(high, u32{attrs[v].age});
      CHECK(attrs[v].hue == 128);
      ++card_vertices;
    }
    MESSAGE("straw " << straw << ": the drawn leaves' dead share by area " << share << ", "
                     << groups << " groups' cards at ages " << low << " to " << high
                     << ", worst apart " << worst);
    CHECK(card_vertices == groups * 12);
    CHECK(worst <= 0.51);  // the byte's rounding, and the f32 areas here
    if (straw == 0.0f) CHECK(high == 0);
    if (straw == 1.0f) CHECK(low == 255);
    if (straw == 0.25f) {
      // Each leaf dies by a draw of its own that its area has no part in, so the share by area is a
      // weighted mean of independent zeros and ones, and Hoeffding's inequality bounds how far from
      // the recipe's it can fall: 2 exp(-2 t^2 / sum w^2), w a leaf's share of the area. `apart` is
      // the t at which that is one in a million, whatever the leaves' areas are; it has to stay
      // short of the half that would let a share of three quarters through.
      f64 squares = 0.0;
      for (const f64 one : leaf_area)
        squares += (one / all_area) * (one / all_area);
      const f64 apart = std::sqrt(0.5 * std::log(2e6) * squares);
      MESSAGE("a quarter dead: " << drawn << " drawn leaves, their share within " << apart
                                 << " of it but for one seed in a million");
      CHECK(apart < 0.5);
      CHECK(std::abs(share - 0.25) < apart);
      CHECK(low < high);  // a group's own, not the patch's
    }
  }
}
TEST_CASE("sward: palette density, stable IDs across tile order and empty outer rings") {
  MaskGround ground;
  ground.info.cells = 4;
  ground.info.spacing_mm = 1000;
  ground.info.palette = 2;
  ground.info.tile_min_x = -1;
  ground.info.tile_max_x = 1;
  ground.info.tile_max_z = 0;
  ground.words.resize(scene_gen::mask_tile_words(4), 0);
  ground.words[0] = 0xffff0001u;  // grass is palette 1, channel 0, not channel 1
  for (u32 i = 0; i < scene_gen::mask_points(4); ++i)
    ground.words[i + 1] = 255;
  scene_gen::Context ctx;
  ctx.tile_size = 4;
  ctx.ground.context = &ground;
  ctx.ground.masks_fn = [](const void* s, scene_gen::GroundMasks& out, std::string*) {
    out = {&k_masks, s};
    return true;
  };
  flora::SwardPlacements p;
  p.layer = 1;
  p.min_x = -1;
  p.max_x = 1;
  flora::SwardFamily family;
  family.near.push_back("near.clusters");
  family.cards.push_back("cards.clusters");
  p.families.push_back(family);
  const auto* gen = scene_gen::GeneratorRegistry::global().find_placement("sward");
  REQUIRE(gen != nullptr);
  void* state = nullptr;
  std::string error;
  REQUIRE_MESSAGE(gen->open(schema::to_json(p), ctx, &state, &error), error);
  scene_gen::Placements first, other, again;
  REQUIRE(gen->tile(state, {-1, 0}, ctx, first, &error));
  REQUIRE(gen->tile(state, {1, 0}, ctx, other, &error));
  REQUIRE(gen->tile(state, {-1, 0}, ctx, again, &error));
  REQUIRE(first.instances.size() == 16);
  REQUIRE(again.instances.size() == 16);
  for (u32 i = 0; i < 16; ++i) {
    CHECK(first.instances[i].id == i + 1);
    CHECK(first.instances[i].id == again.instances[i].id);
    CHECK(first.instances[i].position.x == again.instances[i].position.x);
    CHECK(first.instances[i].id != other.instances[i].id);
    CHECK(first.instances[i].handoff == 0);  // a read outside a world: the near form alone
  }
  // G136: the inner ring places each patch as its near form and, after every near form, as its
  // card, the two named for the renderer's hand-off by distance.
  ctx.ring = 0;
  REQUIRE(gen->tile(state, {-1, 0}, ctx, again, &error));
  REQUIRE(again.instances.size() == 32);
  for (u32 i = 0; i < 16; ++i) {
    CHECK(std::memcmp(&again.instances[i].position, &first.instances[i].position,
                      sizeof(first.instances[i].position)) == 0);
    CHECK(again.instances[i].id == first.instances[i].id);
    CHECK(again.instances[i].mesh == 0);
    CHECK(again.instances[i].handoff == scene_gen::k_handoff_near);
    const scene_gen::Placement& card = again.instances[16 + i];
    CHECK(card.mesh == 1);
    CHECK(card.handoff == scene_gen::k_handoff_far);
    CHECK(card.id == first.instances[i].id);
    CHECK(std::memcmp(&card.position, &first.instances[i].position, sizeof(card.position)) == 0);
  }
  // The inner ring's card is ring 1's card, turn and all (G257: a card keeps the free turn where
  // its near form is settled on a quarter turn).
  const scene_gen::Placements inner = again;
  ctx.ring = 1;
  REQUIRE(gen->tile(state, {-1, 0}, ctx, again, &error));
  REQUIRE(again.instances.size() == 16);
  CHECK(again.instances[0].mesh == 1);
  CHECK(again.instances[0].id == first.instances[0].id);
  CHECK(again.instances[0].handoff == 0);  // the card alone draws at every distance
  for (u32 i = 0; i < 16; ++i) {
    CHECK(again.instances[i].rotation == inner.instances[16 + i].rotation);
    CHECK(std::memcmp(&again.instances[i].position, &inner.instances[16 + i].position,
                      sizeof(again.instances[i].position)) == 0);
  }
  ctx.ring = 2;
  REQUIRE(gen->tile(state, {-1, 0}, ctx, again, &error));
  CHECK(again.instances.empty());
  ctx.ring = 0;
  for (u32 i = 0; i < scene_gen::mask_points(4); ++i)
    ground.words[i + 1] = 255u << 8;
  REQUIRE(gen->tile(state, {-1, 0}, ctx, again, &error));
  CHECK(again.instances.empty());
  gen->close(state);
}

namespace {
constexpr f64 k_tan10 = 0.17632698070846498;
constexpr f64 k_tan20 = 0.36397023426620234;
f64 rising_20(const void*, i64 x_mm, i64) noexcept {
  return k_tan20 * static_cast<f64>(x_mm) * .001;
}
f64 rising_10(const void*, i64 x_mm, i64) noexcept {
  return k_tan10 * static_cast<f64>(x_mm) * .001;
}
f64 level(const void*, i64, i64) noexcept { return 3.0; }

// One 64 m tile of 1 m patches over `surface`, placed with `max_tilt_deg`: all grass, or (G257)
// grass at `weight` of 255 everywhere with a class at half density below the full one.
struct Meadow {
  MaskGround ground;
  scene_gen::Context ctx;
  flora::SwardPlacements p;
  void* state = nullptr;
  const scene_gen::PlacementGeneratorDesc* gen = nullptr;
  Meadow(scene_gen::HeightFn surface, f32 max_tilt_deg, u32 weight = 255, bool blocks = false,
         const scene_gen::GroundMaskOps* ops = nullptr) {
    ground.ops = ops;
    ground.info.cells = 64;
    ground.info.spacing_mm = 1000;
    ground.info.palette = 2;
    ground.info.tile_max_x = 0;
    ground.info.tile_max_z = 0;
    ground.words.resize(scene_gen::mask_tile_words(64), 0);
    ground.words[0] = 0xffff0001u;
    for (u32 i = 0; i < scene_gen::mask_points(64); ++i)
      ground.words[i + 1] = weight;
    ctx.tile_size = 64;
    ctx.ground.context = &ground;
    ctx.ground.surface_fn = surface;
    ctx.ground.masks_fn = [](const void* s, scene_gen::GroundMasks& out, std::string*) {
      const scene_gen::GroundMaskOps* own = static_cast<const MaskGround*>(s)->ops;
      out = {own != nullptr ? own : &k_masks, s};
      return true;
    };
    p.layer = 1;
    p.max_tilt_deg = max_tilt_deg;
    p.paint_blocks = blocks;
    flora::SwardFamily family;
    family.near.push_back("near.clusters");
    family.cards.push_back("cards.clusters");
    if (weight != 255) {
      flora::SwardFamily half = family;
      half.density = .5f;
      p.families.push_back(half);
    }
    p.families.push_back(family);
    gen = scene_gen::GeneratorRegistry::global().find_placement("sward");
    std::string error;
    REQUIRE(gen != nullptr);
    REQUIRE_MESSAGE(gen->open(schema::to_json(p), ctx, &state, &error), error);
  }
  ~Meadow() {
    if (gen != nullptr && state != nullptr) gen->close(state);
  }
  scene_gen::Placements tile(u8 ring = scene_gen::k_no_ring) {
    ctx.ring = ring;
    scene_gen::Placements out;
    std::string error;
    REQUIRE_MESSAGE(gen->tile(state, {0, 0}, ctx, out, &error), error);
    return out;
  }
};
// The angle between a patch's up and the world's, degrees.
f64 tilt_deg(const scene_gen::Placement& placed) {
  const Vec3 up = rotate(placed.rotation, Vec3::unit_y());
  return std::acos(std::min(1.0, static_cast<f64>(up.y))) * 57.29577951308232;
}
// A patch's turn on level ground, radians in [0, 2 pi): 2 atan2(q.y, q.w).
f64 yaw_of(const scene_gen::Placement& placed) {
  f64 yaw =
      2.0 * std::atan2(static_cast<f64>(placed.rotation.y), static_cast<f64>(placed.rotation.w));
  return yaw < 0 ? yaw + 6.283185307179586 : yaw;
}
// G257: the share of the ground inside the tile's border cells that no patch's own square (its
// cell, moved and turned with it; the roots' extent) covers, on level ground, from 16 x 16 points a
// cell. The leaves overhang the square; this is the ground a patch's roots leave bare.
f64 bare_share(const scene_gen::Placements& out) {
  const scene_gen::Placement* at[64][64] = {};
  for (const auto& placed : out.instances) {
    const u32 cell = placed.id - 1;
    at[cell / 64][cell % 64] = &placed;
  }
  u64 bare = 0, points = 0;
  for (u32 z = 1; z < 63; ++z)
    for (u32 x = 1; x < 63; ++x)
      for (u32 j = 0; j < 16; ++j)
        for (u32 i = 0; i < 16; ++i) {
          const f64 qx = x + (i + .5) / 16, qz = z + (j + .5) / 16;
          bool covered = false;
          for (u32 dz = z - 1; dz <= z + 1 && !covered; ++dz)
            for (u32 dx = x - 1; dx <= x + 1 && !covered; ++dx) {
              const scene_gen::Placement* p = at[dz][dx];
              if (p == nullptr) continue;
              const f64 yaw = yaw_of(*p), c = std::cos(yaw), s = std::sin(yaw);
              const f64 ox = qx - static_cast<f64>(p->position.x);
              const f64 oz = qz - static_cast<f64>(p->position.z);
              const f64 lx = c * ox - s * oz, lz = s * ox + c * oz;
              covered = std::fabs(lx) <= .5 + 1e-6 && std::fabs(lz) <= .5 + 1e-6;
            }
          bare += covered ? 0 : 1;
          ++points;
        }
  return static_cast<f64>(bare) / static_cast<f64>(points);
}
// T172-2: a mask level of 8 m tiles that counts the reads of each tile, grass on the tiles whose
// x + z is even and no tile at all where x is 7.
struct CountedMasks {
  scene_gen::GroundMaskInfo info;
  Vector<u32> words;
  u32 reads[8][8] = {};
};
const scene_gen::GroundMaskOps k_counted_masks{
    .present = [](const void*, i32 tx, i32) noexcept { return tx != 7; },
    .info =
        [](const void* state, scene_gen::GroundMaskInfo& out) noexcept {
          out = static_cast<const CountedMasks*>(state)->info;
          return true;
        },
    .tile =
        [](const void* state, i32 tx, i32 tz, std::span<u32> out) noexcept {
          auto& g = *const_cast<CountedMasks*>(static_cast<const CountedMasks*>(state));
          ++g.reads[tz][tx];
          if (tx == 7) return false;
          for (u32 i = 0; i < g.words.size(); ++i)
            out[i] = g.words[i];
          if ((tx + tz) % 2 != 0)
            for (u32 i = 1; i < g.words.size(); ++i)
              out[i] = 0;
          return true;
        }};
}  // namespace

// **One read of each mask tile a call covers** (T172-2; flora.md, "Grass sward (G90)"): the
// forest's 64 m tile of 1 m cells over 8 m mask tiles read each mask tile once per row of cells
// (512 reads), and each read is a turn of the level's one lock and, under four workers, a refill
// of its window. A call now reads each of its 64 once, and places what it placed.
TEST_CASE("sward: a tile reads each mask tile it covers once, and places by the right one") {
  CountedMasks ground;
  ground.info.cells = 8;
  ground.info.spacing_mm = 1000;
  ground.info.palette = 2;
  ground.info.tile_max_x = 7;
  ground.info.tile_max_z = 7;
  ground.words.resize(scene_gen::mask_tile_words(8), 0);
  ground.words[0] = 0xffff0001u;
  for (u32 i = 0; i < scene_gen::mask_points(8); ++i)
    ground.words[i + 1] = 255;
  scene_gen::Context ctx;
  ctx.tile_size = 64;
  ctx.ground.context = &ground;
  ctx.ground.surface_fn = level;
  ctx.ground.masks_fn = [](const void* s, scene_gen::GroundMasks& out, std::string*) {
    out = {&k_counted_masks, s};
    return true;
  };
  flora::SwardPlacements p;
  p.layer = 1;
  flora::SwardFamily family;
  family.near.push_back("near.clusters");
  family.cards.push_back("cards.clusters");
  p.families.push_back(family);
  const auto* gen = scene_gen::GeneratorRegistry::global().find_placement("sward");
  REQUIRE(gen != nullptr);
  void* state = nullptr;
  std::string error;
  REQUIRE_MESSAGE(gen->open(schema::to_json(p), ctx, &state, &error), error);
  scene_gen::Placements out;
  REQUIRE_MESSAGE(gen->tile(state, {0, 0}, ctx, out, &error), error);
  for (u32 tz = 0; tz < 8; ++tz)
    for (u32 tx = 0; tx < 8; ++tx)
      CHECK_MESSAGE(ground.reads[tz][tx] == 1, "mask tile ", tx, ",", tz);
  // Grass on the 28 tiles of even x + z with x < 7, every cell of each: 28 * 64 patches, each in
  // the cell its id names and on a tile of even x + z.
  REQUIRE(out.instances.size() == 28u * 64u);
  for (const auto& placed : out.instances) {
    const u32 cell = placed.id - 1;
    const u32 x = cell % 64, z = cell / 64;
    CHECK((x / 8 + z / 8) % 2 == 0);
    CHECK(x / 8 != 7);
    CHECK(std::fabs(placed.position.x - (x + .5)) <= .25);
    CHECK(std::fabs(placed.position.z - (z + .5)) <= .25);
  }
  gen->close(state);
}

TEST_CASE("sward: a patch's place and turn are its hash's, in every ring and request order") {
  Meadow first(&rising_20, 15.0f), second(&rising_20, 15.0f);
  const auto a0 = first.tile(0);
  const auto a1 = first.tile(1);
  const auto b1 = second.tile(1);  // the other order, on a fresh state
  const auto b0 = second.tile(0);
  const auto a0_again = first.tile(0);
  // Ring 0 is the near forms and then their cards (G136); ring 1 the cards alone.
  REQUIRE(a0.instances.size() == 2 * 64 * 64);
  REQUIRE(a1.instances.size() == 64 * 64);
  for (u32 i = 0; i < a1.instances.size(); ++i) {
    const auto same = [&](const scene_gen::Placement& l, const scene_gen::Placement& r) {
      return l.id == r.id && std::memcmp(&l.position, &r.position, sizeof(l.position)) == 0 &&
             l.rotation == r.rotation && l.scale == r.scale;
    };
    // The card (ring 0's second half, ring 1's whole) is ring 1's in every order; the near form
    // shares its id and place, and on this settled field turns by quarters where the card is free.
    const scene_gen::Placement& card = a0.instances[64 * 64 + i];
    CHECK(same(a0.instances[i], a0_again.instances[i]));
    CHECK(same(card, a1.instances[i]));
    CHECK(same(a0.instances[i], b0.instances[i]));
    CHECK(same(card, b1.instances[i]));
    CHECK(card.id == a0.instances[i].id);
    CHECK(std::memcmp(&card.position, &a0.instances[i].position, sizeof(card.position)) == 0);
  }
}

// G257 (grass-sward.md, "Cells that tile and a ground image that wraps"): where every cell's class
// is certain the patches tile the ground: each at its cell's centre, turned a whole number of
// quarter turns, four ways alike, and no point of the ground outside every patch's square. Turned
// freely and moved up to a quarter cell, as they were, they left bare the share `bare_share` reads
// (0.159 of it on this tile), which a walker saw as the flat ground image through the gaps.
TEST_CASE("sward: cells of a certain class tile the ground a quarter turn at a time (G257)") {
  Meadow meadow(&level, 15.0f);
  const auto out = meadow.tile();
  REQUIRE(out.instances.size() == 64 * 64);
  u32 quarters[4] = {};
  for (const auto& placed : out.instances) {
    const u32 cell = placed.id - 1;
    CHECK(placed.position.x == static_cast<f64>(cell % 64) + .5);
    CHECK(placed.position.z == static_cast<f64>(cell / 64) + .5);
    const f64 q = yaw_of(placed) / 1.5707963267948966;
    const f64 whole = std::floor(q + .5);
    CHECK(std::fabs(q - whole) < 1e-5);
    ++quarters[static_cast<u32>(whole) % 4];
  }
  // 4096 turns: each quarter holds 1024 (sigma 28).
  for (u32 count : quarters) {
    CHECK(count > 1024 - 120);
    CHECK(count < 1024 + 120);
  }
  CHECK(bare_share(out) < 1e-3);
  // The card keeps the free turn: its planes on the world's X and Z in every cell were the banding
  // the free turn was added against. 4096 cards: each eighth of the circle holds 512 (sigma 21);
  // on quarter turns four eighths would hold none.
  const auto cards = meadow.tile(1);
  REQUIRE(cards.instances.size() == 64 * 64);
  u32 eighths[8] = {};
  for (const auto& card : cards.instances)
    ++eighths[std::min(7u, static_cast<u32>(yaw_of(card) / 6.283185307179586 * 8))];
  for (u32 count : eighths) {
    CHECK(count > 512 - 90);
    CHECK(count < 512 + 90);
  }
}

// G257: a mask code within half a step of a class's density is that class's, on either side, and
// the cell draws it for certain. 128 and 127 of 255 lie 1/510 above and below the half class: at a
// tolerance of 1/512 neither settled and every patch moved off its centre; handed the code's own
// density rather than the class's, the pick at 128 drew the full class in about 16 of the 4096
// cells (t = 0.0039) and at 127 drew nothing in about 16 (t = 0.996).
TEST_CASE("sward: a code half a mask step from a class settles on it, for certain (G257)") {
  for (const u32 weight : {128u, 127u}) {
    CAPTURE(weight);
    Meadow meadow(&level, 15.0f, weight);
    const auto out = meadow.tile();
    REQUIRE(out.instances.size() == 64 * 64);
    u32 off_centre = 0, off_quarter = 0, other_mesh = 0, thinned = 0;
    for (const auto& placed : out.instances) {
      const u32 cell = placed.id - 1;
      if (placed.position.x != static_cast<f64>(cell % 64) + .5 ||
          placed.position.z != static_cast<f64>(cell / 64) + .5)
        ++off_centre;
      const f64 q = yaw_of(placed) / 1.5707963267948966;
      if (std::fabs(q - std::floor(q + .5)) >= 1e-5) ++off_quarter;
      // The half family's near form is mesh 0 (its card 1; the full family's near 2, card 3).
      if (placed.mesh != 0) ++other_mesh;
      // G272: a cell at its class's density is the class whole, a share of one: main's bytes.
      if (placed.handoff != 0) ++thinned;
    }
    CHECK(off_centre == 0);
    CHECK(off_quarter == 0);
    CHECK(other_mesh == 0);
    CHECK(thinned == 0);
  }
}

namespace {
// G272: the drawn density of a placed near form in the two-class meadow (mesh 0 the half class's,
// mesh 2 the full's; a card one more): its class times the share its thinning code keeps, which is
// what the renderer's keep draws of it in expectation (`gfx::handoff_density`).
f64 drawn_density(const scene_gen::Placement& placed) {
  const f64 at = placed.mesh >= 2 ? 1.0 : 0.5;
  const u32 code = scene_gen::handoff_thinning(placed.handoff);
  return at * static_cast<f64>(31 - code) / 31.0;
}
// Every level of a 64-cell mask's chain, row by row (x fastest), painted by column.
template <typename Paint>
void paint_columns(MaskGround& ground, Paint paint) {
  for (u32 m = 0; m < scene_gen::mask_mips(64); ++m) {
    const u32 side = scene_gen::mask_mip_side(64, m), base = scene_gen::mask_mip_offset(64, m);
    for (u32 i = 0; i < side * side; ++i)
      ground.words[base + i + 1] = paint(i % side, side);
  }
}
}  // namespace

// **Fault (a), mended** (G257 stated it for G272; grass-sward.md, "Classes that meet within a
// cell"): a field painted full on its western half and 42 of 255 (the walked meadow's blob) on its
// eastern, between no class and the half one. The eastern cells drew the half class or nothing by
// whole cells, right up to the step (the pick's odds 0.329 for the half class; ring 1's cards still
// draw so). They now draw the half class in every cell, thinned to the paint: a share of 0.329,
// codes 20 and 21 by the cell's hash, which average it.
TEST_CASE("sward: a step in the painted density thins the class above it, cell by cell (G272)") {
  Meadow meadow(&level, 15.0f, 42);
  paint_columns(meadow.ground, [](u32 x, u32 side) { return x < side / 2 ? 255u : 42u; });
  const auto out = meadow.tile();
  u32 full = 0, half = 0, none = 64 * 2;
  f64 east_sum = 0;
  u32 east = 0;
  for (const auto& placed : out.instances) {
    const u32 cell = placed.id - 1;
    const u32 x = cell % 64;
    // Every patch tiles: at its cell's centre, a whole number of quarter turns.
    CHECK(placed.position.x == static_cast<f64>(x) + .5);
    CHECK(placed.position.z == static_cast<f64>(cell / 64) + .5);
    const f64 q = yaw_of(placed) / 1.5707963267948966;
    CHECK(std::fabs(q - std::floor(q + .5)) < 1e-5);
    if (x >= 32) {
      const u32 code = scene_gen::handoff_thinning(placed.handoff);
      CHECK(placed.mesh == 0);
      CHECK((code == 20 || code == 21));
      east_sum += drawn_density(placed);
      ++east;
    }
    if (x != 32 && x != 33) continue;  // the two columns of cells east of the step
    --none;
    if (placed.mesh == 2) ++full;
    if (placed.mesh == 0) ++half;
  }
  MESSAGE("the two columns of cells east of the step: ", full, " full, ", half, " half, ", none,
          " bare, of 128");
  CHECK(full == 0);
  CHECK(half == 128);
  CHECK(none == 0);
  // The eastern half's drawn density is the paint's, 42 of 255, to the dither's noise: 2048 cells
  // of a code rounded up with probability 0.79 (sigma of the mean 1.4e-4).
  REQUIRE(east == 32u * 64u);
  CHECK(std::fabs(east_sum / east - 42.0 / 255.0) < 1e-3);
}

// G272: a field painted from nothing on its west edge to full on its east, one step of the mask a
// metre. The inner ring and a whole read draw each cell's class above its paint, thinned to it, so
// the drawn density climbs the gradient cell by cell; ring 1's cards keep the pick between the two
// classes on either side, which steps by whole cells. Measured: neighbouring cells along the
// gradient differ by `pair contrast` (|a - b| over their mean, the cells 8 to 63 m east of the
// edge, past the thinnest metres where a mean of nearly nothing makes any step a large one).
// Measured (MSVC, 2026-12-05): the share 0.038 and a worst column step of 0.020; with the share
// taken out of the placement, the inner ring's 0.458 and 0.133, the pick's. The bounds lie between.
TEST_CASE("sward: a painted gradient climbs cell by cell, where the pick stepped (G272)") {
  Meadow meadow(&level, 15.0f, 42);
  paint_columns(meadow.ground, [](u32 x, u32 side) { return x * 255u / (side - 1); });
  const auto shared = meadow.tile();
  const auto cards = meadow.tile(1);
  f64 grid[2][64][64] = {};  // [ring 0 near forms, ring 1 cards][z][x]: drawn density, 0 bare
  for (const auto& placed : shared.instances) {
    if (scene_gen::handoff_role(placed.handoff) == scene_gen::k_handoff_far) continue;
    const u32 cell = placed.id - 1;
    grid[0][cell / 64][cell % 64] = drawn_density(placed);
  }
  for (const auto& placed : cards.instances) {
    CHECK(scene_gen::handoff_thinning(placed.handoff) == 0);  // past the pool: no share
    const u32 cell = placed.id - 1;
    grid[1][cell / 64][cell % 64] = placed.mesh >= 2 ? 1.0 : 0.5;
  }
  f64 contrast[2] = {}, mean[2] = {};
  u32 pairs = 0;
  for (u32 z = 0; z < 64; ++z) {
    for (u32 x = 0; x < 64; ++x) {
      for (u32 r = 0; r < 2; ++r)
        mean[r] += grid[r][z][x] / 4096.0;
      if (x < 8 || x == 63) continue;
      ++pairs;
      for (u32 r = 0; r < 2; ++r) {
        const f64 a = grid[r][z][x], b = grid[r][z][x + 1];
        contrast[r] += a + b > 0 ? std::fabs(a - b) / ((a + b) / 2) : 0.0;
      }
    }
  }
  contrast[0] /= pairs;
  contrast[1] /= pairs;
  // The column means climb with the paint: each within the dither's noise of the column before.
  f64 worst_step = 0;
  for (u32 x = 1; x < 64; ++x) {
    f64 a = 0, b = 0;
    for (u32 z = 0; z < 64; ++z) {
      a += grid[0][z][x - 1] / 64;
      b += grid[0][z][x] / 64;
    }
    worst_step = std::max(worst_step, std::fabs(b - a));
  }
  MESSAGE("pair contrast along the gradient: share ", contrast[0], ", the pick (ring 1) ",
          contrast[1], "; mean drawn ", mean[0], " and ", mean[1], "; worst column step ",
          worst_step);
  CHECK(contrast[0] < 0.08);
  CHECK(contrast[1] > 0.4);
  CHECK(std::fabs(mean[0] - mean[1]) < 0.015);  // both unbiased over the field
  CHECK(worst_step < 0.025);                    // the paint climbs 0.0157 a metre
}

// **G278: a painted edge across the cells, drawn along the paint** (grass-sward.md, "A painted edge
// that is not the cell grid"). A trail's edge as the walked meadow paints one: full west of a line
// that climbs 0.6 m east a metre north, none east of it, on a mask of whole metres. A cell the line
// crosses is between classes; with G272's even share its drawn density was one number over the
// whole square, so the edge stepped by whole cells. Each such cell now carries the edge bit, the
// class at its densest point, and the code and quarter turn that lay `scene_gen::edge_share` along
// its paint: sampled 16 x 16 a cell over the cells the line crosses, the drawn density's mean
// distance from the paint's own (bilinear, as the ground reads it) is `laid`; the cell's mean
// paint drawn evenly over it, G272's share before its rounding, is `even`. Measured (MSVC,
// 2026-12-06): 101 cells crossed, 103 edges (the nine points see a crossing the corners miss),
// laid 0.108 and even 0.197; with `fit_edge` taken out every cell draws its share evenly and laid
// is even's. The laid error is mostly the feather's: this mask's points are a metre apart, so the
// paint's ramp is a metre wide where the shape's is half that (the walked meadow's mask is half a
// metre). The bounds lie between.
TEST_CASE("sward: a painted edge across the cells is drawn along the paint's line (G278)") {
  Meadow meadow(&level, 0.0f, 42);
  const auto painted = [](f64 x, f64 z) { return x < 20.0 + 0.6 * z ? 1.0 : 0.0; };
  const u32 side = scene_gen::mask_mip_side(64, 0);
  for (u32 i = 0; i < side * side; ++i)
    meadow.ground.words[scene_gen::mask_mip_offset(64, 0) + i + 1] =
        painted(i % side, i / side) > 0 ? 255u : 0u;
  const auto out = meadow.tile();
  const scene_gen::Placement* at[64][64] = {};
  u32 edges = 0, twice = 0;
  for (const auto& placed : out.instances) {
    const u32 cell = placed.id - 1;
    // G282: the far side of a trail's edge is bare, so no cover is drawn beneath it.
    if (at[cell / 64][cell % 64] != nullptr) ++twice;
    at[cell / 64][cell % 64] = &placed;
    // Every patch still tiles: at its cell's centre, a whole number of quarter turns.
    CHECK(placed.position.x == static_cast<f64>(cell % 64) + .5);
    CHECK(placed.position.z == static_cast<f64>(cell / 64) + .5);
    const f64 q = yaw_of(placed) / 1.5707963267948966;
    CHECK(std::fabs(q - std::floor(q + .5)) < 1e-5);
    if ((placed.handoff & scene_gen::k_handoff_edge) != 0) ++edges;
  }
  // The drawn density at (x, z) of the cell's own patch: its class times its share, evenly, or laid
  // across its square in its own frame where the bit says (`scene_gen::edge_share`).
  const auto drawn = [&](f64 x, f64 z) {
    const scene_gen::Placement* placed =
        at[std::min(63, static_cast<i32>(z))][std::min(63, static_cast<i32>(x))];
    if (placed == nullptr) return 0.0;
    const f64 class_density = placed->mesh >= 2 ? 1.0 : 0.5;
    const u32 code = scene_gen::handoff_thinning(placed->handoff);
    if ((placed->handoff & scene_gen::k_handoff_edge) == 0)
      return class_density * static_cast<f64>(31 - code) / 31.0;
    const Vec3 ax = rotate(placed->rotation, Vec3::unit_x());
    const Vec3 az = rotate(placed->rotation, Vec3::unit_z());
    const f64 dx = x - placed->position.x, dz = z - placed->position.z;
    const f64 u = dx * static_cast<f64>(ax.x) + dz * static_cast<f64>(ax.z);
    const f64 v = dx * static_cast<f64>(az.x) + dz * static_cast<f64>(az.z);
    return class_density *
           static_cast<f64>(scene_gen::edge_share(code, static_cast<f32>(u), static_cast<f32>(v)));
  };
  f64 laid = 0, even = 0;
  u32 samples = 0, crossed = 0;
  for (u32 cz = 0; cz < 63; ++cz) {
    for (u32 cx = 0; cx < 63; ++cx) {
      const f64 c00 = painted(cx, cz), c10 = painted(cx + 1, cz);
      const f64 c01 = painted(cx, cz + 1), c11 = painted(cx + 1, cz + 1);
      if (c00 == c10 && c00 == c01 && c00 == c11) continue;  // the line does not cross it
      ++crossed;
      const f64 centre = (c00 + c10 + c01 + c11) / 4;  // G272's even share, unrounded
      for (u32 j = 0; j < 16; ++j) {
        for (u32 i = 0; i < 16; ++i) {
          const f64 fu = (i + .5) / 16, fv = (j + .5) / 16;
          const f64 truth =
              (c00 * (1 - fu) + c10 * fu) * (1 - fv) + (c01 * (1 - fu) + c11 * fu) * fv;
          laid += std::fabs(drawn(cx + fu, cz + fv) - truth);
          even += std::fabs(centre - truth);
          ++samples;
        }
      }
    }
  }
  laid /= samples;
  even /= samples;
  MESSAGE("cells the line crosses: ", crossed, ", edge cells ", edges,
          "; mean distance from the paint, laid ", laid, ", even ", even);
  CHECK(twice == 0);
  CHECK(crossed > 60);
  CHECK(edges >= crossed - 4);
  CHECK(laid < 0.15);
  CHECK(even > 0.17);
}

// **G282: a painted step between two covers keeps the thinner cover under its line**
// (grass-sward.md, "A step between two covers"). The walked meadow's blob as it paints it: a disc
// of 17 x 17 points of its half-metre mask at 42 of 255, its corners cut four, three, two and one
// points deep, in a field painted full, over its four classes (0.25 to 1). A cell the disc's border
// crosses spans 0.835 of the full class, so it is an edge (G278) drawn from the full class at its
// densest point; the shape keeps nothing past its line, so the blob's side of the line drew bare
// soil where its paint is 42 of 255: a strip along the disc's straight sides and a wedge most of a
// cell wide where a corner's single full point turned the line to the diagonal. The case prints
// each border cell's nine points (of 255), and each patch the cell places: its class, even or edge,
// its code and its quarter turn. Sampled 16 x 16 a cell over the border cells, the drawn density
// (each patch's class times its share, or its shape laid in its own frame) is held at or above the
// cell's thinnest painted point less one step of the thinner class's code (`under`), and its mean
// distance from the paint is printed beside the even share's. Measured (MSVC, 2026-12-07), before
// the mend: 36 border cells, 840 of their 9,216 samples under the floor, the worst 0.165 under (the
// eight corner cells a diagonal line crosses, code 28, the blob's half drawn at none); the drawn
// density 0.043 from the paint on the mean, the even share 0.185. With the cover beneath each edge
// (`fit_edge` lays the rise above the thinnest point, the placement draws that point's paint under
// it): none under, the worst 0.003 (the quarter class's code rounding), the mean 0.074; with the
// cover's patch not placed, 1,405 under and the mean 0.129.
TEST_CASE("sward: a step between two covers keeps the thinner one under the edge (G282)") {
  constexpr u32 k_points = 129;  // one 64 m mask tile of 128 half-metre steps
  constexpr u32 k_blob = 24;     // the disc's first point, 12 m from the tile's corner
  MaskGround ground;
  ground.info.cells = 128;
  ground.info.spacing_mm = 500;
  ground.info.palette = 2;
  ground.info.tile_max_x = 0;
  ground.info.tile_max_z = 0;
  ground.words.resize(scene_gen::mask_tile_words(128), 0);
  ground.words[0] = 0xffff0001u;
  const auto weight = [&](u32 i, u32 j) -> u32 {
    if (i < k_blob || j < k_blob || i > k_blob + 16 || j > k_blob + 16) return 255;
    const u32 r = j - k_blob;
    const u32 inset = r < 4 ? 4 - r : (r > 12 ? r - 12 : 0);
    return i >= k_blob + inset && i <= k_blob + 16 - inset ? 42u : 255u;
  };
  for (u32 m = 0; m < scene_gen::mask_mips(128); ++m) {
    const u32 side = scene_gen::mask_mip_side(128, m), base = scene_gen::mask_mip_offset(128, m);
    for (u32 i = 0; i < side * side; ++i)
      ground.words[base + i + 1] = m == 0 ? weight(i % side, i / side) : 255u;
  }
  REQUIRE(scene_gen::mask_mip_side(128, 0) == k_points);
  scene_gen::Context ctx;
  ctx.tile_size = 64;
  ctx.ground.context = &ground;
  ctx.ground.surface_fn = level;
  ctx.ground.masks_fn = [](const void* s, scene_gen::GroundMasks& out, std::string*) {
    out = {&k_masks, s};
    return true;
  };
  flora::SwardPlacements p;
  p.layer = 1;
  for (const f32 density : {.25f, .5f, .75f, 1.0f}) {
    flora::SwardFamily family;
    family.density = density;
    family.near.push_back("near.clusters");
    family.cards.push_back("cards.clusters");
    p.families.push_back(family);
  }
  const auto* gen = scene_gen::GeneratorRegistry::global().find_placement("sward");
  REQUIRE(gen != nullptr);
  void* state = nullptr;
  std::string error;
  REQUIRE_MESSAGE(gen->open(schema::to_json(p), ctx, &state, &error), error);
  scene_gen::Placements out, ring0;
  ctx.ring = scene_gen::k_no_ring;
  const bool tiled = gen->tile(state, {0, 0}, ctx, out, &error);
  ctx.ring = 0;
  const bool tiled0 = gen->tile(state, {0, 0}, ctx, ring0, &error);
  gen->close(state);
  REQUIRE_MESSAGE(tiled, error);
  REQUIRE_MESSAGE(tiled0, error);
  // The inner ring places the whole read's near forms and after them a card of each (G136): a
  // cover beneath an edge has its card too, at its own share, on the edge's card's free turn.
  const u32 nears = out.instances.size();
  REQUIRE(ring0.instances.size() == 2 * nears);
  u32 covers = 0;
  for (u32 i = 0; i < nears; ++i) {
    const scene_gen::Placement& whole = out.instances[i];
    const scene_gen::Placement& inner = ring0.instances[i];
    const scene_gen::Placement& card = ring0.instances[nears + i];
    CHECK(inner.id == whole.id);
    CHECK(inner.mesh == whole.mesh);
    CHECK(inner.handoff == (whole.handoff | scene_gen::k_handoff_near));
    CHECK(card.id == whole.id);
    CHECK(scene_gen::handoff_role(card.handoff) == scene_gen::k_handoff_far);
    CHECK(std::memcmp(&card.position, &whole.position, sizeof(whole.position)) == 0);
    if (i > 0 && whole.id == out.instances[i - 1].id &&
        (out.instances[i - 1].handoff & scene_gen::k_handoff_edge) != 0) {
      ++covers;
      CHECK(scene_gen::handoff_thinning(card.handoff) ==
            scene_gen::handoff_thinning(whole.handoff));
      CHECK(std::memcmp(&card.rotation, &ring0.instances[nears + i - 1].rotation,
                        sizeof(card.rotation)) == 0);
    }
  }
  MESSAGE("covers beneath an edge: ", covers);
  CHECK(covers > 0);
  Vector<const scene_gen::Placement*> at[64][64];
  for (const auto& placed : out.instances) {
    const u32 cell = placed.id - 1;
    at[cell / 64][cell % 64].push_back(&placed);
  }
  // A patch's class from its near mesh (each family one near form and one card, in order).
  const auto class_of = [](const scene_gen::Placement& placed) {
    return 0.25 * static_cast<f64>(placed.mesh / 2 + 1);
  };
  const auto drawn = [&](f64 x, f64 z) {
    f64 sum = 0;
    for (const scene_gen::Placement* placed :
         at[std::min(63, static_cast<i32>(z))][std::min(63, static_cast<i32>(x))]) {
      const u32 code = scene_gen::handoff_thinning(placed->handoff);
      if ((placed->handoff & scene_gen::k_handoff_edge) == 0) {
        sum += class_of(*placed) * static_cast<f64>(31 - code) / 31.0;
        continue;
      }
      const Vec3 ax = rotate(placed->rotation, Vec3::unit_x());
      const Vec3 az = rotate(placed->rotation, Vec3::unit_z());
      const f64 dx = x - placed->position.x, dz = z - placed->position.z;
      const f64 u = dx * static_cast<f64>(ax.x) + dz * static_cast<f64>(ax.z);
      const f64 v = dx * static_cast<f64>(az.x) + dz * static_cast<f64>(az.z);
      sum += class_of(*placed) * static_cast<f64>(scene_gen::edge_share(code, static_cast<f32>(u),
                                                                        static_cast<f32>(v)));
    }
    return sum;
  };
  u32 border = 0, samples = 0, under = 0;
  f64 worst = 0, laid = 0, even = 0;
  for (u32 cz = 0; cz < 64; ++cz) {
    for (u32 cx = 0; cx < 64; ++cx) {
      f64 nine[9];
      f64 lo = 1, hi = 0, mean = 0;
      for (u32 j = 0; j < 3; ++j) {
        for (u32 i = 0; i < 3; ++i) {
          nine[3 * j + i] = static_cast<f64>(weight(2 * cx + i, 2 * cz + j)) / 255.0;
          lo = std::min(lo, nine[3 * j + i]);
          hi = std::max(hi, nine[3 * j + i]);
        }
      }
      if (lo == hi) continue;
      ++border;
      // The paint, bilinear between the half-metre points, as the ground and the sward read it.
      const auto paint = [&](f64 fu, f64 fv) {
        const u32 i = fu < .5 ? 0u : 1u, j = fv < .5 ? 0u : 1u;
        const f64 a = 2 * fu - i, b = 2 * fv - j;
        return (nine[3 * j + i] * (1 - a) + nine[3 * j + i + 1] * a) * (1 - b) +
               (nine[3 * j + i + 3] * (1 - a) + nine[3 * j + i + 4] * a) * b;
      };
      for (u32 j = 0; j < 16; ++j)
        for (u32 i = 0; i < 16; ++i)
          mean += paint((i + .5) / 16, (j + .5) / 16) / 256;
      // One step of the thinner side's class code: what rounding its share may take off.
      const f64 step = 0.25 * std::ceil(lo / 0.25 - 1e-9) / 31.0 + 1e-6;
      f64 low = 1e9;
      for (u32 j = 0; j < 16; ++j) {
        for (u32 i = 0; i < 16; ++i) {
          const f64 fu = (i + .5) / 16, fv = (j + .5) / 16;
          const f64 d = drawn(cx + fu, cz + fv);
          low = std::min(low, d - lo);
          if (d < lo - step) ++under;
          worst = std::max(worst, lo - d);
          laid += std::fabs(d - paint(fu, fv));
          even += std::fabs(mean - paint(fu, fv));
          ++samples;
        }
      }
      std::string line;
      for (const f64 v : nine)
        line += std::to_string(static_cast<u32>(v * 255 + .5)) + " ";
      line += "|";
      for (const scene_gen::Placement* placed : at[cz][cx]) {
        const f64 q = yaw_of(*placed) / 1.5707963267948966;
        line += " class " + std::to_string(class_of(*placed)).substr(0, 4) +
                ((placed->handoff & scene_gen::k_handoff_edge) != 0 ? " edge" : " even") +
                " code " + std::to_string(scene_gen::handoff_thinning(placed->handoff)) + " turn " +
                std::to_string(static_cast<u32>(std::floor(q + .5)) % 4) + ";";
      }
      MESSAGE("cell (", cx, ", ", cz, ") nine ", line, " lowest drawn less the floor ", low);
    }
  }
  laid /= samples;
  even /= samples;
  MESSAGE("border cells ", border, ": ", under, " of ", samples, " samples under the floor, worst ",
          worst, "; mean distance from the paint, laid ", laid, ", even ", even);
  CHECK(border == 36);
  CHECK(under == 0);
  CHECK(laid < 0.1);  // the near side still follows the paint (the even share is 0.185 from it)
}

// **G308, stage 1: a block reads back as the paint, under any quarter turn**
// (docs/experiments/sward-brush-paint.md, "How a shared patch is cut below the cell"). At a texel's
// centre the share is the texel's, between centres the bilinear, and past the outermost centres
// the outer texel's: a root never leaves its cell.
TEST_CASE("sward: a paint block's share is its texels', bilinear and clamped (G308)") {
  scene_gen::PaintBlock block;
  block.side = 8;
  block.half_m = 0.5f;
  for (u32 t = 0; t < 64; ++t)
    block.share[t] = static_cast<u8>((t % 8) * 32 + (t / 8));
  const auto centre = [](u32 i) { return (static_cast<f32>(i) + 0.5f) * 0.125f - 0.5f; };
  for (u32 j = 0; j < 8; ++j)
    for (u32 i = 0; i < 8; ++i)
      CHECK(scene_gen::paint_block_share(block, centre(i), centre(j)) ==
            doctest::Approx(static_cast<f64>(block.share[8 * j + i]) / 255.0).epsilon(1e-6));
  // Halfway between two centres along x: their mean.
  CHECK(scene_gen::paint_block_share(block, 0.0f, centre(2)) ==
        doctest::Approx(
            (static_cast<f64>(block.share[8 * 2 + 3]) + static_cast<f64>(block.share[8 * 2 + 4])) /
            510.0)
            .epsilon(1e-6));
  // The corner of the square, and beyond it: the corner texel's.
  CHECK(scene_gen::paint_block_share(block, -0.5f, -0.5f) ==
        doctest::Approx(static_cast<f64>(block.share[0]) / 255.0).epsilon(1e-6));
  CHECK(scene_gen::paint_block_share(block, 0.7f, 0.7f) ==
        doctest::Approx(static_cast<f64>(block.share[63]) / 255.0).epsilon(1e-6));
}

namespace {
// G308's fixtures: G278's line, full west of x = 20 + 0.6 z and none east of it, read exactly at a
// point by the level's point read (where the provider holds the shape), or on a mask of whole
// metres as G278's case paints it.
f64 g308_line(f64 x, f64 z) { return x < 20.0 + 0.6 * z ? 1.0 : 0.0; }
const scene_gen::GroundMaskOps k_line_point_masks{
    .present = [](const void*, i32, i32) noexcept { return true; },
    .info =
        [](const void* state, scene_gen::GroundMaskInfo& out) noexcept {
          out = static_cast<const MaskGround*>(state)->info;
          return true;
        },
    .tile =
        [](const void* state, i32, i32, std::span<u32> out) noexcept {
          const auto& g = *static_cast<const MaskGround*>(state);
          for (u32 i = 0; i < g.words.size(); ++i)
            out[i] = g.words[i];
          return true;
        },
    .point =
        [](const void*, i64 x_mm, f64 x_frac, i64 z_mm, f64 z_frac, u32 layer,
           f32& weight) noexcept {
          weight = 0.0f;
          if (layer != 1) return false;
          weight = static_cast<f32>(g308_line((static_cast<f64>(x_mm) + x_frac) * .001,
                                              (static_cast<f64>(z_mm) + z_frac) * .001));
          return true;
        }};
// What one tile with blocks draws: each cell's patch by id, its block if it has one, and the drawn
// density at a world point (the patch's class times the block's share at the point in the patch's
// frame, or times its even share).
struct G308Drawn {
  const scene_gen::Placement* at[64][64] = {};
  const scene_gen::PaintBlock* laid[64][64] = {};
  u32 blocks = 0, edges = 0, off_centre = 0;
  explicit G308Drawn(const scene_gen::Placements& out) {
    u32 previous = 0;
    for (const auto& placed : out.instances) {
      const u32 cell = placed.id - 1;
      at[cell / 64][cell % 64] = &placed;
      if ((placed.handoff & scene_gen::k_handoff_edge) != 0) ++edges;
      const f64 q = yaw_of(placed) / 1.5707963267948966;
      if (placed.position.x != static_cast<f64>(cell % 64) + .5 ||
          placed.position.z != static_cast<f64>(cell / 64) + .5 ||
          std::fabs(q - std::floor(q + .5)) > 1e-5)
        ++off_centre;
    }
    for (const auto& block : out.blocks) {
      REQUIRE(block.instance < out.instances.size());
      CHECK((blocks == 0 || block.instance > previous));  // in the instances' order
      previous = block.instance;
      const scene_gen::Placement& placed = out.instances[block.instance];
      // Stage 2 (2026-12-20): the patch carries its block's mean as its thinning code, one at
      // least, for a reader with no block; a reader with one reads the block in its place.
      const u32 code = scene_gen::handoff_thinning(placed.handoff);
      CHECK(code >= 1u);
      CHECK(code <= 30u);
      f64 mean = 0;
      for (u32 t = 0; t < block.side * block.side; ++t)
        mean += static_cast<f64>(block.share[t]) / 255.0;
      mean /= static_cast<f64>(block.side * block.side);
      const f64 kept = (31.0 - static_cast<f64>(code)) / 31.0;
      CHECK(std::fabs(kept - std::clamp(mean, 1.0 / 31.0, 30.0 / 31.0)) <= 0.5 / 31.0 + 1e-3);
      const u32 cell = placed.id - 1;
      laid[cell / 64][cell % 64] = &block;
      ++blocks;
    }
  }
  f64 operator()(f64 x, f64 z) const {
    const i32 cx = std::min(63, static_cast<i32>(x)), cz = std::min(63, static_cast<i32>(z));
    const scene_gen::Placement* placed = at[cz][cx];
    if (placed == nullptr) return 0.0;
    const f64 class_density = placed->mesh >= 2 ? 1.0 : 0.5;
    const scene_gen::PaintBlock* block = laid[cz][cx];
    if (block == nullptr)
      return class_density * static_cast<f64>(31 - scene_gen::handoff_thinning(placed->handoff)) /
             31.0;
    const Vec3 ax = rotate(placed->rotation, Vec3::unit_x());
    const Vec3 az = rotate(placed->rotation, Vec3::unit_z());
    const f64 dx = x - placed->position.x, dz = z - placed->position.z;
    const f64 u = dx * static_cast<f64>(ax.x) + dz * static_cast<f64>(ax.z);
    const f64 v = dx * static_cast<f64>(az.x) + dz * static_cast<f64>(az.z);
    return class_density * static_cast<f64>(scene_gen::paint_block_share(
                               *block, static_cast<f32>(u), static_cast<f32>(v)));
  }
};
}  // namespace

// **G308, stage 1: a painted edge laid below the cell by a block**
// (docs/experiments/sward-brush-paint.md, "How a shared patch is cut below the cell").
// G278's case's line and its measure, with `paint_blocks` on: every cell the paint is uneven
// across draws the class at its densest texel and a block of 12.5 cm texels of that class's
// share, turned with the patch, in place of the coded line and its fit; still at its centre on a
// quarter turn, with no edge bit. Over the cells the line crosses, sampled 16 x 16 a cell, the drawn density's mean
// distance from the paint as the mask's bilinear makes it is `lattice` (G278's coded line drew it
// at 0.108, the even share at 0.197). And with the level's point read holding the line itself, the
// distance from the line is `exact`, against `coarse`, the lattice's block's distance from the same
// line: the block lays the shape the provider resolves at the texel, not the lattice's metre-wide
// ramp. The ring-0 card of a block's patch thins evenly to the block's mean. Measured (MSVC,
// 2026-12-19): 101 cells crossed, 103 blocks from the lattice and 90 from the point read (it sees
// the line itself, which misses some cells the lattice's ramp reaches); `lattice` 0.0046, `exact`
// 0.035, `coarse` 0.247. The bounds lie between the states they part.
TEST_CASE("sward: a painted edge laid by blocks follows the paint below the cell (G308)") {
  const u32 side = scene_gen::mask_mip_side(64, 0);
  const auto paint_lattice = [&](Meadow& meadow) {
    for (u32 i = 0; i < side * side; ++i)
      meadow.ground.words[scene_gen::mask_mip_offset(64, 0) + i + 1] =
          g308_line(i % side, i / side) > 0 ? 255u : 0u;
  };
  Meadow lattice_meadow(&level, 0.0f, 42, true);
  paint_lattice(lattice_meadow);
  const auto lattice_out = lattice_meadow.tile();
  const G308Drawn lattice_drawn(lattice_out);
  Meadow exact_meadow(&level, 0.0f, 42, true, &k_line_point_masks);
  paint_lattice(exact_meadow);
  const auto exact_out = exact_meadow.tile();
  const G308Drawn exact_drawn(exact_out);
  // Off, the same fixture hands no block.
  Meadow off_meadow(&level, 0.0f, 42);
  paint_lattice(off_meadow);
  CHECK(off_meadow.tile().blocks.empty());
  f64 lattice = 0, exact = 0, coarse = 0;
  u32 samples = 0, crossed = 0, line_samples = 0;
  for (u32 cz = 0; cz < 63; ++cz) {
    for (u32 cx = 0; cx < 63; ++cx) {
      const f64 c00 = g308_line(cx, cz), c10 = g308_line(cx + 1, cz);
      const f64 c01 = g308_line(cx, cz + 1), c11 = g308_line(cx + 1, cz + 1);
      const bool lattice_crossed = !(c00 == c10 && c00 == c01 && c00 == c11);
      bool line_crossed = false;
      f64 first = -1;
      for (u32 j = 0; j < 16 && !line_crossed; ++j)
        for (u32 i = 0; i < 16; ++i) {
          const f64 v = g308_line(cx + (i + .5) / 16, cz + (j + .5) / 16);
          if (first < 0) first = v;
          line_crossed = line_crossed || v != first;
        }
      if (lattice_crossed) ++crossed;
      for (u32 j = 0; j < 16; ++j) {
        for (u32 i = 0; i < 16; ++i) {
          const f64 fu = (i + .5) / 16, fv = (j + .5) / 16;
          if (lattice_crossed) {
            const f64 truth =
                (c00 * (1 - fu) + c10 * fu) * (1 - fv) + (c01 * (1 - fu) + c11 * fu) * fv;
            lattice += std::fabs(lattice_drawn(cx + fu, cz + fv) - truth);
            ++samples;
          }
          if (line_crossed) {
            const f64 truth = g308_line(cx + fu, cz + fv);
            exact += std::fabs(exact_drawn(cx + fu, cz + fv) - truth);
            coarse += std::fabs(lattice_drawn(cx + fu, cz + fv) - truth);
            ++line_samples;
          }
        }
      }
    }
  }
  lattice /= samples;
  exact /= line_samples;
  coarse /= line_samples;
  MESSAGE("cells the lattice's line crosses: ", crossed, ", blocks ", lattice_drawn.blocks,
          " (lattice), ", exact_drawn.blocks, " (point read); mean distance from the paint ",
          lattice, "; from the line itself, the point read's block ", exact, ", the lattice's ",
          coarse);
  CHECK(lattice_drawn.edges == 0u);
  CHECK(exact_drawn.edges == 0u);
  CHECK(lattice_drawn.off_centre == 0u);
  CHECK(exact_drawn.off_centre == 0u);
  CHECK(crossed > 60u);
  CHECK(lattice_drawn.blocks >= crossed - 4);
  CHECK(exact_drawn.blocks > 60u);
  CHECK(lattice < 0.05);  // G278's coded line: 0.108
  CHECK(exact < 0.06);
  CHECK(coarse > 2.0 * exact);
  // The inner ring: a block's patch keeps its block, and since stage 2 (2026-12-20) its card has a
  // block of its own in its own frame (the free turn), the near block read at each of its texels'
  // centres, after every near form's block; the card thins to its own block's mean.
  const auto ring0 = lattice_meadow.tile(0);
  const u32 nears = static_cast<u32>(ring0.instances.size() / 2);
  const u32 near_blocks = lattice_out.blocks.size();
  REQUIRE(ring0.blocks.size() == 2 * near_blocks);
  for (u32 k = 0; k < near_blocks; ++k) {
    const scene_gen::PaintBlock& block = ring0.blocks[k];
    const scene_gen::PaintBlock& laid = ring0.blocks[near_blocks + k];
    REQUIRE(block.instance < nears);
    REQUIRE(laid.instance == nears + block.instance);
    REQUIRE(laid.side == block.side);
    f64 mean = 0;
    for (u32 t = 0; t < laid.side * laid.side; ++t)
      mean += static_cast<f64>(laid.share[t]) / 255.0;
    mean /= static_cast<f64>(laid.side * laid.side);
    const scene_gen::Placement& near = ring0.instances[block.instance];
    const scene_gen::Placement& card = ring0.instances[laid.instance];
    CHECK(scene_gen::handoff_role(card.handoff) == scene_gen::k_handoff_far);
    const u32 code = scene_gen::handoff_thinning(card.handoff);
    const f64 kept = (31.0 - static_cast<f64>(code)) / 31.0;
    CHECK(std::fabs(kept - std::clamp(mean, 1.0 / 31.0, 30.0 / 31.0)) <= 0.5 / 31.0 + 1e-3);
    // Each card texel lays the near block's share where its centre stands, to the byte.
    const Vec3 nx = rotate(near.rotation, Vec3::unit_x());
    const Vec3 nz = rotate(near.rotation, Vec3::unit_z());
    const f32 pitch = 2.0f * laid.half_m / static_cast<f32>(laid.side);
    for (u32 j = 0; j < laid.side; ++j) {
      for (u32 i = 0; i < laid.side; ++i) {
        const f32 cx = (static_cast<f32>(i) + 0.5f) * pitch - laid.half_m;
        const f32 cz = (static_cast<f32>(j) + 0.5f) * pitch - laid.half_m;
        const Vec3 o = rotate(card.rotation, Vec3{cx, 0.0f, cz});
        const f32 u = o.x * nx.x + o.y * nx.y + o.z * nx.z;
        const f32 v = o.x * nz.x + o.y * nz.y + o.z * nz.z;
        CHECK(std::fabs(static_cast<f64>(scene_gen::paint_block_share(laid, cx, cz)) -
                        static_cast<f64>(scene_gen::paint_block_share(block, u, v))) <=
              0.5 / 255.0 + 1e-6);
      }
    }
  }
}

// **G308, stage 1: a step between two covers laid by a block**
// (docs/experiments/sward-brush-paint.md,
// "How a shared patch is cut below the cell"). G282's blob, 42 of 255 in a field painted full, with
// `paint_blocks` on: each border cell draws one patch, the full class with the blob's share inside
// its block, so no cover beneath is needed and none is placed. Sampled 16 x 16 a cell over the
// border cells, no drawn density lies under the cell's thinnest painted point by more than one step
// of 255 of the class, and its mean distance from the paint is `laid` (G282's edge and cover:
// 0.074; the even share 0.185). Measured (MSVC, 2026-12-19): 36 border cells, 36 blocks, none
// under the floor, `laid` 0.0060.
TEST_CASE("sward: a step between two covers is one patch and its block (G308)") {
  constexpr u32 k_blob = 24;
  MaskGround ground;
  ground.info.cells = 128;
  ground.info.spacing_mm = 500;
  ground.info.palette = 2;
  ground.info.tile_max_x = 0;
  ground.info.tile_max_z = 0;
  ground.words.resize(scene_gen::mask_tile_words(128), 0);
  ground.words[0] = 0xffff0001u;
  const auto weight = [&](u32 i, u32 j) -> u32 {
    if (i < k_blob || j < k_blob || i > k_blob + 16 || j > k_blob + 16) return 255;
    const u32 r = j - k_blob;
    const u32 inset = r < 4 ? 4 - r : (r > 12 ? r - 12 : 0);
    return i >= k_blob + inset && i <= k_blob + 16 - inset ? 42u : 255u;
  };
  for (u32 m = 0; m < scene_gen::mask_mips(128); ++m) {
    const u32 s = scene_gen::mask_mip_side(128, m), base = scene_gen::mask_mip_offset(128, m);
    for (u32 i = 0; i < s * s; ++i)
      ground.words[base + i + 1] = m == 0 ? weight(i % s, i / s) : 255u;
  }
  scene_gen::Context ctx;
  ctx.tile_size = 64;
  ctx.ground.context = &ground;
  ctx.ground.surface_fn = level;
  ctx.ground.masks_fn = [](const void* s, scene_gen::GroundMasks& out, std::string*) {
    out = {&k_masks, s};
    return true;
  };
  flora::SwardPlacements p;
  p.layer = 1;
  p.paint_blocks = true;
  for (const f32 density : {.25f, .5f, .75f, 1.0f}) {
    flora::SwardFamily family;
    family.density = density;
    family.near.push_back("near.clusters");
    family.cards.push_back("cards.clusters");
    p.families.push_back(family);
  }
  const auto* gen = scene_gen::GeneratorRegistry::global().find_placement("sward");
  REQUIRE(gen != nullptr);
  void* state = nullptr;
  std::string error;
  REQUIRE_MESSAGE(gen->open(schema::to_json(p), ctx, &state, &error), error);
  scene_gen::Placements out;
  ctx.ring = scene_gen::k_no_ring;
  const bool tiled = gen->tile(state, {0, 0}, ctx, out, &error);
  gen->close(state);
  REQUIRE_MESSAGE(tiled, error);
  const scene_gen::Placement* at[64][64] = {};
  const scene_gen::PaintBlock* laid_by[64][64] = {};
  u32 twice = 0;
  for (const auto& placed : out.instances) {
    const u32 cell = placed.id - 1;
    if (at[cell / 64][cell % 64] != nullptr) ++twice;
    at[cell / 64][cell % 64] = &placed;
    CHECK((placed.handoff & scene_gen::k_handoff_edge) == 0);
  }
  for (const auto& block : out.blocks) {
    const u32 cell = out.instances[block.instance].id - 1;
    laid_by[cell / 64][cell % 64] = &block;
  }
  const auto class_of = [](const scene_gen::Placement& placed) {
    return 0.25 * static_cast<f64>(placed.mesh / 2 + 1);
  };
  const auto drawn = [&](f64 x, f64 z) {
    const i32 cx = std::min(63, static_cast<i32>(x)), cz = std::min(63, static_cast<i32>(z));
    const scene_gen::Placement* placed = at[cz][cx];
    if (placed == nullptr) return 0.0;
    const scene_gen::PaintBlock* block = laid_by[cz][cx];
    if (block == nullptr)
      return class_of(*placed) *
             static_cast<f64>(31 - scene_gen::handoff_thinning(placed->handoff)) / 31.0;
    const Vec3 ax = rotate(placed->rotation, Vec3::unit_x());
    const Vec3 az = rotate(placed->rotation, Vec3::unit_z());
    const f64 dx = x - placed->position.x, dz = z - placed->position.z;
    const f64 u = dx * static_cast<f64>(ax.x) + dz * static_cast<f64>(ax.z);
    const f64 v = dx * static_cast<f64>(az.x) + dz * static_cast<f64>(az.z);
    return class_of(*placed) * static_cast<f64>(scene_gen::paint_block_share(
                                   *block, static_cast<f32>(u), static_cast<f32>(v)));
  };
  u32 border = 0, samples = 0, under = 0, unblocked = 0;
  f64 worst = 0, laid = 0;
  for (u32 cz = 0; cz < 64; ++cz) {
    for (u32 cx = 0; cx < 64; ++cx) {
      f64 nine[9];
      f64 lo = 1, hi = 0;
      for (u32 j = 0; j < 3; ++j) {
        for (u32 i = 0; i < 3; ++i) {
          nine[3 * j + i] = static_cast<f64>(weight(2 * cx + i, 2 * cz + j)) / 255.0;
          lo = std::min(lo, nine[3 * j + i]);
          hi = std::max(hi, nine[3 * j + i]);
        }
      }
      if (lo == hi) continue;
      ++border;
      if (laid_by[cz][cx] == nullptr) ++unblocked;
      const auto paint = [&](f64 fu, f64 fv) {
        const u32 i = fu < .5 ? 0u : 1u, j = fv < .5 ? 0u : 1u;
        const f64 a = 2 * fu - i, b = 2 * fv - j;
        return (nine[3 * j + i] * (1 - a) + nine[3 * j + i + 1] * a) * (1 - b) +
               (nine[3 * j + i + 3] * (1 - a) + nine[3 * j + i + 4] * a) * b;
      };
      for (u32 j = 0; j < 16; ++j) {
        for (u32 i = 0; i < 16; ++i) {
          const f64 fu = (i + .5) / 16, fv = (j + .5) / 16;
          const f64 d = drawn(cx + fu, cz + fv);
          if (d < lo - 1.0 / 255.0 - 1e-6) ++under;
          worst = std::max(worst, lo - d);
          laid += std::fabs(d - paint(fu, fv));
          ++samples;
        }
      }
    }
  }
  laid /= samples;
  MESSAGE("border cells ", border, " (", unblocked, " with no block), ", out.blocks.size(),
          " blocks; ", under, " of ", samples, " samples under the floor, worst ", worst,
          "; mean distance from the paint ", laid);
  CHECK(twice == 0);
  CHECK(border == 36);
  CHECK(unblocked == 0);
  CHECK(under == 0);
  CHECK(laid < 0.04);  // G282's edge and cover beneath: 0.074
}

// Between two classes (here 0.75 of the grass, between the half and the full class) a card of ring
// 1 keeps the free turn and the move, which break up the edge where its classes mix (G257); the
// near forms of the inner ring and a whole read tile there as everywhere (G272, the case after).
TEST_CASE("sward: patches between classes turn uniformly about their axes inside a quarter cell") {
  Meadow meadow(&level, 15.0f, 191);
  const auto out = meadow.tile(1);
  REQUIRE(out.instances.size() == 64 * 64);
  u32 bins[8] = {};
  f64 cos_sum = 0, sin_sum = 0, worst = 0;
  bool all_equal = true;
  for (const auto& placed : out.instances) {
    // Level ground: no tilt, so the turn is the yaw alone, 2 atan2(q.y, q.w).
    CHECK(std::fabs(placed.rotation.x) < 1e-6f);
    CHECK(std::fabs(placed.rotation.z) < 1e-6f);
    const f64 yaw = yaw_of(placed);
    all_equal = all_equal && placed.rotation == out.instances[0].rotation;
    ++bins[std::min(7u, static_cast<u32>(yaw / 6.283185307179586 * 8))];
    cos_sum += std::cos(yaw);
    sin_sum += std::sin(yaw);
    CHECK(placed.scale == Vec3::one());
    // Cell (x, z) is id - 1 = z * 64 + x; its centre is at (x + .5, z + .5).
    const u32 cell = placed.id - 1;
    worst = std::max(worst, std::fabs(placed.position.x - (cell % 64 + .5)));
    worst = std::max(worst, std::fabs(placed.position.z - (cell / 64 + .5)));
    CHECK(placed.position.y == 3.0);
  }
  CHECK_FALSE(all_equal);
  // 4096 turns: each eighth of the circle holds 512 (sigma 21), the mean direction ~0 (sigma
  // 0.011).
  for (u32 count : bins) {
    CHECK(count > 512 - 90);
    CHECK(count < 512 + 90);
  }
  CHECK(std::fabs(cos_sum) / 4096 < 0.05);
  CHECK(std::fabs(sin_sum) / 4096 < 0.05);
  // Moved, and never more than a quarter cell a side.
  CHECK(worst <= 0.25 + 1e-9);
  CHECK(worst > 0.24);
  // Ring 1's cards keep the gaps (G257 left them for every cell between classes); the near forms,
  // which the pool thins, tile the field at 191 as at a class (G272).
  MESSAGE("between classes (191 of 255): ring 1's bare share ", bare_share(out));
  const auto tiled = meadow.tile();
  CHECK(bare_share(tiled) < 1e-3);
}

TEST_CASE("sward: a patch tips onto the slope, capped, and a cap of zero keeps it upright") {
  {
    Meadow steep(&rising_20, 15.0f);  // 20 degrees of slope, a 15 degree cap
    for (const auto& placed : steep.tile().instances) {
      CHECK(tilt_deg(placed) == doctest::Approx(15.0).epsilon(0.001));
      // The ground rises with +x, so its normal and the patch's up lean toward -x, not along z.
      const Vec3 up = rotate(placed.rotation, Vec3::unit_y());
      CHECK(up.x < 0);
      CHECK(std::fabs(up.z) < 1e-4f);
    }
  }
  {
    Meadow gentle(&rising_10, 15.0f);  // under the cap: the full slope
    for (const auto& placed : gentle.tile().instances)
      CHECK(tilt_deg(placed) == doctest::Approx(10.0).epsilon(0.001));
  }
  {
    Meadow wide(&rising_20, 45.0f);  // the cap above the slope: the slope, 20 degrees
    for (const auto& placed : wide.tile().instances)
      CHECK(tilt_deg(placed) == doctest::Approx(20.0).epsilon(0.001));
  }
  {
    Meadow upright(&rising_20, 0.0f);  // today's flat patch, still turned and moved
    for (const auto& placed : upright.tile().instances) {
      const Vec3 up = rotate(placed.rotation, Vec3::unit_y());
      CHECK(up.x == 0.0f);
      CHECK(up.z == 0.0f);
      CHECK(up.y == doctest::Approx(1.0));
    }
  }
}

// ---- G301: a patch's base on ground steeper than its cap
// (docs/experiments/sward-on-steep-slopes.md)
namespace {
constexpr f64 k_tan15 = 0.2679491924311227;
constexpr f64 k_tan30 = 0.5773502691896257;
constexpr f64 k_tan35 = 0.7002075382097097;
constexpr f64 k_tan50 = 1.1917535925942100;
f64 rising_15(const void*, i64 x_mm, i64) noexcept {
  return k_tan15 * static_cast<f64>(x_mm) * .001;
}
f64 rising_30(const void*, i64 x_mm, i64) noexcept {
  return k_tan30 * static_cast<f64>(x_mm) * .001;
}
f64 rising_35(const void*, i64 x_mm, i64) noexcept {
  return k_tan35 * static_cast<f64>(x_mm) * .001;
}
f64 rising_50(const void*, i64 x_mm, i64) noexcept {
  return k_tan50 * static_cast<f64>(x_mm) * .001;
}
// The height at world (x, z) of the plane a placed patch's base is drawn on: the plane its turn
// lays through its position, raised by its lift (`scene_gen::Placement::lift`, the host's shear).
// `lifted` false reads the plane main drew, the turn alone.
f64 base_height(const scene_gen::Placement& placed, f64 x, f64 z, bool lifted) {
  const Vec3 up = rotate(placed.rotation, Vec3::unit_y());
  const f64 dx = x - placed.position.x;
  const f64 dz = z - placed.position.z;
  const f64 turned = placed.position.y - (static_cast<f64>(up.x) * dx +
                                          static_cast<f64>(up.z) * dz) / static_cast<f64>(up.y);
  return lifted ? turned + placed.lift.x() * dx + placed.lift.z() * dz : turned;
}
// The largest step between the base planes of a patch and its +x neighbour, read at the point
// half way between their centres, over a tile of 1 m cells (cell (x, z) is id - 1 = z * 64 + x).
f64 worst_step(const scene_gen::Placements& out, bool lifted) {
  const scene_gen::Placement* at[64][64] = {};
  for (const auto& placed : out.instances)
    at[(placed.id - 1) / 64][(placed.id - 1) % 64] = &placed;
  f64 worst = 0.0;
  for (u32 z = 0; z < 64; ++z)
    for (u32 x = 0; x + 1 < 64; ++x) {
      const scene_gen::Placement* a = at[z][x];
      const scene_gen::Placement* b = at[z][x + 1];
      if (a == nullptr || b == nullptr) continue;
      const f64 mx = .5 * (a->position.x + b->position.x);
      const f64 mz = .5 * (a->position.z + b->position.z);
      worst = std::max(worst, std::fabs(base_height(*a, mx, mz, lifted) -
                                        base_height(*b, mx, mz, lifted)));
    }
  return worst;
}
}  // namespace

TEST_CASE("sward: past its cap a patch's base meets the ground with no step between neighbours") {
  struct Plane {
    scene_gen::HeightFn surface;
    f64 tan;
  };
  for (const Plane plane : {Plane{&rising_30, k_tan30}, Plane{&rising_35, k_tan35},
                            Plane{&rising_50, k_tan50}}) {
    CAPTURE(plane.tan);
    Meadow steep(plane.surface, 15.0f);
    const auto out = steep.tile();
    REQUIRE(out.instances.size() == 64 * 64);
    // The lift is the rest of the gradient past the cap, along it: (tan a - tan 15) on x, none on
    // z, each word within half a step of 1/8192.
    const f64 half_step = .5 / scene_gen::k_slope_unit;
    f64 worst_corner = 0.0;
    for (const auto& placed : out.instances) {
      CHECK(tilt_deg(placed) == doctest::Approx(15.0).epsilon(0.001));
      CHECK(std::fabs(placed.lift.x() - (plane.tan - k_tan15)) <= half_step + 1e-12);
      CHECK(placed.lift.gz == 0);
      // The patch's square (its roots' extent, a 1 m cell turned with it): each corner, turned,
      // lifted and placed, against the ground under it.
      for (const f32 cx : {-.5f, .5f})
        for (const f32 cz : {-.5f, .5f}) {
          const Vec3 r = rotate(placed.rotation, Vec3{cx, 0.0f, cz});
          const f64 wx = placed.position.x + static_cast<f64>(r.x);
          const f64 wy = placed.position.y + static_cast<f64>(r.y) +
                         placed.lift.x() * static_cast<f64>(r.x) +
                         placed.lift.z() * static_cast<f64>(r.z);
          worst_corner = std::max(worst_corner, std::fabs(wy - plane.tan * wx));
        }
    }
    // The bound: a patch's height is the ground's at the nearest millimetre of its x, so its plane
    // is up to tan a * 0.5 mm off the ground's (0.60 mm at 50 degrees); the lift's word rounds by
    // half a step over a corner's 0.71 m (4.3e-5 m); the turn is float32 at a metre (1e-7). 2 mm.
    // Main's form, the turn alone, leaves a corner (tan a - tan 15) * 0.71 m off the ground: 0.22
    // m at 30 degrees, 0.31 at 35, 0.65 at 50, past this bound a hundred times over.
    CHECK(worst_corner < 2e-3);
    // Between neighbours: the planes of two patches at their midpoint, each off by the same two
    // terms over at most 0.75 m, 1.3 mm together at 50 degrees. Without the lift (main) they step
    // by (tan a - tan 15) times their spacing, and the widest spacing of a tile's pairs is past
    // half a metre: more than 0.15 m at 30 degrees, 0.22 at 35, 0.46 at 50. The fixture must show
    // that step, or the case would hold nothing.
    const f64 lifted = worst_step(out, true);
    const f64 turned = worst_step(out, false);
    MESSAGE("slope ", plane.tan, ": step between neighbours ", lifted, " m lifted, ", turned,
            " m by the turn alone");
    CHECK(lifted < 2e-3);
    CHECK(turned > (plane.tan - k_tan15) * .5);
  }
}

TEST_CASE("sward: at and under its cap a patch is not lifted, and a cap of 0 lifts it whole") {
  for (const scene_gen::HeightFn surface : {&rising_10, &rising_15, &level}) {
    Meadow under(surface, 15.0f);
    for (const auto& placed : under.tile().instances)
      CHECK(placed.lift == scene_gen::GroundSlope{});
  }
  // Ring 0 places every patch twice, its near form and its card, and a cell an edge crosses a third
  // beneath it: each carries the cell's lift.
  {
    Meadow ringed(&rising_35, 15.0f);
    const auto out = ringed.tile(0);
    REQUIRE(out.instances.size() == 2 * 64 * 64);
    for (u32 i = 0; i < 64 * 64; ++i) {
      CHECK(out.instances[i].lift == out.instances[i + 64 * 64].lift);
      CHECK(out.instances[i].lift.gx > 0);
    }
  }
  // A cap of 0 keeps the patch upright, as before, and lifts its base by the whole gradient.
  Meadow upright(&rising_20, 0.0f);
  for (const auto& placed : upright.tile().instances) {
    const Vec3 up = rotate(placed.rotation, Vec3::unit_y());
    CHECK(up.x == 0.0f);
    CHECK(up.z == 0.0f);
    CHECK(std::fabs(placed.lift.x() - k_tan20) <= .5 / scene_gen::k_slope_unit + 1e-12);
    CHECK(placed.lift.gz == 0);
  }
}

TEST_CASE("sward: a tilt cap out of range is refused") {
  scene_gen::Context ctx;
  ctx.tile_size = 4;
  flora::SwardPlacements p;
  flora::SwardFamily family;
  family.near.push_back("n.clusters");
  family.cards.push_back("c.clusters");
  p.families.push_back(family);
  const auto* gen = scene_gen::GeneratorRegistry::global().find_placement("sward");
  REQUIRE(gen != nullptr);
  for (const f32 bad : {-1.0f, 45.5f}) {
    p.max_tilt_deg = bad;
    void* state = nullptr;
    std::string error;
    CHECK_FALSE(gen->open(schema::to_json(p), ctx, &state, &error));
    CHECK(error.find("max_tilt_deg") != std::string::npos);
  }
}

// ---- G141: the ground under the sward (flora.md, "The ground under the sward") ----------------
namespace {
// The meadow's short-tussock recipe (content/test-scenes/meadow/short-tussock.flora.json).
flora::Sward ground_recipe(bool tussock) {
  flora::Sward p;
  if (tussock) {
    p.species = "mat_grass";
    p.seed = 13704;
    p.blades_m2 = 512;
    p.growth_min = .3f;
    p.growth = .9f;
    p.clump_radius_m = .05f;
    p.tussock_spacing_m = .25f;
    p.between_share = .35f;
    p.between_growth = .2f;
    p.triangle_budget = 4200;
  } else {
    p.species = "bent";
    p.seed = 13703;
    p.blades_m2 = 1024;
    p.segments = 2;
    p.growth_min = .15f;
    p.growth = .5f;
    p.leaves_per_tiller = 3;
    p.clumpiness = .1f;
    p.clump_radius_m = .03f;
    p.triangle_budget = 6400;
  }
  p.card_px = 128;
  p.fit_lods = false;  // the ground bakes the near form, which the fit does not move
  return p;
}
struct GroundCase {
  assets::MeshData mesh;
  flora::TreeLevels levels;
  flora::TreeReport report;
  flora::SwardGround ground;
  flora::BakedAtlas top;
};
void bake_case(const flora::Sward& p, flora::SwardForm form, GroundCase& out) {
  std::string error;
  REQUIRE_MESSAGE(flora::solve_sward(p, out.mesh, &out.report, &error, nullptr, &out.levels),
                  error);
  flora::SwardFloor floor_parts = flora::sward_default_floor(form);
  REQUIRE_MESSAGE(flora::bake_sward_ground_over(p, out.mesh, out.levels,
                                                static_cast<f64>(out.report.leaf_area_index),
                                                floor_parts, 256, out.ground, &error),
                  error);
  flora::bake_sward_ground(out.mesh, out.levels, p.cell_m, 256, out.top);
}
f64 luma(Vec3 v) {
  return .2126 * static_cast<f64>(v.x) + .7152 * static_cast<f64>(v.y) +
         .0722 * static_cast<f64>(v.z);
}
}  // namespace

TEST_CASE("sward ground: roughness is the floor's between blades and the blade's on a blade") {
  GroundCase g;
  bake_case(ground_recipe(true), flora::SwardForm::short_tussock, g);
  const auto& gr = g.ground;
  REQUIRE(gr.pixels == 256);
  REQUIRE(gr.roughness.size() == 256u * 256u);
  REQUIRE(gr.colour.size() == 256u * 256u * 4u);
  u32 bare = 0, covered = 0, leafy = 0;
  for (u32 i = 0; i < 256u * 256u; ++i) {
    CHECK(gr.colour[i * 4 + 3] == 255);  // opaque: the far colour is a field of the layer now
    const u8 cover = g.top.colour[i * 4 + 3];
    if (cover == 0 && gr.part[i] < 3) {
      // The floor (thatch 0.80 +- 0.03, moss 0.95, soil 0.92), under less than half a baked live
      // leaf at the blade's 0.70.
      ++bare;
      CHECK(gr.roughness[i] >= 186);
      CHECK(gr.roughness[i] <= 243);
    } else if (cover == 0 && gr.part[i] == 4) {
      ++leafy;  // mostly a baked live leaf: nearer the blade's 0.70 than the floor's
      CHECK(gr.roughness[i] <= 212);
    } else if (cover >= 128) {
      // Mostly a drawn blade: the blade's 0.7 weighed by its cover against what lies under it.
      ++covered;
      const f64 c = cover / 255.0;
      CHECK(gr.part[i] == 3);
      CHECK(gr.roughness[i] >= (c * .7 + (1 - c) * .7) * 255 - 1);
      CHECK(gr.roughness[i] <= (c * .7 + (1 - c) * .98) * 255 + 1);
    }
  }
  CHECK(bare > 1000);
  CHECK(covered > 100);
  CHECK(leafy > 100);
}

TEST_CASE("sward ground: the floor follows the form, and wet or shaded ground grows moss") {
  using flora::SwardForm;
  for (const SwardForm form : {SwardForm::tall_sod, SwardForm::tall_tussock, SwardForm::short_sod,
                               SwardForm::short_tussock}) {
    const auto m = flora::sward_floor_mix(form);
    CHECK(m.thatch + m.moss + m.soil == doctest::Approx(1).epsilon(1e-12));
    const auto wet = flora::sward_floor_mix(form, 1, 0);
    CHECK(wet.moss > m.moss);
    CHECK(wet.soil < m.soil);
    CHECK(wet.thatch + wet.moss + wet.soil == doctest::Approx(1).epsilon(1e-12));
    CHECK(flora::sward_floor_mix(form, 0, 1).moss > m.moss);
  }
  // A tussock stands in thatch and soil; a sod is a closed mat of thatch and moss.
  for (const SwardForm tussock : {SwardForm::tall_tussock, SwardForm::short_tussock}) {
    for (const SwardForm sod : {SwardForm::tall_sod, SwardForm::short_sod}) {
      CHECK(flora::sward_floor_mix(tussock).soil > flora::sward_floor_mix(sod).soil);
      CHECK(flora::sward_floor_mix(tussock).moss < flora::sward_floor_mix(sod).moss);
    }
  }
  CHECK(flora::sward_recipe_form(ground_recipe(true)) == SwardForm::short_tussock);
  CHECK(flora::sward_recipe_form(ground_recipe(false)) == SwardForm::short_sod);
  // The site's floor is the stature rule's form's, with the site's wetness.
  flora::SwardStature rule;
  flora::SwardSite site;
  site.wet = .8;
  const auto at = flora::sward_site_floor(rule, site);
  const auto want = flora::sward_floor_mix(flora::sward_site_form(rule, site), .8, 0);
  CHECK(at.moss == want.moss);
  CHECK(at.soil == want.soil);
  // The baked floor takes the shares it was given, texel by texel, within the mosaic's sampling.
  GroundCase g;
  bake_case(ground_recipe(true), SwardForm::short_tussock, g);
  const auto mix = flora::sward_floor_mix(SwardForm::short_tussock);
  CHECK(g.ground.floor_share[0] == doctest::Approx(mix.thatch).epsilon(.25));
  CHECK(g.ground.floor_share[2] == doctest::Approx(mix.soil).epsilon(.35));
  GroundCase s;
  bake_case(ground_recipe(true), SwardForm::short_sod, s);
  CHECK(s.ground.floor_share[1] > g.ground.floor_share[1]);
  CHECK(s.ground.floor_share[2] < g.ground.floor_share[2]);
}

TEST_CASE("sward ground: the undrawn leaves cover by the gap law, and far is the canopy's colour") {
  using flora::SwardForm;
  for (const bool tussock : {true, false}) {
    for (const SwardForm form : {SwardForm::tall_sod, SwardForm::tall_tussock, SwardForm::short_sod,
                                 SwardForm::short_tussock}) {
      if ((form == SwardForm::tall_tussock || form == SwardForm::short_tussock) != tussock)
        continue;
      GroundCase g;
      bake_case(ground_recipe(tussock), form, g);
      const auto& gr = g.ground;
      const auto bed = flora::sward_default_floor(form);
      // The baked live leaves' cover from straight above is the gap law for the undrawn leaf area.
      const f64 undrawn = bed.canopy_lai - static_cast<f64>(g.report.leaf_area_index);
      CHECK(gr.live_target == doctest::Approx(1 - std::exp(-.5 * undrawn)).epsilon(1e-9));
      CHECK(std::abs(gr.live_cover - gr.live_target) < .05);
      // Far: the real canopy covers the low view, so the far colour is the canopy's with the form's
      // standing dead, within what the near ground's sliver of view adds (above 0.98 at LAI 1.5).
      CHECK(gr.view_cover > .98);
      const f64 d = bed.standing_dead;
      const f64 want[3] = {
          (1 - d) * flora::k_sward_canopy_albedo[0] + d * flora::k_sward_dead_canopy_albedo[0],
          (1 - d) * flora::k_sward_canopy_albedo[1] + d * flora::k_sward_dead_canopy_albedo[1],
          (1 - d) * flora::k_sward_canopy_albedo[2] + d * flora::k_sward_dead_canopy_albedo[2]};
      CHECK(static_cast<f64>(gr.far_colour.x) == doctest::Approx(want[0]).epsilon(.01));
      CHECK(static_cast<f64>(gr.far_colour.y) == doctest::Approx(want[1]).epsilon(.01));
      CHECK(static_cast<f64>(gr.far_colour.z) == doctest::Approx(want[2]).epsilon(.01));
      MESSAGE("form " << static_cast<int>(form) << " live " << gr.live_cover << " of "
                      << gr.live_target << " view " << gr.view_cover << " far " << gr.far_colour.x
                      << " " << gr.far_colour.y << " " << gr.far_colour.z << " near "
                      << gr.near_mean.x << " " << gr.near_mean.y << " " << gr.near_mean.z);
      CHECK(gr.far_colour.y > gr.far_colour.x);  // green, for every form
      // The floor between near crowns is darker than the blade's leaf.
      f64 floor_luma = 0;
      u32 floor_texels = 0;
      for (u32 i = 0; i < 256u * 256u; ++i) {
        if (gr.part[i] >= 3) continue;
        f64 v[3];
        for (u32 c = 0; c < 3; ++c) {
          const f64 s = gr.colour[i * 4 + c] / 255.0;
          v[c] = s <= .04045 ? s / 12.92 : std::pow((s + .055) / 1.055, 2.4);
        }
        floor_luma += .2126 * v[0] + .7152 * v[1] + .0722 * v[2];
        ++floor_texels;
      }
      const Vec4 blade = g.mesh.materials[0].base_color;
      CHECK(floor_luma / floor_texels < luma(Vec3{blade.x, blade.y, blade.z}));
    }
  }
  // A sod's ground is mostly live leaf, a tussock's keeps more of its litter gaps.
  GroundCase sod, tussock;
  bake_case(ground_recipe(false), SwardForm::short_sod, sod);
  bake_case(ground_recipe(true), SwardForm::short_tussock, tussock);
  CHECK(sod.ground.live_cover > tussock.ground.live_cover);
  CHECK(tussock.ground.far_colour.x > sod.ground.far_colour.x);  // the tussock's standing straw
}

TEST_CASE("sward ground: the bake is the same bytes, pinned") {
  const auto pin_at = [](f32 leaf_floor_mm) {
    flora::Sward p = ground_recipe(true);
    p.leaf_floor_mm = leaf_floor_mm;
    GroundCase g;
    bake_case(p, flora::SwardForm::short_tussock, g);
    const auto& gr = g.ground;
    u64 pin = hash_bytes(gr.colour.data(), gr.colour.size());
    pin = hash_combine(pin, hash_bytes(gr.normal.data(), gr.normal.size()));
    pin = hash_combine(pin, hash_bytes(gr.roughness.data(), gr.roughness.size()));
    pin = hash_combine(pin, hash_bytes(gr.height.data(), gr.height.size()));
    return hash_combine(pin, hash_bytes(&gr.far_colour, sizeof(gr.far_colour)));
  };
  // At G265's 2.5 mm, named since G302: the bytes the engine's floor drew before G302.
  // Taken on MSVC; GCC 13 and Clang 18 at v3 reproduce it. G265's floor and G257's wrap together:
  // the fixture's mat-grass tussock draws one leaf in 10/3 at 10/3 the width (G265), and the bake's
  // top view draws those wider leaves from the patch's nine copies a cell apart (G257), so both
  // moves land in every ground image's bytes (was 1602608573147903650; G265 alone
  // 9849303406984237110, G257 alone 15315237599497476793).
  CHECK(pin_at(flora::k_sward_leaf_floor_min_mm) == 10277562883828389569ull);
  // At the engine's 8 mm since G302 (the mat-grass one leaf in 10.67 at 10.67 the width), moved
  // from the value above by G302 alone. Taken on MSVC.
  CHECK(pin_at(0) == 12246179189817845708ull);
}

// G257 (grass-sward.md, "Cells that tile and a ground image that wraps"): the ground image repeats
// every cell, so its top view of the drawn leaves must cover along its edges as it does inside and
// run on across the wrap as it runs between two neighbouring texels. The short sod's: the drawn
// leaves' cover in the four texels along each edge against the middle's, and the step in cover from
// the last column (row) to the first against the mean step between neighbours inside.
TEST_CASE(
    "sward ground: the drawn leaves' top view wraps at the cell, edges as the middle (G257)") {
  // The short sod at the meadow's dense cover (G255's 16,384 sliver leaves a square metre, which
  // hide about two thirds of the cell from above), where the seam showed; at the fixture's 1,024
  // ribbons the cover is a tenth of that and the seam was never seen.
  flora::Sward recipe = ground_recipe(false);
  recipe.sliver = true;
  recipe.blades_m2 = 16384;
  recipe.triangle_budget = 22000;
  GroundCase g;
  bake_case(recipe, flora::SwardForm::short_sod, g);
  const u32 n = g.top.width;
  REQUIRE(n == 256);
  REQUIRE(g.top.height == 256);
  REQUIRE(g.ground.colour.size() == static_cast<usize>(n) * n * 4);
  const auto cover = [&](u32 x, u32 y) {
    return static_cast<f64>(g.top.colour[(static_cast<usize>(y) * n + x) * 4 + 3]) / 255.0;
  };
  // What the cook writes: the ground colour composed over the floor, read as its luma.
  const auto luma = [&](u32 x, u32 y) {
    const u8* c = &g.ground.colour[(static_cast<usize>(y) * n + x) * 4];
    return (.2126 * c[0] + .7152 * c[1] + .0722 * c[2]) / 255.0;
  };
  const auto seam = [&](const auto& value, const char* what, f64 floor, f64 band_share) {
    for (u32 axis = 0; axis < 2; ++axis) {
      // axis 0 reads columns (x across), axis 1 rows.
      const auto at = [&](u32 across, u32 along) {
        return axis == 0 ? value(across, along) : value(along, across);
      };
      f64 low = 0, high = 0, middle = 0, wrap = 0, inner = 0;
      for (u32 along = 0; along < n; ++along) {
        for (u32 k = 0; k < 4; ++k) {
          low += at(k, along);
          high += at(n - 1 - k, along);
        }
        for (u32 k = 32; k < n - 32; ++k)
          middle += at(k, along);
        wrap += std::fabs(at(0, along) - at(n - 1, along));
        for (u32 k = 0; k + 1 < n; ++k)
          inner += std::fabs(at(k + 1, along) - at(k, along));
      }
      low /= 4.0 * n;
      high /= 4.0 * n;
      const f64 band = (low + high) / 2;
      middle /= static_cast<f64>(n - 64) * n;
      wrap /= n;
      inner /= static_cast<f64>(n - 1) * n;
      MESSAGE(std::string(what), " axis ", axis, ": edge band ", band, " (first four ", low,
              ", last four ", high, ") middle ", middle, " wrap step ", wrap, " inner step ",
              inner);
      REQUIRE(middle > floor);
      CHECK(band / middle > 1 - band_share);
      CHECK(band / middle < 1 + band_share);
      CHECK(wrap / inner < k_seam_step);
    }
  };
  seam(cover, "drawn leaves' cover", .3, k_seam_band);
  seam(luma, "cooked ground colour's luma", .05, k_seam_luma_band);
}

// G274 (flora.md, "The near sward's caster rung"): `caster_leaves` 0 cooks no rung and the solve's
// mesh and chain are the ones it was; 3 appends a rung no picture draws, its error between the
// coarse ribbons' and the cards', fewer triangles than the coarse rung's, and in the container one
// part of clusters every one of which `lod_caster_only` names with the cards' error negated. Done
// wrongly (the rung left in the near primitive's indices, or the chain's errors moved by it) the
// first checks fail; the sign or the part lost, the container's.
TEST_CASE("sward: a caster rung is cooked only where the recipe asks, between ribbons and cards") {
  // G237's meadow recipe (content/test-scenes/meadow/dense.flora.json): at the default 256 leaves
  // a square metre the nearest like leaf stands too far for any rung under the cards (grass
  // shadows, section 11's table), and the build is the meadow's.
  flora::Sward off;
  off.species = "tall_fescue";
  off.blades_m2 = 1024;
  off.clumpiness = 0.2f;
  off.growth_min = 0.45f;
  off.triangle_budget = 8500;
  off.seed = 8801;
  flora::Sward on = off;
  on.caster_leaves = 3;
  assets::MeshData mesh_off, mesh_on;
  flora::TreeLevels levels_off, levels_on;
  std::string error;
  REQUIRE_MESSAGE(flora::solve_sward(off, mesh_off, nullptr, &error, nullptr, &levels_off), error);
  REQUIRE_MESSAGE(flora::solve_sward(on, mesh_on, nullptr, &error, nullptr, &levels_on), error);
  CHECK(levels_off.caster_indices.empty());
  CHECK(levels_off.caster_error == 0.0f);
  // The rung is appended: every index and every earlier position the off recipe's, to the byte.
  REQUIRE(mesh_on.indices.size() == mesh_off.indices.size());
  CHECK(std::memcmp(mesh_on.indices.data(), mesh_off.indices.data(),
                    mesh_off.indices.size() * sizeof(u32)) == 0);
  REQUIRE(mesh_on.positions.size() > mesh_off.positions.size());
  CHECK(std::memcmp(mesh_on.positions.data(), mesh_off.positions.data(),
                    mesh_off.positions.size() * sizeof(Vec3)) == 0);
  REQUIRE(levels_on.levels.size() == levels_off.levels.size());
  for (u32 k = 0; k < levels_on.levels.size(); ++k)
    CHECK(levels_on.levels[k].error == levels_off.levels[k].error);
  // The rung (the build's first question: a run whose leaves part further than the cards' error
  // builds none, and this REQUIRE says so).
  REQUIRE_FALSE(levels_on.caster_indices.empty());
  const f32 coarse = levels_on.levels.front().error;
  const f32 cards = levels_on.levels.back().error;
  INFO("rung error " << levels_on.caster_error << " m, coarse " << coarse << ", cards " << cards);
  CHECK(levels_on.caster_error > coarse);
  CHECK(levels_on.caster_error < cards);
  CHECK(levels_on.caster_parent_error == cards);
  CHECK(levels_on.caster_indices.size() < levels_on.levels.front().indices.size());
  // In the container: one part of clusters the picture never draws, the cards' error negated.
  flora::FloraFile file;
  file.species = "sward";
  file.sward = on;
  geometry::ClusterFileData data;
  REQUIRE_MESSAGE(flora::build_flora_container(file, {}, 0, data, nullptr, error), error);
  u32 rung = 0;
  for (const geometry::ClusterLodDesc& lod : data.mesh.lod) {
    if (!geometry::lod_caster_only(lod)) continue;
    ++rung;
    CHECK(lod.own_error == levels_on.caster_error);
    CHECK(lod.parent_error == -cards);
  }
  CHECK(rung > 0u);
  // The container passes the validator a host runs on content, its source taken back through
  // `vertex_source` from level 0 as `content.lod` takes it (apps/engine_host/ops_methods.cpp).
  Vector<u32> source_indices;
  const geometry::ClusterMesh& clusters = data.mesh.mesh;
  for (u32 c = 0; c < clusters.clusters.size(); ++c) {
    if (data.mesh.lod[c].level != 0) continue;
    const geometry::ClusterDesc& desc = clusters.clusters[c];
    for (u32 t = 0; t < desc.triangle_count; ++t) {
      const u32 packed = clusters.triangles[desc.triangle_offset + t];
      for (u32 k = 0; k < 3; ++k)
        source_indices.push_back(
            clusters.vertex_source[desc.vertex_offset + geometry::ClusterMesh::unpack(packed, k)]);
    }
  }
  CHECK_MESSAGE(geometry::validate_cluster_lod(data.mesh, source_indices, &error), error);
  // The recipe's range: 1 and 9 refused, and a rung beside slivers.
  flora::Sward refused = on;
  refused.caster_leaves = 1;
  CHECK_FALSE(flora::solve_sward(refused, mesh_off, nullptr, &error, nullptr, nullptr));
  refused.caster_leaves = 9;
  CHECK_FALSE(flora::solve_sward(refused, mesh_off, nullptr, &error, nullptr, nullptr));
  refused.caster_leaves = 3;
  refused.sliver = true;
  CHECK_FALSE(flora::solve_sward(refused, mesh_off, nullptr, &error, nullptr, nullptr));
  file.sward = off;
  geometry::ClusterFileData plain;
  REQUIRE_MESSAGE(flora::build_flora_container(file, {}, 0, plain, nullptr, error), error);
  CHECK(plain.mesh.lod.size() + rung == data.mesh.lod.size());
}
// G274: a recipe whose leaves are partly dropped (G265's floor: `leaf_floor_mm` 16 draws one tall
// fescue leaf in two at twice its width) builds its rung over the drawn leaves alone, widened once:
// one kept a pair of drawn leaves, and the rung's leaf area the near rung's to within the two
// segments' shoulder. Read by solve order, the rung would pass the drawn leaves' end; widened
// twice, its area would be about twice the near rung's.
TEST_CASE("sward: a caster rung over partly dropped leaves reads the drawn leaves, widened once") {
  flora::Sward p;
  p.species = "tall_fescue";
  p.blades_m2 = 1024;
  p.clumpiness = 0.2f;
  p.growth_min = 0.45f;
  p.triangle_budget = 8500;
  p.seed = 8801;
  p.leaf_floor_mm = 16.0f;
  p.caster_leaves = 2;
  assets::MeshData mesh;
  flora::TreeReport report;
  flora::TreeLevels levels;
  std::string error;
  REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, nullptr, &levels), error);
  const bool dropped = report.sprays < p.blades_m2;
  REQUIRE(dropped);
  CHECK(levels.caster_kept == (report.sprays + 1) / 2);
  INFO("rung error " << levels.caster_error << " m, measured " << levels.caster_measured_m);
  REQUIRE_FALSE(levels.caster_indices.empty());
  const auto area_of = [&](const u32* indices, u32 index_count) {
    f64 total = 0;
    for (u32 t = 0; t + 2 < index_count; t += 3) {
      const Vec3 a = mesh.positions[indices[t]];
      const Vec3 b = mesh.positions[indices[t + 1]];
      const Vec3 c = mesh.positions[indices[t + 2]];
      const auto d = [](f32 to, f32 from) { return static_cast<f64>(to) - static_cast<f64>(from); };
      const f64 ux = d(b.x, a.x), uy = d(b.y, a.y), uz = d(b.z, a.z);
      const f64 vx = d(c.x, a.x), vy = d(c.y, a.y), vz = d(c.z, a.z);
      const f64 cx = uy * vz - uz * vy, cy = uz * vx - ux * vz, cz = ux * vy - uy * vx;
      total += 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
    }
    return total;
  };
  const f64 near_area = area_of(mesh.indices.data(), levels.leaf_index_end);
  const f64 rung_area = area_of(levels.caster_indices.data(), levels.caster_indices.size());
  const f64 ratio = rung_area / near_area;
  INFO("rung leaf area over the near rung's: " << ratio);
  CHECK(ratio > 0.8);
  CHECK(ratio < 1.25);
}

// G316 (grass-sward.md, "How a kind's leaves lean (G316)"): `leaf_chi` moves four bits of each
// material's alpha word, on the blades and on their cards, and no leaf, texture or vertex record; a
// recipe that names none keeps its key and its bytes. Then what the drawn leaves themselves do, a
// line a kind and printed only: what an author states a kind's chi by.
TEST_CASE("sward: a kind's declared lean is on its blades and its cards, and moves nothing else") {
  flora::FloraFile file;
  file.species = "sward";
  file.sward.blades_m2 = 32;
  file.sward.card_px = 32;
  CHECK(file.sward.leaf_chi == 0.0f);  // nothing declared
  CHECK(flora::canonical_flora_json(file).find("leaf_chi") == std::string::npos);
  geometry::ClusterFileData none, flat;
  std::string error;
  REQUIRE_MESSAGE(flora::build_flora_container(file, {}, 0, none, nullptr, error), error);
  file.sward.leaf_chi = 1.4f;
  CHECK(flora::canonical_flora_json(file).find("\"leaf_chi\"") != std::string::npos);
  REQUIRE_MESSAGE(flora::build_flora_container(file, {}, 0, flat, nullptr, error), error);
  CHECK(flat.source_hash != none.source_hash);
  const u32 code = geometry::leaf_lean_code(1.4f);
  CHECK(code == 11u);
  REQUIRE(none.materials.size() == 2);  // the blades', and the cards'
  REQUIRE(flat.materials.size() == none.materials.size());
  for (u32 m = 0; m < none.materials.size(); ++m) {
    CAPTURE(m);
    CHECK(geometry::alpha_word_lean(none.materials[m].alpha) == 0u);
    CHECK(flat.materials[m].alpha ==
          geometry::alpha_word_with_lean(none.materials[m].alpha, code));
    // And through the material a load makes of the record, and back.
    assets::Material loaded;
    assets::set_alpha_word(loaded, flat.materials[m].alpha);
    CHECK(loaded.leaf_lean == code);
    CHECK(geometry::alpha_word_lean(assets::alpha_word(loaded)) == code);
  }
  REQUIRE(flat.textures.size() == none.textures.size());
  for (u32 i = 0; i < none.textures.size(); ++i)
    CHECK(flat.textures[i].key == none.textures[i].key);
  REQUIRE(!none.sward_vertices.empty());
  REQUIRE(flat.sward_vertices.size() == none.sward_vertices.size());
  CHECK(std::memcmp(flat.sward_vertices.data(), none.sward_vertices.data(),
                    none.sward_vertices.size() * sizeof(geometry::ClusterFileSwardVertex)) == 0);
  for (const f32 bad : {0.1f, 3.0f, -1.0f, std::numeric_limits<f32>::quiet_NaN()}) {
    flora::Sward p;
    p.leaf_chi = bad;
    error.clear();
    CHECK_FALSE(flora::sward_in_range(p, error));
    CHECK(error.find("leaf_chi") != std::string::npos);
  }
  for (const char* species : {"perennial_ryegrass", "red_fescue", "kentucky_bluegrass",
                              "tall_fescue", "mat_grass", "creeping_bentgrass"}) {
    CAPTURE(species);
    flora::Sward p;
    p.species = species;
    p.fit_lods = false;
    assets::MeshData mesh;
    flora::Motion motion;
    flora::TreeReport report;
    flora::TreeLevels levels;
    REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, &motion, &levels), error);
    REQUIRE(levels.leaf_index_end > levels.leaf_first_index);
    f64 area = 0.0, level = 0.0;
    for (u32 i = levels.leaf_first_index; i < levels.leaf_index_end; i += 3) {
      const Vec3 a = mesh.positions[mesh.indices[i]];
      const Vec3 twice = cross(mesh.positions[mesh.indices[i + 1]] - a,
                               mesh.positions[mesh.indices[i + 2]] - a);
      area += static_cast<f64>(length(twice));
      level += std::abs(static_cast<f64>(twice.y));
    }
    REQUIRE(area > 0.0);
    CHECK(level <= area * (1.0 + 1e-6));
    // The canopy law's own measure of a lean is this share: 0.155 at chi 0.25, 0.292 at 0.5, 0.500
    // at 1, 0.725 at 2.
    MESSAGE("KIND LEAN | " << species << " | the drawn leaves' area straight up over their own "
                           << level / area);
  }
}

// G248 (grass-sward.md, "The card's coverage tile by tile (G248)"): `card_tile_coverage` moves the
// card atlas's colour record alone — its options gain the card tile as the coverage tile, and its
// key follows — and off, the container's records and the recipe's key are what they were. G266
// (the owner, 2026-12-18) made it the default: a recipe that names nothing asks for it, and its key
// says so; a recipe that names it off keeps G248's atlas and the key it had.
TEST_CASE("sward: the card tile's coverage is asked of the card atlas alone, on by default") {
  flora::FloraFile file;
  file.species = "sward";
  file.sward.blades_m2 = 32;
  file.sward.card_px = 32;
  CHECK(file.sward.card_tile_coverage);  // G266: on by default
  CHECK(flora::canonical_flora_json(file).find("\"card_tile_coverage\":true") != std::string::npos);
  file.sward.card_tile_coverage = false;
  geometry::ClusterFileData off, on;
  std::string error;
  REQUIRE_MESSAGE(flora::build_flora_container(file, {}, 0, off, nullptr, error), error);
  const std::string key_off = flora::canonical_flora_json(file);
  CHECK(key_off.find("card_tile_coverage") == std::string::npos);
  file.sward.card_tile_coverage = true;
  REQUIRE_MESSAGE(flora::build_flora_container(file, {}, 0, on, nullptr, error), error);
  CHECK(flora::canonical_flora_json(file).find("\"card_tile_coverage\":true") != std::string::npos);
  REQUIRE(off.impostors.size() == 1);
  REQUIRE(on.textures.size() == off.textures.size());
  const i32 colour = off.materials[off.impostors[0].material].base_color_image;
  REQUIRE(colour >= 0);
  u32 moved = 0;
  for (u32 i = 0; i < off.textures.size(); ++i) {
    const geometry::ClusterFileTexture& a = off.textures[i];
    const geometry::ClusterFileTexture& b = on.textures[i];
    CHECK(a.source_hash == b.source_hash);  // the bake itself is the same bytes
    CHECK(a.roles == b.roles);
    if (a.options == b.options && a.key == b.key) continue;
    ++moved;
    CHECK(i == static_cast<u32>(colour));
    texture::TextureBuildOptions before, after;
    REQUIRE(texture::unpack_texture_options(a.options, before));
    REQUIRE(texture::unpack_texture_options(b.options, after));
    CHECK(before.coverage_tile == 0);
    CHECK(after.coverage_tile == 32);
    CHECK(after.alpha_cutoff == before.alpha_cutoff);
    CHECK(after.alpha_cutoff != 0);
    CHECK(b.key == texture::texture_cache_key(b.source_hash, after));
    CHECK(texture::coverage_tile_fits(after, on.impostors[0].columns * 32,
                                      on.impostors[0].rows * 32));
  }
  CHECK(moved == 1);
}
