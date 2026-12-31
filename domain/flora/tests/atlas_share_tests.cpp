// Atlases shared by a species and a size class (atlas_share.h; flora.md, "Atlases shared by a size
// class"; G230): trees of one class embed the same images, their stars stand on their own trunks, a
// crown the class does not stand for keeps its own, and a recipe that does not ask builds and keys
// as it did.

#include <core/hash/hash.h>
#include <domain/assets/mesh_generator.h>
#include <domain/flora/atlas_share.h>
#include <domain/flora/flora.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/flora_species.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

using namespace engine;

namespace {

// Small trees and small tiles, so a case solves and bakes in a debug test's few seconds.
flora::FloraFile small_tree(const char* species, u64 seed, f32 height) {
  flora::FloraFile f;
  f.species = species;
  f.tree.seed = seed;
  f.tree.height_m = height;
  f.tree.triangle_budget = 8000;
  f.tree.card_bake_px = 16;
  f.tree.impostor_px = 32;
  f.share_atlases = true;
  return f;
}

struct Solved {
  assets::MeshData mesh;
  flora::Motion motion;
  flora::TreeLevels levels;
  flora::CrownClass of;
};

void solve(const flora::FloraFile& f, Solved& out) {
  std::string error;
  REQUIRE_MESSAGE(flora::solve_flora(f, out.mesh, out.motion, nullptr, nullptr, error, &out.levels),
                  error);
  REQUIRE_FALSE(out.levels.levels.empty());
  out.of = flora::crown_class(flora::measure_crown(out.mesh, out.levels, out.motion),
                              f.atlas_class_step);
}

// Another tree of `first`'s class: a different seed and a slightly different height.
flora::FloraFile sibling_of(const flora::FloraFile& first, const Solved& solved, Solved& out) {
  flora::FloraFile f = first;
  f.tree.height_m = first.tree.height_m + 0.1f;
  bool found = false;
  for (u32 tried = 0; tried < 15 && !found; ++tried) {
    ++f.tree.seed;
    out = Solved{};
    solve(f, out);
    found = out.of == solved.of;
  }
  REQUIRE_MESSAGE(found, "no other seed of fifteen grew a crown of the first one's class");
  return f;
}

bool same_bytes(const Vector<u8>& a, const Vector<u8>& b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size()) == 0;
}

f64 apart(Vec3 a, Vec3 b) {
  const f64 x = static_cast<f64>(a.x) - static_cast<f64>(b.x);
  const f64 y = static_cast<f64>(a.y) - static_cast<f64>(b.y);
  const f64 z = static_cast<f64>(a.z) - static_cast<f64>(b.z);
  return std::sqrt(x * x + y * y + z * z);
}

Vec3 on_card(const flora::BakeView& c, f32 u, f32 v) {
  return Vec3{c.origin.x + c.u_axis.x * u + c.v_axis.x * v,
              c.origin.y + c.u_axis.y * u + c.v_axis.y * v,
              c.origin.z + c.u_axis.z * u + c.v_axis.z * v};
}

}  // namespace

TEST_CASE("shared atlases: a crown's class is its rung on the recipe's ladder") {
  const f64 s = flora::FloraFile{}.atlas_class_step;
  // The default step is 4^(1/3): three of them are a factor of four.
  CHECK(s * s * s == doctest::Approx(4.0));
  CHECK(flora::crown_class({0.0, 0.0, 0.0}, s) == flora::CrownClass{0, 0, 0});
  CHECK(flora::crown_class({0.999, 1.0, 1.58}, s) == flora::CrownClass{0, 1, 1});
  CHECK(flora::crown_class({s, 3.99, 4.01}, s) == flora::CrownClass{2, 3, 4});
  // One crown, two steps: the step is what the class is counted in.
  CHECK(flora::crown_class({1.3, 3.2, 8.0}, s) == flora::CrownClass{1, 3, 5});
  CHECK(flora::crown_class({1.3, 3.2, 8.0}, 1.26) == flora::CrownClass{2, 6, 9});
  for (const f64 step : {flora::k_least_class_step, 1.26, s, flora::k_most_class_step}) {
    CAPTURE(step);
    f64 edge = 1.0;
    for (u32 rung = 0; rung < 10; ++rung) {
      // The class's middle is in the class, half a step from either edge.
      const flora::CrownClass of{rung, rung, rung};
      CHECK(flora::crown_class(flora::crown_class_size(of, step), step) == of);
      // An edge is the rung above's to the last bit, whichever compiler multiplied it out.
      CHECK(flora::crown_class({edge, edge, edge}, step) ==
            flora::CrownClass{rung + 1, rung + 1, rung + 1});
      const f64 under = edge * (1.0 - 1e-12);
      CHECK(flora::crown_class({under, under, under}, step) == of);
      edge *= step;
    }
  }
  // The least step's ladder still closes above the largest tree the solver grows (60 m tall, limbs
  // to 0.9 of that on either side), so the open class past its end is nobody's.
  CHECK(flora::crown_class({60.0, 60.0, 120.0}, flora::k_least_class_step).width < 24);
}

TEST_CASE("shared atlases: the stand-in is the class's and no one tree's") {
  const flora::CrownClass of{2, 5, 5};
  for (const char* species : {"maple", "oak", "ash", "spruce", "pine"}) {
    CAPTURE(std::string(species));
    flora::FloraFile a = small_tree(species, 7, 9.0f);
    flora::FloraFile b = small_tree(species, 41, 14.0f);
    b.tree.crown_scale = 0.8f;
    b.tree.crown_base = 0.3f;
    b.tree.vitality = 0.6f;
    flora::FloraFile stand_a, stand_b, other;
    REQUIRE(flora::atlas_stand_in(a, of, stand_a));
    REQUIRE(flora::atlas_stand_in(b, of, stand_b));
    CHECK(flora::canonical_flora_json(stand_a) == flora::canonical_flora_json(stand_b));
    // It shares nothing itself, so its own build is a plain tree's.
    CHECK_FALSE(stand_a.share_atlases);
    REQUIRE(flora::atlas_stand_in(a, flora::CrownClass{2, 5, 4}, other));
    CHECK(flora::canonical_flora_json(stand_a) != flora::canonical_flora_json(other));
    // Another step asks for another tree, and is again no one tree's. The class is the one this
    // step puts about the same crown (1.8 m of clear stem, 7.1 m of leaves).
    a.atlas_class_step = b.atlas_class_step = 1.26;
    const flora::CrownClass finer{3, 9, 9};
    flora::FloraFile finer_a, finer_b;
    REQUIRE(flora::atlas_stand_in(a, finer, finer_a));
    REQUIRE(flora::atlas_stand_in(b, finer, finer_b));
    CHECK(flora::canonical_flora_json(finer_a) == flora::canonical_flora_json(finer_b));
    CHECK(finer_a.tree.height_m != stand_a.tree.height_m);
  }
}

TEST_CASE("shared atlases: two trees of a class embed the same images") {
  for (const char* species : {"maple", "spruce"}) {
    CAPTURE(std::string(species));
    const flora::FloraFile first = small_tree(species, 1, 7.0f);
    Solved a, b;
    solve(first, a);
    const flora::FloraFile second = sibling_of(first, a, b);
    REQUIRE(a.levels.levels.size() > 0);

    const flora::BakeLook look{};
    Vector<flora::SharedLevel> of_a, of_b;
    std::string error;
    REQUIRE_MESSAGE(
        flora::share_atlases(first, look, a.motion, a.mesh, a.levels, of_a, nullptr, error), error);
    REQUIRE_MESSAGE(
        flora::share_atlases(second, look, b.motion, b.mesh, b.levels, of_b, nullptr, error),
        error);
    u32 both = 0;
    for (u32 k = 0; k < of_a.size() && k < of_b.size(); ++k) {
      if (!of_a[k].used || !of_b[k].used) continue;
      if (a.levels.levels[k].kind != b.levels.levels[k].kind ||
          a.levels.levels[k].merge != b.levels.levels[k].merge)
        continue;
      ++both;
      CHECK(same_bytes(of_a[k].atlas.colour, of_b[k].atlas.colour));
      CHECK(same_bytes(of_a[k].atlas.normal, of_b[k].atlas.normal));
    }
    // The case is about nothing if the guard keeps every level of one of them apart.
    REQUIRE(both > 0);

    // And so do their containers, whose texture records are the keys a load uploads by.
    geometry::ClusterFileData file_a, file_b;
    flora::TreeReport report_a, report_b;
    REQUIRE_MESSAGE(
        flora::build_flora_container(first, {}, 0, file_a, nullptr, error, nullptr, &report_a),
        error);
    REQUIRE_MESSAGE(
        flora::build_flora_container(second, {}, 0, file_b, nullptr, error, nullptr, &report_b),
        error);
    CHECK(report_a.shared_levels > 0);
    CHECK(report_a.crown_length_class == report_b.crown_length_class);
    REQUIRE(file_a.textures.size() == file_a.images.size());
    REQUIRE(file_b.textures.size() == file_b.images.size());
    u32 same = 0;
    for (const geometry::ClusterFileTexture& t : file_a.textures) {
      for (const geometry::ClusterFileTexture& u : file_b.textures) {
        if (t.key == 0 || t.key != u.key) continue;
        ++same;
        break;
      }
    }
    CHECK(same >= 2u * both);
    CHECK(file_a.source_hash != file_b.source_hash);
    // The coverage errors still rise along the chain, whichever levels were shared.
    for (u32 k = 1; k < file_a.impostors.size(); ++k) {
      CHECK(file_a.impostors[k].coverage > file_a.impostors[k - 1].coverage);
      CHECK(file_a.impostors[k].error > file_a.impostors[k - 1].error);
    }
  }
}

TEST_CASE("shared atlases: a shared star stands on the tree's own trunk, foot to top") {
  const flora::FloraFile f = small_tree("maple", 1, 7.0f);
  Solved t;
  solve(f, t);
  REQUIRE(t.levels.levels.back().kind == flora::ImpostorKind::tree);
  f64 foot = 1e300, top = -1e300;
  for (u32 i = 0; i < t.levels.leaf_index_end; ++i) {
    const f64 y = static_cast<f64>(t.mesh.positions[t.mesh.indices[i]].y);
    foot = std::min(foot, y);
    top = std::max(top, y);
  }
  Vector<flora::SharedLevel> shared;
  std::string error;
  REQUIRE_MESSAGE(flora::share_atlases(f, flora::BakeLook{}, t.motion, t.mesh, t.levels, shared,
                                       nullptr, error),
                  error);
  REQUIRE(shared.back().used);
  const flora::TreeLevel& star = t.levels.levels.back();
  REQUIRE(star.indices.size() == 6u * star.jobs.size());
  const Vec3 axis = t.motion.parts[flora::k_trunk_part].pivot;
  for (u32 j = 0; j < star.jobs.size(); ++j) {
    const flora::BakeView& card = star.jobs[j].card;
    // The plane's origin is off the axis along its own normal only, so the trunk painted at the
    // tile's zero is drawn on the trunk.
    const f64 beside = static_cast<f64>(card.origin.x - axis.x) * static_cast<f64>(card.u_axis.x) +
                       static_cast<f64>(card.origin.z - axis.z) * static_cast<f64>(card.u_axis.z);
    CHECK(std::abs(beside) < 1e-3);
    // The quad drawn is the card the coverage bake measured.
    const Vec3 a = t.mesh.positions[star.indices[6u * j]];
    const Vec3 c = t.mesh.positions[star.indices[6u * j + 2u]];
    CHECK(apart(a, on_card(card, card.u_min, card.v_min)) < 1e-3);
    CHECK(apart(c, on_card(card, card.u_max, card.v_max)) < 1e-3);
    CHECK(static_cast<f64>(a.y) > foot - 1e-3);
    CHECK(static_cast<f64>(c.y) < top + 1e-3);
  }
}

TEST_CASE("shared atlases: the recipe's step is the one its atlases are baked at") {
  // The step is in the container's key, so it has to be in the pictures too: one tree at two steps
  // is put in the class each step says and draws another stand-in's star.
  flora::FloraFile f = small_tree("maple", 1, 7.0f);
  const f64 steps[2] = {f.atlas_class_step, 1.26};
  flora::CrownClass of[2];
  Vector<flora::SharedLevel> shared[2];
  for (u32 k = 0; k < 2; ++k) {
    CAPTURE(steps[k]);
    f.atlas_class_step = steps[k];
    Solved t;
    solve(f, t);
    of[k] = t.of;
    flora::TreeReport report;
    std::string error;
    REQUIRE_MESSAGE(flora::share_atlases(f, flora::BakeLook{}, t.motion, t.mesh, t.levels,
                                         shared[k], &report, error),
                    error);
    CHECK(report.crown_clear_class == t.of.clear);
    CHECK(report.crown_length_class == t.of.length);
    CHECK(report.crown_width_class == t.of.width);
    // The case is about nothing if the guard keeps the star at either step.
    REQUIRE(report.shared_levels > 0);
    REQUIRE(shared[k].back().used);
  }
  CHECK_FALSE(of[0] == of[1]);
  CHECK_FALSE(same_bytes(shared[0].back().atlas.colour, shared[1].back().atlas.colour));
}

TEST_CASE("shared atlases: a crown the class does not stand for keeps its own") {
  const flora::FloraFile f = small_tree("maple", 1, 7.0f);
  Solved t;
  solve(f, t);
  // Nineteen leaves in twenty gone: the class's cards would draw the crown it had.
  u32 leaf = 0;
  for (u32 i = t.levels.leaf_first_index; i + 2 < t.levels.leaf_index_end; i += 3)
    if (leaf++ % 20u != 0u) t.mesh.indices[i + 1] = t.mesh.indices[i + 2] = t.mesh.indices[i];
  const Vector<Vec3> positions = t.mesh.positions;
  const f32 error_before = t.levels.levels.back().error;
  Vector<flora::SharedLevel> shared;
  flora::TreeReport report;
  std::string error;
  REQUIRE_MESSAGE(flora::share_atlases(f, flora::BakeLook{}, t.motion, t.mesh, t.levels, shared,
                                       &report, error),
                  error);
  CHECK(report.shared_levels == 0);
  for (const flora::SharedLevel& level : shared)
    CHECK_FALSE(level.used);
  // And its star is where it stood.
  REQUIRE(t.mesh.positions.size() == positions.size());
  CHECK(std::memcmp(t.mesh.positions.data(), positions.data(), positions.size() * sizeof(Vec3)) ==
        0);
  CHECK(t.levels.levels.back().error == error_before);
}

TEST_CASE("shared atlases: a recipe that does not ask builds and keys as it did") {
  std::string error;
  flora::FloraFile absent, spelled, asked;
  const std::string tree =
      R"("species":"maple","tree":{"seed":1,"height_m":7,"triangle_budget":8000,)"
      R"("card_bake_px":16,"impostor_px":32})";
  REQUIRE_MESSAGE(flora::read_flora_file("{" + tree + "}", absent, error), error);
  REQUIRE_MESSAGE(flora::read_flora_file("{" + tree + R"(,"share_atlases":false})", spelled, error),
                  error);
  REQUIRE_MESSAGE(flora::read_flora_file("{" + tree + R"(,"share_atlases":true})", asked, error),
                  error);
  const std::string canonical = flora::canonical_flora_json(absent);
  CHECK(canonical.find("share_atlases") == std::string::npos);
  CHECK(flora::canonical_flora_json(spelled) == canonical);

  // Asking for them says so in what the container records, and that reads back.
  const std::string asking = flora::canonical_flora_json(asked);
  CHECK(asking.find("share_atlases") != std::string::npos);
  flora::FloraFile back;
  REQUIRE_MESSAGE(flora::read_flora_file(asking, back, error), error);
  CHECK(back.share_atlases);

  // The container's key moves and the tree's shape, which the deadwood keys by, does not.
  u64 key_absent = 0, key_spelled = 0, key_asked = 0;
  REQUIRE(flora::flora_source_hash_with(absent, {}, key_absent, error));
  REQUIRE(flora::flora_source_hash_with(spelled, {}, key_spelled, error));
  REQUIRE(flora::flora_source_hash_with(asked, {}, key_asked, error));
  CHECK(key_absent == key_spelled);
  const f64 step = asked.atlas_class_step;
  CHECK(key_asked == hash_combine(hash_combine(key_absent, flora::k_atlas_share_version),
                                  hash_bytes(&step, sizeof(step))));
  CHECK(flora::flora_source_hash(asked) == flora::flora_source_hash(absent));

  geometry::ClusterFileData data;
  flora::TreeReport report;
  REQUIRE_MESSAGE(
      flora::build_flora_container(absent, {}, 0, data, nullptr, error, nullptr, &report), error);
  CHECK(report.shared_levels == 0);
  // The whole container, key and bytes, as it was before sharing existed: `cluster_file_hash` of
  // this recipe's container and its source hash, both read from a build of the tree G230 joined,
  // without G230 (MSVC, 2026-12-23). A change that means to move a tree's bytes takes them again.
  // G353 (2026-12-28): `k_cluster_cache_version` 17 moved the container by its build key alone; it
  // was 738705759500730258 at 16.
  constexpr u64 k_container_before = 11441523732126947109ull;
  constexpr u64 k_source_before = 2325071618233816474ull;
  CHECK(geometry::cluster_file_hash(data) == k_container_before);
  CHECK(data.source_hash == k_source_before);
}

TEST_CASE("shared atlases: the classes' step is in the key when a recipe shares, and only then") {
  std::string error;
  const auto read = [&error](const std::string& rest) {
    flora::FloraFile file;
    error.clear();
    REQUIRE_MESSAGE(
        flora::read_flora_file(R"({"species":"maple","tree":{"seed":1,"height_m":7})" + rest + "}",
                               file, error),
        error);
    return file;
  };
  const auto key = [&error](const flora::FloraFile& file) {
    u64 out = 0;
    REQUIRE(flora::flora_source_hash_with(file, {}, out, error));
    return out;
  };
  // Without sharing it is not read: no step moves the canonical text or a key, not even one that
  // sharing would refuse.
  const flora::FloraFile plain = read("");
  for (const char* step : {"1.26", "1.587", "0.5"}) {
    CAPTURE(std::string(step));
    const flora::FloraFile file = read(std::string(R"(,"atlas_class_step":)") + step);
    CHECK(file.atlas_class_step != plain.atlas_class_step);
    CHECK(flora::canonical_flora_json(file) == flora::canonical_flora_json(plain));
    CHECK(flora::flora_source_hash(file) == flora::flora_source_hash(plain));
    CHECK(key(file) == key(plain));
  }

  // With it, the default spelled out is the default, and any other step is another container.
  const std::string on = R"(,"share_atlases":true)";
  const flora::FloraFile shares = read(on);
  const flora::FloraFile spelled = read(on + R"(,"atlas_class_step":1.5874010519681994)");
  const flora::FloraFile finer = read(on + R"(,"atlas_class_step":1.26)");
  const flora::FloraFile near_default = read(on + R"(,"atlas_class_step":1.587)");
  CHECK(flora::canonical_flora_json(spelled) == flora::canonical_flora_json(shares));
  CHECK(key(spelled) == key(shares));
  CHECK(key(shares) != key(plain));
  CHECK(key(finer) != key(plain));
  CHECK(key(finer) != key(shares));
  CHECK(key(near_default) != key(shares));
  CHECK(key(near_default) != key(finer));
  // The tree's shape is one whatever the step, and the container's record reads back to its key.
  CHECK(flora::flora_source_hash(finer) == flora::flora_source_hash(plain));
  flora::FloraFile back;
  REQUIRE_MESSAGE(flora::read_flora_file(flora::canonical_flora_json(finer), back, error), error);
  CHECK(back.atlas_class_step == finer.atlas_class_step);
  CHECK(key(back) == key(finer));
}

TEST_CASE("shared atlases: a step that makes a class empty or endless is refused with a sentence") {
  std::string error;
  flora::FloraFile file;
  const auto reads = [&](const char* step) {
    error.clear();
    return flora::read_flora_file(
        std::string(R"({"species":"maple","share_atlases":true,"atlas_class_step":)") + step + "}",
        file, error);
  };
  for (const char* step : {"1.25", "1.26", "1.587", "2", "4"}) {
    CAPTURE(std::string(step));
    CHECK_MESSAGE(reads(step), error);
  }
  for (const char* step : {"1", "1.0", "0.63", "0", "-1.587", "1.2499", "4.001", "1e300", "null"}) {
    CAPTURE(std::string(step));
    CHECK_FALSE(reads(step));
    CHECK(error.find("atlas_class_step") != std::string::npos);
  }
  // JSON has no NaN and no infinity; a number past a double's range does not parse.
  CHECK_FALSE(reads("NaN"));
  CHECK_FALSE(reads("1e999"));

  // A recipe built in code never went through the reader. Its step is refused where it is used, and
  // by the reader when it comes back as text (a remain's source tree does), never by an assert.
  const f64 no_number = std::numeric_limits<f64>::quiet_NaN();
  const f64 endless = std::numeric_limits<f64>::infinity();
  for (const f64 step : {no_number, endless, -endless, 1.0, 0.0}) {
    CAPTURE(step);
    error.clear();
    CHECK_FALSE(flora::class_step_in_range(step, error));
    CHECK(error.find("atlas_class_step") != std::string::npos);
    flora::FloraFile built = small_tree("maple", 1, 7.0f);
    built.atlas_class_step = step;
    flora::FloraFile stand;
    CHECK_FALSE(flora::atlas_stand_in(built, flora::CrownClass{2, 5, 5}, stand));
    CHECK_FALSE(flora::read_flora_file(flora::canonical_flora_json(built), file, error));
    assets::MeshData mesh;
    flora::Motion motion;
    flora::TreeLevels levels;
    Vector<flora::SharedLevel> shared;
    error.clear();
    CHECK_FALSE(flora::share_atlases(built, flora::BakeLook{}, motion, mesh, levels, shared,
                                     nullptr, error));
    CHECK(error.find("atlas_class_step") != std::string::npos);
  }
}

TEST_CASE("shared atlases: a species may ask when it can be grown from a size, and no other may") {
  // The property is the species table's, `FloraSpeciesInfo::profile`, so a species added to it is
  // held here with no list to edit: it may ask exactly when a stand-in can be grown for a class.
  std::string error;
  flora::FloraFile file;
  u32 may = 0, may_not = 0;
  for (const geometry::FloraSpeciesInfo& info : geometry::k_flora_species) {
    const std::string name(info.name);
    CAPTURE(name);
    const std::string text = R"({"species":")" + name + R"(","share_atlases":true})";
    error.clear();
    const bool read = flora::read_flora_file(text, file, error);
    CHECK_MESSAGE(read == info.profile, error);
    if (!info.profile) {
      ++may_not;
      CHECK(error.find("share_atlases") != std::string::npos);
    }
    flora::FloraFile asks, stand;
    asks.species = name;
    CHECK(flora::atlas_stand_in(asks, flora::CrownClass{2, 5, 5}, stand) == info.profile);
    if (info.profile) ++may;
  }
  CHECK(may > 0);
  CHECK(may_not > 0);
  // A profile's juvenile model is grown by other rules.
  CHECK_FALSE(flora::read_flora_file(
      R"({"species":"maple","share_atlases":true,"regeneration":{"height_m":0.4,"plants":3}})",
      file, error));
  CHECK(error.find("regeneration") != std::string::npos);
}
