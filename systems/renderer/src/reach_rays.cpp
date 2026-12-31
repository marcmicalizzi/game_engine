// The reach census's rays (reach_rays.h; W430), and the census's half of it: the frame's runs and
// marks into the counter (`VisibleCensus::count_reach`).
#include <core/platform/process.h>
#include <domain/gfx/ground_detail.h>
#include <domain/gfx/path_trace.h>
#include <domain/gfx/requirements.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/reach_census.h>
#include <systems/renderer/reach_rays.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/settings.h>

#include <algorithm>
#include <cstring>
#include <renderer_log.h>
#include <shaders/path_trace_reach.spv.h>
#include <utility>

namespace engine::renderer {

namespace {

constexpr gfx::BufferUsage k_address =
    gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;

}  // namespace

u32 device_cluster_count(const GpuScene& scene) noexcept {
  return static_cast<u32>(scene.clusters.size / sizeof(geometry::ClusterDesc));
}

ReachRays::~ReachRays() { destroy(); }

bool ReachRays::available(const ResolvedSettings& resolved, const gfx::Device& device,
                          std::string* why) {
  const gfx::DeviceFeatures& features = device.features();
  if (!features.cluster_acceleration_structure || !features.ray_query) {
    if (why != nullptr) {
      const std::string sentence = gfx::ray_tracing_degradation(device.caps());
      *why = sentence.empty() ? std::string("no cluster acceleration structures or ray queries")
                              : sentence;
    }
    return false;
  }
  if (!resolved.rt_chain) {
    if (why != nullptr) *why = "these settings build no acceleration structures";
    return false;
  }
  if (resolved.view_count != 1) {
    if (why != nullptr) *why = "the reach census's rays are one view's";
    return false;
  }
  return true;
}

bool ReachRays::create(const gfx::Device& device, GpuScene& scene, SceneRenderer& renderer,
                       std::string* error) {
  destroy();
  device_ = &device;
  if (!shaders_.create(&device, error)) {
    destroy();
    return false;
  }
  shaders_.add_embedded("path_trace_reach", shaders::k_path_trace_reach_spirv,
                        shaders::k_path_trace_reach_spirv_size);
  const std::string manifest = platform::executable_directory() + "/../shaders/manifest.json";
  if (io::exists(manifest) && !shaders_.load_manifest(manifest, error)) {
    destroy();
    return false;
  }
  const gfx::Shader* shader = shaders_.get("path_trace_reach", error);
  if (shader == nullptr) {
    destroy();
    return false;
  }
  const gfx::DescriptorSetLayoutHandle set_layout = scene.bindless().layout();
  const std::span<const gfx::DescriptorSetLayoutHandle> layouts(&set_layout, 1);
  // The scene's own constants, as the reference tracer's: a hit's material decides where the next
  // ray goes. Never the wet module's.
  const gfx::Specialization spec = trace_specialization(scene, renderer, false);
  const bool made = spec.count != 0u
                        ? gfx::create_compute_pipeline(device, shader->module, "path_trace_main",
                                                       layouts, sizeof(u64), spec, trace_, error)
                        : gfx::create_compute_pipeline(device, shader->module, "path_trace_main",
                                                       layouts, sizeof(u64), trace_, error);
  if (!made ||
      !gfx::create_buffer(device, sizeof(gfx::PathTraceParams) + sizeof(gfx::GroundDetailParams),
                          k_address, true, params_, error) ||
      !gfx::create_buffer(device, trace_lights_bytes(renderer), k_address, true, lights_, error) ||
      !fit(device_cluster_count(scene), error)) {
    destroy();
    return false;
  }
  return true;
}

bool ReachRays::fit(u32 clusters, std::string* error) {
  clusters = std::max(clusters, 1u);
  if (clusters == clusters_) return true;
  gfx::destroy_buffer(*device_, marks_);
  gfx::destroy_buffer(*device_, staging_);
  marks_ = gfx::BufferResource{};
  staging_ = gfx::BufferResource{};
  clusters_ = 0;
  const u64 bytes = u64{clusters} * sizeof(u32);
  if (!gfx::create_buffer(*device_, bytes,
                          k_address | gfx::BufferUsage::TransferSrc | gfx::BufferUsage::TransferDst,
                          false, marks_, error) ||
      !gfx::create_buffer(*device_, bytes, gfx::BufferUsage::TransferDst, true, staging_, error)) {
    return false;
  }
  clusters_ = clusters;
  return true;
}

void ReachRays::destroy() noexcept {
  if (device_ == nullptr) return;
  const gfx::Device& device = *device_;
  gfx::destroy_compute_pipeline(device, trace_);
  gfx::destroy_buffer(device, params_);
  gfx::destroy_buffer(device, lights_);
  gfx::destroy_buffer(device, marks_);
  gfx::destroy_buffer(device, staging_);
  params_ = gfx::BufferResource{};
  lights_ = gfx::BufferResource{};
  marks_ = gfx::BufferResource{};
  staging_ = gfx::BufferResource{};
  shaders_.destroy();
  clusters_ = 0;
  device_ = nullptr;
}

bool ReachRays::trace(GpuScene& scene, SceneRenderer& renderer, const FrameDesc& frame,
                      std::string* error) {
  if (device_ == nullptr) {
    if (error != nullptr) *error = "the reach census's rays were not created";
    return false;
  }
  if (!fit(device_cluster_count(scene), error)) return false;
  ReferenceSettings settings;
  settings.spp = 1;
  settings.max_bounces = 1;  // the first hit's light and one bounce with its own, as the frame's
  settings.pixel_center = true;  // the camera's ray where the rasterizers sample
  // The bounce's directions change frame by frame, as the frame's own do.
  settings.seed = static_cast<u32>(frame.frame_index) + 1u;
  settings.frame_index = frame.frame_index;
  settings.world_time_s = frame.world_time_s;
  settings.sky_time_s = frame.sky_time_s;
  // R455: over the sun's disc where the frame's rays are, or what only a penumbra reaches is missed.
  settings.sun_disc = renderer.settings().shadows && renderer.pipeline_facts().sun_disc;
  gfx::PathTraceParams params =
      frame_trace_params(scene, renderer, frame.camera, settings, params_, lights_);
  params.output = marks_.address;
  params.background = clusters_;  // path_trace_reach.slang: how many words `output` holds
  params.spp = 1;
  params.sample_base = 0;
  std::memcpy(params_.mapped, &params, sizeof(params));

  const u64 address = params_.address;
  gfx::BindlessSet& bindless = scene.bindless();
  const u32 groups_x = gfx::path_trace_group_count(params.width);
  const u32 groups_y = gfx::path_trace_group_count(params.height);
  // Three submissions, each waited for, as the reference tracer's read-backs are: the marks
  // cleared, the rays, and the copy the host reads.
  return gfx::submit_immediate(
             *device_,
             [&](gfx::CommandList cb) { cb.fill_buffer(marks_.buffer, 0, marks_.size, 0u); },
             error) &&
         gfx::submit_immediate(
             *device_,
             [&](gfx::CommandList cb) {
               cb.bind_pipeline(gfx::BindPoint::Compute, trace_.pipeline);
               bindless.bind(cb, gfx::BindPoint::Compute);
               cb.push_constants(trace_.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                                 &address);
               cb.dispatch(groups_x, groups_y, 1);
             },
             error) &&
         gfx::submit_immediate(
             *device_,
             [&](gfx::CommandList cb) {
               const gfx::BufferCopy copy{0, 0, u64{clusters_} * sizeof(u32)};
               cb.copy_buffer(marks_.buffer, staging_.buffer, copy);
             },
             error);
}

// ---- the census's half --------------------------------------------------------------------------

// Every shadow cascade's run into the staging buffer. A lamp's map's run, behind the cascades', has
// no count of its own in the statistics and is not read (`Stats::lamp_map_pairs` is their sum).
bool VisibleCensus::copy_cascades(const GpuScene& scene, const Stats& stats, u64& entries,
                                  std::string* error) {
  gfx::BufferCopy regions[gfx::k_max_shadow_cascades];
  u32 region_count = 0;
  u64 cursor = 0;
  for (u32 c = 0; c < scene.shadow_cascades() && c < gfx::k_max_shadow_cascades; ++c) {
    const u64 bytes = u64{stats.shadow_pairs_per_cascade[c]} * 8;
    if (bytes == 0) continue;
    const u64 source = u64{scene.cascade_base(c)} * 8;
    if (source + bytes > scene.visible.size || cursor + bytes > staging_.size) {
      if (error != nullptr) *error = "a cascade's run is longer than the visible list";
      return false;
    }
    regions[region_count++] = gfx::BufferCopy{source, cursor, bytes};
    cursor += bytes;
  }
  if (region_count > 0) {
    const gfx::BufferHandle from = scene.visible.buffer;
    const gfx::BufferHandle to = staging_.buffer;
    const bool ok = gfx::submit_immediate(
        *device_,
        [&](gfx::CommandList commands) {
          commands.copy_buffer(from, to, std::span<const gfx::BufferCopy>(regions, region_count));
        },
        error);
    if (!ok) return false;
  }
  entries = cursor / 8;
  return true;
}

bool VisibleCensus::count_reach(GpuScene& scene, SceneRenderer& renderer, const FrameDesc& frame,
                                std::string* error) {
  if (!census_reach_tunable()) return true;
  const Stats& stats = renderer.stats();
  if (device_ == nullptr || !staging_.buffer.valid() || scene.visible.size > staging_.size) {
    if (error != nullptr) *error = "the census was not created for this visible list";
    return false;
  }
  if (!reach_.ready()) {
    const SceneData& data = scene.data();
    ReachTables tables;
    if (!build_reach_tables(
            data.lod,
            std::span<const geometry::ClusterMeshPart>(data.parts.data(), data.parts.size()),
            data.pages, renderer.settings().rt_chain, tables, error)) {
      return false;
    }
    reach_.reset(std::move(tables), device_cluster_count(scene));
    std::string why;
    if (ReachRays::available(renderer.settings(), *device_, &why)) {
      if (!reach_rays_.create(*device_, scene, renderer, error)) return false;
    } else {
      ENGINE_LOG_INFO(log_renderer, "reach census traces no rays", log::field("why", why));
    }
  }
  if (device_cluster_count(scene) > reach_.device_clusters()) {
    if (error != nullptr) *error = "the scene's cluster array grew under the reach census";
    return false;
  }
  reach_.begin_frame();
  const auto entries = [this](u64 count) {
    return std::span<const u32>(static_cast<const u32*>(staging_.mapped),
                                static_cast<usize>(count * 2));
  };
  u64 count = 0;
  if (!copy_runs(scene, stats, false, count, error)) return false;
  reach_.add(entries(count), k_reach_drawn);
  if (!copy_runs(scene, stats, true, count, error)) return false;
  reach_.add(entries(count), k_reach_caster);
  if (!copy_cascades(scene, stats, count, error)) return false;
  reach_.add(entries(count), k_reach_cascade);
  if (reach_rays_.valid()) {
    if (!reach_rays_.trace(scene, renderer, frame, error)) return false;
    reach_.add_marks(reach_rays_.marks());
  }
  const ReachFrame& one = reach_.end_frame();
  const auto pages = [&one](ReachClass c) { return one.reach.pages[static_cast<u32>(c)]; };
  const auto clusters = [&one](ReachClass c) { return one.reach.clusters[static_cast<u32>(c)]; };
  ENGINE_LOG_INFO(
      log_renderer, "reach census", log::field("frame", reach_.frames() - 1),
      log::field("drawn", clusters(ReachClass::drawn).count),
      log::field("drawn_pages", pages(ReachClass::drawn).count),
      log::field("drawn_page_bytes", pages(ReachClass::drawn).bytes),
      log::field("caster_only", clusters(ReachClass::caster_only).count),
      log::field("caster_only_pages", pages(ReachClass::caster_only).count),
      log::field("caster_only_page_bytes", pages(ReachClass::caster_only).bytes),
      log::field("rays", one.rays), log::field("hit", clusters(ReachClass::hit).count),
      log::field("hit_pages", pages(ReachClass::hit).count),
      log::field("caster_only_unhit_page_bytes", pages(ReachClass::caster_only_unhit).bytes));
  return true;
}

}  // namespace engine::renderer
