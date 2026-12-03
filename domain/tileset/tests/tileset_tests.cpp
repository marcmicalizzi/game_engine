// The tile set (docs/subsystems/tileset.md): the heightfield source and its synthetic shapes, the
// set's writer and reader with its far mip chain, the box filter against a direct computation, the
// build through the derived-data cache, and the `tiles` ground provider through the registry.
#include "../src/archive.h"

#include <core/hash/hash.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/tileset/tileset.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <schemas/scene.h>
#include <string>
#include <thread>
#include <vector>

using namespace engine;
using namespace engine::tileset;

namespace {

i64 floor_div(i64 a, i64 b) {
  const i64 q = a / b;
  return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}
i64 clamp(i64 v, i64 lo, i64 hi) { return std::max(lo, std::min(hi, v)); }

// The finest's millimetres at a world lattice index, the edge held.
struct Grid {
  Vector<i32> mm;
  i64 w = 0, h = 0, ox = 0, oz = 0, s = 0;
  i32 at_world(i64 i, i64 j) const {
    return mm[static_cast<u32>(clamp(j - oz, 0, h - 1) * w + clamp(i - ox, 0, w - 1))];
  }
};

Grid grid_of(const Heightfield& f, const BuildOptions& o) {
  Grid g;
  std::string error;
  REQUIRE_MESSAGE(quantize_heights(f, o, g.mm, error), error);
  g.w = f.width;
  g.h = f.height;
  g.s = f.spacing_mm;
  g.ox = (f.origin_x_mm + o.offset_x_mm) / g.s;
  g.oz = (f.origin_z_mm + o.offset_z_mm) / g.s;
  return g;
}

// **The box filter, directly**: the trapezoid rule over the (r + 1)^2 finest points the square one
// level spacing wide round the point spans, weights 1 at the square's edges and 2 inside a side,
// summed in one loop rather than separably, and rounded half up.
i32 direct_filter(const Grid& g, i64 r, i64 I, i64 J) {
  i64 sum = 0;
  const i64 half = r / 2;
  for (i64 b = -half; b <= half; ++b) {
    for (i64 a = -half; a <= half; ++a) {
      const i64 w = (a == -half || a == half ? 1 : 2) * (b == -half || b == half ? 1 : 2);
      sum += w * g.at_world(I * r + a, J * r + b);
    }
  }
  const i64 den = 4 * r * r;
  return static_cast<i32>(floor_div(2 * sum + den, 2 * den));
}

f32 metres(f64 mm) { return static_cast<f32>(mm / 1000.0); }

// A small set: a seeded ridge 97 points a side at 50 cm, its corner 24 m west and 16 m north of
// the origin, in tiles of 16 cells, and a chain of three far levels at 1, 2 and 4 m.
struct SmallSet {
  test::TempDir tmp{"engine_tileset_small"};
  Heightfield field = synth_heightfield(SynthKind::ridge, 97, 500, 7, -24000, -16000);
  BuildOptions options;
  std::string source;
  BuildResult built;
  std::string error;
  SmallSet() {
    options.cells = 16;
    options.ring_spacing_mm = 500;
    options.far_ratio = 2;
    options.far_levels = 3;
    source = tmp.file("ridge.json");
    REQUIRE_MESSAGE(write_heightfield(source, field, error), error);
    REQUIRE_MESSAGE(ensure_tileset(source, options, tmp.file("set"), "", false, built, error),
                    error);
  }
};

}  // namespace

TEST_CASE("tileset: the synthetic shapes are what their names say") {
  const Heightfield flat = synth_heightfield(SynthKind::flat, 33, 1000);
  CHECK(std::all_of(flat.data.begin(), flat.data.end(), [](f32 h) { return h == 0.0f; }));
  const Heightfield ridge = synth_heightfield(SynthKind::ridge, 65, 1000);
  CHECK(*std::max_element(ridge.data.begin(), ridge.data.end()) > 40.0f);
  CHECK(ridge.data[0] == 0.0f);  // a corner far from the ridge's line, at the low edge
  const Heightfield basin = synth_heightfield(SynthKind::basin, 65, 1000);
  CHECK(basin.data[32 * 65 + 32] == -15.0f);  // the bowl's floor at the centre
  CHECK(basin.data[0] == 5.0f);               // outside the rim
  const Heightfield steps = synth_heightfield(SynthKind::steps, 65, 1000);
  for (const f32 h : steps.data) {
    CHECK(h >= 0.0f);
    CHECK(h <= 16.0f);
    CHECK(std::fmod(h, 2.0f) == 0.0f);
  }
  // A seed roughens the shape by at most an eighth of a metre a point, and is the same grid twice.
  const Heightfield rough = synth_heightfield(SynthKind::flat, 33, 1000, 9);
  const Heightfield again = synth_heightfield(SynthKind::flat, 33, 1000, 9);
  bool any = false;
  for (u32 p = 0; p < rough.data.size(); ++p) {
    CHECK(std::fabs(rough.data[p]) <= 0.125f);
    CHECK(rough.data[p] == again.data[p]);
    any = any || rough.data[p] != 0.0f;
  }
  CHECK(any);
  SynthKind kind{};
  CHECK(parse_synth_kind("basin", kind));
  CHECK(kind == SynthKind::basin);
  CHECK(parse_synth_kind("mountain", kind));
  CHECK(kind == SynthKind::mountain);
  CHECK_FALSE(parse_synth_kind("volcano", kind));
}

TEST_CASE("tileset: a heightfield round-trips, and a grid that is not its header's is refused") {
  test::TempDir tmp{"engine_tileset_source"};
  const Heightfield field = synth_heightfield(SynthKind::basin, 17, 250, 3, 1000, -2000);
  std::string error;
  REQUIRE_MESSAGE(write_heightfield(tmp.file("bowl.json"), field, error), error);
  CHECK(io::exists(tmp.file("bowl.f32")));
  Heightfield back;
  u64 hash = 0;
  REQUIRE_MESSAGE(read_heightfield(tmp.file("bowl.json"), back, hash, error), error);
  CHECK(back.width == 17);
  CHECK(back.spacing_mm == 250);
  CHECK(back.origin_x_mm == 1000);
  CHECK(back.origin_z_mm == -2000);
  CHECK(back.data.size() == field.data.size());
  CHECK(std::equal(back.data.begin(), back.data.end(), field.data.begin()));
  std::string header;
  REQUIRE(io::read_file(tmp.file("bowl.json"), header) == io::Status::Ok);
  CHECK(hash == hash_bytes(header.data(), header.size()));

  // One float changed and the header left as it was: refused, naming the hash.
  Heightfield changed = field;
  changed.data[5] += 1.0f;
  const std::string_view grid(reinterpret_cast<const char*>(changed.data.data()),
                              changed.data.size() * sizeof(f32));
  REQUIRE(io::write_file(tmp.file("bowl.f32"), grid) == io::Status::Ok);
  CHECK_FALSE(read_heightfield(tmp.file("bowl.json"), back, hash, error));
  CHECK(error.find("data_hash") != std::string::npos);

  // An unknown field is refused with its path, and an origin off the lattice with a sentence.
  REQUIRE(io::write_file(tmp.file("odd.json"),
                         R"({"format":"engine.terrain.heightfield","version":1,"width":2,)"
                         R"("height":2,"spacing_mm":1000,"origin_mm":[0,0],"data":"x.f32",)"
                         R"("data_hash":"0000000000000000","colour":1})") == io::Status::Ok);
  CHECK_FALSE(read_heightfield(tmp.file("odd.json"), back, hash, error));
  CHECK(error.find("colour") != std::string::npos);
  Heightfield off = field;
  off.origin_x_mm = 100;
  CHECK_FALSE(write_heightfield(tmp.file("off.json"), off, error));
  CHECK(error.find("whole number of its spacings") != std::string::npos);

  // Hostile (T194): both sides at the cap made a `u32` product of 2^32 points, which wrapped to 0,
  // so a 16 GiB grid would have been copied into an empty vector. A bounded stand-in: the header
  // names the square over a 16-byte grid, refused by its size before the grid is read; the before
  // needed the 16 GiB file and is the arithmetic, not run.
  CHECK(((u64{k_max_heightfield_side} * k_max_heightfield_side) & 0xFFFF'FFFFull) == 0u);
  REQUIRE(io::write_file(tmp.file("square.f32"), std::string(16, '\0')) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("square.json"),
                         R"({"format":"engine.terrain.heightfield","version":1,"width":65536,)"
                         R"("height":65536,"spacing_mm":1000,"origin_mm":[0,0],)"
                         R"("data":"square.f32","data_hash":"0000000000000000"})") ==
          io::Status::Ok);
  CHECK_FALSE(read_heightfield(tmp.file("square.json"), back, hash, error));
  CHECK(error.find("more than a heightfield holds") != std::string::npos);
}

TEST_CASE("tileset: every tile of every level reads back as the build computed it") {
  SmallSet s;
  REQUIRE_FALSE(s.built.hit);
  TileSet set;
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  const TileSetManifest& m = set.manifest();
  CHECK(m.format == "engine.tileset");
  CHECK(m.spacing_mm == 500);
  CHECK(m.origin_mm[0] == -24000);
  CHECK(m.origin_mm[1] == -16000);
  REQUIRE(m.chain.size() == 3);
  CHECK(m.chain[0] == 1000);
  CHECK(m.chain[1] == 2000);
  CHECK(m.chain[2] == 4000);
  REQUIRE(m.levels.size() == 4);
  u32 tiles = 0;
  for (const TileSetLevel& level : m.levels) {
    tiles += level.tiles;
    // One archive a level: its header, a record a tile, a 24-byte entry a tile.
    CHECK(level.archive == level_archive(level.spacing_mm, level.filter_mm));
    io::FileInfo info;
    REQUIRE(io::stat_file(io::join_path(s.tmp.file("set"), level.archive), info) == io::Status::Ok);
    const u64 record = 32 + u64{s.options.cells + 3} * (s.options.cells + 3) * 4;
    CHECK(info.size == 64 + u64{level.tiles} * (record + 24));
    CHECK(level.archive_bytes == info.size);
  }
  CHECK(tiles == s.built.tiles);
  CHECK(s.built.levels == 4);

  const Grid g = grid_of(s.field, s.options);
  // Every stored point of every level, and three points past the stored window a side, where the
  // edge is held: the finest is the quantized source; a chain level the direct box filter.
  u32 compared = 0;
  u32 differ = 0;
  for (const TileSetLevel& level : m.levels) {
    const i64 i0 = level.index_min[0] - 3;
    const i64 j0 = level.index_min[1] - 3;
    const u32 nx = static_cast<u32>(level.index_max[0] - level.index_min[0] + 7);
    const u32 nz = static_cast<u32>(level.index_max[1] - level.index_min[1] + 7);
    Vector<f32> h(nx * nz);
    REQUIRE(set.source().filtered(0.0, level.spacing_mm, level.filter_mm, static_cast<i32>(i0),
                                  static_cast<i32>(j0), nx, nz,
                                  std::span<f32>(h.data(), h.size())));
    const i64 r = level.spacing_mm / m.spacing_mm;
    for (u32 z = 0; z < nz; ++z) {
      for (u32 x = 0; x < nx; ++x) {
        const i64 I = clamp(i0 + x, level.index_min[0], level.index_max[0]);
        const i64 J = clamp(j0 + z, level.index_min[1], level.index_max[1]);
        const i32 want = level.filter_mm == 0 ? g.at_world(I, J) : direct_filter(g, r, I, J);
        ++compared;
        differ += h[static_cast<u32>(z) * nx + x] == metres(want) ? 0u : 1u;
      }
    }
  }
  MESSAGE(compared << " points of " << m.levels.size() << " levels compared, " << differ
                   << " differ; " << set.reads() << " tiles read");
  CHECK(differ == 0);
  CHECK(set.failures() == 0);
  CHECK(set.reads() == s.built.tiles);
}

TEST_CASE(
    "tileset: a coarse heightfield builds no far level at or below its own spacing, and reads") {
  // T90 (found by the landform row, W95): a 16 m heightfield under the default chain (8, 16, 32,
  // ... 256 m) had two levels at 16 m, the finest and a far level. Both were written to
  // `16000.tiles`, the far one over the finest, so the set refused to open; and the reader's cache
  // keyed a tile by its spacing alone, so one level's tile could answer for the other's. T105
  // builds no far level at or below the finest's spacing at all.
  test::TempDir tmp{"engine_tileset_coarse"};
  const Heightfield field = synth_heightfield(SynthKind::ridge, 33, 16000, 11, -256000, -128000);
  std::string error;
  REQUIRE_MESSAGE(write_heightfield(tmp.file("coarse.json"), field, error), error);
  BuildOptions options;  // the default chain
  options.cells = 8;
  BuildResult built;
  REQUIRE_MESSAGE(
      ensure_tileset(tmp.file("coarse.json"), options, tmp.file("set"), "", false, built, error),
      error);
  TileSet set;
  REQUIRE_MESSAGE(set.open(built.manifest, error), error);
  const TileSetManifest& m = set.manifest();
  // T105: the chain is taken from the heightfield's spacing, so the 8 and 16 m far levels, which
  // would hold nothing the finest does not, are not built: the finest and 32 to 256 m. On the
  // base this set had seven levels, a far one at 16 m beside the finest.
  REQUIRE(m.levels.size() == 5);
  CHECK(m.levels[0].spacing_mm == 16000);
  CHECK(m.levels[0].filter_mm == 0);
  for (u32 l = 1; l < m.levels.size(); ++l) {
    CHECK(m.levels[l].filter_mm == m.levels[l].spacing_mm);
    CHECK(m.levels[l].spacing_mm == 32000 << (l - 1));
  }
  REQUIRE(m.chain.size() == 4);
  CHECK(m.chain[0] == 32000);
  for (u32 a = 0; a < m.levels.size(); ++a)
    for (u32 b = a + 1; b < m.levels.size(); ++b)
      CHECK(m.levels[a].archive != m.levels[b].archive);

  // Every level whole, each against what the build computes: the finest the quantized source (the
  // edge held past it), a coarser one the box filter. Each level's tiles are read from its own
  // archive, so every tile of the set is one read.
  const Grid g = grid_of(field, options);
  u32 differ = 0;
  for (const TileSetLevel& level : m.levels) {
    const i64 i0 = level.index_min[0];
    const i64 j0 = level.index_min[1];
    const u32 nx = static_cast<u32>(level.index_max[0] - i0 + 1);
    const u32 nz = static_cast<u32>(level.index_max[1] - j0 + 1);
    Vector<f32> h(nx * nz);
    REQUIRE(set.source().filtered(0.0, level.spacing_mm, level.filter_mm, static_cast<i32>(i0),
                                  static_cast<i32>(j0), nx, nz,
                                  std::span<f32>(h.data(), h.size())));
    const i64 r = level.spacing_mm / m.spacing_mm;
    for (u32 z = 0; z < nz; ++z)
      for (u32 x = 0; x < nx; ++x) {
        const i32 want = r == 1 ? g.at_world(i0 + x, j0 + z) : direct_filter(g, r, i0 + x, j0 + z);
        differ += h[z * nx + x] == metres(want) ? 0u : 1u;
      }
  }
  CHECK(differ == 0);
  CHECK(set.failures() == 0);
  CHECK(set.reads() == built.tiles);

  // The renderer still asks its default chain's 8 and 16 m filters: the set answers both from the
  // finest, as it answers those spacings unfiltered, point for point.
  CHECK(set.has_filter(8000));
  CHECK(set.has_filter(16000));
  CHECK_FALSE(set.has_filter(48000));
  for (const i64 spacing : {i64{8000}, i64{16000}}) {
    CAPTURE(spacing);
    constexpr u32 n = 40;
    Vector<f32> filtered(n * n), plain(n * n);
    REQUIRE(set.source().filtered(0.0, spacing, spacing, -20, -12, n, n,
                                  std::span<f32>(filtered.data(), filtered.size())));
    REQUIRE(set.source().heights(0.0, spacing, -20, -12, n, n,
                                 std::span<f32>(plain.data(), plain.size())));
    u32 same = 0;
    for (u32 k = 0; k < n * n; ++k)
      same += filtered[k] == plain[k] ? 1u : 0u;
    CHECK(same == n * n);
  }
  CHECK(set.failures() == 0);
}

TEST_CASE("tileset: the box filter is the surface's mean over each point's own cell") {
  // A plane's mean over any square is the plane at the square's centre: every chain level of a
  // tilted plane is the plane at its points, exactly (the heights are whole millimetres apart).
  test::TempDir tmp{"engine_tileset_plane"};
  Heightfield plane = synth_heightfield(SynthKind::flat, 65, 1000);
  for (u32 j = 0; j < 65; ++j)
    for (u32 i = 0; i < 65; ++i)
      plane.data[j * 65 + i] = 0.003f * static_cast<f32>(i) + 0.005f * static_cast<f32>(j);
  std::string error;
  REQUIRE_MESSAGE(write_heightfield(tmp.file("plane.json"), plane, error), error);
  BuildOptions o;
  o.cells = 8;
  o.ring_spacing_mm = 2000;
  o.far_ratio = 2;
  o.far_levels = 2;
  BuildResult built;
  REQUIRE_MESSAGE(
      ensure_tileset(tmp.file("plane.json"), o, tmp.file("set"), "", false, built, error), error);
  TileSet set;
  REQUIRE_MESSAGE(set.open(built.manifest, error), error);
  const Grid g = grid_of(plane, o);
  for (const i64 spacing : {i64{4000}, i64{8000}}) {
    CAPTURE(spacing);
    const i64 r = spacing / 1000;
    // Inside the data, where the square does not reach past its edge.
    for (i64 J = 1; J < 64 / r; ++J) {
      for (i64 I = 1; I < 64 / r; ++I) {
        f32 h = 0.0f;
        REQUIRE(set.source().filtered(0.0, spacing, spacing, static_cast<i32>(I),
                                      static_cast<i32>(J), 1, 1, std::span<f32>(&h, 1)));
        CHECK(h == metres(3.0 * static_cast<f64>(I * r) + 5.0 * static_cast<f64>(J * r)));
        CHECK(h == metres(direct_filter(g, r, I, J)));
      }
    }
  }
  // And a cliff is smeared over the cell: the steps' terraces at 4 m are between their heights.
  Heightfield steps = synth_heightfield(SynthKind::steps, 65, 1000);
  REQUIRE_MESSAGE(write_heightfield(tmp.file("steps.json"), steps, error), error);
  REQUIRE_MESSAGE(
      ensure_tileset(tmp.file("steps.json"), o, tmp.file("steps"), "", false, built, error), error);
  TileSet terraces;
  REQUIRE_MESSAGE(terraces.open(built.manifest, error), error);
  const Grid gs = grid_of(steps, o);
  u32 between = 0;
  for (i64 I = 0; I <= 16; ++I) {
    f32 h = 0.0f;
    REQUIRE(terraces.source().filtered(0.0, 4000, 4000, static_cast<i32>(I), 8, 1, 1,
                                       std::span<f32>(&h, 1)));
    CHECK(h == metres(direct_filter(gs, 4, I, 8)));
    between += std::fmod(h, 2.0f) != 0.0f ? 1u : 0u;
  }
  CHECK(between > 0);
}

TEST_CASE(
    "tileset: a filter the set was not built with is refused, and a point between is its "
    "surface") {
  SmallSet s;
  TileSet set;
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  const scene_gen::TileSource source = set.source();
  CHECK_FALSE(source.moves());
  f32 h[4] = {};
  CHECK_FALSE(source.filtered(0.0, 3000, 3000, 0, 0, 2, 2, std::span<f32>(h, 4)));
  CHECK_FALSE(source.filtered(0.0, 8000, 8000, 0, 0, 2, 2, std::span<f32>(h, 4)));
  CHECK_FALSE(source.filtered(0.0, 2000, 1000, 0, 0, 2, 2, std::span<f32>(h, 4)));
  CHECK(source.filtered(0.0, 2000, 2000, 0, 0, 2, 2, std::span<f32>(h, 4)));
  CHECK(set.has_filter(4000));
  // At or below the finest's 50 cm a filter is the finest's surface (T105); between the chain's
  // levels it is not one the set holds.
  CHECK(set.has_filter(500));
  CHECK(set.has_filter(250));
  CHECK_FALSE(set.has_filter(3000));

  // At 25 cm, finer than the set: its bilinear surface, which is the finest's own points at every
  // other one and their mean between two.
  const Grid g = grid_of(s.field, s.options);
  Vector<f32> fine(9 * 9);
  REQUIRE(source.heights(0.0, 250, 0, 0, 9, 9, std::span<f32>(fine.data(), fine.size())));
  for (u32 z = 0; z < 9; z += 2)
    for (u32 x = 0; x < 9; x += 2)
      CHECK(fine[z * 9 + x] == metres(g.at_world(x / 2, z / 2)));
  CHECK(fine[1] == metres((static_cast<f64>(g.at_world(0, 0)) + g.at_world(1, 0)) * 0.5));
  // At 1.5 m, a multiple of the finest: every third of its points.
  Vector<f32> coarse(4 * 4);
  REQUIRE(source.heights(0.0, 1500, -2, -2, 4, 4, std::span<f32>(coarse.data(), coarse.size())));
  for (u32 z = 0; z < 4; ++z)
    for (u32 x = 0; x < 4; ++x)
      CHECK(coarse[z * 4 + x] == metres(g.at_world((i64{x} - 2) * 3, (i64{z} - 2) * 3)));

  // `height(x, z)`: at a tile's corner the point, at a cell's centre the four's mean, past the
  // data the edge's.
  const i64 x0 = -24000;
  const i64 z0 = -16000;
  for (const i64 k : {i64{0}, i64{16}, i64{48}, i64{96}}) {
    CAPTURE(k);
    CHECK(set.height_mm(x0 + k * 500, z0 + k * 500) == metres(g.at_world(-48 + k, -32 + k)));
  }
  for (const i64 k : {i64{3}, i64{40}, i64{95}}) {
    const f64 mean =
        (static_cast<f64>(g.at_world(-48 + k, -32 + k)) + g.at_world(-48 + k + 1, -32 + k) +
         g.at_world(-48 + k, -32 + k + 1) + g.at_world(-48 + k + 1, -32 + k + 1)) /
        4.0;
    CHECK(set.height_mm(x0 + k * 500 + 250, z0 + k * 500 + 250) == metres(mean));
  }
  CHECK(set.height_mm(x0 - 100000, z0 + 3000) == metres(g.at_world(-48, -32 + 6)));
  CHECK(set.height_mm(x0 + 900000, z0 + 900000) == metres(g.at_world(48, 64)));
}

TEST_CASE("tileset: a second build is a hit, and another source or option is not") {
  test::TempDir tmp{"engine_tileset_cache"};
  const Heightfield field = synth_heightfield(SynthKind::ridge, 33, 1000, 1);
  std::string error;
  REQUIRE_MESSAGE(write_heightfield(tmp.file("ridge.json"), field, error), error);
  BuildOptions o;
  o.cells = 8;
  o.far_levels = 2;
  const std::string ddc = tmp.file("ddc");
  BuildResult first;
  REQUIRE_MESSAGE(ensure_tileset(tmp.file("ridge.json"), o, "", ddc, false, first, error), error);
  CHECK_FALSE(first.hit);
  CHECK(first.manifest == io::join_path(tileset_cache_dir(ddc, first.key), "manifest.json"));
  BuildResult second;
  REQUIRE_MESSAGE(ensure_tileset(tmp.file("ridge.json"), o, "", ddc, false, second, error), error);
  CHECK(second.hit);
  CHECK(second.key == first.key);
  CHECK(second.tiles == first.tiles);
  CHECK(second.hash == first.hash);
  BuildResult forced;
  REQUIRE_MESSAGE(ensure_tileset(tmp.file("ridge.json"), o, "", ddc, true, forced, error), error);
  CHECK_FALSE(forced.hit);
  CHECK(forced.hash == first.hash);
  // Another option is another key; another grid another source hash.
  BuildOptions scaled = o;
  scaled.vertical_scale = 2.0;
  BuildResult other;
  REQUIRE_MESSAGE(ensure_tileset(tmp.file("ridge.json"), scaled, "", ddc, false, other, error),
                  error);
  CHECK_FALSE(other.hit);
  CHECK(other.key != first.key);
  Heightfield changed = field;
  changed.data[100] += 0.5f;
  REQUIRE_MESSAGE(write_heightfield(tmp.file("ridge.json"), changed, error), error);
  BuildResult moved;
  REQUIRE_MESSAGE(ensure_tileset(tmp.file("ridge.json"), o, "", ddc, false, moved, error), error);
  CHECK_FALSE(moved.hit);
  CHECK(moved.key != first.key);
  // A far level the heightfield's points cannot box-filter onto is refused at the build.
  BuildOptions odd = o;
  odd.ring_spacing_mm = 1500;
  odd.far_ratio = 1;
  CHECK_FALSE(ensure_tileset(tmp.file("ridge.json"), odd, "", ddc, false, other, error));
  CHECK(error.find("twice the heightfield's spacing") != std::string::npos);
}

// T126: a hit is the header's alone. The grid behind it is not read — here it is not even the grid
// any more — and a build, which must read it, still refuses a grid its header's hash does not name.
// T128: a hit does check the grid's size, a stat and no read, so a grid truncated or gone behind an
// intact header is refused rather than served from the cache; one of the right size whose bytes
// changed is still a hit (its bytes are the build's to hash).
TEST_CASE("tileset: a hit reads the header and not the grid, and checks the grid's size") {
  test::TempDir tmp{"engine_tileset_header_hit"};
  const Heightfield field = synth_heightfield(SynthKind::ridge, 33, 1000, 1);
  std::string error;
  REQUIRE_MESSAGE(write_heightfield(tmp.file("ridge.json"), field, error), error);
  BuildOptions o;
  o.cells = 8;
  o.far_levels = 2;
  const std::string ddc = tmp.file("ddc");
  BuildResult first;
  REQUIRE_MESSAGE(ensure_tileset(tmp.file("ridge.json"), o, "", ddc, false, first, error), error);
  CHECK_FALSE(first.hit);
  // The grid replaced by other bytes of its length: a hit, and a build refuses them by their hash.
  REQUIRE(io::write_file(tmp.file("ridge.f32"), std::string(33u * 33u * 4u, '\x7f')) ==
          io::Status::Ok);
  BuildResult second;
  REQUIRE_MESSAGE(ensure_tileset(tmp.file("ridge.json"), o, "", ddc, false, second, error), error);
  CHECK(second.hit);
  CHECK(second.key == first.key);
  CHECK(second.hash == first.hash);
  BuildResult forced;
  CHECK_FALSE(ensure_tileset(tmp.file("ridge.json"), o, "", ddc, true, forced, error));
  CHECK(error.find("do not hash to data_hash") != std::string::npos);
  // Bytes of another length: refused by the hit itself, with the sizes, and by a build.
  REQUIRE(io::write_file(tmp.file("ridge.f32"), std::string("not a grid")) == io::Status::Ok);
  CHECK_FALSE(ensure_tileset(tmp.file("ridge.json"), o, "", ddc, false, second, error));
  CHECK(error.find("is 10 bytes, not 4356") != std::string::npos);
  CHECK_FALSE(ensure_tileset(tmp.file("ridge.json"), o, "", ddc, true, forced, error));
  CHECK(error.find("its grid is") != std::string::npos);
  // With no grid at all: refused by the hit, named missing, and by a build.
  REQUIRE(io::remove_file(tmp.file("ridge.f32")) == io::Status::Ok);
  CHECK_FALSE(ensure_tileset(tmp.file("ridge.json"), o, "", ddc, false, second, error));
  CHECK(error.find("is missing") != std::string::npos);
  CHECK_FALSE(ensure_tileset(tmp.file("ridge.json"), o, "", ddc, true, forced, error));
}

TEST_CASE("tileset: the tiles ground provider, through the registry") {
  SmallSet s;
  const scene_gen::GeneratorRegistry& registry = scene_gen::GeneratorRegistry::global();
  const scene_gen::GroundProviderDesc* desc = registry.find_ground("tiles");
  REQUIRE(desc != nullptr);
  CHECK(desc->flags == scene_gen::k_ground_millimetres);
  scene::Terrain entry;
  entry.provider = "tiles";
  entry.tiles = scene::TerrainTileSet{};
  entry.tiles->manifest = "set/manifest.json";
  scene_gen::Context context;
  const std::string dir = s.tmp.path();
  context.dir = dir;
  scene_gen::GroundProvider ground;
  std::string error;
  REQUIRE_MESSAGE(desc->make(entry, context, ground, &error), error);
  CHECK_FALSE(ground.moves());
  CHECK_FALSE(ground.has_rings());
  CHECK_FALSE(ground.has_tiles());
  f32 wx = 0.0f;
  f32 wz = 0.0f;
  CHECK_FALSE(ground.wind(0.0, wx, wz));
  const TileSet* set = tile_set_of(ground);
  REQUIRE(set != nullptr);
  const Grid g = grid_of(s.field, s.options);
  // The provider's every point entry is the set's surface, at any time.
  CHECK(ground.height(-24.0f, -16.0f) == metres(g.at_world(-48, -32)));
  CHECK(ground.height_mm(1e9, -24000, -16000) == metres(g.at_world(-48, -32)));
  CHECK(ground.surface_mm(-23750, -15750) == set->height_mm(-23750, -15750));
  CHECK(ground.floor_mm(-23750, -15750) == set->height_mm(-23750, -15750));
  CHECK(ground.view().surface_mm(-20000, -10000) ==
        static_cast<f64>(set->height_mm(-20000, -10000)));
  // Its native tile source retains the set's filtering and refusal contract.
  const scene_gen::TileSource through = ground.tiles();
  Vector<f32> a(24 * 24);
  Vector<f32> b(24 * 24);
  REQUIRE(through.filtered(5.0, 2000, 2000, -15, -11, 24, 24, std::span<f32>(a.data(), a.size())));
  REQUIRE(set->source().filtered(0.0, 2000, 2000, -15, -11, 24, 24,
                                 std::span<f32>(b.data(), b.size())));
  CHECK(std::equal(a.begin(), a.end(), b.begin()));
  REQUIRE(through.heights(5.0, 500, -50, -40, 24, 24, std::span<f32>(a.data(), a.size())));
  for (u32 z = 0; z < 24; ++z)
    for (u32 x = 0; x < 24; ++x)
      CHECK(a[z * 24 + x] == metres(g.at_world(-50 + i64{x}, -40 + i64{z})));
  CHECK_FALSE(through.filtered(0.0, 3000, 3000, 0, 0, 2, 2, std::span<f32>(a.data(), 4)));
  CHECK_FALSE(set->source().filtered(0.0, 3000, 3000, 0, 0, 2, 2, std::span<f32>(a.data(), 4)));

  // The refusals, each a sentence.
  scene::Terrain none;
  none.provider = "tiles";
  CHECK_FALSE(desc->make(none, context, ground, &error));
  CHECK(error.find("no \"tiles\" block") != std::string::npos);
  scene::Terrain ridged = entry;
  ridged.ridges.push_back(scene::Ridge{});
  CHECK_FALSE(desc->make(ridged, context, ground, &error));
  CHECK(error.find("ridges") != std::string::npos);
  scene::Terrain missing = entry;
  missing.tiles->manifest = "nowhere/manifest.json";
  CHECK_FALSE(desc->make(missing, context, ground, &error));
  CHECK(error.find("could not open its set") != std::string::npos);
}

TEST_CASE("tileset: residency is bounded across travel, eviction, return and concurrent reads") {
  SmallSet s;
  const u64 tile_bytes = u64{s.options.cells + 3} * (s.options.cells + 3) * sizeof(i32);
  TileSet set(tile_bytes * 2);
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  const Grid expected = grid_of(s.field, s.options);
  const auto ask = [&](i32 x, i32 z) {
    f32 h = 0.0f;
    REQUIRE(set.source().heights(1e9, 500, x, z, 1, 1, std::span<f32>(&h, 1)));
    CHECK(h == metres(expected.at_world(x, z)));
    CHECK(set.cache_stats().resident_bytes <= tile_bytes * 2);
    CHECK(set.cache_stats().tiles <= 2);
  };
  for (i32 x = -48; x <= 48; x += 8)
    ask(x, 0);
  for (i32 x = 48; x >= -48; x -= 8)
    ask(x, 0);
  ask(-100000, 100000);  // finite edge holding on a distant teleport
  ask(0, 0);
  CHECK(set.cache_stats().evictions > 0);
  CHECK(set.failures() == 0);
  // Several jobs use the same source while its two slots are continually replaced.
  std::thread a([&] {
    for (i32 i = 0; i < 100; ++i)
      ask(-48 + i % 96, -16);
  });
  std::thread b([&] {
    for (i32 i = 0; i < 100; ++i)
      ask(48 - i % 96, 32);
  });
  a.join();
  b.join();
}

TEST_CASE("tileset: missing or corrupt tile data is refused, never zero ground") {
  SmallSet s;
  // The source covers (0,0); use a fresh reader so an earlier cached copy cannot mask damage. The
  // archive's layout is the page's (tileset.md, "The archive"): a 64-byte header with the count at
  // byte 12 and the table's offset at byte 24, the records back to back in order of z then x, and
  // the table of 24-byte entries at the end.
  const std::string file = io::join_path(io::parent_path(s.built.manifest), level_archive(500, 0));
  std::string original;
  REQUIRE(io::read_file(file, original) == io::Status::Ok);
  TileSetLevel finest;
  {
    TileSet probe;
    REQUIRE_MESSAGE(probe.open(s.built.manifest, s.error), s.error);
    finest = probe.manifest().levels[0];
  }
  const u32 ntx = static_cast<u32>(finest.tile_max[0] - finest.tile_min[0] + 1);
  const u32 index =
      static_cast<u32>(0 - finest.tile_min[1]) * ntx + static_cast<u32>(0 - finest.tile_min[0]);
  const u64 record = 32 + u64{s.options.cells + 3} * (s.options.cells + 3) * 4;
  u32 count = 0;
  u64 toc = 0;
  std::memcpy(&count, original.data() + 12, 4);
  std::memcpy(&toc, original.data() + 24, 8);
  REQUIRE(count == finest.tiles);
  for (const bool corrupt : {false, true}) {
    std::string damaged = original;
    if (corrupt) {
      // The record's header overwritten: it no longer says it is tile (0, 0).
      std::memset(damaged.data() + 64 + index * record, 0x5A, 32);
    } else {
      // The table's entry gone: the archive no longer holds tile (0, 0).
      damaged.erase(static_cast<usize>(toc + u64{index} * 24), 24);
      const u32 fewer = count - 1;
      std::memcpy(damaged.data() + 12, &fewer, 4);
    }
    REQUIRE(io::write_file(file, damaged) == io::Status::Ok);
    f32 h = 123.0f;
    {
      TileSet set;
      REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
      CHECK_FALSE(set.source().heights(0, 500, 0, 0, 1, 1, std::span<f32>(&h, 1)));
      CHECK(set.failures() > 0);
      CHECK(std::isnan(set.height_mm(0, 0)));
    }
    // Repaired, the archive answers a reader opened after it (the table is read at open; on
    // Windows a reader holding the archive open keeps a build from replacing it, tileset.md).
    REQUIRE(io::write_file(file, original) == io::Status::Ok);
    TileSet again;
    REQUIRE_MESSAGE(again.open(s.built.manifest, s.error), s.error);
    CHECK(again.source().heights(0, 500, 0, 0, 1, 1, std::span<f32>(&h, 1)));
    CHECK(again.failures() == 0);
  }
}

TEST_CASE("tileset: a fixed footprint reads the same bounded data as source extent grows") {
  for (const u32 side : {129u, 257u, 513u}) {
    const test::TempDir tmp("tileset_extent");
    const auto field = synth_heightfield(SynthKind::ridge, side, 500, 9);
    BuildOptions options;
    options.cells = 16;
    options.far_levels = 0;
    std::string error;
    REQUIRE(write_heightfield(tmp.file("field.json"), field, error));
    BuildResult built;
    REQUIRE(
        ensure_tileset(tmp.file("field.json"), options, tmp.file("set"), "", false, built, error));
    const u64 payload = 19u * 19u * sizeof(i32);
    TileSet set(payload * 4);
    REQUIRE(set.open(built.manifest, error));
    CHECK(set.reads() == 0);
    CHECK(set.cache_stats().resident_bytes == 0);
    Vector<f32> heights(17 * 17);
    REQUIRE(set.source().heights(0, 500, 24, 24, 17, 17,
                                 std::span<f32>(heights.data(), heights.size())));
    const Grid grid = grid_of(field, options);
    for (u32 z = 0; z < 17; ++z)
      for (u32 x = 0; x < 17; ++x)
        CHECK(heights[z * 17 + x] == metres(grid.at_world(24 + x, 24 + z)));
    CHECK(set.reads() == 4);
    CHECK(set.cache_stats().resident_bytes == payload * 4);
    CHECK(set.cache_stats().evictions == 0);
    MESSAGE(side << " source points a side: " << set.reads() << " reads, "
                 << set.cache_stats().resident_bytes << " resident payload bytes for 289 samples");
  }
}

TEST_CASE("tileset: the host's derived-data root is the provider's, over the block's") {
  // T90 (tileset.md, the provider's section): `Context::ddc` before the block's `ddc`, as
  // `resolve_tile_set` takes a root it is handed first. Before, the provider passed none on.
  test::TempDir tmp{"engine_tileset_provider_root"};
  const Heightfield field = synth_heightfield(SynthKind::basin, 17, 1000);
  std::string error;
  REQUIRE_MESSAGE(write_heightfield(tmp.file("bowl.json"), field, error), error);
  scene::Terrain entry;
  entry.provider = "tiles";
  entry.tiles = scene::TerrainTileSet{};
  entry.tiles->heightfield = "bowl.json";
  entry.tiles->ddc = "block";
  entry.tiles->cells = 8;
  entry.tiles->far_levels = 1;
  scene_gen::Context context;
  const std::string dir = tmp.path();
  const std::string root = tmp.file("host");
  context.dir = dir;
  context.ddc = root;
  const scene_gen::GroundProviderDesc* desc =
      scene_gen::GeneratorRegistry::global().find_ground("tiles");
  REQUIRE(desc != nullptr);
  scene_gen::GroundProvider ground;
  REQUIRE_MESSAGE(desc->make(entry, context, ground, &error), error);
  CHECK(io::exists(io::join_path(root, "tilesets")));
  CHECK_FALSE(io::exists(tmp.file("block")));
}

TEST_CASE("tileset: a terrain naming a heightfield builds its set through the cache on a miss") {
  test::TempDir tmp{"engine_tileset_provider_build"};
  const Heightfield field = synth_heightfield(SynthKind::basin, 49, 1000);
  std::string error;
  REQUIRE_MESSAGE(write_heightfield(tmp.file("bowl.json"), field, error), error);
  scene::Terrain entry;
  entry.provider = "tiles";
  entry.tiles = scene::TerrainTileSet{};
  entry.tiles->heightfield = "bowl.json";
  entry.tiles->ddc = "ddc";
  entry.tiles->cells = 16;
  entry.tiles->far_levels = 2;
  entry.tiles->origin = WorldPos{100.0, 2.5, -48.0};
  entry.tiles->vertical_scale = 0.5f;
  scene_gen::Context context;
  const std::string dir = tmp.path();
  context.dir = dir;
  const scene_gen::GroundProviderDesc* desc =
      scene_gen::GeneratorRegistry::global().find_ground("tiles");
  REQUIRE(desc != nullptr);
  scene_gen::GroundProvider ground;
  REQUIRE_MESSAGE(desc->make(entry, context, ground, &error), error);
  // The build it made is the one the content step makes, keyed the same, and now a hit.
  BuildOptions o;
  o.cells = 16;
  o.far_levels = 2;
  o.vertical_scale = 0.5;
  o.offset_x_mm = 100000;
  o.offset_y_mm = 2500;
  o.offset_z_mm = -48000;
  BuildResult again;
  REQUIRE_MESSAGE(
      ensure_tileset(tmp.file("bowl.json"), o, "", tmp.file("ddc"), false, again, error), error);
  CHECK(again.hit);
  // The bowl's centre moved with the origin, half as deep, and lifted by its y.
  CHECK(ground.height(124.0f, -24.0f) == metres(-15000.0 * 0.5 + 2500.0));
  // An origin between the source's points is refused.
  entry.tiles->origin = WorldPos{100.5, 0.0, 0.0};
  CHECK_FALSE(desc->make(entry, context, ground, &error));
  CHECK(error.find("whole number of its spacings") != std::string::npos);
}

// **The reader never holds its lock across work** (tileset.md, "The reader's lock"): a point asked
// on one thread while another evaluates a long window is answered in about its own cost, not
// after the window. Before 2026-10-24 the window held the reader's one lock for its whole
// evaluation, and the point waited for all of it — which is what stalled a walker's tick behind
// the terrain's rebuild after a flight (docs/experiments/walk-stalls-2026-10-24.md).
TEST_CASE("tileset: a point is not held behind another thread's long window") {
  SmallSet s;
  TileSet set;
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  const Grid expected = grid_of(s.field, s.options);
  // A window between the finest points (7 mm, the bilinear surface): every point four lookups.
  constexpr u32 n = 1400;
  std::vector<f32> window(static_cast<usize>(n) * n);
  std::atomic<bool> started{false};
  std::atomic<i64> window_ns{0};
  std::thread worker([&] {
    started.store(true);
    const auto from = std::chrono::steady_clock::now();
    CHECK(set.source().heights(0.0, 7, -3000, -2000, n, n, std::span<f32>(window)));
    window_ns.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - from)
                        .count());
  });
  while (!started.load())
    std::this_thread::yield();
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  i64 slowest = 0;
  u32 asked = 0;
  while (window_ns.load() == 0 && asked < 200) {
    const i32 x = -40 + static_cast<i32>(asked % 80);
    const auto from = std::chrono::steady_clock::now();
    f32 h = 0.0f;
    REQUIRE(set.source().heights(0.0, 500, x, 8, 1, 1, std::span<f32>(&h, 1)));
    slowest = std::max<i64>(slowest, std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - from)
                                         .count());
    CHECK(h == metres(expected.at_world(x, 8)));
    ++asked;
  }
  worker.join();
  const f64 window_ms = static_cast<f64>(window_ns.load()) / 1.0e6;
  const f64 slowest_ms = static_cast<f64>(slowest) / 1.0e6;
  MESSAGE("a " << n << " x " << n << " window took " << window_ms << " ms; " << asked
               << " points asked beside it, the slowest " << slowest_ms << " ms");
  // The bound is generous for a shared machine and a debug build; held behind the window, the
  // slowest point took the window's own time.
  CHECK(slowest_ms < 50.0);
  if (window_ms > 200.0) CHECK(slowest_ms < window_ms / 4.0);
  CHECK(set.failures() == 0);
}

// **A tile is read once however many ask for it at once**: the first caller claims it and reads it
// outside the lock, and the others wait for that read rather than reading it again.
TEST_CASE("tileset: concurrent callers missing the same tiles read each once") {
  SmallSet s;
  TileSet set;
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  const Grid expected = grid_of(s.field, s.options);
  constexpr u32 n = 64;
  std::vector<std::thread> threads;
  std::atomic<u32> mismatches{0};
  for (u32 t = 0; t < 8; ++t) {
    threads.emplace_back([&] {
      std::vector<f32> out(static_cast<usize>(n) * n);
      if (!set.source().heights(0.0, 500, -32, -24, n, n, std::span<f32>(out))) {
        mismatches.fetch_add(1);
        return;
      }
      for (u32 z = 0; z < n; ++z)
        for (u32 x = 0; x < n; ++x)
          if (out[z * n + x] !=
              metres(expected.at_world(-32 + static_cast<i32>(x), -24 + static_cast<i32>(z))))
            mismatches.fetch_add(1);
    });
  }
  for (std::thread& t : threads)
    t.join();
  CHECK(mismatches.load() == 0);
  // 64 points from -32 on 16-cell tiles: four by five tiles reached, read once each.
  const TileSet::ReaderStats stats = set.reader_stats();
  CHECK(set.reads() == stats.misses);
  CHECK(set.reads() == set.cache_stats().tiles);
  CHECK(set.cache_stats().evictions == 0);
  // The window's misses went as batches (the first caller's claimed them all; the rest waited).
  CHECK(set.reads() == 20);
  CHECK(stats.batches >= 1);
  CHECK(stats.batch_tiles == stats.misses);
  MESSAGE(set.reads() << " tiles read for 8 callers in " << stats.batches << " batches of "
                      << stats.runs << " runs; " << stats.load_waits
                      << " waits for another's read, " << stats.hits << " hits");
}

// **A resident tile is read with no lock** (T128; tileset.md, "The reader's lock"): a point whose
// tiles are resident pins them through the cache's hints and lets them go with no lock, and its
// hit is counted in the thread's own shard. Before, every point took the lock twice — once to pin,
// once to let go — and raised one counter every thread shared: T125 measured the litter's whole
// read on a tile set slower on eight threads than on one (38 ms, 90 ms), and 5.1 ms with no lock.
TEST_CASE("tileset: a resident tile's points take no lock") {
  SmallSet s;
  TileSet set;
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  const Grid expected = grid_of(s.field, s.options);
  REQUIRE(set.prefetch_level(0) == set.manifest().levels[0].tiles);
  const TileSet::ReaderStats before = set.reader_stats();
  u32 differ = 0;
  u32 asked = 0;
  for (i64 z = -16000; z <= 32000; z += 1500)
    for (i64 x = -24000; x <= 24000; x += 1500) {
      differ +=
          set.point_mm(x, z) == static_cast<f64>(expected.at_world(x / 500, z / 500)) ? 0u : 1u;
      ++asked;
    }
  const TileSet::ReaderStats after = set.reader_stats();
  MESSAGE(asked << " points: " << after.locks - before.locks << " locks, "
                << after.hits - before.hits << " hits");
  CHECK(differ == 0);
  CHECK(after.locks == before.locks);
  CHECK(after.misses == before.misses);
  CHECK(after.hits - before.hits >= asked);
}

// **No lock, and still never a wrong height** (T128): eight threads ask points all over the set
// through a cache of six tiles, so tiles are reclaimed under readers' feet all the while — the
// compare-and-swap that reclaims an entry against the pins readers raise with no lock — and every
// answer is the one a reader alone gives, bit for bit, with no failed read.
TEST_CASE("tileset: points on many threads through a cache smaller than the set agree") {
  SmallSet s;
  TileSet reference;
  REQUIRE_MESSAGE(reference.open(s.built.manifest, s.error), s.error);
  const u64 payload = u64{s.options.cells + 3} * (s.options.cells + 3) * sizeof(i32);
  TileSet set(payload * 6);
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  constexpr u32 k_threads = 8;
  constexpr u32 k_points = 4000;
  // A scattered, seeded walk over the set and a little past it, at whole millimetres between the
  // finest's points: the same points every run.
  const auto point_of = [](u32 thread, u32 k, i64& x, i64& z) {
    const u64 h = hash_combine(hash_combine(k_hash_seed, thread), k);
    x = -26000 + static_cast<i64>(h % 52001);
    z = -18000 + static_cast<i64>((h >> 24) % 52001);
  };
  std::vector<std::thread> threads;
  std::atomic<u32> wrong{0};
  for (u32 t = 0; t < k_threads; ++t) {
    threads.emplace_back([&, t] {
      for (u32 k = 0; k < k_points; ++k) {
        i64 x = 0, z = 0;
        point_of(t, k, x, z);
        const f64 got = set.point_mm(x, z);
        const f64 want = reference.point_mm(x, z);
        if (std::memcmp(&got, &want, sizeof(f64)) != 0) wrong.fetch_add(1);
      }
    });
  }
  for (std::thread& t : threads)
    t.join();
  const TileSet::ReaderStats stats = set.reader_stats();
  const u64 asked = u64{k_threads} * k_points;
  MESSAGE(asked << " points on " << k_threads << " threads: " << stats.hits << " hits, "
                << stats.misses << " misses, " << set.cache_stats().evictions << " evictions, "
                << stats.locks << " locks");
  CHECK(wrong.load() == 0);
  CHECK(set.failures() == 0);
  CHECK(set.cache_stats().evictions > 0);
}

namespace {

u32 read_u32(const std::string& b, u64 at) {
  u32 v = 0;
  std::memcpy(&v, b.data() + at, 4);
  return v;
}
i32 read_i32(const std::string& b, u64 at) {
  i32 v = 0;
  std::memcpy(&v, b.data() + at, 4);
  return v;
}
u64 read_u64(const std::string& b, u64 at) {
  u64 v = 0;
  std::memcpy(&v, b.data() + at, 8);
  return v;
}

}  // namespace

// **A level is one archive** (tileset.md, "The archive"): its table lists every tile of the level
// in order of z then x, each record names its own tile, and the records hashed in the table's order
// are the manifest's level hash — the same bytes the build hashed, which before the archive were
// the tile files.
TEST_CASE("tileset: every level's archive holds its tiles' records in order, found by its table") {
  SmallSet s;
  TileSet set;
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  const u64 record = 32 + u64{s.options.cells + 3} * (s.options.cells + 3) * 4;
  for (const TileSetLevel& level : set.manifest().levels) {
    std::string file;
    REQUIRE(io::read_file(io::join_path(s.tmp.file("set"), level.archive), file) == io::Status::Ok);
    CHECK(std::memcmp(file.data(), "ETAR", 4) == 0);
    CHECK(std::memcmp(file.data() + 8, "ETIL", 4) == 0);
    const u32 count = read_u32(file, 12);
    const u64 toc = read_u64(file, 24);
    REQUIRE(count == level.tiles);
    u64 h = hash_combine(k_hash_seed, static_cast<u64>(level.spacing_mm));
    i32 tz = level.tile_min[1];
    i32 tx = level.tile_min[0];
    for (u32 i = 0; i < count; ++i) {
      const u64 entry = toc + u64{i} * 24;
      CHECK(read_i32(file, entry) == tx);
      CHECK(read_i32(file, entry + 4) == tz);
      const u64 offset = read_u64(file, entry + 8);
      CHECK(read_u32(file, entry + 16) == record);
      // The record's own header: "ETIL", record version 1, its cells, spacing and tile.
      CHECK(std::memcmp(file.data() + offset, "ETIL", 4) == 0);
      CHECK(read_u32(file, offset + 4) == 1);
      CHECK(read_i32(file, offset + 24) == tx);
      CHECK(read_i32(file, offset + 28) == tz);
      h = hash_combine(h, hash_bytes(file.data() + offset, record));
      if (++tx > level.tile_max[0]) {
        tx = level.tile_min[0];
        ++tz;
      }
    }
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h));
    CHECK_MESSAGE(std::string(hex) == level.hash, "level " << level.spacing_mm);
  }
}

// Hostile archives (T190, docs/experiments/fuzzing-design.md): a built level's archive with one
// field of its table rewritten by a function, so the fuzz harness can lift the bytes as a seed.
namespace hostile_archive {

// The archive's first entry moved to 2^64 - `record` + 64: `offset + record` wrapped to 64, inside
// the file, and the table was accepted naming a record 2^64 bytes away.
std::string first_offset_wraps(std::string file, u64 record) {
  const u64 toc = read_u64(file, 24);
  const u64 offset = ~u64{0} - record + 65;
  std::memcpy(file.data() + toc + 8, &offset, sizeof(offset));
  return file;
}

}  // namespace hostile_archive

TEST_CASE("tileset hostile: an archive entry whose offset wraps is refused at open") {
  SmallSet s;
  std::string path;
  {
    TileSet set;  // closed again before the archive is rewritten
    REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
    path = io::join_path(s.tmp.file("set"), set.manifest().levels[0].archive);
  }
  const u64 record = 32 + u64{s.options.cells + 3} * (s.options.cells + 3) * 4;
  std::string file;
  REQUIRE(io::read_file(path, file) == io::Status::Ok);
  REQUIRE(io::write_file(path, hostile_archive::first_offset_wraps(file, record)) ==
          io::Status::Ok);
  TileSet hostile;
  std::string error;
  CHECK_FALSE(hostile.open(s.built.manifest, error));
  CHECK(error.find("not sorted records within the file") != std::string::npos);
}

// Hostile (T194, fuzzing-design.md's fourth list): a manifest names its levels' archives, and the
// reader joined the name to the manifest's directory unchecked, so `../<name>` read a file outside
// the set. Before the mend the set below opened, reading the copy one directory up.
TEST_CASE("tileset hostile: a level's archive named outside the set is refused at open") {
  SmallSet s;
  std::string name;
  {
    TileSet set;
    REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
    name = set.manifest().levels[0].archive;
  }
  const std::string dir = s.tmp.file("set");
  std::string archive_bytes;
  REQUIRE(io::read_file(io::join_path(dir, name), archive_bytes) == io::Status::Ok);
  REQUIRE(io::write_file(s.tmp.file(name), archive_bytes) == io::Status::Ok);  // the outside copy
  std::string manifest;
  REQUIRE(io::read_file(s.built.manifest, manifest) == io::Status::Ok);
  const std::string quoted = "\"" + name + "\"";
  const usize at = manifest.find(quoted);
  REQUIRE(at != std::string::npos);
  for (const char* outside : {"../", "..\\\\"}) {
    CAPTURE(outside);
    std::string edited = manifest;
    edited.replace(at, quoted.size(), "\"" + std::string(outside) + name + "\"");
    REQUIRE(io::write_file(s.built.manifest, edited) == io::Status::Ok);
    TileSet hostile;
    std::string error;
    CHECK_FALSE(hostile.open(s.built.manifest, error));
    CHECK(error.find("names an archive that is not a file beside it") != std::string::npos);
  }
  REQUIRE(io::write_file(s.built.manifest, manifest) == io::Status::Ok);
  TileSet again;
  CHECK_MESSAGE(again.open(s.built.manifest, s.error), s.error);
}

// **The whole level at once** (tileset.md, "Reading a level"): read in file order in large runs,
// every tile once, and a window over all of it afterwards reads nothing; with a cache smaller than
// the level it reads what fits and evicts nothing it read.
TEST_CASE(
    "tileset: a whole level is read in order in large runs, and a window after it reads none") {
  SmallSet s;
  TileSet set;
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  const TileSetLevel& finest = set.manifest().levels[0];
  CHECK(set.prefetch_level(0) == finest.tiles);
  CHECK(set.prefetch_level(0) == 0);  // resident already
  const TileSet::ReaderStats stats = set.reader_stats();
  CHECK(stats.batches == 1);
  CHECK(stats.batch_tiles == finest.tiles);
  // 49 records of 1,476 bytes are one run of 72 KB under the 256 KiB run.
  CHECK(stats.runs == 1);
  const u32 nx = static_cast<u32>(finest.index_max[0] - finest.index_min[0] + 1);
  const u32 nz = static_cast<u32>(finest.index_max[1] - finest.index_min[1] + 1);
  Vector<f32> h(nx * nz);
  REQUIRE(set.source().heights(0.0, 500, static_cast<i32>(finest.index_min[0]),
                               static_cast<i32>(finest.index_min[1]), nx, nz,
                               std::span<f32>(h.data(), h.size())));
  CHECK(set.reads() == finest.tiles);
  CHECK(set.reader_stats().misses == finest.tiles);
  const Grid g = grid_of(s.field, s.options);
  u32 differ = 0;
  for (u32 z = 0; z < nz; ++z)
    for (u32 x = 0; x < nx; ++x)
      differ +=
          h[z * nx + x] == metres(g.at_world(finest.index_min[0] + x, finest.index_min[1] + z))
              ? 0u
              : 1u;
  CHECK(differ == 0);

  const u64 payload = u64{s.options.cells + 3} * (s.options.cells + 3) * sizeof(i32);
  TileSet small(payload * 10);
  REQUIRE_MESSAGE(small.open(s.built.manifest, s.error), s.error);
  CHECK(small.prefetch_level(0) == 10);
  CHECK(small.cache_stats().tiles == 10);
  CHECK(small.cache_stats().evictions == 0);
  // Ten tiles are the first row's seven and three of the second: a rectangle three by two over the
  // second and third rows' first three holds three resident, and reads the other three, evicting
  // the oldest.
  CHECK(small.prefetch(0, finest.tile_min[0], finest.tile_min[1] + 1, finest.tile_min[0] + 2,
                       finest.tile_min[1] + 2) == 3);
  CHECK(small.cache_stats().evictions == 3);
}

// **Every way of reading reads the same heights**: one record a read at depth one, small runs at
// depth eight, runs of a megabyte at depth 128, and the archive unbuffered through its staging
// ring — each a window over every level against the default reader, bit for bit, each tile read
// once. A file system that cannot read unbuffered (a container's overlay) is said and skipped.
TEST_CASE("tileset: every depth, run and unbuffered reading answers the same heights") {
  SmallSet s;
  TileSet reference;
  REQUIRE_MESSAGE(reference.open(s.built.manifest, s.error), s.error);
  struct Way {
    u32 depth;
    u64 run;
    bool unbuffered;
  };
  const Way ways[] = {
      {1, 0, false}, {8, 4096, false}, {128, 1u << 20, false}, {32, 64 * 1024, true}};
  for (const Way& way : ways) {
    TileSet::ReadOptions o;
    o.depth = way.depth;
    o.run_bytes = way.run;
    o.unbuffered = way.unbuffered;
    TileSet set(64ull * 1024 * 1024, o);
    std::string why;
    if (!set.open(s.built.manifest, why)) {
      REQUIRE(way.unbuffered);
      MESSAGE("unbuffered reads are not available here: " << why);
      continue;
    }
    u32 differ = 0;
    for (const TileSetLevel& level : set.manifest().levels) {
      const u32 nx = static_cast<u32>(level.index_max[0] - level.index_min[0] + 3);
      const u32 nz = static_cast<u32>(level.index_max[1] - level.index_min[1] + 3);
      Vector<f32> a(nx * nz), b(nx * nz);
      const i32 i0 = static_cast<i32>(level.index_min[0] - 1);
      const i32 j0 = static_cast<i32>(level.index_min[1] - 1);
      REQUIRE(set.source().filtered(0.0, level.spacing_mm, level.filter_mm, i0, j0, nx, nz,
                                    std::span<f32>(a.data(), a.size())));
      REQUIRE(reference.source().filtered(0.0, level.spacing_mm, level.filter_mm, i0, j0, nx, nz,
                                          std::span<f32>(b.data(), b.size())));
      for (u32 k = 0; k < a.size(); ++k)
        differ += a[k] == b[k] ? 0u : 1u;
    }
    const TileSet::ReaderStats stats = set.reader_stats();
    MESSAGE("depth " << way.depth << ", runs of " << way.run << " bytes"
                     << std::string(way.unbuffered ? ", unbuffered" : "") << ": " << set.reads()
                     << " tiles in " << stats.runs << " runs, " << stats.io_bytes
                     << " bytes, at most " << stats.most_in_flight << " in flight");
    CHECK(differ == 0);
    CHECK(set.failures() == 0);
    CHECK(set.reads() == s.built.tiles);
    CHECK(stats.most_in_flight <= way.depth);
  }
}

// Hostile (T194): an unbuffered read stages its sectors in a buffer whose length is a `u32`, and
// the length was cast down to it, so the smallest table past 4 GiB (178,956,971 entries of 24
// bytes) staged 4,104 bytes and read 4 GiB into them. A bounded stand-in, not run: the arithmetic
// of the cast, and the guard the read now asks first. A real table that large needs a 4 GiB file.
TEST_CASE("tileset hostile: an unbuffered read past 4 GiB is refused before it is staged") {
  const u64 entries = 178'956'971;
  const u64 table = entries * 24;
  CHECK(table > 0xFFFF'FFFFull);
  CHECK(static_cast<u32>(table + io::k_unbuffered_alignment) == 4'104u);  // the before
  CHECK_FALSE(tileset::archive::stage_fits(0, table));
  CHECK_FALSE(tileset::archive::stage_fits(4096, tileset::archive::k_max_staged_bytes));
  CHECK_FALSE(tileset::archive::stage_fits(~u64{0} - 10, 64));  // an offset whose end wraps
  CHECK(tileset::archive::stage_fits(4096, tileset::archive::k_max_staged_bytes - 4096));
  CHECK(tileset::archive::stage_fits(123, 2'076));
}

// Hostile (T198, fuzzing-design.md's fifth list): a manifest's `index_min` and `index_max` were not
// tied to its tiles, and a read finds a point's tile by casting its index over the cells to `i32`.
// `index_max` 2^40 on these 16-cell tiles cast to tile (i32)2^36 = 0, which the archive holds, and
// read its grid 2^40 values past its start (that arithmetic, never read). Before the mend the set
// below opened.
TEST_CASE("tileset hostile: a level's index window is its tiles'") {
  SmallSet s;
  CHECK(static_cast<i32>((i64{1} << 40) / 16) == 0);  // the tile the read cast to
  std::string manifest;
  REQUIRE(io::read_file(s.built.manifest, manifest) == io::Status::Ok);
  const usize key = manifest.find("\"index_max\"");
  REQUIRE(key != std::string::npos);
  const usize open = manifest.find('[', key);
  const usize comma = manifest.find(',', open);
  REQUIRE((open != std::string::npos && comma != std::string::npos));
  std::string edited = manifest;
  edited.replace(open + 1, comma - open - 1, "1099511627776");  // 2^40
  REQUIRE(io::write_file(s.built.manifest, edited) == io::Status::Ok);
  TileSet hostile;
  std::string error;
  CHECK_FALSE(hostile.open(s.built.manifest, error));
  CHECK(error.find("index window that is not its tiles'") != std::string::npos);
  REQUIRE(io::write_file(s.built.manifest, manifest) == io::Status::Ok);
  TileSet again;
  CHECK_MESSAGE(again.open(s.built.manifest, error), error);
}

// Hostile (T198): the far chain is `ring_spacing_mm * far_ratio * 2^k`, both held only from below,
// so a scene's ring of 2^50 mm at a ratio of 2^20 wrapped `i64` in the first product. Now a ring
// is at most 1 km and a ratio at most 128 (the renderer's own cap), and the 16th level of the
// largest chain is under 2^42 mm. Before the mend both hostile chains below were made.
TEST_CASE("tileset hostile: the far chain's parameters are bounded above") {
  BuildOptions o;
  Vector<i64> chain;
  o.ring_spacing_mm = i64{1} << 50;
  o.far_ratio = 1u << 20;
  CHECK_FALSE(chain_spacings(o, chain));
  o.ring_spacing_mm = 2000;
  o.far_ratio = 129;
  CHECK_FALSE(chain_spacings(o, chain));
  o.ring_spacing_mm = k_max_spacing_mm;
  o.far_ratio = 128;
  o.far_levels = 16;
  REQUIRE(chain_spacings(o, chain));
  REQUIRE(chain.size() == 16);
  CHECK(chain.back() == k_max_spacing_mm * 128 * (i64{1} << 15));
  CHECK(chain.back() < (i64{1} << 42));
}

// Hostile (T198): a heightfield's origin and the offset a build moves it by were unbounded, so
// `origin + (width - 1) * spacing` and the level windows wrapped `i64`; a scene's origin reached
// `nearest_mm`, whose floor cast to `i64` is undefined past 9.2 x 10^15 m. Each is held within
// 10^9 m. Before the mend the field below quantized and the provider made its ground.
TEST_CASE("tileset hostile: an origin past 10^9 m is refused") {
  BuildOptions o;
  Vector<i32> mm;
  std::string error;
  const Heightfield far = synth_heightfield(SynthKind::basin, 9, 500, 0, i64{500} << 52, 0);
  CHECK_FALSE(quantize_heights(far, o, mm, error));
  CHECK(error.find("within 10^9 m") != std::string::npos);
  test::TempDir tmp{"engine_tileset_far_origin"};
  const Heightfield field = synth_heightfield(SynthKind::basin, 49, 1000);
  REQUIRE_MESSAGE(write_heightfield(tmp.file("bowl.json"), field, error), error);
  o.cells = 16;
  o.far_levels = 2;
  o.offset_x_mm = k_max_origin_mm + 1000;
  BuildResult built;
  CHECK_FALSE(ensure_tileset(tmp.file("bowl.json"), o, "", tmp.file("ddc"), false, built, error));
  CHECK(error.find("within 10^9 m") != std::string::npos);
  scene::Terrain entry;
  entry.provider = "tiles";
  entry.tiles = scene::TerrainTileSet{};
  entry.tiles->heightfield = "bowl.json";
  entry.tiles->ddc = "ddc";
  entry.tiles->cells = 16;
  entry.tiles->far_levels = 2;
  entry.tiles->origin = WorldPos{2.0e9, 0.0, 0.0};
  scene_gen::Context context;
  const std::string dir = tmp.path();
  context.dir = dir;
  const scene_gen::GroundProviderDesc* desc =
      scene_gen::GeneratorRegistry::global().find_ground("tiles");
  REQUIRE(desc != nullptr);
  scene_gen::GroundProvider ground;
  CHECK_FALSE(desc->make(entry, context, ground, &error));
  CHECK(error.find("10^9 m") != std::string::npos);
}

// ---- reading ahead off the asking thread (W235; tileset.md, "Reading ahead of a walker") -------

namespace {

// A seeded ridge 513 points a side at 1 m round the origin, in tiles of 16 cells (32 by 32 of
// them), with the renderer's default chain: its first far level, 8 m, is the stand-in.
struct WalkSet {
  test::TempDir tmp{"engine_tileset_walk"};
  Heightfield field = synth_heightfield(SynthKind::ridge, 513, 1000, 3, -256000, -256000);
  BuildOptions options;
  BuildResult built;
  std::string error;
  WalkSet() {
    options.cells = 16;
    REQUIRE_MESSAGE(write_heightfield(tmp.file("ridge.json"), field, error), error);
    REQUIRE_MESSAGE(
        ensure_tileset(tmp.file("ridge.json"), options, tmp.file("set"), "", false, built, error),
        error);
  }
};
// A cache of 128 tiles of 16 cells: smaller than the set, so the far windows below evict.
constexpr u64 k_walk_cache = 128ull * 19 * 19 * sizeof(i32);

struct Walked {
  u64 reads = 0;   // tiles read from disk on the walking thread
  u64 unread = 0;  // refused under `ResidentOnly` on it
  u32 most_held = 0;
  u64 ahead_reads = 0;
  u32 standin_tiles = 0;  // nothing asks `point_mm_seen`: none
};

// A point walked 400 m east along z = 3 m, 40 cm a tick and 8 ticks a frame, through a cold reader,
// while another thread (the terrain's workers' stand-in) reads a window of 8 far tiles each frame
// round the set; with `ahead`, a region of 40 m round the walker posted at each frame's start and
// the frame's time given to the read-ahead thread at its end (`settle`).
Walked walk_cold(const WalkSet& s, bool ahead) {
  TileSet set(k_walk_cache);
  std::string error;
  REQUIRE_MESSAGE(set.open(s.built.manifest, error), error);
  i64 x = -200000;
  const i64 z = 3000;
  if (ahead) {
    set.hold(0, x, z, 40000);
    set.settle();
  }
  const TileSet::ReaderStats before = TileSet::thread_reader_stats();
  Walked out;
  for (u32 frame = 0; frame < 125; ++frame) {
    if (ahead) set.hold(0, x, z, 40000);
    for (u32 tick = 0; tick < 8; ++tick) {
      CHECK(std::isfinite(set.point_mm(x, z)));
      x += 400;
    }
    const i32 i0 = -256 + static_cast<i32>((frame * 64) % 512);
    std::thread far([&set, i0] {
      std::vector<f32> heights(64 * 32);
      CHECK(set.heights(1000, 0, i0, 160, 64, 32, 0, scene_gen::window_blocks(64, 32),
                        std::span<f32>(heights.data(), heights.size())));
    });
    far.join();
    if (ahead) set.settle();
    out.most_held = std::max(out.most_held, set.hold_stats().tiles);
  }
  const TileSet::ReaderStats after = TileSet::thread_reader_stats();
  out.reads = after.misses - before.misses;
  out.unread = after.unread - before.unread;
  out.ahead_reads = set.hold_stats().reads;
  out.standin_tiles = set.hold_stats().standin_tiles;
  return out;
}

}  // namespace

// **The walker's own reads, by count** (W235): walked into ground a cold reader has not read, the
// asking thread reads every tile it crosses and rereads what the far windows evicted; with the
// region round it read ahead and pinned, it reads none (the read-ahead thread does), and what it
// pins is bounded by the slot's side.
TEST_CASE("tileset: a walk read ahead leaves its asking thread nothing to read") {
  WalkSet s;
  const Walked base = walk_cold(s, false);
  const Walked ahead = walk_cold(s, true);
  MESSAGE("asking thread's reads: "
          << base.reads << " without the read-ahead, " << ahead.reads << " with it ("
          << ahead.ahead_reads << " on its thread, at most " << ahead.most_held << " tiles held)");
  CHECK(base.reads > 0);
  CHECK(ahead.reads == 0);
  CHECK(ahead.unread == 0);
  CHECK(ahead.ahead_reads > 0);
  CHECK(ahead.most_held > 0);
  CHECK(ahead.most_held <= TileSet::k_hold_side * TileSet::k_hold_side);
  CHECK(ahead.standin_tiles == 0);
}

// **A point for what is only seen** (W235; tileset.md, "What may be answered approximately"):
// nothing before the read-ahead has run, the stand-in level's bilinear surface wherever the finest
// is not resident (to the bit the 8 m level's points interpolated here), the exact surface once a
// region holds it, and never a read on the asking thread. Its error against the exact surface is
// printed, not held: it is the ground's, and the page says what it was here.
TEST_CASE("tileset: a point for what is only seen is exact, the stand-in, or nothing, never read") {
  WalkSet s;
  // Twice the walk's cache: a quarter of it holds the stand-in's 36 tiles.
  TileSet set(2 * k_walk_cache);
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  TileSet exact;
  REQUIRE_MESSAGE(exact.open(s.built.manifest, s.error), s.error);
  f64 h = 0.0;
  CHECK(set.point_mm_seen(0, 0, h) == TileSet::Seen::none);
  CHECK(std::isnan(h));
  set.hold(0, -250000, -250000, 0);
  set.settle();
  const TileSet::HoldStats held = set.hold_stats();
  CHECK(held.standin_spacing_mm == 8000);
  CHECK(held.standin_tiles > 0);
  CHECK(held.bytes == u64{held.tiles + held.standin_tiles} * 19 * 19 * sizeof(i32));
  u32 asked = 0;
  u32 standins = 0;
  u32 differ = 0;
  f64 worst = 0.0;
  f64 squares = 0.0;
  for (i64 z = -100000; z <= 200000; z += 3700) {
    for (i64 x = -100000; x <= 200000; x += 3700) {
      ++asked;
      if (set.point_mm_seen(x, z, h) != TileSet::Seen::standin) continue;
      ++standins;
      // The 8 m level's four points round (x, z), as the chain answers them, interpolated here.
      const i64 s8 = 8000;
      const i64 i = floor_div(x, s8);
      const i64 j = floor_div(z, s8);
      f32 corners[4] = {};
      REQUIRE(exact.heights(s8, s8, static_cast<i32>(i), static_cast<i32>(j), 2, 2, 0,
                            scene_gen::window_blocks(2, 2), std::span<f32>(corners, 4)));
      f64 mm[4];
      for (u32 k = 0; k < 4; ++k)
        mm[k] = std::round(static_cast<f64>(corners[k]) * 1000.0);
      const f64 u = static_cast<f64>(x - i * s8) / static_cast<f64>(s8);
      const f64 v = static_cast<f64>(z - j * s8) / static_cast<f64>(s8);
      const f64 top = mm[0] + u * (mm[1] - mm[0]);
      const f64 bottom = mm[2] + u * (mm[3] - mm[2]);
      differ += h == top + v * (bottom - top) ? 0u : 1u;
      const f64 e = std::fabs(h - exact.point_mm(x, z)) / 1000.0;
      worst = std::max(worst, e);
      squares += e * e;
    }
  }
  MESSAGE(standins << " of " << asked << " points from the 8 m stand-in: off the exact surface by "
                   << worst << " m at most, " << std::sqrt(squares / standins) << " m rms");
  CHECK(standins == asked);
  CHECK(differ == 0);
  // The set's reads were all the read-ahead thread's (the exact surface is another set's).
  CHECK(set.reader_stats().misses == set.hold_stats().reads);
  CHECK(set.reader_stats().unread > 0);
  // Held, the finest answers: the exact surface, to the bit, and still nothing read here.
  set.hold(1, 0, 0, 8000);
  set.settle();
  CHECK(set.point_mm_seen(0, 0, h) == TileSet::Seen::exact);
  CHECK(h == exact.point_mm(0, 0));
  CHECK(set.reader_stats().misses == set.hold_stats().reads);
  // A reopen joins the thread and lets every pin go.
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  CHECK(set.hold_stats().tiles == 0);
  CHECK(set.hold_stats().standin_tiles == 0);
  CHECK(set.point_mm_seen(0, 0, h) == TileSet::Seen::none);
}

// **Resident answers only** (W235): a cold window under `ResidentOnly` is refused with nothing read
// and nothing claimed; the same window once resident answers what it answers without it.
TEST_CASE("tileset: a window under ResidentOnly is refused cold and answered resident") {
  WalkSet s;
  TileSet set(k_walk_cache);
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  std::vector<f32> a(32 * 32);
  std::vector<f32> b(32 * 32);
  const u64 reads = TileSet::thread_reader_stats().misses;
  {
    const TileSet::ResidentOnly only;
    CHECK_FALSE(set.heights(1000, 0, -10, -10, 32, 32, 0, scene_gen::window_blocks(32, 32),
                            std::span<f32>(a.data(), a.size())));
    CHECK(std::isnan(set.point_mm(5000, 5000)));
  }
  CHECK(TileSet::thread_reader_stats().misses == reads);
  CHECK(set.reader_stats().unread > 0);
  CHECK(set.reads() == 0);
  REQUIRE(set.heights(1000, 0, -10, -10, 32, 32, 0, scene_gen::window_blocks(32, 32),
                      std::span<f32>(b.data(), b.size())));
  const u64 warm = TileSet::thread_reader_stats().misses;
  {
    const TileSet::ResidentOnly only;
    REQUIRE(set.heights(1000, 0, -10, -10, 32, 32, 0, scene_gen::window_blocks(32, 32),
                        std::span<f32>(a.data(), a.size())));
  }
  CHECK(a == b);
  CHECK(TileSet::thread_reader_stats().misses == warm);
}

// **Every tile an ask reaches is counted once, whoever wins the race** (W235; tileset.md, "Reading
// ahead of a walker"): an asker that never gives the read-ahead thread its time (no `settle`) posts
// a region and at once asks a point in its middle tile, after a spin that differs from tile to
// tile, so the read-ahead thread may not have woken, may be reading the tile, or may be done. The
// asker then finds the tile resident, reads it itself, or waits for the thread's read in flight,
// as the race falls: no count here assumes which. What is held is the accounting: each ask is
// exactly one of the three, and an ask that waited for another's read is never counted resident.
TEST_CASE("tileset: an ask that races the read-ahead is resident, read here, or waited for") {
  WalkSet s;
  TileSet set(k_walk_cache);
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  u64 asks = 0;
  u64 resident = 0;
  u64 read_here = 0;
  u64 waited = 0;
  u64 neither = 0;
  for (i32 tz = -16; tz < 16; ++tz) {
    for (i32 tx = -16; tx < 16; ++tx) {
      // The middle of tile (tx, tz): 16 cells of 1 m, so every point the ask reads is that tile's.
      const i64 x = (i64{tx} * 16 + 8) * 1000;
      const i64 z = (i64{tz} * 16 + 8) * 1000;
      set.hold(0, x, z, 0);
      const u32 spins = static_cast<u32>((tx * 7 + tz * 13) & 31) * 16;
      for (u32 spin = 0; spin < spins; ++spin)
        std::this_thread::yield();
      const TileSet::ReaderStats before = TileSet::thread_reader_stats();
      CHECK(std::isfinite(set.point_mm(x + 300, z + 300)));
      const TileSet::ReaderStats after = TileSet::thread_reader_stats();
      const u64 hits = after.hits - before.hits;
      const u64 misses = after.misses - before.misses;
      const u64 waited_hits = after.waited_hits - before.waited_hits;
      const u64 waits = after.load_waits - before.load_waits;
      ++asks;
      if (hits == 1 && misses == 0 && waited_hits == 0 && waits == 0)
        ++resident;
      else if (hits == 0 && misses == 1 && waited_hits == 0)
        ++read_here;
      else if (hits == 1 && misses == 0 && waited_hits == 1 && waits > 0)
        ++waited;
      else
        ++neither;
    }
  }
  MESSAGE(asks << " asks racing the read-ahead: " << resident << " resident, " << read_here
               << " read here, " << waited << " waited for its read");
  CHECK(asks == 32 * 32);
  CHECK(neither == 0);
  CHECK(resident + read_here + waited == asks);
}

// **Whether a region's ground is here** (W239; tileset.md, "A jump waits for its ground"): a cold
// region is not, and asking reads nothing and takes no lock; once the read-ahead holds it, it is,
// and a region a tile wider is not; a radius under 0 always is.
TEST_CASE("tileset: a region is resident once read ahead, and asking reads nothing") {
  WalkSet s;
  TileSet set(k_walk_cache);
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  const i64 x = 100'000;
  const i64 z = -60'000;
  const i64 radius = 20'000;  // nine 16 m tiles, inside the slots' quarter of a 128-tile cache
  const TileSet::ReaderStats before = TileSet::thread_reader_stats();
  CHECK(!set.resident(x, z, radius));
  CHECK(set.resident(x, z, -1));
  const TileSet::ReaderStats asked = TileSet::thread_reader_stats();
  CHECK(asked.misses == before.misses);
  CHECK(asked.locks == before.locks);
  set.hold(3, x, z, radius);
  set.settle();
  CHECK(set.resident(x, z, radius));
  CHECK(!set.resident(x, z, radius + 16'000));
  set.hold(3, 0, 0, -1);
  set.settle();
}

// **The thread parked, for a test** (`pause_ahead`): a region posted while the thread is paused is
// read by nobody, however long the poster goes on, and `settle` returns at once; unpaused, the
// thread reads it. Parking is what lets a case count a wait in ticks (the jump's case in
// engine-view's `walk_ground_tests.cpp`), so it is held here by what a paused thread never does:
// the first two checks cannot fail by timing, only by a thread that read while paused.
TEST_CASE("tileset: a paused read-ahead reads nothing until it is let go") {
  WalkSet s;
  TileSet set(k_walk_cache);
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  const i64 x = 100'000;
  const i64 z = -60'000;
  const i64 radius = 20'000;
  // Paused before anything is posted: the post below starts the thread, which parks at once.
  set.pause_ahead(true);
  set.hold(3, x, z, radius);
  set.settle();  // at once: nothing can be served
  u32 seen = 0;
  for (u32 i = 0; i < 2000; ++i)
    seen += set.resident(x, z, radius) ? 1u : 0u;
  CHECK(seen == 0);
  CHECK(set.hold_stats().reads == 0);
  CHECK(set.hold_stats().tiles == 0);
  set.pause_ahead(false);
  set.settle();
  CHECK(set.resident(x, z, radius));
  CHECK(set.hold_stats().reads > 0);
  // Paused with nothing outstanding, a region let go while paused, and unpaused: nothing waits, and
  // the letting go is served once the thread runs.
  set.pause_ahead(true);
  set.hold(3, 0, 0, -1);
  set.settle();
  CHECK(set.hold_stats().tiles > 0);
  set.pause_ahead(false);
  set.settle();
  CHECK(set.hold_stats().tiles == 0);
}

// **A read says who asked it** (W235; tileset.md, "Whose reads are on the frame's thread"): with a
// cold reader, each tile read is counted once under the asking thread's tag
// (`scene_gen::GroundAsk`), on the set (`asked_misses`, raised for a tagged thread only) and by
// level; a refinement on an untagged thread (a collision build on a worker) stays untagged.
TEST_CASE("tileset: a read says who asked it, on which set and at which level") {
  using scene_gen::AskingGround;
  using scene_gen::GroundAsk;
  WalkSet s;
  TileSet set(k_walk_cache);
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  const auto ask = [](const TileSet::ReaderStats& st, GroundAsk kind) {
    return st.asked[static_cast<u32>(kind)];
  };
  const TileSet::ReaderStats before = TileSet::thread_reader_stats();
  u64 window_reads = 0;
  u64 far_reads = 0;
  {
    const AskingGround game(GroundAsk::game);
    // Tile (0, 0)'s middle, twice: one read.
    CHECK(std::isfinite(set.point_mm(8000, 8000)));
    CHECK(std::isfinite(set.point_mm(8300, 8300)));
    {
      const AskingGround drawn(GroundAsk::drawn);
      std::vector<f32> h(32 * 32);
      const u64 from = TileSet::thread_reader_stats().misses;
      CHECK(set.heights(1000, 0, 32, 32, 32, 32, 0, scene_gen::window_blocks(32, 32),
                        std::span<f32>(h.data(), h.size())));
      window_reads = TileSet::thread_reader_stats().misses - from;
    }
    {
      // Refined on a tagged thread: tile (-3, 0).
      const AskingGround stage(GroundAsk::activation_ground, true);
      CHECK(std::isfinite(set.point_mm(-40000, 8000)));
    }
    {
      // A far level's tiles, under the ring's tag.
      const AskingGround ring(GroundAsk::ring);
      REQUIRE(set.has_filter(8000));
      std::vector<f32> far(4 * 4);
      const u64 from = TileSet::thread_reader_stats().misses;
      CHECK(set.heights(8000, 8000, 10, 10, 4, 4, 0, scene_gen::window_blocks(4, 4),
                        std::span<f32>(far.data(), far.size())));
      far_reads = TileSet::thread_reader_stats().misses - from;
    }
  }
  // Untagged here (tile (-5, 0)), and refined on a worker that carries no tag (tile (-7, 0)).
  CHECK(std::isfinite(set.point_mm(-72000, 8000)));
  std::thread worker([&set] {
    const AskingGround stage(GroundAsk::activation_ground, true);
    CHECK(std::isfinite(set.point_mm(-104000, 8000)));
  });
  worker.join();
  const TileSet::ReaderStats after = TileSet::thread_reader_stats();
  MESSAGE("a drawn window read " << window_reads << " tiles, a far window " << far_reads);
  CHECK(window_reads == 4);
  CHECK(far_reads > 0);
  CHECK(ask(after, GroundAsk::game) - ask(before, GroundAsk::game) == 1);
  CHECK(ask(after, GroundAsk::drawn) - ask(before, GroundAsk::drawn) == window_reads);
  CHECK(ask(after, GroundAsk::activation_ground) - ask(before, GroundAsk::activation_ground) == 1);
  CHECK(ask(after, GroundAsk::ring) - ask(before, GroundAsk::ring) == far_reads);
  CHECK(ask(after, GroundAsk::none) - ask(before, GroundAsk::none) == 1);
  CHECK(after.far_misses - before.far_misses == far_reads);
  u64 tagged = 0;
  for (u32 k = 0; k < scene_gen::k_ground_asks; ++k)
    tagged += after.asked[k] - before.asked[k];
  CHECK(tagged == after.misses - before.misses);
  // The set's: every thread's tagged reads, the worker's and the untagged one not among them.
  CHECK(set.asked_misses() == 1 + window_reads + 1 + far_reads);
  CHECK(set.reader_stats().misses == set.asked_misses() + 2);
  CHECK(set.reader_stats().far_misses == far_reads);
}

namespace {

struct Actors {
  u64 reads = 0;       // tiles the asking thread read
  u64 touched = 0;     // distinct tiles the asks reached: each must be read once, at its first ask
  u32 asked_held = 0;  // tiles `hold_asked` held at the end
  u32 most_held = 0;
  u64 answers = 0;  // every answer's bits, hashed: the same whatever was held
};

// **A game's actors far apart** (W235): 64 actors, one in each of a grid of tiles every fourth
// across the set, each asked every frame, while another thread (the terrain's workers' stand-in)
// reads windows of 32 far tiles a frame through a cache of 256: an actor's tile not pinned is
// evicted within a few frames and read again at its next ask. `asked`: the frame's asks posted a
// tile each (`hold_asked`, within `max_bytes`) at the next frame's start; otherwise one region
// round the box of every ask, as the walker held them before, which `k_hold_side` cuts to its
// middle.
Actors ask_actors(const WalkSet& s, bool asked, u64 max_bytes) {
  TileSet set(256ull * 19 * 19 * sizeof(i32));
  std::string error;
  REQUIRE_MESSAGE(set.open(s.built.manifest, error), error);
  Vector<TileSet::Point> points;
  for (i32 tz = -16; tz < 16; tz += 4)
    for (i32 tx = -16; tx < 16; tx += 4)
      points.push_back(TileSet::Point{(i64{tx} * 16 + 8) * 1000, (i64{tz} * 16 + 8) * 1000});
  Actors out;
  out.touched = points.size();
  const u64 before = TileSet::thread_reader_stats().misses;
  for (u32 frame = 0; frame < 60; ++frame) {
    if (frame > 0) {
      if (asked) {
        set.hold_asked(std::span<const TileSet::Point>(points.data(), points.size()), 0, 0,
                       max_bytes);
      } else {
        // The box round every ask: centre (-8 m, -8 m), half its diagonal and 16 m.
        set.hold(1, -8000, -8000, 356000);
      }
      set.settle();
    }
    // The actors move a millimetre a frame: never out of their tiles.
    for (TileSet::Point& p : points) {
      const f64 h = set.point_mm(p.x_mm, p.z_mm);
      CHECK(std::isfinite(h));
      out.answers = hash_combine(out.answers, std::bit_cast<u64>(h));
      p.x_mm += 1;
    }
    // Then the far windows, 8 by 4 tiles a frame round the whole set.
    const i32 i0 = -256 + static_cast<i32>((frame * 128) % 512);
    const i32 j0 = -256 + static_cast<i32>(((frame / 4) * 64) % 512);
    std::thread far([&set, i0, j0] {
      std::vector<f32> heights(128 * 64);
      CHECK(set.heights(1000, 0, i0, j0, 128, 64, 0, scene_gen::window_blocks(128, 64),
                        std::span<f32>(heights.data(), heights.size())));
    });
    far.join();
    out.most_held = std::max(out.most_held, set.hold_stats().tiles);
  }
  out.reads = TileSet::thread_reader_stats().misses - before;
  set.settle();
  out.asked_held = set.hold_stats().asked_tiles;
  return out;
}

}  // namespace

// **Actors far apart are held a tile each** (W235; tileset.md, "A game's actors far apart"): one
// box round actors spread over the whole set holds its middle only, so the far windows evict the
// rest and every ask after reads its tile again; the tiles under the asks held a tile each, nearest
// first, are read once, at their first ask, and never again; a bound smaller than the actors' tiles
// holds that many, the nearest; an empty post lets them go; and no answer changes.
TEST_CASE("tileset: a game's actors far apart are held a tile each, within a bound") {
  WalkSet s;
  const Actors box = ask_actors(s, false, 0);
  const Actors each = ask_actors(s, true, ~u64{0});
  const u64 payload = 19 * 19 * sizeof(i32);
  const Actors bounded = ask_actors(s, true, 10 * payload);
  MESSAGE("64 actors' asks over 60 frames read "
          << box.reads << " tiles held by one box, " << each.reads << " held a tile each ("
          << each.asked_held << " held), " << bounded.reads << " with ten held");
  CHECK(box.reads > box.touched);
  CHECK(each.reads == each.touched);
  CHECK(each.asked_held == each.touched);
  CHECK(bounded.asked_held == 10);
  CHECK(bounded.reads > each.reads);
  CHECK(box.answers == each.answers);
  CHECK(bounded.answers == each.answers);
  // The bound is a quarter of the cache whatever is asked: 64 of 256 here.
  CHECK(each.asked_held <= 256 / 4);

  // An empty post lets them go.
  TileSet set(256ull * 19 * 19 * sizeof(i32));
  REQUIRE_MESSAGE(set.open(s.built.manifest, s.error), s.error);
  const TileSet::Point one[] = {{8000, 8000}, {72000, 8000}};
  set.hold_asked(std::span<const TileSet::Point>(one, 2), 0, 0, ~u64{0});
  set.settle();
  CHECK(set.hold_stats().asked_tiles == 2);
  set.hold_asked({}, 0, 0, ~u64{0});
  set.settle();
  CHECK(set.hold_stats().asked_tiles == 0);
  CHECK(set.hold_stats().tiles == 0);
}
