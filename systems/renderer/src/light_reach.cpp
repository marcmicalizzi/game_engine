// Which lights of a sky can reach anything a frame shades (light_reach.h; renderer.md, "A sun that
// reaches nothing asks no ray"; roadmap R450).

#include <domain/gfx/sky.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/light_reach.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/sky.h>

#include <algorithm>
#include <cmath>

namespace engine::renderer {

namespace {

tunables::Bool shadow_skip_unreaching{
    "renderer.shadow.skip_unreaching", false,
    "Under a sky, no shadow is asked for a sun the planet hides from the highest point the frame "
    "can shade, where its light is zero everywhere (renderer.md, A sun that reaches nothing asks "
    "no ray; R450)"};

constexpr f64 k_half_pi = 1.57079632679489661923;

}  // namespace

bool light_can_reach(const scene_gen::Atmosphere& air, f32 towards_y, f32 angular_radius,
                     f32 illuminance, f64 top_m) noexcept {
  if (illuminance == 0.0f) return false;
  const f64 bottom = static_cast<f64>(air.bottom_radius_km);
  const f64 mu = static_cast<f64>(towards_y);
  const f64 disc = static_cast<f64>(angular_radius);
  if (!std::isfinite(bottom) || !std::isfinite(mu) || !std::isfinite(disc) ||
      !std::isfinite(top_m) || bottom <= 0.0) {
    return true;
  }
  // The shaders lift a point under the tables' least height to it, so no top is lower.
  const f64 least = static_cast<f64>(gfx::k_sky_min_altitude_km);
  const f64 h = std::max(top_m * 1e-3, least) + k_light_reach_slack_m * 1e-3;
  // The dip by its tangent, sqrt(h (2R + h)) / R: the arc cosine of R / (R + h) loses half its
  // digits at a height of metres on a planet of thousands of kilometres.
  const f64 lowest = std::atan2(std::sqrt(h * (2.0 * bottom + h)), bottom) + std::max(disc, 0.0);
  return lowest >= k_half_pi || mu > -std::sin(lowest);
}

f64 shaded_top_m(const SceneData& scene, const scene_gen::Atmosphere& air, bool moved,
                 f64 eye_y) noexcept {
  const f64 bounds = scene.center.y + static_cast<f64>(scene.radius);
  const f64 sky = (static_cast<f64>(air.top_radius_km) - static_cast<f64>(air.bottom_radius_km)) *
                  1000.0;
  const bool whole = !scene.dynamic && !scene.world.enabled && !scene.terrain.enabled && !moved;
  return (whole ? bounds : std::max(bounds, sky)) + std::max(-eye_y, 0.0);
}

u32 traced_shadow_flags(bool traced) noexcept {
  return traced ? gfx::k_shadow_sun | gfx::k_shadow_lights : 0u;
}

u32 mapped_shadow_flags(bool array_light) noexcept {
  return gfx::k_shadow_sun | gfx::k_shadow_cascades | (array_light ? gfx::k_shadow_lights : 0u);
}

void clear_sun_queries(gfx::ResolveParams& resolve) noexcept {
  resolve.shadow_flags &= ~gfx::k_shadow_sun;
  resolve.far_word &= ~gfx::k_far_word_sun;
}

bool skip_unreaching_tunable() noexcept { return shadow_skip_unreaching.get(); }

void drop_unreaching_sun(gfx::ResolveParams& resolve, const SkyPass& sky, const FrameSky& frame,
                         const GpuScene& scene, f64 eye_y) noexcept {
  if (!shadow_skip_unreaching.get() || !sky.active() || !frame.active) return;
  const scene_gen::Atmosphere& air = sky.air();
  const f64 top = shaded_top_m(scene.data(), air, scene.record_uploads() != 0, eye_y);
  // `resolve.sun` and not the provider's state: the very float the shaders compare.
  if (!light_can_reach(air, resolve.sun.y, frame.state.sun_radius, frame.state.sun_illuminance,
                       top)) {
    clear_sun_queries(resolve);
  }
}

}  // namespace engine::renderer
