#include <core/schema/json_reflect.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/shader_library.h>
#include <domain/gfx/wind.h>
#include <foundation/tunables/tunables.h>
#include <systems/precipitation/precipitation.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene_renderer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <schemas/precipitation.h>
#include <shaders/rain.spv.h>
#include <span>
#include <utility>

namespace engine::precipitation {

namespace {

constexpr gfx::BufferUsage k_address =
    gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;

// Read by a host before it makes a pass: off, the default, the scene's rain costs what a scene
// without one does.
tunables::Bool rain_on{"precipitation.rain", false, "Draw the rain a scene's sky names."};

u32 groups(u32 n) { return (n + 7) / 8; }

bool refuse(std::string* error, const char* why) {
  if (error != nullptr) *error = why;
  return false;
}

// The wind the drops lean with: the session's live wind when it has one, else the scene's own at the
// sky's hour, else none. The free wind 10 m up: a street's own wind is not read (W407, stage one).
Vec2 rain_wind(const renderer::GpuScene& scene) noexcept {
  const auto& now = scene.wind_stats();
  const f64 speed = now.live.set ? now.live.mean_m_s : now.scene_mean_m_s;
  const f64 to_deg = now.live.set ? now.live.to_deg : now.scene_to_deg;
  if (!(speed > 0.0)) return Vec2{};
  const Vec2 to = gfx::wind_unit(to_deg);
  return Vec2{to.x * static_cast<f32>(speed), to.y * static_cast<f32>(speed)};
}

}  // namespace

bool rain_wanted() noexcept { return rain_on.get(); }

bool read_precipitation(const JsonValue& block, RainDesc& out, bool& falls, std::string* error) {
  out = RainDesc{};
  falls = false;
  if (block.is_null()) return true;
  scene::Precipitation precipitation;
  schema::ReadContext ctx;
  if (!schema::from_json(precipitation, block, ctx) || !ctx.ok()) {
    if (error != nullptr) {
      std::string text;
      for (const schema::Diagnostic& d : ctx.diagnostics) {
        if (!text.empty()) text += "; ";
        text += d.path.empty() ? d.message : "sky.precipitation." + d.path + ": " + d.message;
      }
      *error = text.empty() ? std::string("sky.precipitation: not an engine.scene.Precipitation")
                            : text;
    }
    return false;
  }
  if (!precipitation.rain.has_value()) return true;
  const scene::Rain& rain = *precipitation.rain;
  if (!(rain.rate_mm_h >= 0.0f && rain.rate_mm_h <= 200.0f))
    return refuse(error, "sky.precipitation.rain.rate_mm_h: within 0 and 200 millimetres an hour");
  if (!(rain.exposure_s >= 0.0005f && rain.exposure_s <= 0.1f))
    return refuse(error, "sky.precipitation.rain.exposure_s: within 0.0005 and 0.1 seconds");
  if (!(rain.sun >= 0.0f && rain.sun <= 1.0f))
    return refuse(error, "sky.precipitation.rain.sun: a share, within 0 and 1");
  out.rate_mm_h = rain.rate_mm_h;
  out.seed = rain.seed;
  out.exposure_s = rain.exposure_s;
  out.sun = rain.sun;
  falls = rain.rate_mm_h > 0.0f;
  return true;
}

struct RainPass::Pipelines {
  gfx::ComputePipeline rain;
  // The pass body's push blocks, one per view: the graph records it after `record` returns.
  u64 push[renderer::k_max_views] = {};
};

RainPass::RainPass() noexcept = default;
RainPass::~RainPass() { destroy(); }

bool RainPass::create(const gfx::Device& device, renderer::SceneRenderer& renderer,
                      const RainDesc& rain, renderer::OverheadSource overhead,
                      std::string* error) {
  destroy();
  if (!(rain.rate_mm_h > 0.0f)) return refuse(error, "rain: a rate over 0");
  device_ = &device;
  desc_ = rain;
  stats_ = RainStats{};
  stats_.map_source_bytes = overhead.bytes();
  stats_.map_error_m = overhead.error_m;
  stats_.map_meshes_missing = overhead.meshes_missing;
  overhead_.create(std::move(overhead));
  gfx::ShaderLibrary& shaders = renderer.shaders();
  shaders.add_embedded("rain", shaders::k_rain_spirv, shaders::k_rain_spirv_size);
  const gfx::Shader* shader = shaders.get("rain", error);
  if (shader == nullptr) {
    destroy();
    return false;
  }
  pipelines_ = std::make_unique<Pipelines>();
  const gfx::DescriptorSetLayoutHandle set_layout = renderer.scene().bindless().layout();
  const std::span<const gfx::DescriptorSetLayoutHandle> sets(&set_layout, 1);
  if (!gfx::create_compute_pipeline(device, shader->module, "rain_main", sets, sizeof(u64),
                                    pipelines_->rain, error) ||
      !renderer.add_frame_pass(renderer::FramePassStage::AfterResolve, &RainPass::record_thunk,
                               this, "rain", error)) {
    destroy();
    return false;
  }
  renderer_ = &renderer;
  return true;
}

void RainPass::destroy() noexcept {
  if (renderer_ != nullptr) {
    renderer_->remove_frame_pass(&RainPass::record_thunk, this);  // waits for the device
    renderer_ = nullptr;
  }
  if (device_ != nullptr) {
    if (pipelines_ != nullptr) gfx::destroy_compute_pipeline(*device_, pipelines_->rain);
    for (gfx::BufferResource& b : params_)
      gfx::destroy_buffer(*device_, b);
    overhead_.destroy(*device_);
  }
  pipelines_.reset();
  params_.clear();
  views_ = 0;
  stats_.active = false;
  device_ = nullptr;
}

bool RainPass::record_thunk(const renderer::FramePassContext& context, void* user,
                            std::string* error) {
  return static_cast<RainPass*>(user)->record(context, error);
}

// The first frame makes the per-slot blocks; a frame after it makes nothing.
bool RainPass::ensure_buffers(const renderer::FramePassContext& c, std::string* error) {
  if (views_ == c.view_count && params_.size() == c.frames_in_flight) return true;
  for (gfx::BufferResource& b : params_)
    gfx::destroy_buffer(*device_, b);
  params_.clear();
  views_ = c.view_count;
  params_.resize(c.frames_in_flight);
  for (gfx::BufferResource& b : params_) {
    if (!gfx::create_buffer(*device_, u64{sizeof(RainParams)} * views_, k_address, true, b, error))
      return false;
  }
  return true;
}

bool RainPass::record(const renderer::FramePassContext& c, std::string* error) {
  if (!ensure_buffers(c, error)) return false;
  const renderer::GpuScene& scene = renderer_->scene();
  const Vec2 wind = rain_wind(scene);
  const RainFrame now = rain_frame(desc_, c.eye_world, wind, c.world_time_s);
  gfx::OverheadParams overhead;
  gfx::RgBuffer rg_overhead;
  if (!overhead_.record(*device_, scene, renderer_->stats().tiles.changes, c.eye_world, c.slot,
                        c.frames_in_flight, *c.graph, c.timer, overhead, rg_overhead, error))
    return false;
  stats_.active = true;
  stats_.wind = wind;
  stats_.reach_m = now.shell_m * static_cast<f32>(1u << (k_rain_levels - 1));
  stats_.veil_per_km = now.veil_per_m * 1000.0f;
  for (u32 l = 0; l < k_rain_levels; ++l)
    stats_.smallest_mm[l] = now.levels[l].smallest_mm;
  stats_.overhead = overhead_.stats();

  const bool sky = c.sky_params != 0;
  u8* bytes = static_cast<u8*>(params_[c.slot].mapped);
  u32 rect_w[renderer::k_max_views] = {};
  u32 rect_h[renderer::k_max_views] = {};
  bool skip[renderer::k_max_views] = {};
  const u32 views = std::min<u32>(c.view_count, renderer::k_max_views);
  for (u32 v = 0; v < views; ++v) {
    const renderer::FramePassView& view = c.views[v];
    rect_w[v] = view.width;
    rect_h[v] = view.height;
    skip[v] = view.panini;  // a resampled view's region is not its picture
    RainParams p;
    p.clip_to_eye = view.clip_to_eye;
    p.clip_to_ray = view.clip_to_ray;
    p.rect[0] = view.x;
    p.rect[1] = view.y;
    p.rect[2] = view.width;
    p.rect[3] = view.height;
    p.source[0] = view.source_width;
    p.source[1] = view.source_height;
    p.source[2] = c.color_storage;
    p.lattice = Vec4{now.origin.x, now.origin.y, now.slope.x, now.slope.y};
    p.shape = Vec4{now.shell_m, now.cell_m, 0.0f, now.veil_per_m};
    p.sun = Vec4{c.sun_direction, desc_.sun};
    p.sun_light = Vec4{c.sun_light, sky ? 1.0f : 0.0f};
    p.ambient = Vec4{c.ambient, static_cast<f32>(c.eye_world.y)};
    p.seed = desc_.seed;
    p.light_count = c.light_count;
    p.light_grid = c.light_grid;
    for (u32 l = 0; l < k_rain_levels; ++l) {
      const RainLevel& level = now.levels[l];
      p.levels[l] = Vec4{level.column_m, level.fill, level.veil_per_m, 0.0f};
    }
    p.visibility = view.visibility;
    p.sky = c.sky_params;
    p.lights = c.light_count > 0 ? c.lights : 0;
    p.overhead = overhead;
    for (u32 d = 0; d < k_rain_levels * k_rain_classes; ++d) {
      const RainDrop& drop = now.drops[d];
      p.drops[d] = Vec4{drop.diameter_m, drop.streak_m, drop.phase_m, drop.opacity};
    }
    std::memcpy(bytes + usize{sizeof(RainParams)} * v, &p, sizeof(p));
    pipelines_->push[v] = params_[c.slot].address + u64{sizeof(RainParams)} * v;
  }

  const gfx::RgBuffer visibility = c.visibility;
  const gfx::RgImage color = c.color;
  const gfx::RgBuffer sky_transmittance = c.sky.transmittance;
  const gfx::RgBuffer sky_frame = c.sky.frame;
  gfx::GpuTimer* timer = c.timer;
  gfx::BindlessSet* bindless = c.bindless;
  Pipelines* pipes = pipelines_.get();
  c.graph->add_pass(
      "rain", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        b.read(visibility, gfx::Access::ComputeRead);
        b.read(rg_overhead, gfx::Access::ComputeRead);
        if (sky) {
          b.read(sky_transmittance, gfx::Access::ComputeRead);
          b.read(sky_frame, gfx::Access::ComputeRead);
        }
        b.write(color, gfx::Access::ComputeReadWrite);
      },
      [pipes, timer, bindless, views, rect_w, rect_h, skip](gfx::CommandList cb,
                                                            gfx::RenderGraph&) {
        timer->begin(cb, "rain");
        cb.bind_pipeline(gfx::BindPoint::Compute, pipes->rain.pipeline);
        bindless->bind(cb, gfx::BindPoint::Compute);
        for (u32 v = 0; v < views; ++v) {
          if (skip[v]) continue;
          cb.push_constants(pipes->rain.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                            &pipes->push[v]);
          cb.dispatch(groups(rect_w[v]), groups(rect_h[v]), 1);
        }
        timer->end(cb);
      });
  return true;
}

}  // namespace engine::precipitation
