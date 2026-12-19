// A mask region whose outline is cells (W224; masks.h; docs/subsystems/water_live.md, "A mask
// region over a live domain"): the outline a live domain's wet cells give a region. Cells that make
// a square lay what the same square as a polygon lays; cells round a dry hole leave the hole out,
// which no single polygon can; and the runs are held to the grid they mark.
#include <domain/tileset/masks.h>
#include <domain/tileset/tileset.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <initializer_list>
#include <string>

using namespace engine;
using namespace engine::tileset;

namespace {

// A flat 64 m square at 1 m, its corner at (-32, -32): the regions below decide every weight.
Heightfield flat() {
  Heightfield f;
  f.width = f.height = 65;
  f.spacing_mm = 1000;
  f.origin_x_mm = f.origin_z_mm = -32000;
  f.data.assign(65u * 65u, 0.0f);
  return f;
}

struct CellsFixture {
  test::TempDir tmp{"engine_tileset_mask_cells"};
  TileSet set;
  MaskInputs in;
  std::string error;

  CellsFixture() {
    REQUIRE_MESSAGE(write_heightfield(tmp.file("flat.json"), flat(), error), error);
    BuildOptions o;
    o.cells = 32;
    o.ring_spacing_mm = 2000;
    o.far_ratio = 2;
    o.far_levels = 1;
    BuildResult built;
    REQUIRE_MESSAGE(
        ensure_tileset(tmp.file("flat.json"), o, tmp.file("set"), "", false, built, error), error);
    REQUIRE_MESSAGE(set.open(built.manifest, error), error);
    for (const char* name : {"soil", "sand", "mud"})
      in.palette.push_back(name);
    in.budget = 4;
    in.map_x0_mm = in.map_z0_mm = -32000;
    in.map_size_mm = 64000;
    in.masks.spacing_mm = 250;
    in.masks.tile_cells = 16;
  }
};

// A region with a bed, a margin and a wet band, so a point's weights and wetness read its signed
// distance inside (the bed's feather), outside (the margin's fade) and past it (the wet band).
scene::TerrainMaskRegion pond(const char* name) {
  scene::TerrainMaskRegion r;
  r.name = name;
  r.bed = "mud";
  r.margin = "sand";
  r.margin_m = 2;
  r.feather_m = 1;
  r.wet_m = 3;
  return r;
}

// Cells at 0.5 m: `rows` of `along` characters, '#' in and '.' out, the first row at the corner's
// z.
scene::TerrainMaskCells cells_of(f64 x, f64 z, std::initializer_list<const char*> rows) {
  scene::TerrainMaskCells c;
  c.corner = WorldPos{x, 0, z};
  c.cell_m = 0.5f;
  c.nz = static_cast<u32>(rows.size());
  u32 run = 0;
  bool in = false;
  for (const char* row : rows) {
    c.nx = static_cast<u32>(std::char_traits<char>::length(row));
    for (u32 i = 0; i < c.nx; ++i) {
      const bool here = row[i] == '#';
      if (here != in) {
        c.runs.push_back(run);
        run = 0;
        in = here;
      }
      ++run;
    }
  }
  c.runs.push_back(run);
  return c;
}

}  // namespace

TEST_CASE("tileset masks: cells that make a square lay what the square as a polygon lays (W224)") {
  CellsFixture fx;
  // A 4 m square at (2, 2)-(6, 6): 8 by 8 cells of 0.5 m, all in, and the same square's corners.
  scene::TerrainMaskRegion as_cells = pond("cells");
  as_cells.cells = cells_of(2, 2,
                            {"########", "########", "########", "########", "########", "########",
                             "########", "########"});
  scene::TerrainMaskRegion as_polygon = pond("polygon");
  for (const WorldPos q :
       {WorldPos{2, 0, 2}, WorldPos{6, 0, 2}, WorldPos{6, 0, 6}, WorldPos{2, 0, 6}})
    as_polygon.polygon.push_back(q);
  MaskInputs a = fx.in;
  a.masks.regions.push_back(as_cells);
  MaskInputs b = fx.in;
  b.masks.regions.push_back(as_polygon);
  Vector<f64> wa, wb;
  f64 weta = 0, wetb = 0;
  u32 points = 0, bed = 0, margin = 0, wet_band = 0;
  // Every quarter metre from 4 m outside the square to its middle, on two lines: one through the
  // middle of a side and one along the diagonal, so a corner's distance is asked too.
  for (i64 k = 0; k <= 24; ++k) {
    const i64 s_mm = -2000 + k * 250;  // -2 m .. 4 m
    for (const bool diagonal : {false, true}) {
      const i64 x_mm = s_mm;
      const i64 z_mm = diagonal ? s_mm : 4000;
      REQUIRE_MESSAGE(mask_point(fx.set, a, x_mm, z_mm, wa, weta, fx.error), fx.error);
      REQUIRE_MESSAGE(mask_point(fx.set, b, x_mm, z_mm, wb, wetb, fx.error), fx.error);
      INFO("x " << x_mm << " mm, z " << z_mm << " mm");
      for (u32 l = 0; l < wa.size(); ++l)
        CHECK(wa[l] == doctest::Approx(wb[l]).epsilon(1e-12));
      CHECK(weta == doctest::Approx(wetb).epsilon(1e-12));
      ++points;
      bed += wa[2] > 0.99 ? 1u : 0u;
      margin += wa[1] > 0.01 && wa[1] < 0.99 ? 1u : 0u;
      wet_band += weta > 0.01 && weta < 0.99 ? 1u : 0u;
    }
  }
  MESSAGE("points " << points << ", bed " << bed << ", margin " << margin << ", wet band "
                    << wet_band);
  // The lines cross the bed, the margin's fade and the wet band's, so every term was compared.
  CHECK(bed > 4);
  CHECK(margin > 4);
  CHECK(wet_band > 4);
}

TEST_CASE("tileset masks: cells round a dry hole leave the hole outside the region (W224)") {
  // A pool 3 m square at (-10, -10) with an island 1 m square in its middle: the island's middle
  // is outside, 0.5 m from the nearest edge, and a point 0.25 m into the water is inside. A region
  // read as one outer outline, or by its box, would lay its bed on the island.
  CellsFixture fx;
  scene::TerrainMaskRegion r = pond("island pool");
  r.feather_m = 0;  // a hard edge: the bed is 1 inside and 0 outside
  r.margin.clear();
  r.wet_m = 0;
  r.cells = cells_of(-10, -10, {"######", "######", "##..##", "##..##", "######", "######"});
  fx.in.masks.regions.push_back(r);
  Vector<f64> w;
  f64 wet = 0;
  REQUIRE_MESSAGE(mask_point(fx.set, fx.in, -8500, -8500, w, wet, fx.error), fx.error);
  CHECK(w[2] == 0.0);  // the island's middle
  REQUIRE(mask_point(fx.set, fx.in, -9750, -8500, w, wet, fx.error));
  CHECK(w[2] == 1.0);  // the water west of it
  REQUIRE(mask_point(fx.set, fx.in, -11000, -8500, w, wet, fx.error));
  CHECK(w[2] == 0.0);  // the ground west of the pool
  // And the build takes it: a level is cooked from cells as from a polygon.
  MaskBuildResult built;
  REQUIRE_MESSAGE(build_mask_level(fx.set, fx.in, fx.tmp.file("island"), built, fx.error),
                  fx.error);
  CHECK(built.tiles > 0);
}

TEST_CASE("tileset masks: a region's cells are refused when their runs do not fit (W224)") {
  CellsFixture fx;
  Vector<f64> w;
  f64 wet = 0;
  const auto refused = [&](const scene::TerrainMaskRegion& r, const char* says) {
    MaskInputs in = fx.in;
    in.masks.regions.push_back(r);
    std::string error;
    const bool ok = mask_point(fx.set, in, 0, 0, w, wet, error);
    CHECK_FALSE(ok);
    INFO(error);
    CHECK(error.find(says) != std::string::npos);
  };
  scene::TerrainMaskRegion r = pond("runs");
  r.cells = cells_of(0, 0, {"##..", "##.."});
  r.cells->runs.back() += 1;  // nine cells of eight
  refused(r, "count 9 cells of 8");
  r.cells = cells_of(0, 0, {"....", "...."});
  refused(r, "mark none in");
  r.cells = cells_of(0, 0, {"##"});
  r.radius_m = 2;
  refused(r, "needs one outline");
  r.radius_m = 0;
  r.cells.reset();
  r.live_water = "pool";
  r.radius_m = 2;
  refused(r, "still names live water");
}
