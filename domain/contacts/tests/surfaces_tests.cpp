// What the ground is at a place (docs/subsystems/contacts.md, "What a surface is"), over a mask
// level made here.
#include "contacts_test_ground.h"

#include <domain/contacts/surfaces.h>

#include <doctest/doctest.h>

#include <limits>
#include <schemas/scene.h>
#include <string>

using namespace engine;
using namespace engine::contacts;
using engine::contacts::testing::MaskGround;

TEST_CASE("contacts: a layer's kind is its name's - then its response's") {
  ContactTable record;
  SurfaceName dune;
  dune.name = "dune";
  dune.kind = SurfaceKind::Gravel;
  record.surfaces.push_back(dune);
  CompiledTable table;
  std::string error;
  REQUIRE_MESSAGE(table.compile(record, &error), error);

  scene::TerrainMaterials materials;
  materials.layers.resize(4);
  materials.layers[0].name = "dune";
  materials.layers[0].response = scene::TerrainResponse::Sand;  // the table's word comes first
  materials.layers[1].name = "beach";
  materials.layers[1].response = scene::TerrainResponse::Sand;
  materials.layers[2].name = "drift";
  materials.layers[2].response = scene::TerrainResponse::Snow;
  materials.layers[3].name = "moss";
  Vector<SurfaceKind> kinds;
  layer_kinds(materials, table, kinds);
  REQUIRE(kinds.size() == 4u);
  CHECK(kinds[0] == SurfaceKind::Gravel);
  CHECK(kinds[1] == SurfaceKind::Sand);
  CHECK(kinds[2] == SurfaceKind::Snow);
  CHECK(kinds[3] == SurfaceKind::Unknown);
}

TEST_CASE("contacts: the ground is its heaviest kind - and a tie is the earlier layer's") {
  const SurfaceKind kinds[] = {SurfaceKind::Grass, SurfaceKind::Stone, SurfaceKind::Grass,
                               SurfaceKind::Sand};
  GroundSurfaces surfaces;

  // Two grasses of 0.3 are more ground than one stone of 0.4.
  MaskGround ground({0u, 1u, 2u, 3u});
  ground.fill({77u, 102u, 76u, 0u});
  REQUIRE(surfaces.init(ground.masks(), kinds, SurfaceKind::Soil));
  GroundSurface at = surfaces.at(WorldPos{1.5, 9.0, 1.5});
  CHECK(at.kind == SurfaceKind::Grass);
  CHECK(at.layer == 0u);
  CHECK(static_cast<f64>(at.weight) == doctest::Approx(153.0 / 255.0).epsilon(1e-4));

  // Stone and sand at one weight: stone is the earlier layer, in whichever order the tile names
  // them.
  ground.fill({0u, 128u, 0u, 128u});
  REQUIRE(surfaces.init(ground.masks(), kinds, SurfaceKind::Soil));
  CHECK(surfaces.at(WorldPos{1.0, 0.0, 1.0}).kind == SurfaceKind::Stone);
  MaskGround turned({3u, 2u, 1u, 0u});
  turned.fill({128u, 0u, 128u, 0u});
  REQUIRE(surfaces.init(turned.masks(), kinds, SurfaceKind::Soil));
  CHECK(surfaces.at(WorldPos{1.0, 0.0, 1.0}).kind == SurfaceKind::Stone);

  // No layer has any weight there, no tile is there, no level is there: the base.
  ground.fill({0u, 0u, 0u, 0u});
  REQUIRE(surfaces.init(ground.masks(), kinds, SurfaceKind::Soil));
  CHECK(surfaces.at(WorldPos{1.0, 0.0, 1.0}).kind == SurfaceKind::Soil);
  CHECK(surfaces.at(WorldPos{1.0, 0.0, 1.0}).layer == 0xFFu);
  CHECK(surfaces.at(WorldPos{-100.0, 0.0, 1.0}).kind == SurfaceKind::Soil);
  REQUIRE(surfaces.init(scene_gen::GroundMasks{}, kinds, SurfaceKind::Snow));
  CHECK(surfaces.at(WorldPos{1.0, 0.0, 1.0}).kind == SurfaceKind::Snow);
}

TEST_CASE("contacts: a place outside the level is the base's - whatever range its file states") {
  const SurfaceKind kinds[] = {SurfaceKind::Grass, SurfaceKind::Stone};
  // Stone at every other point. Over even weights a wrapped place's far weights cancel, and it
  // would read as nothing.
  MaskGround ground({0u, 1u, 0xFFu, 0xFFu});
  const u32 side = scene_gen::mask_mip_side(MaskGround::k_cells, 0);
  for (u32 z = 0; z < side; ++z) {
    for (u32 x = 0; x < side; ++x)
      ground.words[1u + z * side + x] =
          (x + z) % 2u == 1u ? MaskGround::pack({0u, 255u, 0u, 0u}) : 0u;
  }
  GroundSurfaces surfaces;
  REQUIRE(surfaces.init(ground.masks(), kinds, SurfaceKind::Soil));
  CHECK(surfaces.at(WorldPos{2.0, 0.0, 1.0}).kind == SurfaceKind::Stone);

  // 2^32 tiles away, whose index in 32 bits is this tile's.
  constexpr f64 k_turn = 4294967296.0 * MaskGround::k_cells;
  CHECK(surfaces.at(WorldPos{k_turn + 1.0, 0.0, 1.0}).kind == SurfaceKind::Soil);
  CHECK(surfaces.at(WorldPos{2.0 - k_turn, 0.0, 1.0}).kind == SurfaceKind::Soil);
  CHECK(surfaces.at(WorldPos{1.0, 0.0, k_turn + 1.0}).kind == SurfaceKind::Soil);
  CHECK(surfaces.at(WorldPos{1.0, 0.0, 2.0 - k_turn}).kind == SurfaceKind::Soil);
  // No place at all. These state the answer and do not hold the guard: without it the cast is
  // undefined, x64 still answers the base, and only a sanitizer build reports it.
  CHECK(surfaces.at(WorldPos{std::numeric_limits<f64>::quiet_NaN(), 0.0, 1.0}).kind ==
        SurfaceKind::Soil);
  CHECK(surfaces.at(WorldPos{1.0, 0.0, std::numeric_limits<f64>::infinity()}).kind ==
        SurfaceKind::Soil);

  // A level over every tile an i32 names: its last tile is read, and the one past either end is not
  // the tile at the other.
  ground.info.tile_min_x = std::numeric_limits<i32>::min();
  ground.info.tile_max_x = std::numeric_limits<i32>::max();
  REQUIRE(surfaces.init(ground.masks(), kinds, SurfaceKind::Soil));
  constexpr f64 k_end = 2147483648.0 * MaskGround::k_cells;
  CHECK(surfaces.at(WorldPos{k_end - 6.0, 0.0, 1.0}).kind == SurfaceKind::Stone);
  CHECK(surfaces.at(WorldPos{k_end + 1.0, 0.0, 1.0}).kind == SurfaceKind::Soil);
  CHECK(surfaces.at(WorldPos{-k_end - 6.0, 0.0, 1.0}).kind == SurfaceKind::Soil);

  // A tile wider than an i64 of millimetres, so a place inside its range is past the integer. The
  // tile before it is in the level too, because that is where x64's answer to the cast falls.
  ground.info.tile_min_x = -1;
  ground.info.tile_min_z = -1;
  ground.info.tile_max_x = 0;
  ground.info.spacing_mm = 2'000'000'000'000'000'000;
  REQUIRE(surfaces.init(ground.masks(), kinds, SurfaceKind::Soil));
  CHECK(surfaces.at(WorldPos{1.0e16, 0.0, 1.0}).kind == SurfaceKind::Soil);
  CHECK(surfaces.at(WorldPos{1.0, 0.0, 1.0e16}).kind == SurfaceKind::Soil);
}

TEST_CASE("contacts: steps inside one tile read it from the provider once") {
  const SurfaceKind kinds[] = {SurfaceKind::Sand};
  MaskGround ground({0u, 0xFFu, 0xFFu, 0xFFu});
  ground.fill({255u, 0u, 0u, 0u});
  GroundSurfaces surfaces;
  REQUIRE(surfaces.init(ground.masks(), kinds, SurfaceKind::Unknown));
  for (u32 i = 0; i < 20u; ++i)
    CHECK(surfaces.at(WorldPos{0.1 * i, 0.0, 0.5}).kind == SurfaceKind::Sand);
  CHECK(ground.reads == 1u);
}
