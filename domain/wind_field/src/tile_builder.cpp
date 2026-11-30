// The field of one tile, written in gfx's format (domain/gfx/wind_place.h; W215): sixteen sectors,
// each the reference's build on a grid turned into that sector's wind over the tile and its apron,
// resampled onto the tile's cells at the pedestrian slice and encoded. Registered as the builder
// "field", which is how the renderer reaches it without linking this capability
// (docs/subsystems/wind_field.md, "The tile's build").
#include <domain/gfx/wind_place.h>
#include <domain/wind_field/wind_field.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

namespace engine::wind_field {

namespace {

// The apron a sector's grid takes round the tile, in heights of the tallest box: five upwind and
// three across (after Hertwig's 500 by 300 m behind a 100 m building; the design page), one
// downwind; and the grid's top at two and a half (the reference's cases stand at 2.5 H).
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

std::span<const f64> layers_of(const gfx::WindFieldBuildDesc& d) noexcept {
  return d.layers_m.empty() ? std::span<const f64>(&k_pedestrian_m, 1) : d.layers_m;
}

// The tallest box over the tile's ground, of those the build keeps.
f64 tallest_of(const gfx::WindFieldBuildDesc& d) noexcept {
  f64 tallest = 0.0;
  for (const gfx::WindFieldBox& b : d.boxes) {
    const f64 h = b.top_y - d.ground_y;
    if (!(h > 0.0) || !(b.half_x > 0.0) || !(b.half_z > 0.0)) continue;
    tallest = std::max(tallest, h);
  }
  return tallest;
}

// One sector's grid: the tile turned into the sector's wind plus its apron, to the grid's top. Its
// `px_min`, `pz_min` and axes are what the resample finds a tile cell's centre in it by.
struct SectorGrid {
  BlockDesc desc;
  f64 ex_x = 1.0, ex_z = 0.0, ez_x = 0.0, ez_z = 1.0;
  f64 px_min = 0.0, pz_min = 0.0;
};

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

// The largest sector grid's cells; 0 for a desc with no cells or no box (nothing is solved).
u64 largest_sector_cells(const gfx::WindFieldBuildDesc& d) noexcept {
  if (d.nx == 0 || d.nz == 0 || !(d.cell_m > 0.0)) return 0;
  const f64 tallest = tallest_of(d);
  if (!(tallest > 0.0)) return 0;
  const f64 top_slice = layers_of(d).back();
  u64 most = 0;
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
  // The boxes in the reference's terms: heights over the tile's ground.
  Vector<Box> boxes;
  f64 tallest = 0.0;
  for (const gfx::WindFieldBox& b : d.boxes) {
    const f64 h = b.top_y - d.ground_y;
    if (!(h > 0.0) || !(b.half_x > 0.0) || !(b.half_z > 0.0)) continue;
    boxes.push_back(Box{b.x, b.z, b.half_x, b.half_z, h, b.axis_x, b.axis_z});
    tallest = std::max(tallest, h);
  }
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
  for (u32 k = 0; k < d.nz; ++k)
    for (u32 i = 0; i < d.nx; ++i) {
      const f64 x = cx0 + (static_cast<f64>(i) + 0.5) * d.cell_m;
      const f64 z = cz0 + (static_cast<f64>(k) + 0.5) * d.cell_m;
      f64 h = 0.0;
      for (const Box& b : boxes) {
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
  for (u32 s = 0; s < k_sectors; ++s) {
    const SectorGrid g = sector_grid(d, tallest, layers.back(), s);
    const f64 ex_x = g.ex_x, ex_z = g.ex_z, ez_x = g.ez_x, ez_z = g.ez_z;
    const f64 px_min = g.px_min, pz_min = g.pz_min;
    BlockDesc desc = g.desc;
    desc.boxes = boxes.data();
    desc.box_count = boxes.size();
    BlockField field;
    if (!build_block_field(desc, field, error)) return false;
    rep.cells_solved += u64{field.nx} * field.ny * field.nz;
    rep.sweeps_max = std::max(rep.sweeps_max, field.iterations);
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
  }
  rep.seconds = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
  if (report != nullptr) *report = rep;
  return true;
}

// The registrar: kept by the whole-archive link (CMakeLists.txt), as the scene generators' are.
const bool k_registered =
    gfx::add_wind_field_builder(gfx::WindFieldBuilder{"field", &build_tile, &largest_sector_cells});

}  // namespace

bool tile_builder_registered() noexcept { return k_registered; }

}  // namespace engine::wind_field
