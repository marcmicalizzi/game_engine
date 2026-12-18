// Plants under water move with it (flora_water.h; flora.md, "Motion under water"; roadmap W182).
#include <domain/gfx/water_swash.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/flora_poser.h>
#include <systems/renderer/flora_water.h>
#include <systems/renderer/gpu_scene.h>

#include <cmath>

namespace engine::renderer {
namespace {

tunables::Bool flora_water{
    "renderer.flora.water", false,
    "Bend the parts of swaying trees that stand in water by the water's current and waves, as the "
    "wind bends them where they are dry (W182; flora.md, \"Motion under water\"); false, the "
    "default, asks the host nothing and poses every tree as before"};

constexpr f64 k_two_pi = 6.28318530717958647692;

f32 clamp01(f32 v) noexcept { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

}  // namespace

bool flora_water_tunable() noexcept { return flora_water.get(); }

FloraWaveOrbit flora_wave_orbit(f32 height_m, f32 period_s, f32 depth_m) noexcept {
  FloraWaveOrbit out;
  if (!(height_m > 0.0f) || !(period_s > 0.0f) || !(depth_m > 0.0f)) return out;
  const f64 h = static_cast<f64>(depth_m);
  // A wave higher than 0.78 of the depth has broken (McCowan's index, the one the water's own
  // train breaks by: `gfx::k_water_breaking_gamma`; water.md, "The mesh moves"), so the height the
  // orbit is worked from is held there: without it the shallow limit's (H / 2) sqrt(g / h) grows
  // without bound as the depth goes to nothing (a 0.9 m swell over 0.3 m: 2.6 m/s, against 0.66).
  const f64 most = gfx::k_water_breaking_gamma * h;
  const f64 wave = static_cast<f64>(height_m) < most ? static_cast<f64>(height_m) : most;
  const f64 omega = k_two_pi / static_cast<f64>(period_s);
  // omega^2 h / g = x tanh x, x = k h: Newton from the larger of the deep and shallow limits
  // answers (y and sqrt(y); x tanh x is under both x and x^2, so the root is above each), twelve
  // steps, far more than the dispersion relation needs from there to a float.
  const f64 y = omega * omega * h / k_flora_gravity_m_s2;
  f64 x = y > std::sqrt(y) ? y : std::sqrt(y);
  for (u32 i = 0; i < 12; ++i) {
    const f64 t = std::tanh(x);
    const f64 f = x * t - y;
    const f64 slope = t + x * (1.0 - t * t);
    const f64 next = x - f / slope;
    if (!(next > 0.0)) break;
    x = next;
  }
  const f64 k = x / h;
  const f64 velocity = omega * 0.5 * wave / std::sinh(x);
  out.k = k;
  out.omega = omega;
  out.velocity = static_cast<f32>(velocity);
  out.excursion = static_cast<f32>(velocity / omega);
  return out;
}

f32 flora_wet_share(const FloraWaterAt& water, Vec3 pivot, Vec3 direction,
                    f32 part_length) noexcept {
  if (!water.wet) return 0.0f;
  // Heights over the surface along the rest axis: y(s) = y0 + s rise, s in [0, 1].
  const f32 y0 = dot(water.up_row, pivot) - water.level;
  const f32 rise = dot(water.up_row, direction) * part_length;
  if (std::fabs(rise) < 1.0e-6f) return y0 < 0.0f ? 1.0f : 0.0f;
  const f32 sc = clamp01(-y0 / rise);  // where the axis meets the surface
  // A rising part is wet from its root to sc, a hanging one from sc to its tip; the moment of a
  // load spread along [s0, s1] about the root is s1^2 - s0^2 of the whole.
  return rise > 0.0f ? sc * sc : 1.0f - sc * sc;
}

Vec3 flora_water_turn(const FloraWaterAt& water, Vec3 direction, f32 part_length, f32 compliance,
                      f32 streamline, f32 hold, f32 max_load, f64 time_s) noexcept {
  if (!water.wet || !(compliance > 0.0f)) return Vec3{};
  const f32 metres = part_length * water.metres;
  // The wave's phase now, reduced in double (the clock and the place are both large).
  f32 c = 0.0f;
  f32 sn = 0.0f;
  f32 blend = 0.0f;
  const bool wave = water.wave_velocity > 0.0f && water.wave_omega > 0.0;
  if (wave) {
    const f64 arg = std::fmod(water.wave_omega * time_s + water.wave_phase, k_two_pi);
    c = static_cast<f32>(std::cos(arg));
    sn = static_cast<f32>(std::sin(arg));
    // L = l / A_w: short against the excursion follows the velocity, long the displacement.
    const f32 ratio = water.wave_excursion > 0.0f ? metres / water.wave_excursion : 1.0e6f;
    const f32 r2 = ratio * ratio;
    blend = r2 / (1.0f + r2);
  }
  const f32 swing = wave ? water.wave_velocity * ((1.0f - blend) * c + blend * sn) : 0.0f;
  const Vec3 v = water.current + water.wave_to * swing;
  const f32 speed = length(v);
  if (!(speed > 1.0e-6f)) return Vec3{};
  const Vec3 to = v * (1.0f / speed);
  auto angle_at = [&](f32 metres_per_s) {
    const f32 law = flora_storm_load(metres_per_s / k_flora_water_ref_m_s, streamline, hold);
    return compliance * (law > max_load ? max_load : law);
  };
  f32 angle = angle_at(speed);
  if (wave) {
    // The wave's share is no more than its excursion carries the part's tip (Luhar & Nepf 2016:
    // a long blade's tip goes as far as the water does).
    const f32 still = angle_at(length(water.current));
    const f32 reach = metres > 1.0e-3f ? metres : 1.0e-3f;
    const f32 most = still + std::atan(water.wave_excursion / reach);
    angle = angle < most ? angle : most;
  }
  // The turn's axis as the wind's (`flora_part_poses`): the part's rest direction towards where
  // the water goes. The drag that bends a part is the flow across it, so the angle goes as the
  // cross-flow share `pl`: nothing along the flow, and no step as the flow swings past the axis.
  const Vec3 perp = to - direction * dot(direction, to);
  const f32 pl = length(perp);
  if (pl < 1.0e-4f) return Vec3{};
  angle *= pl > 1.0f ? 1.0f : pl;
  const Vec3 k = cross(direction, perp * (1.0f / pl));
  const f32 kl = length(k);
  if (kl < 1.0e-4f) return Vec3{};
  if (angle > 0.5f * k_flora_bend_floor) {
    const f32 d = dot(direction, to);
    const f32 phi = std::acos(d < -1.0f ? -1.0f : (d > 1.0f ? 1.0f : d));
    angle = flora_bend_cap(angle, phi > k_flora_bend_floor ? phi : k_flora_bend_floor);
  }
  return k * (angle / kl);
}

void flora_water_at(const FloraWaterPoint& point, const Vec4 (&rows)[3], const Vec3 (&inverse)[3],
                    WorldPos origin, FloraWaterAt& out) noexcept {
  out = FloraWaterAt{};
  if (!point.wet) return;
  auto to_mesh = [&](Vec3 v) {
    return Vec3{dot(inverse[0], v), dot(inverse[1], v), dot(inverse[2], v)};
  };
  // A direction into the mesh frame, kept unit (the inverse carries the instance's scale).
  auto unit_in_mesh = [&](Vec2 w) {
    const Vec3 m = to_mesh(Vec3{w.x, 0.0f, w.y});
    const f32 l = length(m);
    return l > 0.0f ? m * (1.0f / l) : Vec3{};
  };
  out.wet = true;
  out.up_row = Vec3{rows[1].x, rows[1].y, rows[1].z};
  out.level = static_cast<f32>(point.level - origin.y);
  const Vec3 x_axis{rows[0].x, rows[1].x, rows[2].x};
  const f32 scale = length(x_axis);
  out.metres = scale > 0.0f ? scale : 1.0f;
  const f32 current = length(point.current);
  if (current > 0.0f) out.current = unit_in_mesh(point.current) * current;
  const FloraWaveOrbit orbit =
      flora_wave_orbit(point.wave_height_m, point.wave_period_s, point.depth);
  if (orbit.velocity > 0.0f) {
    const f32 way_length = length(point.wave_to);
    if (way_length > 0.0f) {
      const Vec2 w = point.wave_to * (1.0f / way_length);
      out.wave_to = unit_in_mesh(w);
      out.wave_velocity = orbit.velocity;
      out.wave_excursion = orbit.excursion;
      out.wave_omega = orbit.omega;
      // u = U cos(omega (t - arrival)) along w: a drawn train's crest stands at its arrival plus
      // whole periods on the water's clock, as the surface draws it (`water_vertex_lift`); a host's
      // own wave, cos(k x - omega t), its phase -k x along w. Both reduced in double.
      if (point.wave_drawn) {
        out.wave_drawn = true;
        out.wave_phase = -std::fmod(orbit.omega * static_cast<f64>(point.wave_arrival_s), k_two_pi);
      } else {
        const f64 along = origin.x * static_cast<f64>(w.x) + origin.z * static_cast<f64>(w.y);
        out.wave_phase = -std::fmod(orbit.k * along, k_two_pi);
      }
    }
  }
}

void flora_drawn_train(u32 instance, const gfx::WaterSurface& surface, std::span<const f32> field,
                       FloraDrawnTrain& out) {
  out = FloraDrawnTrain{};
  const u64 texels = u64{surface.size} * surface.size;
  if (surface.size < 2 || !(surface.height_m > 0.0f) || !(surface.period_s > 0.0f) ||
      field.size() < texels * gfx::k_water_field_channels)
    return;
  out.instance = instance;
  out.origin = surface.origin;
  out.texel_m = surface.texel_m;
  out.size = surface.size;
  out.height_m = surface.height_m;
  out.period_s = surface.period_s;
  out.direction = surface.direction;
  out.texels.resize(static_cast<u32>(texels * 4));
  for (u64 t = 0; t < texels; ++t) {
    const f32* f = field.data() + t * gfx::k_water_field_channels;
    f32* o = out.texels.data() + t * 4;
    o[0] = f[0];  // the signed depth
    o[1] = f[1];  // the train's arrival
    o[2] = f[5];  // incident
    o[3] = f[6];  // kept
  }
}

bool flora_drawn_wave(const FloraDrawnTrain& train, Vec2 local, FloraWaterPoint& out) noexcept {
  if (train.size < 2 || !(train.texel_m > 0.0f)) return false;
  const f32 fx = (local.x - train.origin.x) / train.texel_m;
  const f32 fz = (local.y - train.origin.y) / train.texel_m;
  const f32 last = static_cast<f32>(train.size - 1);
  if (!(fx >= 0.0f) || !(fz >= 0.0f) || !(fx <= last) || !(fz <= last)) return false;
  const u32 i0 = fx >= last ? train.size - 2 : static_cast<u32>(fx);
  const u32 j0 = fz >= last ? train.size - 2 : static_cast<u32>(fz);
  const f32 a = fx - static_cast<f32>(i0);
  const f32 b = fz - static_cast<f32>(j0);
  auto at = [&](u32 i, u32 j, u32 c) { return train.texels[(j * train.size + i) * 4 + c]; };
  auto texel_mix = [&](u32 c) {
    const f32 lo = at(i0, j0, c) * (1.0f - a) + at(i0 + 1, j0, c) * a;
    const f32 hi = at(i0, j0 + 1, c) * (1.0f - a) + at(i0 + 1, j0 + 1, c) * a;
    return lo * (1.0f - b) + hi * b;
  };
  const f32 depth = texel_mix(0);
  if (!(depth > 0.0f)) return false;
  // The height the picture has here: shoaled by linear theory from the offshore height, broken at
  // 0.78 d (`gfx::water_wave_height`), times what refraction and breaking upwind left (a texel
  // whose two shares are 0 carries none, and reads as 1).
  const f64 omega = k_two_pi / static_cast<f64>(train.period_s);
  const f64 k0 = omega * omega / k_flora_gravity_m_s2;
  f32 incident = texel_mix(2);
  f32 kept = texel_mix(3);
  if (!(incident > 0.0f) && !(kept > 0.0f)) incident = kept = 1.0f;
  const f64 height = gfx::water_wave_height(static_cast<f64>(train.height_m), k0,
                                            static_cast<f64>(depth)) *
                     static_cast<f64>(incident) * static_cast<f64>(kept);
  if (!(height > 0.0)) return false;
  // The way it travels: up the arrival's slope (the cell's own differences), the deep-water way
  // where the arrival is flat.
  const f32 dx = (at(i0 + 1, j0, 1) - at(i0, j0, 1)) * (1.0f - b) +
                 (at(i0 + 1, j0 + 1, 1) - at(i0, j0 + 1, 1)) * b;
  const f32 dz = (at(i0, j0 + 1, 1) - at(i0, j0, 1)) * (1.0f - a) +
                 (at(i0 + 1, j0 + 1, 1) - at(i0 + 1, j0, 1)) * a;
  const f32 slope = std::sqrt(dx * dx + dz * dz);
  out.wave_to = slope > 1.0e-6f ? Vec2{dx / slope, dz / slope} : train.direction;
  out.wave_height_m = static_cast<f32>(height);
  out.wave_period_s = train.period_s;
  out.wave_drawn = true;
  out.wave_arrival_s = texel_mix(1);
  return true;
}

void flora_remove_instance(Vector<FloraInstance>& trees, Vector<FloraWaterAt>& water,
                           u32 at) noexcept {
  const u32 last = trees.size() - 1;
  if (at != last) {
    trees[at] = trees[last];
    if (last < water.size()) {
      water[at] = water[last];  // the moved tree's answer comes with it
    } else if (at < water.size()) {
      water.resize(at);  // the moved tree was not asked: the answers stop at the hole
    }
  }
  trees.pop_back();
  if (water.size() > trees.size()) water.pop_back();
}

// ---- the GPU scene's half
// ------------------------------------------------------------------------

namespace {

WorldPos instance_origin(const gfx::InstanceDesc& placed) noexcept {
  return WorldPos{
      static_cast<f64>(placed.cell.x) * k_world_cell_m + static_cast<f64>(placed.rows[0].w),
      static_cast<f64>(placed.cell.y) * k_world_cell_m + static_cast<f64>(placed.rows[1].w),
      static_cast<f64>(placed.cell.z) * k_world_cell_m + static_cast<f64>(placed.rows[2].w)};
}

}  // namespace

// Each swaying instance's water at its foot, asked once a tree: when the trees are loaded, when a
// streamed tile adds some (only those), or when the host changes; kept otherwise, since nothing it
// says moves until a live state does. Off, or no host: the frame names none and every pose is the
// wind's alone. The trees' count and the questions are the frame's statistics, so a flight that
// asked nothing says so.
void GpuScene::flora_water_pose(FloraPoseFrame& pose, const FrameFlora& frame) {
  if (frame.water == nullptr || !flora_water_tunable()) return;
  const u32 n = flora_instances_.size();
  if (frame.water_user != flora_water_user_ || flora_water_.size() > n) {
    flora_water_.clear();
    flora_water_user_ = frame.water_user;
  }
  const u32 first = flora_water_.size();
  if (first < n) flora_water_.resize(n);  // only as trees are added, never in a steady state
  for (u32 i = first; i < n; ++i) {
    const FloraInstance& fi = flora_instances_[i];
    const gfx::InstanceDesc& placed = instance_table_[fi.instance];
    const WorldPos origin = instance_origin(placed);
    FloraWaterPoint point;
    if (!frame.water(frame.water_user, origin, point)) point.wet = false;
    // The drawn train where the tree stands in a body that draws one: the body is unrotated at its
    // centre and level (water.md, "The mesh moves"), so its local (x, z) is the difference.
    for (u32 t = 0; point.wet && t < flora_trains_.size(); ++t) {
      const FloraDrawnTrain& train = flora_trains_[t];
      const WorldPos body = instance_origin(instance_table_[train.instance]);
      const Vec2 local{static_cast<f32>(origin.x - body.x), static_cast<f32>(origin.z - body.z)};
      if (flora_drawn_wave(train, local, point)) break;
    }
    flora_water_at(point, placed.rows, fi.inverse, origin, flora_water_[i]);
  }
  const u32 asked = n - first;
  if (asked > 0 || n != flora_stats_.water_trees) {  // counted again only when the trees changed
    flora_stats_.water_wet = 0;
    flora_stats_.water_drawn = 0;
    for (const FloraWaterAt& w : flora_water_) {
      flora_stats_.water_wet += w.wet ? 1u : 0u;
      flora_stats_.water_drawn += w.wave_drawn ? 1u : 0u;
    }
  }
  flora_stats_.water_trees = n;
  flora_stats_.water_trains = flora_trains_.size();
  flora_stats_.water_asks += asked;
  if (asked > flora_stats_.water_asks_max) flora_stats_.water_asks_max = asked;
  ++flora_stats_.water_frames;
  pose.water = flora_water_.data();
}

}  // namespace engine::renderer
