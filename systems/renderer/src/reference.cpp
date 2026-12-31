#include <core/platform/process.h>
#include <core/time/time.h>
#include <domain/gfx/path_trace.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/requirements.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/water_swash.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/snow_cover.h>
#include <systems/renderer/standing_water.h>
#include <systems/renderer/vertex_colors.h>
#include <systems/renderer/water_live_detail.h>
#include <systems/renderer/water_live_slope.h>
#include <systems/renderer/water_reflect.h>
#include <systems/renderer/wet_surfaces.h>

#include <cstring>
#include <renderer_log.h>
#include <scene_decals.h>
#include <shaders/path_trace.spv.h>
#include <shaders/path_trace_terrain.spv.h>
#include <shaders/path_trace_water.spv.h>

namespace engine::renderer {

namespace {

constexpr gfx::BufferUsage k_address =
    gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
constexpr gfx::BufferUsage k_readable = k_address | gfx::BufferUsage::TransferSrc;

// Copies a device buffer into host memory through a staging buffer and a blocking submission.
// A reference render is not a frame path — it is minutes of dispatches followed by two
// readbacks — so the rule that keeps readbacks out of the frame does not reach here.
bool read_buffer(const gfx::Device& device, const gfx::BufferResource& source, u64 bytes,
                 Vector<u8>& out, std::string* error) {
  gfx::BufferResource staging;
  if (!gfx::create_buffer(device, bytes, gfx::BufferUsage::TransferDst, true, staging, error))
    return false;
  const bool ok = gfx::submit_immediate(
      device,
      [&](gfx::CommandList cb) {
        const gfx::BufferCopy copy{0, 0, bytes};
        cb.copy_buffer(source.buffer, staging.buffer, copy);
      },
      error);
  if (ok) {
    out.resize(static_cast<u32>(bytes));
    std::memcpy(out.data(), staging.mapped, bytes);
  }
  gfx::destroy_buffer(device, staging);
  return ok;
}

// Whether the scene's water can wet its ground (R344).
bool scene_wets_ground(const GpuScene& scene) noexcept {
  return scene.water_shore_count() != 0u || scene.water_live_count() != 0u;
}

}  // namespace

bool reference_available(const ResolvedSettings& resolved, const gfx::Device& device,
                         std::string* why) {
  // The reference traces the structures the *frame* builds, so it needs both the device that can
  // build them and a frame configured to. That is deliberate rather than a limitation worked
  // around: a reference built from its own geometry would be a reference for a different scene.
  const gfx::DeviceFeatures& features = device.features();
  if (!features.cluster_acceleration_structure || !features.ray_query) {
    if (why != nullptr) {
      const std::string sentence = gfx::ray_tracing_degradation(device.caps());
      *why = sentence.empty() ? std::string("has no cluster acceleration structures or ray queries")
                              : "cannot trace rays: " + sentence;
    }
    return false;
  }
  if (!resolved.rt_chain) {
    if (why != nullptr) {
      *why =
          "these settings build no acceleration structures; the reference traces the ones the "
          "frame builds, so ask for --shadows rt or --raster rt";
    }
    return false;
  }
  // R391: the path tracer's tonemap does not carry the white balance's matrix yet, so a reference
  // beside a balanced frame would compare two whites.
  if (resolved.white != gfx::DisplayWhite::Off) {
    if (why != nullptr) {
      *why =
          "the white balance (renderer.display.white, or the scene's sky.white) is not in the path "
          "tracer's tonemap yet; draw the reference with renderer.display.white=off";
    }
    return false;
  }
  // R473: nor does it spread its picture's light.
  if (resolved.glare != Glare::Off) {
    if (why != nullptr) {
      *why =
          "the glare (renderer.display.glare) is not in the path tracer's picture; draw the "
          "reference with renderer.display.glare=off";
    }
    return false;
  }
  // R472: nor the look's curve, so the two pictures would differ by their encodes.
  if (resolved.look) {
    if (why != nullptr) {
      *why =
          "the look (renderer.display.look, or the scene's sky.look) is not in the path tracer's "
          "tonemap yet; draw the reference with renderer.display.look=off";
    }
    return false;
  }
  if (resolved.view_count != 1) {
    if (why != nullptr) {
      *why = "the reference renders one view; surround3 and panini are not supported yet";
    }
    return false;
  }
  return true;
}

ReferenceRenderer::~ReferenceRenderer() { destroy(); }

bool ReferenceRenderer::create(const gfx::Device& device, GpuScene& scene, SceneRenderer& renderer,
                               const Desc& desc, std::string* error) {
  destroy();
  device_ = &device;
  scene_ = &scene;
  renderer_ = &renderer;
  desc_ = desc;

  std::string why;
  if (!reference_available(renderer.settings(), device, &why)) {
    if (error != nullptr) *error = std::string(device.adapter().name) + " " + why;
    destroy();
    return false;
  }
  if (!shaders_.create(&device, error)) {
    destroy();
    return false;
  }
  shaders_.add_embedded("path_trace", shaders::k_path_trace_spirv,
                        shaders::k_path_trace_spirv_size);
  shaders_.add_embedded("path_trace_terrain", shaders::k_path_trace_terrain_spirv,
                        shaders::k_path_trace_terrain_spirv_size);
  shaders_.add_embedded("path_trace_water", shaders::k_path_trace_water_spirv,
                        shaders::k_path_trace_water_spirv_size);
  std::string manifest = desc.shader_manifest;
  if (manifest.empty()) {
    const std::string candidate = platform::executable_directory() + "/../shaders/manifest.json";
    if (io::exists(candidate)) manifest = candidate;
  }
  if (!manifest.empty() && !shaders_.load_manifest(manifest, error)) {
    destroy();
    return false;
  }
  if (!create_pipelines(error) || !create_targets(error)) {
    destroy();
    return false;
  }
  // The block, and the ground's detail behind it (renderer.md, "The sand close up").
  if (!gfx::create_buffer(device, sizeof(gfx::PathTraceParams) + sizeof(gfx::GroundDetailParams),
                          k_address, true, params_, error) ||
      // The lights, and the scene's decals behind them where it has any (R467).
      !gfx::create_buffer(device, trace_lights_bytes(renderer), k_address, true, lights_, error) ||
      !timer_.create(device, 1, 4, error)) {
    destroy();
    return false;
  }
  ENGINE_LOG_INFO(log_renderer, "reference renderer ready", log::field("width", width_),
                  log::field("height", height_));
  return true;
}

gfx::PathTraceParams frame_trace_params(GpuScene& scene, SceneRenderer& renderer,
                                        const Camera& camera, const ReferenceSettings& settings,
                                        const gfx::BufferResource& block,
                                        const gfx::BufferResource& lights) {
  const RenderSettings& resolved = renderer.settings().settings;
  FrameLighting lighting;
  // With a sky, the frame's own: its lights, and its block and tables, which the frame just built
  // and nothing touches until the renderer draws again (sky.h).
  const bool sky = renderer.sky().active() && !settings.uniform_sky;
  if (sky) {
    frame_lighting(scene.data(), renderer.frame_sky(), lighting, camera.position);
  } else {
    frame_lighting(scene.data(), settings.frame_index,
                   lighting_options(resolved, settings.sky_time_s), lighting, camera.position);
  }
  std::memcpy(lights.mapped, lighting.lights, sizeof(lighting.lights));
  if (renderer.decals().any())  // the frame's own centres: one eye
    (void)renderer.decals().write(frame_eye(camera),
                                  static_cast<u8*>(lights.mapped) + k_reference_decals_offset);

  const View& view = renderer.views()[0];
  gfx::PathTraceParams params{};
  params.clip_to_ray = view.clip_to_ray;
  // The frame's space, as the resolve's (ADR-0053): the eye at its origin, and the frame's
  // top-level structure, which the frame just built, in it.
  params.camera = Vec4{0.0f, 0.0f, 0.0f, 0.0f};
  params.eye = gfx::frame_eye(frame_eye(camera));
  params.sky = lighting.sky;
  params.sun = lighting.sun;
  params.ground = lighting.ground;
  params.background = gfx::pack_unorm_rgba8(lighting.sky);
  params.clusters = scene.clusters.address;
  params.mesh = scene.meshes.address;
  params.triangles = scene.triangles.address;
  params.instances = scene.instances.address;
  params.attributes = scene.attributes.address;
  params.extra = scene.extra.address;
  params.extra_vertices = scene.extra_vertices;
  params.materials = scene.materials.address;
  params.cluster_materials = scene.cluster_materials.address;
  // The same rule the resolve follows: a null list means entry i is {0, i}, which is what a
  // frame drawn without the cull pass produces. The reference always runs with culling on
  // (the acceleration structure chain forces it), so this is the cull's own list.
  params.visible = resolved.cull ? scene.visible.address : 0;
  params.hit_entries = scene.hit_entries.address;
  params.lights = lights.address;
  params.width = renderer.width();
  params.height = renderer.height();
  params.light_count = lighting.light_count;
  // The frame's fires and lamps where it uploaded them for the resolve (R346), from the first fire,
  // as a traced hit reads them (R347): the same records, read in place, the fires at this frame's
  // clock. `lighting` above is the frame's leading lights alone, so each is lit once.
  params.lamp_count = renderer.stats().fire_lights + renderer.stats().lamp_lights;
  params.lamps = params.lamp_count != 0 ? renderer.frame_lamps_address() : 0;
  // The ground's wetness (R344), by the words the frame's resolve was given (record_frame): the
  // records, the grids of the place that frame wrote — the one before the next recording's — and
  // the clocks at the same world time.
  if (scene_wets_ground(scene)) {
    const FramePlace drawn = FramePlaces::before(renderer.frame_places().write());
    params.water_shores = scene.water_shores_address();
    params.water_shore_count = scene.water_shore_count();
    if (scene.water_live_count() != 0u) {
      params.water_live = scene.water_live_grid_address(drawn, 0);
      params.water_live_count = params.water_live != 0 ? scene.water_live_count() : 0u;
    }
    params.water_live_flags = scene.water_live_relief() ? gfx::k_water_live_relief : 0u;
    params.water_white_tier = water_white_tier_tunable();
    params.water_time_s = gfx::water_clock(settings.world_time_s);
    params.water_tide_phase = gfx::water_tide_phase(settings.world_time_s);
    params.shadow_flags = wet_ground_flags(settings.frame_index);
  }
  params.scene = scene.tlas_slot();
  params.max_bounces = settings.max_bounces;
  params.seed = settings.seed;
  params.ray_bias = lighting.shadow_bias;
  params.ray_bias_steps = lighting.shadow_bias_steps;
  // The resolve's UV frame, which a world tile's material lookup places its corner in.
  params.terrain_uv_x0_mm = static_cast<i32>(scene.terrain_uv().x0_mm);
  params.terrain_uv_z0_mm = static_cast<i32>(scene.terrain_uv().z0_mm);
  params.terrain_uv_per_mm = static_cast<f32>(1.0 / static_cast<f64>(scene.terrain_uv().size_mm));
  // The frame's own dither (RenderSettings::dither), at the reference's 8-bit output: the noise the
  // resolve put on the same pixel, so the two pictures differ by what was drawn and not by it.
  params.flags = (settings.uniform_sky ? gfx::k_pt_uniform_sky : 0u) |
                 (settings.pixel_center ? gfx::k_pt_pixel_center : 0u) |
                 (resolved.dither ? gfx::k_pt_dither : 0u) |
                 (scene.has_masked() ? gfx::k_pt_alpha_masks : 0u) |
                 (settings.one_lamp ? gfx::k_pt_one_lamp : 0u) |
                 (settings.sun_disc ? gfx::k_pt_sun_disc : 0u);
  params.sky_params = sky ? renderer.sky_params_address() : 0;
  // A furnace is a closed environment and *nothing else*: a furnace with a sun in it does not
  // test energy conservation, it tests the sun. So the flag that makes the environment uniform
  // also puts the sun and the analytic lights out.
  if (settings.uniform_sky) {
    params.sun.w = 0.0f;
    params.light_count = 0;
    params.lamp_count = 0;
    params.lamps = 0;
  }
  // The sand's detail: the block the frame's resolve read, the same numbers and the same wind at
  // the same surface time, which the path tracer draws unfiltered (path_trace.slang says why).
  if (scene.ground_detail()) {
    gfx::GroundDetailParams detail = scene.ground_detail_params();
    // And the resolve's frame, at the same eye (gfx.md, "Far from the origin").
    gfx::ground_detail_frame(detail, camera.position, camera.position);
    std::memcpy(static_cast<u8*>(block.mapped) + sizeof(gfx::PathTraceParams), &detail,
                sizeof(detail));
    params.ground_detail = block.address + sizeof(gfx::PathTraceParams);
  }
  return params;
}

gfx::Specialization trace_specialization(GpuScene& scene, SceneRenderer& renderer, bool wet) {
  // R389: the lamps' webs, where the renderer read one; R244: the meshes' vertex colours, where the
  // scene holds them; R261: the instances' tints, where one is declared; R270: the panes' share,
  // where the load took it; R469: the clear coats, the same; R459: the lamps' pictures, where the
  // renderer throws one; and the shore fade the resolve's water
  // pipelines are keyed by (W373), which decides whether a live film is a sheet. A live sheet's
  // variance is by the resolve's law too: the flume's runs (W365), and the budget of the flow's
  // ripples (R274), which with no footprint here stays in the lobe (water_ground.slang). R468: the
  // detail maps, where a material wears one. With none of them, nor W408's wet surfaces, W409's
  // standing water, W410's snow on things or R467's decals, the tracer is made with no constant, the
  // one it was. R464's is one of them: a lamp that casts no shadow, where the frame lights one,
  // whatever the renderer's own shadows, since the tracer always traces its lamps.
  gfx::Specialization spec;
  if ((renderer.resolve_diagnose() & gfx::k_resolve_diagnose_webs) != 0u)
    spec.set(gfx::k_spec_scene_webs, 1u);
  vertex_color_specialize(spec, scene.data().vertex_colors.any());
  scene_tint_specialize(spec, scene.data().tinted);
  scene_unshadowed_specialize(spec, renderer.unshadowed_lamps());
  if (scene.gives_transmitted_share()) spec.set(gfx::k_spec_transmit_share, 1u);
  water_shore_fade_specialize(spec, wet);
  water_live_flume_specialize(spec, wet, renderer.resolve_diagnose());
  water_live_detail_specialize(spec, wet, renderer.resolve_diagnose());
  scene_coat_specialize(spec, scene.has_coated_materials());
  scene_lamp_pictures_specialize(spec, renderer.lamp_pictures());
  scene_wet_specialize(spec, wet_surfaces_held(scene.data()));
  scene_standing_water_specialize(spec, standing_water_stated(scene.data().terrain));  // W409
  scene_snow_specialize(spec, scene.has_snow_cover());  // W410: the resolve's snow on things
  // R467: the decals' block is behind the tracer's own copy of the lights, not the resolve's.
  if (renderer.decals().any())
    spec.set(gfx::k_spec_scene_decals, static_cast<u32>(k_reference_decals_offset));
  detail_map_specialize(spec, scene.has_detail_maps());
  return spec;
}

u64 trace_lights_bytes(SceneRenderer& renderer) noexcept {
  return k_reference_decals_offset + renderer.decals().room();
}

bool ReferenceRenderer::ground_wets() const noexcept { return scene_wets_ground(*scene_); }

bool ReferenceRenderer::create_pipelines(std::string* error) {
  // R344: a scene whose water can wet its ground traces with the module that reads the wetness, over
  // a layered ground or a plain one; every other scene with the module it always had.
  const bool wet = ground_wets();
  const char* dry = scene_->has_terrain_materials() ? "path_trace_terrain" : "path_trace";
  shader_name_ = wet ? "path_trace_water" : dry;
  const gfx::Shader* shader = shaders_.get(shader_name_, error);
  if (shader == nullptr) return false;
  const gfx::DescriptorSetLayoutHandle set_layout = scene_->bindless().layout();
  const std::span<const gfx::DescriptorSetLayoutHandle> layouts(&set_layout, 1);
  gfx::PipelineBatch batch(*device_);  // the two side by side (pipeline_batch.h)
  const gfx::Specialization spec = trace_specialization(*scene_, *renderer_, wet);
  const bool traced =
      spec.count != 0u
          ? gfx::create_compute_pipeline(*device_, shader->module, "path_trace_main", layouts,
                                         sizeof(u64), spec, trace_, error)
          : gfx::create_compute_pipeline(*device_, shader->module, "path_trace_main", layouts,
                                         sizeof(u64), trace_, error);
  return traced &&
         gfx::create_compute_pipeline(*device_, shader->module, "tonemap_main", layouts,
                                      sizeof(u64), tonemap_, error) &&
         batch.end(error);
}

bool ReferenceRenderer::create_targets(std::string* error) {
  width_ = renderer_->width();
  height_ = renderer_->height();
  gfx::destroy_buffer(*device_, accum_);
  gfx::destroy_buffer(*device_, output_);
  accum_ = gfx::BufferResource{};
  output_ = gfx::BufferResource{};
  gfx::destroy_buffer(*device_, coverage_);
  coverage_ = gfx::BufferResource{};
  const u64 pixels = u64{width_} * height_;
  return gfx::create_buffer(*device_, pixels * 4 * sizeof(f32), k_readable, false, accum_, error) &&
         gfx::create_buffer(*device_, pixels * sizeof(u32), k_readable, false, output_, error) &&
         gfx::create_buffer(*device_, pixels * sizeof(u32), k_address, false, coverage_, error);
}

bool ReferenceRenderer::resize(std::string* error) {
  if (device_ == nullptr) return false;
  if (renderer_->width() == width_ && renderer_->height() == height_) return true;
  renderer_->wait_idle();
  return create_targets(error);
}

void ReferenceRenderer::destroy() noexcept {
  if (device_ == nullptr) return;
  const gfx::Device& device = *device_;
  if (renderer_ != nullptr && renderer_->valid()) renderer_->wait_idle();
  timer_.destroy();
  gfx::destroy_compute_pipeline(device, trace_);
  gfx::destroy_compute_pipeline(device, tonemap_);
  gfx::destroy_buffer(device, accum_);
  gfx::destroy_buffer(device, output_);
  gfx::destroy_buffer(device, coverage_);
  gfx::destroy_buffer(device, params_);
  gfx::destroy_buffer(device, lights_);
  accum_ = gfx::BufferResource{};
  output_ = gfx::BufferResource{};
  coverage_ = gfx::BufferResource{};
  params_ = gfx::BufferResource{};
  lights_ = gfx::BufferResource{};
  shaders_.destroy();
  device_ = nullptr;
  scene_ = nullptr;
  renderer_ = nullptr;
  shader_name_ = "";
  width_ = height_ = 0;
}

bool ReferenceRenderer::render(const Camera& camera, const ReferenceSettings& settings,
                               ReferenceFrame& out, std::string* error, ReferenceProgress progress,
                               void* user) {
  if (device_ == nullptr) {
    if (error != nullptr) *error = "the reference renderer was not created";
    return false;
  }
  if (settings.spp == 0) {
    if (error != nullptr) *error = "spp must be at least 1";
    return false;
  }
  if (!resize(error)) return false;
  const i64 started = time::monotonic_ns();
  out = ReferenceFrame{};
  out.width = width_;
  out.height = height_;

  // **One real-time frame first.** That is what runs the cull pass, fills the visible list, and
  // builds the cluster acceleration structures and the top-level structure over them — the
  // geometry every ray below traces. `lod_px` is the one thing the reference changes about it.
  FrameDesc frame;
  frame.camera = camera;
  frame.frame_index = settings.frame_index;
  frame.world_time_s = settings.world_time_s;
  frame.sky_time_s = settings.sky_time_s;
  frame.lod_px = settings.finest ? 0.0f : -1.0f;
  frame.lod_fade = false;  // its rays have no fade table: the cut without the band
  // Every structure the frame wants, budget or not: the converged picture traces nothing else, and
  // the finest cut is every leaf in view (docs/subsystems/renderer.md, "The ray tracing chain's
  // memory"). The chain returns under its budget on the next real-time frame.
  frame.rt_complete = true;
  // The pose, straight through. The frame writes the deformed-vertex pool from it and builds the
  // acceleration structures from the pool, so every ray below traces the character in the pose the
  // caller's tick produced without this file knowing what a clip is.
  frame.joints = settings.joints;
  frame.instance_joints = settings.instance_joints;
  // Its rays read every material at level 0 (`sample_material`): the texture bound holds the
  // scene's textures whole from this frame on (R172; texture.md, "Levels resident by what the
  // frame samples").
  scene_->texture_bound_whole();
  if (!renderer_->render_offscreen(frame, error)) return false;
  out.visible_pairs = renderer_->stats().visible_pairs();

  gfx::PathTraceParams params =
      frame_trace_params(*scene_, *renderer_, camera, settings, params_, lights_);
  params.accum = accum_.address;
  params.output = output_.address;
  params.coverage = coverage_.address;

  const u32 batch = settings.batch == 0 ? settings.spp : settings.batch;
  const u32 groups_x = gfx::path_trace_group_count(width_);
  const u32 groups_y = gfx::path_trace_group_count(height_);
  const u64 address = params_.address;
  gfx::BindlessSet& bindless = scene_->bindless();

  // Batches rather than one dispatch, for three reasons: progress can be reported, a render can
  // be stopped and still produce a valid (noisier) picture because accumulation is progressive,
  // and no single submission runs long enough to meet the display driver's watchdog. The
  // accumulator is seeded by (pixel, sample index, seed), so the split changes nothing about the
  // image — ten batches of ten samples are the hundred-sample picture, exactly.
  u32 done = 0;
  bool stopped = false;
  while (done < settings.spp && !stopped) {
    const u32 count = batch < settings.spp - done ? batch : settings.spp - done;
    params.spp = count;
    params.sample_base = done;
    std::memcpy(params_.mapped, &params, sizeof(params));
    const bool ok = gfx::submit_immediate(
        *device_,
        [&](gfx::CommandList cb) {
          timer_.begin_frame(cb, 0);  // reads the previous batch's timestamps, resets the pool
          out.trace_ms += timer_.total_ms();
          cb.bind_pipeline(gfx::BindPoint::Compute, trace_.pipeline);
          bindless.bind(cb, gfx::BindPoint::Compute);
          cb.push_constants(trace_.layout, gfx::ShaderStage::Compute, 0, sizeof(u64), &address);
          timer_.begin(cb, "trace");
          cb.dispatch(groups_x, groups_y, 1);
          timer_.end(cb);
        },
        error);
    if (!ok) return false;
    done += count;
    out.samples = done;
    if (progress != nullptr && !progress(done, settings.spp, user)) stopped = true;
  }

  // The accumulator to bytes, through the display transform the resolve ends on.
  params.spp = 0;
  std::memcpy(params_.mapped, &params, sizeof(params));
  if (!gfx::submit_immediate(
          *device_,
          [&](gfx::CommandList cb) {
            timer_.begin_frame(cb, 0);  // the last trace batch's timestamps
            out.trace_ms += timer_.total_ms();
            cb.bind_pipeline(gfx::BindPoint::Compute, tonemap_.pipeline);
            bindless.bind(cb, gfx::BindPoint::Compute);
            cb.push_constants(tonemap_.layout, gfx::ShaderStage::Compute, 0, sizeof(u64), &address);
            cb.dispatch(groups_x, groups_y, 1);
          },
          error)) {
    return false;
  }

  const u64 pixels = u64{width_} * height_;
  Vector<u8> bytes;
  if (!read_buffer(*device_, accum_, pixels * 4 * sizeof(f32), bytes, error)) return false;
  out.hdr.resize(static_cast<u32>(pixels * 4));
  {
    const auto* values = reinterpret_cast<const f32*>(bytes.data());
    for (u64 p = 0; p < pixels; ++p) {
      const u32 base = static_cast<u32>(p * 4);
      const f32 samples = values[base + 3];
      const f32 scale = samples > 0.0f ? 1.0f / samples : 0.0f;
      out.hdr[base + 0] = values[base + 0] * scale;
      out.hdr[base + 1] = values[base + 1] * scale;
      out.hdr[base + 2] = values[base + 2] * scale;
      out.hdr[base + 3] = samples;
    }
  }
  if (!read_buffer(*device_, output_, pixels * sizeof(u32), bytes, error)) return false;
  out.color.resize(static_cast<u32>(pixels * 4));
  std::memcpy(out.color.data(), bytes.data(), pixels * 4);
  out.seconds = static_cast<f64>(time::monotonic_ns() - started) / 1.0e9;
  return true;
}

}  // namespace engine::renderer
