#include <core/schema/json_reflect.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/shader_library.h>
#include <domain/gfx/wind.h>
#include <domain/scene_gen/exclusion.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/terrain/crests.h>
#include <domain/terrain/dunes.h>
#include <domain/terrain/fixed.h>
#include <domain/terrain/scene_ground.h>
#include <domain/terrain/tile.h>
#include <domain/terrain/wind.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/terrain.h>
#include <systems/volumetrics/sun_volume.h>
#include <systems/volumetrics/volumetrics.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <schemas/volumetrics.h>
#include <shaders/medium.spv.h>
#include <shaders/medium_fog.spv.h>
#include <shaders/medium_fog_shafts.spv.h>
#include <shaders/medium_shafts.spv.h>
#include <shaders/sun_volume_trace.spv.h>

namespace engine::volumetrics {

namespace {

// The froxel grid (volumetrics.md, "The shape"): read once, when a pass is made.
tunables::Int froxels_x{"volumetrics.froxels.x", 160, 8, 512, "Froxels across a view."};
tunables::Int froxels_y{"volumetrics.froxels.y", 90, 8, 512, "Froxels down a view."};
tunables::Int froxels_z{"volumetrics.froxels.z", 64, 8, 256,
                        "Froxel slices from the near distance to the far one, exponential."};
tunables::Float froxel_near{"volumetrics.froxels.near_m", 0.5, 0.05, 50.0,
                            "Where the first froxel slice begins, metres from the eye."};
tunables::Float froxel_far{"volumetrics.froxels.far_m", 1500.0, 50.0, 50000.0,
                           "Where the last froxel slice ends; the dust past it is closed form."};

// The near fires' light taken per pixel (R117, volumetrics.md "Fire"): read once, when a pass is
// made. `near_light` off is the froxels' alone, as before R117 (a measurement and a test switch);
// the samples are the angular midpoints along a pixel's ray; the depths are how many slice depths
// at the fire, as seen along the ray's closest approach to the light, the per-pixel term covers
// before the froxels take over (its weight is 1 inside 0.4 of it).
tunables::Bool fire_near_light{"volumetrics.fire.near_light", true,
                               "Take the near fires' light in the air per pixel, not per froxel."};
tunables::Int fire_light_samples{"volumetrics.fire.light_samples", 12, 2, 64,
                                 "Samples along a pixel's ray for a near fire's light in the air."};
tunables::Float fire_light_depths{
    "volumetrics.fire.light_depths", 5.0, 0.5, 40.0,
    "Slice depths at the fire, across the ray, the per-pixel light covers."};

// The shafts under traced shadows (R465, volumetrics.md "Shafts under traced shadows"): read once,
// when a pass is made.
tunables::Bool shafts_on{"volumetrics.shafts.on", false,
                         "Shadow the medium's sun with rays where the frame's shadows are traced."};
tunables::Float shafts_cell{"volumetrics.shafts.cell_m", 0.25, 0.125, 1.0,
                            "The finest level's cell, metres; taken down to a power of two."};
tunables::Int shafts_cells{"volumetrics.shafts.cells", 64, 64, 128,
                           "Cells a side of a level of the sun's volume: 64 or 128."};
tunables::Int shafts_levels{"volumetrics.shafts.levels", 6, 1, 6,
                            "Levels of the sun's volume, each twice as wide as the last."};
tunables::Int shafts_refresh{"volumetrics.shafts.refresh_frames", 1, 1, 8,
                             "Frames in which every cell is asked once: 1 (no history), 2, 4, 8."};

// The cascaded maps' depth bias for a froxel, in texels of the cascade it reads: no receiver
// plane, so a few texels for the point's own surface.
constexpr f32 k_froxel_shadow_bias_texels = 2.0f;
// The dust's colour: the sand's, lighter, since a fine grain scatters more of every wavelength.
constexpr Vec3 k_dust_albedo{0.93f, 0.83f, 0.68f};

constexpr u32 k_params_bytes = sizeof(MediumParams);
constexpr gfx::BufferUsage k_address =
    gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;

u32 groups(u32 n, u32 size) { return (n + size - 1) / size; }

}  // namespace

// ---- the scene's block -------------------------------------------------------------------------

namespace {

bool in_range(f32 v, f32 lo, f32 hi) { return v >= lo && v <= hi; }

// The block's water fog (R466): refused out of range rather than clamped, with a sentence, since a
// scene's author wrote a figure and not a taste.
bool read_fog(const scene::MediumFog& f, MediumDesc& out, std::string* error) {
  const char* why = nullptr;
  if (!in_range(f.water_g_m3, 0.0f, 5.0f)) {
    why = "medium.fog.water_g_m3: 0 to 5 g/m^3";
  } else if (!in_range(f.droplet_um, 2.0f, 100.0f)) {
    why = "medium.fog.droplet_um: 2 to 100 micrometres";
  } else if (!in_range(f.depth_m, 0.0f, 5000.0f)) {
    why = "medium.fog.depth_m: 0 to 5,000 m";
  } else if (!in_range(f.height_m, 0.5f, 5000.0f)) {
    why = "medium.fog.height_m: 0.5 to 5,000 m";
  } else if (!in_range(f.noise_m, 5.0f, 16384.0f)) {
    why = "medium.fog.noise_m: 5 to 16,384 m";
  }
  if (why != nullptr) {
    if (error != nullptr) *error = why;
    return false;
  }
  out.fog = f.water_g_m3 > 0.0f;  // a fog with no water is no fog, and costs what none does
  out.fog_water_g_m3 = f.water_g_m3;
  out.fog_droplet_um = f.droplet_um;
  out.fog_albedo = std::clamp(f.albedo, 0.0f, 1.0f);
  out.fog_phase_g = std::clamp(f.phase_g, -0.95f, 0.95f);
  out.fog_depth_m = f.depth_m;
  out.fog_height_m = f.height_m;
  out.fog_pool = std::clamp(f.pool, 0.0f, 1.0f);
  out.fog_noise = std::clamp(f.noise, 0.0f, 1.0f);
  out.fog_noise_m = f.noise_m;
  out.fog_seed = f.seed;
  return true;
}

}  // namespace

bool read_medium(const JsonValue& block, MediumDesc& out, bool& present, std::string* error) {
  out = MediumDesc{};
  present = false;
  if (block.is_null()) return true;
  scene::Medium medium;
  schema::ReadContext ctx;
  if (!schema::from_json(medium, block, ctx) || !ctx.ok()) {
    if (error != nullptr) {
      std::string text;
      for (const schema::Diagnostic& d : ctx.diagnostics) {
        if (!text.empty()) text += "; ";
        text += d.path.empty() ? d.message : "medium." + d.path + ": " + d.message;
      }
      *error = text.empty() ? std::string("medium: not an engine.scene.Medium") : text;
    }
    return false;
  }
  if (medium.clouds.has_value()) {
    const scene::MediumClouds& c = *medium.clouds;
    if (!(c.top_m > c.base_m) || c.base_m < 0.0f || c.top_m > 20000.0f) {
      if (error != nullptr) *error = "medium.clouds: base_m < top_m, within 0 and 20,000 m";
      return false;
    }
    out.clouds = true;
    out.cloud_base_m = c.base_m;
    out.cloud_top_m = c.top_m;
    out.cloud_coverage = std::clamp(c.coverage, 0.0f, 1.0f);
    out.cloud_type = std::clamp(c.type, 0.0f, 1.0f);
    out.cloud_seed = c.seed;
  }
  out.dust = medium.dust.enabled;
  out.dust_scale = std::max(medium.dust.scale, 0.0f);
  out.dust_height_m = std::max(medium.dust.height_m, 0.5f);
  out.plumes = medium.plumes.enabled;
  out.plume_strength = std::max(medium.plumes.strength, 0.0f);
  if (!in_range(medium.pool_reach_m, 1.0f, 20000.0f)) {
    if (error != nullptr) *error = "medium.pool_reach_m: 1 to 20,000 m";
    return false;
  }
  out.pool_reach_m = medium.pool_reach_m;
  if (medium.dust.pool.has_value()) {
    out.dust_follows = true;
    out.dust_pool = std::clamp(*medium.dust.pool, 0.0f, 1.0f);
  }
  if (medium.fog.has_value() && !read_fog(*medium.fog, out, error)) return false;
  present = true;
  return true;
}

bool parse_medium_debug(std::string_view text, MediumDebug& out) noexcept {
  if (text == "dust" || text == "froxels") {
    out = MediumDebug::dust;
  } else if (text == "plumes") {
    out = MediumDebug::plumes;
  } else if (text == "clouds") {
    out = MediumDebug::clouds;
  } else if (text == "fire") {
    out = MediumDebug::fire;
  } else if (text == "none") {
    out = MediumDebug::none;
  } else {
    return false;
  }
  return true;
}

const char* medium_debug_name(MediumDebug debug) noexcept {
  switch (debug) {
    case MediumDebug::dust: return "froxels";
    case MediumDebug::plumes: return "plumes";
    case MediumDebug::clouds: return "clouds";
    case MediumDebug::fire: return "fire";
    case MediumDebug::none: break;
  }
  return "none";
}

// ---- the wind --------------------------------------------------------------------------------

MediumWind wind_now(const terrain::DuneField* field, f64 time_s) noexcept {
  MediumWind out;
  if (field == nullptr) return out;
  const terrain::WindAt now = field->wind().wind_at(static_cast<i64>(std::floor(time_s * 1.0e6)));
  out.direction = Vec2{static_cast<f32>(terrain::fx::cos_q15(now.turn)) / 32768.0f,
                       static_cast<f32>(terrain::fx::sin_q15(now.turn)) / 32768.0f};
  out.strength = static_cast<f32>(now.speed_q16) / 65536.0f;
  out.speed_mps = out.strength * terrain::k_mean_wind_mps;
  out.flux_m2_per_day = static_cast<f32>(now.flux.magnitude * 24) * 1e-4f;
  out.storm = now.storm;
  return out;
}

// ---- the dust haze -----------------------------------------------------------------------------

DustState dust_state(const MediumDesc& desc, const MediumWind& wind) noexcept {
  DustState out;
  const f32 s = std::max(wind.strength, 0.0f);
  out.height_m = desc.dust_height_m * std::clamp(0.2f + 0.8f * s, 0.2f, 4.0f);
  if (!desc.dust) {
    out.extinction_per_m = 0.0f;
    return out;
  }
  // The floor of a calm, the haze the day's wind lifts (the square of its strength: the sand it
  // moves over the speed it is carried at), and in a storm hour the wall its front carries, at the
  // square of the storm's strength against its peak.
  f32 sigma = k_dust_clear_per_m + k_dust_haze_per_m * s * s;
  if (wind.storm) {
    const f32 r = s / k_dust_storm_peak;
    sigma += k_dust_wall_per_m * r * r;
  }
  out.extinction_per_m = sigma * desc.dust_scale;
  return out;
}

f32 dust_extinction(const DustState& dust, f32 height_m) noexcept {
  return dust.extinction_per_m * std::exp(-std::max(height_m, 0.0f) / dust.height_m);
}

f32 dust_optical_depth(const DustState& dust, f32 eye_height_m, f32 dy, f32 a, f32 b) noexcept {
  if (b <= a) return 0.0f;
  const f32 sigma0 = dust.extinction_per_m;
  const f32 h = dust.height_m;
  const f32 g = -eye_height_m;  // the ground's y in the eye's frame
  f32 t0 = 3.0e38f;
  if (dy < 0.0f) t0 = std::max(g / dy, 0.0f);
  f32 tau = 0.0f;
  const f32 e_hi = std::min(b, t0);
  if (e_hi > a) {
    if (std::fabs(dy) < 1.0e-5f) {
      tau += sigma0 * std::exp(std::min(g / h, 0.0f)) * (e_hi - a);
    } else {
      const f32 k = dy / h;
      tau += sigma0 * std::exp(g / h) * (std::exp(-a * k) - std::exp(-e_hi * k)) / k;
    }
  }
  if (b > t0) tau += sigma0 * (b - std::max(a, t0));
  return tau;
}

f32 visibility_m(f32 extinction_per_m) noexcept {
  const f32 depth = -std::log(k_visibility_contrast);
  if (extinction_per_m <= depth / k_max_visibility_m) return k_max_visibility_m;
  return depth / extinction_per_m;
}

// ---- the pass
// ------------------------------------------------------------------------------------

// ---- the crest plumes (W45) ---------------------------------------------------------------------

f32 plume_peak(f32 saltation_m2_per_day, f32 sharpness, f32 strength) noexcept {
  if (saltation_m2_per_day <= 0.0f || sharpness < k_plume_min_sharpness) return 0.0f;
  return k_plume_peak_per_m * strength * sharpness * sharpness *
         std::sqrt(saltation_m2_per_day / k_plume_mean_saltation);
}

u32 crest_plume_segments(const terrain::CrestLine& crest, const terrain::TileWind& wind,
                         const WorldPos& eye, f32 strength, PlumeSegment* out,
                         u32 capacity) noexcept {
  if (crest.height_m < k_plume_min_height_m) return 0;
  const f32 peak = plume_peak(wind.saltation_m2_per_day, crest.sharpness, strength);
  if (peak <= 0.0f || wind.speed_mps <= 0.0f) return 0;
  const f32 decay = k_plume_decay_s * wind.speed_mps;
  u32 written = 0;
  for (u32 k = 0; k + 1 < terrain::k_crest_points && written < capacity; ++k) {
    // The crest's world metres less the eye's, in f64, and only then a float: the frame's space.
    auto rel = [&](const Vec3& p) {
      return Vec3{static_cast<f32>(static_cast<f64>(p.x) - eye.x),
                  static_cast<f32>(static_cast<f64>(p.y) - eye.y),
                  static_cast<f32>(static_cast<f64>(p.z) - eye.z)};
    };
    PlumeSegment& s = out[written++];
    s.a = Vec4{rel(crest.points[k]), peak};
    s.b = Vec4{rel(crest.points[k + 1]), decay};
    s.shape = Vec4{wind.direction.x, wind.direction.y, k_plume_spread_m, k_plume_spread_per_m};
  }
  return written;
}

f32 plume_density(const PlumeSegment& s, const Vec3& x) noexcept {
  // Where the point is in the ribbon: x - a = u (b - a) + t w over the ground, u along the brink
  // and t downwind of it.
  const f32 ex = s.b.x - s.a.x;
  const f32 ez = s.b.z - s.a.z;
  const f32 dx = x.x - s.a.x;
  const f32 dz = x.z - s.a.z;
  const f32 wx = s.shape.x;
  const f32 wz = s.shape.y;
  const f32 det = ex * wz - ez * wx;
  const f32 len = std::sqrt(ex * ex + ez * ez);
  if (std::fabs(det) < 1.0e-3f * len || len <= 0.0f) return 0.0f;  // a brink along the wind
  const f32 u = (dx * wz - dz * wx) / det;
  const f32 t = (ex * dz - ez * dx) / det;
  if (t < 0.0f) return 0.0f;
  const f32 sigma = s.shape.z + s.shape.w * t;
  const f32 over = (u < 0.0f ? -u : (u > 1.0f ? u - 1.0f : 0.0f)) * len;
  const f32 lateral = std::exp(-0.5f * (over / sigma) * (over / sigma));
  const f32 uc = std::clamp(u, 0.0f, 1.0f);
  const f32 centre = s.a.y + (s.b.y - s.a.y) * uc + k_plume_lift * t;
  const f32 dy = x.y - centre;
  const f32 spread = dy >= 0.0f ? sigma : sigma * k_plume_floor;
  const f32 vertical = std::exp(-0.5f * (dy / spread) * (dy / spread));
  return s.a.w * (s.shape.z / sigma) * std::exp(-t / s.b.w) * lateral * vertical;
}

// The tiles' crest lines, by tile and hour, and the query's scratch: kept so a frame queries only
// the tiles it has not seen this hour, and grown once, so a frame that has seen them all allocates
// nothing. An entry's lines are the hour's start's: a function of the tile and the hour.
struct MediumPass::PlumeCache {
  struct Entry {
    i64 x = 0;
    i64 z = 0;
    i64 hour = -1;
    u64 used = 0;
    Vector<terrain::CrestLine> crests;
    terrain::TileWind wind;
  };
  static constexpr u32 k_entries = 4096;
  static constexpr u32 k_slots = 8192;
  Vector<Entry> entries;
  Vector<i32> slots;  // open addressing over (x, z, hour) -> entry, -1 empty
  u64 clock = 0;
  terrain::CrestScratch scratch;
  Vector<PlumeSegment> segments;                // the frame's, before binning
  Vector<u32> counts;                           // per cell
  Vector<gfx::BufferResource> segment_buffers;  // per frame slot
  Vector<gfx::BufferResource> cell_buffers;     // per frame slot: offsets, then indices

  PlumeCache() {
    entries.resize(k_entries);
    slots.resize(k_slots);
    for (i32& s : slots)
      s = -1;
    segments.reserve(k_plume_max_segments);
    counts.resize(k_plume_cells * k_plume_cells + 1);
    scratch.gather.primitives.reserve(8192);
    scratch.gather.grid.reserve(65536);
  }
  static u32 hash(i64 x, i64 z, i64 hour) {
    u64 h = static_cast<u64>(x) * 0x9E3779B97F4A7C15ull ^
            static_cast<u64>(z) * 0xC2B2AE3D27D4EB4Full ^
            static_cast<u64>(hour) * 0x165667B19E3779F9ull;
    h ^= h >> 29;
    return static_cast<u32>(h % k_slots);
  }
  // The entry for a tile at an hour, queried if it is not held. The least recently used goes when
  // every entry is taken (its lines' capacity is reused).
  const Entry& at(const terrain::DuneField& field, i64 x, i64 z, i64 hour) {
    ++clock;
    u32 slot = hash(x, z, hour);
    for (u32 probe = 0; probe < k_slots; ++probe, slot = (slot + 1) % k_slots) {
      const i32 e = slots[slot];
      if (e < 0) break;
      Entry& entry = entries[static_cast<u32>(e)];
      if (entry.x == x && entry.z == z && entry.hour == hour) {
        entry.used = clock;
        return entry;
      }
    }
    // Not held: the first free entry, or the least recently used one, whose slot is rebuilt.
    u32 pick = 0;
    for (u32 i = 0; i < k_entries; ++i) {
      if (entries[i].hour < 0) {
        pick = i;
        break;
      }
      if (entries[i].used < entries[pick].used) pick = i;
    }
    Entry& entry = entries[pick];
    if (entry.hour >= 0) rebuild_slots_without(pick);
    entry.x = x;
    entry.z = z;
    entry.hour = hour;
    entry.used = clock;
    terrain::TileOptions options;
    options.tile_mm = k_plume_tile_mm;
    options.cells = 4;  // the sand share over 25 vertices: the plume's flux, not the tile's mesh
    options.normals = false;
    terrain::tile_crests(field, terrain::TileCoord{static_cast<i32>(x), static_cast<i32>(z)},
                         hour * 3'600'000'000ll, options, nullptr, scratch, entry.crests,
                         entry.wind);
    slot = hash(x, z, hour);
    while (slots[slot] >= 0)
      slot = (slot + 1) % k_slots;
    slots[slot] = static_cast<i32>(pick);
    return entry;
  }
  void rebuild_slots_without(u32 gone) {
    for (i32& s : slots)
      s = -1;
    for (u32 i = 0; i < k_entries; ++i) {
      if (i == gone || entries[i].hour < 0) continue;
      u32 slot = hash(entries[i].x, entries[i].z, entries[i].hour);
      while (slots[slot] >= 0)
        slot = (slot + 1) % k_slots;
      slots[slot] = static_cast<i32>(i);
    }
  }
};

// ---- the far-field clouds (R83) -----------------------------------------------------------------

namespace {

// medium.slang's `cloud_hash`, `value_noise`, `worley`: the same integer hash and lattice
// arithmetic, so the CPU's field is the GPU's (to the floats the two compilers round alike).
u32 cloud_hash(i32 x, i32 y, i32 z, u32 seed) noexcept {
  u32 h = seed * 0x9E3779B9u ^ static_cast<u32>(x) * 0x85EBCA6Bu ^
          static_cast<u32>(y) * 0xC2B2AE35u ^ static_cast<u32>(z) * 0x27D4EB2Fu;
  h ^= h >> 15;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12;
  h *= 0x297A2D39u;
  h ^= h >> 15;
  return h;
}
i32 wrap(i32 v, i32 period) noexcept {
  const i32 m = v % period;
  return m < 0 ? m + period : m;
}
f32 unit(u32 h) noexcept { return static_cast<f32>(h >> 8) * (1.0f / 16777216.0f); }
f32 value_noise(f32 x, f32 y, f32 z, i32 period, u32 seed) noexcept {
  const f32 fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
  const i32 ix = static_cast<i32>(fx), iy = static_cast<i32>(fy), iz = static_cast<i32>(fz);
  f32 tx = x - fx, ty = y - fy, tz = z - fz;
  tx = tx * tx * (3.0f - 2.0f * tx);
  ty = ty * ty * (3.0f - 2.0f * ty);
  tz = tz * tz * (3.0f - 2.0f * tz);
  f32 c[8];
  for (u32 k = 0; k < 8; ++k) {
    c[k] = unit(cloud_hash(wrap(ix + static_cast<i32>(k & 1), period),
                           iy + static_cast<i32>((k >> 1) & 1),
                           wrap(iz + static_cast<i32>(k >> 2), period), seed));
  }
  const f32 x00 = c[0] + (c[1] - c[0]) * tx, x10 = c[2] + (c[3] - c[2]) * tx;
  const f32 x01 = c[4] + (c[5] - c[4]) * tx, x11 = c[6] + (c[7] - c[6]) * tx;
  const f32 y0 = x00 + (x10 - x00) * ty, y1 = x01 + (x11 - x01) * ty;
  return y0 + (y1 - y0) * tz;
}
// Inverted Worley: 1 at a cell's feature point, falling to 0 a cell away.
f32 worley(f32 x, f32 y, f32 z, i32 period, u32 seed) noexcept {
  const f32 fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
  const i32 ix = static_cast<i32>(fx), iy = static_cast<i32>(fy), iz = static_cast<i32>(fz);
  f32 best = 9.0f;
  for (i32 dz = -1; dz <= 1; ++dz) {
    for (i32 dy = -1; dy <= 1; ++dy) {
      for (i32 dx = -1; dx <= 1; ++dx) {
        const u32 h =
            cloud_hash(wrap(ix + dx, period), iy + dy, wrap(iz + dz, period), seed ^ 0x5bd1e995u);
        const f32 px = static_cast<f32>(dx) + unit(h) - (x - fx);
        const f32 py = static_cast<f32>(dy) + unit(h * 0x27d4eb2du) - (y - fy);
        const f32 pz = static_cast<f32>(dz) + unit(h * 0x165667b1u) - (z - fz);
        best = std::min(best, px * px + py * py + pz * pz);
      }
    }
  }
  return 1.0f - std::min(std::sqrt(best), 1.0f);
}
f32 saturate(f32 v) noexcept { return std::clamp(v, 0.0f, 1.0f); }
f32 smoothstep(f32 a, f32 b, f32 v) noexcept {
  const f32 t = saturate((v - a) / (b - a));
  return t * t * (3.0f - 2.0f * t);
}

}  // namespace

CloudParams cloud_params(const MediumDesc& desc) noexcept {
  CloudParams p;
  p.base_m = desc.cloud_base_m;
  p.top_m = desc.cloud_top_m;
  p.coverage = desc.cloud_coverage;
  p.type = desc.cloud_type;
  p.seed = desc.cloud_seed;
  return p;
}

f32 cloud_density(const CloudParams& p, f32 qx, f32 altitude_m, f32 qz) noexcept {
  const f32 h = (altitude_m - p.base_m) / (p.top_m - p.base_m);
  if (h <= 0.0f || h >= 1.0f || p.coverage <= 0.0f) return 0.0f;
  const i32 shape_period = static_cast<i32>(k_cloud_period_m / k_cloud_shape_m);
  const f32 sx = qx / k_cloud_shape_m, sy = altitude_m / k_cloud_shape_m, sz = qz / k_cloud_shape_m;
  const f32 fbm =
      0.625f * value_noise(sx, sy, sz, shape_period, p.seed) +
      0.25f * value_noise(2.0f * sx, 2.0f * sy, 2.0f * sz, 2 * shape_period, p.seed + 1u) +
      0.125f * value_noise(4.0f * sx, 4.0f * sy, 4.0f * sz, 4 * shape_period, p.seed + 2u);
  const i32 cell_period = static_cast<i32>(k_cloud_period_m / k_cloud_cell_m);
  const f32 w = worley(qx / k_cloud_cell_m, altitude_m / k_cloud_cell_m, qz / k_cloud_cell_m,
                       cell_period, p.seed);
  // Perlin-Worley: the fbm remapped from [w - 1, 1] to [0, 1], so a cell's feature point keeps it.
  const f32 pw = saturate((fbm - (w - 1.0f)) / (2.0f - w));
  const f32 top = 0.35f + 0.65f * p.type;
  const f32 profile = smoothstep(0.0f, 0.08f, h) * (1.0f - smoothstep(0.6f * top, top, h));
  f32 d = saturate((pw * profile - (1.0f - p.coverage)) / p.coverage);
  if (d <= 0.0f) return 0.0f;
  const i32 detail_period = static_cast<i32>(k_cloud_period_m / k_cloud_detail_m);
  const f32 e = worley(qx / k_cloud_detail_m, altitude_m / k_cloud_detail_m, qz / k_cloud_detail_m,
                       detail_period, p.seed + 7u);
  d = saturate((d - 0.3f * (1.0f - e)) / (1.0f - 0.3f * (1.0f - e)));
  return d * k_cloud_extinction_per_m;
}

namespace {
Vec2 aloft_velocity(const terrain::WindAt& now) noexcept {
  const f32 speed =
      static_cast<f32>(now.speed_q16) / 65536.0f * terrain::k_mean_wind_mps * k_cloud_speed_factor;
  return Vec2{static_cast<f32>(terrain::fx::cos_q15(now.turn)) / 32768.0f * speed,
              static_cast<f32>(terrain::fx::sin_q15(now.turn)) / 32768.0f * speed};
}
}  // namespace

void CloudDrift::build(const terrain::DuneField* field) {
  field_ = field;
  prefix_.clear();
  hours_ = 0;
  if (field == nullptr) return;
  hours_ = static_cast<u32>(terrain::k_record_days) * 24u;
  prefix_.resize((u64{hours_} + 1) * 2);
  f64 x = 0.0, z = 0.0;
  for (u32 h = 0; h < hours_; ++h) {
    prefix_[u64{h} * 2] = x;
    prefix_[u64{h} * 2 + 1] = z;
    const Vec2 v = aloft_velocity(field->wind().wind_at(i64{h} * 3'600'000'000ll + 1));
    x += static_cast<f64>(v.x) * 3600.0;
    z += static_cast<f64>(v.y) * 3600.0;
  }
  prefix_[u64{hours_} * 2] = x;
  prefix_[u64{hours_} * 2 + 1] = z;
}

Vec2 CloudDrift::offset_m(f64 time_s) const noexcept {
  const f64 period = static_cast<f64>(k_cloud_period_m);
  f64 x = 0.0, z = 0.0;
  if (field_ == nullptr || hours_ == 0) {
    x = static_cast<f64>(terrain::k_mean_wind_mps * k_cloud_speed_factor) * time_s;
  } else {
    const f64 span = static_cast<f64>(hours_) * 3600.0;
    const f64 cycles = std::floor(time_s / span);
    const f64 within = time_s - cycles * span;
    const u32 h = std::min(static_cast<u32>(within / 3600.0), hours_ - 1);
    const Vec2 v =
        aloft_velocity(field_->wind().wind_at(static_cast<i64>(std::floor(time_s * 1.0e6))));
    const f64 into = within - static_cast<f64>(h) * 3600.0;
    // The periods' sums reduced first, so a century of drift stays exact in f64.
    x = std::fmod(cycles * std::fmod(prefix_[u64{hours_} * 2], period), period) +
        prefix_[u64{h} * 2] + static_cast<f64>(v.x) * into;
    z = std::fmod(cycles * std::fmod(prefix_[u64{hours_} * 2 + 1], period), period) +
        prefix_[u64{h} * 2 + 1] + static_cast<f64>(v.y) * into;
  }
  x -= std::floor(x / period) * period;
  z -= std::floor(z / period) * period;
  return Vec2{static_cast<f32>(x), static_cast<f32>(z)};
}

// ---- water fog, and the ground under each place (R466) ------------------------------------------

f32 fog_extinction_per_m(f32 water_g_m3, f32 droplet_um) noexcept {
  if (!(water_g_m3 > 0.0f) || !(droplet_um > 0.0f)) return 0.0f;
  return 3.0f * water_g_m3 / droplet_um;
}

f32 layer_extinction(f32 sigma0, f32 height_m, f32 over_m) noexcept {
  return sigma0 * std::exp(-std::max(over_m, 0.0f) / height_m);
}

namespace {
// The layer's density integrated over height, from its top to `h` over it.
f32 layer_integral(f32 h, f32 height_m) noexcept {
  return h <= 0.0f ? h : height_m * (1.0f - std::exp(-h / height_m));
}
}  // namespace

f32 layer_optical_depth(f32 sigma0, f32 height_m, f32 top_m, f32 dy, f32 a, f32 b) noexcept {
  if (b <= a || sigma0 <= 0.0f) return 0.0f;
  const f32 ha = a * dy - top_m;
  const f32 hb = b * dy - top_m;
  // A ray that climbs less than a hundredth of the scale height: the density halfway, since the
  // difference of the integrals over so small a rise is their rounding.
  if (std::fabs(hb - ha) < 0.01f * height_m)
    return layer_extinction(sigma0, height_m, 0.5f * (ha + hb)) * (b - a);
  return sigma0 * (layer_integral(hb, height_m) - layer_integral(ha, height_m)) / dy;
}

f32 fog_phase(f32 mu, f32 g, f32 spread) noexcept {
  constexpr f32 k_sphere = 12.5663706f;  // 4 pi
  const f32 g2 = g * g;
  const f32 lobe =
      (1.0f - g2) / (k_sphere * std::pow(std::max(1.0f + g2 - 2.0f * g * mu, 1.0e-4f), 1.5f));
  return lobe + (1.0f / k_sphere - lobe) * spread;
}

namespace {

// A ground whose height was asked already: `water_level_mm` asks it once for every body over a
// point, and the answer is the one float.
f64 held_height(const void* height, i64, i64) noexcept {
  return static_cast<f64>(*static_cast<const f32*>(height));
}

// The least of `in` within `reach` points either side of each, along one line of `n` points
// `stride` apart: a window's candidates kept in rising order, so each point is taken in and let go
// once whatever the reach.
void sliding_least(const f32* in, f32* out, u32 n, u32 stride, u32 reach, Vector<u32>& queue) {
  u32 head = 0;
  u32 tail = 0;
  u32 next = 0;
  for (u32 i = 0; i < n; ++i) {
    const u32 last = std::min(i + reach, n - 1);
    for (; next <= last; ++next) {
      const f32 v = in[usize{next} * stride];
      while (tail > head && in[usize{queue[tail - 1]} * stride] >= v)
        --tail;
      queue[tail++] = next;
    }
    while (queue[head] + reach < i)
      ++head;
    out[usize{i} * stride] = in[usize{queue[head]} * stride];
  }
}

// The mean of `in` within `reach` points either side of each, along one line; the window is cut at
// the line's ends.
void sliding_mean(const f32* in, f32* out, u32 n, u32 stride, u32 reach, Vector<f64>& prefix) {
  prefix[0] = 0.0;
  for (u32 i = 0; i < n; ++i)
    prefix[i + 1] = prefix[i] + static_cast<f64>(in[usize{i} * stride]);
  for (u32 i = 0; i < n; ++i) {
    const u32 lo = i > reach ? i - reach : 0u;
    const u32 hi = std::min(i + reach, n - 1);
    out[usize{i} * stride] =
        static_cast<f32>((prefix[hi + 1] - prefix[lo]) / static_cast<f64>(hi - lo + 1));
  }
}

}  // namespace

bool build_ground_map(const scene_gen::GroundProvider& ground, f32 extent_m, f32 reach_m,
                      GroundMap& out, std::string* error, const scene_gen::Exclusion* water) {
  out = GroundMap{};
  if (!(extent_m > 0.0f) || !(extent_m < 1.0e6f) || !(reach_m > 0.0f)) {
    if (error != nullptr) *error = "medium: a ground map needs a terrain's extent and a reach";
    return false;
  }
  // The world's lattice in whole millimetres, every point inside the terrain.
  const i64 half_mm = std::max(i64{1}, static_cast<i64>(static_cast<f64>(extent_m) * 1000.0));
  const i64 fit_mm = (2 * half_mm + i64{k_ground_map_cells} - 1) / i64{k_ground_map_cells};
  const i64 finest_mm = static_cast<i64>(k_ground_map_min_cell_m * 1000.0f);
  const i64 cell_mm = std::min(std::max(fit_mm, finest_mm), half_mm);
  const i64 half = half_mm / cell_mm;
  const u32 side = static_cast<u32>(2 * half + 1);
  const u32 count = side * side;
  Vector<f32> heights(count, 0.0f);
  ground.grid(scene_gen::ring_lattice(cell_mm), static_cast<i32>(-half), static_cast<i32>(-half),
              side, side, std::span<f32>(heights.data(), heights.size()));
  // Over a body's water a place stands on the surface, before the low ground is looked for: a
  // lake's shore pools to the lake and not to its bed. The bodies are held against the grid's own
  // heights, so no point of the terrain is evaluated a second time: a provider's grid is its
  // `height` at the lattice's points, and `surface_mm` the same height, to the bit (scene_gen.h).
  if (water != nullptr && water->body_count() != 0) {
    for (u32 j = 0; j < side; ++j) {
      const i64 z_mm = (i64{j} - half) * cell_mm;
      for (u32 i = 0; i < side; ++i) {
        const i64 x_mm = (i64{i} - half) * cell_mm;
        f32& h = heights[j * side + i];
        const scene_gen::Ground surface{&held_height, nullptr, &h, nullptr};
        f64 level = 0.0;
        if (!water->water_level_mm(surface, x_mm, z_mm, level)) continue;
        h = std::max(h, static_cast<f32>(level));
      }
    }
  }
  f32 least = heights[0];
  for (const f32 h : heights) {
    if (!std::isfinite(h)) {
      if (error != nullptr) *error = "medium: the terrain has a height that is no number";
      return false;
    }
    least = std::min(least, h);
  }
  out.cell_m = static_cast<f64>(cell_mm) / 1000.0;
  out.first_x = -static_cast<f64>(half) * out.cell_m;
  out.first_z = out.first_x;
  out.base_y = static_cast<f64>(least);
  out.side = side;
  // The least within the reach, along x and then along z, and then its mean over half the reach. A
  // point averaged stands within half the reach of the place, whose own height is therefore in its
  // window: no mean is over the ground.
  const f64 reach_cells = std::round(static_cast<f64>(reach_m) / out.cell_m);
  const u32 reach = static_cast<u32>(std::clamp(reach_cells, 1.0, 2.0 * k_ground_map_cells));
  Vector<f32> least_x(count, 0.0f);
  Vector<f32> low(count, 0.0f);
  Vector<u32> queue;
  queue.resize(side);
  Vector<f64> prefix(side + 1, 0.0);
  for (u32 j = 0; j < side; ++j)
    sliding_least(heights.data() + usize{j} * side, least_x.data() + usize{j} * side, side, 1,
                  reach, queue);
  for (u32 i = 0; i < side; ++i)
    sliding_least(least_x.data() + i, low.data() + i, side, side, reach, queue);
  for (u32 j = 0; j < side; ++j)
    sliding_mean(low.data() + usize{j} * side, least_x.data() + usize{j} * side, side, 1, reach / 2,
                 prefix);
  for (u32 i = 0; i < side; ++i)
    sliding_mean(least_x.data() + i, low.data() + i, side, side, reach / 2, prefix);
  out.points.resize(count);
  for (u32 k = 0; k < count; ++k) {
    const f32 h = heights[k] - least;
    out.points[k] = Vec2{h, std::min(low[k] - least, h)};
  }
  return true;
}

bool scene_ground_map(const renderer::SceneData& scene, const scene_gen::GroundProvider& ground,
                      f32 reach_m, GroundMap& out, std::string* error) {
  out = GroundMap{};
  Vector<scene::WaterBody> bodies;
  for (const renderer::SceneMeshInfo& info : scene.mesh_info) {
    if (info.water.has_value() && !info.water->channel) bodies.push_back(info.water->body);
  }
  scene_gen::Exclusion water;
  if (!water.build({}, std::span<const scene::WaterBody>(bodies.data(), bodies.size()), {}, error))
    return false;
  return build_ground_map(ground, scene.terrain.extent, reach_m, out, error, &water);
}

f64 ground_reference(const GroundMap& map, f64 x, f64 z, f32 pool) noexcept {
  if (map.side < 2) return map.base_y;
  const f64 last = static_cast<f64>(map.side - 1);
  const f32 cx = static_cast<f32>(std::clamp((x - map.first_x) / map.cell_m, 0.0, last));
  const f32 cz = static_cast<f32>(std::clamp((z - map.first_z) / map.cell_m, 0.0, last));
  const u32 x0 = static_cast<u32>(cx);
  const u32 z0 = static_cast<u32>(cz);
  const u32 x1 = std::min(x0 + 1, map.side - 1);
  const u32 z1 = std::min(z0 + 1, map.side - 1);
  const f32 tx = cx - static_cast<f32>(x0);
  const f32 tz = cz - static_cast<f32>(z0);
  const auto at = [&](u32 i, u32 j) {
    const Vec2& p = map.points[usize{j} * map.side + i];
    return p.x + (p.y - p.x) * pool;
  };
  const f32 a = at(x0, z0) + (at(x1, z0) - at(x0, z0)) * tx;
  const f32 b = at(x0, z1) + (at(x1, z1) - at(x0, z1)) * tx;
  return map.base_y + static_cast<f64>(a + (b - a) * tz);
}

u32 fog_noise_cells(f32 noise_m) noexcept {
  const f32 cells = std::round(k_fog_period_m / std::max(noise_m, 1.0f));
  return static_cast<u32>(std::max(cells, 1.0f));
}

f32 fog_factor(f32 qx, f32 qy, f32 qz, f32 strength, u32 period_cells, u32 seed) noexcept {
  if (strength <= 0.0f) return 1.0f;
  const i32 period = static_cast<i32>(period_cells);
  const f32 n =
      0.65f * value_noise(qx, qy, qz, period, seed) +
      0.35f * value_noise(2.0f * qx, 2.0f * qy, 2.0f * qz, 2 * period, seed + 1u);
  return 1.0f + strength * (2.0f * n - 1.0f);
}

void FogDrift::build(const gfx::WindDesc& wind, const terrain::DuneField* field) {
  prefix_.clear();
  step_s_ = 0.0;
  has_record_ = false;
  if (wind.kind == gfx::WindKind::none) {
    if (field == nullptr) return;
    record_.build(field);
    has_record_ = true;
    return;
  }
  // A steady wind is a track of one step. A track's step is a quarter of an hour, its velocity the
  // one halfway through it.
  u32 steps = 1;
  step_s_ = gfx::k_wind_hour_s;
  if (wind.kind == gfx::WindKind::track) {
    const f64 period_h = std::max(wind.period_h, 1.0e-6);
    steps = static_cast<u32>(std::clamp(std::ceil(period_h * 4.0), 1.0, 16384.0));
    step_s_ = period_h * gfx::k_wind_hour_s / static_cast<f64>(steps);
  }
  prefix_.resize((usize{steps} + 1) * 2);
  f64 x = 0.0, z = 0.0;
  for (u32 s = 0; s < steps; ++s) {
    prefix_[usize{s} * 2] = x;
    prefix_[usize{s} * 2 + 1] = z;
    const gfx::WindSample now =
        wind.kind == gfx::WindKind::climate
            ? gfx::WindSample{wind.climate.mean_m_s, gfx::wind_unit(wind.climate.to_deg)}
            : gfx::wind_at(wind, (static_cast<f64>(s) + 0.5) * step_s_);
    x += now.speed_m_s * static_cast<f64>(now.to.x) * step_s_;
    z += now.speed_m_s * static_cast<f64>(now.to.y) * step_s_;
  }
  prefix_[usize{steps} * 2] = x;
  prefix_[usize{steps} * 2 + 1] = z;
}

Vec2 FogDrift::offset_m(f64 time_s) const noexcept {
  if (has_record_) {
    // Half the drift aloft, whose period is twice this one's.
    const Vec2 aloft = record_.offset_m(time_s);
    return Vec2{aloft.x / k_cloud_speed_factor, aloft.y / k_cloud_speed_factor};
  }
  if (prefix_.size() < 4) return Vec2{};
  const f64 wrap_m = static_cast<f64>(k_fog_period_m);
  const u32 steps = static_cast<u32>(prefix_.size() / 2 - 1);
  const f64 span = static_cast<f64>(steps) * step_s_;
  const f64 cycles = std::floor(time_s / span);
  const f64 within_s = time_s - cycles * span;
  const u32 s = std::min(static_cast<u32>(std::max(within_s, 0.0) / step_s_), steps - 1);
  const f64 t = within_s / step_s_ - static_cast<f64>(s);
  const auto along = [&](u32 axis) {
    const f64 from = prefix_[usize{s} * 2 + axis];
    const f64 to = prefix_[(usize{s} + 1) * 2 + axis];
    // The periods' sums reduced first, as the clouds' are.
    const f64 total = std::fmod(prefix_[usize{steps} * 2 + axis], wrap_m);
    const f64 m = std::fmod(cycles * total, wrap_m) + from + (to - from) * t;
    return static_cast<f32>(m - std::floor(m / wrap_m) * wrap_m);
  };
  return Vec2{along(0), along(1)};
}

MediumFog medium_fog(const MediumDesc& desc, const GroundMap& map, u64 ground, const WorldPos& eye,
                     Vec2 drift) noexcept {
  MediumFog f{};
  const f32 sigma =
      desc.fog ? fog_extinction_per_m(desc.fog_water_g_m3, desc.fog_droplet_um) : 0.0f;
  f.fog = Vec4{sigma, desc.fog_height_m, desc.fog_depth_m, desc.fog_pool};
  f.light = Vec4{desc.fog_albedo, desc.fog_phase_g, 0.0f, 0.0f};
  // The noise's coordinate at the eye, reduced to its period in f64 (ADR-0053).
  const u32 cells = fog_noise_cells(desc.fog_noise_m);
  const f64 wrap_m = static_cast<f64>(k_fog_period_m);
  const f64 per_m = static_cast<f64>(cells) / wrap_m;
  f64 ox = eye.x - static_cast<f64>(drift.x);
  f64 oz = eye.z - static_cast<f64>(drift.y);
  ox -= std::floor(ox / wrap_m) * wrap_m;
  oz -= std::floor(oz / wrap_m) * wrap_m;
  f.noise = Vec4{static_cast<f32>(ox * per_m), static_cast<f32>(eye.y * per_m),
                 static_cast<f32>(oz * per_m), desc.fog_noise};
  const bool mapped = map.side >= 2;
  f.dust = Vec4{desc.dust_follows && mapped ? 1.0f : 0.0f, desc.dust_pool, static_cast<f32>(per_m),
                0.0f};
  f.map = Vec4{static_cast<f32>(map.first_x - eye.x), static_cast<f32>(map.first_z - eye.z),
               mapped ? static_cast<f32>(1.0 / map.cell_m) : 0.0f,
               static_cast<f32>(map.base_y - eye.y)};
  f.ids[0] = mapped ? map.side : 0u;
  f.ids[1] = cells;
  f.ids[2] = desc.fog_seed;
  f.ground = mapped ? ground : 0u;
  return f;
}

// ---- fire (R85) ---------------------------------------------------------------------------------

f32 flame_emission_per_m(f32 intensity, f32 radius_m, f32 height_m) noexcept {
  const f32 area = k_flame_fill * 2.0f * radius_m * height_m;
  const f32 path = k_flame_fill * 2.0f * radius_m;
  if (!(area > 0.0f) || !(path > 0.0f) || !(intensity > 0.0f)) return 0.0f;
  return k_flame_brightness * intensity / area / path;
}

f32 flame_puff_hz(f32 radius_m) noexcept {
  if (!(radius_m > 0.0f)) return 0.0f;
  return k_flame_puff_hz_m / std::sqrt(2.0f * radius_m);
}

f32 flame_rise_m_s(f32 radius_m) noexcept {
  // One feature a diameter tall passes a point once a puff.
  return flame_puff_hz(radius_m) * 2.0f * radius_m;
}

f32 flame_top(f32 radius_m, f32 height_m) noexcept {
  if (!(radius_m > 0.0f) || !(height_m > 0.0f)) return k_flame_top_min;
  // Heskestad: Q^(2/5) = (L + b D) / a; McCaffrey's intermittent region ends at 0.2 of it.
  const f32 q25 = (height_m + k_flame_heskestad_b * 2.0f * radius_m) / k_flame_heskestad_a;
  const f32 top = k_flame_intermittent_end * q25 / height_m;
  return std::min(std::max(top, k_flame_top_min), k_flame_top_max);
}

f32 fire_march_weight(f64 distance_m, f32 radius_m) noexcept {
  const f64 far = static_cast<f64>(k_fire_march_widths) * 2.0 * 1.6 * static_cast<f64>(radius_m);
  const f64 near = far * (1.0 - static_cast<f64>(k_fire_march_blend));
  if (distance_m <= near) return 1.0f;
  if (distance_m >= far) return 0.0f;
  const f64 u = (far - distance_m) / (far - near);
  return static_cast<f32>(u * u * (3.0 - 2.0 * u));
}

MediumFire medium_fire(const renderer::FrameFire& fire, const WorldPos& eye, const MediumWind& wind,
                       f64 time_s) noexcept {
  MediumFire out;
  out.base = Vec4{relative(fire.base, eye), fire.radius_m};
  const f32 cell = k_flame_cell * fire.radius_m;
  const f32 cell_up = k_flame_cell_up * fire.radius_m;
  // The noise's rise in cells (its cells up), reduced to its lattice's period in f64 (the clock is
  // years in).
  const f64 cells = cell_up > 0.0f ? time_s * static_cast<f64>(flame_rise_m_s(fire.radius_m)) /
                                         static_cast<f64>(cell_up)
                                   : 0.0;
  const f64 period = static_cast<f64>(k_flame_noise_period);
  const f64 rise = cells - std::floor(cells / period) * period;
  out.flame = Vec4{fire.height_m, k_flame_absorption_per_m, static_cast<f32>(rise), cell};
  // The share the apply marches, by the eye's distance from the flame's base.
  const DVec3 d = fire.base - eye;
  const f32 march = fire_march_weight(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z), fire.radius_m);
  // The flame burns at the light's mean intensity: the light flickers, the flame's own noise moves.
  const f32 e = flame_emission_per_m(fire.base_intensity, fire.radius_m, fire.height_m);
  out.emission = Vec4{fire.flame_color * e, march};
  const WorldPos light =
      fire.base + DVec3{0.0, static_cast<f64>(renderer::k_fire_light_height * fire.height_m), 0.0};
  out.light = Vec4{relative(light, eye), fire.reach_m};
  out.light_rgb = Vec4{fire.color * fire.intensity, flame_top(fire.radius_m, fire.height_m)};
  out.smoke = Vec4{k_smoke_extinction_per_m * fire.smoke_density, fire.smoke_rise_m_s,
                   fire.smoke_spread, k_smoke_fade_m};
  const Vec2 w = wind.direction * (wind.speed_mps * k_smoke_wind);
  out.wind = Vec4{w.x, k_smoke_start * fire.radius_m, w.y, cell_up};
  out.ids[0] = fire.seed;
  out.ids[1] = march > 0.0f ? 1u : 0u;
  return out;
}

namespace {

// Abramowitz & Stegun 7.1.26 (|error| < 1.5e-7), the shader's `erf_approx`.
f32 erf_approx(f32 x) noexcept {
  const f32 s = x < 0.0f ? -1.0f : 1.0f;
  const f32 a = std::fabs(x);
  const f32 t = 1.0f / (1.0f + 0.3275911f * a);
  const f32 y =
      1.0f - (((((1.061405429f * t - 1.453152027f) * t) + 1.421413741f) * t - 0.284496736f) * t +
              0.254829592f) *
                 t * std::exp(-a * a);
  return s * y;
}

}  // namespace

f32 smoke_cell(const MediumFire& f, const Vec3& dir, f32 t0, f32 t1, const Vec3& at,
               f32 width) noexcept {
  if (f.smoke.x <= 0.0f || !(t1 > t0)) return 0.0f;
  const Vec3 top{f.base.x, f.base.y + f.flame.x, f.base.z};
  const f32 s = at.y - top.y;
  if (s < -0.5f * f.flame.x) return 0.0f;
  const f32 rise = std::max(f.smoke.y, 0.05f);
  const f32 rs = std::max(s, 0.0f);
  const f32 slope_x = f.wind.x / rise;
  const f32 slope_z = f.wind.z / rise;
  const f32 path = rs * std::sqrt(1.0f + slope_x * slope_x + slope_z * slope_z);
  const f32 r0 = f.wind.y;
  const f32 sigma = r0 + f.smoke.z * path;
  const f32 sigma2 = sigma * sigma + 0.25f * width * width;
  // The offset from the column's centre along the ray, a t + b: the centre leans downwind above the
  // top and stands over it below.
  f32 ax = dir.x, az = dir.z, bx = -top.x, bz = -top.z;
  if (s > 0.0f) {
    ax -= slope_x * dir.y;
    az -= slope_z * dir.y;
    bx += slope_x * top.y;
    bz += slope_z * top.y;
  }
  const f32 aa = ax * ax + az * az;
  const f32 ab = ax * bx + az * bz;
  const f32 bb = bx * bx + bz * bz;
  f32 mean = 0.0f;
  if (aa < 1.0e-8f) {
    if (bb / sigma2 > 18.0f) return 0.0f;
    mean = std::exp(-0.5f * bb / sigma2);
  } else {
    const f32 tc = -ab / aa;
    const f32 d2 = std::max(bb - ab * ab / aa, 0.0f);
    if (d2 / sigma2 > 18.0f) return 0.0f;
    const f32 k = std::sqrt(aa / (2.0f * sigma2));
    const f32 span = erf_approx((t1 - tc) * k) - erf_approx((t0 - tc) * k);
    mean = std::exp(-0.5f * d2 / sigma2) * 0.886226925f * span / (k * (t1 - t0));
  }
  const f32 fade = std::exp(-path / f.smoke.w);
  const f32 a = -0.5f * f.flame.x;
  const f32 u = std::clamp((s - a) / (0.0f - a), 0.0f, 1.0f);
  const f32 rise_in = u * u * (3.0f - 2.0f * u);
  return f.smoke.x * (r0 * r0 / sigma2) * fade * rise_in * mean;
}

namespace {

// medium.slang's `fire_noise`: value noise whose lattice wraps at `period` cells on y only.
f32 fire_noise(f32 x, f32 y, f32 z, i32 period, u32 seed) noexcept {
  const f32 fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
  const i32 ix = static_cast<i32>(fx), iy = static_cast<i32>(fy), iz = static_cast<i32>(fz);
  f32 tx = x - fx, ty = y - fy, tz = z - fz;
  tx = tx * tx * (3.0f - 2.0f * tx);
  ty = ty * ty * (3.0f - 2.0f * ty);
  tz = tz * tz * (3.0f - 2.0f * tz);
  f32 c[8];
  for (u32 k = 0; k < 8; ++k) {
    c[k] = unit(cloud_hash(ix + static_cast<i32>(k & 1u),
                           wrap(iy + static_cast<i32>((k >> 1) & 1u), period),
                           iz + static_cast<i32>(k >> 2), seed));
  }
  const f32 x00 = c[0] + (c[1] - c[0]) * tx, x10 = c[2] + (c[3] - c[2]) * tx;
  const f32 x01 = c[4] + (c[5] - c[4]) * tx, x11 = c[6] + (c[7] - c[6]) * tx;
  const f32 y0 = x00 + (x10 - x00) * ty, y1 = x01 + (x11 - x01) * ty;
  return y0 + (y1 - y0) * tz;
}

}  // namespace

f32 flame_density(const MediumFire& f, const Vec3& x) noexcept {
  const f32 dx = x.x - f.base.x, dy = x.y - f.base.y, dz = x.z - f.base.z;
  const f32 height = f.flame.x;
  const f32 h = dy / height;
  const f32 top = f.light_rgb.w;
  if (h < -0.05f || h > top) return 0.0f;
  const f32 radius = f.base.w;
  const f32 reach = 1.6f * radius;  // `k_flame_reach` in the shader
  if (dx * dx + dz * dz > reach * reach) return 0.0f;
  const f32 cell = f.flame.w;
  const i32 period = static_cast<i32>(k_flame_noise_period);
  const f32 qx = dx / cell, qy = dy / f.wind.w - f.flame.z, qz = dz / cell;
  const u32 seed = f.ids[0];
  const f32 n = 0.65f * fire_noise(qx, qy, qz, period, seed) +
                0.35f * fire_noise(2.0f * qx, 2.0f * qy, 2.0f * qz, 2 * period, seed + 1u);
  const f32 sway_scale = 1.1f * radius * saturate(h);
  const f32 sx =
      (fire_noise(qx * 0.35f, qy * 0.35f, qz * 0.35f, period, seed + 2u) - 0.5f) * sway_scale;
  const f32 sz =
      (fire_noise(qx * 0.35f, qy * 0.35f, qz * 0.35f, period, seed + 3u) - 0.5f) * sway_scale;
  const f32 r = std::sqrt((dx - sx) * (dx - sx) + (dz - sz) * (dz - sz)) / radius;
  const f32 envelope = (0.75f + 0.25f * smoothstep(0.0f, 0.2f, h)) *
                       std::pow(saturate(k_flame_envelope_end - h), 0.8f);
  const f32 shape = envelope - r + (n - 0.5f) * (0.35f + 0.9f * saturate(h));
  return saturate(shape * 1.6f) * smoothstep(-0.05f, 0.03f, h) *
         (1.0f - smoothstep(k_flame_envelope_end, top, h));
}

f32 smoke_density(const MediumFire& f, const Vec3& x) noexcept {
  if (f.smoke.x <= 0.0f) return 0.0f;
  const Vec3 top{f.base.x, f.base.y + f.flame.x, f.base.z};
  const f32 s = x.y - top.y;
  if (s < -0.5f * f.flame.x) return 0.0f;
  const f32 rise = std::max(f.smoke.y, 0.05f);
  const f32 rs = std::max(s, 0.0f);
  const f32 slope_x = f.wind.x / rise;
  const f32 slope_z = f.wind.z / rise;
  const f32 cx = top.x + slope_x * rs;
  const f32 cz = top.z + slope_z * rs;
  const f32 path = rs * std::sqrt(1.0f + slope_x * slope_x + slope_z * slope_z);
  const f32 r0 = f.wind.y;
  const f32 sigma = r0 + f.smoke.z * path;
  const f32 ox = x.x - cx;
  const f32 oz = x.z - cz;
  const f32 across = (ox * ox + oz * oz) / (sigma * sigma);
  if (across > 18.0f) return 0.0f;
  const f32 fade = std::exp(-path / f.smoke.w);
  const f32 a = -0.5f * f.flame.x;
  const f32 u = std::clamp((s - a) / (0.0f - a), 0.0f, 1.0f);
  const f32 rise_in = u * u * (3.0f - 2.0f * u);
  return f.smoke.x * (r0 / sigma) * (r0 / sigma) * fade * rise_in * std::exp(-0.5f * across);
}

struct MediumPass::Pipelines {
  gfx::ComputePipeline fill;
  gfx::ComputePipeline integrate;
  gfx::ComputePipeline apply;
  gfx::ComputePipeline cloud_shadow;
  gfx::ComputePipeline cloud_march;
  // The pass bodies' push blocks, one per view: the graph records them after `record` returns.
  u64 push[renderer::k_max_views] = {};
};

// The shafts under traced shadows (R465): the volume's two passes, the fill that reads it, and what
// they keep. `create` makes the pipelines and the cells, the first frame that draws them the
// per-slot blocks and the tiles.
struct MediumPass::Shafts {
  SunVolumeDesc desc;
  gfx::ComputePipeline tiles;
  gfx::ComputePipeline trace;
  gfx::ComputePipeline fill;
  gfx::BufferResource cells;            // two words for every 32 cells: blocked, known
  gfx::BufferResource farthest;         // every view's tiles
  Vector<gfx::BufferResource> params_;  // per frame slot: one SunVolumeParams
  SunVolumeState state;
  u64 block = 0;  // this frame's block, which the pass bodies push
  struct FillPush {
    u64 params = 0;
    u64 volume = 0;
  };
  FillPush fill_push[renderer::k_max_views];
};

MediumPass::MediumPass() noexcept = default;
MediumPass::~MediumPass() { destroy(); }

bool MediumPass::create(const gfx::Device& device, renderer::SceneRenderer& renderer,
                        const renderer::SceneData& scene, const MediumDesc& desc,
                        const MediumOptions& options, std::string* error) {
  destroy();
  device_ = &device;
  desc_ = desc;
  options_ = options;
  if (options_.froxels_x == 0) options_.froxels_x = static_cast<u32>(froxels_x.get());
  if (options_.froxels_y == 0) options_.froxels_y = static_cast<u32>(froxels_y.get());
  if (options_.froxels_z == 0) options_.froxels_z = static_cast<u32>(froxels_z.get());
  if (options_.near_m <= 0.0f) options_.near_m = static_cast<f32>(froxel_near.get());
  if (options_.far_m <= 0.0f) options_.far_m = static_cast<f32>(froxel_far.get());
  if (options_.far_m <= options_.near_m * 2.0f) options_.far_m = options_.near_m * 2.0f;
  if (!fire_near_light.get()) options_.near_fire_light = false;
  // The sources this pass draws: the block's, or the one the debug view asks for alone.
  sources_ = 0;
  if (desc_.dust) sources_ |= k_source_dust;
  // The plumes need the dunes' crest lines: a scene whose ground is not the dune field has none.
  switch (options_.debug) {
    case MediumDebug::dust: sources_ &= k_source_dust; break;
    case MediumDebug::plumes: sources_ &= k_source_plumes; break;
    case MediumDebug::clouds: sources_ &= k_source_clouds; break;
    case MediumDebug::fire: sources_ = 0; break;
    case MediumDebug::none: break;
  }
  // The frame's fires (R85): whatever the renderer hands each frame, none at all costs nothing.
  if (options_.fires &&
      (options_.debug == MediumDebug::none || options_.debug == MediumDebug::fire))
    sources_ |= k_source_fire;
  // The ground the dust lies on and the wind that lifts it: the scene's terrain, through the same
  // provider the renderer drew it with (and the dunes' own field behind it, for the wind record).
  if (scene.terrain.enabled) {
    ground_ = std::make_unique<renderer::TerrainSampler>(scene.terrain);
    if (ground_->ok()) {
      field_ = terrain::dune_field(ground_->provider());
    } else {
      ground_.reset();
    }
  }
  if (desc_.clouds &&
      (options_.debug == MediumDebug::none || options_.debug == MediumDebug::clouds)) {
    sources_ |= k_source_clouds;
    drift_.build(field_);
  }
  if (desc_.plumes && field_ != nullptr) {
    plumes_ = std::make_unique<PlumeCache>();
    if (options_.debug == MediumDebug::none || options_.debug == MediumDebug::plumes)
      sources_ |= k_source_plumes;
  }
  // The water fog, and a dust that lies on the ground under each place (R466, volumetrics.md "Water
  // fog"): the ground map, the noise's drift and the shader that reads them, for a scene that asks
  // for one of the two and for no other.
  if (desc_.fog && options_.debug == MediumDebug::none) sources_ |= k_source_fog;
  const bool follows =
      desc_.dust_follows && ground_ != nullptr && (sources_ & k_source_dust) != 0;
  fogged_ = (sources_ & k_source_fog) != 0 || follows;
  if (fogged_) {
    fog_drift_.build(scene.wind, field_);
    if (ground_ != nullptr &&
        (!scene_ground_map(scene, ground_->provider(), desc_.pool_reach_m, ground_map_, error) ||
         !gfx::upload_buffer(device, ground_map_.points.data(),
                             u64{ground_map_.points.size()} * sizeof(Vec2), k_address,
                             ground_buffer_, error))) {
      destroy();
      return false;
    }
  }
  gfx::ShaderLibrary& shaders = renderer.shaders();
  shaders.add_embedded("medium", shaders::k_medium_spirv, shaders::k_medium_spirv_size);
  if (fogged_) {
    shaders.add_embedded("medium_fog", shaders::k_medium_fog_spirv,
                         shaders::k_medium_fog_spirv_size);
  }
  const gfx::Shader* shader = shaders.get("medium", error);
  // The module the fill and the apply come from: the medium's own, or the one with the fog in it.
  const gfx::Shader* filling = shader;
  if (shader != nullptr && fogged_) filling = shaders.get("medium_fog", error);
  if (shader == nullptr || filling == nullptr) {
    destroy();
    return false;
  }
  pipelines_ = std::make_unique<Pipelines>();
  const gfx::DescriptorSetLayoutHandle set_layout = renderer.scene().bindless().layout();
  const std::span<const gfx::DescriptorSetLayoutHandle> sets(&set_layout, 1);
  if (!gfx::create_compute_pipeline(device, filling->module, "froxel_fill_main", sets, sizeof(u64),
                                    pipelines_->fill, error) ||
      !gfx::create_compute_pipeline(device, shader->module, "froxel_integrate_main", sets,
                                    sizeof(u64), pipelines_->integrate, error) ||
      !gfx::create_compute_pipeline(device, filling->module, "medium_apply_main", sets, sizeof(u64),
                                    pipelines_->apply, error) ||
      !gfx::create_compute_pipeline(device, shader->module, "cloud_shadow_main", sets, sizeof(u64),
                                    pipelines_->cloud_shadow, error) ||
      !gfx::create_compute_pipeline(device, shader->module, "cloud_march_main", sets, sizeof(u64),
                                    pipelines_->cloud_march, error)) {
    destroy();
    return false;
  }
  if (shafts_on.get()) options_.shafts = true;
  if (options_.shafts && device.features().ray_query && device.features().acceleration_structure) {
    if (options_.shaft_cell_m <= 0.0f) options_.shaft_cell_m = static_cast<f32>(shafts_cell.get());
    if (options_.shaft_cells == 0) options_.shaft_cells = static_cast<u32>(shafts_cells.get());
    if (options_.shaft_levels == 0) options_.shaft_levels = static_cast<u32>(shafts_levels.get());
    if (options_.shaft_refresh == 0) {
      options_.shaft_refresh = static_cast<u32>(shafts_refresh.get());
    }
    shafts_ = std::make_unique<Shafts>();
    shafts_->desc = sun_volume_desc(options_.shaft_cell_m, options_.shaft_cells,
                                    options_.shaft_levels, options_.shaft_refresh);
    const gfx::Shader* trace = nullptr;
    const gfx::Shader* fill = nullptr;
    shaders.add_embedded("sun_volume_trace", shaders::k_sun_volume_trace_spirv,
                         shaders::k_sun_volume_trace_spirv_size);
    // The fill with the volume, and with the water fog where this pass draws one (R466).
    const char* fill_name = fogged_ ? "medium_fog_shafts" : "medium_shafts";
    if (fogged_) {
      shaders.add_embedded(fill_name, shaders::k_medium_fog_shafts_spirv,
                           shaders::k_medium_fog_shafts_spirv_size);
    } else {
      shaders.add_embedded(fill_name, shaders::k_medium_shafts_spirv,
                           shaders::k_medium_shafts_spirv_size);
    }
    trace = shaders.get("sun_volume_trace", error);
    if (trace != nullptr) fill = shaders.get(fill_name, error);
    if (trace == nullptr || fill == nullptr ||
        !gfx::create_compute_pipeline(device, trace->module, "sun_volume_tiles_main", sets,
                                      sizeof(u64), shafts_->tiles, error) ||
        !gfx::create_compute_pipeline(device, trace->module, "sun_volume_trace_main", sets,
                                      sizeof(u64), shafts_->trace, error) ||
        !gfx::create_compute_pipeline(device, fill->module, "froxel_fill_main", sets,
                                      sizeof(Shafts::FillPush), shafts_->fill, error) ||
        !gfx::create_buffer(device, sun_volume_bytes(shafts_->desc), k_address, false,
                            shafts_->cells, error)) {
      destroy();
      return false;
    }
  }
  if (!renderer.add_frame_pass(renderer::FramePassStage::AfterResolve, &MediumPass::record_thunk,
                               this, "medium", error)) {
    destroy();
    return false;
  }
  renderer_ = &renderer;
  stats_ = MediumStats{};
  stats_.froxels_x = options_.froxels_x;
  stats_.froxels_y = options_.froxels_y;
  stats_.froxels_z = options_.froxels_z;
  stats_.near_m = options_.near_m;
  stats_.far_m = options_.far_m;
  stats_.fog_shader = fogged_;
  return true;
}

void MediumPass::destroy() noexcept {
  if (renderer_ != nullptr) {
    renderer_->remove_frame_pass(&MediumPass::record_thunk, this);  // waits for the device
    renderer_ = nullptr;
  }
  if (device_ != nullptr) {
    if (pipelines_ != nullptr) {
      gfx::destroy_compute_pipeline(*device_, pipelines_->fill);
      gfx::destroy_compute_pipeline(*device_, pipelines_->integrate);
      gfx::destroy_compute_pipeline(*device_, pipelines_->apply);
      gfx::destroy_compute_pipeline(*device_, pipelines_->cloud_shadow);
      gfx::destroy_compute_pipeline(*device_, pipelines_->cloud_march);
    }
    for (gfx::BufferResource& b : params_)
      gfx::destroy_buffer(*device_, b);
    for (gfx::BufferResource& b : fire_buffers_)
      gfx::destroy_buffer(*device_, b);
    for (gfx::BufferResource& b : fog_buffers_)
      gfx::destroy_buffer(*device_, b);
    if (ground_buffer_.buffer.valid()) gfx::destroy_buffer(*device_, ground_buffer_);
    if (froxels_.buffer.valid()) gfx::destroy_buffer(*device_, froxels_);
    if (clouds_.buffer.valid()) gfx::destroy_buffer(*device_, clouds_);
    if (cloud_shadow_.buffer.valid()) gfx::destroy_buffer(*device_, cloud_shadow_);
    if (plumes_ != nullptr) {
      for (gfx::BufferResource& b : plumes_->segment_buffers)
        gfx::destroy_buffer(*device_, b);
      for (gfx::BufferResource& b : plumes_->cell_buffers)
        gfx::destroy_buffer(*device_, b);
    }
    if (shafts_ != nullptr) {
      gfx::destroy_compute_pipeline(*device_, shafts_->tiles);
      gfx::destroy_compute_pipeline(*device_, shafts_->trace);
      gfx::destroy_compute_pipeline(*device_, shafts_->fill);
      if (shafts_->cells.buffer.valid()) gfx::destroy_buffer(*device_, shafts_->cells);
      if (shafts_->farthest.buffer.valid()) gfx::destroy_buffer(*device_, shafts_->farthest);
      for (gfx::BufferResource& b : shafts_->params_)
        gfx::destroy_buffer(*device_, b);
    }
  }
  shafts_.reset();
  plumes_.reset();
  pipelines_.reset();
  params_.clear();
  fire_buffers_.clear();
  fog_buffers_.clear();
  ground_buffer_ = gfx::BufferResource{};
  ground_map_ = GroundMap{};
  fog_drift_ = FogDrift{};
  fogged_ = false;
  froxels_ = gfx::BufferResource{};
  clouds_ = gfx::BufferResource{};
  cloud_shadow_ = gfx::BufferResource{};
  cloud_w_ = cloud_h_ = 0;
  views_ = 0;
  ground_.reset();
  field_ = nullptr;
  device_ = nullptr;
}

bool MediumPass::record_thunk(const renderer::FramePassContext& context, void* user,
                              std::string* error) {
  return static_cast<MediumPass*>(user)->record(context, error);
}

// The crest plumes of the frame (volumetrics.md, "The crest plumes"): every crest line of every
// dune tile whose plumes can reach within `k_plume_radius_m` of the eye, at the hour's start, as
// brink segments in the frame's space; then binned into a grid of `k_plume_cells` cells a side
// centred on the eye, so a froxel visits only the plumes over its own cell. Into this slot's
// buffers.
u32 MediumPass::build_plumes(const renderer::FramePassContext& c, const MediumWind& wind,
                             Vec4& grid) {
  PlumeCache& cache = *plumes_;
  const WorldPos eye = c.eye_world;
  // The record's hour at the sky's clock (the weather follows the day; renderer.md "One world
  // clock, and the day's length"): the crest lines are the ones of that hour too, which a dune
  // time-lapse leaves a lapse's few metres behind the drawn brinks at most.
  const i64 hour = static_cast<i64>(std::floor(c.sky_time_s / 3600.0));
  const f64 longest = 3.0 * static_cast<f64>(k_plume_decay_s * std::max(wind.speed_mps, 0.0f));
  const f64 reach = static_cast<f64>(k_plume_radius_m) + longest;
  const f64 tile_m = static_cast<f64>(k_plume_tile_mm) / 1000.0;
  const i64 tx0 = static_cast<i64>(std::floor((eye.x - reach) / tile_m));
  const i64 tx1 = static_cast<i64>(std::floor((eye.x + reach) / tile_m));
  const i64 tz0 = static_cast<i64>(std::floor((eye.z - reach) / tile_m));
  const i64 tz1 = static_cast<i64>(std::floor((eye.z + reach) / tile_m));
  cache.segments.clear();
  u32 tiles = 0;
  const f32 radius2 = static_cast<f32>(reach * reach);
  for (i64 tz = tz0; tz <= tz1; ++tz) {
    for (i64 tx = tx0; tx <= tx1; ++tx) {
      const PlumeCache::Entry& entry = cache.at(*field_, tx, tz, hour);
      ++tiles;
      for (const terrain::CrestLine& crest : entry.crests) {
        PlumeSegment made[terrain::k_crest_points - 1];
        const u32 n = crest_plume_segments(crest, entry.wind, eye, desc_.plume_strength, made,
                                           terrain::k_crest_points - 1);
        for (u32 i = 0; i < n; ++i) {
          if (cache.segments.size() >= k_plume_max_segments) break;
          const Vec4& a = made[i].a;
          if (a.x * a.x + a.z * a.z > radius2) continue;
          cache.segments.push_back(made[i]);
        }
      }
    }
  }
  // The binning: each segment's footprint over the ground — its brink and the brink moved three
  // decay lengths downwind, widened by the spread there — counted into the cells it covers.
  const f32 half = 0.5f * static_cast<f32>(k_plume_cells) * k_plume_cell_m;
  grid = Vec4{-half, -half, k_plume_cell_m, static_cast<f32>(k_plume_cells)};
  const u32 cells = k_plume_cells * k_plume_cells;
  for (u32& n : cache.counts)
    n = 0;
  auto footprint = [&](const PlumeSegment& s, i32& c0x, i32& c0z, i32& c1x, i32& c1z) {
    const f32 run = 3.0f * s.b.w;
    const f32 widen = s.shape.z + s.shape.w * run;
    const f32 xs[4] = {s.a.x, s.b.x, s.a.x + s.shape.x * run, s.b.x + s.shape.x * run};
    const f32 zs[4] = {s.a.z, s.b.z, s.a.z + s.shape.y * run, s.b.z + s.shape.y * run};
    f32 lo_x = xs[0], hi_x = xs[0], lo_z = zs[0], hi_z = zs[0];
    for (u32 i = 1; i < 4; ++i) {
      lo_x = std::min(lo_x, xs[i]);
      hi_x = std::max(hi_x, xs[i]);
      lo_z = std::min(lo_z, zs[i]);
      hi_z = std::max(hi_z, zs[i]);
    }
    const i32 last = static_cast<i32>(k_plume_cells) - 1;
    c0x = std::clamp(static_cast<i32>(std::floor((lo_x - widen + half) / k_plume_cell_m)), 0, last);
    c1x = std::clamp(static_cast<i32>(std::floor((hi_x + widen + half) / k_plume_cell_m)), 0, last);
    c0z = std::clamp(static_cast<i32>(std::floor((lo_z - widen + half) / k_plume_cell_m)), 0, last);
    c1z = std::clamp(static_cast<i32>(std::floor((hi_z + widen + half) / k_plume_cell_m)), 0, last);
  };
  u32 kept = 0;
  u32 refs = 0;
  for (; kept < cache.segments.size(); ++kept) {
    i32 c0x, c0z, c1x, c1z;
    footprint(cache.segments[kept], c0x, c0z, c1x, c1z);
    const u32 adds = static_cast<u32>((c1x - c0x + 1) * (c1z - c0z + 1));
    if (refs + adds > k_plume_max_refs) break;
    refs += adds;
    for (i32 z = c0z; z <= c1z; ++z)
      for (i32 x = c0x; x <= c1x; ++x)
        ++cache.counts[static_cast<u32>(z) * k_plume_cells + static_cast<u32>(x)];
  }
  u32* out = static_cast<u32*>(cache.cell_buffers[c.slot].mapped);
  u32 running = cells + 1;
  for (u32 i = 0; i < cells; ++i) {
    out[i] = running;
    running += cache.counts[i];
    cache.counts[i] = out[i];  // now each cell's cursor
  }
  out[cells] = running;
  for (u32 s = 0; s < kept; ++s) {
    i32 c0x, c0z, c1x, c1z;
    footprint(cache.segments[s], c0x, c0z, c1x, c1z);
    for (i32 z = c0z; z <= c1z; ++z)
      for (i32 x = c0x; x <= c1x; ++x)
        out[cache.counts[static_cast<u32>(z) * k_plume_cells + static_cast<u32>(x)]++] = s;
  }
  if (kept > 0) {
    std::memcpy(cache.segment_buffers[c.slot].mapped, cache.segments.data(),
                sizeof(PlumeSegment) * kept);
  }
  stats_.plume_tiles = tiles;
  return kept;
}

// The frame's fires in the medium (volumetrics.md, "Fire"): every fire the renderer burnt this
// frame, in the eye's frame, into this slot's block, each with the share of its flame the apply
// marches (`fire_march_weight`). How many, and how many of them the apply marches.
u32 MediumPass::build_fires(const renderer::FramePassContext& c, const MediumWind& wind,
                            u32& near_count) {
  near_count = 0;
  if (c.fires == nullptr || c.fire_count == 0 || fire_buffers_.empty()) return 0;
  const u32 n = std::min(c.fire_count, renderer::k_max_fires);
  MediumFire* out = static_cast<MediumFire*>(fire_buffers_[c.slot].mapped);
  for (u32 i = 0; i < n; ++i) {
    out[i] = medium_fire(c.fires[i], c.eye_world, wind, c.world_time_s);
    near_count += out[i].ids[1];
  }
  return n;
}

// The first frame makes the per-slot blocks and the grids; a frame after it makes nothing, so the
// steady-state frame allocates nothing (renderer.md, "The frame loop allocates nothing").
bool MediumPass::ensure_buffers(const renderer::FramePassContext& context, std::string* error) {
  if (views_ == context.view_count && params_.size() == context.frames_in_flight) return true;
  for (gfx::BufferResource& b : params_)
    gfx::destroy_buffer(*device_, b);
  params_.clear();
  if (froxels_.buffer.valid()) gfx::destroy_buffer(*device_, froxels_);
  views_ = context.view_count;
  params_.resize(context.frames_in_flight);
  for (gfx::BufferResource& b : params_) {
    if (!gfx::create_buffer(*device_, u64{k_params_bytes} * views_, k_address, true, b, error))
      return false;
  }
  for (gfx::BufferResource& b : fire_buffers_)
    gfx::destroy_buffer(*device_, b);
  fire_buffers_.clear();
  if ((sources_ & k_source_fire) != 0) {
    fire_buffers_.resize(context.frames_in_flight);
    for (gfx::BufferResource& b : fire_buffers_) {
      if (!gfx::create_buffer(*device_, sizeof(MediumFire) * renderer::k_max_fires, k_address, true,
                              b, error))
        return false;
    }
  }
  if (fogged_) {
    for (gfx::BufferResource& b : fog_buffers_)
      gfx::destroy_buffer(*device_, b);
    fog_buffers_.clear();
    fog_buffers_.resize(context.frames_in_flight);
    for (gfx::BufferResource& b : fog_buffers_) {
      if (!gfx::create_buffer(*device_, sizeof(MediumFog), k_address, true, b, error)) return false;
    }
  }
  if (plumes_ != nullptr) {
    for (gfx::BufferResource& b : plumes_->segment_buffers)
      gfx::destroy_buffer(*device_, b);
    for (gfx::BufferResource& b : plumes_->cell_buffers)
      gfx::destroy_buffer(*device_, b);
    plumes_->segment_buffers.resize(context.frames_in_flight);
    plumes_->cell_buffers.resize(context.frames_in_flight);
    for (u32 s = 0; s < context.frames_in_flight; ++s) {
      if (!gfx::create_buffer(*device_, sizeof(PlumeSegment) * k_plume_max_segments, k_address,
                              true, plumes_->segment_buffers[s], error) ||
          !gfx::create_buffer(*device_,
                              sizeof(u32) * (k_plume_cells * k_plume_cells + 1 + k_plume_max_refs),
                              k_address, true, plumes_->cell_buffers[s], error)) {
        return false;
      }
    }
  }
  // The grids a view holds: its cells' light and extinction, and with fires the scatter x
  // transmittance grid after all views' (the per-pixel fire light, R117).
  const u64 cells = u64{options_.froxels_x} * options_.froxels_y * options_.froxels_z;
  const u64 grids = (sources_ & k_source_fire) != 0 ? 2u : 1u;
  return gfx::create_buffer(*device_, cells * 8 * views_ * grids, k_address, false, froxels_,
                            error);
}

// The volume's frame (R465): this slot's block, and whether there is one. False with no error where
// the frame's sun is not traced, has maps, or is under the horizon, and the base fill draws; the
// answers held are then forgotten, since no frame keeps them up.
bool MediumPass::prepare_shafts(const renderer::FramePassContext& c, bool& run,
                                std::string* error) {
  run = c.traced.on && !c.cascades && c.sun_direction.y > k_sun_volume_low_sun &&
        (sources_ & (k_source_dust | k_source_plumes | k_source_fire | k_source_fog)) != 0;
  if (!run) {
    shafts_->state.valid = false;
    return true;
  }
  if (shafts_->params_.size() != c.frames_in_flight) {
    for (gfx::BufferResource& b : shafts_->params_)
      gfx::destroy_buffer(*device_, b);
    shafts_->params_.clear();
    shafts_->params_.resize(c.frames_in_flight);
    for (gfx::BufferResource& b : shafts_->params_) {
      if (!gfx::create_buffer(*device_, sizeof(SunVolumeParams), k_address, true, b, error))
        return false;
    }
  }
  if (!shafts_->farthest.buffer.valid() &&
      !gfx::create_buffer(*device_, sizeof(f32) * k_sun_tiles * renderer::k_max_views, k_address,
                          false, shafts_->farthest, error)) {
    return false;
  }
  SunVolumeParams p{};
  // A pixel at a slice's near side reads the slice's middle, and its columns' neighbours: one slice.
  p.sun.w = std::exp(std::log(options_.far_m / options_.near_m) /
                     static_cast<f32>(options_.froxels_z));
  sun_volume_layout(shafts_->desc, c.sun_direction, c.eye, shafts_->state, p);
  p.near_m = options_.near_m;
  p.view_count = std::min(c.view_count, k_sun_volume_max_views);
  p.cells = shafts_->cells.address;
  p.tiles = shafts_->farthest.address;
  for (u32 v = 0; v < p.view_count; ++v) {
    sun_volume_view(c.views[v], options_.froxels_x, options_.froxels_y, p.view[v]);
    shafts_->fill_push[v].params = pipelines_->push[v];
    shafts_->fill_push[v].volume = shafts_->params_[c.slot].address;
  }
  // The first view's block. Of what the shadow query reads there, only the solid-by-distance rule's
  // length and side columns are a view's; the volume is one for every view and takes the first's.
  p.resolve = c.views[0].resolve;
  shafts_->block = shafts_->params_[c.slot].address;
  std::memcpy(shafts_->params_[c.slot].mapped, &p, sizeof(p));
  return true;
}

f64 MediumPass::corner_height(i64 x, i64 z) {
  ++corner_clock_;
  u32 pick = 0;
  for (u32 i = 0; i < k_corners; ++i) {
    if (corner_used_[i] != 0 && corner_x_[i] == x && corner_z_[i] == z) {
      corner_used_[i] = corner_clock_;
      return corner_h_[i];
    }
    if (corner_used_[i] < corner_used_[pick]) pick = i;
  }
  corner_x_[pick] = x;
  corner_z_[pick] = z;
  corner_used_[pick] = corner_clock_;
  corner_h_[pick] = static_cast<f64>(ground_->height(static_cast<f32>(static_cast<f64>(x) * 32.0),
                                                     static_cast<f32>(static_cast<f64>(z) * 32.0)));
  return corner_h_[pick];
}

bool MediumPass::record(const renderer::FramePassContext& c, std::string* error) {
  if (!ensure_buffers(c, error)) return false;
  // ---- the frame's medium on the CPU, in f64 where it is the world's --------------------------
  // The wind at the sky's hour (the weather follows the day); what it moves — the flames' noise,
  // the smoke's and the clouds' drift — moves on the world clock.
  const MediumWind wind = wind_now(field_, c.sky_time_s);
  const DustState dust = dust_state(desc_, wind);
  const WorldPos eye = c.eye_world;
  f64 ground_y = 0.0;
  if (ground_ != nullptr) {
    // Bilinear between the 32 m lattice's corners round the eye: a function of the eye, and a frame
    // that has seen its corners allocates nothing (the provider's height query does).
    const f64 gx = eye.x / 32.0;
    const f64 gz = eye.z / 32.0;
    const i64 cx = static_cast<i64>(std::floor(gx));
    const i64 cz = static_cast<i64>(std::floor(gz));
    const f64 fx = gx - static_cast<f64>(cx);
    const f64 fz = gz - static_cast<f64>(cz);
    const f64 h0 = corner_height(cx, cz) + (corner_height(cx + 1, cz) - corner_height(cx, cz)) * fx;
    const f64 h1 = corner_height(cx, cz + 1) +
                   (corner_height(cx + 1, cz + 1) - corner_height(cx, cz + 1)) * fx;
    ground_y = h0 + (h1 - h0) * fz;
  }
  const f32 eye_height = static_cast<f32>(eye.y - ground_y);
  f32 at_eye = (sources_ & k_source_dust) != 0 ? dust_extinction(dust, eye_height) : 0.0f;
  // The fog's block (R466): one for every view, since they share the frame's eye.
  f32 fog_at_eye = 0.0f;
  if (fogged_) {
    const MediumFog fog = medium_fog(desc_, ground_map_, ground_buffer_.address, eye,
                                     fog_drift_.offset_m(c.world_time_s));
    std::memcpy(fog_buffers_[c.slot].mapped, &fog, sizeof(fog));
    const auto over = [&](f32 pool) {
      return static_cast<f32>(eye.y - ground_reference(ground_map_, eye.x, eye.z, pool));
    };
    if ((sources_ & k_source_dust) != 0 && fog.dust.x != 0.0f)
      at_eye = dust_extinction(dust, over(desc_.dust_pool));
    if ((sources_ & k_source_fog) != 0) {
      fog_at_eye =
          layer_extinction(fog.fog.x, fog.fog.y, over(desc_.fog_pool) - desc_.fog_depth_m);
    }
  }
  stats_.active = true;
  stats_.wind = wind;
  stats_.eye_height_m = eye_height;
  stats_.dust_extinction_per_m = at_eye;
  stats_.dust_height_m = dust.height_m;
  stats_.fog_extinction_per_m = fog_at_eye;
  stats_.visibility_m = visibility_m(at_eye + fog_at_eye);
  c.report->visibility_m = stats_.visibility_m;
  Vec4 plume_grid{};
  stats_.plume_segments =
      (sources_ & k_source_plumes) != 0 ? build_plumes(c, wind, plume_grid) : 0u;
  u32 near_fires = 0;
  stats_.fires = (sources_ & k_source_fire) != 0 ? build_fires(c, wind, near_fires) : 0u;
  stats_.near_fires = near_fires;
  // The far clouds: the march's texels (a quarter of the largest view a side), made on the first
  // frame and again only when the views change size, and the noise's coordinate at the eye — the
  // eye less the wind's drift, reduced to the field's period in f64 (ADR-0053).
  const bool clouds = (sources_ & k_source_clouds) != 0;
  Vec2 cloud_origin{};
  if (clouds) {
    u32 cw = 0, ch = 0;
    for (u32 v = 0; v < c.view_count; ++v) {
      cw = std::max(cw, groups(c.views[v].width, k_cloud_scale));
      ch = std::max(ch, groups(c.views[v].height, k_cloud_scale));
    }
    if (cw != cloud_w_ || ch != cloud_h_ || !clouds_.buffer.valid()) {
      if (clouds_.buffer.valid()) gfx::destroy_buffer(*device_, clouds_);
      cloud_w_ = cw;
      cloud_h_ = ch;
      if (!gfx::create_buffer(*device_, u64{cw} * ch * 8 * c.view_count, k_address, false, clouds_,
                              error))
        return false;
    }
    if (!cloud_shadow_.buffer.valid() &&
        !gfx::create_buffer(*device_, u64{k_cloud_shadow_texels} * k_cloud_shadow_texels * 4,
                            k_address, false, cloud_shadow_, error))
      return false;
    const Vec2 drift = drift_.offset_m(c.world_time_s);
    const f64 period = static_cast<f64>(k_cloud_period_m);
    f64 ox = eye.x - static_cast<f64>(drift.x);
    f64 oz = eye.z - static_cast<f64>(drift.y);
    ox -= std::floor(ox / period) * period;
    oz -= std::floor(oz / period) * period;
    cloud_origin = Vec2{static_cast<f32>(ox), static_cast<f32>(oz)};
    stats_.cloud_drift_m = drift;
    stats_.cloud_width = cloud_w_;
    stats_.cloud_height = cloud_h_;
  }

  // ---- one block per view ----------------------------------------------------------------------
  u8* bytes = static_cast<u8*>(params_[c.slot].mapped);
  const u64 cells = u64{options_.froxels_x} * options_.froxels_y * options_.froxels_z;
  const f32 slice_log = std::log(options_.far_m / options_.near_m);
  const bool sky = c.sky_params != 0;
  u32 sources = sources_;
  if (c.cascades) sources |= k_source_shadows;
  for (u32 v = 0; v < c.view_count; ++v) {
    const renderer::FramePassView& view = c.views[v];
    MediumParams p{};
    p.clip_to_eye = view.clip_to_eye;
    p.clip_to_ray = view.clip_to_ray;
    p.grid[0] = options_.froxels_x;
    p.grid[1] = options_.froxels_y;
    p.grid[2] = options_.froxels_z;
    p.grid[3] = sources;
    p.slices = Vec4{options_.near_m, options_.far_m, slice_log,
                    static_cast<f32>(options_.froxels_z) / slice_log};
    p.sun = Vec4{c.sun_direction, k_froxel_shadow_bias_texels};
    p.sun_light = Vec4{c.sun_light, sky ? 1.0f : 0.0f};
    p.ambient = Vec4{c.ambient, 1.0f};
    p.dust = Vec4{dust.extinction_per_m, dust.height_m, -eye_height, static_cast<f32>(eye.y)};
    p.dust_albedo = Vec4{k_dust_albedo, k_dust_phase_g};
    p.terms = Vec4{k_dust_multiple, 0.0f, 0.0f, 0.0f};
    p.rect[0] = view.x;
    p.rect[1] = view.y;
    p.rect[2] = view.width;
    p.rect[3] = view.height;
    p.source[0] = view.source_width;
    p.source[1] = view.source_height;
    p.source[2] = c.color_storage;
    p.visibility = view.visibility;
    p.froxels = froxels_.address + cells * 8 * v;
    p.sky = c.sky_params;
    p.shadow_maps = c.cascades ? c.shadow_maps : 0;
    if (clouds) {
      const CloudParams cp = cloud_params(desc_);
      const f32 half = options_.far_m;
      p.cloud = Vec4{cp.base_m, cp.top_m, cp.coverage, cp.type};
      p.cloud_origin = Vec4{cloud_origin.x, 0.0f, cloud_origin.y, k_cloud_extinction_per_m};
      p.cloud_size = Vec4{static_cast<f32>(cloud_w_), static_cast<f32>(cloud_h_),
                          static_cast<f32>(view.width), static_cast<f32>(view.height)};
      p.cloud_shadow = Vec4{-half, -half, 2.0f * half / static_cast<f32>(k_cloud_shadow_texels),
                            static_cast<f32>(k_cloud_shadow_texels)};
      p.source[3] = cp.seed;
      p.clouds = clouds_.address + u64{cloud_w_} * cloud_h_ * 8 * v;
      p.cloud_shadow_map = cloud_shadow_.address;
    }
    if (stats_.fires > 0) {
      p.fires = fire_buffers_[c.slot].address;
      p.fire_count = stats_.fires;
      p.fire_near = near_fires;
      p.fire_terms = Vec4{k_smoke_albedo, static_cast<f32>(k_flame_steps),
                          static_cast<f32>(fire_light_samples.get()),
                          static_cast<f32>(fire_light_depths.get())};
      if (options_.near_fire_light && near_fires > 0)
        p.fire_scatter = froxels_.address + cells * 8 * (u64{views_} + v);
    }
    if (fogged_) p.fog = fog_buffers_[c.slot].address;
    if (stats_.plume_segments > 0) {
      p.plumes = plumes_->segment_buffers[c.slot].address;
      p.plume_cells = plumes_->cell_buffers[c.slot].address;
      p.plume_grid = plume_grid;
    }
    std::memcpy(bytes + u64{k_params_bytes} * v, &p, sizeof(p));
    pipelines_->push[v] = params_[c.slot].address + u64{k_params_bytes} * v;
  }

  // ---- the passes ------------------------------------------------------------------------------
  gfx::RenderGraph& graph = *c.graph;
  // The grids are this frame's from the fill on; the last frame's apply read them, which the fill
  // has to wait for.
  const gfx::RgBuffer rg_froxels =
      graph.import_buffer("medium froxels", froxels_, gfx::PipelineStage::ComputeShader,
                          gfx::MemoryAccess::ShaderRead | gfx::MemoryAccess::ShaderWrite);
  const gfx::RgBuffer sky_transmittance = c.sky.transmittance;
  const gfx::RgBuffer sky_frame = c.sky.frame;
  const gfx::RgImage atlas = c.cascades ? c.shadow_atlas : gfx::RgImage{};
  const gfx::RgBuffer visibility = c.visibility;
  const gfx::RgImage color = c.color;
  gfx::GpuTimer* timer = c.timer;
  gfx::BindlessSet* bindless = c.bindless;
  Pipelines* pipes = pipelines_.get();
  const u32 views = c.view_count;
  const u32 gx = groups(options_.froxels_x, 4);
  const u32 gy = groups(options_.froxels_y, 4);
  const u32 gz = groups(options_.froxels_z, 4);
  const u32 ix = groups(options_.froxels_x, 8);
  const u32 iy = groups(options_.froxels_y, 8);
  u32 rect_w[renderer::k_max_views] = {};
  u32 rect_h[renderer::k_max_views] = {};
  bool skip[renderer::k_max_views] = {};
  for (u32 v = 0; v < views && v < renderer::k_max_views; ++v) {
    rect_w[v] = c.views[v].width;
    rect_h[v] = c.views[v].height;
    skip[v] = c.views[v].panini;  // a resampled view's region is not its picture
  }
  // The far clouds first: the map of their transmittance towards the sun, which the fill reads, and
  // each view's march, which the apply composites into its sky pixels.
  const gfx::RgBuffer sky_aerial = c.sky.aerial;
  gfx::RgBuffer rg_clouds{};
  gfx::RgBuffer rg_cloud_shadow{};
  if (clouds) {
    rg_clouds = graph.import_buffer("medium clouds", clouds_, gfx::PipelineStage::ComputeShader,
                                    gfx::MemoryAccess::ShaderRead);
    rg_cloud_shadow =
        graph.import_buffer("medium cloud shadow", cloud_shadow_, gfx::PipelineStage::ComputeShader,
                            gfx::MemoryAccess::ShaderRead);
    const u32 shadow_groups = groups(k_cloud_shadow_texels, 8);
    const u32 mx = groups(cloud_w_, 8);
    const u32 my = groups(cloud_h_, 8);
    graph.add_pass(
        "medium clouds", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          b.write(rg_clouds, gfx::Access::ComputeWrite);
          b.write(rg_cloud_shadow, gfx::Access::ComputeWrite);
          if (sky) {
            b.read(sky_transmittance, gfx::Access::ComputeRead);
            b.read(sky_aerial, gfx::Access::ComputeRead);
            b.read(sky_frame, gfx::Access::ComputeRead);
          }
        },
        [pipes, timer, bindless, views, shadow_groups, mx, my, skip](gfx::CommandList cb,
                                                                     gfx::RenderGraph&) {
          timer->begin(cb, "medium");
          bindless->bind(cb, gfx::BindPoint::Compute);
          cb.bind_pipeline(gfx::BindPoint::Compute, pipes->cloud_shadow.pipeline);
          cb.push_constants(pipes->cloud_shadow.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                            &pipes->push[0]);
          cb.dispatch(shadow_groups, shadow_groups, 1);
          cb.bind_pipeline(gfx::BindPoint::Compute, pipes->cloud_march.pipeline);
          for (u32 v = 0; v < views; ++v) {
            if (skip[v]) continue;
            cb.push_constants(pipes->cloud_march.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                              &pipes->push[v]);
            cb.dispatch(mx, my, 1);
          }
          timer->end(cb);
        });
  }
  // The sun's visibility in the air under traced shadows (R465): the tiles of each view's farthest
  // surface, then the rays, which the fill reads. No pass, no import and the base fill without it.
  bool run_shafts = false;
  if (shafts_ != nullptr && !prepare_shafts(c, run_shafts, error)) return false;
  stats_.shafts = run_shafts;
  Shafts* shafts = run_shafts ? shafts_.get() : nullptr;
  gfx::RgBuffer rg_sun{};
  if (shafts != nullptr) {
    rg_sun = graph.import_buffer("medium sun", shafts->cells, gfx::PipelineStage::ComputeShader,
                                 gfx::MemoryAccess::ShaderRead | gfx::MemoryAccess::ShaderWrite);
    const gfx::RgBuffer rg_tiles = graph.import_buffer(
        "medium sun tiles", shafts->farthest, gfx::PipelineStage::ComputeShader,
        gfx::MemoryAccess::ShaderRead | gfx::MemoryAccess::ShaderWrite);
    graph.add_pass(
        "medium sun tiles", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          b.read(visibility, gfx::Access::ComputeRead);
          b.write(rg_tiles, gfx::Access::ComputeWrite);
        },
        [shafts, timer, bindless, views](gfx::CommandList cb, gfx::RenderGraph&) {
          timer->begin(cb, "medium");
          cb.bind_pipeline(gfx::BindPoint::Compute, shafts->tiles.pipeline);
          bindless->bind(cb, gfx::BindPoint::Compute);
          cb.push_constants(shafts->tiles.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                            &shafts->block);
          cb.dispatch(k_sun_tiles_x, k_sun_tiles_y, views);
          timer->end(cb);
        });
    graph.add_pass(
        "medium sun volume", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          b.read(rg_tiles, gfx::Access::ComputeRead);
          renderer::read_traced_shadows(c, b);
          b.write(rg_sun, gfx::Access::ComputeReadWrite);
        },
        [shafts, timer, bindless](gfx::CommandList cb, gfx::RenderGraph&) {
          timer->begin(cb, "medium");
          cb.bind_pipeline(gfx::BindPoint::Compute, shafts->trace.pipeline);
          bindless->bind(cb, gfx::BindPoint::Compute);
          cb.push_constants(shafts->trace.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                            &shafts->block);
          const u32 side = shafts->desc.side;
          cb.dispatch(side * (side / 32u), side / 2u, shafts->desc.levels);  // a group a word
          timer->end(cb);
        });
  }
  graph.add_pass(
      "medium fill", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        b.write(rg_froxels, gfx::Access::ComputeWrite);
        if (rg_sun.valid()) b.read(rg_sun, gfx::Access::ComputeRead);
        if (rg_cloud_shadow.valid()) b.read(rg_cloud_shadow, gfx::Access::ComputeRead);
        if (sky) {
          b.read(sky_transmittance, gfx::Access::ComputeRead);
          b.read(sky_frame, gfx::Access::ComputeRead);
        }
        if (atlas.valid()) b.read(atlas, gfx::Access::SampledRead);
      },
      [pipes, shafts, timer, bindless, views, gx, gy, gz, skip](gfx::CommandList cb,
                                                               gfx::RenderGraph&) {
        timer->begin(cb, "medium");
        cb.bind_pipeline(gfx::BindPoint::Compute,
                         shafts != nullptr ? shafts->fill.pipeline : pipes->fill.pipeline);
        bindless->bind(cb, gfx::BindPoint::Compute);
        for (u32 v = 0; v < views; ++v) {
          if (skip[v]) continue;
          if (shafts != nullptr) {
            cb.push_constants(shafts->fill.layout, gfx::ShaderStage::Compute, 0,
                              sizeof(Shafts::FillPush), &shafts->fill_push[v]);
          } else {
            cb.push_constants(pipes->fill.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                              &pipes->push[v]);
          }
          cb.dispatch(gx, gy, gz);
        }
        timer->end(cb);
      });
  graph.add_pass(
      "medium integrate", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) { b.write(rg_froxels, gfx::Access::ComputeReadWrite); },
      [pipes, timer, bindless, views, ix, iy, skip](gfx::CommandList cb, gfx::RenderGraph&) {
        timer->begin(cb, "medium");
        cb.bind_pipeline(gfx::BindPoint::Compute, pipes->integrate.pipeline);
        bindless->bind(cb, gfx::BindPoint::Compute);
        for (u32 v = 0; v < views; ++v) {
          if (skip[v]) continue;
          cb.push_constants(pipes->integrate.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                            &pipes->push[v]);
          cb.dispatch(ix, iy, 1);
        }
        timer->end(cb);
      });
  graph.add_pass(
      "medium apply", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        b.read(rg_froxels, gfx::Access::ComputeRead);
        if (rg_clouds.valid()) {
          b.read(rg_clouds, gfx::Access::ComputeRead);
          if (sky) b.read(sky_aerial, gfx::Access::ComputeRead);
        }
        b.read(visibility, gfx::Access::ComputeRead);
        if (sky) {
          b.read(sky_transmittance, gfx::Access::ComputeRead);
          b.read(sky_frame, gfx::Access::ComputeRead);
        }
        b.write(color, gfx::Access::ComputeReadWrite);
      },
      [pipes, timer, bindless, views, rect_w, rect_h, skip](gfx::CommandList cb,
                                                            gfx::RenderGraph&) {
        timer->begin(cb, "medium");
        cb.bind_pipeline(gfx::BindPoint::Compute, pipes->apply.pipeline);
        bindless->bind(cb, gfx::BindPoint::Compute);
        for (u32 v = 0; v < views; ++v) {
          if (skip[v]) continue;
          cb.push_constants(pipes->apply.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                            &pipes->push[v]);
          cb.dispatch(groups(rect_w[v], 8), groups(rect_h[v], 8), 1);
        }
        timer->end(cb);
      });
  return true;
}

}  // namespace engine::volumetrics
