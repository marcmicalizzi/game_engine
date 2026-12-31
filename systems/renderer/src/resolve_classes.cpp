#include "resolve_classes.h"

#include "renderer_log.h"

#include <domain/gfx/capture.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/dark_room.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/gi_read_one.h>
#include <systems/renderer/highlight_occlusion.h>
#include <systems/renderer/lamp_shadow_maps.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/snow_cover.h>
#include <systems/renderer/standing_water.h>
#include <systems/renderer/sun_disc.h>
#include <systems/renderer/surface_reflect.h>
#include <systems/renderer/texture_hit_floor.h>
#include <systems/renderer/vertex_colors.h>
#include <systems/renderer/view_set.h>
#include <systems/renderer/water_caps.h>
#include <systems/renderer/water_channel_flume.h>
#include <systems/renderer/water_eye.h>
#include <systems/renderer/water_live_detail.h>
#include <systems/renderer/water_live_slope.h>
#include <systems/renderer/water_march.h>
#include <systems/renderer/water_reach.h>
#include <systems/renderer/water_reflect.h>
#include <systems/renderer/water_refract.h>
#include <systems/renderer/wet_surfaces.h>

#include <cstring>
#include <shaders/visibility_resolve_rt_terrain_stochastic_ground.spv.h>
#include <shaders/visibility_resolve_rt_terrain_stochastic_sky.spv.h>
#include <shaders/visibility_resolve_rt_water_ground.spv.h>
#include <shaders/visibility_resolve_rt_water_sky.spv.h>

namespace engine::renderer {

// R373: two classes of two variants, a combination being the variant's four facts as
// `resolve_module_name` reads them, both traced: the layered ground with stochastic mesh materials
// and no water (the village's; the forest's module without water) and the water without the
// layered ground or the stochastic define (`wind-street`'s, R287's stand-in).
const char* resolve_class_module_name(bool shadows, bool water, bool terrain, bool stochastic,
                                      u32 resolve_class) noexcept {
  const bool ground_variant = terrain && stochastic && !water;
  const bool water_variant = water && !terrain && !stochastic;
  if (!shadows || !(ground_variant || water_variant)) return nullptr;
  const bool sky = resolve_class == static_cast<u32>(gfx::ResolveClass::Sky);
  const bool ground = resolve_class == static_cast<u32>(gfx::ResolveClass::Ground);
  if (!sky && !ground) return nullptr;
  if (ground_variant) {
    return sky ? "visibility_resolve_rt_terrain_stochastic_sky"
               : "visibility_resolve_rt_terrain_stochastic_ground";
  }
  return sky ? "visibility_resolve_rt_water_sky" : "visibility_resolve_rt_water_ground";
}

void add_resolve_class_modules(gfx::ShaderLibrary& library) {
#define ENGINE_RESOLVE_CLASS_MODULE(name) \
  library.add_embedded(#name, shaders::k_##name##_spirv, shaders::k_##name##_spirv_size)
  ENGINE_RESOLVE_CLASS_MODULE(visibility_resolve_rt_terrain_stochastic_sky);
  ENGINE_RESOLVE_CLASS_MODULE(visibility_resolve_rt_terrain_stochastic_ground);
  ENGINE_RESOLVE_CLASS_MODULE(visibility_resolve_rt_water_sky);
  ENGINE_RESOLVE_CLASS_MODULE(visibility_resolve_rt_water_ground);
#undef ENGINE_RESOLVE_CLASS_MODULE
}

ResolveClassPlan plan_resolve_classes(const ResolveClassFrame& frame, gfx::PipelineHandle classify,
                                      gfx::PipelineHandle module,
                                      gfx::PipelineHandle plain_module) noexcept {
  ResolveClassPlan plan;
  if (!classify.valid() || !module.valid()) return plan;
  if (frame.mode == ResolveClassMode::Off && frame.one_draw) return plan;
  plan.classify = classify;
  plan.module = module;
  // Every class the classify pass can write is drawn: a class no pixel holds costs its triangle's
  // rejection and nothing else, and a class left out would leave its pixels the clear.
  plan.classes = frame.water ? gfx::k_resolve_class_all
                             : gfx::k_resolve_class_all & ~gfx::k_resolve_class_water_mask;
  if (frame.mode == ResolveClassMode::Modules && frame.water && plain_module.valid() &&
      !frame.open_sea && !frame.underwater && !frame.resample && !frame.measuring) {
    plan.plain = plan.classes & ~gfx::k_resolve_class_water_mask;
    plan.plain_module = plain_module;
  }
  // The mask is a measurement's; with no one draw to fall back to, a mask that leaves nothing is
  // not applied.
  if ((plan.classes & frame.mask) != 0 || frame.one_draw) {
    plan.classes &= frame.mask;
    plan.plain &= frame.mask;
  }
  if (plan.classes == 0) plan = ResolveClassPlan{};
  return plan;
}

namespace {
// R406: a class's draw's zone by view, as the resolve's own are named (scene_renderer.cpp's
// `k_zone_names`): the timer keys zones by name, so a view's draw needs a name of its own.
#define ENGINE_RESOLVE_CLASS_ZONES(c)                                          \
  {"resolve " c,      "resolve " c ".1", "resolve " c ".2", "resolve " c ".3", \
   "resolve " c ".4", "resolve " c ".5", "resolve " c ".6", "resolve " c ".7"}
constexpr const char* k_class_zone_names[gfx::k_resolve_classes][k_max_views] = {
    ENGINE_RESOLVE_CLASS_ZONES("sky"),      ENGINE_RESOLVE_CLASS_ZONES("rigid"),
    ENGINE_RESOLVE_CLASS_ZONES("ground"),   ENGINE_RESOLVE_CLASS_ZONES("masked"),
    ENGINE_RESOLVE_CLASS_ZONES("deformed"), ENGINE_RESOLVE_CLASS_ZONES("water"),
    ENGINE_RESOLVE_CLASS_ZONES("wet")};
#undef ENGINE_RESOLVE_CLASS_ZONES
static_assert(k_max_views == 8, "a class's zone names, one a view");
// R408: seven rows are written above; an eighth class would leave its row's names null, which the
// timer compares by name.
static_assert(gfx::k_resolve_classes == 7, "a class's zone names, one row a class");
}  // namespace

const char* resolve_class_zone_name(u32 resolve_class, u32 view) noexcept {
  return resolve_class < gfx::k_resolve_classes && view < k_max_views
             ? k_class_zone_names[resolve_class][view]
             : "";
}

void record_resolve_class_draws(gfx::CommandList commands, const ResolveClassPlan& plan, u32 x,
                                u32 y, u32 width, u32 height, gfx::GpuTimer* zones, u32 view) {
  const u32 zone_view = view < k_max_views ? view : 0u;
  gfx::Viewport viewport{};
  viewport.x = static_cast<f32>(x);
  viewport.y = static_cast<f32>(y + height);
  viewport.width = static_cast<f32>(width);
  viewport.height = -static_cast<f32>(height);
  const u32 masks[2] = {plan.plain, plan.classes & ~plan.plain};
  const gfx::PipelineHandle pipelines[2] = {plan.plain_module, plan.module};
  for (u32 pass = 0; pass < 2; ++pass) {
    if (masks[pass] == 0) continue;
    if (plan.folded == nullptr || pass == 0) {
      commands.bind_pipeline(gfx::BindPoint::Graphics, pipelines[pass]);
    }
    for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
      if ((masks[pass] & (1u << c)) == 0) continue;
      // R287: the class's own pipeline, where it was made.
      if (plan.folded != nullptr && pass == 1) {
        commands.bind_pipeline(gfx::BindPoint::Graphics,
                               plan.folded[c].valid() ? plan.folded[c] : pipelines[pass]);
      }
      // The triangle's z is 0 and the range is one value, so every fragment's depth is the
      // class's own, exactly: what the classify pass wrote for the class's pixels.
      viewport.min_depth = viewport.max_depth = gfx::resolve_class_depth(c);
      commands.set_viewport(viewport);
      if (zones != nullptr) zones->begin(commands, k_class_zone_names[c][zone_view]);
      commands.draw(3, 1, 0, 0);
      if (zones != nullptr) zones->end(commands);
    }
  }
}

// **The resolve by pixel class** (R151; renderer.md, "The resolve by pixel class"), one frame's
// plan. Under `renderer.resolve.classes` a classify pass writes each pixel's class as depth
// (resolve_classify.slang, through the resolve's own block and tables) and the resolve draws once
// per class, depth-equal, into the same target — the direct path's depth image, which no path with
// a visibility buffer draws into. Off, the plan is empty and the frame is the one it was.
ResolveClassPlan SceneRenderer::plan_frame_classes(u64 frame_index, bool frame_passes_on) const {
  GpuScene& scene = *scene_;
  ResolveClassFrame frame;
  frame.mode = resolve_class_mode_for(resolve_classes_tunable(frame_index), scene.has_masked());
  frame.one_draw = (frame_passes_on ? pipelines_.resolve_linear : pipelines_.resolve).valid();
  frame.water = scene.has_water();
  frame.open_sea = scene.water_open_instance() != gfx::k_no_water_open;
  frame.underwater = frame.water && water_underwater_tunable();
  frame.resample = views_.resample();
  frame.measuring = resolve_stop_tunable(frame_index) != 0;
  frame.mask = resolve_class_measure_tunables().mask;
  const u32 format = frame_passes_on ? 1u : 0u;
  // R287: folded, the sky's own pipeline stands for the module (every scene has the sky class) and
  // each class binds its own.
  const gfx::PipelineHandle* folded = pipelines_.resolve_class_folded[format];
  constexpr u32 k_sky_class = static_cast<u32>(gfx::ResolveClass::Sky);
  const bool fold = folded[k_sky_class].valid();
  ResolveClassPlan plan =
      plan_resolve_classes(frame, pipelines_.classify,
                           fold ? folded[k_sky_class] : pipelines_.resolve_class[format],
                           pipelines_.resolve_class_plain[format]);
  if (fold) plan.folded = folded;
  return plan;
}

// The classify pass, and the resolve's depth-equal pipelines for each colour format the resolve
// draws into. Inside `create_pipelines`' batch they compile beside everything else; from a frame
// pass's first registration, in a batch of their own.
bool SceneRenderer::create_resolve_class_pipelines(bool linear, std::string* error) {
  const ResolveClassMode mode =
      resolve_class_mode_for(resolve_classes_tunable(), scene_->has_masked());
  if (mode == ResolveClassMode::Off || resolved_.direct) return true;
  const gfx::Device& device = *device_;
  gfx::BindlessSet& bindless = scene_->bindless();
  const bool water = scene_->has_water();
  const bool terrain = scene_->has_terrain_materials();
  const bool stochastic = scene_->has_stochastic_materials();
  // R377: the scene's module and specialization from the one choice (scene_pipeline_list.h).
  const ResolvePipelineChoice choice =
      resolve_pipeline_choice(pipeline_facts(), resolved_.shadows, resolve_diagnose_);
  const gfx::Shader* module = shaders_.get(choice.module, error);
  if (module == nullptr) return false;
  // The module without water, for a scene with water (`modules`): the pixels that cannot touch
  // water stop carrying its registers and its tests.
  const gfx::Shader* plain = nullptr;
  if (water && mode != ResolveClassMode::Draws) {  // `modules`, and `cycle`, which draws it too
    plain = shaders_.get(resolve_module_name(resolved_.shadows, false, terrain, stochastic), error);
    if (plain == nullptr) return false;
  }
  gfx::PipelineBatch batch(device);
  if (!pipelines_.classify.valid()) {
    const gfx::Shader* classify =
        shaders_.get(water ? "resolve_classify_water" : "resolve_classify", error);
    if (classify == nullptr) return false;
    gfx::GraphicsPipelineDesc desc;
    desc.vertex = classify->module;
    desc.vertex_entry = "vs_classify";
    desc.fragment = classify->module;
    desc.fragment_entry = "fs_classify";
    desc.layout = bindless.pipeline_layout();
    desc.depth_format = gfx::Format::D32Sfloat;
    desc.depth_test = true;
    desc.depth_write = true;
    desc.depth_compare = gfx::CompareOp::Always;
    if (!gfx::create_graphics_pipeline(device, desc, pipelines_.classify, error)) return false;
  }
  const gfx::Format formats[2] = {desc_.color_format, k_frame_pass_format};
  for (u32 f = 0; f < (linear ? 2u : 1u); ++f) {
    gfx::GraphicsPipelineDesc desc;
    desc.vertex = module->module;
    desc.vertex_entry = "vs_fullscreen";
    desc.fragment = module->module;
    desc.fragment_entry = "fs_resolve";
    desc.layout = bindless.pipeline_layout();
    desc.color_format = formats[f];
    desc.depth_format = gfx::Format::D32Sfloat;
    desc.depth_test = true;
    desc.depth_write = false;
    desc.depth_compare = gfx::CompareOp::Equal;
    // The undiagnosed word the folds add their class to, and the diagnosed one the choice gives.
    const gfx::Specialization spec = resolve_specialization(
        scene_->has_foliage_materials(), light_cap_, scene_->has_specular_materials(),
        scene_->has_reflective_materials(), scene_->has_transmitting_materials(),
        scene_->has_projected_materials());  // R177, R234, R71, R235, R236
    desc.specialization = choice.specialization;  // R283's word folded in
    if (resolve_class_fold_tunable()) {
      // R287: a pipeline a class, the class a constant (`gfx::k_resolve_diagnose_class_shift`),
      // in place of the one class pipeline of the scene's module; the water classes only where
      // the scene has water, as the plan draws them.
      for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
        if (!water && (gfx::k_resolve_class_water_mask & (1u << c)) != 0) continue;
        if (pipelines_.resolve_class_folded[f][c].valid()) continue;
        gfx::GraphicsPipelineDesc folded = desc;
        // R373 (`renderer.resolve.class_module`): a class with a module of its own is drawn by
        // it, the fold slangc's; off, no such module is asked for and nothing of it is loaded.
        const char* own =
            resolve_class_module_tunable()
                ? resolve_class_module_name(resolved_.shadows, water, terrain, stochastic, c)
                : nullptr;
        if (own != nullptr) {
          const gfx::Shader* own_module = shaders_.get(own, error);
          if (own_module == nullptr) return false;
          folded.vertex = folded.fragment = own_module->module;
        } else {
          folded.specialization = resolve_diagnosed(
              spec, resolve_diagnose_ | ((c + 1u) << gfx::k_resolve_diagnose_class_shift));
          // R253: the choice's mirror cut (`resolve_pipeline_choice`), which `spec` predates.
          surface_reflect_cut_specialize(folded.specialization,
                                         resolved_.shadows && scene_->has_reflective_materials());
          // W369: the choice's own switch (`resolve_pipeline_choice`), which `spec` predates.
          if (resolved_.shadows && water && water_refract_objects_tunable())
            folded.specialization.set(gfx::k_spec_water_refract_objects, 1u);
          // W365: a live body's lobe, on the water classes alone, with its switch on.
          water_live_flume_specialize_class(folded.specialization, resolve_diagnose_, c);
          // R274: its flow drawn, on the same classes, with its switch on.
          water_live_detail_specialize_class(folded.specialization, resolve_diagnose_, c);
          // R270: the choice's pane share, on every class.
          if (scene_->gives_transmitted_share())
            folded.specialization.set(gfx::k_spec_transmit_share, 1u);
          // W373: the choice's other water switch, on the water classes alone, off the default.
          water_shore_fade_specialize_class(folded.specialization, c);
          // R462: the walk's constant, on every class, since each is made from the choice's module.
          water_march_specialize(folded.specialization, water, resolved_.shadows);
          // W445: the choice's own rule, on every class: a class shades hits if its module does.
          texture_hit_floor_specialize(
              folded.specialization,
              resolved_.shadows ||
                  water_march_module(water, resolved_.shadows, terrain, stochastic) != nullptr);
          // R330: the same, where the scene holds the table.
          water_wet_reach_specialize_class(folded.specialization, scene_->water_reach().width != 0u,
                                           c);
          // W133: on every class, where an open body carries whitecaps: past the sea's mesh its
          // plane is drawn by the sky's class, and has to show the white the mesh does.
          water_whitecaps_specialize(folded.specialization,
                                     water && water_whitecaps_held(scene_->data()));
          // W370: on every class of a scene with water, the sky's and the ground's included.
          water_underwater_specialize(folded.specialization, water);
          sward_shade_specialize(folded.specialization);     // G245: on every class
          sward_card_law_specialize(folded.specialization);  // G305: the same
          // R458: the same.
          highlight_occlusion_specialize(folded.specialization);
          dark_room_specialize(folded.specialization);  // R576's diagnosis: the same
          // R585: on every class of a resolve that traces.
          gi_resolve_read_one_specialize(folded.specialization, resolved_.shadows);
          // R461: on every class of a resolve that traces nothing.
          lamp_maps_specialize(folded.specialization, resolved_.shadows);
          // R455: the choice's word, which the load read, on every class of a resolve that traces.
          sun_disc_specialize(folded.specialization, resolved_.shadows && sun_disc_on_);
          // R380: the water classes read the pass's planes; where another class's draw meets the
          // open sea it traces, as it did. A class with a module of its own (above) keeps the
          // choice's whole word, this constant with it, so the sky's and the ground's modules read
          // the planes: in a scene with an open sea the pass writes every pixel of them.
          water_reflect_pass_specialize_class(folded.specialization, water && water_reflect_pass_,
                                              c);
          // R244: on every class, where the scene holds colours; R261: where it holds a tint.
          vertex_color_specialize(folded.specialization, scene_->data().vertex_colors.any());
          scene_tint_specialize(folded.specialization, scene_->data().tinted);
          // R464: the choice's lamps that cast no shadow, on every class of a resolve that traces.
          scene_unshadowed_specialize(folded.specialization,
                                      resolved_.shadows && unshadowed_lamps_);
          // W387: the choice's switch for the baked channels' wave, on the water classes alone.
          water_channel_flume_specialize_class(folded.specialization, c);
          scene_coat_specialize(folded.specialization, scene_->has_coated_materials());  // R469
          scene_lamp_pictures_specialize(folded.specialization, lamp_pictures_);         // R459
          scene_wet_specialize(folded.specialization, wet_surfaces_held(scene_->data()));  // W408
          // W409: on every class, as the tint is: no class is known to hold no layered ground.
          scene_standing_water_specialize(folded.specialization,
                                          standing_water_stated(scene_->data().terrain));
          // W410: on every class, where the ground's snow lies on things.
          scene_snow_specialize(folded.specialization, scene_->has_snow_cover());
          decals_specialize(folded.specialization, decals_.any());  // R467: a decal lies on any class
          detail_map_specialize(folded.specialization, scene_->has_detail_maps());  // R468: the same
        }
        if (!gfx::create_graphics_pipeline(device, folded, pipelines_.resolve_class_folded[f][c],
                                           error)) {
          return false;
        }
        if (own != nullptr && f == 0) resolve_classes_own_module_ |= 1u << c;
      }
    } else if (!pipelines_.resolve_class[f].valid() &&
               !gfx::create_graphics_pipeline(device, desc, pipelines_.resolve_class[f], error)) {
      return false;
    }
    if (plain != nullptr && !pipelines_.resolve_class_plain[f].valid()) {
      desc.vertex = desc.fragment = plain->module;
      if (!gfx::create_graphics_pipeline(device, desc, pipelines_.resolve_class_plain[f], error)) {
        return false;
      }
    }
  }
  ENGINE_LOG_INFO(log_renderer, "resolve classes",
                  log::field("mode", mode == ResolveClassMode::Draws     ? "draws"
                                     : mode == ResolveClassMode::Modules ? "modules"
                                                                         : "cycle"),
                  log::field("water", water), log::field("plain_module", plain != nullptr),
                  log::field("linear", linear),
                  log::field("class_fold", resolve_class_fold_tunable()),   // R287
                  log::field("own_modules", resolve_classes_own_module_));  // R373
  return batch.end(error);
}

u32 SceneRenderer::resolve_classes_folded() const noexcept {
  u32 out = 0;
  for (u32 c = 0; c < gfx::k_resolve_classes; ++c)
    out |= pipelines_.resolve_class_folded[0][c].valid() ? 1u << c : 0u;
  return out;
}

bool SceneRenderer::resolve_class_census(ResolveClassCensus& out, std::string* error) {
  out = ResolveClassCensus{};
  if (resolve_classes_drawn_ == 0) {
    if (error != nullptr) *error = "the last frame's resolve drew no classes";
    return false;
  }
  frames_.wait_idle();
  gfx::Capture shot;
  if (!gfx::capture_image(*device_, targets_.depth, gfx::ImageLayout::DepthAttachment, shot,
                          error)) {
    return false;
  }
  const u8* bytes = shot.bytes.data();
  const auto class_at = [&](u32 x, u32 y) noexcept {
    f32 depth = 0.0f;
    std::memcpy(&depth, bytes + (u64{y} * shot.width + x) * sizeof(f32), sizeof(f32));
    // The class's depth to the bit: a sixteenth's multiple is exact, so nothing else is a class.
    const u32 steps = depth > 0.0f && depth < 1.0f
                          ? static_cast<u32>(depth / gfx::k_resolve_class_depth_step + 0.5f)
                          : 0u;
    const u32 c = steps > 0 ? steps - 1 : gfx::k_resolve_classes;
    const f32 expected = gfx::resolve_class_depth(c);
    return c < gfx::k_resolve_classes && std::memcmp(&expected, &depth, sizeof(f32)) == 0
               ? c
               : gfx::k_resolve_classes;
  };
  // A fragment shader runs in 2x2 quads on the target's even pixels: a quad is run once by the
  // one draw, and once by every class's draw that has a pixel in it.
  for (u32 y = 0; y < shot.height; y += 2) {
    for (u32 x = 0; x < shot.width; x += 2) {
      u32 held = 0;
      for (u32 q = 0; q < 4; ++q) {
        const u32 px = x + (q & 1u);
        const u32 py = y + (q >> 1);
        if (px >= shot.width || py >= shot.height) continue;
        const u32 c = class_at(px, py);
        if (c < gfx::k_resolve_classes) {
          ++out.pixels[c];
          held |= 1u << c;
        } else {
          ++out.unclassed;
        }
      }
      ++out.quads_total;
      u32 classes = 0;
      for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
        if ((held & (1u << c)) == 0) continue;
        ++out.quads[c];
        ++classes;
      }
      if (classes > 1) ++out.quads_mixed;
    }
  }
  return true;
}

void SceneRenderer::log_resolve_class_census() {
  ResolveClassCensus census;
  if (!resolve_class_census(census, nullptr)) return;
  u64 quad_draws = 0;
  for (u32 c = 0; c < gfx::k_resolve_classes; ++c)
    quad_draws += census.quads[c];
  ENGINE_LOG_WARN(
      log_renderer, "resolve class census", log::field("sky", census.pixels[0]),
      log::field("rigid", census.pixels[1]), log::field("ground", census.pixels[2]),
      log::field("masked", census.pixels[3]), log::field("deformed", census.pixels[4]),
      log::field("water", census.pixels[5]), log::field("wet", census.pixels[6]),
      log::field("unclassed", census.unclassed), log::field("quads", census.quads_total),
      log::field("quads_mixed", census.quads_mixed), log::field("quad_draws", quad_draws),
      log::field("quads_sky", census.quads[0]), log::field("quads_rigid", census.quads[1]),
      log::field("quads_ground", census.quads[2]), log::field("quads_masked", census.quads[3]),
      log::field("quads_deformed", census.quads[4]), log::field("quads_water", census.quads[5]),
      log::field("quads_wet", census.quads[6]), log::field("drawn", resolve_classes_drawn_),
      log::field("plain", resolve_classes_plain_));
}

}  // namespace engine::renderer
