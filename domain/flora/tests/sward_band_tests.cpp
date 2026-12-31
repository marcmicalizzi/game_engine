// G246 (docs/experiments/sward-band-by-leaf-width.md): a sward entry's own hand-off band. The entry
// says the width its leaves are drawn at and the pixels one is to cover at the band's centre; the
// generator declares the size that is on every mesh of its families, near forms and cards alike,
// and places the same patches, to the bit, whatever it declares. What the renderer makes of the
// size is systems/renderer/tests/handoff_band_tests.cpp's.
#include <core/schema/json_reflect.h>
#include <domain/flora/flora.h>
#include <domain/flora/sward.h>
#include <domain/scene_gen/scene_gen.h>

#include <doctest/doctest.h>

#include <cstring>
#include <span>
#include <string>

using namespace engine;

namespace {

struct BandGround {
  scene_gen::GroundMaskInfo info;
  Vector<u32> words;
};
const scene_gen::GroundMaskOps k_band_masks{
    .present = [](const void*, i32, i32) noexcept { return true; },
    .info =
        [](const void* state, scene_gen::GroundMaskInfo& out) noexcept {
          out = static_cast<const BandGround*>(state)->info;
          return true;
        },
    .tile =
        [](const void* state, i32, i32, std::span<u32> out) noexcept {
          const auto& g = *static_cast<const BandGround*>(state);
          for (u32 i = 0; i < g.words.size(); ++i)
            out[i] = g.words[i];
          return true;
        }};

// One 16 m tile of 1 m cells painted `weight` of 255 with grass, two density classes of two
// variants each, opened with `p`'s own fields.
struct BandMeadow {
  BandGround ground;
  scene_gen::Context ctx;
  const scene_gen::PlacementGeneratorDesc* gen = nullptr;
  void* state = nullptr;
  std::string error;
  BandMeadow(flora::SwardPlacements p, u32 weight) {
    ground.info.cells = 16;
    ground.info.spacing_mm = 1000;
    ground.info.palette = 2;
    ground.info.tile_max_x = 0;
    ground.info.tile_max_z = 0;
    ground.words.resize(scene_gen::mask_tile_words(16), 0);
    ground.words[0] = 0xffff0001u;  // the grass, palette 1, in channel 0
    for (u32 i = 0; i < scene_gen::mask_points(16); ++i)
      ground.words[i + 1] = weight;
    ctx.tile_size = 16;
    ctx.ground.context = &ground;
    ctx.ground.surface_fn = [](const void*, i64, i64) noexcept -> f64 { return 3.0; };
    ctx.ground.masks_fn = [](const void* s, scene_gen::GroundMasks& out, std::string*) {
      out = {&k_band_masks, s};
      return true;
    };
    p.layer = 1;
    for (const f32 density : {.5f, 1.0f}) {
      flora::SwardFamily family;
      family.density = density;
      const std::string name = density < 1 ? "half" : "full";
      for (const char* variant : {"-0", "-1"}) {
        family.near.push_back(name + variant + ".near.clusters");
        family.cards.push_back(name + variant + ".cards.clusters");
      }
      p.families.push_back(family);
    }
    gen = scene_gen::GeneratorRegistry::global().find_placement("sward");
    REQUIRE(gen != nullptr);
    if (!gen->open(schema::to_json(p), ctx, &state, &error)) state = nullptr;
  }
  BandMeadow(const BandMeadow&) = delete;
  BandMeadow& operator=(const BandMeadow&) = delete;
  ~BandMeadow() {
    if (state != nullptr) gen->close(state);
  }
  Vector<scene_gen::PlacementMesh> meshes() {
    Vector<scene_gen::PlacementMesh> out;
    REQUIRE_MESSAGE(gen->meshes(state, ctx, out, &error), error);
    return out;
  }
  scene_gen::Placements tile(u8 ring) {
    ctx.ring = ring;
    scene_gen::Placements out;
    REQUIRE_MESSAGE(gen->tile(state, {0, 0}, ctx, out, &error), error);
    return out;
  }
};

bool same_placement(const scene_gen::Placement& a, const scene_gen::Placement& b) {
  return std::memcmp(&a.position, &b.position, sizeof(a.position)) == 0 &&
         std::memcmp(&a.rotation, &b.rotation, sizeof(a.rotation)) == 0 &&
         std::memcmp(&a.scale, &b.scale, sizeof(a.scale)) == 0 &&
         std::memcmp(&a.lift, &b.lift, sizeof(a.lift)) == 0 && a.mesh == b.mesh && a.id == b.id &&
         a.handoff == b.handoff;
}

}  // namespace

TEST_CASE("sward band: an entry that names none declares none, and is not asked for its leaf") {
  flora::SwardPlacements p;
  CHECK(p.handoff_leaf_px == 0);  // the default is today's band
  // The two fields the switch reads are not read while it is off, so no value of theirs refuses.
  p.leaf_width_mm = -1;
  p.handoff_fade = 9;
  BandMeadow meadow(p, 255);
  REQUIRE_MESSAGE(meadow.state != nullptr, meadow.error);
  const auto meshes = meadow.meshes();
  REQUIRE(meshes.size() == 8u);
  for (const scene_gen::PlacementMesh& mesh : meshes)
    CHECK(mesh.handoff == scene_gen::HandoffBand{});
}

TEST_CASE("sward band: a named band is on every near form and card, and moves no placement") {
  flora::SwardPlacements named;
  named.handoff_leaf_px = .5f;
  named.leaf_width_mm = 5;
  named.handoff_fade = .4f;
  for (const u32 weight : {255u, 96u}) {  // settled cells, and cells thinned from the class above
    CAPTURE(weight);
    BandMeadow on(named, weight);
    BandMeadow off(flora::SwardPlacements{}, weight);
    REQUIRE_MESSAGE(on.state != nullptr, on.error);
    REQUIRE_MESSAGE(off.state != nullptr, off.error);
    const auto meshes = on.meshes();
    const auto plain = off.meshes();
    REQUIRE(meshes.size() == plain.size());
    for (u32 m = 0; m < meshes.size(); ++m) {
      CHECK(meshes[m].path == plain[m].path);
      CHECK(meshes[m].handoff.pixel_m == doctest::Approx(.010).epsilon(1e-6));  // 5 mm at half one
      CHECK(meshes[m].handoff.fade == .4f);
      CHECK(meshes[m].handoff == meshes[0].handoff);
    }
    for (const u8 ring : {scene_gen::k_no_ring, u8{0}, u8{1}, u8{2}}) {
      CAPTURE(ring);
      const scene_gen::Placements a = on.tile(ring);
      const scene_gen::Placements b = off.tile(ring);
      REQUIRE(a.instances.size() == b.instances.size());
      if (ring == 0) REQUIRE(a.instances.size() > 0u);
      u32 moved = 0;
      for (u32 i = 0; i < a.instances.size(); ++i)
        moved += same_placement(a.instances[i], b.instances[i]) ? 0u : 1u;
      CHECK(moved == 0u);
    }
  }
}

TEST_CASE("sward band: every sward mesh of an entry with a community has it, and no plant has") {
  flora::SwardPlacements p;
  p.handoff_leaf_px = 1;
  p.leaf_width_mm = 5;
  flora::MeadowSpecies clover;  // authored near and far, so that nothing is written or read
  clover.species = "trifolium_pratense";
  clover.mesh = "clover.clusters";
  clover.far = "clover.far.clusters";
  p.community.push_back(clover);
  BandMeadow meadow(p, 255);
  REQUIRE_MESSAGE(meadow.state != nullptr, meadow.error);
  const auto meshes = meadow.meshes();
  u32 swards = 0;
  for (const scene_gen::PlacementMesh& mesh : meshes) {
    CAPTURE(mesh.path);
    const bool sward = mesh.name == "sward";
    swards += sward ? 1u : 0u;
    CHECK((mesh.handoff == scene_gen::HandoffBand{}) == !sward);
    if (sward) CHECK(mesh.handoff == meshes[0].handoff);
  }
  CHECK(swards == 8u);  // two families of two near forms and two cards
  CHECK(meshes.size() == swards + 2u);
}

// The far card's steps (G275) are meshes of the entry's too, opened after its forms: a step without
// the band would hand over at the session's distance beside blades that hand over at the entry's,
// and leave bare ground between.
TEST_CASE("sward band: every step mesh of an entry whose far cards are stepped has it") {
  flora::SwardPlacements p;
  p.handoff_leaf_px = 1;
  p.leaf_width_mm = 5;
  p.far_share = flora::SwardFarShare::centred;
  flora::SwardFamily quarter;  // under the fixture's two, which name no steps
  quarter.density = .25f;
  quarter.near.push_back("quarter-0.near.clusters");
  quarter.cards.push_back("quarter-0.cards.clusters");
  for (const char* step : {"quarter-0.s14.clusters", "quarter-0.s15.clusters"})
    quarter.steps.push_back(step);
  p.families.push_back(quarter);
  BandMeadow meadow(p, 255);
  REQUIRE_MESSAGE(meadow.state != nullptr, meadow.error);
  const auto meshes = meadow.meshes();
  REQUIRE(meshes.size() == 12u);  // two forms of one variant, eight of the fixture's, two steps
  u32 steps = 0;
  for (const scene_gen::PlacementMesh& mesh : meshes) {
    CAPTURE(mesh.path);
    steps += mesh.path.find(".s1") != std::string::npos ? 1u : 0u;
    CHECK(mesh.handoff.pixel_m == doctest::Approx(.005).epsilon(1e-6));
    CHECK(mesh.handoff == meshes[0].handoff);
  }
  CHECK(steps == 2u);
}

// G366: the width itself is said whether or not a band is, on every form a patch is drawn as and on
// no plant; a number the band's switch would have refused says none rather than refusing.
TEST_CASE("sward: every mesh of an entry's families says how wide its leaves are drawn") {
  flora::SwardPlacements p;
  p.far_share = flora::SwardFarShare::centred;
  flora::SwardFamily quarter;
  quarter.density = .25f;
  quarter.near.push_back("quarter-0.near.clusters");
  quarter.cards.push_back("quarter-0.cards.clusters");
  for (const char* step : {"quarter-0.s14.clusters", "quarter-0.s15.clusters"})
    quarter.steps.push_back(step);
  p.families.push_back(quarter);
  flora::MeadowSpecies clover;
  clover.species = "trifolium_pratense";
  clover.mesh = "clover.clusters";
  clover.far = "clover.far.clusters";
  p.community.push_back(clover);
  struct Said {
    f32 mm, metres;
  };
  for (const Said said : {Said{8, .008f}, Said{5, .005f}, Said{0, 0}, Said{101, 0}}) {
    CAPTURE(said.mm);
    p.leaf_width_mm = said.mm;
    BandMeadow meadow(p, 255);
    REQUIRE_MESSAGE(meadow.state != nullptr, meadow.error);
    u32 swards = 0;
    for (const scene_gen::PlacementMesh& mesh : meadow.meshes()) {
      CAPTURE(mesh.path);
      const bool sward = mesh.name == "sward";
      swards += sward ? 1u : 0u;
      CHECK(mesh.leaf_width_m == doctest::Approx(sward ? said.metres : 0.0f).epsilon(1e-6));
      CHECK(mesh.handoff == scene_gen::HandoffBand{});
    }
    CHECK(swards == 12u);
  }
}

TEST_CASE("sward band: a number out of its range is refused by the field's name") {
  const auto refused = [](const flora::SwardPlacements& p, const char* field) {
    BandMeadow meadow(p, 255);
    CAPTURE(std::string(field));
    CHECK(meadow.state == nullptr);
    CHECK(meadow.error.find(field) != std::string::npos);
  };
  flora::SwardPlacements p;
  p.handoff_leaf_px = -1;
  refused(p, "handoff_leaf_px");
  p.handoff_leaf_px = .05f;
  refused(p, "handoff_leaf_px");
  p.handoff_leaf_px = 9;
  refused(p, "handoff_leaf_px");
  p.handoff_leaf_px = 1;
  p.leaf_width_mm = 0;
  refused(p, "leaf_width_mm");
  p.leaf_width_mm = 101;
  refused(p, "leaf_width_mm");
  p.leaf_width_mm = 8;
  p.handoff_fade = 0;
  refused(p, "handoff_fade");
  p.handoff_fade = 1.5f;
  refused(p, "handoff_fade");
}

TEST_CASE("sward band: a recipe's drawn leaf is its widest kind's mean at the floor it draws to") {
  flora::Sward p;
  p.species = "perennial_ryegrass";  // 2 to 6 mm: drawn at the floor
  p.leaf_floor_mm = 8;
  CHECK(flora::sward_drawn_leaf_width_m(p) == doctest::Approx(.008).epsilon(1e-9));
  p.leaf_floor_mm = 5;
  CHECK(flora::sward_drawn_leaf_width_m(p) == doctest::Approx(.005).epsilon(1e-9));
  p.leaf_floor_mm = 2.5f;  // under the kind's own mean: its own
  CHECK(flora::sward_drawn_leaf_width_m(p) == doctest::Approx(.004).epsilon(1e-6));
  // A mix is its widest kind's: a cut lawn's leaves are all at 5 mm but a broad one's.
  flora::SwardShare broad;
  broad.species = "tall_fescue";  // 3 to 13 mm
  broad.share = .2f;
  p.leaf_floor_mm = 5;
  p.mix.push_back(broad);
  CHECK(flora::sward_drawn_leaf_width_m(p) == doctest::Approx(.008).epsilon(1e-6));
  p.species = "no such grass";
  CHECK(flora::sward_drawn_leaf_width_m(p) == 0.0);
}
