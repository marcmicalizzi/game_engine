#include <core/schema/json_reflect.h>
#include <domain/flora/flora.h>
#include <domain/flora/sward.h>
#include <domain/scene_gen/scene_gen.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <string>

// **G283 and G284, stage 1: what the border of a step between two covers draws, counted**
// (docs/experiments/sward-step-border.md, "What is counted"). G283 asks how many border cells are
// drawn evenly because the edge's line does not fit them, G284 how many draw their dense side off
// its paint because the line has two amplitudes. Both are counted on the paint the walked meadow
// cooks and on a field of painted shapes, with the coded edge (the default) and with
// `paint_blocks` (G308). Nothing here changes what is drawn.
using namespace engine;

namespace {

// ---- the painted fields -------------------------------------------------------------------------

// 64 m of a half-metre mask about the world's origin, in the walked meadow's 16 m tiles.
constexpr u32 k_points = 129;
constexpr u32 k_tile_cells = 32;
constexpr u32 k_cells = 64;  // 1 m cells a side
struct Field {
  scene_gen::GroundMaskInfo info;
  Vector<u8> paint;  // of 255, rows of x in order of z, from (-32, -32)
  Field() {
    info.cells = k_tile_cells;
    info.spacing_mm = 500;
    info.palette = 2;
    info.tile_min_x = info.tile_min_z = -2;
    info.tile_max_x = info.tile_max_z = 1;
    paint.resize(k_points * k_points, u8{255});
  }
  u32 at(u32 i, u32 j) const noexcept { return paint[j * k_points + i]; }
};
bool in_field(i32 tx, i32 tz) noexcept { return tx >= -2 && tx <= 1 && tz >= -2 && tz <= 1; }
const scene_gen::GroundMaskOps k_field_masks{
    .present = [](const void*, i32 tx, i32 tz) noexcept { return in_field(tx, tz); },
    .info =
        [](const void* state, scene_gen::GroundMaskInfo& out) noexcept {
          out = static_cast<const Field*>(state)->info;
          return true;
        },
    .tile =
        [](const void* state, i32 tx, i32 tz, std::span<u32> out) noexcept {
          if (!in_field(tx, tz)) return false;
          const Field& field = *static_cast<const Field*>(state);
          std::fill(out.begin(), out.end(), 0u);
          out[0] = 0xffff0001u;  // the grass, palette 1, in channel 0; the sward reads mip 0 alone
          const u32 i0 = static_cast<u32>(tx + 2) * k_tile_cells;
          const u32 j0 = static_cast<u32>(tz + 2) * k_tile_cells;
          for (u32 j = 0; j <= k_tile_cells; ++j)
            for (u32 i = 0; i <= k_tile_cells; ++i)
              out[1 + j * (k_tile_cells + 1) + i] = field.at(i0 + i, j0 + j);
          return true;
        }};

f64 smooth(f64 from, f64 to, f64 x) noexcept {
  const f64 t = std::clamp((x - from) / (to - from), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}
// The density image tools/sward-cook.ps1 paints, texel (x, z) of 257 a side, of 255. The script's
// `[Math]::Max(0, ...)` and `[Math]::Clamp(..., 0, 1)` take the overloads of whole numbers, so the
// crown's shade is a disc of 42 and not a cone, and the field ends in a step at 30 m and not in a
// four-metre ramp (the page, "The meadow's paint").
f64 meadow_image(i32 x, i32 z) noexcept {
  const f64 wx = -64.0 + static_cast<f64>(x) * .5, wz = -64.0 + static_cast<f64>(z) * .5;
  if (std::fabs(wx - 0.2 * wz - 6.0) < 1.0) return 0.0;
  if ((wx + 32.0) * (wx + 32.0) + (wz - 28.8) * (wz - 28.8) < 3.2 * 3.2) return 0.0;
  if (std::fabs(wx) >= 30.0 || std::fabs(wz) >= 30.0) return 0.0;
  return (wx + 18.0) * (wx + 18.0) + (wz + 12.0) * (wz + 12.0) < 4.5 * 4.5 ? 42.0 : 255.0;
}
// The mask level the scene cooks from it: the image's 257 texels over the 256 half-metre steps of
// the map, so a point lies between texels and a hard step is a point or two of in-between paint;
// then the trail's region and the pond's (domain/tileset/src/masks.cpp, `evaluate`).
Field walked_meadow() {
  Field field;
  const f64 across = 1.0 / std::sqrt(1.0 + 0.1875 * 0.1875);
  for (u32 j = 0; j < k_points; ++j) {
    for (u32 i = 0; i < k_points; ++i) {
      const f64 wx = -32.0 + static_cast<f64>(i) * .5, wz = -32.0 + static_cast<f64>(j) * .5;
      const f64 fx = (wx + 64.0) / 128.0 * 257.0 - .5, fz = (wz + 64.0) / 128.0 * 257.0 - .5;
      const i32 x = static_cast<i32>(fx), z = static_cast<i32>(fz);
      const f64 ax = fx - static_cast<f64>(x), az = fz - static_cast<f64>(z);
      f64 w = ((meadow_image(x, z) * (1.0 - ax) + meadow_image(x + 1, z) * ax) * (1.0 - az) +
               (meadow_image(x, z + 1) * (1.0 - ax) + meadow_image(x + 1, z + 1) * ax) * az) /
              255.0;
      const f64 from_left = wx + 7.0 - 0.1875 * (wz + 64.0);
      w *= 1.0 - smooth(0.0, .5, std::min(from_left, 2.0 - from_left) * across);
      const f64 pond = 3.2 - std::sqrt((wx + 32.0) * (wx + 32.0) + (wz - 28.8) * (wz - 28.8));
      const f64 margin = smooth(-2.0, 0.0, pond);
      w = w * (1.0 - margin) + margin;
      w *= 1.0 - smooth(0.0, .5, pond);
      field.paint[j * k_points + i] = static_cast<u8>(w * 255.0 + .5);
    }
  }
  return field;
}
// G282's blob as its own case paints it: a disc of 17 x 17 points at 42, its corners cut four,
// three, two and one points deep, with no point between the two paints.
Field step_case_disc() {
  Field field;
  for (u32 r = 0; r <= 16; ++r) {
    const u32 inset = r < 4 ? 4 - r : (r > 12 ? r - 12 : 0);
    for (u32 i = inset; i <= 16 - inset; ++i)
      field.paint[(40 + r) * k_points + 40 + i] = u8{42};
  }
  return field;
}
// A field of painted shapes at one thinner cover, hard edges on the lattice: two discs, a square on
// the grid, one turned thirty degrees, a stroke 2 m wide and a ring.
Field painted_shapes(u8 thin) {
  Field field;
  const auto within = [](f64 dx, f64 dz, f64 r) { return dx * dx + dz * dz < r * r; };
  for (u32 j = 0; j < k_points; ++j) {
    for (u32 i = 0; i < k_points; ++i) {
      const f64 x = -32.0 + static_cast<f64>(i) * .5, z = -32.0 + static_cast<f64>(j) * .5;
      const f64 tx = x + 19.9, tz = z - 0.13;
      const bool disc = within(x + 20.13, z + 19.87, 3.0) || within(x - 0.21, z + 20.09, 5.5);
      const bool square = std::fabs(x - 20.1) < 3.6 && std::fabs(z + 19.9) < 3.6;
      const bool turned =
          std::fabs(tx * 0.8660254 + tz * 0.5) < 3.5 && std::fabs(tz * 0.8660254 - tx * 0.5) < 3.5;
      const bool stroke = std::fabs(x + 15.07 - 0.37 * z) < 1.07 && z > 8.1 && z < 27.9;
      const bool ring = within(x - 15.11, z - 12.17, 6.0) && !within(x - 15.11, z - 12.17, 3.0);
      if (disc || square || turned || stroke || ring) field.paint[j * k_points + i] = thin;
    }
  }
  return field;
}

// ---- what the sward places over one -------------------------------------------------------------

// The whole read of the walked meadow's entry over `field`: its seed, its window, the seed of a
// scene that names none (1) and its four classes, so a cell's draw here is the scene's own.
scene_gen::Placements place(const Field& field, bool blocks) {
  scene_gen::Context ctx;
  ctx.world_seed = 1;
  ctx.tile_size = 16;
  ctx.ring = scene_gen::k_no_ring;
  ctx.ground.context = &field;
  ctx.ground.surface_fn = [](const void*, i64, i64) noexcept { return 0.0; };
  ctx.ground.masks_fn = [](const void* s, scene_gen::GroundMasks& out, std::string*) {
    out = {&k_field_masks, s};
    return true;
  };
  flora::SwardPlacements p;
  p.seed = 8801;
  p.layer = 1;
  p.min_x = p.min_z = -2;
  p.max_x = p.max_z = 1;
  p.paint_blocks = blocks;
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
  const bool placed = gen->expand(state, ctx, out, &error);
  gen->close(state);
  REQUIRE_MESSAGE(placed, error);
  return out;
}
// A cell's patches: one, or an edge and the cover beneath it (G282); and its block, if it has one.
struct Cell {
  const scene_gen::Placement* patch[2] = {};
  const scene_gen::PaintBlock* block = nullptr;
  u32 patches = 0;
  bool edge() const noexcept {
    return patches > 0 && (patch[0]->handoff & scene_gen::k_handoff_edge) != 0;
  }
};
f64 class_of(const scene_gen::Placement& placed) noexcept {
  return 0.25 * static_cast<f64>(placed.mesh / 2 + 1);  // a family is one near form and one card
}
u32 cell_index(const scene_gen::Placement& placed) noexcept {
  const u32 x = static_cast<u32>(placed.position.x + 32.0);
  const u32 z = static_cast<u32>(placed.position.z + 32.0);
  return z * k_cells + x;
}
Vector<Cell> cells_of(const scene_gen::Placements& out) {
  Vector<Cell> cells(k_cells * k_cells);
  for (const auto& placed : out.instances) {
    Cell& cell = cells[cell_index(placed)];
    REQUIRE(cell.patches < 2);
    cell.patch[cell.patches++] = &placed;
  }
  for (const auto& block : out.blocks) {
    REQUIRE(block.instance < out.instances.size());
    cells[cell_index(out.instances[block.instance])].block = &block;
  }
  return cells;
}
// The density a cell draws at (`fu`, `fv`) of its square: each patch's class times its even share,
// its edge's or its block's, laid in the patch's own frame.
f64 drawn(const Cell& cell, f64 fu, f64 fv) {
  f64 sum = 0;
  for (u32 k = 0; k < cell.patches; ++k) {
    const scene_gen::Placement& placed = *cell.patch[k];
    const u32 code = scene_gen::handoff_thinning(placed.handoff);
    const bool edge = (placed.handoff & scene_gen::k_handoff_edge) != 0;
    if (!edge && cell.block == nullptr) {
      sum += class_of(placed) * static_cast<f64>(31 - code) / 31.0;
      continue;
    }
    const Vec3 ax = rotate(placed.rotation, Vec3::unit_x());
    const Vec3 az = rotate(placed.rotation, Vec3::unit_z());
    const f64 dx = fu - .5, dz = fv - .5;
    const f32 u = static_cast<f32>(dx * static_cast<f64>(ax.x) + dz * static_cast<f64>(ax.z));
    const f32 v = static_cast<f32>(dx * static_cast<f64>(az.x) + dz * static_cast<f64>(az.z));
    const f32 share =
        edge ? scene_gen::edge_share(code, u, v) : scene_gen::paint_block_share(*cell.block, u, v);
    sum += class_of(placed) * static_cast<f64>(share);
  }
  return sum;
}

// ---- the counts ---------------------------------------------------------------------------------

constexpr f64 k_steep = .6;   // sward_placement.cpp's `k_edge_span`: what G278 tries as an edge
constexpr f64 k_aside = .05;  // a dense side this far from its paint is counted as off it
struct Count {
  u32 uneven = 0;      // cells whose nine points are not one paint
  u32 steep = 0;       // of them, spanning at least `k_steep` of the class at the densest point
  u32 laid = 0;        // steep cells drawn along the paint, by an edge or by a block
  u32 whole = 0;       // steep cells drawn at their centre's paint: the line did not fit (G283)
  u32 corner = 0;      // of those, with one or two of the nine points on the thinner side
  u32 bare = 0;        // and that place nothing: no line fits and the centre's paint is none
  u32 low = 0;         // laid cells whose densest spot draws under its paint by `k_aside` of it
  u32 high = 0;        // and over it (G284)
  f64 whole_over = 0;  // the most an evenly drawn cell draws over its paint, a mean over the cell
  f64 laid_over = 0;   // and a laid one
  f64 least = 9, most = 0;  // a laid cell's densest spot drawn over the densest painted
};
// The counts over the cells `where` answers for, printed under `name`; with `list` each steep cell
// too: its corner in the world, how many of its nine points are the thinner side, how it is drawn,
// and its densest spot over the densest painted, which is where to look in the picture.
template <typename Where>
Count count(const char* name, const Field& field, const Vector<Cell>& cells, bool list,
            Where where) {
  Count c;
  for (u32 cz = 0; cz < k_cells; ++cz) {
    for (u32 cx = 0; cx < k_cells; ++cx) {
      const i32 wx = static_cast<i32>(cx) - 32, wz = static_cast<i32>(cz) - 32;
      if (!where(wx, wz)) continue;
      f64 nine[9];
      f64 lo = 1, hi = 0;
      for (u32 j = 0; j < 3; ++j) {
        for (u32 i = 0; i < 3; ++i) {
          const f64 v = static_cast<f64>(field.at(2 * cx + i, 2 * cz + j)) / 255.0;
          nine[3 * j + i] = v;
          lo = std::min(lo, v);
          hi = std::max(hi, v);
        }
      }
      if (lo == hi) continue;
      ++c.uneven;
      const Cell& cell = cells[cz * k_cells + cx];
      const f64 at = 0.25 * std::ceil(hi / 0.25 - 1e-6);
      if ((hi - lo) / at < k_steep) {
        CHECK_FALSE(cell.edge());
        continue;
      }
      ++c.steep;
      u32 thin = 0;
      for (const f64 v : nine)
        thin += v < (lo + hi) / 2 ? 1u : 0u;
      // The paint, bilinear between the half-metre points, as the ground and the sward read it.
      const auto paint = [&](f64 fu, f64 fv) {
        const u32 i = fu < .5 ? 0u : 1u, j = fv < .5 ? 0u : 1u;
        const f64 a = 2 * fu - i, b = 2 * fv - j;
        return (nine[3 * j + i] * (1 - a) + nine[3 * j + i + 1] * a) * (1 - b) +
               (nine[3 * j + i + 3] * (1 - a) + nine[3 * j + i + 4] * a) * b;
      };
      f64 over = 0, densest = 0, painted = 0;
      for (u32 j = 0; j < 16; ++j) {
        for (u32 i = 0; i < 16; ++i) {
          const f64 fu = (i + .5) / 16, fv = (j + .5) / 16;
          const f64 d = drawn(cell, fu, fv), want = paint(fu, fv);
          over += std::max(0.0, d - want) / 256;
          densest = std::max(densest, d);
          painted = std::max(painted, want);
        }
      }
      const f64 ratio = densest / painted;
      const bool laid = cell.edge() || cell.block != nullptr;
      if (laid) {
        ++c.laid;
        c.low += ratio < 1 - k_aside ? 1u : 0u;
        c.high += ratio > 1 + k_aside ? 1u : 0u;
        c.laid_over = std::max(c.laid_over, over);
        c.least = std::min(c.least, ratio);
        c.most = std::max(c.most, ratio);
      } else {
        ++c.whole;
        c.corner += thin <= 2 ? 1u : 0u;
        c.bare += cell.patches == 0 ? 1u : 0u;
        c.whole_over = std::max(c.whole_over, over);
      }
      if (list)
        MESSAGE("cell (", wx, ", ", wz, "): ", thin, " of 9 thin, ",
                std::string(laid ? (cell.edge() ? "an edge" : "a block")
                                 : (cell.patches ? "even" : "bare")),
                ", its densest spot ", ratio, " of the paint, drawn over it ", over);
    }
  }
  // A `const char*` that is no literal prints as an address.
  MESSAGE(std::string(name), ": ", c.uneven, " uneven cells, ", c.steep, " steep, ", c.laid,
          " laid, ", c.whole, " drawn whole (", c.corner, " with one or two thin points, ", c.bare,
          " with nothing placed, at most ", c.whole_over, " over the paint); of the laid, ", c.low,
          " dense sides low and ", c.high, " high, ", c.least, " to ", c.most,
          " of the paint, at most ", c.laid_over, " over it");
  return c;
}
// What a block must do for any of the fields: lay every steep cell, and draw none over its paint.
// Its dense side may read low where one point of the nine is the denser: the lattice's ramp peaks
// at the cell's corner, half a texel past the block's last, so `low` is printed and not held.
void check_blocks(const Count& c) {
  CHECK(c.whole == 0);
  CHECK(c.high == 0);
  CHECK(c.laid_over < 0.02);  // a corner drawn whole is 0.05 of the class over
}
bool everywhere(i32, i32) noexcept { return true; }

// **Counts that turn on each cell's own draw, the hash's**: taken from this case's first run
// (2026-12-25, MSVC), which gave what the same cells worked by hand with the hash had said. One that
// moves means the hash, its streams 3, 13 or 14, `fit_edge` or the meadow's paint moved.
constexpr u32 k_blob_whole = 4;   // of 36; about 5 by the paint's odds
constexpr u32 k_blob_off = 26;    // 11 dense sides low and 15 high, of the blob's 32 laid cells
constexpr u32 k_trail_whole = 0;  // of 138; about 2 by the odds
constexpr u32 k_trail_off = 74;   // 39 low and 35 high
}  // namespace

// The disc G282's case paints, in this file's fixture: 12 of its 36 border cells drawn whole, each
// 0.05 of the class over its paint as a mean over the cell (G283), and not one of the other 24 with
// a dense side at its paint, 0.83 or 1.17 of it (G284). With blocks neither is left.
TEST_CASE("sward border: G282's disc, its corners drawn whole and its dense side aside (G283)") {
  const Field field = step_case_disc();
  const auto coded = place(field, false);
  const Count c = count("the step case's disc, coded", field, cells_of(coded), false, everywhere);
  CHECK(c.uneven == 36);
  CHECK(c.steep == 36);
  CHECK(c.laid == 24);
  CHECK(c.whole == 12);
  CHECK(c.corner == 12);
  CHECK(c.bare == 0);
  CHECK(c.whole_over > 0.04);
  CHECK(c.low + c.high == 24);
  const auto blocks = place(field, true);
  const Count b = count("the step case's disc, blocks", field, cells_of(blocks), false, everywhere);
  CHECK(b.steep == 36);
  CHECK(b.low == 0);
  check_blocks(b);
}

// The walked meadow's own paint, point for point what the scene cooks. Its border is not the disc
// above: the image's texels lie between the mask's points, so its north and west sides pass through
// in-between paint, and a cell there rises 0.62 to 0.75 of the class, where whether the line fits
// turns on the amplitude the cell's hash drew. The trail's far side is in places a few steps of 255
// above none, so some of its edges dither too. The pond's corner is left out: the scene's water
// clears cells there that this fixture has no water to clear.
TEST_CASE("sward border: the walked meadow's blob and trail, counted (G283, G284)") {
  const Field field = walked_meadow();
  const auto blob = [](i32 x, i32 z) { return x >= -23 && x < -12 && z >= -17 && z < -6; };
  const auto trail = [](i32 x, i32 z) {
    return x >= -28 && x < 29 && z >= -28 && z < 29 &&
           std::fabs(x + .5 - 0.1875 * (z + .5) - 6.0) < 3.0;
  };
  const auto outline = [](i32 x, i32 z) {
    return (x < -28 || x >= 29 || z < -28 || z >= 29) && !(x < -24 && z >= 22);
  };
  const auto coded = place(field, false);
  const auto cells = cells_of(coded);
  const Count at_blob = count("the meadow's blob, coded", field, cells, true, blob);
  const Count at_trail = count("the meadow's trail, coded", field, cells, false, trail);
  const Count at_outline = count("the meadow's outline, coded", field, cells, false, outline);
  // The paint's own, whatever the draw.
  CHECK(at_blob.uneven == 51);
  CHECK(at_blob.steep == 36);
  CHECK(at_blob.corner >= 3);  // three corners whose line fits at neither amplitude
  CHECK(at_blob.whole <= 17);  // and fourteen cells whose line fits at one of the two
  CHECK(at_blob.bare == 0);
  CHECK(at_outline.steep > 200);
  CHECK(at_outline.whole == 0);  // a straight step to none: a line fits it at either amplitude
  CHECK(at_blob.whole == k_blob_whole);
  CHECK(at_blob.low + at_blob.high == k_blob_off);
  CHECK(at_trail.whole == k_trail_whole);
  CHECK(at_trail.low + at_trail.high == k_trail_off);
  const auto blocks = place(field, true);
  const auto laid = cells_of(blocks);
  const Count b = count("the meadow's blob, blocks", field, laid, false, blob);
  CHECK(b.steep == at_blob.steep);
  check_blocks(b);
  const Count t = count("the meadow's trail, blocks", field, laid, false, trail);
  CHECK(t.steep == at_trail.steep);
  check_blocks(t);
}

// Discs, squares, a stroke and a ring at three thinner covers. At none (a trail) the line fits the
// corners, and the one cell it does not fit, the turned square's west corner (three thin points,
// the centre one of them), is left bare and not drawn whole; at 42 of 255 every cell with one or
// two thin points is drawn whole; at 80, where the rise is 0.69 of the class, the amplitude's draw
// decides.
TEST_CASE("sward border: painted shapes at three thinner covers, counted (G283)") {
  for (const u8 thin : {u8{0}, u8{42}, u8{80}}) {
    CAPTURE(static_cast<u32>(thin));
    const Field field = painted_shapes(thin);
    const auto coded = place(field, false);
    const Count c = count("the shapes, coded", field, cells_of(coded), false, everywhere);
    CHECK(c.uneven == 259);
    CHECK(c.steep == 259);
    CHECK(c.bare == (thin == 0 ? 1u : 0u));
    if (thin == 0) CHECK(c.corner == 0);
    if (thin == 42) CHECK(c.corner == 65);
    const auto blocks = place(field, true);
    const Count b = count("the shapes, blocks", field, cells_of(blocks), false, everywhere);
    CHECK(b.steep == c.steep);
    check_blocks(b);
  }
}
