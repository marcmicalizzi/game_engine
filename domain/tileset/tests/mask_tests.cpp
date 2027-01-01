// The mask level (masks.h; docs/subsystems/tileset.md, "The mask level"): the build composites the
// inputs deterministically, a seam holds the same weights in both tiles, a tile naming more layers
// than its budget is refused, and the level reads back as the field it was built from.
#include "snow_cover_reference.h"  // domain/gfx/tests, for the rule alone (W410)

#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <domain/scene_gen/ground_masks.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/tileset/masks.h>
#include <domain/tileset/tileset.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

using namespace engine;
using namespace engine::tileset;

namespace {

// A mountain 80 m high in a 256 m square at 1 m: a paraboloid, so its slope rises with the radius
// through the soil (under 29 degrees), scree (29 to 35) and bedrock (past 39) bands to 58 degrees
// at its foot 100 m out, with flat ground round it.
Heightfield mountain() {
  Heightfield f;
  f.width = f.height = 257;
  f.spacing_mm = 1000;
  f.origin_x_mm = f.origin_z_mm = -128000;
  f.data.resize(257u * 257u);
  for (u32 z = 0; z < 257; ++z)
    for (u32 x = 0; x < 257; ++x) {
      const f64 dx = static_cast<f64>(x) - 128.0, dz = static_cast<f64>(z) - 128.0;
      const f64 q = (dx * dx + dz * dz) / 10000.0;
      f.data[z * 257 + x] = static_cast<f32>(q < 1.0 ? 80.0 * (1.0 - q) : 0.0);
    }
  return f;
}

scene::TerrainMaskRegion circle(const char* name, f64 x, f64 z, f32 r) {
  scene::TerrainMaskRegion region;
  region.name = name;
  region.center = WorldPos{x, 0, z};
  region.radius_m = r;
  return region;
}

struct Fixture {
  test::TempDir tmp{"engine_tileset_masks"};
  TileSet set;
  MaskInputs in;
  std::string error;

  Fixture() {
    REQUIRE_MESSAGE(write_heightfield(tmp.file("mountain.json"), mountain(), error), error);
    BuildOptions o;
    o.cells = 32;
    o.ring_spacing_mm = 2000;
    o.far_ratio = 2;
    o.far_levels = 1;
    BuildResult built;
    REQUIRE_MESSAGE(
        ensure_tileset(tmp.file("mountain.json"), o, tmp.file("set"), "", false, built, error),
        error);
    REQUIRE_MESSAGE(set.open(built.manifest, error), error);
    // A painted weight map: litter in the map's far corner, a ramp over 32 texels of 64.
    Vector<u8> pixels(64u * 64u * 4u, 255);
    for (u32 z = 0; z < 64; ++z)
      for (u32 x = 0; x < 64; ++x) {
        const u32 p = (z * 64 + x) * 4;
        const u8 v = x < 8 && z < 8 ? static_cast<u8>(255 - 30 * std::max(x, z)) : 0;
        pixels[p] = pixels[p + 1] = pixels[p + 2] = v;
      }
    REQUIRE(image::write_png(tmp.file("litter.png"), 64, 64, 4, {pixels.data(), pixels.size()}) ==
            io::Status::Ok);
    for (const char* name :
         {"soil", "scree", "rock", "snow", "sand", "gravel", "trail", "litter", "mud"})
      in.palette.push_back(name);
    in.budget = 4;
    in.map_x0_mm = in.map_z0_mm = -128000;
    in.map_size_mm = 256000;
    in.masks.spacing_mm = 1000;
    in.masks.tile_cells = 16;
    scene::TerrainMaskPriors p;
    p.soil = "soil";
    p.scree = "scree";
    p.bedrock = "rock";
    p.snow = "snow";
    p.snowline_m = 60;
    p.snow_blend_m = 8;
    p.snow_aspect_m = 6;
    in.masks.priors = p;
    scene::TerrainMaskPaint paint;
    paint.material = "litter";
    paint.image = tmp.file("litter.png");
    in.masks.paint.push_back(paint);
    // Two ponds at the same height with different beds, a trail across the flat.
    scene::TerrainMaskRegion sandy = circle("sandy pond", 110, 110, 8);
    sandy.bed = "sand";
    sandy.margin = "gravel";
    sandy.margin_m = 3;
    sandy.wet_m = 6;
    in.masks.regions.push_back(sandy);
    scene::TerrainMaskRegion boggy = circle("boggy pond", -110, 110, 8);
    boggy.bed = "mud";
    boggy.margin = "mud";
    boggy.wet_m = 10;
    boggy.feather_m = 4;
    in.masks.regions.push_back(boggy);
    scene::TerrainMaskRegion trail;
    trail.name = "trail";
    for (const WorldPos q : {WorldPos{115, 0, -120}, WorldPos{120, 0, -120}, WorldPos{120, 0, -20},
                             WorldPos{115, 0, -20}})
      trail.polygon.push_back(q);
    trail.material = "trail";
    trail.feather_m = 1;
    in.masks.regions.push_back(trail);
  }
};

// The palette weight a tile holds at one of its points of mip `m`, by layer.
u32 weight_at(const MaskLevel& level, std::span<const u32> words, u32 m, u32 a, u32 b, u32 layer) {
  const u32 c = level.info().cells;
  const u32 side = scene_gen::mask_mip_side(c, m);
  const u32 word = words[1 + scene_gen::mask_mip_offset(c, m) + b * side + a];
  for (u32 ch = 0; ch < 4; ++ch)
    if (((words[0] >> (8 * ch)) & 0xFFu) == layer) return (word >> (8 * ch)) & 0xFFu;
  return 0;
}
u32 wet_at(const MaskLevel& level, std::span<const u32> words, u32 m, u32 a, u32 b) {
  const u32 c = level.info().cells;
  const u32 side = scene_gen::mask_mip_side(c, m);
  const u32 p = scene_gen::mask_mip_offset(c, m) + b * side + a;
  return (words[1 + scene_gen::mask_points(c) + p / 4] >> (8 * (p % 4))) & 0xFFu;
}

}  // namespace

TEST_CASE("tileset masks: a seam holds the same palette weights in both tiles at every mip") {
  Fixture fx;
  MaskBuildResult built;
  REQUIRE_MESSAGE(
      ensure_mask_level(fx.set, fx.in, fx.tmp.file("masks"), "", false, built, fx.error), fx.error);
  MaskLevel level;
  REQUIRE_MESSAGE(level.open(built.manifest, fx.error), fx.error);
  const scene_gen::GroundMaskInfo& info = level.info();
  const u32 c = info.cells;
  const u32 n = scene_gen::mask_tile_words(c);
  Vector<u32> a(n), b(n);
  u32 seams = 0, points = 0, nonzero = 0;
  for (i32 tz = info.tile_min_z; tz <= info.tile_max_z; ++tz)
    for (i32 tx = info.tile_min_x; tx <= info.tile_max_x; ++tx) {
      if (!level.tile(tx, tz, {a.data(), n})) continue;
      for (u32 dir = 0; dir < 2; ++dir) {
        const i32 nx = tx + (dir == 0 ? 1 : 0), nz = tz + (dir == 1 ? 1 : 0);
        if (!level.tile(nx, nz, {b.data(), n})) continue;
        ++seams;
        for (u32 m = 0; m < scene_gen::mask_mips(c); ++m) {
          const u32 side = scene_gen::mask_mip_side(c, m);
          for (u32 k = 0; k < side; ++k) {
            // This tile's last row or column is the next one's first.
            const u32 ax = dir == 0 ? side - 1 : k, az = dir == 0 ? k : side - 1;
            const u32 bx = dir == 0 ? 0 : k, bz = dir == 0 ? k : 0;
            for (u32 layer = 0; layer < info.palette; ++layer) {
              const u32 wa = weight_at(level, {a.data(), n}, m, ax, az, layer);
              CHECK(wa == weight_at(level, {b.data(), n}, m, bx, bz, layer));
              nonzero += wa != 0 ? 1u : 0u;
            }
            CHECK(wet_at(level, {a.data(), n}, m, ax, az) ==
                  wet_at(level, {b.data(), n}, m, bx, bz));
            ++points;
          }
        }
      }
    }
  MESSAGE("seams " << seams << ", edge points " << points << ", nonzero weights " << nonzero);
  CHECK(seams > 400);
  CHECK(nonzero > 1000);
  // The CPU reading is continuous across a seam: just before it, from the tile before, and on it,
  // from the tile after, agree to a texel's rounding of the bilinear weights.
  Vector<f32> before, on;
  f32 wb = 0, wo = 0;
  const i64 seam_x = static_cast<i64>(c) * info.spacing_mm;  // tile 1's first point
  for (const i64 z : {i64{-37400}, i64{-3300}, i64{40250}, i64{99900}}) {
    REQUIRE(level.sample(seam_x - 1, 0.999999, z, 0.25, 0.0f, before, wb));
    REQUIRE(level.sample(seam_x, 0.0, z, 0.25, 0.0f, on, wo));
    for (u32 l = 0; l < info.palette; ++l)
      CHECK(std::abs(before[l] - on[l]) < 1e-4f);
    CHECK(std::abs(wb - wo) < 1e-4f);
  }
}

TEST_CASE("tileset masks: the priors lay soil, scree, bedrock and snow where the ranges put them") {
  Fixture fx;
  Vector<f64> w;
  f64 wet = 0;
  const auto at = [&](f64 x, f64 z) {
    REQUIRE_MESSAGE(mask_point(fx.set, fx.in, static_cast<i64>(x * 1000),
                               static_cast<i64>(z * 1000), w, wet, fx.error),
                    fx.error);
  };
  at(0, -20);  // 20 m out: 18 degrees, below the snowline (80 - 3.2 = 76.8 m): snow
  CHECK(w[3] > 0.99);
  at(0, 70);  // 70 m out: 48 degrees, 40.8 m high: bedrock
  CHECK(w[2] > 0.99);
  at(-40, 0);  // 40 m out: 32.6 degrees, 67 m: the scree band at its blend, under snow? no: 67 > 64
  CHECK(w[3] > 0.99);
  at(0, 52);  // 52 m: 39.8 degrees, 58.4 m high: rock begins, scree mostly
  CHECK(w[1] > 0.5);
  at(70, -70);  // 99 m out, the foot, steep: rock
  CHECK(w[2] > 0.99);
  at(120, 0);  // the flat: soil
  CHECK(w[0] > 0.99);
  at(110, 110);  // the sandy pond's middle: its bed, wet
  CHECK(w[4] > 0.99);
  CHECK(wet == 1.0);
  at(-110, 110);  // the boggy pond: mud, at the same height as the sand
  CHECK(w[8] > 0.99);
  at(110, 119.5);  // 1.5 m outside the sandy pond: its gravel margin, still wet
  CHECK(w[5] > 0.3);
  CHECK(wet > 0.5);
  at(117.5, -60);  // the trail
  CHECK(w[6] > 0.99);
  at(-127, -127);  // the painted litter
  CHECK(w[7] > 0.9);
}

TEST_CASE("tileset masks: explicit excavated soil overrides the steep bedrock prior") {
  Fixture fx;
  Vector<f64> w;
  f64 wet = 0;
  auto region = circle("excavated soil", 70, -70, 8);
  region.base = "soil";
  fx.in.masks.regions.push_back(region);
  REQUIRE(mask_point(fx.set, fx.in, 70000, -70000, w, wet, fx.error));
  CHECK(w[2] > 0.99);  // Replacing the prior's soil is not an override of bedrock.
  fx.in.masks.regions.back().base.clear();
  fx.in.masks.regions.back().material = "soil";
  REQUIRE(mask_point(fx.set, fx.in, 70000, -70000, w, wet, fx.error));
  CHECK(w[0] > 0.99);
  CHECK(w[2] == 0);
  MaskBuildResult built;
  REQUIRE_MESSAGE(build_mask_level(fx.set, fx.in, fx.tmp.file("soil-override"), built, fx.error),
                  fx.error);
}

TEST_CASE("tileset masks: a region's base with no priors lays the ground inside it (T109)") {
  // W97b's and G166's valleys: a meadow `base` over the whole map and no `priors` laid nothing,
  // and the ground palette's sand showed everywhere.
  Fixture fx;
  fx.in.masks.priors.reset();
  fx.in.masks.paint.clear();
  fx.in.masks.regions.clear();
  auto meadow = circle("meadow", 120, 0, 6);
  meadow.base = "gravel";
  meadow.feather_m = 0;
  fx.in.masks.regions.push_back(meadow);
  auto soft = circle("soft", -120, 0, 6);
  soft.base = "litter";
  soft.feather_m = 4;  // 2 m in from the outline, half its share
  fx.in.masks.regions.push_back(soft);
  Vector<f64> w;
  f64 wet = 0;
  const auto total = [&] {
    f64 sum = 0;
    for (const f64 v : w)
      sum += v;
    return sum;
  };
  REQUIRE_MESSAGE(mask_point(fx.set, fx.in, 120000, 0, w, wet, fx.error), fx.error);
  CHECK(w[5] == 1.0);  // the base, outright: there is no scree, bedrock or snow to keep
  CHECK(total() == 1.0);
  REQUIRE(mask_point(fx.set, fx.in, -120000, -4000, w, wet, fx.error));
  CHECK(w[7] == doctest::Approx(0.5));
  CHECK(total() == doctest::Approx(0.5));  // the rest is the ground palette, as it was
  REQUIRE(mask_point(fx.set, fx.in, 0, 120000, w, wet, fx.error));
  CHECK(total() == 0.0);  // outside every region nothing is laid
  // A material over a base lays over it, as it does over the priors' soil.
  auto over = circle("over", 120, 0, 2);
  over.material = "trail";
  over.feather_m = 0;
  fx.in.masks.regions.push_back(over);
  REQUIRE(mask_point(fx.set, fx.in, 120000, 0, w, wet, fx.error));
  CHECK(w[6] == 1.0);
  CHECK(w[5] == 0.0);
  // And the build stores it: the base region's tile names gravel at a full code.
  MaskBuildResult built;
  REQUIRE_MESSAGE(build_mask_level(fx.set, fx.in, fx.tmp.file("base"), built, fx.error), fx.error);
  MaskLevel level;
  REQUIRE_MESSAGE(level.open(built.manifest, fx.error), fx.error);
  Vector<f32> sampled;
  f32 sampled_wet = 0;
  REQUIRE(level.sample(124000, 0.0, 0, 0.0, 0.0f, sampled, sampled_wet));
  CHECK(sampled[5] == doctest::Approx(1.0f));
}

TEST_CASE("tileset masks: a priors block naming no role is refused by name (T109)") {
  // A role has no default layer: a block with every role empty lays nothing, which a scene that
  // wrote `"priors": {}` expecting defaults would not see until a picture.
  Fixture fx;
  scene::TerrainMaskPriors none;
  fx.in.masks.priors = none;
  CHECK_FALSE(validate_mask_inputs(fx.in, fx.error));
  CHECK(fx.error.find("priors names no role") != std::string::npos);
  MaskBuildResult built;
  CHECK_FALSE(build_mask_level(fx.set, fx.in, fx.tmp.file("none"), built, fx.error));
  // One role is enough; a role naming a layer the palette lacks is refused with its name.
  fx.in.masks.priors->bedrock = "rock";
  CHECK(validate_mask_inputs(fx.in, fx.error));
  fx.in.masks.priors->soil = "loam";
  CHECK_FALSE(validate_mask_inputs(fx.in, fx.error));
  CHECK(fx.error.find("priors names \"loam\"") != std::string::npos);
}

// W410 (renderer.md, "Snow on things"): the meshes' snow is shaded by `snow_ref::rule`, so what holds
// the two to one snow is that the level's own weights are that rule at the ground's normal. Turns red
// with either's snowline, aspect or slope band changed alone.
TEST_CASE("tileset masks: the ground's snow is the rule the meshes' snow is shaded by (W410)") {
  Fixture fx;
  fx.in.masks.paint.clear();
  fx.in.masks.regions.clear();
  Vector<f64> w;
  f64 wet = 0;
  // The snowline's band about 60 m, then no snowline, so that the slope's band stands alone.
  for (const f64 line : {60.0, -100.0}) {
    CAPTURE(line);
    fx.in.masks.priors->snowline_m = static_cast<f32>(line);
    snow_ref::Rule rule;
    rule.snowline = line;
    rule.blend = 8;
    rule.aspect = 6;
    u32 part = 0;
    f64 worst = 0;
    for (i64 z = -90; z <= 90; z += 3)
      for (i64 x = -90; x <= 90; x += 3) {
        const f64 fx_m = static_cast<f64>(x), fz_m = static_cast<f64>(z);
        const f64 q = (fx_m * fx_m + fz_m * fz_m) / 10000.0;
        if (q > 0.95 && q < 1.05) continue;  // the foot's crease has no one normal
        const bool hill = q < 1.0;
        // The hill is 80 (1 - r^2 / 100^2) m high, so it falls 0.016 r a metre, away from the top.
        const f64 fall = hill ? 0.016 : 0.0;
        const f64 length = std::sqrt(fall * fall * (fx_m * fx_m + fz_m * fz_m) + 1.0);
        const snow_ref::Vec n{fall * fx_m / length, 1.0 / length, fall * fz_m / length};
        const f64 expected = snow_ref::rule(rule, hill ? 80.0 * (1.0 - q) : 0.0, n);
        REQUIRE_MESSAGE(mask_point(fx.set, fx.in, x * 1000, z * 1000, w, wet, fx.error), fx.error);
        REQUIRE(w.size() > 3);
        const f64 off = std::abs(w[3] - expected);
        worst = off > worst ? off : worst;
        part += expected > 0.05 && expected < 0.95 ? 1u : 0u;
      }
    MESSAGE("snowline " << line << ": " << part << " points in a band, furthest apart " << worst);
    CHECK(part > 100u);
    // Heights are whole millimetres. On the snowline's 8 m band 0.5 mm is 1.5 / 8 * 0.0005 = 0.0001 of
    // the share; on the slope's, whose edges are 1.280 and 1.600, a millimetre over the 2 m of a
    // central difference is 1.5 / 0.32 * 0.0005 = 0.0024.
    CHECK(worst < 0.005);
  }
}

// Turns red with the switch left in the key's text, which would rebuild every level on a flip, or
// with the empty role let through, which would leave the meshes with no layer to draw.
TEST_CASE("tileset masks: snow on the meshes moves no level's key and needs the snow role (W410)") {
  Fixture fx;
  u64 off = 0;
  u64 on = 0;
  REQUIRE_MESSAGE(mask_key(fx.set.manifest(), fx.in, off, fx.error), fx.error);
  fx.in.masks.priors->snow_on_things = true;
  REQUIRE_MESSAGE(mask_key(fx.set.manifest(), fx.in, on, fx.error), fx.error);
  CHECK(on == off);
  fx.in.masks.priors->snow.clear();
  MaskBuildResult built;
  CHECK_FALSE(build_mask_level(fx.set, fx.in, fx.tmp.file("no-snow"), built, fx.error));
  CHECK_MESSAGE(fx.error.find("priors: snow_on_things") != std::string::npos, fx.error);
}

TEST_CASE("tileset masks: a tile naming more layers than its budget is refused with a sentence") {
  Fixture fx;
  // A region of trail straddling the pond's margin and bed: soil, gravel, sand and trail meet, and
  // the litter region beside them makes five.
  scene::TerrainMaskRegion crowd = circle("crowd", 100, 110, 3);
  crowd.material = "trail";
  fx.in.masks.regions.push_back(crowd);
  scene::TerrainMaskRegion more = circle("more", 102, 106, 2);
  more.material = "litter";
  fx.in.masks.regions.push_back(more);
  MaskBuildResult built;
  CHECK_FALSE(build_mask_level(fx.set, fx.in, fx.tmp.file("over"), built, fx.error));
  MESSAGE(fx.error);
  CHECK(fx.error.find("tile (") != std::string::npos);
  CHECK(fx.error.find("layer_budget is 4") != std::string::npos);
  CHECK(fx.error.find("trail") != std::string::npos);
  CHECK(fx.error.find("at most 4 layers per tile") != std::string::npos);
  CHECK(fx.error.find("raise") == std::string::npos);
  // W113: the weakest's stored weight and its points beside its mean, so a mean that prints 0.00
  // is not read as a layer of no weight.
  CHECK(fx.error.find("/255 at ") != std::string::npos);
  CHECK(fx.error.find(" of 289 points") != std::string::npos);  // 16 cells: 17 by 17
  fx.in.budget = 2;
  CHECK_FALSE(build_mask_level(fx.set, fx.in, fx.tmp.file("over-two"), built, fx.error));
  CHECK(fx.error.find("raise materials.layer_budget up to 4") != std::string::npos);
  // And the inputs a build cannot take.
  Fixture bad;
  bad.in.masks.regions[2].base = "litter";
  CHECK_FALSE(validate_mask_inputs(bad.in, bad.error));
  CHECK(bad.error.find("both material and base") != std::string::npos);
  bad.in.masks.regions[2].base.clear();
  bad.in.masks.regions[2].material = "basalt";
  CHECK_FALSE(validate_mask_inputs(bad.in, bad.error));
  CHECK(bad.error.find("\"basalt\"") != std::string::npos);
  bad.in.masks.regions[2].material = "trail";
  bad.in.budget = 8;
  CHECK_FALSE(validate_mask_inputs(bad.in, bad.error));
  CHECK(bad.error.find("per-tile budget") != std::string::npos);
}

TEST_CASE(
    "tileset masks: the level reads back as its field, is a hit the second time, and is "
    "keyed by its images' bytes") {
  Fixture fx;
  MaskBuildResult first;
  REQUIRE_MESSAGE(ensure_mask_level(fx.set, fx.in, "", fx.tmp.file("ddc"), false, first, fx.error),
                  fx.error);
  CHECK_FALSE(first.hit);
  CHECK(first.manifest.find("tilemasks") != std::string::npos);
  MaskBuildResult second;
  REQUIRE(ensure_mask_level(fx.set, fx.in, "", fx.tmp.file("ddc"), false, second, fx.error));
  CHECK(second.hit);
  CHECK(second.key == first.key);
  CHECK(second.hash == first.hash);
  MaskLevel level;
  REQUIRE(level.open(first.manifest, fx.error));
  Vector<f64> field;
  f64 wet = 0;
  Vector<f32> read;
  f32 read_wet = 0;
  u32 checked = 0;
  for (i64 z = -120; z <= 120; z += 7)
    for (i64 x = -120; x <= 120; x += 11) {
      REQUIRE(mask_point(fx.set, fx.in, x * 1000, z * 1000, field, wet, fx.error));
      REQUIRE(level.sample(x * 1000, 0.0, z * 1000, 0.0, 0.0f, read, read_wet));
      for (u32 l = 0; l < field.size(); ++l)
        CHECK(std::abs(read[l] - static_cast<f32>(field[l])) <= 0.5f / 255.0f + 1e-6f);
      CHECK(std::abs(read_wet - static_cast<f32>(wet)) <= 0.5f / 255.0f + 1e-6f);
      ++checked;
    }
  CHECK(checked > 700);
  // A changed image is another level; the same inputs elsewhere the same key.
  Vector<u8> pixel(4u, static_cast<u8>(200));
  REQUIRE(image::write_png(fx.in.masks.paint[0].image, 1, 1, 4, {pixel.data(), 4}) ==
          io::Status::Ok);
  u64 key = 0;
  REQUIRE(mask_key(fx.set.manifest(), fx.in, key, fx.error));
  CHECK(key != first.key);
}

// **The level is one archive** (tileset.md, "The archive"): every present tile's record, in the
// order the manifest lists them, hashes to the manifest's level hash, so each is byte for byte what
// the build wrote; the reader finds each through the table, refuses a tile the level lacks, and
// reads the whole level, asked in the renderer's order, in a few windows rather than a read a tile.
TEST_CASE("tileset masks: the level's archive holds every tile and reads it in windows") {
  Fixture fx;
  MaskBuildResult built;
  REQUIRE_MESSAGE(
      ensure_mask_level(fx.set, fx.in, fx.tmp.file("masks"), "", false, built, fx.error), fx.error);
  MaskLevel level;
  REQUIRE_MESSAGE(level.open(built.manifest, fx.error), fx.error);
  const MaskLevelManifest& m = level.manifest();
  CHECK(m.archive == mask_archive(m.spacing_mm));
  std::string file;
  REQUIRE(io::read_file(io::join_path(fx.tmp.file("masks"), m.archive), file) == io::Status::Ok);
  CHECK(file.size() == m.archive_bytes);
  // The layout: a 64-byte header (count at 12, the table's offset at 24), the records, the table.
  u32 count = 0;
  u64 toc = 0;
  std::memcpy(&count, file.data() + 12, 4);
  std::memcpy(&toc, file.data() + 24, 8);
  REQUIRE(count == built.tiles);
  REQUIRE(level.tile_count() == count);
  // The level keeps its list of tiles once, as the mapped table: no private bytes for either, and
  // the manifest's own list released (tileset.md, "The table read from the view").
  CHECK(m.present.empty());
  CHECK(level.private_bytes() == 0);
  const auto tile_x = [&](u32 i) {
    i32 tx = 0, tz = 0;
    REQUIRE(level.tile_at(i, tx, tz));
    return std::pair<i32, i32>{tx, tz};
  };
  const u32 words = scene_gen::mask_tile_words(m.cells);
  const u64 record = 32 + u64{words} * 4;
  CHECK(toc == 64 + u64{count} * record);
  u64 h = hash_combine(k_hash_seed, std::stoull(m.key, nullptr, 16));
  for (u32 i = 0; i < count; ++i) {
    i32 tx = 0, tz = 0;
    u64 offset = 0;
    std::memcpy(&tx, file.data() + toc + u64{i} * 24, 4);
    std::memcpy(&tz, file.data() + toc + u64{i} * 24 + 4, 4);
    std::memcpy(&offset, file.data() + toc + u64{i} * 24 + 8, 8);
    CHECK(tx == tile_x(i).first);
    CHECK(tz == tile_x(i).second);
    h = hash_combine(h, hash_bytes(file.data() + offset, record));
  }
  char hex[17];
  std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h));
  CHECK(std::string(hex) == m.hash);
  // Every present tile through the reader, in the renderer's order (z, then x), twice.
  Vector<u32> got(words);
  u32 read = 0;
  for (u32 pass = 0; pass < 2; ++pass)
    for (u32 i = 0; i < count; ++i) {
      REQUIRE(level.tile(tile_x(i).first, tile_x(i).second, {got.data(), words}));
      const u64 offset = 64 + u64{i} * record + 32;
      CHECK(std::memcmp(got.data(), file.data() + offset, words * 4) == 0);
      ++read;
    }
  CHECK_FALSE(level.tile(m.tile_max[0] + 1, m.tile_max[1] + 1, {got.data(), words}));
  const MaskLevel::ReadStats stats = level.read_stats();
  MESSAGE(read << " tiles read in " << stats.windows << " windows, " << stats.bytes << " bytes");
  // Mapped (T182), the level fills no window; read through the window, 289 tiles of 7.5 KB are
  // 2.2 MB: two windows a pass.
  CHECK(stats.mapped);
  CHECK(stats.windows <= 6);
}

// **Eight threads read the same bytes as one** (T182; tileset.md, "Read without a lock"): every
// tile of the level read on one thread, then on eight at once, each in an order of its own over
// the whole level (so they are far apart and none follows another), through the mapped view and
// again through the window an unbuffered open reads with, and every copy equal to the one thread's.
TEST_CASE("tileset masks: eight threads read the same bytes as one") {
  Fixture fx;
  MaskBuildResult built;
  REQUIRE_MESSAGE(
      ensure_mask_level(fx.set, fx.in, fx.tmp.file("masks"), "", false, built, fx.error), fx.error);
  for (const bool unbuffered : {false, true}) {
    CAPTURE(unbuffered);
    MaskLevel level;
    if (!level.open(built.manifest, fx.error, unbuffered)) {
      // A file system that cannot read unbuffered refuses it at open; the mapped case is the one
      // that must run.
      REQUIRE(unbuffered);
      MESSAGE("unbuffered open refused here: " << fx.error);
      continue;
    }
    CHECK(level.read_stats().mapped == !unbuffered);
    const MaskLevelManifest& m = level.manifest();
    const u32 count = level.tile_count();
    REQUIRE(count > 64);
    // The window path copies the table; the mapped one reads it where it lies.
    CHECK((level.private_bytes() == 0) == !unbuffered);
    Vector<i32> xz(count * 2);
    for (u32 i = 0; i < count; ++i)
      REQUIRE(level.tile_at(i, xz[2 * i], xz[2 * i + 1]));
    const u32 words = scene_gen::mask_tile_words(m.cells);
    Vector<u32> one(count * words);
    for (u32 i = 0; i < count; ++i)
      REQUIRE(level.tile(xz[2 * i], xz[2 * i + 1], {one.data() + u64{i} * words, words}));
    constexpr u32 k_threads = 8;
    Vector<u32> copies[k_threads];
    u32 failed[k_threads] = {};
    {
      std::vector<std::thread> threads;
      for (u32 t = 0; t < k_threads; ++t) {
        copies[t].resize(count * words);
        threads.emplace_back([&, t] {
          // Thread t starts an eighth of the level further on and steps by a stride prime to the
          // count, so it visits every tile once in an order no other thread shares.
          u32 stride = 97 + 2 * t;
          while (std::gcd(stride, count) != 1)
            stride += 2;
          u32 i = t * (count / k_threads);
          for (u32 k = 0; k < count; ++k, i = (i + stride) % count)
            if (!level.tile(xz[2 * i], xz[2 * i + 1], {copies[t].data() + u64{i} * words, words}))
              ++failed[t];
        });
      }
      for (std::thread& th : threads)
        th.join();
    }
    for (u32 t = 0; t < k_threads; ++t) {
      CAPTURE(t);
      CHECK(failed[t] == 0);
      CHECK(std::memcmp(copies[t].data(), one.data(), one.size() * sizeof(u32)) == 0);
    }
  }
}

// **A table that names a range outside the file is refused by name** (tileset.md, "The table read
// from the view"): the table is bytes from a file, read in place from the view, so every range it
// names is checked against the file's size before anything reads through it. The level's archive
// is rewritten with one entry's record past the table, another's offset where adding the record
// would wrap, and the table itself said to start past the file's end, an entry early, and inside
// the header; each open — mapped, and through the window — fails with a sentence naming it.
TEST_CASE("tileset masks: a table naming bytes outside the file is refused at open") {
  Fixture fx;
  MaskBuildResult built;
  REQUIRE_MESSAGE(
      ensure_mask_level(fx.set, fx.in, fx.tmp.file("masks"), "", false, built, fx.error), fx.error);
  std::string archive_name;
  {
    MaskLevel level;
    REQUIRE_MESSAGE(level.open(built.manifest, fx.error), fx.error);
    archive_name = level.manifest().archive;
  }
  const std::string path = io::join_path(fx.tmp.file("masks"), archive_name);
  std::string good;
  REQUIRE(io::read_file(path, good) == io::Status::Ok);
  u32 count = 0;
  u64 toc = 0;
  std::memcpy(&count, good.data() + 12, 4);
  std::memcpy(&toc, good.data() + 24, 8);
  REQUIRE(count > 2);
  const struct {
    const char* what;
    u64 at;     // the byte the case writes `value` to
    u64 value;  // little-endian, 8 bytes
    const char* says;
  } cases[] = {
      // Entry 1's offset (8 bytes into its 24) at the table's own start: inside the file, past
      // the records.
      {"an entry past the records", toc + 24 + 8, toc, "names bytes"},
      // Entry 2's offset near 2^64, where offset + record wraps to a small number.
      {"an entry whose end wraps", toc + 48 + 8, ~u64{0} - 16, "names bytes"},
      // The header's table offset past the end of the file.
      {"a table past the end", 24, good.size() + 4096, "does not end where"},
      // The header's table offset an entry early: the table would run past the file's end.
      {"a table that runs past the end", 24, toc - 24, "does not end where"},
      // The header's table offset inside the header itself.
      {"a table inside the header", 24, 8, "does not end where"},
  };
  for (const auto& c : cases) {
    CAPTURE(c.what);
    std::string bad = good;
    std::memcpy(bad.data() + c.at, &c.value, 8);
    REQUIRE(io::write_file_atomic(path, bad) == io::Status::Ok);
    for (const bool unbuffered : {false, true}) {
      CAPTURE(unbuffered);
      MaskLevel level;
      std::string error;
      CHECK_FALSE(level.open(built.manifest, error, unbuffered));
      CHECK_FALSE(level.is_open());
      MESSAGE(error);
      // An unbuffered open a file system refuses says so instead; the mapped open must name it.
      if (!unbuffered || error.find("could not be opened") == std::string::npos)
        CHECK(error.find(c.says) != std::string::npos);
    }
  }
  REQUIRE(io::write_file_atomic(path, good) == io::Status::Ok);
  MaskLevel level;
  CHECK_MESSAGE(level.open(built.manifest, fx.error), fx.error);
}

// Hostile (T194, docs/experiments/fuzzing-design.md's fourth list): the table is read where it
// lies in a shared mapping at every `tile()`, and was checked only at open, so a writer changing
// the archive in place under an open level moved an entry's offset past the view and the next read
// of that tile copied from wherever the offset named. Before the mend this case read 2^40 bytes
// past the view (a fault); it is not run that way.
TEST_CASE("tileset masks hostile: an entry rewritten in place under a mapped level is held to it") {
  Fixture fx;
  MaskBuildResult built;
  REQUIRE_MESSAGE(
      ensure_mask_level(fx.set, fx.in, fx.tmp.file("masks"), "", false, built, fx.error), fx.error);
  MaskLevel level;
  REQUIRE_MESSAGE(level.open(built.manifest, fx.error), fx.error);
  if (!level.read_stats().mapped) {
    MESSAGE("the archive is not mapped on this file system; the case has nothing to read");
    return;
  }
  const std::string path = io::join_path(fx.tmp.file("masks"), level.manifest().archive);
  std::string good;
  REQUIRE(io::read_file(path, good) == io::Status::Ok);
  u64 toc = 0;
  std::memcpy(&toc, good.data() + 24, 8);
  i32 tx = 0;
  i32 tz = 0;
  REQUIRE(level.tile_at(0, tx, tz));
  std::vector<u32> words(scene_gen::mask_tile_words(level.info().cells));
  REQUIRE(level.tile(tx, tz, std::span<u32>(words.data(), words.size())));
  {
    // In place, as a tool that does not write by rename would: the file is the one the view maps.
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(file.good());
    const u64 far = u64{1} << 40;
    file.seekp(static_cast<std::streamoff>(toc + 8));
    file.write(reinterpret_cast<const char*>(&far), sizeof(far));
    REQUIRE(file.good());
  }
  CHECK_FALSE(level.tile(tx, tz, std::span<u32>(words.data(), words.size())));
  // An offset one byte short of a whole record from the view's end is refused the same way.
  {
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    const u64 short_by_one = good.size() - 1;
    file.seekp(static_cast<std::streamoff>(toc + 8));
    file.write(reinterpret_cast<const char*>(&short_by_one), sizeof(short_by_one));
    REQUIRE(file.good());
  }
  CHECK_FALSE(level.tile(tx, tz, std::span<u32>(words.data(), words.size())));
}

TEST_CASE("tileset masks determinism: the fixture's level hashes to the pinned value") {
  // Pinned 2026-10-24 on MSVC (msvc-debug), k_mask_version 2, k_tileset_version 2; the same bytes
  // from GCC and Clang at v3 (the containers' run of this case). Version 1's was
  // "8127dd57bf0cee9c": the records are the bytes they were, and the hash, seeded with the key,
  // moved with the two versions the key names (W76's archive). The archive's own hash is every
  // byte of the file.
  // Re-pinned 2026-11-08 (T74): the level hash is seeded with the key, and `k_mask_version` 3
  // moved the key; the archive's own hash, every byte of the file, is unchanged
  // ("75eef7ec443e0e7e"), so no tile's bytes moved. Before: "558a6a74fd7c454a" (version 2).
  // Re-pinned 2026-11-11 (T90): `k_tileset_version` 3 (a far level's archive renamed) moved the
  // set's key, which the mask level's key names; the archive is unchanged. Before:
  // "9707cc0db08471c9".
  // Re-pinned 2026-11-11 (T105): `k_tileset_version` 4 (no far level at or below the finest's
  // spacing) moved the set's key the same way; the archive is unchanged. Before:
  // "e4854ad70bcac09e".
  // Re-pinned 2026-11-11 (T109): `k_mask_version` 4 (a region's base with no priors lays the
  // ground) moved the key, which seeds the level's hash; the fixture has priors, so no record and
  // no byte of the archive moved. Before: "a8298a209cc92c73".
  // Re-pinned 2026-12-18 (W224): two fields of a region's JSON (`live_water`, `cells`) enter the
  // key, which seeds the level's hash; the archive is unchanged. Before: "fceeeee3a1295eb7".
  // Re-pinned 2026-12-19 (W372): one more field of a region's JSON (`live_seed`) enters the key
  // the same way; the archive is unchanged. Before: "9dda17109253f9d2".
  constexpr const char* k_level = "47a4d0b43a549702";
  constexpr const char* k_archive = "75eef7ec443e0e7e";
  Fixture fx;
  MaskBuildResult built;
  REQUIRE_MESSAGE(build_mask_level(fx.set, fx.in, fx.tmp.file("pinned"), built, fx.error),
                  fx.error);
  MaskLevel level;
  REQUIRE(level.open(built.manifest, fx.error));
  std::string bytes;
  REQUIRE(io::read_file(io::join_path(fx.tmp.file("pinned"), level.manifest().archive), bytes) ==
          io::Status::Ok);
  char archive[17];
  std::snprintf(archive, sizeof(archive), "%016llx",
                static_cast<unsigned long long>(hash_bytes(bytes.data(), bytes.size())));
  MESSAGE("level hash " << level.manifest().hash << ", archive " << archive << ", " << built.tiles
                        << " tiles, " << built.bytes << " bytes, key " << level.manifest().key);
  CHECK(level.manifest().hash == std::string(k_level));
  CHECK(std::string(archive) == std::string(k_archive));
  CHECK(level.manifest().archive_bytes == bytes.size());
}

namespace {
struct CookPool {
  explicit CookPool(u32 workers) : system(jobs::JobSystemConfig{.performance_workers = workers}) {}
  jobs::JobSystem system;
  static jobs::JobSystem* get(void* self) { return &static_cast<CookPool*>(self)->system; }
};
}  // namespace

// **The cook on the pool is the same bytes** (T128; tileset.md, "The mask level's cook"): the
// pinned level and archive at one thread and on pools of 3 and 7 workers, whole and capped at 2
// lanes; the budget check's report, tile for tile, likewise; and a refusal over the budget is the
// same sentence however many threads composed it.
TEST_CASE("tileset masks determinism: the cook on the pool writes the pinned bytes") {
  Fixture fx;
  const auto archive_hash = [&](const MaskBuildResult& built) {
    MaskLevel level;
    REQUIRE(level.open(built.manifest, fx.error));
    std::string bytes;
    REQUIRE(io::read_file(io::join_path(std::string(io::parent_path(built.manifest)),
                                        level.manifest().archive),
                          bytes) == io::Status::Ok);
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx",
                  static_cast<unsigned long long>(hash_bytes(bytes.data(), bytes.size())));
    return std::string(text) + " " + level.manifest().hash;
  };
  MaskBuildResult serial;
  REQUIRE_MESSAGE(build_mask_level(fx.set, fx.in, fx.tmp.file("serial"), serial, fx.error),
                  fx.error);
  const std::string want = archive_hash(serial);
  CHECK(want == "75eef7ec443e0e7e 47a4d0b43a549702");  // W372 moved the level's key (above)
  MaskBudgetReport alone;
  REQUIRE_MESSAGE(check_mask_budget(fx.set, fx.in, alone, fx.error), fx.error);
  u32 run = 0;
  for (const u32 workers : {3u, 7u}) {
    CookPool pool(workers);
    for (const u32 lanes : {0u, 2u}) {
      MaskCookJobs cook{&CookPool::get, &pool, lanes};
      MaskBuildResult built;
      REQUIRE_MESSAGE(build_mask_level(fx.set, fx.in, fx.tmp.file("pool-" + std::to_string(run++)),
                                       built, fx.error, cook),
                      fx.error);
      CHECK_MESSAGE(archive_hash(built) == want, workers << " workers, " << lanes << " lanes");
      CHECK(built.tiles == serial.tiles);
      CHECK(built.bytes == serial.bytes);
      MaskBudgetReport report;
      REQUIRE_MESSAGE(check_mask_budget(fx.set, fx.in, report, fx.error, cook), fx.error);
      CHECK(report.tiles == alone.tiles);
      CHECK(report.present == alone.present);
      CHECK(report.largest == alone.largest);
      CHECK(report.dropped.size() == alone.dropped.size());
      CHECK(report.over.size() == alone.over.size());
    }
  }
  // Over the budget: the refusal names the same tiles in the same order from any pool.
  fx.in.budget = 2;
  MaskBuildResult refused;
  CHECK_FALSE(build_mask_level(fx.set, fx.in, fx.tmp.file("refused-serial"), refused, fx.error));
  const std::string sentence = fx.error;
  CookPool pool(7);
  CHECK_FALSE(build_mask_level(fx.set, fx.in, fx.tmp.file("refused-pool"), refused, fx.error,
                               MaskCookJobs{&CookPool::get, &pool, 0}));
  CHECK(fx.error == sentence);
}

// **The cook reads its ground a window a tile** (T128): every point of a mask tile and the ring
// round it from one `TileSet::surface_mm` request — the same values as `point_mm` asked point by
// point — so the cook pins each of the set's tiles once a mask tile, where it took the set's lock
// twice a height (five heights a point).
TEST_CASE("tileset masks: the cook's window is point_mm to the bit, and takes no lock a height") {
  Fixture fx;
  // A window between and across the set's tiles, at the mask's spacing and at one between the
  // set's own points.
  for (const i64 spacing : {i64{1000}, i64{700}}) {
    const u32 nx = 37, nz = 29;
    const i64 i0 = -40, j0 = 13;
    Vector<f64> window(nx * nz);
    REQUIRE(fx.set.surface_mm(spacing, i0, j0, nx, nz, std::span<f64>(window.data(), nx * nz)));
    u32 differ = 0;
    for (u32 z = 0; z < nz; ++z)
      for (u32 x = 0; x < nx; ++x) {
        const f64 point = fx.set.point_mm((i0 + x) * spacing, (j0 + z) * spacing);
        differ += std::memcmp(&point, &window[z * nx + x], sizeof(f64)) == 0 ? 0u : 1u;
      }
    CHECK_MESSAGE(differ == 0, "spacing " << spacing);
  }
  // Past the data the edge is held, as `point_mm` holds it.
  Vector<f64> far(4);
  REQUIRE(fx.set.surface_mm(1000, 500, 500, 2, 2, std::span<f64>(far.data(), 4)));
  CHECK(far[0] == fx.set.point_mm(500000, 500000));
  // The cook, with its tiles resident: the lock is taken for the misses, never once a height.
  MaskBuildResult warm;
  REQUIRE_MESSAGE(build_mask_level(fx.set, fx.in, fx.tmp.file("warm"), warm, fx.error), fx.error);
  const TileSet::ReaderStats before = fx.set.reader_stats();
  MaskBuildResult again;
  REQUIRE_MESSAGE(build_mask_level(fx.set, fx.in, fx.tmp.file("again"), again, fx.error), fx.error);
  const TileSet::ReaderStats after = fx.set.reader_stats();
  MESSAGE("a warm cook of " << again.tiles << " tiles took the set's lock "
                            << after.locks - before.locks << " times and pinned "
                            << after.hits - before.hits << " tiles");
  CHECK(after.misses == before.misses);
  CHECK(after.locks - before.locks == 0);
  // A window a mask tile, each pinning the few set tiles it spans: far fewer pins than heights.
  CHECK(after.hits - before.hits < u64{again.tiles} * 16);
}

TEST_CASE("tileset masks: the budget check names every tile over, and the refusal names them all") {
  Fixture fx;
  scene::TerrainMaskRegion crowd = circle("crowd", 100, 110, 3);
  crowd.material = "trail";
  fx.in.masks.regions.push_back(crowd);
  scene::TerrainMaskRegion more = circle("more", 102, 106, 2);
  more.material = "litter";
  fx.in.masks.regions.push_back(more);
  MaskBudgetReport report;
  REQUIRE_MESSAGE(check_mask_budget(fx.set, fx.in, report, fx.error), fx.error);
  MESSAGE("budget 4: " << report.over.size() << " over of " << report.tiles << ", largest "
                       << report.largest);
  REQUIRE(report.over.size() >= 1);
  CHECK(report.budget == 4);
  CHECK(report.largest > 4);
  CHECK(report.tiles > report.over.size());  // tiles under the budget are scanned and not listed
  fx.in.budget = 2;
  REQUIRE_MESSAGE(check_mask_budget(fx.set, fx.in, report, fx.error), fx.error);
  MESSAGE("budget 2: " << report.over.size() << " over of " << report.tiles);
  REQUIRE(report.over.size() >= 2);
  CHECK(report.over.size() < report.tiles);
  for (const OverBudgetTile& t : report.over) {
    CHECK(t.layers.size() > 2);
    REQUIRE(t.weakest == t.layers.size() - 1);
    for (const MaskTileLayer& l : t.layers)
      CHECK(l.mean >= t.layers[t.weakest].mean);
    CHECK(t.layers[t.weakest].peak > 0);
  }
  // Past the cap the build's refusal names the first 32 and counts the rest.
  const auto count_tiles = [](const std::string& s) {
    usize n = 0;
    for (usize at = s.find("tile ("); at != std::string::npos; at = s.find("tile (", at + 1))
      ++n;
    return n;
  };
  MaskBuildResult built;
  REQUIRE(report.over.size() > k_over_budget_listed);
  CHECK_FALSE(build_mask_level(fx.set, fx.in, fx.tmp.file("capped"), built, fx.error));
  CHECK(fx.error == describe_over_budget(report, k_over_budget_listed));
  CHECK(count_tiles(fx.error) == k_over_budget_listed);
  CHECK(fx.error.find("and " + std::to_string(report.over.size() - k_over_budget_listed) +
                      " more") != std::string::npos);
  // Under the cap it names every one of them, in the report's order, and the counts agree: a
  // second crowd at the other pond puts a second tile over a budget of four.
  fx.in.budget = 4;
  scene::TerrainMaskRegion crowd2 = circle("crowd 2", 118, 110, 3);
  crowd2.material = "trail";
  fx.in.masks.regions.push_back(crowd2);
  scene::TerrainMaskRegion more2 = circle("more 2", 119, 106, 2);
  more2.material = "litter";
  fx.in.masks.regions.push_back(more2);
  REQUIRE_MESSAGE(check_mask_budget(fx.set, fx.in, report, fx.error), fx.error);
  MESSAGE("two crowds: " << report.over.size() << " over of " << report.tiles);
  REQUIRE(report.over.size() >= 2);
  REQUIRE(report.over.size() <= k_over_budget_listed);
  CHECK_FALSE(build_mask_level(fx.set, fx.in, fx.tmp.file("all-over"), built, fx.error));
  MESSAGE(fx.error);
  CHECK(fx.error == describe_over_budget(report, k_over_budget_listed));
  CHECK(count_tiles(fx.error) == report.over.size());
  for (const OverBudgetTile& t : report.over) {
    char head[48];
    std::snprintf(head, sizeof(head), "tile (%d, %d)", static_cast<int>(t.tx),
                  static_cast<int>(t.tz));
    CHECK(fx.error.find(head) != std::string::npos);
  }
  CHECK(fx.error.find("weakest ") != std::string::npos);
  CHECK(fx.error.find(std::to_string(report.over.size()) + " tiles name") != std::string::npos);
  CHECK(fx.error.find(" more; narrow") == std::string::npos);
  // Past the cap the sentence says how many more.
  const std::string capped = describe_over_budget(report, 1);
  CHECK(capped.find("and " + std::to_string(report.over.size() - 1) + " more") !=
        std::string::npos);
  usize listed = 0;
  for (usize at = capped.find("tile ("); at != std::string::npos;
       at = capped.find("tile (", at + 1))
    ++listed;
  CHECK(listed == 1);
}

// ---- T74: a layer under one quantization step, and the ground the check composes ----

namespace {

// Three strong regions and the soil make four layers in the flat tile (3, -7) (x 48 to 64 m, z
// -112 to -96 m, 16 cells of 1 m), and a fifth, "litter", enters it through the tile's edge at
// z = -96 m only: a circle of radius 5 m whose centre is `depth` metres short of that row, so its
// deepest point in the tile is `depth` inside the outline, and its feather of 10 m (a smoothstep)
// gives it the weight 3t^2 - 2t^3 at t = depth / 10. At 0.3 m that is 0.00265, over half a step
// (0.00196) and under one (0.00392); at 0.4 m it is 0.00467, over a step.
void add_faint_litter(Fixture& fx, f64 depth) {
  const auto strong = [&](const char* name, f64 x, f32 r, const char* material) {
    scene::TerrainMaskRegion region = circle(name, x, -104, r);
    region.material = material;
    region.feather_m = 0;
    fx.in.masks.regions.push_back(region);
  };
  strong("gravel patch", 50, 3, "gravel");
  strong("sand patch", 56, 3, "sand");
  strong("mud patch", 62, 2, "mud");
  scene::TerrainMaskRegion faint = circle("faint", 56, -96.0 + 5.0 - depth, 5);
  faint.material = "litter";
  faint.feather_m = 10;
  fx.in.masks.regions.push_back(faint);
}

bool has_layer(const MaskLevel& level, i32 tx, i32 tz, u32 layer) {
  Vector<u32> words(scene_gen::mask_tile_words(level.info().cells));
  if (!level.tile(tx, tz, {words.data(), words.size()})) return false;
  for (u32 ch = 0; ch < 4; ++ch)
    if (((words[0] >> (8 * ch)) & 0xFFu) == layer) return true;
  return false;
}

}  // namespace

TEST_CASE(
    "tileset masks: a fifth layer under one step is dropped with a warning, at a step refused") {
  // Under a step: loads. The check and the build agree on the answer and on the warning.
  {
    Fixture fx;
    add_faint_litter(fx, 0.3);
    MaskBudgetReport report;
    REQUIRE_MESSAGE(check_mask_budget(fx.set, fx.in, report, fx.error), fx.error);
    CHECK(report.over.empty());
    REQUIRE(report.dropped.size() == 1);
    CHECK(report.dropped[0].name == "litter");
    CHECK(report.dropped[0].tx == 3);
    CHECK(report.dropped[0].tz == -7);
    CHECK(report.dropped[0].peak > 0.5 * k_mask_step);
    CHECK(report.dropped[0].peak < k_mask_step);
    MaskBuildResult built;
    REQUIRE_MESSAGE(build_mask_level(fx.set, fx.in, fx.tmp.file("faint"), built, fx.error),
                    fx.error);
    REQUIRE(built.dropped.size() == 1);
    CHECK(built.dropped[0].name == "litter");
    CHECK(built.dropped[0].peak == report.dropped[0].peak);
    MaskLevel level;
    REQUIRE(level.open(built.manifest, fx.error));
    const u32 litter = 7;  // the palette's order in the Fixture
    CHECK_FALSE(has_layer(level, 3, -7, litter));
    CHECK(has_layer(level, 3, -7, 5));  // gravel
    CHECK(has_layer(level, 3, -7, 4));  // sand
    CHECK(has_layer(level, 3, -7, 8));  // mud
  }
  // At a step or more: the tile names five layers and is refused exactly as before.
  {
    Fixture fx;
    add_faint_litter(fx, 0.4);
    MaskBudgetReport report;
    REQUIRE_MESSAGE(check_mask_budget(fx.set, fx.in, report, fx.error), fx.error);
    CHECK(report.dropped.empty());
    REQUIRE(report.over.size() == 1);
    CHECK(report.over[0].tx == 3);
    CHECK(report.over[0].tz == -7);
    CHECK(report.over[0].layers.size() == 5);
    CHECK(report.over[0].layers[report.over[0].weakest].name == "litter");
    CHECK(report.over[0].layers[report.over[0].weakest].peak >= k_mask_step);
    // W113: what the format would store of it: one 255th, at the one point of the edge row the
    // circle reaches 0.4 m into (its neighbours a metre either side are 0.30 m in, under a step).
    CHECK(report.over[0].layers[report.over[0].weakest].stored == 1);
    CHECK(report.over[0].layers[report.over[0].weakest].points == 1);
    CHECK(report.over[0].points == 289);
    MaskBuildResult built;
    CHECK_FALSE(build_mask_level(fx.set, fx.in, fx.tmp.file("refused"), built, fx.error));
    CHECK(fx.error == describe_over_budget(report, k_over_budget_listed));
  }
}

namespace {

// A flat 40 m square with a deep cut across it and, in the tile (0, 1) the cut crosses, three
// strong regions: the soil and those make four layers; the cut's steep banks put bedrock in the
// tile as a fifth.
scene::Terrain cut_masks_terrain(bool with_cut) {
  scene::Terrain entry;
  entry.provider = "tiles";
  entry.extent = 64;
  entry.tiles = scene::TerrainTileSet{};
  entry.tiles->heightfield = "flat.json";
  entry.tiles->ddc = "ddc";
  entry.tiles->cells = 16;
  entry.tiles->ring_spacing_mm = 1000;
  entry.tiles->far_ratio = 1;
  entry.tiles->far_levels = 2;
  if (with_cut) {
    scene::TerrainEdit c;
    c.name = "run";
    c.points = {WorldPos{5.0, 0.0, 20.0}, WorldPos{35.0, 0.0, 20.0}};
    c.width_m = {8.0f, 8.0f};
    c.depth_m = {4.0f, 4.0f};
    c.bank_slope = 3.0f;
    entry.tiles->edits.push_back(c);
  }
  scene::TerrainMaterials materials;
  materials.layer_budget = 4;
  for (const char* name : {"soil", "scree", "bedrock", "snow", "gravel", "sand", "trail"}) {
    scene::TerrainMaterialLayer layer;
    layer.name = name;
    materials.layers.push_back(layer);
  }
  entry.materials = materials;
  scene::TerrainMasks masks;
  masks.spacing_mm = 1000;
  masks.tile_cells = 16;
  scene::TerrainMaskPriors p;
  p.soil = "soil";
  p.scree = "scree";
  p.bedrock = "bedrock";
  p.snow = "snow";
  p.snowline_m = 60;
  p.snow_blend_m = 8;
  p.snow_aspect_m = 6;
  masks.priors = p;
  const char* names[] = {"gravel", "sand", "trail"};
  const f64 xs[] = {4, 8, 12};
  for (u32 i = 0; i < 3; ++i) {
    scene::TerrainMaskRegion region = circle(names[i], xs[i], 28, 1.5f);
    region.material = names[i];
    region.feather_m = 0;
    masks.regions.push_back(region);
  }
  entry.masks = masks;
  return entry;
}

// What `engine-content masks check` does with a scene's terrain: the set `resolve_tile_set`
// composes, then the budget scan.
bool check_terrain(const scene::Terrain& entry, const std::string& dir, MaskBudgetReport& report,
                   std::string& error) {
  std::string ddc, manifest;
  if (!resolve_tile_set(entry, dir, std::string(), ddc, manifest, error)) return false;
  TileSet set;
  MaskInputs inputs;
  return set.open(manifest, error) && mask_inputs(entry, dir, inputs, error) &&
         validate_mask_inputs(inputs, error) && check_mask_budget(set, inputs, report, error);
}

// What a load does: the provider, then its masks.
bool load_terrain(const scene::Terrain& entry, const std::string& dir, std::string& error) {
  scene_gen::Context context;
  context.dir = dir;
  const scene_gen::GroundProviderDesc* desc =
      scene_gen::GeneratorRegistry::global().find_ground("tiles");
  REQUIRE(desc != nullptr);
  scene_gen::GroundProvider ground;
  if (!desc->make(entry, context, ground, &error)) return false;
  scene_gen::GroundMasks masks;
  return ground.masks(masks, &error);
}

}  // namespace

TEST_CASE("tileset masks: naming the terrain's root moves no mask level's key") {
  // The root is a field of the palette and not of the masks for this (W438; renderer.md, "The root
  // by a layer's name"): the key hashes the whole masks block, and a level holds no root.
  scene::Terrain entry = cut_masks_terrain(false);
  std::string error;
  u64 keys[2] = {};
  for (u32 i = 0; i < 2; ++i) {
    if (i == 1) entry.materials->root = "soil";
    MaskInputs inputs;
    REQUIRE_MESSAGE(mask_inputs(entry, std::string(), inputs, error), error);
    REQUIRE_MESSAGE(mask_key(TileSetManifest{}, inputs, keys[i], error), error);
  }
  CHECK(keys[0] == keys[1]);
}

TEST_CASE("tileset masks: the check composes the cut ground a load composes") {
  test::TempDir tmp{"engine_tileset_masks_cut"};
  std::string error;
  REQUIRE_MESSAGE(
      write_heightfield(tmp.file("flat.json"), synth_heightfield(SynthKind::flat, 161, 250), error),
      error);
  const std::string dir = tmp.path();
  // Without the cut: four layers, the check accepts and the load accepts.
  {
    const scene::Terrain entry = cut_masks_terrain(false);
    MaskBudgetReport report;
    REQUIRE_MESSAGE(check_terrain(entry, dir, report, error), error);
    CHECK(report.over.empty());
    CHECK(report.largest <= 4);
    CHECK_MESSAGE(load_terrain(entry, dir, error), error);
  }
  // With it: the banks add bedrock to the tile, the check reports the tile and the load refuses
  // it, on the same sentence.
  {
    const scene::Terrain entry = cut_masks_terrain(true);
    MaskBudgetReport report;
    REQUIRE_MESSAGE(check_terrain(entry, dir, report, error), error);
    REQUIRE_MESSAGE(report.over.size() >= 1, "the cut's banks added no fifth layer");
    CHECK(report.largest >= 5);
    CHECK_FALSE(load_terrain(entry, dir, error));
    CHECK(error.find("could not build its masks") != std::string::npos);
    CHECK(error.find(describe_over_budget(report, k_over_budget_listed)) != std::string::npos);
  }
}

// **The level's size, three ways that agree** (T121, T122, T127; tileset.md, "What a load refuses
// before it builds"): the span read from the heightfield's header is the range the build writes
// into its manifest; the check counts the tiles the build writes and sizes the level as the
// renderer will; with the priors' three slope roles every tile of the span is present, so the
// early size is the built one. And a manifest written before T127, which names the budget of its
// cook, is read as it stands: the level is a hit, not rebuilt.
TEST_CASE("tileset masks: the span, the check and the build agree on the level's size") {
  Fixture fx;
  scene::Terrain entry;
  entry.provider = "tiles";
  entry.tiles = scene::TerrainTileSet{};
  entry.tiles->heightfield = fx.tmp.file("mountain.json");
  MaskEarlyCheck early;
  REQUIRE_MESSAGE(check_masks_early(entry, std::string_view(), fx.in, early, fx.error), fx.error);
  CHECK(mask_level_full(fx.in));
  CHECK(early.known);
  MaskBudgetReport report;
  REQUIRE_MESSAGE(check_mask_budget(fx.set, fx.in, report, fx.error), fx.error);
  CHECK(report.resident_refusal.empty());
  MaskBuildResult built;
  REQUIRE_MESSAGE(ensure_mask_level(fx.set, fx.in, "", fx.tmp.file("ddc"), false, built, fx.error),
                  fx.error);
  MaskLevel level;
  REQUIRE_MESSAGE(level.open(built.manifest, fx.error), fx.error);
  const MaskLevelManifest& m = level.manifest();
  CHECK(early.span.tx0 == m.tile_min[0]);
  CHECK(early.span.tz0 == m.tile_min[1]);
  CHECK(early.span.tx1 == m.tile_max[0]);
  CHECK(early.span.tz1 == m.tile_max[1]);
  CHECK(report.present == built.tiles);
  CHECK(report.present == early.span.range());  // 17 by 17 tiles of 16 m, every one present
  const u64 bytes = scene_gen::mask_resident_bytes(early.span.range(), built.tiles, 16);
  CHECK(report.resident_bytes == bytes);
  CHECK(early.bytes == bytes);
  // Without the priors' slope roles the span cannot say which tiles hold anything.
  MaskInputs sparse = fx.in;
  sparse.masks.priors->scree.clear();
  CHECK_FALSE(mask_level_full(sparse));
  REQUIRE(check_masks_early(entry, std::string_view(), sparse, early, fx.error));
  CHECK_FALSE(early.known);
  // A version-1 manifest (before T127) named the cook's budget; it is dropped unread and the level
  // stays a hit, its key and hash unchanged.
  std::string text;
  REQUIRE(io::read_file(built.manifest, text) == io::Status::Ok);
  CHECK(text.find("resident_mib") == std::string::npos);
  const usize brace = text.find('{');
  REQUIRE(brace != std::string::npos);
  text.insert(brace + 1, "\"resident_mib\": 512, ");
  REQUIRE(io::write_file(built.manifest, text) == io::Status::Ok);
  MaskLevel old;
  REQUIRE_MESSAGE(old.open(built.manifest, fx.error), fx.error);
  CHECK(old.manifest().key == m.key);
  MaskBuildResult again;
  REQUIRE(ensure_mask_level(fx.set, fx.in, "", fx.tmp.file("ddc"), false, again, fx.error));
  CHECK(again.hit);
  CHECK(again.hash == built.hash);
}

// Hostile (T194, fuzzing-design.md's fourth list): the manifest names its archive, and the reader
// joined the name to the manifest's directory unchecked (`masks.cpp`, T191's list), so
// `../<name>` read a file outside the level. Before the mend the level below opened from the copy
// one directory up.
TEST_CASE("tileset masks hostile: an archive named outside the level is refused at open") {
  Fixture fx;
  MaskBuildResult built;
  REQUIRE_MESSAGE(
      ensure_mask_level(fx.set, fx.in, fx.tmp.file("masks"), "", false, built, fx.error), fx.error);
  std::string name;
  {
    MaskLevel level;
    REQUIRE_MESSAGE(level.open(built.manifest, fx.error), fx.error);
    name = level.manifest().archive;
  }
  std::string archive_bytes;
  REQUIRE(io::read_file(io::join_path(fx.tmp.file("masks"), name), archive_bytes) ==
          io::Status::Ok);
  REQUIRE(io::write_file(fx.tmp.file(name), archive_bytes) == io::Status::Ok);
  std::string manifest;
  REQUIRE(io::read_file(built.manifest, manifest) == io::Status::Ok);
  const std::string quoted = "\"" + name + "\"";
  const usize at = manifest.find(quoted);
  REQUIRE(at != std::string::npos);
  std::string edited = manifest;
  edited.replace(at, quoted.size(), "\"../" + name + "\"");
  REQUIRE(io::write_file(built.manifest, edited) == io::Status::Ok);
  for (const bool unbuffered : {false, true}) {
    CAPTURE(unbuffered);
    MaskLevel level;
    std::string error;
    CHECK_FALSE(level.open(built.manifest, error, unbuffered));
    CHECK(error.find("names an archive that is not a file beside it") != std::string::npos);
  }
  REQUIRE(io::write_file(built.manifest, manifest) == io::Status::Ok);
  MaskLevel again;
  CHECK_MESSAGE(again.open(built.manifest, fx.error), fx.error);
}
