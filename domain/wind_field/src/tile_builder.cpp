// The field of one tile, written in gfx's format (domain/gfx/wind_place.h; W215): sixteen sectors,
// each the reference's build on a grid turned into that sector's wind over the tile and its apron,
// resampled onto the tile's cells at the pedestrian slice and encoded. Registered as the builder
// "field", which is how the renderer reaches it without linking this capability
// (docs/subsystems/wind_field.md, "The tile's build").
#include <core/hash/hash.h>
#include <domain/gfx/wind_place.h>
#include <domain/wind_field/wind_field.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <span>
#include <string>
#include <string_view>

namespace engine::wind_field {

namespace {

// The apron a sector's grid takes round the tile, in heights of the tallest box: five upwind and
// three across (Hertwig's 500 by 300 m behind a 100 m building, from an excerpt; the paper was not
// opened. Its author's own account has the wake at more than five heights, so the five is a least
// length, and the three across was found nowhere), one downwind; and the grid's top at two and a
// half (the reference's cases stand at 2.5 H).
constexpr f64 k_apron_up = 5.0;
constexpr f64 k_apron_side = 3.0;
constexpr f64 k_apron_down = 1.0;
constexpr f64 k_top = 2.5;
// The 3-D grid's layers, metres: the slice at 2 m lies between the first two.
constexpr f64 k_cell_y_m = 2.0;
// A cell's blending height is the tallest box within this many of its heights of the cell.
constexpr f64 k_blend_reach = 3.0;
// The slice a desc with none names: the pedestrian layer alone.
constexpr f64 k_pedestrian_m = 2.0;

// The field over many tiles (W271; wind_field.md, "A field over a city"): a sector's grid reaches
// past the zones of the boxes that reach the tile by URock's defaults, 60 m along the wind and 40 m
// across it (Bernard, Lindberg and Oswald 2023, the grid past the built zones); its top is the
// reference's 2.5 heights of the tallest box in it, not URock's 20 m, because the vertical modulus
// was calibrated under that lid (wind_field.md, "The moduli").
constexpr f64 k_reach_along_m = 60.0;
constexpr f64 k_reach_across_m = 40.0;

std::span<const f64> layers_of(const gfx::WindFieldBuildDesc& d) noexcept {
  return d.layers_m.empty() ? std::span<const f64>(&k_pedestrian_m, 1) : d.layers_m;
}

// A box in the reference's terms, its height from its own base (W271: the ground under it, not the
// scene's lowest base); false for a box with no height or no footprint, which the build leaves out.
bool reference_box(const gfx::WindFieldBox& b, Box& out) noexcept {
  const f64 h = b.top_y - b.base_y;
  if (!(h > 0.0) || !(b.half_x > 0.0) || !(b.half_z > 0.0)) return false;
  out = Box{b.x, b.z, b.half_x, b.half_z, h, b.axis_x, b.axis_z};
  return true;
}

// The tallest box the build keeps.
f64 tallest_of(const gfx::WindFieldBuildDesc& d) noexcept {
  f64 tallest = 0.0;
  Box r;
  for (const gfx::WindFieldBox& b : d.boxes)
    if (reference_box(b, r)) tallest = std::max(tallest, r.height);
  return tallest;
}

// One sector's grid: the tile turned into the sector's wind plus its apron, to the grid's top. Its
// `px_min`, `pz_min` and axes are what the resample finds a tile cell's centre in it by.
struct SectorGrid {
  BlockDesc desc;
  f64 ex_x = 1.0, ex_z = 0.0, ez_x = 0.0, ez_z = 1.0;
  f64 px_min = 0.0, pz_min = 0.0;
};

// A bound on how far from its centre any of a box's zones reach in any sector, from arithmetic
// alone, so a tile passes over a city's far boxes without `box_reach` (whose cavity takes a power).
// The footprint's half-diagonal r; the zones' width w at most 2 r and their length l along the wind
// at least 2 hx hz / r (the footprint's area over its widest band); the displacement under 1.875 h;
// the cavity 1.8 w / ((l / h)^0.3 (1 + 0.24 w / h)) under min(1.8 w, 7.5 h) / min(1, l / h), since
// x^0.3 >= x below 1. Never less than the reach, which is all a rejection needs.
f64 reach_bound(const Box& b) noexcept {
  const f64 r = std::sqrt(b.half_x * b.half_x + b.half_z * b.half_z);
  const f64 w = 2.0 * r, l = 2.0 * b.half_x * b.half_z / r;
  const f64 cavity = std::min(1.8 * w, 7.5 * b.height) * std::max(1.0, b.height / l);
  return r + std::max(1.875 * b.height, k_wake_length * cavity) + 1.0;
}

// The distance from (x, z) to the rectangle [x0, x1] by [z0, z1], squared.
f64 rect_distance2(f64 x, f64 z, f64 x0, f64 z0, f64 x1, f64 z1) noexcept {
  const f64 dx = x < x0 ? x0 - x : x > x1 ? x - x1 : 0.0;
  const f64 dz = z < z0 ? z0 - z : z > z1 ? z - z1 : 0.0;
  return dx * dx + dz * dz;
}

// **A tile of a field over many tiles** (`reach`): for sector `s`, the boxes whose zones reach the
// tile (`box_reach`), and the grid round the tile and those zones, URock's margins past them, on
// the sector's lattice from the world's origin (whole cells along and across the wind), so that two
// neighbouring tiles' grids are windows of one lattice and their zones fall on the same cells.
// `picked` is every box whose footprint stands in that grid (a box whose zones miss the tile is
// still solid where it stands). `marks`, empty or one byte a box of `all`, is set for every box
// this sector reads: those that made the grid and those that stand in it (the tile's key, W216).
// False when no box reaches the tile: the sector is the open response, nothing solved.
bool reach_grid(const gfx::WindFieldBuildDesc& d, std::span<const Box> all, f64 top_slice, u32 s,
                SectorGrid& g, Vector<Box>* picked, std::span<u8> marks = {}) noexcept {
  const SectorTo to = sector_to(s);
  g = SectorGrid{};
  g.ex_x = to.x, g.ex_z = to.z, g.ez_x = -to.z, g.ez_z = to.x;
  const f64 cx0 = static_cast<f64>(d.corner_x_mm) * 0.001;
  const f64 cz0 = static_cast<f64>(d.corner_z_mm) * 0.001;
  const f64 size_x = d.cell_m * d.nx, size_z = d.cell_m * d.nz;
  f64 p0 = 1e300, p1 = -1e300, q0 = 1e300, q1 = -1e300;
  for (u32 n = 0; n < 4; ++n) {
    const f64 wx = cx0 + ((n & 1u) ? size_x : 0.0), wz = cz0 + ((n & 2u) ? size_z : 0.0);
    const f64 p = wx * g.ex_x + wz * g.ex_z, q = wx * g.ez_x + wz * g.ez_z;
    p0 = std::min(p0, p), p1 = std::max(p1, p), q0 = std::min(q0, q), q1 = std::max(q1, q);
  }
  f64 lo_p = p0, hi_p = p1, lo_q = q0, hi_q = q1;
  bool any = false;
  for (const Box& b : all) {
    const f64 bound = reach_bound(b);
    if (rect_distance2(b.x, b.z, cx0, cz0, cx0 + size_x, cz0 + size_z) > bound * bound) continue;
    const Reach r = box_reach(b, s);
    if (r.reach_down() < p0 || r.reach_up() > p1 || r.across_max < q0 || r.across_min > q1)
      continue;
    any = true;
    if (!marks.empty()) marks[static_cast<usize>(&b - all.data())] = u8{1};
    lo_p = std::min(lo_p, r.reach_up()), hi_p = std::max(hi_p, r.lee);
    lo_q = std::min(lo_q, r.foot_min), hi_q = std::max(hi_q, r.foot_max);
  }
  if (!any) return false;
  const f64 cell = d.cell_m;
  const f64 gp = std::floor((lo_p - k_reach_along_m) / cell) * cell;
  const f64 gq = std::floor((lo_q - k_reach_across_m) / cell) * cell;
  g.desc.cell_m = cell;
  g.desc.cell_y_m = k_cell_y_m;
  g.desc.nx = static_cast<u32>(std::ceil((hi_p + k_reach_along_m - gp) / cell));
  g.desc.nz = static_cast<u32>(std::ceil((hi_q + k_reach_across_m - gq) / cell));
  const f64 gp1 = gp + cell * g.desc.nx, gq1 = gq + cell * g.desc.nz;
  f64 tallest = 0.0;
  // The grid's centre and half-diagonal in the world, for the same cheap rejection.
  const f64 mp = 0.5 * (gp + gp1), mq = 0.5 * (gq + gq1);
  const f64 mx = mp * g.ex_x + mq * g.ez_x, mz = mp * g.ex_z + mq * g.ez_z;
  const f64 half_diag = 0.5 * std::sqrt((gp1 - gp) * (gp1 - gp) + (gq1 - gq) * (gq1 - gq));
  for (const Box& b : all) {
    const f64 near = half_diag + std::sqrt(b.half_x * b.half_x + b.half_z * b.half_z) + 1.0;
    if ((b.x - mx) * (b.x - mx) + (b.z - mz) * (b.z - mz) > near * near) continue;
    const Reach r = box_reach(b, s);
    if (r.lee < gp || r.up > gp1 || r.foot_max < gq || r.foot_min > gq1) continue;
    tallest = std::max(tallest, b.height);
    if (picked != nullptr) picked->push_back(b);
    if (!marks.empty()) marks[static_cast<usize>(&b - all.data())] = u8{1};
  }
  g.desc.ny = std::max(
      4u, static_cast<u32>(std::ceil(std::max(k_top * tallest, 2.0 * top_slice) / k_cell_y_m)));
  g.desc.origin_x = gp * g.ex_x + gq * g.ez_x;
  g.desc.origin_z = gp * g.ex_z + gq * g.ez_z;
  g.desc.sector = s;
  g.desc.z0_m = d.z0_m;
  g.desc.ref_m = std::max(10.0, 2.0 * d.z0_m);
  // The resample's offsets are about the tile's corner, as the one-tile form's are.
  g.px_min = gp - (cx0 * g.ex_x + cz0 * g.ex_z);
  g.pz_min = gq - (cx0 * g.ez_x + cz0 * g.ez_z);
  return true;
}

SectorGrid sector_grid(const gfx::WindFieldBuildDesc& d, f64 tallest, f64 top_slice,
                       u32 s) noexcept {
  SectorGrid g;
  const SectorTo to = sector_to(s);
  g.ex_x = to.x, g.ex_z = to.z, g.ez_x = -to.z, g.ez_z = to.x;
  const f64 size_x = d.cell_m * d.nx, size_z = d.cell_m * d.nz;
  // The tile's corners in the wind's frame (about the tile's corner), and the grid round them.
  f64 px_min = 0.0, px_max = 0.0, pz_min = 0.0, pz_max = 0.0;
  for (u32 n = 0; n < 4; ++n) {
    const f64 wx = (n & 1u) ? size_x : 0.0, wz = (n & 2u) ? size_z : 0.0;
    const f64 px = wx * g.ex_x + wz * g.ex_z, pz = wx * g.ez_x + wz * g.ez_z;
    px_min = std::min(px_min, px), px_max = std::max(px_max, px);
    pz_min = std::min(pz_min, pz), pz_max = std::max(pz_max, pz);
  }
  px_min -= k_apron_up * tallest, px_max += k_apron_down * tallest;
  pz_min -= k_apron_side * tallest, pz_max += k_apron_side * tallest;
  const f64 cx0 = static_cast<f64>(d.corner_x_mm) * 0.001;
  const f64 cz0 = static_cast<f64>(d.corner_z_mm) * 0.001;
  g.desc.cell_m = d.cell_m;
  g.desc.cell_y_m = k_cell_y_m;
  g.desc.nx = static_cast<u32>(std::ceil((px_max - px_min) / d.cell_m));
  g.desc.nz = static_cast<u32>(std::ceil((pz_max - pz_min) / d.cell_m));
  g.desc.ny = std::max(
      4u, static_cast<u32>(std::ceil(std::max(k_top * tallest, 2.0 * top_slice) / k_cell_y_m)));
  g.desc.origin_x = cx0 + px_min * g.ex_x + pz_min * g.ez_x;
  g.desc.origin_z = cz0 + px_min * g.ex_z + pz_min * g.ez_z;
  g.desc.sector = s;
  g.desc.z0_m = d.z0_m;
  g.desc.ref_m = std::max(10.0, 2.0 * d.z0_m);
  g.px_min = px_min;
  g.pz_min = pz_min;
  return g;
}

// The boxes the build keeps, in the reference's terms.
void reference_boxes(const gfx::WindFieldBuildDesc& d, Vector<Box>& out) {
  out.clear();
  Box r;
  for (const gfx::WindFieldBox& b : d.boxes)
    if (reference_box(b, r)) out.push_back(r);
}

// Whether a box's height is within reach of any of the tile's blending heights: the boxes that loop
// looks at (a field over many tiles hands every tile the scene's every box; W271).
bool blend_reaches(const gfx::WindFieldBuildDesc& d, const Box& b) noexcept {
  const f64 cx0 = static_cast<f64>(d.corner_x_mm) * 0.001;
  const f64 cz0 = static_cast<f64>(d.corner_z_mm) * 0.001;
  const f64 reach = std::sqrt(b.half_x * b.half_x + b.half_z * b.half_z) + k_blend_reach * b.height;
  return rect_distance2(b.x, b.z, cx0, cz0, cx0 + d.cell_m * d.nx, cz0 + d.cell_m * d.nz) <=
         reach * reach;
}

// **What a built tile is kept under** (W216; wind_field.md, "A built tile kept and read back"): the
// hash of what `build_tile` reads of its desc, in a fixed order, every number by its bits, and
// `k_tile_version` for the arithmetic it reads them with. Read beside `build_tile`: an input it
// gains is gained here in the same commit, and `wind_field: a tile's key moves with each input its
// build reads` has a line for each.
//  - The boxes as the build takes them (`reference_box`: a height from its own base, a box with no
//    height or footprint left out), in the desc's order, since the wakes' product is taken in it.
//    The one-tile form reads them all; a tile of many reads those that make or stand in any
//    sector's grid and those its blending heights look at. The rest change no byte, since each of
//    those tests is of one box and the grid, and are left out, so a building raised across the city
//    costs no tile it does not reach.
//  - The slices as `layers_of` reads them, so none named is the pedestrian layer named.
//  - The ceiling, which moves no byte of a tile but decides whether there is one: a tile built
//    under a higher ceiling is not read where the build would refuse it.
// Left out: the stop and the sectors' callback, which move no byte. The terrain, the flora and the
// grass are not here because the build does not read them; a box's height already stands from the
// ground under it.
gfx::WindFieldTileKey tile_key(const gfx::WindFieldBuildDesc& d) {
  if (d.nx == 0 || d.nz == 0 || !(d.cell_m > 0.0)) return {};  // the build refuses it
  const auto number = [](u64 h, f64 v) { return hash_combine(h, std::bit_cast<u64>(v)); };
  constexpr std::string_view k_tag = "engine.wind_field.tile/field";
  u64 h = hash_bytes(k_tag.data(), k_tag.size());
  h = hash_combine(h, k_tile_version);
  h = hash_combine(h, static_cast<u64>(d.corner_x_mm));
  h = hash_combine(h, static_cast<u64>(d.corner_z_mm));
  h = hash_combine(h, d.nx);
  h = hash_combine(h, d.nz);
  h = number(h, d.cell_m);
  const std::span<const f64> layers = layers_of(d);
  h = hash_combine(h, layers.size());
  for (const f64 layer : layers)
    h = number(h, layer);
  h = number(h, d.ground_y);
  h = number(h, d.z0_m);
  h = hash_combine(h, d.max_sector_cells);
  h = hash_combine(h, d.reach ? 1u : 0u);
  h = hash_combine(h, d.multigrid ? 1u : 0u);
  Vector<Box> boxes;
  reference_boxes(d, boxes);
  const std::span<const Box> all(boxes.data(), boxes.size());
  Vector<u8> marks;
  marks.resize(boxes.size(), static_cast<u8>(d.reach ? 0 : 1));
  if (d.reach) {
    for (u32 s = 0; s < k_sectors; ++s) {
      SectorGrid g;
      (void)reach_grid(d, all, layers.back(), s, g, nullptr,
                       std::span<u8>(marks.data(), marks.size()));
    }
    for (u32 b = 0; b < boxes.size(); ++b)
      if (blend_reaches(d, boxes[b])) marks[b] = u8{1};
  }
  u32 read = 0;
  for (u32 b = 0; b < boxes.size(); ++b) {
    if (marks[b] == 0) continue;
    const Box& box = boxes[b];
    for (const f64 v : {box.x, box.z, box.half_x, box.half_z, box.height, box.axis_x, box.axis_z})
      h = number(h, v);
    ++read;
  }
  h = hash_combine(h, read);
  return gfx::WindFieldTileKey{h, k_tile_version};
}

// The largest sector grid's cells; 0 for a desc with no cells or no box (nothing is solved).
u64 largest_sector_cells(const gfx::WindFieldBuildDesc& d) noexcept {
  if (d.nx == 0 || d.nz == 0 || !(d.cell_m > 0.0)) return 0;
  const f64 top_slice = layers_of(d).back();
  u64 most = 0;
  if (d.reach) {
    Vector<Box> all;
    reference_boxes(d, all);
    for (u32 s = 0; s < k_sectors; ++s) {
      SectorGrid g;
      if (!reach_grid(d, std::span<const Box>(all.data(), all.size()), top_slice, s, g, nullptr))
        continue;
      most = std::max(most, u64{g.desc.nx} * g.desc.ny * g.desc.nz);
    }
    return most;
  }
  const f64 tallest = tallest_of(d);
  if (!(tallest > 0.0)) return 0;
  for (u32 s = 0; s < k_sectors; ++s) {
    const BlockDesc g = sector_grid(d, tallest, top_slice, s).desc;
    most = std::max(most, u64{g.nx} * g.ny * g.nz);
  }
  return most;
}

bool build_tile(const gfx::WindFieldBuildDesc& d, gfx::WindFieldTile& out,
                gfx::WindFieldBuildReport* report, std::string* error) {
  const auto start = std::chrono::steady_clock::now();
  out = gfx::WindFieldTile{};
  auto refuse = [error](const char* why) {
    if (error != nullptr) *error = why;
    return false;
  };
  if (d.nx == 0 || d.nz == 0 || !(d.cell_m > 0.0)) return refuse("the tile has no cells");
  // The slices: the desc's, ascending and over zero; none given is the pedestrian layer alone.
  const std::span<const f64> layers = layers_of(d);
  for (u32 l = 0; l < layers.size(); ++l)
    if (!(layers[l] > 0.0) || (l > 0 && !(layers[l] > layers[l - 1])))
      return refuse("the slices' heights are not ascending and over zero");
  // The build's own memory and time, before anything is allocated: every sector's grid under the
  // ceiling (the load refuses the same through `sector_cells`).
  const u64 wanted = largest_sector_cells(d);
  if (wanted > d.max_sector_cells) {
    if (error != nullptr)
      *error = "a sector's grid wants " + std::to_string(wanted) + " cells, over the ceiling of " +
               std::to_string(d.max_sector_cells);
    return false;
  }
  const f64 cx0 = static_cast<f64>(d.corner_x_mm) * 0.001;
  const f64 cz0 = static_cast<f64>(d.corner_z_mm) * 0.001;
  // The boxes in the reference's terms: each one's height from its own base (W271).
  Vector<Box> boxes;
  reference_boxes(d, boxes);
  f64 tallest = 0.0;
  for (const Box& b : boxes)
    tallest = std::max(tallest, b.height);
  out.corner_x_mm = d.corner_x_mm;
  out.corner_z_mm = d.corner_z_mm;
  out.nx = d.nx;
  out.nz = d.nz;
  out.cell_m = static_cast<f32>(d.cell_m);
  for (const f64 h : layers)
    out.layers_m.push_back(static_cast<f32>(h));
  out.ground_y = static_cast<f32>(d.ground_y);
  const u32 cells = d.nx * d.nz;
  const u32 slices = static_cast<u32>(layers.size());
  out.cells.resize(cells * slices * k_sectors, gfx::WindCell{});
  out.blend_m.resize(cells, u8{0});
  // The blending heights look only at the boxes whose reach meets the tile (`blend_reaches`).
  Vector<Box> near;
  for (const Box& b : boxes)
    if (blend_reaches(d, b)) near.push_back(b);
  for (u32 k = 0; k < d.nz; ++k)
    for (u32 i = 0; i < d.nx; ++i) {
      const f64 x = cx0 + (static_cast<f64>(i) + 0.5) * d.cell_m;
      const f64 z = cz0 + (static_cast<f64>(k) + 0.5) * d.cell_m;
      f64 h = 0.0;
      for (const Box& b : near) {
        const f64 r = std::sqrt(b.half_x * b.half_x + b.half_z * b.half_z);
        const f64 dx = x - b.x, dz = z - b.z;
        const f64 reach = r + k_blend_reach * b.height;
        if (dx * dx + dz * dz <= reach * reach) h = std::max(h, b.height);
      }
      out.blend_m[k * d.nx + i] = static_cast<u8>(std::min(std::ceil(h), 255.0));
    }
  gfx::WindFieldBuildReport rep;
  if (boxes.empty()) {
    // No obstacle: the open response everywhere (WindCell's defaults), nothing solved.
    if (report != nullptr) *report = rep;
    return true;
  }
  Vector<Box> picked;
  for (u32 s = 0; s < k_sectors; ++s) {
    SectorGrid g;
    if (d.reach) {
      picked.clear();
      // No box reaches the tile for this sector: its cells keep the open response.
      if (!reach_grid(d, std::span<const Box>(boxes.data(), boxes.size()), layers.back(), s, g,
                      &picked))
        continue;
    } else {
      g = sector_grid(d, tallest, layers.back(), s);
    }
    const f64 ex_x = g.ex_x, ex_z = g.ex_z, ez_x = g.ez_x, ez_z = g.ez_z;
    const f64 px_min = g.px_min, pz_min = g.pz_min;
    BlockDesc desc = g.desc;
    const Vector<Box>& used = d.reach ? picked : boxes;
    desc.boxes = used.data();
    desc.box_count = used.size();
    // The stop goes to the solve as it came (read before each sweep).
    desc.stop = d.stop;
    desc.stop_context = d.stop_context;
    desc.multigrid = d.multigrid;
    const auto sector_start = std::chrono::steady_clock::now();
    BlockField field;
    if (!build_block_field(desc, field, error)) return false;
    rep.cells_solved += u64{field.nx} * field.ny * field.nz;
    rep.sweeps_max = std::max(rep.sweeps_max, field.iterations);
    rep.zone_places += field.zone_places;
    rep.zone_visits += field.zone_visits;
    rep.sector_cells[s] = u64{field.nx} * field.ny * field.nz;
    rep.sector_sweeps[s] = field.iterations;
    rep.sector_cycles[s] = field.cycles;
    rep.cell_sweeps += field.cell_sweeps;
    rep.sector_zone_seconds[s] = field.zone_seconds;
    rep.sector_divergence[s] = field.divergence_after;
    rep.capped += field.iterations >= desc.max_iterations ? 1u : 0u;
    for (u32 k = 0; k < d.nz; ++k)
      for (u32 i = 0; i < d.nx; ++i) {
        const f64 wx = (static_cast<f64>(i) + 0.5) * d.cell_m;
        const f64 wz = (static_cast<f64>(k) + 0.5) * d.cell_m;
        const f64 px = wx * ex_x + wz * ex_z - px_min, pz = wx * ez_x + wz * ez_z - pz_min;
        const u32 gi = std::min(static_cast<u32>(std::max(px / d.cell_m, 0.0)), field.nx - 1);
        const u32 gk = std::min(static_cast<u32>(std::max(pz / d.cell_m, 0.0)), field.nz - 1);
        for (u32 l = 0; l < slices; ++l) {
          // The slice's height in the grid's layers' centres, linear between the two round it.
          const f64 j_at = std::max(layers[l] / k_cell_y_m - 0.5, 0.0);
          const u32 j0 = std::min(static_cast<u32>(j_at), field.ny - 1);
          const u32 j1 = std::min(j0 + 1, field.ny - 1);
          const f64 tj = std::clamp(j_at - static_cast<f64>(j0), 0.0, 1.0);
          const Response a = response_at(field, gi, j0, gk);
          const Response b = response_at(field, gi, j1, gk);
          Response r;
          r.along = a.along + (b.along - a.along) * tj;
          r.across = a.across + (b.across - a.across) * tj;
          r.up = a.up + (b.up - a.up) * tj;
          r.turbulence = a.turbulence + (b.turbulence - a.turbulence) * tj;
          bool clamped = false;
          const Encoded e = encode(r, &clamped);
          rep.clamped += clamped ? 1u : 0u;
          out.cells[((l * d.nz + k) * d.nx + i) * k_sectors + s] =
              gfx::WindCell{e.along, e.across, e.up, e.turbulence};
        }
      }
    rep.sector_seconds[s] =
        std::chrono::duration<f64>(std::chrono::steady_clock::now() - sector_start).count();
    if (d.sector_done != nullptr) d.sector_done(d.sector_context, s, rep);
  }
  rep.seconds = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
  if (report != nullptr) *report = rep;
  return true;
}

// The registrar: kept by the whole-archive link (CMakeLists.txt), as the scene generators' are.
const bool k_registered = gfx::add_wind_field_builder(
    gfx::WindFieldBuilder{"field", &build_tile, &largest_sector_cells, &tile_key});

}  // namespace

bool tile_builder_registered() noexcept { return k_registered; }

}  // namespace engine::wind_field
