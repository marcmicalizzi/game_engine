#pragma once

// A scene's rain in engine-view (roadmap W407; docs/subsystems/precipitation.md): the scene file's
// `sky.precipitation` block read, the copy its overhead map is filled from taken before the GPU
// scene frees the geometry, and the frame pass registered on the renderer. A scene that names none
// makes nothing, and neither does one that does while the tunable `precipitation.rain` is off. The
// capability's switch, `ENGINE_VIEW_PRECIPITATION`, is read once, in view_rain.cpp; a build without
// it draws no rain and says so.

#include <memory>
#include <string>

namespace engine::gfx {
class Device;
}  // namespace engine::gfx
namespace engine::renderer {
class SceneRenderer;
struct SceneData;
}  // namespace engine::renderer

namespace engine::view {

class ViewRain {
 public:
  ViewRain() noexcept;
  ~ViewRain();  // after `stop`, or with the renderer still there
  ViewRain(const ViewRain&) = delete;
  ViewRain& operator=(const ViewRain&) = delete;

  /// Reads the block and copies what stands overhead: before `GpuScene::create`. False, with a
  /// sentence, for a block the capability refuses. A second call takes the scene afresh.
  bool take(const renderer::SceneData& scene, std::string* error);
  /// Whether the last `take` found rain to draw: the scene names some and `precipitation.rain`,
  /// off by default, is on.
  bool taken() const noexcept;
  /// Registers the pass where `take` found rain; after every pass the rain is drawn over.
  bool start(const gfx::Device& device, renderer::SceneRenderer& renderer, std::string* error);
  /// Its frame pass and buffers, before the renderer goes.
  void stop() noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;  // null without rain
};

}  // namespace engine::view
