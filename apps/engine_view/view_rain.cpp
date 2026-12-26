#include "view_rain.h"

#include <core/log/log.h>
#include <systems/renderer/scene.h>
#if ENGINE_VIEW_PRECIPITATION
#include <systems/precipitation/precipitation.h>
#include <systems/renderer/overhead_map.h>
#include <systems/renderer/scene_renderer.h>
#endif

#include <utility>

namespace engine::view {

ENGINE_LOG_CATEGORY_DEFINE(log_view_rain, "view.rain");

struct ViewRain::State {
#if ENGINE_VIEW_PRECIPITATION
  precipitation::RainDesc rain;
  renderer::OverheadSource overhead;
  precipitation::RainPass pass;
#endif
};

ViewRain::ViewRain() noexcept = default;
ViewRain::~ViewRain() { stop(); }
bool ViewRain::taken() const noexcept { return state_ != nullptr; }

bool ViewRain::take(const renderer::SceneData& scene, std::string* error) {
  stop();
  if (!scene.sky.has_value() || scene.sky->precipitation.is_null()) return true;
#if ENGINE_VIEW_PRECIPITATION
  precipitation::RainDesc rain;
  bool falls = false;
  if (!precipitation::read_precipitation(scene.sky->precipitation, rain, falls, error))
    return false;
  if (!falls) return true;
  if (!precipitation::rain_wanted()) {
    ENGINE_LOG_INFO(log_view_rain, "the scene's rain is not drawn: its tunable is off",
                    log::field("tunable", "precipitation.rain"));
    return true;
  }
  auto state = std::make_unique<State>();
  state->rain = rain;
  if (!renderer::build_overhead_source(scene, {}, state->overhead, error)) return false;
  if (state->overhead.meshes_missing > 0) {
    // A scene streamed by pages holds no whole geometry to copy: rain falls through those meshes.
    ENGINE_LOG_WARN(log_view_rain, "meshes the overhead map cannot see, and rain falls through",
                    log::field("meshes", state->overhead.meshes_missing));
  }
  state_ = std::move(state);
#else
  (void)error;
  ENGINE_LOG_WARN(log_view_rain, "the scene names rain this build has no capability to draw",
                  log::field("switch", "ENGINE_WITH_PRECIPITATION"));
#endif
  return true;
}

bool ViewRain::start(const gfx::Device& device, renderer::SceneRenderer& renderer,
                     std::string* error) {
#if ENGINE_VIEW_PRECIPITATION
  if (state_ == nullptr) return true;
  const u64 bytes = state_->overhead.bytes();
  const f32 cut = state_->overhead.error_m;
  if (!state_->pass.create(device, renderer, state_->rain, std::move(state_->overhead), error))
    return false;
  ENGINE_LOG_INFO(log_view_rain, "rain", log::field("mm_per_h", state_->rain.rate_mm_h),
                  log::field("overhead_source_bytes", bytes), log::field("overhead_cut_m", cut));
#else
  (void)device;
  (void)renderer;
  (void)error;
#endif
  return true;
}

void ViewRain::stop() noexcept {
#if ENGINE_VIEW_PRECIPITATION
  if (state_ != nullptr) state_->pass.destroy();
#endif
  state_.reset();
}

}  // namespace engine::view
