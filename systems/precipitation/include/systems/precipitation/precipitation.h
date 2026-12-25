#pragma once

// **What falls from a scene's sky** (roadmap W407; docs/subsystems/precipitation.md): the rain, one
// frame pass registered at the renderer's `AfterResolve` (frame_pass.h) over the resolved, linear
// picture.
//
// **No drop is stored.** Each pixel's ray walks a lattice of cells round the eye, and what a cell
// holds is a hash of its place: the frame is a function of the world's clock, the scene's seed, its
// wind and its eye, so the same frame is the same bytes and a replay draws the same rain.
//
// **A capability** (ADR-0027): `ENGINE_WITH_PRECIPITATION`. The renderer names nothing of it; a host
// registers the pass, and a scene that names no rain registers none.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json.h>
#include <core/math/math.h>
#include <domain/gfx/overhead.h>
#include <domain/gfx/resources.h>
#include <systems/precipitation/rain_model.h>
#include <systems/renderer/frame_pass.h>
#include <systems/renderer/overhead_map.h>

#include <memory>
#include <string>

namespace engine::gfx {
class Device;
}  // namespace engine::gfx

namespace engine::renderer {
class SceneRenderer;
}  // namespace engine::renderer

namespace engine::precipitation {

// Reads a sky's `precipitation` block (`engine.scene.Precipitation`). `falls` is whether anything
// does: false for a null block, for one that gives no kind and for a rate of 0. False, with a
// sentence, for a block that is not one or a value out of its range.
bool read_precipitation(const JsonValue& block, RainDesc& out, bool& falls, std::string* error);

// The tunable `precipitation.rain`, false unless a run turns the rain on: what a host asks before it
// copies the map's source and makes a pass. `RainPass` itself does not ask it.
bool rain_wanted() noexcept;

// The GPU-mirrored block (shaders/rain.slang), one a view and frame slot.
struct RainParams {
  Mat4 clip_to_eye;
  Mat4 clip_to_ray;
  u32 rect[4] = {};    // the view's rectangle of the colour image
  u32 source[4] = {};  // x, y its region of the visibility buffer, z the colour's storage slot
  Vec4 lattice;        // xy the eye on the sheared plane, zw the slope
  Vec4 shape;          // x the first shell, y a cell's height, z 0, w the veil past the shells
  Vec4 sun;            // xyz towards the sun, w its share
  Vec4 sun_light;      // rgb its light, w 1 with a sky
  Vec4 ambient;        // rgb the stand-in's ambient, w the eye's height over the world's zero
  u32 seed = 0;
  u32 light_count = 0;
  u32 light_grid = 0;  // bytes from `lights`, 0 for none
  u32 pad0 = 0;
  Vec4 levels[k_rain_levels];  // RainLevel
  u64 visibility = 0;
  u64 sky = 0;
  u64 lights = 0;
  u64 pad = 0;
  gfx::OverheadParams overhead;
  Vec4 drops[k_rain_levels * k_rain_classes];  // RainDrop
};

struct RainStats {
  bool active = false;
  Vec2 wind;               // m/s over x and z, as the last frame took it
  f32 reach_m = 0.0f;      // where the last shell ends
  f32 veil_per_km = 0.0f;  // every drop's shadow
  f32 smallest_mm[k_rain_levels] = {};
  renderer::OverheadStats overhead;
  u64 map_source_bytes = 0;
  f32 map_error_m = 0.0f;
  u32 map_meshes_missing = 0;
};

// The rain of one scene, drawn by one renderer. `create` registers the frame pass and `destroy`
// removes it, both between frames. The map's source is taken from the scene before the renderer's
// `GpuScene` frees it (`renderer::build_overhead_source`).
class RainPass {
 public:
  RainPass() noexcept;
  ~RainPass();
  ENGINE_NON_COPYABLE(RainPass);

  bool create(const gfx::Device& device, renderer::SceneRenderer& renderer, const RainDesc& rain,
              renderer::OverheadSource overhead, std::string* error = nullptr);
  void destroy() noexcept;
  bool valid() const noexcept { return renderer_ != nullptr; }
  const RainDesc& desc() const noexcept { return desc_; }
  const RainStats& stats() const noexcept { return stats_; }

 private:
  static bool record_thunk(const renderer::FramePassContext& context, void* user,
                           std::string* error);
  bool record(const renderer::FramePassContext& context, std::string* error);
  bool ensure_buffers(const renderer::FramePassContext& context, std::string* error);

  const gfx::Device* device_ = nullptr;
  renderer::SceneRenderer* renderer_ = nullptr;
  RainDesc desc_;
  RainStats stats_;
  renderer::OverheadMap overhead_;
  struct Pipelines;
  std::unique_ptr<Pipelines> pipelines_;
  Vector<gfx::BufferResource> params_;  // per frame slot: one RainParams per view
  u32 views_ = 0;
};

}  // namespace engine::precipitation
