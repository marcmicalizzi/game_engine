// Plants under water move with it (flora_water.h; flora.md, "Motion under water"; roadmap W182).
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
  const f64 velocity = omega * 0.5 * static_cast<f64>(height_m) / std::sinh(x);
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
  // the water goes. A part lying along the flow is not turned by it.
  const Vec3 perp = to - direction * dot(direction, to);
  const f32 pl = length(perp);
  if (pl < 0.2f) return Vec3{};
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
                    WorldPos origin, Vec2 wind_to, FloraWaterAt& out) noexcept {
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
    const Vec2 way = length(point.wave_to) > 0.0f ? point.wave_to : wind_to;
    const f32 way_length = length(way);
    if (way_length > 0.0f) {
      const Vec2 w = way * (1.0f / way_length);
      out.wave_to = unit_in_mesh(w);
      out.wave_velocity = orbit.velocity;
      out.wave_excursion = orbit.excursion;
      out.wave_omega = orbit.omega;
      // u = U cos(k x - omega t) travelling along w: cos(omega t + phase), phase = -k x, reduced.
      const f64 along = origin.x * static_cast<f64>(w.x) + origin.z * static_cast<f64>(w.y);
      out.wave_phase = -std::fmod(orbit.k * along, k_two_pi);
    }
  }
}

// ---- the GPU scene's half
// ------------------------------------------------------------------------

// Each swaying instance's water at its foot, once a frame, when the host asks and the tunable is
// on; else the frame names none and every pose is the wind's alone.
void GpuScene::flora_water_pose(FloraPoseFrame& pose, const FrameFlora& frame) {
  if (frame.water == nullptr || !flora_water_tunable()) return;
  const u32 n = flora_instances_.size();
  // Sized when the trees' count changes (a load, a streamed world's tiles): never in a steady
  // state.
  if (flora_water_.size() != n) flora_water_.resize(n);
  for (u32 i = 0; i < n; ++i) {
    const FloraInstance& fi = flora_instances_[i];
    const gfx::InstanceDesc& placed = instance_table_[fi.instance];
    const WorldPos origin{
        static_cast<f64>(placed.cell.x) * k_world_cell_m + static_cast<f64>(placed.rows[0].w),
        static_cast<f64>(placed.cell.y) * k_world_cell_m + static_cast<f64>(placed.rows[1].w),
        static_cast<f64>(placed.cell.z) * k_world_cell_m + static_cast<f64>(placed.rows[2].w)};
    FloraWaterPoint point;
    if (!frame.water(frame.water_user, origin, point)) point.wet = false;
    flora_water_at(point, placed.rows, fi.inverse, origin, pose.wind_to, flora_water_[i]);
  }
  pose.water = flora_water_.data();
}

}  // namespace engine::renderer
