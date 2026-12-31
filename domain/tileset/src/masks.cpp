// The mask level (masks.h; docs/subsystems/tileset.md, "The mask level"). Every decision is
// integers or f64 polynomials and square roots — no libm call — so a level is the same bytes from
// every toolchain, as the heights are (determinism_tests.cpp pins it).
#include "archive.h"
#include "records.h"

#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/schema/json_reflect.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/tileset/masks.h>
#include <foundation/image/decode.h>
#include <foundation/image/png.h>
#include <foundation/io/mapped_file.h>
#include <foundation/io/vfs.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <span>

namespace engine::tileset {

namespace {

i64 floor_div(i64 a, i64 b) noexcept { return scene_gen::mask_floor_div(a, b); }

// **A version-1 manifest's budget, dropped unread** (T127; tileset.schema, `MaskLevelManifest`):
// it named the scene's `resident_mib` of the cook, which the reader then held the level to, so a
// figure raised after a refusal did nothing until the level was deleted. Version 2 carries none;
// a level cooked before it is read as it stands, with nothing recooked (its records never held the
// figure, which is why `k_mask_version` does not move).
bool migrate_manifest_1(JsonValue& object, schema::ReadContext&) {
  if (object.is_object()) object.as_object().erase(std::string("resident_mib"));
  return true;
}
[[maybe_unused]] const bool k_manifest_migration = [] {
  schema::MigrationRegistry::global().add(
      {"engine.tileset.MaskLevelManifest", 1, &migrate_manifest_1});
  return true;
}();

std::string hex(u64 v) {
  char text[17];
  std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(v));
  return std::string(text);
}

std::string resolve(std::string_view dir, const std::string& path) {
  return path.empty() || io::is_absolute_path(path) || dir.empty() ? path
                                                                   : io::join_path(dir, path);
}

// ---- deterministic arithmetic -------------------------------------------------------------------

constexpr f64 k_pi = 3.14159265358979323846;

// sin and cos by their series on [0, pi/2 + a little]: the angles a prior names. Polynomials only,
// so every toolchain computes the same thresholds (no libm in a decision).
f64 series_sin(f64 x) noexcept {
  f64 term = x, sum = x;
  for (u32 n = 1; n < 14; ++n) {
    term *= -x * x / static_cast<f64>((2 * n) * (2 * n + 1));
    sum += term;
  }
  return sum;
}
f64 series_cos(f64 x) noexcept {
  f64 term = 1, sum = 1;
  for (u32 n = 1; n < 14; ++n) {
    term *= -x * x / static_cast<f64>((2 * n - 1) * (2 * n));
    sum += term;
  }
  return sum;
}
// The slope gradient (rise over run) of an angle in degrees, clamped below vertical.
f64 slope_of_deg(f64 deg) noexcept {
  const f64 d = std::clamp(deg, 0.0, 89.5);
  const f64 r = d * (k_pi / 180.0);
  return series_sin(r) / series_cos(r);
}
f64 smoothstep(f64 lo, f64 hi, f64 v) noexcept {
  if (hi <= lo) return v >= hi ? 1.0 : 0.0;
  const f64 t = std::clamp((v - lo) / (hi - lo), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}
u32 quantize(f64 w) noexcept {
  const f64 q = w * 255.0 + 0.5;
  return q <= 0.0 ? 0u : (q >= 255.0 ? 255u : static_cast<u32>(q));
}

// ---- the inputs, resolved for evaluation --------------------------------------------------------

struct Image {
  u32 w = 0, h = 0;
  Vector<u8> r;  // the R channel, rows top first: row 0 is the map frame's z0 edge
};

struct Region {
  Vector<f64> x, z;  // metres; empty for a circle and for cells
  f64 cx = 0, cz = 0, radius = 0;
  // W224: an outline of cells (`TerrainMaskCells`): which cells are in, row by row, and the edges
  // between a cell in and one out (or the grid's border), indexed by where they lie so a point
  // finds its nearest by bisection: on each line of constant z (k = 0 .. nz, `h_first[k]` to
  // `h_first[k + 1]`) the edges merged along it, [from, to) in cells, sorted; and in each row
  // (j = 0 .. nz - 1, `v_first[j]` to `v_first[j + 1]`) the lines of constant x an edge crosses it
  // on, sorted. `cap` is the farthest distance that changes what the region lays
  // (`cells_distance`).
  bool cells = false;
  f64 gx = 0, gz = 0, cell = 0, cap = 0;
  u32 nx = 0, nz = 0;
  Vector<u8> in;
  Vector<u32> h_first, h_from, h_to, v_first, v_x;
  f64 min_x = 0, max_x = 0, min_z = 0, max_z = 0;  // the outline's box
  f64 reach = 0;                                   // how far outside it anything is laid
  i32 material = -1, base = -1, bed = -1, margin = -1;
  f64 feather = 0, margin_m = 0, wet_m = 0;
};

struct Field {
  const TileSet* set = nullptr;
  const MaskInputs* in = nullptr;
  u32 palette = 0;
  // priors
  bool priors = false;
  i32 soil = -1, scree = -1, bedrock = -1, snow = -1;
  f64 scree_lo = 0, scree_hi = 0, rock_lo = 0, rock_hi = 0, sluff_lo = 0, sluff_hi = 0;
  f64 snowline = 0, snow_blend = 0, snow_aspect = 0, pole_x = 0, pole_z = -1;
  Vector<Image> paints;
  Vector<i32> paint_layer;
  Image index;
  Vector<i32> index_layer;
  bool has_index = false;
  Vector<Region> regions;
  Vector<u32> all_regions;  // 0 .. regions - 1: what a point asked alone evaluates
};

i32 layer_of(const MaskInputs& in, const std::string& name) {
  if (name.empty()) return -1;
  for (u32 i = 0; i < in.palette.size(); ++i)
    if (in.palette[i] == name) return static_cast<i32>(i);
  return -2;
}

bool read_r(const std::string& path, Image& out, std::string& error) {
  image::Image decoded;
  std::string why;
  if (image::read_image(path, decoded, 4, &why) != io::Status::Ok) {
    error = "terrain.masks: the image '" + path + "' does not read: " + why;
    return false;
  }
  out.w = decoded.width;
  out.h = decoded.height;
  out.r.resize(static_cast<u32>(out.w) * out.h);
  for (u32 p = 0; p < out.r.size(); ++p)
    out.r[p] = decoded.pixels[p * 4];
  return true;
}

// The image at map-frame (u, v), texel centres at (i + 0.5) / w, the edge clamped: the GPU's
// bilinear filter over the same texels, in f64.
f64 bilinear(const Image& img, f64 u, f64 v) noexcept {
  const f64 fx = std::clamp(u * img.w - 0.5, 0.0, static_cast<f64>(img.w - 1));
  const f64 fz = std::clamp(v * img.h - 0.5, 0.0, static_cast<f64>(img.h - 1));
  const u32 x0 = static_cast<u32>(fx), z0 = static_cast<u32>(fz);
  const u32 x1 = std::min(x0 + 1, img.w - 1), z1 = std::min(z0 + 1, img.h - 1);
  const f64 ax = fx - x0, az = fz - z0;
  const auto at = [&](u32 x, u32 z) { return img.r[static_cast<u32>(z) * img.w + x] / 255.0; };
  return (at(x0, z0) * (1 - ax) + at(x1, z0) * ax) * (1 - az) +
         (at(x0, z1) * (1 - ax) + at(x1, z1) * ax) * az;
}
u32 nearest(const Image& img, f64 u, f64 v) noexcept {
  const i64 x = std::clamp<i64>(static_cast<i64>(u * img.w >= 0 ? u * img.w : -1), 0, img.w - 1);
  const i64 z = std::clamp<i64>(static_cast<i64>(v * img.h >= 0 ? v * img.h : -1), 0, img.h - 1);
  return img.r[static_cast<u32>(z) * img.w + static_cast<u32>(x)];
}

// The first index in the sorted `xs[first, last)` whose value is at or above `u`, by bisection.
u32 first_at_or_above(const Vector<u32>& xs, u32 first, u32 last, f64 u) noexcept {
  while (first < last) {
    const u32 mid = first + (last - first) / 2;
    if (static_cast<f64>(xs[mid]) < u)
      first = mid + 1;
    else
      last = mid;
  }
  return first;
}

// W224: an outline of cells. Inside is the cell under the point (a point on a cell's low edge is
// that cell's), the distance the nearest edge between a cell in and one out, whatever piece or
// hole it bounds — **found no farther than `cap`**, past which every share the region lays has
// saturated (`evaluate`: the feather inward, the margin and the wet band outward), so a farther
// edge would lay the same weights to the bit. The search visits the lines and rows within `cap`
// of the point and bisects each one, about 2 (cap / cell + 2) bisections of 12 steps at most at
// the 4,096 a side `validate_mask_inputs` allows, however long or ragged the shore.
f64 cells_distance(const Region& r, f64 x, f64 z) noexcept {
  // A cast of a value at or above zero is its floor: no libm call, as the file's head says.
  const f64 u = (x - r.gx) / r.cell;
  const f64 v = (z - r.gz) / r.cell;
  const bool on_grid = u >= 0 && v >= 0 && u < static_cast<f64>(r.nx) && v < static_cast<f64>(r.nz);
  const bool inside = on_grid && r.in[static_cast<u32>(v) * r.nx + static_cast<u32>(u)] != 0;
  f64 best = r.cap * r.cap;
  const f64 span = r.cap / r.cell + 1.0;
  const f64 rows = static_cast<f64>(r.nz);
  const u32 lo = static_cast<u32>(std::min(rows, std::max(0.0, v - span)));
  const u32 hi = static_cast<u32>(std::min(rows, std::max(0.0, v + span)));
  // The edges along the lines of constant z: the merged one starting at or before the point's u,
  // and the next.
  for (u32 k = lo; k <= hi; ++k) {
    const f64 dz = z - (r.gz + static_cast<f64>(k) * r.cell);
    const f64 dz2 = dz * dz;
    if (dz2 >= best) continue;
    const u32 first = r.h_first[k], last = r.h_first[k + 1];
    const u32 at = first_at_or_above(r.h_from, first, last, u);
    for (u32 s = at > first ? at - 1 : at; s < last && s <= at; ++s) {
      const f64 a = r.gx + static_cast<f64>(r.h_from[s]) * r.cell;
      const f64 b = r.gx + static_cast<f64>(r.h_to[s]) * r.cell;
      const f64 dx = x < a ? a - x : (x > b ? x - b : 0.0);
      best = std::min(best, dx * dx + dz2);
    }
  }
  // The edges along the lines of constant x, row by row: the nearest on either side of u.
  const u32 row_end = std::min(hi + 1, r.nz);
  for (u32 j = lo; j < row_end; ++j) {
    const f64 z0 = r.gz + static_cast<f64>(j) * r.cell, z1 = z0 + r.cell;
    const f64 dz = z < z0 ? z0 - z : (z > z1 ? z - z1 : 0.0);
    const f64 dz2 = dz * dz;
    if (dz2 >= best) continue;
    const u32 first = r.v_first[j], last = r.v_first[j + 1];
    const u32 at = first_at_or_above(r.v_x, first, last, u);
    for (u32 s = at > first ? at - 1 : at; s < last && s <= at; ++s) {
      const f64 dx = x - (r.gx + static_cast<f64>(r.v_x[s]) * r.cell);
      best = std::min(best, dx * dx + dz2);
    }
  }
  const f64 d = std::sqrt(best);
  return inside ? d : -d;
}

// Signed distance to the outline, metres: positive inside.
f64 signed_distance(const Region& r, f64 x, f64 z) noexcept {
  if (r.cells) return cells_distance(r, x, z);
  if (r.x.empty()) {
    const f64 dx = x - r.cx, dz = z - r.cz;
    return r.radius - std::sqrt(dx * dx + dz * dz);
  }
  f64 best = 1e300;
  bool inside = false;
  const u32 n = r.x.size();
  for (u32 i = 0, j = n - 1; i < n; j = i++) {
    const f64 ax = r.x[j], az = r.z[j], bx = r.x[i], bz = r.z[i];
    if (((bz > z) != (az > z)) && (x < (ax - bx) * (z - bz) / (az - bz) + bx)) inside = !inside;
    const f64 ex = bx - ax, ez = bz - az;
    const f64 len2 = ex * ex + ez * ez;
    const f64 t = len2 > 0 ? std::clamp(((x - ax) * ex + (z - az) * ez) / len2, 0.0, 1.0) : 0.0;
    const f64 px = ax + t * ex - x, pz = az + t * ez - z;
    best = std::min(best, px * px + pz * pz);
  }
  const f64 d = std::sqrt(best);
  return inside ? d : -d;
}

bool make_field(const TileSet& set, const MaskInputs& in, Field& f, std::string& error) {
  if (!validate_mask_inputs(in, error)) return false;
  f.set = &set;
  f.in = &in;
  f.palette = in.palette.size();
  const scene::TerrainMasks& m = in.masks;
  if (m.priors.has_value()) {
    const scene::TerrainMaskPriors& p = *m.priors;
    f.priors = true;
    f.soil = layer_of(in, p.soil);
    f.scree = layer_of(in, p.scree);
    f.bedrock = layer_of(in, p.bedrock);
    f.snow = layer_of(in, p.snow);
    const auto d = [](f32 v) { return static_cast<f64>(v); };
    const f64 b = d(p.slope_blend_deg);
    f.scree_lo = slope_of_deg(d(p.scree_deg) - b);
    f.scree_hi = slope_of_deg(d(p.scree_deg) + b);
    f.rock_lo = slope_of_deg(d(p.bedrock_deg) - b);
    f.rock_hi = slope_of_deg(d(p.bedrock_deg) + b);
    f.sluff_lo = slope_of_deg(d(p.snow_max_deg) - b);
    f.sluff_hi = slope_of_deg(d(p.snow_max_deg) + b);
    f.snowline = d(p.snowline_m);
    f.snow_blend = d(p.snow_blend_m);
    f.snow_aspect = d(p.snow_aspect_m);
    const f64 len = std::sqrt(d(p.pole_x) * d(p.pole_x) + d(p.pole_z) * d(p.pole_z));
    f.pole_x = d(p.pole_x) / len;
    f.pole_z = d(p.pole_z) / len;
  }
  for (const scene::TerrainMaskPaint& paint : m.paint) {
    Image img;
    if (!read_r(paint.image, img, error)) return false;
    f.paints.push_back(std::move(img));
    f.paint_layer.push_back(layer_of(in, paint.material));
  }
  if (m.index.has_value()) {
    if (!read_r(m.index->image, f.index, error)) return false;
    f.has_index = true;
    for (const std::string& name : m.index->materials)
      f.index_layer.push_back(layer_of(in, name));
  }
  for (const scene::TerrainMaskRegion& src : m.regions) {
    Region r;
    if (src.cells.has_value()) {
      // W224: the cells in, then every edge between a cell in and one out merged along its line,
      // and the box of the cells in (validate_mask_inputs has held the runs to the grid).
      const scene::TerrainMaskCells& c = *src.cells;
      r.cells = true;
      r.gx = c.corner.x;
      r.gz = c.corner.z;
      r.cell = static_cast<f64>(c.cell_m);
      r.nx = c.nx;
      r.nz = c.nz;
      r.in.assign(c.nx * c.nz, u8{0});
      u32 at = 0;
      for (u32 k = 0; k < c.runs.size(); ++k) {
        for (u32 i = 0; i < c.runs[k]; ++i)
          r.in[at + i] = static_cast<u8>(k % 2);
        at += c.runs[k];
      }
      const auto in_at = [&](i64 x, i64 z) {
        return x >= 0 && z >= 0 && x < i64{r.nx} && z < i64{r.nz} &&
               r.in[static_cast<u32>(z) * r.nx + static_cast<u32>(x)] != 0;
      };
      // Lines of constant z (k = 0 .. nz) between rows k - 1 and k, each edge merged along it;
      // then, row by row, the lines of constant x (0 .. nx) an edge crosses the row on. Both come
      // out sorted, which is what `cells_distance` bisects.
      for (u32 k = 0; k <= r.nz; ++k) {
        r.h_first.push_back(static_cast<u32>(r.h_from.size()));
        const i64 ik = static_cast<i64>(k);
        i64 start = -1;
        for (u32 a = 0; a <= r.nx; ++a) {
          const i64 ia = static_cast<i64>(a);
          const bool edge = a < r.nx && in_at(ia, ik - 1) != in_at(ia, ik);
          if (edge && start < 0) start = ia;
          if (!edge && start >= 0) {
            r.h_from.push_back(static_cast<u32>(start));
            r.h_to.push_back(a);
            start = -1;
          }
        }
      }
      r.h_first.push_back(static_cast<u32>(r.h_from.size()));
      for (u32 j = 0; j < r.nz; ++j) {
        r.v_first.push_back(static_cast<u32>(r.v_x.size()));
        const i64 ij = static_cast<i64>(j);
        for (u32 a = 0; a <= r.nx; ++a) {
          const i64 ia = static_cast<i64>(a);
          if (in_at(ia - 1, ij) != in_at(ia, ij)) r.v_x.push_back(a);
        }
      }
      r.v_first.push_back(static_cast<u32>(r.v_x.size()));
      r.min_x = r.min_z = 1e300;
      r.max_x = r.max_z = -1e300;
      for (u32 z = 0; z < r.nz; ++z)
        for (u32 x = 0; x < r.nx; ++x) {
          if (r.in[z * r.nx + x] == 0) continue;
          r.min_x = std::min(r.min_x, r.gx + static_cast<f64>(x) * r.cell);
          r.max_x = std::max(r.max_x, r.gx + static_cast<f64>(x + 1) * r.cell);
          r.min_z = std::min(r.min_z, r.gz + static_cast<f64>(z) * r.cell);
          r.max_z = std::max(r.max_z, r.gz + static_cast<f64>(z + 1) * r.cell);
        }
    } else if (src.radius_m > 0) {
      r.cx = src.center.x;
      r.cz = src.center.z;
      r.radius = static_cast<f64>(src.radius_m);
      r.min_x = r.cx - r.radius;
      r.max_x = r.cx + r.radius;
      r.min_z = r.cz - r.radius;
      r.max_z = r.cz + r.radius;
    } else {
      r.min_x = r.min_z = 1e300;
      r.max_x = r.max_z = -1e300;
      for (const WorldPos& p : src.polygon) {
        r.x.push_back(p.x);
        r.z.push_back(p.z);
        r.min_x = std::min(r.min_x, p.x);
        r.max_x = std::max(r.max_x, p.x);
        r.min_z = std::min(r.min_z, p.z);
        r.max_z = std::max(r.max_z, p.z);
      }
    }
    r.material = layer_of(in, src.material);
    r.base = layer_of(in, src.base);
    r.bed = layer_of(in, src.bed);
    r.margin = layer_of(in, src.margin);
    r.feather = static_cast<f64>(src.feather_m);
    r.margin_m = r.margin >= 0 ? static_cast<f64>(src.margin_m) : 0.0;
    r.wet_m = static_cast<f64>(src.wet_m);
    r.reach = std::max(r.margin_m, r.wet_m);
    r.cap = std::max(r.feather, r.reach) + 1.0;  // W224: see `cells_distance`
    f.regions.push_back(std::move(r));
    f.all_regions.push_back(f.all_regions.size());
  }
  return true;
}

// Inward coverage: 1 at `feather` inside, 0 at the outline, a hard step with no feather.
f64 inside_share(f64 d, f64 feather) noexcept {
  if (feather <= 0) return d >= 0 ? 1.0 : 0.0;
  return smoothstep(0.0, feather, d);
}

void lay(Vector<f64>& w, i32 layer, f64 share) noexcept {
  if (layer < 0 || share <= 0) return;
  for (f64& v : w)
    v *= 1.0 - share;
  w[static_cast<u32>(layer)] += share;
}

// The ground the priors read at a point, millimetres: the point and its four neighbours one step
// away along x and z — `TileSet::point_mm` at each, whether asked one at a time or read from a
// tile's window (`TileSet::surface_mm`), which are the same values to the bit.
struct Stencil {
  f64 h = 0, x_lo = 0, x_hi = 0, z_lo = 0, z_hi = 0;
};
Stencil stencil_at(const TileSet& set, i64 x_mm, i64 z_mm, i64 step_mm) noexcept {
  return {set.point_mm(x_mm, z_mm), set.point_mm(x_mm - step_mm, z_mm),
          set.point_mm(x_mm + step_mm, z_mm), set.point_mm(x_mm, z_mm - step_mm),
          set.point_mm(x_mm, z_mm + step_mm)};
}
// The ground for a point asked alone: its stencil when the priors read one, else nothing read.
Stencil point_stencil(const Field& f, i64 x_mm, i64 z_mm, i64 step_mm) noexcept {
  return f.priors ? stencil_at(*f.set, x_mm, z_mm, step_mm) : Stencil{};
}

// Whether region `r` can lay anything at a point in [x0, x1] x [z0, z1] metres: the point test of
// `evaluate` below, for the box's nearest corner, so a region this refuses is one every point of
// the box would find outside its reach.
bool region_reaches(const Region& r, f64 x0, f64 x1, f64 z0, f64 z1) noexcept {
  const f64 reach = r.reach + 1.0;
  return !(x1 < r.min_x - reach || x0 > r.max_x + reach || z1 < r.min_z - reach ||
           z0 > r.max_z + reach);
}

// The composite at one point: priors, paints, the index, the regions, each over the last.
// `active` lists the regions that can reach the point, in the block's order (every region, for a
// point asked alone; those whose box reaches the tile, for a tile's — the others' distance is the
// same -1e300 either way, and laying a share of 0 changes nothing). `region_d` is indexed by
// region and only `active`'s entries are written.
void evaluate(const Field& f, i64 x_mm, i64 z_mm, i64 step_mm, const Stencil& ground,
              std::span<const u32> active, Vector<f64>& w, f64& wet, Vector<f64>& region_d) {
  w.assign(f.palette, 0.0);
  wet = 0.0;
  const f64 xm = static_cast<f64>(x_mm) / 1000.0;
  const f64 zm = static_cast<f64>(z_mm) / 1000.0;
  region_d.resize(f.regions.size());
  for (const u32 i : active) {
    const Region& r = f.regions[i];
    const f64 reach = r.reach + 1.0;
    region_d[i] =
        xm < r.min_x - reach || xm > r.max_x + reach || zm < r.min_z - reach || zm > r.max_z + reach
            ? -1e300
            : signed_distance(r, xm, zm);
  }
  if (f.priors) {
    const f64 h = ground.h;
    const f64 gx = (ground.x_hi - ground.x_lo) / static_cast<f64>(2 * step_mm);
    const f64 gz = (ground.z_hi - ground.z_lo) / static_cast<f64>(2 * step_mm);
    const f64 g = std::sqrt(gx * gx + gz * gz);
    const f64 rock = smoothstep(f.rock_lo, f.rock_hi, g);
    const f64 scree = smoothstep(f.scree_lo, f.scree_hi, g) * (1.0 - rock);
    const f64 soil = 1.0 - rock - scree;
    // Facing the pole: the downhill direction (-gradient) along the pole's, fading out on the flat.
    const f64 facing = std::clamp(-(gx * f.pole_x + gz * f.pole_z) / std::max(g, 0.1), -1.0, 1.0);
    const f64 line = f.snowline - f.snow_aspect * facing;
    const f64 snow =
        f.snow < 0 ? 0.0
                   : smoothstep(line - 0.5 * f.snow_blend, line + 0.5 * f.snow_blend, h / 1000.0) *
                         (1.0 - smoothstep(f.sluff_lo, f.sluff_hi, g));
    // A region's `base` stands in for the soil inside it.
    f64 soil_left = soil;
    for (const u32 i : active) {
      const Region& r = f.regions[i];
      if (r.base < 0) continue;
      const f64 share = inside_share(region_d[i], r.feather);
      if (share <= 0) continue;
      w[static_cast<u32>(r.base)] += (1.0 - snow) * soil_left * share;
      soil_left *= 1.0 - share;
    }
    if (f.soil >= 0) w[static_cast<u32>(f.soil)] += (1.0 - snow) * soil_left;
    if (f.scree >= 0) w[static_cast<u32>(f.scree)] += (1.0 - snow) * scree;
    if (f.bedrock >= 0) w[static_cast<u32>(f.bedrock)] += (1.0 - snow) * rock;
    if (f.snow >= 0) w[static_cast<u32>(f.snow)] += snow;
  } else {
    // **With no priors the whole ground is the soil a `base` stands in for** (T109): there is no
    // scree, bedrock or snow to keep, so a region's base lays its share of everything under the
    // paints, as it would on flat ground below the snowline with a soil role. Before T109 a base
    // with no priors laid nothing and said nothing, and the ground palette showed through.
    f64 soil_left = 1.0;
    for (const u32 i : active) {
      const Region& r = f.regions[i];
      if (r.base < 0) continue;
      const f64 share = inside_share(region_d[i], r.feather);
      if (share <= 0) continue;
      w[static_cast<u32>(r.base)] += soil_left * share;
      soil_left *= 1.0 - share;
    }
  }
  const MaskInputs& in = *f.in;
  const f64 u = static_cast<f64>(x_mm - in.map_x0_mm) / static_cast<f64>(in.map_size_mm);
  const f64 v = static_cast<f64>(z_mm - in.map_z0_mm) / static_cast<f64>(in.map_size_mm);
  for (u32 i = 0; i < f.paints.size(); ++i)
    lay(w, f.paint_layer[i], bilinear(f.paints[i], u, v));
  if (f.has_index) {
    const u32 code = nearest(f.index, u, v);
    if (code < f.index_layer.size()) lay(w, f.index_layer[code], 1.0);
  }
  for (const u32 i : active) {
    const Region& r = f.regions[i];
    const f64 d = region_d[i];
    if (d <= -1e299) continue;
    if (r.margin >= 0 && r.margin_m > 0) lay(w, r.margin, smoothstep(-r.margin_m, 0.0, d));
    if (r.bed >= 0) lay(w, r.bed, inside_share(d, r.feather));
    if (r.material >= 0) lay(w, r.material, inside_share(d, r.feather));
    if (r.wet_m > 0) wet = std::max(wet, d >= 0 ? 1.0 : std::clamp(1.0 + d / r.wet_m, 0.0, 1.0));
  }
}

// A tile's record in the level's archive is `MaskHeader` (records.h), then the words.

using archive::tile_key;

u32 record_bytes(u32 cells) noexcept {
  return static_cast<u32>(sizeof(MaskHeader)) + scene_gen::mask_tile_words(cells) * 4;
}

// The mips of one channel (or the wetness): mip m's point is mip 0's filtered over the points its
// cell spans — weights 1, 2, ..., 2, 1 (the box over the cell, as the height chain's) — except
// along an axis where it lies on the tile's edge, where it is mip 0's edge point alone, so both
// tiles holding an edge compute it from the points they share. Integers, rounded half up.
void fill_mips(u32 cells, Vector<u32>& points) {
  const u32 n0 = cells + 1;
  const u32 mips = scene_gen::mask_mips(cells);
  for (u32 m = 1; m < mips; ++m) {
    const u32 side = scene_gen::mask_mip_side(cells, m);
    const u32 base = scene_gen::mask_mip_offset(cells, m);
    const i64 r = i64{1} << m;
    const i64 half = r / 2;
    for (u32 b = 0; b < side; ++b) {
      for (u32 a = 0; a < side; ++a) {
        const bool edge_x = a == 0 || a == side - 1;
        const bool edge_z = b == 0 || b == side - 1;
        const i64 cx = static_cast<i64>(a) * r, cz = static_cast<i64>(b) * r;
        const i64 hx = edge_x ? 0 : half, hz = edge_z ? 0 : half;
        u64 sum = 0, den = 0;
        for (i64 dz = -hz; dz <= hz; ++dz) {
          const u64 wz = hz == 0 ? 1 : (dz == -hz || dz == hz ? 1 : 2);
          for (i64 dx = -hx; dx <= hx; ++dx) {
            const u64 wx = hx == 0 ? 1 : (dx == -hx || dx == hx ? 1 : 2);
            sum += wx * wz * points[static_cast<u32>((cz + dz) * n0 + (cx + dx))];
            den += wx * wz;
          }
        }
        points[base + b * side + a] = static_cast<u32>((2 * sum + den) / (2 * den));
      }
    }
  }
}

}  // namespace

bool mask_inputs(const scene::Terrain& entry, std::string_view dir, MaskInputs& out,
                 std::string& error) {
  out = MaskInputs{};
  if (!entry.masks.has_value()) {
    error = "terrain.masks: the terrain has no masks block";
    return false;
  }
  if (!entry.materials.has_value()) {
    error = "terrain.masks: masks weigh the palette of terrain.materials, which the terrain lacks";
    return false;
  }
  out.masks = *entry.masks;
  for (auto& paint : out.masks.paint)
    paint.image = resolve(dir, paint.image);
  if (out.masks.index.has_value()) out.masks.index->image = resolve(dir, out.masks.index->image);
  for (const auto& layer : entry.materials->layers)
    out.palette.push_back(layer.name);
  out.budget = entry.materials->layer_budget;
  const i64 extent = static_cast<i64>(static_cast<f64>(entry.extent) * 1000.0 + 0.5);
  out.map_x0_mm = -extent;
  out.map_z0_mm = -extent;
  out.map_size_mm = 2 * extent;
  return true;
}

bool validate_mask_inputs(const MaskInputs& in, std::string& error) {
  const auto fail = [&](const std::string& why) {
    error = "terrain.masks: " + why;
    return false;
  };
  const scene::TerrainMasks& m = in.masks;
  if (m.spacing_mm < 250 || m.spacing_mm > 4000)
    return fail("spacing_mm must be 250 to 4000 (a quarter metre to four metres)");
  if (m.tile_cells < 4 || m.tile_cells > 256 || (m.tile_cells & (m.tile_cells - 1)) != 0)
    return fail("tile_cells must be a power of two from 4 to 256, so every mip halves a tile");
  if (in.budget < 1 || in.budget > scene_gen::k_mask_channels)
    return fail(
        "materials.layer_budget is the per-tile budget with masks and must be 1 to 4 (a mask texel "
        "carries four weights); set it");
  if (in.palette.empty() || in.palette.size() > scene_gen::k_mask_max_palette)
    return fail("the palette (materials.layers) must hold 1 to 254 layers");
  for (u32 i = 0; i < in.palette.size(); ++i) {
    if (in.palette[i].empty()) return fail("every palette layer needs a name the masks can use");
    for (u32 j = 0; j < i; ++j)
      if (in.palette[j] == in.palette[i])
        return fail("the palette names \"" + in.palette[i] + "\" twice");
  }
  if (in.map_size_mm <= 0) return fail("the terrain's map frame (its extent) is empty");
  const auto known = [&](const std::string& name, const std::string& where) {
    if (layer_of(in, name) == -2)
      return fail(where + " names \"" + name + "\", which the palette does not have");
    return true;
  };
  const auto unit = [](f32 v) { return v >= 0 && v <= 1; };
  if (!unit(m.wetness) || !unit(m.height_blend))
    return fail("wetness and height_blend must be in [0, 1]");
  if (m.resident_mib < 1 || m.resident_mib > 65536) return fail("resident_mib must be 1 to 65536");
  if (m.priors.has_value()) {
    const scene::TerrainMaskPriors& p = *m.priors;
    for (const auto* name : {&p.soil, &p.scree, &p.bedrock, &p.snow})
      if (!known(*name, "priors")) return false;
    // A role has no default layer: an empty one is off. A block with every role off lays nothing
    // a block left out would not, so it is a scene that expected defaults (T109), refused by name.
    if (p.soil.empty() && p.scree.empty() && p.bedrock.empty() && p.snow.empty())
      return fail(
          "priors names no role: soil, scree, bedrock and snow are all empty, and a role has no "
          "default layer, so the priors would lay nothing; name the palette layer of each role "
          "wanted (\"soil\": \"meadow\", ...), or leave priors out");
    if (!(p.slope_blend_deg >= 0 && p.slope_blend_deg <= 15 && p.scree_deg > 0 &&
          p.bedrock_deg > p.scree_deg && p.bedrock_deg < 90 && p.snow_max_deg > 0 &&
          p.snow_max_deg <= 90))
      return fail(
          "priors: slope_blend_deg must be 0 to 15 and 0 < scree_deg < bedrock_deg < 90, "
          "0 < snow_max_deg <= 90");
    if (!(p.snow_blend_m >= 0 && p.snow_aspect_m >= 0 && p.snowline_m == p.snowline_m &&
          p.snowline_m < 1e7f))
      return fail("priors: the snowline must be finite and its blend and aspect not negative");
    if (!(p.pole_x * p.pole_x + p.pole_z * p.pole_z > 1e-6f))
      return fail("priors: the pole's direction must not be zero");
    // W410: the meshes are drawn with the ground's snow layer, so there has to be one.
    if (p.snow_on_things && p.snow.empty())
      return fail(
          "priors: snow_on_things lays the \"snow\" role's layer on the scene's meshes, and no "
          "layer is named for it");
  }
  for (const scene::TerrainMaskPaint& paint : m.paint) {
    if (!known(paint.material, "a paint")) return false;
    if (paint.material.empty()) return fail("a paint must name its material");
    if (!io::exists(paint.image)) return fail("the paint image '" + paint.image + "' is missing");
  }
  if (m.index.has_value()) {
    for (const std::string& name : m.index->materials)
      if (!known(name, "the index map")) return false;
    if (!io::exists(m.index->image))
      return fail("the index image '" + m.index->image + "' is missing");
  }
  for (const scene::TerrainMaskRegion& r : m.regions) {
    const std::string where = "region \"" + r.name + "\"";
    if (!r.water_body.empty())
      return fail(where + " still names a water body; the host resolves it before a build");
    if (!r.live_water.empty() || r.live_seed.has_value())  // W372: the seed goes with the area
      return fail(where + " still names live water; the host resolves it before a build");
    const bool circle = r.radius_m > 0;
    const bool cells = r.cells.has_value();
    const u32 outlines = (circle ? 1u : 0u) + (r.polygon.size() >= 3 ? 1u : 0u) + (cells ? 1u : 0u);
    if (outlines != 1 || (!circle && !cells && !r.polygon.empty() && r.polygon.size() < 3))
      return fail(where + " needs one outline: a polygon of 3 or more points, a radius, or cells");
    if (cells) {
      // W224: the grid within a live domain's own bound, and the runs covering it exactly.
      const scene::TerrainMaskCells& c = *r.cells;
      if (c.nx < 1 || c.nz < 1 || c.nx > 4096 || c.nz > 4096 || !(c.cell_m > 0) ||
          !(c.cell_m <= 1000))
        return fail(where + ": cells need 1 to 4096 a side and a cell_m above 0, at most 1000 m");
      u64 total = 0, inside = 0;
      for (u32 k = 0; k < c.runs.size(); ++k) {
        total += c.runs[k];
        if (k % 2 == 1) inside += c.runs[k];
      }
      if (total != u64{c.nx} * c.nz)
        return fail(where + ": the cells' runs count " + std::to_string(total) + " cells of " +
                    std::to_string(u64{c.nx} * c.nz));
      if (inside == 0) return fail(where + ": its cells mark none in");
    }
    if (!r.material.empty() && !r.base.empty())
      return fail(where +
                  " gives both material and base; one replaces everything, the other "
                  "the soil alone");
    for (const auto* name : {&r.material, &r.base, &r.bed, &r.margin})
      if (!known(*name, where)) return false;
    if (!(r.feather_m >= 0 && r.feather_m <= 1000 && r.margin_m >= 0 && r.margin_m <= 1000 &&
          r.wet_m >= 0 && r.wet_m <= 1000))
      return fail(where + ": feather_m, margin_m and wet_m must be 0 to 1000 metres");
  }
  return true;
}

bool mask_key(const TileSetManifest& set, const MaskInputs& in, u64& out, std::string& error) {
  MaskInputs identity = in;
  for (auto& paint : identity.masks.paint)
    paint.image.clear();
  if (identity.masks.index.has_value()) identity.masks.index->image.clear();
  // The resident budget is the host's, not the level's: it changes no byte, the manifest does not
  // carry it (T127), and the level is held to the scene's figure at every load.
  identity.masks.resident_mib = 0;
  JsonValue json = schema::to_json(identity.masks);
  // Snow on the meshes (W410) is shading read at upload: it moves no weight of the level, so it
  // leaves the text, and every level keeps the key it had whichever way the switch stands.
  if (JsonValue* priors = json.find("priors"); priors != nullptr && priors->is_object())
    priors->as_object().erase(std::string("snow_on_things"));
  const std::string text = write_json(json);
  u64 h = hash_combine(k_hash_seed, k_mask_version);
  h = hash_combine(h, hash_bytes(set.hash.data(), set.hash.size()));
  h = hash_combine(h, hash_bytes(text.data(), text.size()));
  for (const std::string& name : in.palette)
    h = hash_combine(h, hash_bytes(name.data(), name.size()));
  h = hash_combine(h, in.budget);
  h = hash_combine(h, static_cast<u64>(in.map_x0_mm));
  h = hash_combine(h, static_cast<u64>(in.map_z0_mm));
  h = hash_combine(h, static_cast<u64>(in.map_size_mm));
  Vector<std::string> images;
  for (const auto& paint : in.masks.paint)
    images.push_back(paint.image);
  if (in.masks.index.has_value()) images.push_back(in.masks.index->image);
  for (const std::string& path : images) {
    std::string bytes;
    if (io::read_file(path, bytes) != io::Status::Ok) {
      error = "terrain.masks: the image '" + path + "' could not be read";
      return false;
    }
    h = hash_combine(h, hash_bytes(bytes.data(), bytes.size()));
  }
  out = h;
  return true;
}

std::string mask_cache_dir(std::string_view ddc, u64 key) {
  return io::join_path(io::join_path(ddc, "tilemasks"), hex(key));
}

std::string mask_archive(i64 spacing_mm) { return std::to_string(spacing_mm) + ".masks"; }

bool mask_point(const TileSet& set, const MaskInputs& in, i64 x_mm, i64 z_mm, Vector<f64>& weights,
                f64& wetness, std::string& error) {
  Field f;
  if (!make_field(set, in, f, error)) return false;
  Vector<f64> scratch;
  const i64 s = in.masks.spacing_mm;
  evaluate(f, x_mm, z_mm, s, point_stencil(f, x_mm, z_mm, s),
           std::span<const u32>(f.all_regions.data(), f.all_regions.size()), weights, wetness,
           scratch);
  return true;
}

namespace {

// The tiles over the heightfield's data: what the priors read and the ground draws.
struct TileRange {
  i32 tx0, tz0, tx1, tz1;
};
TileRange tile_range(const TileSetManifest& sm, i64 s, u32 c) {
  const i64 x0 = sm.origin_mm[0], z0 = sm.origin_mm[1];
  const i64 x1 = x0 + static_cast<i64>(sm.width - 1) * sm.spacing_mm;
  const i64 z1 = z0 + static_cast<i64>(sm.height - 1) * sm.spacing_mm;
  return {static_cast<i32>(floor_div(floor_div(x0, s), c)),
          static_cast<i32>(floor_div(floor_div(z0, s), c)),
          static_cast<i32>(floor_div(floor_div(x1, s), c)),
          static_cast<i32>(floor_div(floor_div(z1, s), c))};
}

// One over-budget tile as the report names it: the layers its points name, heaviest first by their
// mean weight over the tile's points, and the weakest, the one a blend-out would drop.
OverBudgetTile over_budget_tile(const MaskInputs& in, i32 tx, i32 tz, i64 s, u32 c,
                                const Vector<f64>& dense, u32 points, const Vector<u32>& table) {
  OverBudgetTile t;
  t.tx = tx;
  t.tz = tz;
  t.x0_mm = static_cast<i64>(tx) * c * s;
  t.x1_mm = (static_cast<i64>(tx) + 1) * c * s;
  t.z0_mm = static_cast<i64>(tz) * c * s;
  t.z1_mm = (static_cast<i64>(tz) + 1) * c * s;
  t.points = points;
  const u32 palette = static_cast<u32>(in.palette.size());
  for (const u32 k : table) {
    MaskTileLayer l;
    l.layer = k;
    l.name = in.palette[k];
    f64 sum = 0;
    for (u32 p = 0; p < points; ++p) {
      const f64 v = dense[p * palette + k];
      sum += v;
      l.peak = std::max(l.peak, v);
      if (v >= k_mask_step) ++l.points;
    }
    l.mean = sum / static_cast<f64>(points);
    l.stored = quantize(l.peak);
    t.layers.push_back(l);
  }
  // Heaviest first; ties by palette order, so the listing is the same on every run.
  for (u32 i = 1; i < t.layers.size(); ++i)
    for (u32 j = i; j > 0 && t.layers[j].mean > t.layers[j - 1].mean; --j)
      std::swap(t.layers[j], t.layers[j - 1]);
  t.weakest = t.layers.empty() ? 0 : static_cast<u32>(t.layers.size()) - 1;
  return t;
}

// The layers a tile drops for weighing under one step (`k_mask_step`) whose peak is over half a
// step: the ones the old rounding stored as one 255th. Anything lighter was never stored and is not
// worth a line.
void note_dropped(const MaskInputs& in, i32 tx, i32 tz, const Vector<u32>& used,
                  const Vector<f64>& peak, Vector<DroppedLayer>& dropped) {
  for (u32 k = 0; k < used.size(); ++k) {
    if (used[k] != 0 || peak[k] < 0.5 * k_mask_step) continue;
    DroppedLayer d;
    d.tx = tx;
    d.tz = tz;
    d.layer = k;
    d.name = in.palette[k];
    d.peak = peak[k];
    dropped.push_back(d);
  }
}

// **One tile's composition, for the build and the check alike** (T121): every point's palette
// weights (`dense`, a point's palette after the last's) and wetness, which layers reach one step
// somewhere (`used`), their peaks, the table (those layers, in palette order) and whether any point
// is wet. A tile the build writes is one that is `present()`, so the check's count of them is the
// renderer's, tile for tile.
struct TileScan {
  Vector<f64> dense, wet, w, scratch, peak;
  Vector<u32> used, table;
  bool any_wet = false;
  // **The tile's ground, read once** (T128): the set's surface at the tile's points and one point
  // round them, `(cells + 3)` a side (`TileSet::surface_mm`), where each point used to ask five
  // `point_mm`s of its own; and the regions whose box reaches the tile, where each point used to
  // test every region of the block.
  Vector<f64> ground;
  Vector<u32> active;
  bool present() const noexcept { return !table.empty() || any_wet; }
};

void scan_tile(const Field& f, i32 tx, i32 tz, TileScan& t) {
  const i64 s = f.in->masks.spacing_mm;
  const u32 c = f.in->masks.tile_cells;
  const u32 n0 = c + 1;
  const u32 side = c + 3;
  t.dense.resize(n0 * n0 * f.palette);
  t.wet.resize(n0 * n0);
  t.used.assign(f.palette, 0u);
  t.peak.assign(f.palette, 0.0);
  t.table.clear();
  t.any_wet = false;
  const i64 i0 = static_cast<i64>(tx) * c;
  const i64 j0 = static_cast<i64>(tz) * c;
  if (f.priors) {
    t.ground.resize(side * side);
    if (!f.set->surface_mm(s, i0 - 1, j0 - 1, side, side,
                           std::span<f64>(t.ground.data(), t.ground.size())))
      std::fill(t.ground.begin(), t.ground.end(), std::numeric_limits<f64>::quiet_NaN());
  }
  // The tile's points span [i0, i0 + c] x [j0, j0 + c] spacings: the same metres `evaluate` divides
  // each point's millimetres into.
  const f64 x0 = static_cast<f64>(i0 * s) / 1000.0;
  const f64 x1 = static_cast<f64>((i0 + c) * s) / 1000.0;
  const f64 z0 = static_cast<f64>(j0 * s) / 1000.0;
  const f64 z1 = static_cast<f64>((j0 + c) * s) / 1000.0;
  t.active.clear();
  for (u32 i = 0; i < f.regions.size(); ++i)
    if (region_reaches(f.regions[i], x0, x1, z0, z1)) t.active.push_back(i);
  const std::span<const u32> active(t.active.data(), t.active.size());
  for (u32 b = 0; b < n0; ++b) {
    for (u32 a = 0; a < n0; ++a) {
      const i64 xm = (i0 + a) * s;
      const i64 zm = (j0 + b) * s;
      Stencil ground;
      if (f.priors) {
        const u32 at = (b + 1) * side + (a + 1);
        ground = {t.ground[at], t.ground[at - 1], t.ground[at + 1], t.ground[at - side],
                  t.ground[at + side]};
      }
      f64 point_wet = 0;
      evaluate(f, xm, zm, s, ground, active, t.w, point_wet, t.scratch);
      const u32 p = b * n0 + a;
      for (u32 k = 0; k < f.palette; ++k) {
        t.dense[p * f.palette + k] = t.w[k];
        t.peak[k] = std::max(t.peak[k], t.w[k]);
        if (t.w[k] >= k_mask_step) t.used[k] = 1;
      }
      t.wet[p] = point_wet;
      if (quantize(point_wet) != 0) t.any_wet = true;
    }
  }
  for (u32 k = 0; k < f.palette; ++k)
    if (t.used[k] != 0) t.table.push_back(k);
}

// **What one tile gives the build and the check** (T128), computed on any thread and handed on in
// tile order: the layers it drops, whether it is present and how many layers it names, the tile
// over the budget as the refusal lists it, and — for a build, a present tile within the budget —
// its record's bytes.
struct TileOut {
  Vector<DroppedLayer> dropped;
  bool present = false;
  u32 layers = 0;
  bool over = false;
  OverBudgetTile over_tile;
  std::string record;
  u64 record_hash = 0;  // `hash_bytes` of `record`, taken on the lane that made it
};

// A lane's scratch: one tile's scan and the record's words.
struct TileWork {
  TileScan scan;
  Vector<u32> channel[scene_gen::k_mask_channels];
  Vector<u32> wet_points;
  Vector<u32> tile_words;
};

// A tile's record, `MaskHeader` and the words the GPU reads (masks.h, "A tile's record"): the
// table, the four channels' weights at every mip, a byte of wetness a point.
void tile_record(const Field& f, i32 tx, i32 tz, TileWork& work, std::string& bytes) {
  const i64 s = f.in->masks.spacing_mm;
  const u32 c = f.in->masks.tile_cells;
  const u32 n0 = c + 1;
  const u32 points = scene_gen::mask_points(c);
  const u32 words = scene_gen::mask_tile_words(c);
  const TileScan& scan = work.scan;
  const Vector<u32>& table = scan.table;
  work.tile_words.assign(words, 0u);
  u32 packed = 0xFFFFFFFFu;
  for (u32 ch = 0; ch < table.size(); ++ch)
    packed = (packed & ~(0xFFu << (8 * ch))) | (table[ch] << (8 * ch));
  work.tile_words[0] = packed;
  for (u32 ch = 0; ch < scene_gen::k_mask_channels; ++ch) {
    work.channel[ch].assign(points, 0u);
    if (ch >= table.size()) continue;
    for (u32 p = 0; p < n0 * n0; ++p)
      work.channel[ch][p] = quantize(scan.dense[static_cast<u32>(p) * f.palette + table[ch]]);
    fill_mips(c, work.channel[ch]);
  }
  work.wet_points.assign(points, 0u);
  for (u32 p = 0; p < n0 * n0; ++p)
    work.wet_points[p] = quantize(scan.wet[p]);
  fill_mips(c, work.wet_points);
  for (u32 p = 0; p < points; ++p) {
    work.tile_words[1 + p] = work.channel[0][p] | (work.channel[1][p] << 8) |
                             (work.channel[2][p] << 16) | (work.channel[3][p] << 24);
    work.tile_words[1 + points + p / 4] |= work.wet_points[p] << (8 * (p % 4));
  }
  MaskHeader header;
  header.cells = c;
  header.words = words;
  header.spacing_mm = s;
  header.tx = tx;
  header.tz = tz;
  bytes.assign(sizeof(header) + static_cast<u32>(words) * 4, '\0');
  std::memcpy(bytes.data(), &header, sizeof(header));
  std::memcpy(bytes.data() + sizeof(header), work.tile_words.data(), static_cast<u32>(words) * 4);
}

void compose_tile(const Field& f, i32 tx, i32 tz, bool records, TileWork& work, TileOut& out) {
  const MaskInputs& in = *f.in;
  const i64 s = in.masks.spacing_mm;
  const u32 c = in.masks.tile_cells;
  const u32 n0 = c + 1;
  scan_tile(f, tx, tz, work.scan);
  const TileScan& scan = work.scan;
  out.dropped.clear();
  note_dropped(in, tx, tz, scan.used, scan.peak, out.dropped);
  out.present = scan.present();
  out.layers = static_cast<u32>(scan.table.size());
  out.over = out.layers > in.budget;
  out.record.clear();
  if (out.over)
    out.over_tile = over_budget_tile(in, tx, tz, s, c, scan.dense, n0 * n0, scan.table);
  else if (records && out.present) {
    tile_record(f, tx, tz, work, out.record);
    out.record_hash = hash_bytes(out.record.data(), out.record.size());
  }
}

// One lane's share of a batch: the tiles `lane`, `lane + lanes`, ... of the batch's `n` from
// `start`, composed into `outs` by the batch's index.
struct LaneJob {
  const Field* f = nullptr;
  const TileRange* r = nullptr;
  bool records = false;
  u64 start = 0;
  u32 n = 0;
  u32 lanes = 1;
  u32 lane = 0;
  TileWork* work = nullptr;
  TileOut* outs = nullptr;
};
void run_lane(void* context) {
  const LaneJob& j = *static_cast<const LaneJob*>(context);
  const u32 wide = static_cast<u32>(j.r->tx1 - j.r->tx0 + 1);
  for (u32 k = j.lane; k < j.n; k += j.lanes) {
    const u64 t = j.start + k;
    compose_tile(*j.f, j.r->tx0 + static_cast<i32>(t % wide), j.r->tz0 + static_cast<i32>(t / wide),
                 j.records, *j.work, j.outs[k]);
  }
}

// **Every tile of the range, composed on the pool and handed on in tile order** (T128; tileset.md,
// "The mask level's cook"): the range in row-major order, which is the archive's (`tile_key`), cut
// into batches of about 16 tiles of 32 cells' points a lane; a batch's tiles dealt round the lanes,
// each lane with scratch of its own, and then handed to `deliver(tx, tz, out)` one by one in order
// on the calling thread — so what is written, refused, dropped and hashed is the same at any number
// of lanes, and never depends on which finished first. The next batch is composed while the calling
// thread hands on the last (two buffers of outputs, the lanes' scratch used by one batch at a
// time), so the writer's appends are not a pause the pool waits through. Memory is two batches'
// records, not the level's twice.
template <class Deliver>
void scan_range(const Field& f, const TileRange& r, bool records, const MaskCookJobs& cook,
                Deliver&& deliver) {
  const u32 wide = static_cast<u32>(r.tx1 - r.tx0 + 1);
  const u64 count = static_cast<u64>(wide) * static_cast<u64>(r.tz1 - r.tz0 + 1);
  if (count == 0) return;
  jobs::JobSystem* pool = count > 1 && cook.lanes != 1 ? cook.jobs() : nullptr;
  u32 lanes = pool != nullptr ? pool->worker_count(jobs::Pool::Performance) + 1 : 1;
  if (cook.lanes > 1) lanes = std::min(lanes, cook.lanes);
  if (lanes <= 1) pool = nullptr;
  // A lane's share of a batch is about 16 tiles of 32 cells' worth of points (17,424), so a level
  // of small tiles (the forest's are 8 cells) is not a batch, and a pause, every few hundred
  // microseconds.
  const u64 n0 = static_cast<u64>(f.in->masks.tile_cells) + 1;
  const u64 per_lane = std::max<u64>(16, (16 * 33 * 33) / (n0 * n0));
  const u64 batch = static_cast<u64>(lanes) * per_lane;
  const u32 held = static_cast<u32>(std::min(batch, count));
  Vector<TileWork> work(lanes);
  Vector<TileOut> outs[2] = {Vector<TileOut>(held), Vector<TileOut>(pool != nullptr ? held : 0)};
  Vector<LaneJob> lane_jobs(lanes);
  Vector<jobs::Job> job_list(lanes);
  const auto start_batch = [&](u64 start, TileOut* into, jobs::Counter& counter) {
    const u32 n = static_cast<u32>(std::min(batch, count - start));
    for (u32 lane = 0; lane < lanes; ++lane) {
      lane_jobs[lane] = LaneJob{&f, &r, records, start, n, lanes, lane, &work[lane], into};
      job_list[lane] = jobs::Job{&run_lane, &lane_jobs[lane], nullptr};
    }
    if (pool == nullptr) {
      run_lane(&lane_jobs[0]);
      return;
    }
    pool->schedule(jobs::Pool::Performance,
                   std::span<const jobs::Job>(job_list.data(), job_list.size()), counter);
  };
  const auto hand_on = [&](u64 start, TileOut* from) {
    const u32 n = static_cast<u32>(std::min(batch, count - start));
    for (u32 k = 0; k < n; ++k) {
      const u64 t = start + k;
      deliver(r.tx0 + static_cast<i32>(t % wide), r.tz0 + static_cast<i32>(t / wide), from[k]);
    }
  };
  if (pool == nullptr) {
    jobs::Counter unused;
    for (u64 start = 0; start < count; start += batch) {
      start_batch(start, outs[0].data(), unused);
      hand_on(start, outs[0].data());
    }
    return;
  }
  jobs::Counter first;
  start_batch(0, outs[0].data(), first);
  pool->wait(first);
  for (u64 start = 0, b = 0; start < count; start += batch, ++b) {
    TileOut* done = outs[b % 2].data();
    // The next batch on the pool, into the other buffer, while this one is handed on.
    jobs::Counter next;
    const bool more = start + batch < count;
    if (more) start_batch(start + batch, outs[(b + 1) % 2].data(), next);
    hand_on(start, done);
    if (more) pool->wait(next);
  }
}

}  // namespace

std::string describe_over_budget(const MaskBudgetReport& report, u32 cap) {
  const u32 n = static_cast<u32>(report.over.size());
  std::string text =
      "terrain.masks: " + std::to_string(n) + (n == 1 ? " tile names" : " tiles name") +
      " more layers than materials.layer_budget is " + std::to_string(report.budget) + ": ";
  for (u32 i = 0; i < n && i < cap; ++i) {
    const OverBudgetTile& t = report.over[i];
    char place[160];
    std::snprintf(place, sizeof(place), "x %.1f to %.1f m, z %.1f to %.1f m",
                  static_cast<f64>(t.x0_mm) / 1000.0, static_cast<f64>(t.x1_mm) / 1000.0,
                  static_cast<f64>(t.z0_mm) / 1000.0, static_cast<f64>(t.z1_mm) / 1000.0);
    if (i > 0) text += "; ";
    text += "tile (" + std::to_string(t.tx) + ", " + std::to_string(t.tz) + ") at " + place +
            " names " + std::to_string(t.layers.size()) + " layers (";
    for (u32 k = 0; k < t.layers.size(); ++k) {
      char w[48];
      std::snprintf(w, sizeof(w), " %.2f", t.layers[k].mean);
      text += (k > 0 ? ", " : "") + t.layers[k].name + w;
    }
    if (t.layers.empty()) {
      text += "; weakest )";
      continue;
    }
    // The weakest's stored weight beside its mean (W113): a mean that prints 0.00 still stores at
    // least one 255th at one point, which is what the budget counts.
    const MaskTileLayer& weak = t.layers[t.weakest];
    char at[96];
    std::snprintf(at, sizeof(at), ", at most %u/255 at %u of %u points", weak.stored, weak.points,
                  t.points);
    text += "; weakest " + weak.name + at + ")";
  }
  if (n > cap) text += "; and " + std::to_string(n - cap) + " more";
  text += "; narrow a region's feather or margin, or a prior's blend, so fewer meet there";
  if (report.budget < scene_gen::k_mask_channels)
    text += "; or raise materials.layer_budget up to 4";
  else
    text += "; the mask format supports at most 4 layers per tile; reduce the overlap";
  return text;
}

bool check_mask_budget(const TileSet& set, const MaskInputs& in, MaskBudgetReport& out,
                       std::string& error, const MaskCookJobs& cook) {
  out = MaskBudgetReport{};
  Field f;
  if (!make_field(set, in, f, error)) return false;
  const i64 s = in.masks.spacing_mm;
  const u32 c = in.masks.tile_cells;
  const TileRange r = tile_range(set.manifest(), s, c);
  out.budget = in.budget;
  scan_range(f, r, false, cook, [&](i32, i32, TileOut& t) {
    for (DroppedLayer& d : t.dropped)
      out.dropped.push_back(std::move(d));
    ++out.tiles;
    if (t.present) ++out.present;
    out.largest = std::max(out.largest, t.layers);
    if (t.over) out.over.push_back(std::move(t.over_tile));
  });
  // The size the renderer would hold, by the function it counts with, against the scene's figure.
  const u64 range = static_cast<u64>(r.tx1 - r.tx0 + 1) * static_cast<u64>(r.tz1 - r.tz0 + 1);
  out.resident_bytes = scene_gen::mask_resident_bytes(range, out.present, c);
  out.resident_mib = in.masks.resident_mib;
  out.resident_refusal = scene_gen::mask_resident_refusal(out.resident_bytes, out.present, range,
                                                          in.masks.resident_mib);
  return true;
}

bool mask_level_full(const MaskInputs& in) noexcept {
  // Soil, scree and bedrock partition the slope (soil = 1 - scree - rock), snow takes its share of
  // all three, a `base` stands in for soil, and every later input is laid by the alpha rule: so a
  // point's weights sum to one, its heaviest is at least 1/254 of it, which is over one step.
  if (!in.masks.priors.has_value()) return false;
  const scene::TerrainMaskPriors& p = *in.masks.priors;
  return !p.soil.empty() && !p.scree.empty() && !p.bedrock.empty() &&
         in.palette.size() <= scene_gen::k_mask_max_palette;
}

bool mask_level_span(const scene::Terrain& entry, std::string_view dir, const MaskInputs& in,
                     MaskLevelSpan& out, std::string& error) {
  out = MaskLevelSpan{};
  if (!entry.tiles.has_value()) {
    error =
        "terrain.masks: the masks are built over a tile set, and the terrain names no \"tiles\"";
    return false;
  }
  const scene::TerrainTileSet& t = *entry.tiles;
  const auto load_json = [&](const std::string& path, JsonValue& json) {
    std::string bytes;
    if (io::read_file(path, bytes) != io::Status::Ok) {
      error = "terrain.masks: '" + path + "' could not be read";
      return false;
    }
    if (!parse_json(bytes, json).ok) {
      error = "terrain.masks: '" + path + "' is not JSON";
      return false;
    }
    return true;
  };
  // The finest lattice a build would write into the set's manifest (tileset.cpp, `build_tileset`):
  // the source's spacing and size, its origin moved by the block's.
  TileSetManifest lattice;
  if (!t.manifest.empty()) {
    const std::string path = resolve(dir, t.manifest);
    JsonValue json;
    if (!load_json(path, json)) return false;
    schema::ReadContext ctx;
    ctx.options.ignore_unknown_fields = true;
    if (!schema::from_json(lattice, json, ctx) || !ctx.ok()) {
      error = "terrain.masks: '" + path + "' is not a tile set's manifest";
      return false;
    }
  } else if (!t.heightfield.empty()) {
    const std::string path = resolve(dir, t.heightfield);
    JsonValue json;
    if (!load_json(path, json)) return false;
    HeightfieldHeader header;
    schema::ReadContext ctx;
    if (!schema::from_json(header, json, ctx) || !ctx.ok()) {
      error = "terrain.masks: '" + path + "' is not a heightfield header";
      return false;
    }
    lattice.spacing_mm = header.spacing_mm;
    lattice.width = header.width;
    lattice.height = header.height;
    const i64 s = header.spacing_mm > 0 ? header.spacing_mm : 1;
    lattice.origin_mm = {(header.origin_mm[0] + scene_gen::nearest_mm(t.origin.x)) / s * s,
                         (header.origin_mm[1] + scene_gen::nearest_mm(t.origin.z)) / s * s};
  } else {
    error = "terrain.masks: the terrain's tile set names neither a manifest nor a heightfield";
    return false;
  }
  if (lattice.spacing_mm <= 0 || lattice.width < 2 || lattice.height < 2) {
    error = "terrain.masks: the tile set's lattice is empty";
    return false;
  }
  const TileRange r = tile_range(lattice, in.masks.spacing_mm, in.masks.tile_cells);
  out.tx0 = r.tx0;
  out.tz0 = r.tz0;
  out.tx1 = r.tx1;
  out.tz1 = r.tz1;
  return true;
}

bool check_masks_early(const scene::Terrain& entry, std::string_view dir, const MaskInputs& in,
                       MaskEarlyCheck& out, std::string& error) {
  out = MaskEarlyCheck{};
  if (!validate_mask_inputs(in, error)) return false;
  if (!mask_level_span(entry, dir, in, out.span, error)) return false;
  if (!mask_level_full(in)) return true;  // which tiles hold anything is the composition's
  out.known = true;
  const u64 range = out.span.range();
  out.bytes = scene_gen::mask_resident_bytes(range, range, in.masks.tile_cells);
  const std::string refusal =
      scene_gen::mask_resident_refusal(out.bytes, range, range, in.masks.resident_mib);
  if (refusal.empty()) return true;
  error = refusal;
  return false;
}

bool build_mask_level(const TileSet& set, const MaskInputs& in, const std::string& dir,
                      MaskBuildResult& out, std::string& error, const MaskCookJobs& cook) {
  out = MaskBuildResult{};
  Field f;
  if (!make_field(set, in, f, error)) return false;
  if (!mask_key(set.manifest(), in, out.key, error)) return false;
  const TileSetManifest& sm = set.manifest();
  const i64 s = in.masks.spacing_mm;
  const u32 c = in.masks.tile_cells;
  // The tiles over the heightfield's data: what the priors read and the ground draws.
  const TileRange range = tile_range(sm, s, c);
  const i32 tx0 = range.tx0, tz0 = range.tz0, tx1 = range.tx1, tz1 = range.tz1;
  MaskBudgetReport over;
  over.budget = in.budget;
  if (io::make_directories(dir) != io::Status::Ok && !io::exists(dir)) {
    error = "'" + dir + "' could not be made";
    return false;
  }
  MaskLevelManifest manifest;
  manifest.format = std::string(k_mask_format);
  manifest.version = k_mask_version;
  manifest.key = hex(out.key);
  manifest.set_hash = sm.hash;
  manifest.spacing_mm = s;
  manifest.cells = c;
  manifest.tile_min = {tx0, tz0};
  manifest.tile_max = {tx1, tz1};
  for (const std::string& name : in.palette)
    manifest.palette.push_back(name);
  manifest.budget = in.budget;
  manifest.wetness = in.masks.wetness;
  manifest.height_blend = in.masks.height_blend;

  u64 level_hash = hash_combine(k_hash_seed, out.key);
  archive::Writer writer("EMSK", s, record_bytes(c));
  bool ordered = true;
  // Composed on the pool, written here in tile order (`scan_range`): the archive wants its records
  // by `tile_key`, and the level's hash is over them in that order.
  scan_range(f, range, true, cook, [&](i32 tx, i32 tz, TileOut& t) {
    for (DroppedLayer& d : t.dropped)
      out.dropped.push_back(std::move(d));
    if (!t.present) return;
    if (t.over) {
      // Every tile over is named, not the first: the scan goes on and the sentence lists them.
      over.over.push_back(std::move(t.over_tile));
      return;
    }
    if (!ordered) return;
    if (!writer.add(tx, tz, t.record, t.record_hash)) {
      error = "terrain.masks: the tile (" + std::to_string(tx) + ", " + std::to_string(tz) +
              ") is out of the archive's order";
      ordered = false;
      return;
    }
    level_hash = hash_combine(level_hash, t.record_hash);
    manifest.present.push_back(tx);
    manifest.present.push_back(tz);
    out.bytes += t.record.size();
    ++out.tiles;
  });
  if (!ordered) return false;
  if (!over.over.empty()) {
    error = describe_over_budget(over, k_over_budget_listed);
    return false;
  }
  // The level as one file: the present tiles' records in the order written, and their table.
  manifest.archive = mask_archive(s);
  if (!writer.write(io::join_path(dir, manifest.archive), manifest.archive_bytes, error))
    return false;
  out.hash = level_hash;
  manifest.bytes = out.bytes;
  manifest.hash = hex(level_hash);
  const std::string text = write_json(schema::to_json(manifest));
  out.manifest = io::join_path(dir, k_manifest_name);
  if (io::write_file_atomic(out.manifest, text) != io::Status::Ok) {
    error = "'" + out.manifest + "' could not be written";
    return false;
  }
  return true;
}

bool ensure_mask_level(const TileSet& set, const MaskInputs& in, const std::string& dir,
                       const std::string& ddc, bool force, MaskBuildResult& out, std::string& error,
                       const MaskCookJobs& cook, MaskLevel* opened) {
  out = MaskBuildResult{};
  u64 key = 0;
  if (!validate_mask_inputs(in, error) || !mask_key(set.manifest(), in, key, error)) return false;
  const std::string target = dir.empty() ? mask_cache_dir(ddc, key) : dir;
  const std::string manifest_path = io::join_path(target, k_manifest_name);
  if (!force && io::exists(manifest_path)) {
    MaskLevel level;
    std::string why;
    if (level.open(manifest_path, why) && level.manifest().key == hex(key)) {
      out.manifest = manifest_path;
      out.key = key;
      out.hit = true;
      out.tiles = level.tile_count();
      out.bytes = level.manifest().bytes;
      u64 h = 0;
      for (const char ch : level.manifest().hash)
        h = (h << 4) | static_cast<u64>(ch <= '9' ? ch - '0' : ch - 'a' + 10);
      out.hash = h;
      // The level the hit opened, handed on rather than parsed again by the caller (T128).
      if (opened != nullptr) *opened = std::move(level);
      return true;
    }
  }
  if (!build_mask_level(set, in, target, out, error, cook)) return false;
  return opened == nullptr || opened->open(out.manifest, error);
}

bool write_mask_priors(const TileSet& set, const MaskInputs& in, const std::string& dir,
                       Vector<std::string>& written, std::string& error) {
  written.clear();
  Field f;
  if (!make_field(set, in, f, error)) return false;
  if (!f.priors) {
    error = "terrain.masks: there are no priors to write; the block has no priors";
    return false;
  }
  // Priors alone: the field with no paints, index or regions over it.
  MaskInputs alone = in;
  alone.masks.paint.clear();
  alone.masks.index.reset();
  alone.masks.regions.clear();
  Field p;
  if (!make_field(set, alone, p, error)) return false;
  const i64 s = in.masks.spacing_mm;
  const i64 side64 = in.map_size_mm / s;
  if (side64 < 1 || side64 > 16384) {
    error = "terrain.masks: the map frame is " + std::to_string(side64) +
            " mask texels a side; priors are written up to 16384";
    return false;
  }
  const u32 side = static_cast<u32>(side64);
  if (io::make_directories(dir) != io::Status::Ok && !io::exists(dir)) {
    error = "'" + dir + "' could not be made";
    return false;
  }
  const struct {
    i32 layer;
    const char* role;
  } roles[] = {{p.soil, "soil"}, {p.scree, "scree"}, {p.bedrock, "bedrock"}, {p.snow, "snow"}};
  Vector<f64> w;
  Vector<f64> scratch;
  Vector<u8> pixels;
  for (const auto& role : roles) {
    if (role.layer < 0) continue;
    pixels.assign(static_cast<u32>(side) * side * 4, 255);
    for (u32 z = 0; z < side; ++z) {
      for (u32 x = 0; x < side; ++x) {
        // The texel's centre in the map frame, at whole millimetres.
        const i64 xm = in.map_x0_mm + (2 * static_cast<i64>(x) + 1) * in.map_size_mm / (2 * side);
        const i64 zm = in.map_z0_mm + (2 * static_cast<i64>(z) + 1) * in.map_size_mm / (2 * side);
        f64 wet = 0;
        evaluate(p, xm, zm, s, point_stencil(p, xm, zm, s), std::span<const u32>(), w, wet,
                 scratch);
        const u8 v = static_cast<u8>(quantize(w[static_cast<u32>(role.layer)]));
        const u32 at = (static_cast<u32>(z) * side + x) * 4;
        pixels[at] = pixels[at + 1] = pixels[at + 2] = v;
      }
    }
    const std::string path = io::join_path(dir, std::string(role.role) + ".png");
    if (image::write_png(path, side, side, 4, {pixels.data(), pixels.size()}) != io::Status::Ok) {
      error = "'" + path + "' could not be written";
      return false;
    }
    written.push_back(path);
  }
  return true;
}

// ---- the reader ---------------------------------------------------------------------------------

// The archive, its mapped view, and the read-ahead window the view replaces where there is one
// (masks.h): the records from `first` onwards in file order, `count` of them, each `ok` when it
// arrived whole. `view` and `mapped` are written by `open` alone and only read after, so a mapped
// tile takes no lock; the window and the stats are the mutex's.
struct MaskLevel::Reading {
  archive::Reader archive;
  io::MappedFile view;
  bool mapped = false;
  std::mutex mutex;
  Vector<u8> window;
  Vector<u8> ok;
  u32 first = 0;
  u32 count = 0;
  ReadStats stats;
};

namespace {
// The window: about 2 MiB, read as runs of 256 KiB, eight in flight.
constexpr u64 k_mask_window_bytes = 2u << 20;
}  // namespace

MaskLevel::MaskLevel() : reading_(std::make_unique<Reading>()) {}
MaskLevel::~MaskLevel() = default;
MaskLevel::MaskLevel(MaskLevel&&) noexcept = default;
MaskLevel& MaskLevel::operator=(MaskLevel&&) noexcept = default;

MaskLevel::ReadStats MaskLevel::read_stats() const noexcept {
  if (reading_ == nullptr) return ReadStats{};
  const std::lock_guard<std::mutex> lock(reading_->mutex);
  ReadStats s = reading_->stats;
  s.mapped = reading_->mapped;
  return s;
}

bool MaskLevel::open(const std::string& manifest_path, std::string& error, bool unbuffered) {
  info_ = scene_gen::GroundMaskInfo{};
  present_ = Vector<u64>{};
  tiles_ = 0;
  present_is_table_ = false;
  if (reading_ == nullptr) reading_ = std::make_unique<Reading>();
  reading_->archive.close();
  reading_->view.close();
  reading_->mapped = false;
  reading_->count = 0;
  reading_->stats = ReadStats{};
  std::string bytes;
  if (io::read_file(manifest_path, bytes) != io::Status::Ok) {
    error = "'" + manifest_path + "' could not be read";
    return false;
  }
  JsonValue json;
  if (!parse_json(bytes, json).ok) {
    error = "'" + manifest_path + "' is not JSON";
    return false;
  }
  schema::ReadContext ctx;
  manifest_ = MaskLevelManifest{};
  // A manifest carries no version of its own struct; only a version-1 one names `resident_mib`.
  const bool version_1 = json.is_object() && json.find("resident_mib") != nullptr;
  const bool parsed = version_1 ? schema::from_json_versioned(manifest_, std::move(json), 1, ctx)
                                : schema::from_json(manifest_, json, ctx);
  if (!parsed || !ctx.ok() || manifest_.format != k_mask_format ||
      manifest_.version != k_mask_version || manifest_.cells < 4 || manifest_.cells > 256 ||
      (manifest_.cells & (manifest_.cells - 1)) != 0 || manifest_.spacing_mm < 1 ||
      manifest_.present.size() % 2 != 0) {
    error = "'" + manifest_path + "' is not a mask level this build reads (" +
            std::string(k_mask_format) + " version " + std::to_string(k_mask_version) + ")";
    return false;
  }
  dir_ = std::string(io::parent_path(manifest_path));
  info_.spacing_mm = manifest_.spacing_mm;
  info_.cells = manifest_.cells;
  info_.tile_min_x = manifest_.tile_min[0];
  info_.tile_min_z = manifest_.tile_min[1];
  info_.tile_max_x = manifest_.tile_max[0];
  info_.tile_max_z = manifest_.tile_max[1];
  info_.palette = manifest_.palette.size();
  info_.budget = manifest_.budget;
  info_.wetness = manifest_.wetness;
  info_.height_blend = manifest_.height_blend;
  u64 h = hash_combine(k_hash_seed, hash_bytes(manifest_.key.data(), manifest_.key.size()));
  info_.hash = hash_combine(h, hash_bytes(manifest_.hash.data(), manifest_.hash.size()));
  present_.reserve(manifest_.present.size() / 2);
  for (u32 i = 0; i < manifest_.present.size(); i += 2)
    present_.push_back(tile_key(manifest_.present[i], manifest_.present[i + 1]));
  std::sort(present_.begin(), present_.end());
  // **The view** (tileset.md, "Read without a lock"): the archive mapped read-only first, and its
  // header and table read from the view (tileset.md, "The table read from the view"), so the table
  // commits nothing and a tile is a copy out of the OS's file cache. An unbuffered open, or a file
  // the OS will not map, reads its table into memory and its tiles through the window as before.
  // The archive is a file beside the manifest, named by one component (`archive::plain_name`,
  // T194): a name holding a separator or `..` read a file anywhere.
  if (!manifest_.archive.empty() && !archive::plain_name(manifest_.archive)) {
    error = "'" + manifest_path + "' names an archive that is not a file beside it: '" +
            manifest_.archive + "'";
    info_ = scene_gen::GroundMaskInfo{};
    present_ = Vector<u64>{};
    return false;
  }
  const std::string path =
      manifest_.archive.empty() ? std::string() : io::join_path(dir_, manifest_.archive);
  if (!unbuffered && !path.empty() && reading_->view.open(path) != io::Status::Ok)
    reading_->view.close();
  // The archive, opened once, its table checked: at most the tiles the manifest lists. **Mapped
  // means the view has bytes, the one span both sides test** (T194): an empty file maps as an open
  // view with no bytes, which the archive reads as "no view" and opens from the file, so a reader
  // that asked `is_open()` instead took a file that grew between the two opens for a mapped one and
  // read its tiles from a null base.
  const std::span<const u8> view = reading_->view.bytes();
  std::string why;
  if (path.empty() ||
      !reading_->archive.open(path, "EMSK", manifest_.spacing_mm, record_bytes(manifest_.cells),
                              manifest_.present.size() / 2,
                              unbuffered ? io::ReadMode::unbuffered : io::ReadMode::buffered, why,
                              view)) {
    error = "'" + manifest_path + "' has no archive it can read" +
            (why.empty() ? std::string() : ": " + why);
    info_ = scene_gen::GroundMaskInfo{};
    reading_->view.close();
    present_ = Vector<u64>{};
    return false;
  }
  reading_->mapped = !view.empty();
  // **The list of tiles kept once** (tileset.md, "The table read from the view"): the manifest's
  // pairs are released, and where the archive's table holds exactly the tiles they list (every
  // level the build writes) the sorted keys are too, so `present` and `tile_at` read the table.
  tiles_ = static_cast<u32>(present_.size());
  manifest_.present = Vector<i32>{};
  const archive::Reader& table = reading_->archive;
  present_is_table_ = table.entries() == present_.size();
  for (u32 i = 0; present_is_table_ && i < table.entries(); ++i) {
    const archive::Entry e = table.entry(i);
    present_is_table_ = tile_key(e.tx, e.tz) == present_[i];
  }
  if (present_is_table_) present_ = Vector<u64>{};
  return true;
}

bool MaskLevel::present(i32 tx, i32 tz) const noexcept {
  if (present_is_table_)
    return reading_ != nullptr && reading_->archive.find(tx, tz) != archive::Reader::k_absent;
  return std::binary_search(present_.begin(), present_.end(), tile_key(tx, tz));
}

bool MaskLevel::tile_at(u32 i, i32& tx, i32& tz) const noexcept {
  if (i >= tiles_) return false;
  if (present_is_table_) {
    const archive::Entry e = reading_->archive.entry(i);
    tx = e.tx;
    tz = e.tz;
  } else {
    tx = static_cast<i32>(static_cast<u32>(present_[i]) ^ 0x8000'0000u);
    tz = static_cast<i32>(static_cast<u32>(present_[i] >> 32) ^ 0x8000'0000u);
  }
  return true;
}

u64 MaskLevel::private_bytes() const noexcept {
  if (reading_ == nullptr) return 0;
  return u64{present_.capacity()} * sizeof(u64) +
         (reading_->archive.table_in_view()
              ? 0
              : u64{reading_->archive.entries()} * sizeof(archive::Entry));
}

bool MaskLevel::tile(i32 tx, i32 tz, std::span<u32> words) const noexcept {
  const u32 n = scene_gen::mask_tile_words(info_.cells);
  // Where the table is the list of tiles, its search is the presence test too.
  if ((!present_is_table_ && !present(tx, tz)) || words.size() < n || reading_ == nullptr)
    return false;
  Reading& r = *reading_;
  const u32 at = r.archive.find(tx, tz);
  if (at == archive::Reader::k_absent) return false;
  const u32 rb = record_bytes(info_.cells);
  // A record checked against the tile asked and copied out: from the view or from the window.
  const auto copy_out = [&](const u8* bytes) noexcept {
    MaskHeader header;
    std::memcpy(&header, bytes, sizeof(header));
    if (std::memcmp(header.magic, "EMSK", 4) != 0 || header.version != k_mask_record_version ||
        header.cells != info_.cells || header.words != n || header.tx != tx || header.tz != tz ||
        header.spacing_mm != info_.spacing_mm)
      return false;
    std::memcpy(words.data(), bytes + sizeof(header), static_cast<u32>(n) * 4);
    return true;
  };
  if (r.mapped) {
    // **No lock** (tileset.md, "Read without a lock"): the view is fixed from `open` on. The table
    // is read where it lies in a shared mapping, so an entry's range was checked at open but is
    // read again here, and a writer changing the file in place under the view changes it too
    // (T194): the range read now is held to the view, two compares a tile (io.md, "Mapped files").
    const std::span<const u8> view = r.view.bytes();
    const u64 offset = r.archive.entry(at).offset;
    if (offset > view.size() || view.size() - offset < rb) return false;
    return copy_out(view.data() + offset);
  }
  const std::lock_guard<std::mutex> lock(r.mutex);
  if (at < r.first || at >= r.first + r.count) {
    // Not in the window: fill it from this tile onwards, the records' destinations contiguous so
    // each run is read straight into place.
    const u32 table = r.archive.entries();
    const u32 count =
        std::min<u32>(table - at, std::max<u32>(1, static_cast<u32>(k_mask_window_bytes / rb)));
    r.window.resize(count * rb);
    r.ok.assign(count, u8{0});
    Vector<archive::Fetch> fetches;
    fetches.reserve(count);
    for (u32 k = 0; k < count; ++k)
      fetches.push_back(archive::Fetch{at + k, r.window.data() + u64{k} * rb, false});
    archive::FetchOptions options;
    options.depth = 8;
    options.run_bytes = 256 * 1024;
    archive::FetchStats stats;
    r.archive.fetch(std::span<archive::Fetch>(fetches.data(), fetches.size()), options, nullptr,
                    nullptr, &stats);
    for (u32 k = 0; k < count; ++k)
      r.ok[k] = fetches[k].ok ? 1 : 0;
    r.first = at;
    r.count = count;
    ++r.stats.windows;
    r.stats.bytes += stats.bytes;
  }
  if (r.ok[at - r.first] == 0) return false;
  return copy_out(r.window.data() + u64{at - r.first} * rb);
}

bool MaskLevel::sample(i64 x_mm, f64 x_frac, i64 z_mm, f64 z_frac, f32 level, Vector<f32>& weights,
                       f32& wetness) const {
  weights.assign(info_.palette, 0.0f);
  wetness = 0;
  const scene_gen::MaskTileRef at = scene_gen::mask_tile_of(info_, x_mm, x_frac, z_mm, z_frac);
  Vector<u32> words(scene_gen::mask_tile_words(info_.cells));
  if (!tile(at.tx, at.tz, {words.data(), words.size()})) return false;
  const scene_gen::MaskSample s =
      scene_gen::mask_sample(info_, {words.data(), words.size()}, at, level);
  for (u32 ch = 0; ch < scene_gen::k_mask_channels; ++ch) {
    const u32 layer = (words[0] >> (8 * ch)) & 0xFFu;
    if (layer < info_.palette) weights[layer] += s.weight[ch];
  }
  wetness = s.wetness;
  return true;
}

namespace {
bool level_info(const void* state, scene_gen::GroundMaskInfo& out) noexcept {
  const MaskLevel& level = *static_cast<const MaskLevel*>(state);
  if (!level.is_open()) return false;
  out = level.info();
  return true;
}
bool level_tile(const void* state, i32 tx, i32 tz, std::span<u32> words) noexcept {
  return static_cast<const MaskLevel*>(state)->tile(tx, tz, words);
}
bool level_present(const void* state, i32 tx, i32 tz) noexcept {
  return static_cast<const MaskLevel*>(state)->present(tx, tz);
}
constexpr scene_gen::GroundMaskOps k_level_ops{
    .present = &level_present, .info = &level_info, .tile = &level_tile};
}  // namespace

scene_gen::GroundMasks MaskLevel::masks() const noexcept {
  return is_open() ? scene_gen::GroundMasks{&k_level_ops, this} : scene_gen::GroundMasks{};
}

}  // namespace engine::tileset
