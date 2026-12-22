#include "detail.h"
#include "geology.h"

#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/log/log.h>
#include <core/schema/json_reflect.h>
#include <domain/assets/mesh_generator.h>
#include <domain/geometry/cluster_pages.h>
#include <domain/geometry/material_sampling.h>
#include <domain/materials/materials.h>
#include <domain/rocks/deposits.h>
#include <domain/texture/material_textures.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>

namespace engine::rocks {
namespace {
using namespace detail;
ENGINE_LOG_CATEGORY_DEFINE(log_deposit_build, "deposits");
// G191: how many times a patch over the cluster limit is built again at half its budget.
constexpr u32 k_deposit_cluster_attempts = 8;
constexpr i32 k_dx[] = {-1, 0, 1, -1, 1, -1, 0, 1};
constexpr i32 k_dz[] = {-1, -1, -1, 0, 0, 1, 1, 1};
constexpr f64 k_diag = 1.4142135623730951;
constexpr f32 k_min_depth = 0.001f;
// G143: the longest facet a loose fragment is built with, metres (rocks.md, "Where the triangles
// go"): 4 cm since G143's third pass, whose loose clasts are 5-40 cm (2 cm while 4-32 mm pebbles
// were fragments).
constexpr f64 k_clast_edge = 0.04;
// G143: squared, a block's sampled top may be 3% steeper than the repose (a cone's facets are its
// secants), still under the 39-40 degree friction of talus (rocks.md, "What a face sheds").
constexpr f64 k_rest_slack = 1.0609;
bool fail(std::string& error, const char* field) {
  error = std::string("engine.rocks deposits: invalid ") + field;
  return false;
}
bool in(f64 v, f64 lo, f64 hi) { return v >= lo && v <= hi; }
f64 tangent(f32 degrees) {
  const f64 a = wide(degrees) * (k_pi / 180.0);
  return det::sin(a) / det::cos(a);
}
u32 neighbour(u32 i, u32 w, u32 h, u32 d) {
  const i32 x = static_cast<i32>(i % w) + k_dx[d];
  const i32 z = static_cast<i32>(i / w) + k_dz[d];
  return x < 0 || z < 0 || x >= static_cast<i32>(w) || z >= static_cast<i32>(h)
             ? ~0u
             : static_cast<u32>(z) * w + static_cast<u32>(x);
}
f64 step(u32 d, f64 spacing) { return (k_dx[d] != 0 && k_dz[d] != 0) ? spacing * k_diag : spacing; }
std::string canonical(const DepositPatch& p) {
  JsonWriteOptions o;
  o.pretty = false;
  JsonValue json = schema::to_json(p);
  drop_absent_sampling(json);
  // G143 (DepositPatch version 2): a patch without blocks says nothing of them, so every patch
  // written before keeps its key.
  if (p.blocks.empty() && json.is_object()) {
    json.as_object().erase(std::string("blocks"));
    json.as_object().erase(std::string("block_triangles"));
  }
  if (json.is_object()) {
    if (p.sink.empty()) json.as_object().erase(std::string("sink"));
    if (p.slope.empty()) json.as_object().erase(std::string("slope"));
  }
  return write_json(json, o);
}
struct Front {
  f64 head;
  f64 distance;
  u32 cell;
};
bool less_front(const Front& a, const Front& b) {
  if (a.head != b.head) return a.head < b.head;
  if (a.distance != b.distance) return a.distance > b.distance;
  return a.cell > b.cell;
}
// Same diagonal as the surface mesh, not bilinear interpolation through a different surface.
f64 sample(const DepositPatch& p, const Vector<f32>& values, f64 x, f64 z) {
  const f64 fx = std::clamp(x / wide(p.spacing_m), 0.0, static_cast<f64>(p.width - 1));
  const f64 fz = std::clamp(z / wide(p.spacing_m), 0.0, static_cast<f64>(p.depth - 1));
  const u32 ix = std::min(static_cast<u32>(fx), p.width - 2);
  const u32 iz = std::min(static_cast<u32>(fz), p.depth - 2);
  const f64 u = fx - ix, v = fz - iz;
  const u32 a = iz * p.width + ix;
  if (u + v <= 1.0)
    return wide(values[a]) * (1.0 - u - v) + wide(values[a + 1]) * u +
           wide(values[a + p.width]) * v;
  return wide(values[a + 1]) * (1.0 - v) + wide(values[a + p.width]) * (1.0 - u) +
         wide(values[a + p.width + 1]) * (u + v - 1.0);
}
// ---- G143: cones, shed blocks and the formation's beds (rocks.md, "What a face sheds") ----
f64 cube_root(f64 v) { return v > 0.0 ? det::exp(det::log(v) / 3.0) : 0.0; }
i64 floor_div_mm(i64 a, i64 b) {
  const i64 q = a / b;
  return q - (a % b < 0 ? 1 : 0);
}
i64 floor_mod(i64 a, i64 b) {
  const i64 r = a % b;
  return r < 0 ? r + b : r;
}
// The plan's f64 values on the patch mesh's diagonal, at world millimetres inside the window. The
// place is counted in samples from the region's corner, `from`, and not from the window's (G192):
// the fraction between two samples is then rounded alike in every window that holds them.
f64 plan_sample(const DepositPlan& p, const DepositWindow& from, const Vector<f64>& values,
                i64 x_mm, i64 z_mm) {
  const f64 s = static_cast<f64>(p.spacing_mm);
  const u32 ox = static_cast<u32>((p.x_mm - from.x0) / p.spacing_mm);
  const u32 oz = static_cast<u32>((p.z_mm - from.z0) / p.spacing_mm);
  const f64 fx = std::clamp(static_cast<f64>(x_mm - from.x0) / s, static_cast<f64>(ox),
                            static_cast<f64>(ox + p.width - 1));
  const f64 fz = std::clamp(static_cast<f64>(z_mm - from.z0) / s, static_cast<f64>(oz),
                            static_cast<f64>(oz + p.depth - 1));
  const u32 ix = std::min(static_cast<u32>(fx), ox + p.width - 2);
  const u32 iz = std::min(static_cast<u32>(fz), oz + p.depth - 2);
  const f64 u = fx - ix, v = fz - iz;
  const u32 a = (iz - oz) * p.width + (ix - ox);
  if (u + v <= 1.0) return values[a] * (1.0 - u - v) + values[a + 1] * u + values[a + p.width] * v;
  return values[a + 1] * (1.0 - v) + values[a + p.width] * (1.0 - u) +
         values[a + p.width + 1] * (u + v - 1.0);
}
// Horizontal distance between two samples, metres: integer millimetres, one correctly rounded root.
f64 sample_distance(const DepositPlan& p, u32 a, u32 b) {
  const i64 dx = (static_cast<i64>(a % p.width) - static_cast<i64>(b % p.width)) * p.spacing_mm;
  const i64 dz = (static_cast<i64>(a / p.width) - static_cast<i64>(b / p.width)) * p.spacing_mm;
  return std::sqrt(static_cast<f64>(dx * dx + dz * dz)) / 1000.0;
}
// The cone's surface `r` metres from its apex: straight at the repose slope `t` for three quarters
// of its nominal length (`height / t`), then easing linearly to the toe slope `t2` over one more
// nominal length, then `t2`: the straight-over-concave profile of Kirkby and Statham's screes.
f64 cone_surface(f64 apex, f64 height, f64 t, f64 t2, f64 r) {
  const f64 rb = 0.75 * height / t, len = height / t;
  if (r <= rb) return apex - t * r;
  const f64 u = r - rb;
  if (u <= len) return apex - t * rb - t * u + (t - t2) * u * u / (2.0 * len);
  return apex - t * rb - 0.5 * (t + t2) * len - t2 * (u - len);
}
// ---- G143's third pass: the bed is rubble (rocks.md, "The bed is rubble") ----
// The top is drawn at k_clast_step_mm, and raised by the clasts a scree's surface is made of,
// anchored to the world. Three lattices, k_clast_cell_mm and twice and four times it, one clast a
// cell: its centre, size, turn and tilt drawn from the cell's world coordinates, so a clast is
// where it is whatever patch or tile builds it. A lattice's clasts stand only where the bed's own
// clast size is near its cell's (fine at a pile's apex, coarse at its toe: fall sorting). Since
// G182 a clast is an angular block, a hexagon in plan elongated as talus blocks are, its top a
// tilted low roof, its sides a steep bevel, standing 0.2-0.5 of its size, and the bed between the
// largest sinks into hollows (talus is openwork, angular clasts on each other with voids between:
// Verdian et al. 2021, Sanders et al. 2009); where clasts overlap the higher wins. The top is drawn
// at k_clast_step_mm, 10 cm since G182 (12.5 before), so a 0.3 m clast spans three steps. Clasts
// finer than the step are the material's.
constexpr i64 k_clast_step_mm = 100;
constexpr i64 k_clast_cell_mm = 500;
constexpr f64 k_clast_stand_lo = 0.2;  // a clast's height over the bed, of its size (authored)
constexpr f64 k_clast_stand_hi = 0.5;
constexpr f64 k_clast_tilt = 0.5;    // the top's tilt, of its height across the half-size
constexpr f64 k_clast_roof = 0.35;   // the roof's rise from the edges to the ridges, of its height
constexpr f64 k_clast_bevel = 0.12;  // the sides' run, of the half-size
constexpr f64 k_clast_void = 0.15;   // the hollows' depth between the largest, of the clast size
constexpr f64 k_hexagon[6][2] = {{1, 0},  {0.5, 0.8660254037844386},   {-0.5, 0.8660254037844386},
                                 {-1, 0}, {-0.5, -0.8660254037844386}, {0.5, -0.8660254037844386}};
constexpr f64 k_clast_fade_m = 0.3;   // a bed thinner than this shows its clasts in proportion
constexpr f64 k_clast_sorting = 10;   // the toe's clasts against the apex's (authored)
constexpr i64 k_clast_slope_mm = 25;  // the half step the relief's gradient is taken over
constexpr const char* k_scree_role = "rock/scree";  // G148's granular role
constexpr f64 k_toe_run_m = 1.5;  // how far past the outline the toe's clasts thin by e (authored)
// G190 (rocks.md, "Where a pile comes to rest"): the most a pile's own surface may stand over the
// ground at the first bare sample past its outline. A surface that meets the ground stands under
// it there; one cut by `runout_m` or by the pile's height ends in a wall. The bound is the lowest
// the bed's coarsest drawn clast stands (k_clast_stand_lo of the smallest clast of the 2 m lattice,
// 0.55 of its cell): 0.22 m, a step the toe's own clasts hide.
constexpr f64 k_cut_m = k_clast_stand_lo * 0.55 * static_cast<f64>(k_clast_cell_mm << 2) / 1000.0;
// G190: how many times a cut pile is moved on down its fall line before a cut pile is refused, and
// the most rounds of the flood a plan runs.
constexpr u32 k_rest_moves = 8;
constexpr u32 k_rest_rounds = 32;
u64 clast_hash(i64 x, i64 z, u64 o) {
  return mix64(static_cast<u64>(x) * 0x9E3779B97F4A7C15ull ^ mix64(static_cast<u64>(z) + o));
}
f64 unit_of(u64 h, u32 k) { return static_cast<f64>((h >> (k * 16)) & 0xffffu) / 65535.0; }
// The share of a lattice of `cell_m` cells a bed whose clasts are `size_m` across shows.
f64 lattice_share(f64 size_m, f64 cell_m) {
  const f64 t = std::clamp((size_m / cell_m - 0.35) / 0.35, 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}
f64 clast_height(i64 x_mm, i64 z_mm, f64 size_m) {
  f64 best = 0;
  for (u32 o = 0; o < 3; ++o) {
    const i64 cell = k_clast_cell_mm << o;
    const f64 cell_m = static_cast<f64>(cell) / 1000.0;
    const f64 share = lattice_share(size_m, cell_m);
    if (share <= 0) continue;
    const i64 cx = floor_div_mm(x_mm, cell), cz = floor_div_mm(z_mm, cell);
    for (i64 dz = -1; dz <= 1; ++dz)
      for (i64 dx = -1; dx <= 1; ++dx) {
        const u64 h = clast_hash(cx + dx, cz + dz, o + 1), g = mix64(h);
        const f64 s = cell_m * (0.55 + 0.4 * unit_of(h, 0));  // across, metres
        const f64 ox =
            static_cast<f64>((cx + dx) * cell) / 1000.0 + cell_m * (0.2 + 0.6 * unit_of(h, 1));
        const f64 oz =
            static_cast<f64>((cz + dz) * cell) / 1000.0 + cell_m * (0.2 + 0.6 * unit_of(h, 2));
        f64 ux = unit_of(h, 3) - 0.5, uz = unit_of(g, 0) - 0.5;
        const f64 len = std::sqrt(ux * ux + uz * uz);
        if (len < 1e-3) {
          ux = 1;
          uz = 0;
        } else {
          ux /= len;
          uz /= len;
        }
        const f64 px = static_cast<f64>(x_mm) / 1000.0 - ox,
                  pz = static_cast<f64>(z_mm) / 1000.0 - oz;
        // G182 (rocks.md, "The bed is rubble"): an angular block, not a plate. In plan a hexagon
        // in the clast's own frame, each face's distance from the centre drawn 0.7-1 of the
        // half-size, elongated a / b 1.7-2.6 (Wegner et al. 2021's medians for talus blocks); its
        // top a low roof whose ridges follow the hexagon in, tilted about both axes; its sides a
        // steep bevel; its height drawn 0.2-0.5 of its size (several heights).
        const f64 u = (px * ux + pz * uz) / (0.5 * s);
        const f64 v = (pz * ux - px * uz) / (0.5 * s / (1.7 + 0.9 * unit_of(g, 1)));
        if (u * u > 1.0 || v * v > 4.0 / 3.0) continue;  // the hexagon's box: 1 and 2 / sqrt(3)
        const u64 e = mix64(g ^ 0x6182ull), f = mix64(e);
        f64 inside = 1e9, reach = 0;
        for (u32 k = 0; k < 6; ++k) {
          const f64 c = 0.7 + 0.3 * unit_of(k < 4 ? e : f, k & 3u);
          inside = std::min(inside, c - (k_hexagon[k][0] * u + k_hexagon[k][1] * v));
          reach = std::max(reach, c);
        }
        if (inside <= 0) continue;
        const f64 stand = k_clast_stand_lo + (k_clast_stand_hi - k_clast_stand_lo) * unit_of(f, 2);
        const f64 tilt = k_clast_tilt * ((unit_of(g, 2) - 0.5) * u + (unit_of(g, 3) - 0.5) * v);
        const f64 roof = 1.0 - k_clast_roof + k_clast_roof * inside / reach;
        best = std::max(
            best, share * stand * s * (1.0 + tilt) * roof * std::min(1.0, inside / k_clast_bevel));
      }
  }
  // The bed between the largest clasts lies in hollows (Sanders et al. 2009's open pores under
  // the larger clasts): it sinks by k_clast_void of the bed's clast size where the clasts that
  // size shows stand, so the clasts stand out of hollows and not off a floor.
  f64 hollow = 0;
  for (u32 o = 0; o < 3; ++o)
    hollow =
        std::max(hollow, lattice_share(size_m, static_cast<f64>(k_clast_cell_mm << o) / 1000.0));
  return best - k_clast_void * size_m * hollow;
}
bool ascii_equal(std::string_view a, const char* b) {
  usize i = 0;
  for (; i < a.size() && b[i] != 0; ++i) {
    const char x = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
    const char y = b[i] >= 'A' && b[i] <= 'Z' ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
    if (x != y) return false;
  }
  return i == a.size() && b[i] == 0;
}
// The rock a bed sheds (DepositLithology): a row naming it, else its name as a type's, else none.
bool bed_rock(const DepositLayer& layer, std::string_view name, RockType& out) {
  for (const auto& row : layer.lithology)
    if (row.bed == name) {
      out = row.type;
      return true;
    }
  for (u32 t = 0; t <= static_cast<u32>(RockType::Dolostone); ++t)
    if (valid_rock_type(static_cast<RockType>(t)) &&
        ascii_equal(name, rock_type_name(static_cast<RockType>(t)))) {
      out = static_cast<RockType>(t);
      return true;
    }
  return false;
}
struct BedAt {
  RockType type;
  f64 thickness_m;  // the bed's thickness; 0 without a formation
};
}  // namespace

f64 deposit_convergence(const DepositPlan& p, u32 i, u32 k) {
  const u32 w = p.width, x = i % w, z = i / w;
  if (k == 0 || x < k || z < k || x + k >= w || z + k >= p.depth) return 0.0;
  const f64 s = static_cast<f64>(p.spacing_mm) / 1000.0 * static_cast<f64>(k);
  auto h = [&](u32 xx, u32 zz) { return p.ground[zz * w + xx]; };
  const f64 c = h(x, z);
  const f64 hx = (h(x + k, z) - h(x - k, z)) / (2.0 * s);
  const f64 hz = (h(x, z + k) - h(x, z - k)) / (2.0 * s);
  const f64 hxx = (h(x + k, z) - 2.0 * c + h(x - k, z)) / (s * s);
  const f64 hzz = (h(x, z + k) - 2.0 * c + h(x, z - k)) / (s * s);
  const f64 hxz =
      (h(x + k, z + k) - h(x + k, z - k) - h(x - k, z + k) + h(x - k, z - k)) / (4.0 * s * s);
  const f64 q = hx * hx + hz * hz;
  if (q <= 0.0) return 0.0;
  // Contour (plan) curvature, the sign a hollow is positive in: zero where contours are straight.
  return (hxx * hz * hz - 2.0 * hxz * hx * hz + hzz * hx * hx) / (q * std::sqrt(q));
}

f64 deposit_wall_temperature(const DepositClimate& c, const scene_gen::SiteSample& at,
                             f64 latitude_deg) {
  const f64 air =
      wide(c.temperature_c) - wide(c.lapse_c_per_km) * (at.elevation - c.datum_m) / 1000.0;
  // The unit normal's horizontal part toward the equator, -1..1. North is -z, so the equator lies
  // along +z north of it and -z south of it; on it neither way is toward it. The angle between the
  // wall's bearing and the equator's is never formed: its cosine is `down_z`, a unit vector's
  // component. One correctly rounded root, so the same bits from every toolchain.
  const f64 toward = latitude_deg > 0.0 ? at.down_z : latitude_deg < 0.0 ? -at.down_z : 0.0;
  const f64 tilt = toward * at.slope / std::sqrt(1.0 + at.slope * at.slope);
  // SOURCE-TO-VERIFY (G193): a shaded wall stands at about the air's temperature and a sunny one
  // above it (Magnin 2019, Czekirda 2023), linearly in the sun it gets (Boeckli 2012, Magnin 2019):
  // deposit-climate-grounding.md, "The wall's temperature". Not the site's `sunward`, whose
  // south-west axis is the afternoon a plant feels.
  return air + wide(c.aspect_c) * (1.0 + tilt);
}
f64 deposit_supply_share(const DepositClimate& c, const scene_gen::SiteSample& at,
                         f64 latitude_deg) {
  const f64 wall = deposit_wall_temperature(c, at, latitude_deg);
  // SOURCE-OWED (G193): a plateau with smoothstep ends, and one `outside` past both of them, are
  // choices (deposit-climate-grounding.md, "The band").
  const f64 past = std::max(wide(c.frost_min_c) - wall, wall - wide(c.frost_max_c));
  if (past <= 0.0) return 1.0;
  const f64 t = c.soft_c > 0.0f ? clamp01(past / wide(c.soft_c)) : 1.0;
  return 1.0 - (1.0 - wide(c.outside)) * (t * t * (3.0 - 2.0 * t));
}

namespace {
// Everything a plan refuses a layer for but its ground and the count of its samples.
bool check_layer(const DepositLayer& p, gfx::FormationParams& formation, std::string& error) {
  if (!in(wide(p.spacing_m), .25, 8)) return fail(error, "spacing_m");
  const i64 spacing = scene_gen::nearest_mm(wide(p.spacing_m));
  if (static_cast<f32>(static_cast<f64>(spacing) / 1000.0) != p.spacing_m)
    return fail(error, "spacing_m (whole millimetres)");
  for (u32 a = 0; a < 2; ++a) {
    if (!in(p.region_min[a], -1e8, 1e8) || !in(p.region_max[a], -1e8, 1e8) ||
        p.region_max[a] <= p.region_min[a])
      return fail(error, "region_min/max");
    if (scene_gen::nearest_mm(p.region_min[a]) % spacing != 0 ||
        scene_gen::nearest_mm(p.region_max[a]) % spacing != 0)
      return fail(error, "region alignment");
  }
  if (p.max_samples < 4 || p.max_samples > 1048576) return fail(error, "max_samples");
  if (!in(wide(p.source_deg), 40, 85) || !in(wide(p.repose_deg), 25, 40) ||
      p.source_deg <= p.repose_deg)
    return fail(error, "source_deg/repose_deg");
  if (!in(wide(p.runout_m), 1, 1000) || !in(wide(p.channel_area_m2), 1, 1e6) ||
      !in(wide(p.channel_deg), 1, 30) || !in(wide(p.sediment_depth_m), 0, 2) ||
      !in(wide(p.clear_m), 0, 100))
    return fail(error, "deposition controls");
  if (!in(wide(p.supply_m), 0, 50) || !in(wide(p.toe_deg), 20, 40) || p.toe_deg > p.repose_deg)
    return fail(error, "supply controls (supply_m 0..50, toe_deg 20..repose_deg)");
  if (!in(wide(p.shadow_deg), 15, 45) || !in(wide(p.blocks_per_100m2), 0, 400) ||
      !in(wide(p.block_decay_m), 1, 500) || !in(wide(p.block_m), .1, 6) ||
      !in(wide(p.buried_min), 0, .9) || !in(wide(p.buried_max), 0, .9) ||
      p.buried_min > p.buried_max)
    return fail(error, "block controls (shadow_deg, blocks_per_100m2, block_m, buried_min/max)");
  if (p.lithology.size() > 64) return fail(error, "lithology (at most 64 rows)");
  for (const auto& row : p.lithology)
    if (!valid_rock_type(row.type)) return fail(error, "lithology type");
  if (p.climate.has_value()) {
    const DepositClimate& c = *p.climate;
    if (!in(wide(c.temperature_c), -40, 40) || !in(c.datum_m, -1e6, 1e6) ||
        !in(wide(c.lapse_c_per_km), 0, 10) || !in(wide(c.aspect_c), 0, 10) ||
        !in(wide(c.frost_min_c), -40, 40) || !in(wide(c.frost_max_c), -40, 40) ||
        c.frost_min_c > c.frost_max_c || !in(wide(c.soft_c), 0, 40) || !in(wide(c.outside), 0, 1))
      return fail(error,
                  "climate (temperature_c and frost_min_c/max_c -40..40, min at most max, "
                  "lapse_c_per_km 0..10, aspect_c 0..10, soft_c 0..40, outside 0..1)");
  }
  if (p.formation.has_value()) {
    std::string why;
    if (!gfx::validate_formation(*p.formation, &why) ||
        !gfx::pack_formation(*p.formation, formation, &why)) {
      error = "engine.rocks deposits: formation: " + why;
      return false;
    }
  }
  return true;
}
// The plan over `over`, a rectangle of the region's samples: the region itself, or a cell's window
// (G192), when `region` is the layer's and `open_feet` says, a pile of `out.piles` each, whether
// its fall lines came in over an edge of the window the region goes on past.
bool plan_window(const DepositLayer& p, const gfx::FormationParams& formation,
                 const scene_gen::Ground& ground, const DepositWindow& over, DepositPlan& out,
                 std::string& error, const scene_gen::Ground* uncut, const scene_gen::Site* site,
                 const DepositWindow* region, Vector<u8>* open_feet) {
  const i64 spacing = scene_gen::nearest_mm(wide(p.spacing_m));
  DepositPlan plan;
  plan.x_mm = over.x0;
  plan.z_mm = over.z0;
  plan.spacing_mm = spacing;
  const u64 w = static_cast<u64>((over.x1 - over.x0) / spacing) + 1;
  const u64 h = static_cast<u64>((over.z1 - over.z0) / spacing) + 1;
  if (w > p.max_samples || h > p.max_samples || w * h > p.max_samples)
    return fail(error, "max_samples (region exceeds grid budget)");
  plan.width = static_cast<u32>(w);
  plan.depth = static_cast<u32>(h);
  const u32 n = plan.width * plan.depth;
  plan.ground.resize(n);
  plan.thickness.resize(n, 0.0f);
  plan.coarse.resize(n, 0.0f);
  plan.drainage_m2.resize(n, wide(p.spacing_m) * wide(p.spacing_m));
  Vector<u32> order(n), next(n, ~0u);
  Vector<f64> slopes(n, 0.0);
  for (u32 i = 0; i < n; ++i) {
    plan.ground[i] = ground.surface_mm(plan.x_mm + static_cast<i64>(i % plan.width) * spacing,
                                       plan.z_mm + static_cast<i64>(i / plan.width) * spacing);
    if (!in(plan.ground[i], -1e6, 1e6)) return fail(error, "ground height (finite +/-1e6 m)");
    order[i] = i;
  }
  for (u32 i = 0; i < n; ++i)
    for (u32 d = 0; d < 8; ++d) {
      const u32 j = neighbour(i, plan.width, plan.depth, d);
      if (j == ~0u) continue;
      const f64 slope = (plan.ground[i] - plan.ground[j]) / step(d, wide(p.spacing_m));
      if (slope > slopes[i]) {
        slopes[i] = slope;
        next[i] = j;
      }
    }
  std::sort(order.begin(), order.end(), [&](u32 a, u32 b) {
    return plan.ground[a] != plan.ground[b] ? plan.ground[a] > plan.ground[b] : a < b;
  });
  for (u32 i : order)
    if (next[i] != ~0u) plan.drainage_m2[next[i]] += plan.drainage_m2[i];
  // ---- What a face sheds (G143; rocks.md, "What a face sheds") ----
  // One rule for every foot: the face area routed to it, times the layer's supply (the wall's
  // retreat since the ice left), stands as a pile at the repose angle against the face. A gully
  // routes much face to one foot, so its pile is a cone; a planar face routes a column of face to
  // each foot, so neighbouring piles are one sheet whose depth follows the face's height. The
  // deposit is the union of the piles' surfaces, so where they meet there is no step.
  Vector<Front> queue;
  const u32 pw = plan.width, pd = plan.depth;
  auto world_x = [&](u32 cell) { return plan.x_mm + static_cast<i64>(cell % pw) * spacing; };
  auto world_z = [&](u32 cell) { return plan.z_mm + static_cast<i64>(cell / pw) * spacing; };
  const f64 source = tangent(p.source_deg), repose = tangent(p.repose_deg);
  const f64 toe = tangent(p.toe_deg), sp = wide(p.spacing_m);
  // Face area: a steep sample's own surface area plus what flows into it, carried down steepest
  // descent through every sample that cannot hold it until it reaches one that can, its foot.
  // G190 (rocks.md, "Where a pile comes to rest"): a pile stands only where the ground is gentler
  // than its own toe (`toe_deg`, the 31-34 degree concave base of a talus), because a surface that
  // falls at the repose and eases to the toe meets nothing steeper than that; on a transit slope
  // rock rolls and bounces on (Dorren 2003's source, transit and deposition zones), so a sample no
  // gentler than the toe carries what reaches it. Until G190 the first sample under `source_deg`
  // was the foot, and on ground that grades through 35 to 50 degrees below a face every pile stood
  // on ground steeper than its own surface, which never met the ground. A sample on the region's
  // border whose lower neighbours are all outside it falls away out of the region, at a slope the
  // plan cannot see: what reaches it leaves the region and is refused, so no pile stands there cut
  // by the region's edge.
  // G190: a source is a rock face of the land, not a face a ground edit cut. With the ground before
  // its edits, a sample sheds only where that ground is steep too, so a channel's cut bank (45-56
  // degrees in the forest, where 649 piles were shed into a stream's bed) or a bench's riser sheds
  // nothing; it still carries what falls onto it from a real face above.
  Vector<u8> natural;  // empty: every steep sample is a face of the land
  if (uncut != nullptr && uncut->present()) {
    Vector<f64> before(n);
    for (u32 i = 0; i < n; ++i) {
      before[i] = uncut->surface_mm(world_x(i), world_z(i));
      if (!in(before[i], -1e6, 1e6)) return fail(error, "uncut ground height (finite +/-1e6 m)");
    }
    natural.assign(n, 0);
    for (u32 i = 0; i < n; ++i)
      for (u32 d = 0; d < 8 && natural[i] == 0; ++d) {
        const u32 j = neighbour(i, pw, pd, d);
        if (j != ~0u && (before[i] - before[j]) / step(d, sp) >= source) natural[i] = 1;
      }
  }
  auto sheds = [&](u32 i) { return slopes[i] >= source && (natural.empty() || natural[i] != 0); };
  auto carries = [&](u32 i) {
    if (slopes[i] >= toe) return true;
    const u32 x = i % pw, z = i / pw;
    return next[i] == ~0u && (x == 0 || z == 0 || x + 1 == pw || z + 1 == pd);
  };
  // G193 (rocks.md, "A supply read from the site"): with a climate, each shedding sample's share of
  // `supply_m`, read at its own point of the world, and its area counts by it from here on, so a
  // foot's volume is the sum of what each part of its face sheds. Empty without one: the area is
  // whole.
  Vector<f64> share;
  if (p.climate.has_value()) {
    const scene_gen::Site& asked = site != nullptr ? *site : scene_gen::Site::fallback();
    share.assign(n, 0.0);
    for (u32 i = 0; i < n; ++i) {
      if (!sheds(i)) continue;
      const scene_gen::SiteSample here =
          asked.sample_mm(ground, world_x(i), world_z(i), scene_gen::k_site_form);
      share[i] = deposit_supply_share(*p.climate, here, asked.latitude_deg());
    }
  }
  auto shedding_m2 = [&](u32 i) {
    const f64 area = sp * sp * std::sqrt(1.0 + slopes[i] * slopes[i]);
    return share.empty() ? area : area * share[i];
  };
  Vector<f64> face_m2(n, 0.0), fed(n, 0.0);
  Vector<u32> up(n, ~0u);  // the inflow carrying the most face, to walk up the face by
  for (u32 i : order) {
    if (sheds(i) && next[i] != ~0u) face_m2[i] += shedding_m2(i);
    if (face_m2[i] <= 0.0 || !carries(i)) continue;
    const u32 j = next[i];
    if (j == ~0u) {
      plan.refused.push_back({world_x(i), world_z(i), face_m2[i] * wide(p.supply_m), 0.0});
      continue;
    }
    if (carries(j))
      face_m2[j] += face_m2[i];
    else
      fed[j] += face_m2[i];
    if (up[j] == ~0u || face_m2[i] > face_m2[up[j]] || (face_m2[i] == face_m2[up[j]] && i < up[j]))
      up[j] = i;
  }
  // G192: the samples a fall line may reach from past the window, highest first, so a sample's
  // upstream is marked before it is: a carrying sample on an edge the region goes on past, and
  // everything below one down to its foot. Empty for a region planned whole.
  Vector<u8> open;
  if (region != nullptr) {
    open.assign(n, 0);
    const bool west = over.x0 > region->x0, east = over.x1 < region->x1;
    const bool north = over.z0 > region->z0, south = over.z1 < region->z1;
    for (u32 i : order) {
      if (!carries(i)) continue;
      const u32 x = i % pw, z = i / pw;
      if ((west && x == 0) || (east && x + 1 == pw) || (north && z == 0) || (south && z + 1 == pd))
        open[i] = 1;
      if (open[i] != 0 && next[i] != ~0u) open[next[i]] = 1;
    }
  }
  struct Pile {
    u32 foot;
    u32 apex;
    f64 top;     // the apex's world height
    f64 height;  // over the foot
    f64 volume;
    f64 held;
    f64 lead;  // horizontally, from the apex sample to where the face reaches the top
  };
  Vector<Pile> piles;
  // Each foot's height from the supply delivered to it, per metre of foot. Every foot spreads its
  // own volume along the foot over its own pile's reach r = h / tan(repose) through a kernel
  // 1.5 (1 - d / r)^2 / r, which integrates to one along a line, and a foot's pile is the wedge
  // that holds what it receives, h^2 a = q, a = (1/tan(repose) - 1/tan(face)) / 2 its section
  // against the face. Under a planar face q is the face's own supply per metre: a sheet whose
  // height goes as the root of the face's. A foot fed by a gully receives 1.5 V / r: h^3 = 1.5 V
  // tan(repose) / a, and its neighbours' wedges stand h (1 - d / r), so the pile's top falls along
  // the wall at the repose angle, the cone's own surface: a cone (G183; rocks.md, "Cones that climb
  // their gullies"). The triangle kernel before it gave the neighbours h sqrt(1 - d / r), a ridge
  // standing above the cone's surface along the wall that filled the apron between gullies to
  // nearly the cones' height. The kernel is divided by its own sum over feet a spacing apart along
  // a line, 1 + sp^2 / (2 r^2) (exact where r is a whole number of spacings), so a short pile's
  // volume is conserved on the lattice. Volume is conserved (the kernel integrates to one) and
  // every height is a function of its neighbourhood, updated together, so no pile competes with
  // another. A pile never stands above the wall it fell from.
  // A buried face sheds nothing (Fisher 1866, Lehmann 1933; Sanders 2012's negative feedback;
  // rocks.md, "How much a face sheds"): as the talus rises against its wall the part it buries
  // stops shedding, so a foot's supply is the layer's retreat times the face area above its pile's
  // top. Each steep sample's foot, and each pile's face samples by their height over its foot.
  Vector<u32> foot_of(n, ~0u);
  for (u32 s = order.size(); s-- > 0;) {  // lowest first: a sample's next is already known
    const u32 i = order[s];
    if (!carries(i) || next[i] == ~0u) continue;
    foot_of[i] = carries(next[i]) ? foot_of[next[i]] : next[i];
  }
  // G190: the face area delivered at each foot, and where a foot whose pile ended in a cut was
  // moved on to (`k_refused`: refused). A face sample's foot is its fall line's, followed on.
  constexpr u32 k_refused = ~1u;
  Vector<f64> at_foot(fed);
  Vector<u32> moved_to(n, ~0u);
  auto rest_of = [&](u32 f) {
    for (u32 guard = 0; f < n && moved_to[f] != ~0u && guard < n; ++guard)
      f = moved_to[f];
    return f;
  };
  Vector<u32> pile_of(n, ~0u), face_first;
  Vector<f64> face_rise, face_area;
  // The piles of a round: one a foot that holds face area, in sample order, and each one's face.
  auto gather = [&]() {
    piles.clear();
    std::fill(pile_of.begin(), pile_of.end(), ~0u);
    if (p.supply_m > 0)
      for (u32 i = 0; i < n; ++i)
        if (at_foot[i] > 0) {
          pile_of[i] = piles.size();
          piles.push_back({i, i, 0.0, 0.0, at_foot[i] * wide(p.supply_m), 0.0, 0.0});
        }
    face_first.assign(piles.size() + 1, 0);
    auto face_foot = [&](u32 i) {
      if (!sheds(i) || foot_of[i] == ~0u) return ~0u;
      const u32 f = rest_of(foot_of[i]);
      return f < n ? f : ~0u;
    };
    for (u32 i = 0; i < n; ++i) {
      const u32 f = face_foot(i);
      if (f != ~0u && pile_of[f] != ~0u) ++face_first[pile_of[f] + 1];
    }
    for (u32 k = 1; k < face_first.size(); ++k)
      face_first[k] += face_first[k - 1];
    face_rise.resize(face_first.back());
    face_area.resize(face_first.back());
    Vector<u32> fill(face_first);
    for (u32 i = 0; i < n; ++i) {
      const u32 f = face_foot(i);
      if (f == ~0u || pile_of[f] == ~0u) continue;
      const u32 at = fill[pile_of[f]]++;
      face_rise[at] = plan.ground[i] - plan.ground[f];
      face_area[at] = shedding_m2(i);
    }
  };
  // What pile k's face sheds while its pile stands `height` over its foot: the face above it.
  auto shed = [&](u32 k, f64 height) {
    f64 area = 0;
    for (u32 j = face_first[k]; j < face_first[k + 1]; ++j)
      if (face_rise[j] > height) area += face_area[j];
    return area * wide(p.supply_m);
  };
  auto stand = [&]() {
    if (piles.empty()) return;
    const i64 bucket = 8000;  // mm: feet bucketed on the world's 8 m lattice to find neighbours
    const u32 m = piles.size();
    Vector<i64> keys(m);
    Vector<u32> by_key(m);
    Vector<f64> a(m), wall(m, 0.0), q(m), tall(m);
    for (u32 k = 0; k < m; ++k) {
      const u32 f = piles[k].foot;
      keys[k] = floor_div_mm(world_x(f), bucket) * 4194304 + floor_div_mm(world_z(f), bucket);
      by_key[k] = k;
      for (u32 c = f, guard = 0; up[c] != ~0u && guard < 4096; ++guard) {
        c = up[c];
        wall[k] = std::max(wall[k], plan.ground[c] - plan.ground[f]);
      }
      const f64 face_slope = up[f] != ~0u ? slopes[up[f]] : source;
      a[k] = std::max(.5 * (1.0 / repose - 1.0 / face_slope), .1 / repose);
      tall[k] = cube_root(1.5 * piles[k].volume * repose / a[k]);
    }
    std::sort(by_key.begin(), by_key.end(),
              [&](u32 x, u32 y) { return keys[x] != keys[y] ? keys[x] < keys[y] : x < y; });
    Vector<f64> volume(m);
    for (u32 iteration = 0; iteration < 16; ++iteration) {
      std::fill(q.begin(), q.end(), 0.0);
      for (u32 g = 0; g < m; ++g)
        volume[g] = shed(g, tall[g]);
      for (u32 g = 0; g < m; ++g) {
        const f64 r = std::max(tall[g] / repose, sp);
        const f64 weight = 1.5 / (r * (1.0 + .5 * sp * sp / (r * r)));
        const i64 r_mm = static_cast<i64>(r * 1000.0) + 1;
        const i64 gx = world_x(piles[g].foot), gz = world_z(piles[g].foot);
        for (i64 bx = floor_div_mm(gx - r_mm, bucket); bx <= floor_div_mm(gx + r_mm, bucket); ++bx)
          for (i64 bz = floor_div_mm(gz - r_mm, bucket); bz <= floor_div_mm(gz + r_mm, bucket);
               ++bz) {
            const i64 key = bx * 4194304 + bz;
            auto it = std::lower_bound(by_key.begin(), by_key.end(), key,
                                       [&](u32 x, i64 v) { return keys[x] < v; });
            for (; it != by_key.end() && keys[*it] == key; ++it) {
              const f64 d = sample_distance(plan, piles[g].foot, piles[*it].foot);
              if (d < r) q[*it] += volume[g] * weight * (1.0 - d / r) * (1.0 - d / r);
            }
          }
      }
      // Halfway to the law's height each step: the fixed point is the same, and it settles.
      for (u32 k = 0; k < m; ++k)
        tall[k] = .5 * (tall[k] + std::sqrt(q[k] / a[k]));
    }
    for (u32 k = 0; k < m; ++k) {
      piles[k].height = std::min(tall[k], std::min(wall[k], 20.0));
      piles[k].volume = shed(k, piles[k].height);
    }
  };
  Vector<f64> best(n), apart(n, 0.0),
      under(n,
            -std::numeric_limits<f64>::infinity());  // the winning pile and how far from its apex
  Vector<u32> won(n, ~0u);
  struct Wave {
    f64 head;
    f64 r;
    u32 cell;
    u32 pile;
  };
  auto less_wave = [](const Wave& a, const Wave& b) {
    if (a.head != b.head) return a.head < b.head;
    if (a.r != b.r) return a.r > b.r;
    if (a.cell != b.cell) return a.cell > b.cell;
    return a.pile > b.pile;
  };
  Vector<Wave> waves;
  // Horizontal metres from a pile's apex: integer millimetres, one correctly rounded root.
  auto from_apex = [&](const Pile& pile, u32 cell) {
    return sample_distance(plan, cell, pile.apex);
  };
  auto flood = [&]() {
    std::fill(best.begin(), best.end(), -std::numeric_limits<f64>::infinity());
    std::fill(won.begin(), won.end(), ~0u);
    std::fill(apart.begin(), apart.end(), 0.0);
    std::fill(under.begin(), under.end(), -std::numeric_limits<f64>::infinity());
    waves.clear();
    for (u32 k = 0; k < piles.size(); ++k) {
      Pile& pile = piles[k];
      // The apex stands against the face above the foot, over the last sample of the face below the
      // pile's top: walk up the face along its largest inflow. A pile is never a point standing in
      // front of a face.
      pile.top = plan.ground[pile.foot] + pile.height;
      u32 c = pile.foot;
      for (u32 guard = 0; guard < 4096 && up[c] != ~0u && plan.ground[up[c]] < pile.top; ++guard)
        c = up[c];
      pile.apex = c;
      // The top meets the face between samples: lead metres up the face past the apex sample, so
      // the pile's surface is measured from there and not from the sample (G143's third pass: from
      // the sample, every pile stood up to half a spacing out from its face and held more than it
      // shed).
      const f64 rise = up[c] != ~0u ? slopes[up[c]] : 0.0;
      pile.lead = rise > 0.0 ? std::min((pile.top - plan.ground[c]) / rise, sp * k_diag) : 0.0;
      const f64 head = cone_surface(pile.top, pile.height, repose, toe, pile.lead);
      if (head - plan.ground[c] > static_cast<f64>(k_min_depth) &&
          (head > best[c] || (head == best[c] && k < won[c]))) {
        best[c] = head;
        apart[c] = pile.lead;
        won[c] = k;
        waves.push_back({head, pile.lead, c, k});
      }
    }
    std::make_heap(waves.begin(), waves.end(), less_wave);
    while (!waves.empty()) {
      std::pop_heap(waves.begin(), waves.end(), less_wave);
      const Wave f = waves.back();
      waves.pop_back();
      if (won[f.cell] != f.pile || best[f.cell] != f.head) continue;
      const Pile& pile = piles[f.pile];
      for (u32 d = 0; d < 8; ++d) {
        const u32 j = neighbour(f.cell, pw, pd, d);
        if (j == ~0u) continue;
        const f64 r = from_apex(pile, j) + pile.lead;
        if (r > wide(p.runout_m)) continue;
        const f64 head = cone_surface(pile.top, pile.height, repose, toe, r);
        // A pile is nowhere deeper than its own height over its foot: a pile on a bench at a
        // face's brink does not drape the face below it, nor one at a foot the drop past a ledge.
        // Where a surface reaches a sample but stands under its ground, what it would be there is
        // the edge field's continuation past the outline (rocks.md, "The edge and the seams").
        if (head - plan.ground[j] <= static_cast<f64>(k_min_depth))
          under[j] = std::max(under[j], head - plan.ground[j]);
        if (head - plan.ground[j] <= static_cast<f64>(k_min_depth) ||
            head - plan.ground[j] > pile.height || head < best[j] ||
            (head == best[j] && (r > apart[j] || (r == apart[j] && f.pile >= won[j]))))
          continue;
        best[j] = head;
        apart[j] = r;
        won[j] = f.pile;
        waves.push_back({head, r, j, f.pile});
        std::push_heap(waves.begin(), waves.end(), less_wave);
      }
    }
    for (Pile& pile : piles)
      pile.held = 0.0;
    for (u32 i = 0; i < n; ++i)
      if (won[i] != ~0u) piles[won[i]].held += std::min(best[i] - plan.ground[i], 20.0) * sp * sp;
  };
  // ---- A pile never ends in a cut (G190; rocks.md, "Where a pile comes to rest") ----
  // The flood stops a pile's surface where it meets the ground, and where `runout_m` or the pile's
  // own height stop it; at those last two the surface still stands over the ground and the bed
  // ended in a wall (19 m on the forest's 45-degree slopes). After each flood, a pile whose surface
  // at a bare sample beside its own stands more than `k_cut_m` over that sample's ground is moved
  // on down its fall line, over the next brink (a carrying sample) to the ground below it that can
  // hold it, and the round is run again; one with no brink below it, or that still cuts after
  // `k_rest_moves` moves, is refused, and the plan records its volume and where.
  Vector<f64> cut;
  Vector<u8> drape;
  for (u32 round = 0;; ++round) {
    plan.rounds = round + 1;
    gather();
    stand();
    flood();
    cut.assign(piles.size(), 0.0);
    for (u32 j = 0; j < n; ++j) {
      if (won[j] != ~0u) continue;
      for (u32 d = 0; d < 8; ++d) {
        const u32 i = neighbour(j, pw, pd, d);
        if (i == ~0u || won[i] == ~0u) continue;
        const Pile& pile = piles[won[i]];
        const f64 head =
            cone_surface(pile.top, pile.height, repose, toe, from_apex(pile, j) + pile.lead);
        cut[won[i]] = std::max(cut[won[i]], head - plan.ground[j]);
      }
    }
    // A pile on a bench at a brink that drapes the drop below it meets the ground at last, so it is
    // no cut, but it is a wedge that fills the drop and holds several times what it shed. It is
    // found by what it covers: ground that carries (steeper than the toe), lower than its own foot
    // by more than its height. Such a pile is moved on as a cut one is.
    drape.assign(piles.size(), 0);
    for (u32 j = 0; j < n; ++j) {
      const u32 k = won[j];
      if (k != ~0u && carries(j) && plan.ground[piles[k].foot] - plan.ground[j] > piles[k].height)
        drape[k] = 1;
    }
    auto bad = [&](u32 k) { return cut[k] > k_cut_m || drape[k] != 0; };
    bool any = false;
    for (u32 k = 0; k < piles.size(); ++k)
      any = any || bad(k);
    if (!any || round + 1 >= k_rest_rounds) break;
    for (u32 k = 0; k < piles.size(); ++k) {
      if (!bad(k)) continue;
      const u32 f = piles[k].foot;
      u32 g = ~0u;
      if (round < k_rest_moves) {
        bool passed = false;
        for (u32 c = f, guard = 0; guard < n; ++guard) {
          const u32 down = next[c];
          if (down == ~0u) break;
          // The pile's apex walks back up the way it came where no face flows in.
          if (up[down] == ~0u) up[down] = c;
          c = down;
          if (carries(c)) {
            passed = true;
            continue;
          }
          if (passed) {
            g = rest_of(c);
            break;
          }
        }
      }
      if (g >= n) {
        plan.refused.push_back({world_x(f), world_z(f), piles[k].volume, cut[k]});
        at_foot[f] = 0.0;
        moved_to[f] = k_refused;
      } else {
        at_foot[g] += at_foot[f];
        at_foot[f] = 0.0;
        moved_to[f] = g;
        if (!open.empty() && open[f] != 0) open[g] = 1;
        ++plan.moved;
      }
    }
  }
  for (f64 c : cut)
    plan.worst_cut_m = std::max(plan.worst_cut_m, c);
  // The piles that won a sample, and how far each reaches, for the sorting and the plan's record.
  Vector<f64> pile_reach(piles.size(), 0.0);
  for (u32 i = 0; i < n; ++i)
    if (won[i] != ~0u) pile_reach[won[i]] = std::max(pile_reach[won[i]], apart[i]);
  for (u32 k = 0; k < piles.size(); ++k) {
    if (piles[k].held <= 0.0) continue;
    DepositPile record;
    record.x_mm = world_x(piles[k].apex);
    record.z_mm = world_z(piles[k].apex);
    record.apex_m = piles[k].top;
    record.height_m = piles[k].height;
    record.face_m2 = at_foot[piles[k].foot];
    record.volume_m3 = piles[k].volume;
    record.held_m3 = piles[k].held;
    record.reach_m = pile_reach[k];
    record.foot = piles[k].foot;
    record.source = piles[k].apex;
    plan.piles.push_back(record);
    if (open_feet != nullptr) open_feet->push_back(open.empty() ? u8{0} : open[record.foot]);
  }
  const f64 channel = tangent(p.channel_deg);
  Vector<u32> from(n, ~0u);  // the face sample a deposit sample's rock is read at
  for (u32 i = 0; i < n; ++i) {
    const f64 talus = won[i] != ~0u ? std::min(best[i] - plan.ground[i], 20.0) : 0.0;
    const f64 sediment = plan.drainage_m2[i] >= wide(p.channel_area_m2)
                             ? wide(p.sediment_depth_m) * clamp01(1.0 - slopes[i] / channel)
                             : 0.0;
    plan.thickness[i] = static_cast<f32>(std::max(talus, sediment));
    if (talus > sediment) {
      // Fall sorting: fine at the apex, coarse at the toe (Kirkby and Statham).
      const u32 k = won[i];
      plan.coarse[i] = static_cast<f32>(.2 + .8 * clamp01(apart[i] / std::max(pile_reach[k], sp)));
      from[i] = piles[k].apex;
    }
  }

  // ---- The edge (G143; rocks.md, "The edge and the seams") ----
  // A signed field: inside the outline the deposit, no thicker than k_edge_slope times its
  // distance in (less half a spacing); outside, minus the same slope times the distance out. Near
  // the outline world-anchored value noise moves it, so its zero, where the bed's top meets the
  // ground, falls between the samples and wanders at the lattice's scale instead of following
  // them. Distances are a two-pass chamfer in whole millimetres, so they are exact everywhere.
  {
    const i64 straight = spacing, diagonal = scene_gen::nearest_mm(sp * k_diag);
    constexpr i64 far = std::numeric_limits<i64>::max() / 4;
    Vector<i64> d_out(n);
    for (u32 i = 0; i < n; ++i) {
      d_out[i] = plan.thickness[i] > k_min_depth ? 0 : far;
    }
    auto relax = [&](Vector<i64>& d, u32 i, u32 j, i64 step_mm) {
      if (j != ~0u && d[j] + step_mm < d[i]) d[i] = d[j] + step_mm;
    };
    for (u32 pass = 0; pass < 2; ++pass)
      for (u32 s = 0; s < n; ++s) {
        const u32 i = pass == 0 ? s : n - 1 - s;
        for (u32 d = 0; d < 8; ++d) {
          // Forward pass reads the neighbours before it (d 0..3), backward those after (4..7).
          if ((pass == 0) != (d < 4)) continue;
          const u32 j = neighbour(i, pw, pd, d);
          const i64 step_mm = (k_dx[d] != 0 && k_dz[d] != 0) ? diagonal : straight;
          relax(d_out, i, j, step_mm);
        }
      }
    const u64 edge_seed = mix64(p.seed ^ 0x6743ull);
    auto noise = [&](i64 x_mm, i64 z_mm) {
      const i64 gx = floor_div_mm(x_mm, k_edge_lattice_mm),
                gz = floor_div_mm(z_mm, k_edge_lattice_mm);
      const f64 tx = fade(static_cast<f64>(x_mm - gx * k_edge_lattice_mm) /
                          static_cast<f64>(k_edge_lattice_mm));
      const f64 tz = fade(static_cast<f64>(z_mm - gz * k_edge_lattice_mm) /
                          static_cast<f64>(k_edge_lattice_mm));
      const f64 a =
          lerp(lattice_value(edge_seed, gx, gz, 0), lattice_value(edge_seed, gx + 1, gz, 0), tx);
      const f64 b = lerp(lattice_value(edge_seed, gx, gz + 1, 0),
                         lattice_value(edge_seed, gx + 1, gz + 1, 0), tx);
      return 2.0 * lerp(a, b, tz) - 1.0;
    };
    plan.sink.assign(n, 0.0f);
    const f64 half = .5 * sp;
    const i64 near_mm = 3 * spacing / 2;
    for (u32 i = 0; i < n; ++i) {
      const f64 t = wide(plan.thickness[i]);
      const bool inside = t > static_cast<f64>(k_min_depth);
      // Outside, the piles' own surfaces continued under the ground where one reached, else the
      // toe's slope down from the outline.
      const f64 base = inside
                           ? t
                           : (under[i] > -std::numeric_limits<f64>::infinity()
                                  ? under[i]
                                  : -k_edge_slope * (static_cast<f64>(d_out[i]) / 1000.0 - half));
      // The noise moves only the first ring of bare samples outside the outline, out or in, so the
      // deposit inside keeps its surface and the meadow farther out is untouched.
      const bool ring = !inside && d_out[i] <= near_mm;
      const f64 f = base + (ring ? k_edge_amp * noise(world_x(i), world_z(i)) : 0.0);
      plan.thickness[i] = f > static_cast<f64>(k_min_depth) ? static_cast<f32>(f) : 0.0f;
      if (plan.thickness[i] <= 0.0f) plan.coarse[i] = 0.0f;
      if (f < 0.0) plan.sink[i] = static_cast<f32>(std::min(-f, 2.0));
    }
    // A bare rim on steep ground sinks by half the relief round it (k_deposit_version 2), from the
    // plan, so a sample on a patch's border sinks as its neighbour patch's does.
    for (u32 i = 0; i < n; ++i) {
      if (plan.thickness[i] > 0.0f) continue;
      bool by_bed = false;
      f64 relief = 0;
      for (u32 d = 0; d < 8; ++d) {
        const u32 j = neighbour(i, pw, pd, d);
        if (j == ~0u) continue;
        by_bed = by_bed || plan.thickness[j] > 0.0f;
        relief = std::max(relief, std::abs(plan.ground[j] - plan.ground[i]));
      }
      if (by_bed && relief > .1)
        plan.sink[i] = std::max(plan.sink[i], static_cast<f32>(std::min(.5 * relief, 2.0)));
    }
  }
  // The bed's top as a patch draws it, and its gradient by central differences over the plan
  // (one-sided at the region's edge): the normals of every patch of the region, from one field.
  {
    Vector<f64> surface(n);
    for (u32 i = 0; i < n; ++i)
      surface[i] = plan.ground[i] + wide(plan.thickness[i]) - static_cast<f64>(k_min_depth) -
                   wide(plan.sink[i]);
    plan.slope.assign(2 * static_cast<usize>(n), 0.0f);
    for (u32 i = 0; i < n; ++i) {
      const u32 x = i % pw, z = i / pw;
      const u32 x0 = x > 0 ? i - 1 : i, x1 = x + 1 < pw ? i + 1 : i;
      const u32 z0 = z > 0 ? i - pw : i, z1 = z + 1 < pd ? i + pw : i;
      const f64 run_x = sp * static_cast<f64>((x1 - x0)),
                run_z = sp * static_cast<f64>((z1 - z0) / pw);
      plan.slope[2 * i] = run_x > 0 ? static_cast<f32>((surface[x1] - surface[x0]) / run_x) : 0.0f;
      plan.slope[2 * i + 1] =
          run_z > 0 ? static_cast<f32>((surface[z1] - surface[z0]) / run_z) : 0.0f;
    }
  }
  // The bed the formation puts at a face sample, and the rock it sheds.
  gfx::FormationFrame frame;
  if (p.formation.has_value()) frame = gfx::formation_frame(formation);
  auto bed_at = [&](u32 face) {
    BedAt bed{p.patch.type, 0.0};
    if (!p.formation.has_value() || face == ~0u || formation.beds.count == 0) return bed;
    const gfx::FormationCoordinate at =
        gfx::formation_coordinate(frame, static_cast<f64>(world_x(face)) / 1000.0,
                                  plan.ground[face], static_cast<f64>(world_z(face)) / 1000.0);
    const gfx::FormationBedSample b = gfx::formation_bed(formation.beds, at.coordinate);
    bed.thickness_m = static_cast<f64>(formation.beds.beds[b.index].thickness_m);
    RockType type{};
    if (bed_rock(p, p.formation->beds[b.index].name, type)) bed.type = type;
    return bed;
  };
  if (p.formation.has_value()) {
    plan.rock.assign(n, p.patch.type);
    for (u32 i = 0; i < n; ++i) {
      if (plan.thickness[i] <= k_min_depth) continue;
      u32 face = from[i];
      // A sample the edge's noise moved inside takes the face of a neighbour that has one.
      for (u32 d = 0; d < 8 && face == ~0u; ++d) {
        const u32 j = neighbour(i, pw, pd, d);
        if (j != ~0u) face = from[j];
      }
      if (face != ~0u) plan.rock[i] = bed_at(face).type;
    }
  }
  if (p.blocks_per_100m2 > 0) {
    // The top of the talus: the first gentle sample below each face. A shed block runs from it
    // along the deposit's top, never uphill, inside the shadow line (Evans and Hungr 1993).
    Vector<f64> top(n), shade(n, -std::numeric_limits<f64>::infinity()), travelled(n, 0.0);
    Vector<u32> seed_of(n, ~0u), face_of(n, ~0u);
    for (u32 i = 0; i < n; ++i)
      top[i] = plan.ground[i] + wide(plan.thickness[i]);
    // A face is what stands steep above the deposits, not the ground they bury.
    Vector<u8> face_sample(n, 0);
    for (u32 i = 0; i < n; ++i)
      for (u32 d = 0; d < 8; ++d) {
        const u32 j = neighbour(i, pw, pd, d);
        if (j != ~0u && (top[i] - top[j]) / step(d, wide(p.spacing_m)) >= source)
          face_sample[i] = 1;
      }
    queue.clear();
    for (u32 i = 0; i < n; ++i) {
      // The top of a talus: a deposit's gentle sample under a face, with no drop below it (a
      // notch's floor at the brink of the face is the head of a gully, not a talus' top).
      if (face_sample[i] || plan.thickness[i] <= k_min_depth) continue;
      bool brink = false;
      for (u32 d = 0; d < 8; ++d) {
        const u32 j = neighbour(i, pw, pd, d);
        brink = brink || (j != ~0u && face_sample[j] && top[j] < top[i]);
      }
      if (brink) continue;
      u32 face = ~0u;
      for (u32 d = 0; d < 8; ++d) {
        const u32 j = neighbour(i, pw, pd, d);
        if (j != ~0u && face_sample[j] && top[j] > top[i] &&
            (face == ~0u || plan.ground[j] > plan.ground[face] ||
             (plan.ground[j] == plan.ground[face] && j < face)))
          face = j;
      }
      if (face == ~0u) continue;
      shade[i] = top[i];
      seed_of[i] = i;
      face_of[i] = face;
      queue.push_back({shade[i], 0.0, i});
    }
    const f64 shadow = tangent(p.shadow_deg);
    std::make_heap(queue.begin(), queue.end(), less_front);
    while (!queue.empty()) {
      std::pop_heap(queue.begin(), queue.end(), less_front);
      const Front f = queue.back();
      queue.pop_back();
      if (f.head != shade[f.cell] || f.distance != travelled[f.cell]) continue;
      for (u32 d = 0; d < 8; ++d) {
        const u32 j = neighbour(f.cell, pw, pd, d);
        if (j == ~0u || top[j] > top[f.cell]) continue;
        const f64 travel = f.distance + step(d, wide(p.spacing_m));
        const f64 head = f.head - shadow * step(d, wide(p.spacing_m));
        if (travel > 1000.0 || head < top[j] || head < shade[j] ||
            (head == shade[j] && travel >= travelled[j]))
          continue;
        shade[j] = head;
        travelled[j] = travel;
        seed_of[j] = seed_of[f.cell];
        queue.push_back({head, travel, j});
        std::push_heap(queue.begin(), queue.end(), less_front);
      }
    }
    // Candidates on the world's lattice near a metre, so a block is where it is whatever window
    // or tile asks; the count a candidate carries falls as exp(-d / decay) with its run-out.
    const i64 lattice = spacing * std::max<i64>(1, (1000 + spacing / 2) / spacing);
    const f64 lattice_m = static_cast<f64>(lattice) / 1000.0;
    const f64 per_candidate = wide(p.blocks_per_100m2) / 100.0 * lattice_m * lattice_m;
    const f64 decay = wide(p.block_decay_m);
    const i64 end_x = world_x(n - 1), end_z = world_z(n - 1);
    const i64 half_step = std::max<i64>(1, spacing / 2);
    const DepositWindow& from_corner = region != nullptr ? *region : over;
    auto top_at = [&](i64 x_mm, i64 z_mm) {
      return plan_sample(plan, from_corner, top, x_mm, z_mm);
    };
    for (u32 i = 0; i < n; ++i) {
      const i64 cx = world_x(i), cz = world_z(i);
      if (seed_of[i] == ~0u || floor_mod(cx, lattice) != 0 || floor_mod(cz, lattice) != 0) continue;
      Rng rng(mix64(p.seed ^ mix64(static_cast<u64>(cx) ^ mix64(static_cast<u64>(cz) + 143u))));
      const f64 expected = per_candidate * det::exp(-travelled[i] / decay);
      u32 count = static_cast<u32>(expected);
      if (rng.unit() < expected - static_cast<f64>(count)) ++count;
      count = std::min(count, 8u);
      for (u32 b = 0; b < count; ++b) {
        const i64 x = cx + static_cast<i64>(rng.unit() * static_cast<f64>(lattice)) - lattice / 2;
        const i64 z = cz + static_cast<i64>(rng.unit() * static_cast<f64>(lattice)) - lattice / 2;
        const f64 r0 = rng.unit(), r1 = rng.unit(), r2 = rng.unit(), r3 = rng.unit();
        const f64 yaw = rng.range(0, 2 * k_pi), age = rng.unit();
        const u64 block_seed = rng.next();
        if (x < plan.x_mm || z < plan.z_mm || x > end_x || z > end_z) continue;
        const f64 y = top_at(x, z);
        const f64 e = static_cast<f64>(half_step) / 1000.0;
        const f64 sx = (top_at(x + half_step, z) - top_at(x - half_step, z)) / (2.0 * e);
        const f64 sz = (top_at(x, z + half_step) - top_at(x, z - half_step)) / (2.0 * e);
        // A block that could not stop there is not there: no block on a top past the repose. A
        // talus at the repose angle holds blocks; the slack is the sampled facets'.
        if (sx * sx + sz * sz > k_rest_slack * repose * repose) continue;
        const u32 near_x = static_cast<u32>((x - plan.x_mm + spacing / 2) / spacing);
        const u32 near_z = static_cast<u32>((z - plan.z_mm + spacing / 2) / spacing);
        const u32 nearest = std::min(near_z, pd - 1) * pw + std::min(near_x, pw - 1);
        if (face_sample[nearest] ||
            (p.sediment_depth_m > 0 && plan.drainage_m2[nearest] >= wide(p.channel_area_m2)))
          continue;
        const u32 s = seed_of[i];
        const i64 tx = world_x(s) - x, tz = world_z(s) - z;
        const f64 reach = std::sqrt(static_cast<f64>(tx * tx + tz * tz)) / 1000.0;
        if (top[s] - y < shadow * reach) continue;
        const BedAt bed = bed_at(face_of[s]);
        // Fall sorting: the farther from the top of its talus, the larger.
        const f64 edge = wide(p.block_m) * (.5 + reach / (reach + decay)) * (.6 + .8 * r0);
        DepositPlanBlock blk;
        blk.x_mm = x;
        blk.z_mm = z;
        blk.y_m = y;
        blk.half[0] = std::clamp(.5 * edge * (.85 + .3 * r1), .02, 4.0);
        blk.half[2] = std::clamp(.5 * edge * (.6 + .35 * r2), .02, 4.0);
        // Broken along its bedding, a block is the type's plate of its width, and never thicker
        // than the bed it came from.
        f64 thick = std::max(blk.half[0], blk.half[2]) *
                    std::clamp(lithology(bed.type).plate, .15, 1.0) * (.6 + .3 * r3);
        if (bed.thickness_m > 0) thick = std::min(thick, .5 * bed.thickness_m);
        blk.half[1] = std::clamp(thick, .02, 4.0);
        blk.slope[0] = sx;
        blk.slope[1] = sz;
        blk.yaw = yaw;
        blk.buried = lerp(wide(p.buried_min), wide(p.buried_max), age);
        blk.distance_m = reach;
        blk.top_x_mm = world_x(s);
        blk.top_z_mm = world_z(s);
        blk.top_m = top[s];
        blk.seed = block_seed;
        blk.type = bed.type;
        plan.blocks.push_back(blk);
      }
    }
  }
  out = std::move(plan);
  return true;
}
// The region's samples, its ends as `check_layer` left them: whole spacings, max past min.
DepositWindow region_of(const DepositLayer& p) {
  return {scene_gen::nearest_mm(p.region_min[0]), scene_gen::nearest_mm(p.region_min[1]),
          scene_gen::nearest_mm(p.region_max[0]), scene_gen::nearest_mm(p.region_max[1])};
}
}  // namespace

bool plan_deposits(const DepositLayer& p, const scene_gen::Ground& ground, DepositPlan& out,
                   std::string& error, const scene_gen::Ground* uncut,
                   const scene_gen::Site* site) {
  out = {};
  if (!ground.present()) return fail(error, "ground (required)");
  gfx::FormationParams formation;
  if (!check_layer(p, formation, error)) return false;
  return plan_window(p, formation, ground, region_of(p), out, error, uncut, site, nullptr, nullptr);
}

// ---- G192: a layer that tiles itself (rocks.md, "A layer that tiles itself") ----
u32 DepositCells::column_of(i64 x_mm) const noexcept {
  return static_cast<u32>(
      std::clamp<i64>(floor_div_mm(x_mm, cell_mm) - cell_x0, 0, static_cast<i64>(columns) - 1));
}
u32 DepositCells::row_of(i64 z_mm) const noexcept {
  return static_cast<u32>(
      std::clamp<i64>(floor_div_mm(z_mm, cell_mm) - cell_z0, 0, static_cast<i64>(rows) - 1));
}
DepositWindow DepositCells::core(u32 column, u32 row) const noexcept {
  const i64 x = (cell_x0 + column) * cell_mm, z = (cell_z0 + row) * cell_mm;
  // A cell's last sample is a spacing short of the next cell's first; the last cell's is the
  // region's.
  return {std::max(region.x0, x), std::max(region.z0, z),
          column + 1 == columns ? region.x1 : x + cell_mm - spacing_mm,
          row + 1 == rows ? region.z1 : z + cell_mm - spacing_mm};
}
DepositWindow DepositCells::window(u32 column, u32 row) const noexcept {
  const DepositWindow c = core(column, row);
  return {std::max(region.x0, c.x0 - apron_mm), std::max(region.z0, c.z0 - apron_mm),
          std::min(region.x1, c.x1 + apron_mm), std::min(region.z1, c.z1 + apron_mm)};
}

bool deposit_cells(const DepositLayer& p, DepositCells& out, std::string& error) {
  out = {};
  gfx::FormationParams formation;
  if (!check_layer(p, formation, error)) return false;
  if (!(p.cell_m > 0.0f && p.cell_m <= 4096.0f)) return fail(error, "cell_m (0..4096)");
  if (!in(wide(p.apron_m), 1, 1024)) return fail(error, "apron_m (1..1024)");
  DepositCells cells;
  cells.region = region_of(p);
  cells.spacing_mm = scene_gen::nearest_mm(wide(p.spacing_m));
  cells.cell_mm = scene_gen::nearest_mm(wide(p.cell_m));
  cells.apron_mm = scene_gen::nearest_mm(wide(p.apron_m));
  if (cells.cell_mm < 2 * cells.spacing_mm || cells.cell_mm % cells.spacing_mm != 0 ||
      cells.apron_mm % cells.spacing_mm != 0)
    return fail(error, "cell_m/apron_m (whole spacings, a cell at least two)");
  // A pile reaches `runout_m` either side of its apex, so one that reaches the cell covers ground
  // up to twice that from it, and is judged (its cut, its drape) on the bare samples a spacing
  // past. With less, its far side is outside the window and its sorting and its place may differ.
  if (cells.apron_mm < 2 * scene_gen::nearest_mm(wide(p.runout_m)) + cells.spacing_mm)
    return fail(error, "apron_m (at least twice runout_m, and a spacing_m)");
  // A flow that comes in over the window's edge crosses an apron of samples before the cell, each
  // of them adding its own area, so with this the channel test answers as the whole region's does.
  if (wide(p.channel_area_m2) > wide(p.apron_m) * wide(p.spacing_m))
    return fail(error, "apron_m (at least channel_area_m2 / spacing_m)");
  cells.cell_x0 = floor_div_mm(cells.region.x0, cells.cell_mm);
  cells.cell_z0 = floor_div_mm(cells.region.z0, cells.cell_mm);
  const i64 columns = floor_div_mm(cells.region.x1 - 1, cells.cell_mm) - cells.cell_x0 + 1;
  const i64 rows = floor_div_mm(cells.region.z1 - 1, cells.cell_mm) - cells.cell_z0 + 1;
  constexpr i64 k_cells_max = 65536;
  if (columns > k_cells_max || rows > k_cells_max || columns * rows > k_cells_max)
    return fail(error, "cell_m (at most 65,536 cells over the region)");
  cells.columns = static_cast<u32>(columns);
  cells.rows = static_cast<u32>(rows);
  // The most samples a window is across, so a layer whose cells cannot be planned is refused at its
  // open: a cell's own and two aprons', or the region's. (The region's last row and column make
  // the last cell one wider, and that cell has no apron there.)
  auto side = [&](i64 extent) {
    return static_cast<u64>(
        std::min(extent / cells.spacing_mm + 1,
                 (cells.cell_mm + 2 * cells.apron_mm) / cells.spacing_mm));
  };
  if (side(cells.region.x1 - cells.region.x0) * side(cells.region.z1 - cells.region.z0) >
      p.max_samples)
    return fail(error, "max_samples (a cell and its aprons exceed the grid budget)");
  out = cells;
  return true;
}

bool plan_deposits_cell(const DepositLayer& p, const scene_gen::Ground& ground,
                        const DepositCells& cells, u32 column, u32 row, DepositPlan& out,
                        DepositCellReport& report, std::string& error,
                        const scene_gen::Ground* uncut, const scene_gen::Site* site) {
  out = {};
  report = {};
  if (!ground.present()) return fail(error, "ground (required)");
  if (column >= cells.columns || row >= cells.rows) return fail(error, "cell");
  gfx::FormationParams formation;
  if (!check_layer(p, formation, error)) return false;
  const DepositWindow at = cells.window(column, row), core = cells.core(column, row);
  DepositPlan whole;
  Vector<u8> open;
  if (!plan_window(p, formation, ground, at, whole, error, uncut, site, &cells.region, &open))
    return false;
  report.window_samples = whole.ground.size();
  // The window's plan cut to the cell: a rectangle of its samples, row by row.
  const i64 spacing = whole.spacing_mm;
  const u32 ix = static_cast<u32>((core.x0 - at.x0) / spacing);
  const u32 iz = static_cast<u32>((core.z0 - at.z0) / spacing);
  DepositPlan plan;
  plan.x_mm = core.x0;
  plan.z_mm = core.z0;
  plan.spacing_mm = spacing;
  plan.width = static_cast<u32>((core.x1 - core.x0) / spacing) + 1;
  plan.depth = static_cast<u32>((core.z1 - core.z0) / spacing) + 1;
  plan.moved = whole.moved;
  plan.rounds = whole.rounds;
  plan.worst_cut_m = whole.worst_cut_m;
  auto cut = [&](const auto& from, auto& to, u32 each) {
    if (from.empty()) return;
    to.reserve(static_cast<usize>(plan.width) * plan.depth * each);
    for (u32 z = 0; z < plan.depth; ++z) {
      const u32 first = ((iz + z) * whole.width + ix) * each;
      for (u32 k = 0; k < plan.width * each; ++k)
        to.push_back(from[first + k]);
    }
  };
  cut(whole.ground, plan.ground, 1);
  cut(whole.thickness, plan.thickness, 1);
  cut(whole.coarse, plan.coarse, 1);
  cut(whole.drainage_m2, plan.drainage_m2, 1);
  cut(whole.sink, plan.sink, 1);
  cut(whole.slope, plan.slope, 2);
  cut(whole.rock, plan.rock, 1);
  auto owns = [&](i64 x_mm, i64 z_mm) {
    return cells.column_of(x_mm) == column && cells.row_of(z_mm) == row;
  };
  // A sample of the window as the cell counts it, ~0u when another cell owns it.
  auto own_index = [&](u32 i) {
    const u32 x = i % whole.width, z = i / whole.width;
    if (x < ix || z < iz || x - ix >= plan.width || z - iz >= plan.depth) return ~0u;
    return (z - iz) * plan.width + (x - ix);
  };
  const f64 reach_mm = wide(p.runout_m) * 1000.0;
  for (u32 k = 0; k < whole.piles.size(); ++k) {
    DepositPile pile = whole.piles[k];
    const i64 x = at.x0 + static_cast<i64>(pile.foot % whole.width) * spacing;
    const i64 z = at.z0 + static_cast<i64>(pile.foot / whole.width) * spacing;
    if (open[k] != 0) {
      const f64 dx = static_cast<f64>(x - std::clamp(x, core.x0, core.x1));
      const f64 dz = static_cast<f64>(z - std::clamp(z, core.z0, core.z1));
      if (dx * dx + dz * dz < reach_mm * reach_mm) ++report.open_feet;
    }
    if (!owns(x, z)) continue;
    pile.foot = own_index(pile.foot);
    pile.source = own_index(pile.source);
    plan.piles.push_back(pile);
  }
  for (const DepositPlanBlock& block : whole.blocks)
    if (owns(block.x_mm, block.z_mm)) plan.blocks.push_back(block);
  for (const DepositRefusal& refusal : whole.refused)
    if (owns(refusal.x_mm, refusal.z_mm)) plan.refused.push_back(refusal);
  out = std::move(plan);
  return true;
}

bool deposit_patch_in_range(const DepositPatch& p, std::string& error) {
  if (p.width < 2 || p.width > 65 || p.depth < 2 || p.depth > 65)
    return fail(error, "patch dimensions");
  if (!in(wide(p.spacing_m), .25, 8) || wide(p.spacing_m) * (p.width - 1) > 32 ||
      wide(p.spacing_m) * (p.depth - 1) > 32)
    return fail(error, "patch spacing/span");
  const u32 n = p.width * p.depth;
  if (p.ground.size() != n || p.thickness.size() != n || p.coarse.size() != n ||
      (!p.sink.empty() && p.sink.size() != n) || (!p.slope.empty() && p.slope.size() != 2 * n))
    return fail(error, "patch array sizes");
  for (f32 v : p.sink)
    if (!in(wide(v), 0, 2)) return fail(error, "patch sink (0..2 m)");
  for (f32 v : p.slope)
    if (!in(wide(v), -100, 100)) return fail(error, "patch slope (-100..100)");
  for (u32 i = 0; i < n; ++i)
    if (!in(wide(p.ground[i]), -10000, 10000) || !in(wide(p.thickness[i]), 0, 20) ||
        !in(wide(p.coarse[i]), 0, 1))
      return fail(error, "patch samples");
  if (p.fragments > 4096 || p.triangle_budget < 500 || p.triangle_budget > 1000000 ||
      !in(wide(p.fragment_m), .02, std::min(2.0, wide(p.spacing_m) * .5)))
    return fail(error, "patch fragment/budget");
  // G143's blocks: a centre inside the patch's span, a block's own size, burial and support.
  if (p.blocks.size() > 1024 || p.block_triangles < 192 || p.block_triangles > 12288)
    return fail(error, "patch blocks (at most 1024) / block_triangles (192..12288)");
  const f64 span_x = wide(p.spacing_m) * (p.width - 1), span_z = wide(p.spacing_m) * (p.depth - 1);
  for (const DepositBlock& b : p.blocks)
    if (!in(wide(b.x_m), 0, span_x) || !in(wide(b.z_m), 0, span_z) ||
        !in(wide(b.y_m), -10000, 10000) || !in(wide(b.half[0]), .02, 4) ||
        !in(wide(b.half[1]), .02, 4) || !in(wide(b.half[2]), .02, 4) ||
        !in(wide(b.yaw), -100, 100) || !in(wide(b.buried), 0, .9) ||
        !in(wide(b.slope[0]), -10, 10) || !in(wide(b.slope[1]), -10, 10))
      return fail(error, "patch block");
  // Reuse the existing rock/material validator, but this patch has repeated UVs, not a baked atlas.
  RockFile rock;
  rock.boulder = Boulder{};
  rock.boulder->type = p.type;
  rock.boulder->material = p.material;
  if (!rock_file_in_range(rock, error)) return false;
  if (p.material.surface_maps) return fail(error, "patch material.surface_maps (unsupported)");
  return true;
}

namespace {
// The bed's cells (with the bridges at diagonal-only contacts) and its surface triangles, and the
// refusals that need no mesh: what `open` checks for every patch and `solve_deposit` builds from.
bool bed_cells(const DepositPatch& p, Vector<u8>& active, Vector<u32>& cells,
               u32& surface_triangles, std::string& error) {
  if (!deposit_patch_in_range(p, error)) return false;
  const u32 w = p.width, h = p.depth;
  active.assign((w - 1) * (h - 1), 0);
  cells.clear();
  for (u32 z = 0; z + 1 < h; ++z)
    for (u32 x = 0; x + 1 < w; ++x) {
      const u32 a = z * w + x;
      if (std::max({p.thickness[a], p.thickness[a + 1], p.thickness[a + w],
                    p.thickness[a + w + 1]}) > k_min_depth) {
        active[z * (w - 1) + x] = 1;
      }
    }
  // A pair of cells meeting only at a corner would share a vertical boundary edge four ways.
  // Bridge that ambiguous corner with a zero-depth substrate cell. Its top stays buried, but
  // the closed bed remains two-manifold for simplification and collision. Each cell is added
  // at most once; only its four corners need another look.
  Vector<u32> corners;
  for (u32 z = 1; z + 1 < h; ++z)
    for (u32 x = 1; x + 1 < w; ++x)
      corners.push_back(z * w + x);
  while (!corners.empty()) {
    const u32 vertex = corners.back();
    corners.pop_back();
    const u32 x = vertex % w, z = vertex / w;
    const u32 nw = (z - 1) * (w - 1) + x - 1, ne = nw + 1, sw = nw + w - 1, se = sw + 1;
    u32 fill = ~0u;
    if (active[nw] && active[se] && !active[ne] && !active[sw]) fill = ne;
    if (active[ne] && active[sw] && !active[nw] && !active[se]) fill = nw;
    if (fill == ~0u) continue;
    active[fill] = 1;
    const u32 cx = fill % (w - 1), cz = fill / (w - 1);
    for (u32 dz = 0; dz < 2; ++dz)
      for (u32 dx = 0; dx < 2; ++dx)
        if (cx + dx > 0 && cx + dx + 1 < w && cz + dz > 0 && cz + dz + 1 < h)
          corners.push_back((cz + dz) * w + cx + dx);
  }
  for (u32 z = 0; z + 1 < h; ++z)
    for (u32 x = 0; x + 1 < w; ++x)
      if (active[z * (w - 1) + x]) cells.push_back(z * w + x);
  // A patch of the meadow may carry shed blocks and no bed (G143).
  if (cells.empty() && p.blocks.empty()) return fail(error, "patch (no deposit)");
  auto present = [&](i32 x, i32 z) {
    return x >= 0 && z >= 0 && x < static_cast<i32>(w - 1) && z < static_cast<i32>(h - 1) &&
           active[static_cast<u32>(z) * (w - 1) + static_cast<u32>(x)] != 0;
  };
  surface_triangles = 4 * cells.size();
  for (u32 a : cells) {
    const i32 x = static_cast<i32>(a % w), z = static_cast<i32>(a / w);
    surface_triangles += 2u * static_cast<u32>(!present(x - 1, z) + !present(x + 1, z) +
                                               !present(x, z - 1) + !present(x, z + 1));
  }
  if (static_cast<u64>(surface_triangles) + 192ull * p.fragments > p.triangle_budget)
    return fail(error, "patch triangle_budget (surface plus every fragment at minimum rung)");
  return true;
}
// The bed's triangles at `s` steps a spacing (its fine top, its underside and its walls), over the
// cells `bed_cells` found.
u64 bed_surface(const DepositPatch& p, const Vector<u8>& active, const Vector<u32>& cells, u64 s) {
  const u32 w = p.width, h = p.depth;
  auto present = [&](i32 x, i32 z) {
    return x >= 0 && z >= 0 && x < static_cast<i32>(w - 1) && z < static_cast<i32>(h - 1) &&
           active[static_cast<u32>(z) * (w - 1) + static_cast<u32>(x)] != 0;
  };
  u64 wall_edges = 0;
  for (u32 a : cells) {
    const i32 x = static_cast<i32>(a % w), z = static_cast<i32>(a / w);
    wall_edges += static_cast<u64>(!present(x - 1, z) + !present(x + 1, z) + !present(x, z - 1) +
                                   !present(x, z + 1));
  }
  return static_cast<u64>(cells.size()) * (2 * s * s + 2) + wall_edges * (s + 1);
}
// The finest form `solve_deposit` draws a patch at (rocks.md, "Where the triangles go"): the top's
// steps a spacing, the loose fragments' finest rung, the blocks' rung, and the bed's triangles. One
// function, so a piece's estimate (G191, `deposit_patch_triangles`) is the solve's own choice.
struct DepositForm {
  u32 sub = 1;
  u32 rung = 4;
  u32 block_rung = 4;
  u32 each = 0;  // a loose fragment's share of what the bed leaves of the budget
  u64 surface = 0;
};
DepositForm deposit_form(const DepositPatch& p, const Vector<u8>& active,
                         const Vector<u32>& cells) {
  // G143's third pass (rocks.md, "The bed is rubble"): the top is drawn `sub` steps a spacing, at
  // k_clast_step_mm, raised by the clasts, as fine as the budget holds with every fragment at its
  // block's rung beside it; the underside and the walls' feet stay on the samples.
  DepositForm f;
  const i64 spacing_mm = std::llround(wide(p.spacing_m) * 1000.0);
  for (u32 s = static_cast<u32>(
           std::clamp<i64>((spacing_mm + k_clast_step_mm / 2) / k_clast_step_mm, 1, 16));
       s > 1; --s)
    if (spacing_mm % s == 0 &&
        bed_surface(p, active, cells, s) + 432ull * p.fragments <= p.triangle_budget) {
      f.sub = s;
      break;
    }
  f.surface = bed_surface(p, active, cells, f.sub);
  f.each = p.fragments > 0 ? (p.triangle_budget - static_cast<u32>(f.surface)) / p.fragments : 0;
  for (u32 r : k_grid_rungs)
    if (r <= 20 && triangles_of_grid(r) <= f.each) f.rung = r;
  for (u32 r : k_grid_rungs)
    if (triangles_of_grid(r) <= p.block_triangles) f.block_rung = r;
  return f;
}
// At most what the finest form draws: the bed, every loose fragment at its rung and no finer than
// the blocks' (`solve_deposit` builds a small one coarser), every block at the blocks' rung.
u64 form_triangles(const DepositPatch& p, const DepositForm& f) {
  return f.surface +
         static_cast<u64>(p.fragments) * triangles_of_grid(std::min(f.rung, f.block_rung)) +
         static_cast<u64>(p.blocks.size()) * triangles_of_grid(f.block_rung);
}

// ---- G191: a patch handed as pieces (rocks.md, "A patch under the cluster limit") ----
constexpr u32 k_pieces_max = 16;
// The deposit's cells of the whole's cells [x0, x1) x [z0, z1): any corner thicker than
// k_min_depth, as `bed_cells` counts them before its bridges.
u64 deposit_cells(const DepositPatch& p, u32 x0, u32 x1, u32 z0, u32 z1) {
  const u32 w = p.width;
  u64 n = 0;
  for (u32 z = z0; z < z1; ++z)
    for (u32 x = x0; x < x1; ++x) {
      const u32 a = z * w + x;
      if (std::max({p.thickness[a], p.thickness[a + 1], p.thickness[a + w],
                    p.thickness[a + w + 1]}) > k_min_depth)
        ++n;
    }
  return n;
}
// A piece being cut: the whole's cells [x0, x1) x [z0, z1), its share of the fragments and of the
// budget, its patch and what its finest form holds at most.
struct Cut {
  u32 x0 = 0, x1 = 0, z0 = 0, z1 = 0;
  DepositPatch patch;
  u64 triangles = 0;
  bool done = false;  // no cut leaves both sides a deposit that fits
};
// Whether a block's centre stands in the cut: a centre on a cut line belongs to the piece after it,
// one on the whole's far edge to the last.
bool block_in(const DepositPatch& p, const DepositBlock& b, u32 x0, u32 x1, u32 z0, u32 z1) {
  const f64 s = wide(p.spacing_m), x = wide(b.x_m), z = wide(b.z_m);
  return (x0 == 0 || x >= s * x0) && (x1 + 1 == p.width || x < s * x1) &&
         (z0 == 0 || z >= s * z0) && (z1 + 1 == p.depth || z < s * z1);
}
// The piece of `p` over its cells [x0, x1) x [z0, z1) holding `fragments`. Its budget is its own
// bed at the whole's steps and each fragment the whole's share (`DepositForm::each`), so
// `deposit_form` chooses the whole's steps and the whole's rungs for it (finer steps only where
// its bed has fewer walls a cell than the whole's and the whole's budget stopped short of them).
// False when it holds no deposit or does not fit.
bool make_cut(const DepositPatch& p, const DepositForm& form, u32 x0, u32 x1, u32 z0, u32 z1,
              u32 fragments, Cut& out) {
  out = {};
  out.x0 = x0;
  out.x1 = x1;
  out.z0 = z0;
  out.z1 = z1;
  DepositPatch& q = out.patch;
  q = p;
  q.width = x1 - x0 + 1;
  q.depth = z1 - z0 + 1;
  q.ground.clear();
  q.thickness.clear();
  q.coarse.clear();
  q.sink.clear();
  q.slope.clear();
  q.blocks.clear();
  for (u32 z = z0; z <= z1; ++z)
    for (u32 x = x0; x <= x1; ++x) {
      const u32 i = z * p.width + x;
      q.ground.push_back(p.ground[i]);
      q.thickness.push_back(p.thickness[i]);
      q.coarse.push_back(p.coarse[i]);
      if (!p.sink.empty()) q.sink.push_back(p.sink[i]);
      if (!p.slope.empty()) {
        q.slope.push_back(p.slope[2 * i]);
        q.slope.push_back(p.slope[2 * i + 1]);
      }
    }
  const i64 spacing_mm = std::llround(wide(p.spacing_m) * 1000.0);
  q.origin_mm = {p.origin_mm[0] + static_cast<i64>(x0) * spacing_mm,
                 p.origin_mm[1] + static_cast<i64>(z0) * spacing_mm};
  const f64 s = wide(p.spacing_m);
  for (const DepositBlock& b : p.blocks) {
    if (!block_in(p, b, x0, x1, z0, z1)) continue;
    DepositBlock local = b;
    local.x_m = static_cast<f32>(std::clamp(wide(b.x_m) - s * x0, 0.0, s * (x1 - x0)));
    local.z_m = static_cast<f32>(std::clamp(wide(b.z_m) - s * z0, 0.0, s * (z1 - z0)));
    q.blocks.push_back(local);
  }
  q.fragments = fragments;
  q.triangle_budget = 1000000;  // for its cells; set below
  Vector<u8> active;
  Vector<u32> cells;
  u32 surface = 0;
  std::string why;
  if (!bed_cells(q, active, cells, surface, why)) return false;
  const u64 own = std::max<u64>(
      500, bed_surface(q, active, cells, form.sub) + static_cast<u64>(fragments) * form.each);
  if (own > 1000000) return false;
  q.triangle_budget = static_cast<u32>(own);
  if (!bed_cells(q, active, cells, surface, why)) return false;
  out.triangles = form_triangles(q, deposit_form(q, active, cells));
  return true;
}
// Cut `c` in two along a line of samples where the deposit's triangles balance, its longer side
// first; false when neither side leaves both pieces a deposit that fits.
bool split_cut(const DepositPatch& p, const DepositForm& form, const Cut& c, Cut& a, Cut& b) {
  const u32 cells_x = c.x1 - c.x0, cells_z = c.z1 - c.z0;
  const u64 deposit = deposit_cells(p, c.x0, c.x1, c.z0, c.z1);
  const u64 n_cells = std::max<u64>(1, deposit);
  // A cell's triangles, in units of 1/n_cells: its bed at the whole's steps and its share of the
  // fragments; a block's, the blocks' rung's. Integers, so the cut is the same on every toolchain.
  const u64 cell_weight =
      (2ull * form.sub * form.sub + 2) * n_cells +
      static_cast<u64>(c.patch.fragments) * triangles_of_grid(std::min(form.rung, form.block_rung));
  const u64 block_weight = static_cast<u64>(triangles_of_grid(form.block_rung)) * n_cells;
  for (u32 pass = 0; pass < 2; ++pass) {
    const bool along_x = (cells_x >= cells_z) == (pass == 0);
    const u32 n = along_x ? cells_x : cells_z;
    if (n < 2) continue;
    Vector<u64> weight(n, 0);
    for (u32 k = 0; k < n; ++k) {
      const u64 cells = along_x ? deposit_cells(p, c.x0 + k, c.x0 + k + 1, c.z0, c.z1)
                                : deposit_cells(p, c.x0, c.x1, c.z0 + k, c.z0 + k + 1);
      weight[k] = cells * cell_weight;
    }
    const f64 s = wide(p.spacing_m);
    for (const DepositBlock& block : p.blocks) {
      if (!block_in(p, block, c.x0, c.x1, c.z0, c.z1)) continue;
      const f64 at = along_x ? wide(block.x_m) / s : wide(block.z_m) / s;
      const i64 column = static_cast<i64>(std::floor(at)) - (along_x ? c.x0 : c.z0);
      weight[static_cast<u32>(std::clamp<i64>(column, 0, static_cast<i64>(n) - 1))] += block_weight;
    }
    u64 total = 0;
    for (u64 v : weight)
      total += v;
    u64 before = 0, best_gap = ~0ull;
    u32 best = 0;
    for (u32 k = 1; k < n; ++k) {
      before += weight[k - 1];
      if (before == 0 || before == total) continue;
      const u64 gap = 2 * before > total ? 2 * before - total : total - 2 * before;
      if (gap < best_gap) {
        best_gap = gap;
        best = k;
      }
    }
    if (best == 0) continue;
    const u32 ax1 = along_x ? c.x0 + best : c.x1, az1 = along_x ? c.z1 : c.z0 + best;
    const u32 bx0 = along_x ? c.x0 + best : c.x0, bz0 = along_x ? c.z0 : c.z0 + best;
    // The fragments shared by the deposit's cells (by area where it has none).
    u64 share_a = deposit_cells(p, c.x0, ax1, c.z0, az1), share = deposit;
    if (deposit == 0) {
      share_a = static_cast<u64>(ax1 - c.x0) * (az1 - c.z0);
      share = static_cast<u64>(cells_x) * cells_z;
    }
    const u32 fragments_a =
        static_cast<u32>((static_cast<u64>(c.patch.fragments) * share_a + share / 2) / share);
    if (!make_cut(p, form, c.x0, ax1, c.z0, az1, fragments_a, a)) continue;
    if (!make_cut(p, form, bx0, c.x1, bz0, c.z1, c.patch.fragments - fragments_a, b)) continue;
    return true;
  }
  return false;
}
std::atomic<u64> g_solves{0};
std::atomic<u64> g_reduced{0};
}  // namespace

bool deposit_patch_triangles(const DepositPatch& p, u64& out, std::string& error) {
  out = 0;
  Vector<u8> active;
  Vector<u32> cells;
  u32 surface = 0;
  if (!bed_cells(p, active, cells, surface, error)) return false;
  out = form_triangles(p, deposit_form(p, active, cells));
  return true;
}

void deposit_patch_pieces(const DepositPatch& whole, Vector<DepositPiece>& out, u64 triangles_max) {
  out.clear();
  Vector<u8> active;
  Vector<u32> cells;
  u32 surface = 0;
  std::string why;
  DepositForm form;
  Vector<Cut> cuts;
  if (bed_cells(whole, active, cells, surface, why)) {
    form = deposit_form(whole, active, cells);
    Cut first;
    first.x1 = whole.width - 1;
    first.z1 = whole.depth - 1;
    first.patch = whole;
    first.triangles = form_triangles(whole, form);
    cuts.push_back(std::move(first));
  }
  // The piece holding the most over the limit is cut next (the first of a tie), so the pieces are
  // a function of the patch, never of an order of work.
  while (cuts.size() < k_pieces_max) {
    u32 next = ~0u;
    for (u32 k = 0; k < cuts.size(); ++k)
      if (!cuts[k].done && cuts[k].triangles > triangles_max &&
          (next == ~0u || cuts[k].triangles > cuts[next].triangles))
        next = k;
    if (next == ~0u) break;
    Cut a, b;
    if (!split_cut(whole, form, cuts[next], a, b)) {
      cuts[next].done = true;
      continue;
    }
    cuts[next] = std::move(a);
    cuts.insert(next + 1, std::move(b));
  }
  if (cuts.size() <= 1) {
    DepositPiece one;
    one.patch = whole;
    out.push_back(std::move(one));
    return;
  }
  for (Cut& c : cuts) {
    DepositPiece piece;
    piece.patch = std::move(c.patch);
    // Each piece its own draw of loose stones, named by its corner in the whole (the bed's clasts
    // are anchored to the world, so they are the whole's).
    piece.patch.seed =
        hash_combine(whole.seed, (static_cast<u64>(c.x0) << 32) | static_cast<u64>(c.z0));
    piece.sample_x = c.x0;
    piece.sample_z = c.z0;
    out.push_back(std::move(piece));
  }
}

u64 deposit_builds_reduced() { return g_reduced.load(std::memory_order_relaxed); }

bool deposit_patch_fits(const DepositPatch& p, std::string& error) {
  Vector<u8> active;
  Vector<u32> cells;
  u32 surface_triangles = 0;
  return bed_cells(p, active, cells, surface_triangles, error);
}

u64 deposit_solve_count() { return g_solves.load(std::memory_order_relaxed); }

bool solve_deposit(const DepositPatch& p, assets::MeshData& out, std::string& error,
                   f64 stone_tile_m) {
  out = {};
  // T108 (rocks.md, "A stone wears its rock"): a loose stone is charted at its own set's repeat.
  const f64 stone_tile = stone_tile_m > 0 ? stone_tile_m : wide(p.material.tile_m);
  Vector<u8> active;
  Vector<u32> cells;
  u32 surface_triangles = 0;
  if (!bed_cells(p, active, cells, surface_triangles, error)) return false;
  g_solves.fetch_add(1, std::memory_order_relaxed);
  const u32 w = p.width, h = p.depth, n = w * h;
  auto present = [&](i32 x, i32 z) {
    return x >= 0 && z >= 0 && x < static_cast<i32>(w - 1) && z < static_cast<i32>(h - 1) &&
           active[static_cast<u32>(z) * (w - 1) + static_cast<u32>(x)] != 0;
  };
  // The top's steps a spacing and the stones' rungs (`deposit_form`, rocks.md, "The bed is
  // rubble" and "Where the triangles go").
  const i64 spacing_mm = std::llround(wide(p.spacing_m) * 1000.0);
  const DepositForm form = deposit_form(p, active, cells);
  const u32 sub = form.sub, rung = form.rung;
  assets::MeshData mesh;
  assets::Material mat = rock_material(p.type);
  material_factors(p.material, mat.base_color, mat.roughness);
  mesh.materials.push_back(mat);
  Vector<f32> surface(n), sink(n, 0.0f), grad_x(n), grad_z(n);
  for (u32 i = 0; i < n; ++i) {
    // G143: a bare sample's top stands `sink` below the ground (the plan's signed edge field, and
    // a bare rim on steep ground), so the bed meets the ground between the samples.
    if (!p.sink.empty() && p.thickness[i] <= k_min_depth) sink[i] = p.sink[i];
    surface[i] = p.ground[i] + p.thickness[i] - k_min_depth - sink[i];
  }
  // G143: the top's gradient, the plan's when the patch carries it, so two patches' normals at
  // their shared border are the same (rocks.md, "The edge and the seams"); else central differences
  // over its own samples, one-sided at its edge.
  for (u32 i = 0; i < n; ++i) {
    if (!p.slope.empty()) {
      grad_x[i] = p.slope[2 * i];
      grad_z[i] = p.slope[2 * i + 1];
      continue;
    }
    const u32 x = i % w, z = i / w;
    const u32 x0 = x > 0 ? i - 1 : i, x1 = x + 1 < w ? i + 1 : i;
    const u32 z0 = z > 0 ? i - w : i, z1 = z + 1 < h ? i + w : i;
    grad_x[i] = static_cast<f32>((wide(surface[x1]) - wide(surface[x0])) /
                                 (wide(p.spacing_m) * static_cast<f64>(x1 - x0)));
    grad_z[i] = static_cast<f32>((wide(surface[z1]) - wide(surface[z0])) /
                                 (wide(p.spacing_m) * static_cast<f64>((z1 - z0) / w)));
  }
  const i64 step_mm = spacing_mm / sub;
  const u32 fw = (w - 1) * sub + 1, fh = (h - 1) * sub + 1, nf = fw * fh;
  auto at = [&](u32 f) {
    return static_cast<f32>(static_cast<f64>(static_cast<i64>(f) * step_mm) / 1000.0);
  };
  const f64 toe_size = 2.0 * wide(p.fragment_m), log_sorting = det::log(k_clast_sorting);
  // The fine top's vertices of the active cells, then the samples' underside.
  Vector<u8> needed(nf, 0);
  for (u32 a : cells) {
    const u32 cx = a % w, cz = a / w;
    for (u32 j = 0; j <= sub; ++j)
      for (u32 i = 0; i <= sub; ++i)
        needed[(cz * sub + j) * fw + cx * sub + i] = 1;
  }
  for (u32 f = 0; f < nf; ++f) {
    const u32 fx = f % fw, fz = f / fw;
    const f32 x = at(fx), z = at(fz);
    f64 y = 0, gx = 0, gz = 0;
    if (needed[f]) {
      const f64 lx = wide(x), lz = wide(z);
      y = sample(p, surface, lx, lz);
      gx = sample(p, grad_x, lx, lz);
      gz = sample(p, grad_z, lx, lz);
      const f64 fade = std::clamp(sample(p, p.thickness, lx, lz) / k_clast_fade_m, 0.0, 1.0);
      if (fade > 0) {
        // Fall sorting, logarithmic (Francou 1988): the clasts a tenth of the toe's at the apex.
        const f64 size = toe_size * det::exp((sample(p, p.coarse, lx, lz) - 1.0) * log_sorting);
        const i64 wx = p.origin_mm[0] + static_cast<i64>(fx) * step_mm;
        const i64 wz = p.origin_mm[1] + static_cast<i64>(fz) * step_mm;
        y += fade * clast_height(wx, wz, size);
        const f64 run = 2.0 * static_cast<f64>(k_clast_slope_mm) / 1000.0;
        gx += fade *
              (clast_height(wx + k_clast_slope_mm, wz, size) -
               clast_height(wx - k_clast_slope_mm, wz, size)) /
              run;
        gz += fade *
              (clast_height(wx, wz + k_clast_slope_mm, size) -
               clast_height(wx, wz - k_clast_slope_mm, size)) /
              run;
      }
    }
    mesh.positions.push_back({x, static_cast<f32>(y), z});
    const D3 nn = normalized({-gx, 1.0, -gz});
    mesh.normals.push_back(
        {static_cast<f32>(nn.x), static_cast<f32>(nn.y), static_cast<f32>(nn.z)});
    mesh.uvs.push_back({x / p.material.tile_m, z / p.material.tile_m});
  }
  for (u32 i = 0; i < n; ++i) {
    const f32 x = at((i % w) * sub), z = at((i / w) * sub);
    mesh.positions.push_back({x, p.ground[i] - .05f - sink[i], z});
    mesh.normals.push_back({0, -1, 0});
    mesh.uvs.push_back({x / p.material.tile_m, z / p.material.tile_m});
  }
  auto fine = [&](u32 fx, u32 fz) { return fz * fw + fx; };
  auto tri = [&](u32 a, u32 b, u32 c) {
    mesh.indices.push_back(a);
    mesh.indices.push_back(b);
    mesh.indices.push_back(c);
  };
  // A wall from sample a to sample b: the top's chain along the edge over the two samples' feet,
  // fanned from a's foot. Each triangle has its own corners and its own face's normal, so a wall
  // never bends the bed's shading, and a fan triangle the clasts on a patch's border fold (the
  // wall there is inside the bed, back to back with its neighbour's) is still wound as it faces.
  auto edge = [&](u32 a, u32 b) {
    const i64 ax = a % w, az = a / w, bx = b % w, bz = b / w;
    const i64 dx = (bx > ax) - (bx < ax), dz = (bz > az) - (bz < az);
    auto top = [&](u32 k) {
      return fine(static_cast<u32>(ax * sub + static_cast<i64>(k) * dx),
                  static_cast<u32>(az * sub + static_cast<i64>(k) * dz));
    };
    auto face = [&](u32 i0, u32 i1, u32 i2) {
      const Vec3 p0 = mesh.positions[i0], p1 = mesh.positions[i1], p2 = mesh.positions[i2];
      const Vec3 c = cross(p1 - p0, p2 - p0);
      const Vec3 normal = length(c) > 0 ? normalize(c) : Vec3{0, 1, 0};
      const u32 first = mesh.positions.size();
      for (u32 v : {i0, i1, i2}) {
        const Vec3 position = mesh.positions[v];
        const Vec2 uv = mesh.uvs[v];
        mesh.positions.push_back(position);
        mesh.uvs.push_back(uv);
        mesh.normals.push_back(normal);
      }
      tri(first, first + 1, first + 2);
    };
    for (u32 k = 0; k < sub; ++k)
      face(nf + a, top(k), top(k + 1));
    face(nf + a, top(sub), nf + b);
  };
  for (u32 a : cells) {
    const u32 cx = a % w, cz = a / w;
    for (u32 j = 0; j < sub; ++j)
      for (u32 i = 0; i < sub; ++i) {
        const u32 ta = fine(cx * sub + i, cz * sub + j), tb = ta + 1, tc = ta + fw, td = tc + 1;
        tri(ta, tc, tb);
        tri(tb, tc, td);
      }
    const u32 b = a + 1, c = a + w, d = c + 1;
    tri(nf + a, nf + b, nf + c);
    tri(nf + b, nf + d, nf + c);
    const i32 x = static_cast<i32>(cx), z = static_cast<i32>(cz);
    if (!present(x, z - 1)) edge(a, b);
    if (!present(x + 1, z)) edge(b, d);
    if (!present(x, z + 1)) edge(d, c);
    if (!present(x - 1, z)) edge(c, a);
  }
  // T108: everything after the bed is a loose stone, its own primitive and material.
  const u32 bed_indices = mesh.indices.size();
  // G143: past the bed's edge its largest clasts lie scattered and thinning over metres, the
  // largest farthest, as a real toe's do (rocks.md, "The toe"; Kirkby and Statham's exponential
  // travel): every fourth fragment stands in a bare cell of the edge field's band (sink 0-2 m,
  // about three metres out), drawn there with odds exp(-d / k_toe_run_m) of its distance d past the
  // outline (sink over the toe's slope), on the ground, larger the farther out.
  Vector<u32> ring;
  Vector<f32> ring_sink;
  if (!p.sink.empty())
    for (u32 z = 0; z + 1 < h; ++z)
      for (u32 x = 0; x + 1 < w; ++x) {
        const u32 a = z * w + x;
        if (active[z * (w - 1) + x]) continue;
        const f32 s = std::min({p.sink[a], p.sink[a + 1], p.sink[a + w], p.sink[a + w + 1]});
        // A toe lies on the gentle ground below the bed, never on the face above it, whose bare
        // rim the edge field also sinks (the third pass's first pictures stuck clasts to the wall).
        const f32 g_lo =
            std::min({p.ground[a], p.ground[a + 1], p.ground[a + w], p.ground[a + w + 1]});
        const f32 g_hi =
            std::max({p.ground[a], p.ground[a + 1], p.ground[a + w], p.ground[a + w + 1]});
        const bool gentle = wide(g_hi - g_lo) <= k_edge_slope * wide(p.spacing_m);
        if (gentle && s > 0.0f && s < 1.95f) {  // past the cap the field says no more how far out
          ring.push_back(a);
          ring_sink.push_back(s);
        }
      }
  for (u32 f = 0; f < p.fragments && (!cells.empty() || !ring.empty()); ++f) {
    Rng rng(mix64(p.seed ^ mix64(static_cast<u64>(f) + 1)));
    const bool toe = !ring.empty() && (cells.empty() || f % 4 == 3);
    u32 slot = 0;
    f64 out_m = 0;  // a toe clast's distance past the outline
    if (toe) {
      for (u32 attempt = 0; attempt < 16; ++attempt) {
        slot = static_cast<u32>(rng.next() % ring.size());
        out_m = wide(ring_sink[slot]) / k_edge_slope;
        if (rng.unit() < det::exp(-out_m / k_toe_run_m)) break;
      }
    } else {
      slot = static_cast<u32>(static_cast<u64>(f) * cells.size() / p.fragments);
    }
    const u32 a = toe ? ring[slot] : cells[slot];
    const f64 x = (static_cast<f64>(a % w) + rng.range(.25, .75)) * wide(p.spacing_m);
    const f64 z = (static_cast<f64>(a / w) + rng.range(.25, .75)) * wide(p.spacing_m);
    const f64 coarse = toe ? 1.0 : sample(p, p.coarse, x, z);
    // On the bed, loose clasts of the largest band alone: the relief draws the bed's clasts and the
    // material what is finer (G143's third pass dropped the 4-32 mm pebbles, 65% of the fragments,
    // and the 8-30% band, which the 12.5 cm relief and the material now carry).
    const f64 size =
        toe ? wide(p.fragment_m) * rng.range(.7, 1.0) * (0.4 + 0.6 * out_m / (out_m + k_toe_run_m))
            : wide(p.fragment_m) * rng.range(.4, 1.0);
    const f64 radius =
        toe ? size
            : std::min(size * (coarse > 0 ? .35 + .65 * coarse : .08), wide(p.spacing_m) * .2);
    const f64 r = coarse > 0 ? std::max(.004, radius) : rng.range(.004, .032);
    const Vector<f32>& support = toe ? p.ground : surface;
    const f64 y = sample(p, support, x, z);
    const u32 first = mesh.positions.size();
    const D3 half{r, r * rng.range(.35, .7), r * rng.range(.6, 1)};
    const f64 yaw = rng.range(0, 2 * k_pi);
    const u64 seed = rng.next();
    // G143 (rocks.md, "Where the triangles go"): a fragment is built at the coarsest rung whose
    // facets are no longer than k_clast_edge, never finer than its share of the budget allows, so
    // a centimetre's pebble spends 192 triangles and not the 4,800 of rung 20.
    u32 own = 4;
    for (u32 candidate : k_grid_rungs) {
      own = candidate;
      if (candidate >= rung || .5 * k_pi * r / static_cast<f64>(candidate) <= k_clast_edge) break;
    }
    own = std::min(own, rung);
    // A clast is a small block: no finer than the blocks' rung (G143's third pass).
    {
      u32 cap = 4;
      for (u32 candidate : k_grid_rungs)
        if (triangles_of_grid(candidate) <= p.block_triangles) cap = candidate;
      own = std::min(own, cap);
    }
    emit_fragment(p.type, half, {x, y, z}, yaw, .3, seed, own, stone_tile, mesh);
    // Support shear is local to each fragment; its existing angular fabric is retained.
    const f64 eps = wide(p.spacing_m) * .01;
    const f64 sx = (sample(p, support, x + eps, z) - sample(p, support, x - eps, z)) / (2 * eps);
    const f64 sz = (sample(p, support, x, z + eps) - sample(p, support, x, z - eps)) / (2 * eps);
    for (u32 v = first; v < mesh.positions.size(); ++v) {
      Vec3& pos = mesh.positions[v];
      pos.y = static_cast<f32>(wide(pos.y) + sample(p, support, wide(pos.x), wide(pos.z)) - y);
      const Vec3 q = mesh.normals[v];
      const D3 nn = normalized({wide(q.x) - sx * wide(q.y), wide(q.y), wide(q.z) - sz * wide(q.y)});
      mesh.normals[v] = {static_cast<f32>(nn.x), static_cast<f32>(nn.y), static_cast<f32>(nn.z)};
    }
  }
  // G143's blocks: each at the finest rung its allowance holds, sunk its buried share and sheared
  // onto the plane of the top under its centre, so it rests on it on every side and never stands
  // proud of a slope. The plane, not the patch's grid, so a block over the patch's edge sits as
  // well as one inside it.
  const u32 block_rung = form.block_rung;
  for (const DepositBlock& b : p.blocks) {
    const u32 first = mesh.positions.size();
    const f64 x = wide(b.x_m), y = wide(b.y_m), z = wide(b.z_m);
    const f64 sx = wide(b.slope[0]), sz = wide(b.slope[1]);
    emit_fragment(p.type, {wide(b.half[0]), wide(b.half[1]), wide(b.half[2])}, {x, y, z},
                  wide(b.yaw), wide(b.buried), b.seed, block_rung, stone_tile, mesh);
    for (u32 v = first; v < mesh.positions.size(); ++v) {
      Vec3& pos = mesh.positions[v];
      pos.y = static_cast<f32>(wide(pos.y) + sx * (wide(pos.x) - x) + sz * (wide(pos.z) - z));
      const Vec3 q = mesh.normals[v];
      const D3 nn = normalized({wide(q.x) - sx * wide(q.y), wide(q.y), wide(q.z) - sz * wide(q.y)});
      mesh.normals[v] = {static_cast<f32>(nn.x), static_cast<f32>(nn.y), static_cast<f32>(nn.z)};
    }
  }
  Vector<u32> remap(mesh.positions.size(), ~0u);
  for (u32 index : mesh.indices)
    remap[index] = 0;
  u32 used = 0;
  for (u32 i = 0; i < remap.size(); ++i)
    if (remap[i] != ~0u) {
      remap[i] = used;
      mesh.positions[used] = mesh.positions[i];
      mesh.normals[used] = mesh.normals[i];
      mesh.uvs[used] = mesh.uvs[i];
      ++used;
    }
  for (u32& index : mesh.indices)
    index = remap[index];
  mesh.positions.resize(used);
  mesh.normals.resize(used);
  mesh.uvs.resize(used);
  // T108: the bed (material 0), then the stones (material 1, the same rock's constants until a set
  // is applied), each a primitive; a patch of meadow with blocks and no bed has the stones alone.
  if (bed_indices > 0) {
    assets::Primitive part;
    part.index_count = bed_indices;
    part.material = 0;
    mesh.primitives.push_back(part);
  }
  if (mesh.indices.size() > bed_indices) {
    const assets::Material stone_material =
        mesh.materials[0];  // a copy: never push our own element
    mesh.materials.push_back(stone_material);
    assets::Primitive part;
    part.first_index = bed_indices;
    part.index_count = mesh.indices.size() - bed_indices;
    part.material = 1;
    mesh.primitives.push_back(part);
  }
  out = std::move(mesh);
  return true;
}

u64 deposit_source_hash(const DepositPatch& p) {
  const std::string text = canonical(p);
  return hash_combine(hash_bytes(text.data(), text.size()),
                      hash_combine(k_deposit_version, k_rocks_version));
}

bool build_deposit_container(const DepositPatch& input, const geometry::ClusterLodOptions& lod,
                             u32 page_bytes, geometry::ClusterFileData& out, std::string& error,
                             const materials::Pack* pack, u32 clusters_max) {
  out = {};
  DepositPatch p = input;
  materials::MaterialSet set;
  set.base_color = p.material.base_color.value_or("");
  set.normal = p.material.normal.value_or("");
  set.roughness = p.material.roughness.value_or("");
  set.metallic = p.material.metallic.value_or("");
  set.height = p.material.height.value_or("");
  set.tile_m = p.material.tile_m;
  set.normal_scale = p.material.normal_scale;
  bool from_pack = false;
  // G143's third pass: a bed of scree samples the pack's granular role first, its rock's behind it
  // (rocks.md, "The bed is rubble"): a talus' surface is a surface of fresh clasts, not the face.
  const bool own_images = !set.base_color.empty() || !set.normal.empty() ||
                          !set.roughness.empty() || !set.metallic.empty() || !set.height.empty();
  const materials::MaterialSet* chosen =
      own_images ? nullptr : materials::find_role(pack, k_scree_role);
  if (chosen != nullptr)
    from_pack = true;
  else
    chosen = materials::resolve_set(&set, pack, rock_role(p.type), &from_pack);
  // T108 (rocks.md, "A stone wears its rock"): a loose stone is one stone, so it wears its rock's
  // own set (the recipe's images, else `rock/<type>`, else the type's flat colour, as a boulder
  // does), at that set's repeat; never the bed's granular set, which is a picture of many stones.
  bool stone_from_pack = false;
  const materials::MaterialSet* stone =
      materials::resolve_set(&set, pack, rock_role(p.type), &stone_from_pack);
  const f64 stone_tile = stone_from_pack ? wide(stone->tile_m) : wide(p.material.tile_m);
  if (from_pack) p.material.tile_m = chosen->tile_m;
  geometry::ClusterLodOptions options = lod;
  options.normal_cones = true;
  // G191 (rocks.md, "A patch under the cluster limit"): a streamed host admits a tile's mesh of at
  // most `k_deposit_clusters_max` clusters and refuses a larger one at the walk. The builder cannot
  // be given a bound that holds the cluster DAG under it (meshoptimizer bounds one clustering's
  // clusters by 3T / (max_vertices - 2), 6,194 at 128,000 triangles, and no bound holds the levels
  // above it). The generator hands a dense patch as pieces (`deposit_patch_pieces`) far under it;
  // the build is what holds it: a patch whose DAG is over `clusters_max` is built again at half its
  // triangle budget, half its fragments and half its blocks' rung, a function of the recipe alone,
  // and a patch still over it at the least budget is refused here, naming it and its count.
  assets::MeshData mesh;
  Vector<u32> owner;
  DepositPatch q = p;
  for (u32 attempt = 0;; ++attempt) {
    mesh = {};
    if (!solve_deposit(q, mesh, error, stone_tile)) return false;
    // G143's third pass (rocks.md, "The coarse forms keep the patch's border"): a patch is a closed
    // mesh, so the simplifier sees no open border at its edge and moved each patch's top off the
    // line it shares with its neighbour its own way; from across a valley the apron drew as square
    // panels with wedges between them. Every vertex on the patch's border is locked, as the
    // terrain's chunks lock theirs (terrain.md), so two neighbours' coarse forms meet exactly.
    // The border's positions as solve_deposit computes them (whole millimetres from the corner).
    const i64 spacing_mm = std::llround(wide(q.spacing_m) * 1000.0);
    const f32 span_x = static_cast<f32>(static_cast<f64>(spacing_mm * (q.width - 1)) / 1000.0);
    const f32 span_z = static_cast<f32>(static_cast<f64>(spacing_mm * (q.depth - 1)) / 1000.0);
    Vector<u8> locked(mesh.positions.size(), 0);
    for (u32 v = 0; v < mesh.positions.size(); ++v) {
      const Vec3 at = mesh.positions[v];
      locked[v] = at.x == 0.0f || at.z == 0.0f || at.x == span_x || at.z == span_z ? 1 : 0;
    }
    geometry::AttributeSource attributes = assets::attribute_source(mesh);
    attributes.locked = std::span<const u8>(locked.data(), locked.size());
    // T108: one DAG a primitive (the bed, the stones), merged, so a cluster names one material.
    Vector<geometry::ClusterLodMesh> parts;
    Vector<u32> part_material;
    for (const assets::Primitive& primitive : mesh.primitives) {
      geometry::ClusterLodMesh part;
      if (!geometry::build_cluster_lod(
              mesh.positions, {mesh.indices.data() + primitive.first_index, primitive.index_count},
              options, part, &error, attributes))
        return false;
      part_material.push_back(static_cast<u32>(primitive.material));
      parts.push_back(std::move(part));
    }
    owner.clear();
    out.mesh = {};
    if (!geometry::merge_cluster_lod(parts, out.mesh, &owner, &error)) return false;
    for (u32& o : owner)
      o = part_material[o];
    const u64 clusters = out.mesh.mesh.clusters.size();
    if (clusters <= clusters_max) {
      if (attempt > 0) g_reduced.fetch_add(1, std::memory_order_relaxed);
      break;
    }
    auto refuse = [&] {
      char hash[24];
      std::snprintf(hash, sizeof(hash), "%016llx",
                    static_cast<unsigned long long>(deposit_source_hash(input)));
      error = std::string("engine.rocks deposits: patch deposit-") + hash + " builds " +
              std::to_string(clusters) + " clusters after " + std::to_string(attempt + 1) +
              (attempt == 0 ? " build" : " builds") + ", over the " + std::to_string(clusters_max) +
              " a streamed host admits";
      return false;
    };
    const bool least = q.triangle_budget <= 500 && q.fragments == 0 && q.block_triangles <= 192;
    if (least || attempt + 1 >= k_deposit_cluster_attempts) return refuse();
    ENGINE_LOG_INFO(log_deposit_build, "deposit patch built again under the cluster limit",
                    log::field("patch", deposit_source_hash(input)),
                    log::field("clusters", clusters),
                    log::field("triangle_budget", static_cast<u64>(q.triangle_budget)),
                    log::field("fragments", static_cast<u64>(q.fragments)),
                    log::field("blocks", static_cast<u64>(q.blocks.size())));
    q.triangle_budget = std::max<u32>(500, q.triangle_budget / 2);
    q.fragments /= 2;
    q.block_triangles = std::max<u32>(192, q.block_triangles / 2);
    std::string why;
    if (!deposit_patch_fits(q, why)) q.fragments = 0;
    if (!deposit_patch_fits(q, why)) return refuse();
  }
  if (page_bytes > 0) {
    geometry::ClusterPagesOptions pages;
    pages.page_bytes = page_bytes;
    Vector<u32> order;
    if (!geometry::build_cluster_pages(out.mesh, pages, out.pages, &error, &order)) return false;
    geometry::permute_cluster_array(order, owner);
  }
  out.cluster_material = std::move(owner);
  for (const assets::Material& m : mesh.materials) {
    geometry::ClusterFileMaterial material;
    material.base_color = m.base_color;
    material.metallic = 0;
    material.roughness = m.roughness;
    out.materials.push_back(material);
  }
  if (chosen || stone) {
    // apply_set requires a sampling record beside the material. Keep the optional section
    // absent for untextured deposits so their existing container bytes remain unchanged.
    for (const assets::Material& m : mesh.materials)
      out.material_sampling.push_back(
          geometry::encode_material_sampling(m.sampling, m.occlusion_strength));
    for (u32 k = 0; k < mesh.materials.size(); ++k) {
      const materials::MaterialSet* own = k == 0 ? chosen : stone;
      if (own == nullptr) continue;
      // The patch's `sampling`, when it names one, places the chosen set's texels (R131).
      materials::MaterialSet applied = *own;
      if (p.material.sampling.has_value())
        applied.stochastic = *p.material.sampling == RockSampling::Stochastic;
      materials::apply_set(applied, materials::UvLayout::repeats, out, k);
      material_factors(p.material, out.materials[k].base_color, out.materials[k].roughness);
    }
  }
  if (!out.image_paths.empty()) texture::fill_cluster_texture_records(out);
  out.source_hash = deposit_source_hash(input);
  out.build_key = assets::generated_mesh_build_key(
      out.source_hash, assets::MeshGeneratorInputs{pack}, lod, page_bytes);
  out.generator = "deposit";
  out.generator_kind = "sediment";
  out.generator_params = canonical(input);
  return true;
}
namespace {
bool read_patch(std::span<const u8> bytes, DepositPatch& out, std::string& error) {
  JsonValue json;
  const auto parsed = parse_json({reinterpret_cast<const char*>(bytes.data()), bytes.size()}, json);
  if (!parsed.ok) {
    error = parsed.message;
    return false;
  }
  schema::ReadContext ctx;
  if (!schema::from_json(out, json, ctx) || !ctx.ok()) {
    error = "engine.rocks.DepositPatch";
    for (const auto& d : ctx.diagnostics)
      error += "; " + d.path + ": " + d.message;
    return false;
  }
  return deposit_patch_in_range(out, error);
}
bool source_hash(std::span<const u8> bytes, u64& out, std::string& error) {
  DepositPatch p;
  if (!read_patch(bytes, p, error)) return false;
  out = deposit_source_hash(p);
  return true;
}
bool build(std::span<const u8> bytes, const assets::MeshGeneratorInputs& inputs,
           const geometry::ClusterLodOptions& lod, u32 pages, geometry::ClusterFileData& out,
           std::string& error) {
  DepositPatch p;
  return read_patch(bytes, p, error) &&
         build_deposit_container(p, lod, pages, out, error, inputs.materials);
}
constexpr assets::MeshGeneratorDesc k_mesh{
    .name = "deposit", .source_hash = &source_hash, .build = &build};
const assets::MeshGeneratorRegistrar k_registrar{k_mesh};
}  // namespace
}  // namespace engine::rocks
