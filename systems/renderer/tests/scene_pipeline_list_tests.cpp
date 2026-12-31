// A scene's pipelines as one list (roadmap R377; scene_pipeline_list.h; renderer.md, "Where
// pipelines are created"; docs/experiments/pipelines-before-the-first-frame.md, section 1). What
// must hold, by counts and names and never by a clock: the device's creations at a load are the
// list the scene's facts, the resolved settings and the load's settings give, entry for entry;
// none is made after the first frame; and a frame pass registered after it is counted late, by
// exactly what its registration adds to the list. The off-device cases hold the list's own rules.

#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/cluster_acceleration.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/dispatch.h>
#include <domain/gfx/flora_motion.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/highlight_occlusion.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/sun_disc.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/frame_pass.h>
#include <systems/renderer/gi_read_one.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/highlight_occlusion.h>
#include <systems/renderer/live_fit.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/sun_disc.h>
#include <systems/renderer/surface_reflect.h>
#include <systems/renderer/texture_hit_floor.h>
#include <systems/renderer/water_live_detail.h>
#include <systems/renderer/water_live_slope.h>
#include <systems/renderer/water_march.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 256;
constexpr u32 k_height = 144;

// The early compile's case's heightfield: no water, no layered ground, no generated mesh, no sky.
SceneDesc hills() {
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 65;
  desc.cache = false;
  return desc;
}

FrameDesc looking() {
  FrameDesc frame;
  const Vec3 eye{0.0f, 3.0f, 0.0f};
  const Vec3 towards = normalize(Vec3{0.35f, -0.12f, -1.0f});
  frame.camera.position = absolute(WorldPos::origin(), eye);
  frame.camera.target = absolute(WorldPos::origin(), eye + towards * 100.0f);
  frame.camera.fov_y = 60.0f * 3.14159265f / 180.0f;
  frame.camera.znear = 0.05f;
  frame.dt_s = 1.0 / 60.0;
  return frame;
}

bool before(const ScenePipeline& a, const ScenePipeline& b) {
  return a.shader != b.shader ? a.shader < b.shader : a.entry < b.entry;
}

void sort_list(Vector<ScenePipeline>& list) { std::sort(list.begin(), list.end(), &before); }

u32 count_of(const Vector<ScenePipeline>& list, const char* shader) {
  u32 n = 0;
  for (const ScenePipeline& p : list)
    n += p.shader == shader ? 1u : 0u;
  return n;
}

// A frame pass that draws nothing: what a host's late registration looks like to the renderer.
bool nothing(const FramePassContext& /*context*/, void* /*user*/, std::string* /*error*/) {
  return true;
}

}  // namespace

TEST_CASE("renderer: a scene's pipeline list follows its facts and its settings") {
  ResolvedSettings resolved;  // the defaults: no chain, no ray path, no maps
  ScenePipelineOptions options;
  ScenePipelineFacts plain;
  const Vector<ScenePipeline> base = scene_pipeline_list(plain, resolved, options);
  CHECK(count_of(base, "sky_luts") == 0);
  CHECK(count_of(base, "overlay") == 2);
  CHECK(count_of(base, "cluster_cull") == 8);

  // A sky adds its five tables and nothing else.
  ScenePipelineFacts sky = plain;
  sky.sky = true;
  const Vector<ScenePipeline> with_sky = scene_pipeline_list(sky, resolved, options);
  CHECK(with_sky.size() == base.size() + 5);
  CHECK(count_of(with_sky, "sky_luts") == 5);
  // A sky that declares a glow adds its transfer and its rows (W350); a glow with no sky, none.
  ScenePipelineFacts glow = sky;
  glow.sky_glow = true;
  CHECK(count_of(scene_pipeline_list(glow, resolved, options), "sky_luts") == 7);
  ScenePipelineFacts no_sky_glow = plain;
  no_sky_glow.sky_glow = true;
  CHECK(count_of(scene_pipeline_list(no_sky_glow, resolved, options), "sky_luts") == 0);

  // The chain's records: the cached variant and the cache's four beside the plain variant.
  ResolvedSettings chain = resolved;
  chain.rt_chain = true;
  const Vector<ScenePipeline> plain_chain = scene_pipeline_list(plain, chain, options);
  ScenePipelineFacts cached = plain;
  cached.rt_cache = true;
  const Vector<ScenePipeline> cached_chain = scene_pipeline_list(cached, chain, options);
  CHECK(count_of(plain_chain, "clas_records") == 9);
  CHECK(count_of(cached_chain, "clas_records") == 9 + 8 + 4);

  // A frame pass adds the linear resolve and the encode.
  ScenePipelineOptions passes = options;
  passes.frame_passes = true;
  const Vector<ScenePipeline> with_passes = scene_pipeline_list(plain, resolved, passes);
  CHECK(with_passes.size() == base.size() + 2);
  CHECK(count_of(with_passes, "frame_encode") == 1);
  // The edge filter is the encode's second module in the first's place, and none beside it (R478);
  // without a linear image there is no encode, whatever the setting says.
  ResolvedSettings edges = resolved;
  edges.edge_filter = true;
  const Vector<ScenePipeline> with_edges = scene_pipeline_list(plain, edges, passes);
  CHECK(with_edges.size() == with_passes.size());
  CHECK(count_of(with_edges, "frame_encode_edges") == 1);
  CHECK(count_of(with_edges, "frame_encode") == 0);
  CHECK(count_of(with_passes, "frame_encode_edges") == 0);
  CHECK(count_of(scene_pipeline_list(plain, edges, options), "frame_encode_edges") == 0);

  // A look (R472) is the encode's other fragment module, and no pipeline more.
  ResolvedSettings look = resolved;
  look.look = true;
  const Vector<ScenePipeline> with_look = scene_pipeline_list(plain, look, passes);
  CHECK(with_look.size() == with_passes.size());
  CHECK(count_of(with_look, "frame_encode") == 0);
  CHECK(count_of(with_look, "frame_encode+frame_encode_look") == 1);

  // With the filter as well, the one module that has both, in the same place: neither alone.
  ResolvedSettings look_edges = look;
  look_edges.edge_filter = true;
  const Vector<ScenePipeline> with_both = scene_pipeline_list(plain, look_edges, passes);
  CHECK(with_both.size() == with_passes.size());
  CHECK(count_of(with_both, "frame_encode+frame_encode_look_edges") == 1);
  CHECK(count_of(with_both, "frame_encode+frame_encode_look") == 0);
  CHECK(count_of(with_both, "frame_encode_edges") == 0);
  CHECK(count_of(with_look, "frame_encode+frame_encode_look_edges") == 0);
}

// The edge filter and a display look each draw the encode with a module of their own, and there is
// one encode: with both on, its module has to be one that does both (R478).
TEST_CASE("renderer: the edge filter and a display look share the encode") {
  tunables::Tunable* filter = tunables::find("renderer.edge_filter");
  REQUIRE(filter != nullptr);
  tunables::Tunable* look = tunables::find("renderer.display.look");
  if (look == nullptr) {
    MESSAGE("nothing to ask: this build has no renderer.display.look");
    return;
  }
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  ScenePipelineOptions passes;
  passes.frame_passes = true;
  // The encode's one entry with these switches, as module and stage.
  const auto encode = [&](const char* edges, const char* looked, bool& filtered) {
    REQUIRE(filter->set_from_text(edges));
    REQUIRE(look->set_from_text(looked));
    RenderSettings asked;
    asked.raster = RasterMode::Hardware;
    asked.shadows = ShadowMode::Off;
    ResolvedSettings resolved;
    resolve_settings(asked, features, nullptr, resolved);
    filter->reset();
    look->reset();
    filtered = resolved.edge_filter;
    std::string found;
    u32 entries = 0;
    for (const ScenePipeline& p : scene_pipeline_list(ScenePipelineFacts{}, resolved, passes)) {
      if (p.shader.find("frame_encode") == std::string::npos) continue;
      found = p.shader + ":" + p.entry;
      ++entries;
    }
    CHECK(entries == 1);
    return found;
  };
  bool filtered = false;
  const std::string both = encode("true", "on", filtered);
  CHECK(filtered);
  const std::string look_alone = encode("false", "on", filtered);
  CHECK_FALSE(filtered);
  const std::string filter_alone = encode("true", "off", filtered);
  CHECK(filtered);
  CAPTURE(both);
  // The fragment stage's module is what draws, the last of a list name's two ("vertex+fragment").
  // The vertex stage from the filter's module and the fragment's from the look's would name both
  // and filter nothing, so the one module has to carry both names.
  const std::string modules = both.substr(0, both.find(':'));
  const std::string drawn = modules.substr(modules.rfind('+') + 1);  // the whole name without a '+'
  CAPTURE(drawn);
  CHECK(drawn.find("edges") != std::string::npos);
  CHECK(drawn.find("look") != std::string::npos);
  CHECK(both != look_alone);
  CHECK(both != filter_alone);
}

TEST_CASE("renderer: the resolve is chosen in one place") {
  ScenePipelineFacts facts;
  const ResolvePipelineChoice plain = resolve_pipeline_choice(facts, false, 0);
  REQUIRE(plain.module != nullptr);
  CHECK(std::string(plain.module) == "visibility_resolve");
  CHECK(std::string(resolve_pipeline_choice(facts, true, 0).module) == "visibility_resolve_rt");
  facts.water = true;
  CHECK(std::string(resolve_pipeline_choice(facts, true, 0).module) ==
        "visibility_resolve_rt_water");
  // A specialization fact moves the word and not the module.
  ScenePipelineFacts foliage;
  foliage.foliage = true;
  const ResolvePipelineChoice leaf = resolve_pipeline_choice(foliage, false, 0);
  CHECK(std::string(leaf.module) == "visibility_resolve");
  const bool same_word = leaf.specialization.count == plain.specialization.count &&
                         std::memcmp(leaf.specialization.values, plain.specialization.values,
                                     sizeof(u32) * plain.specialization.count) == 0;
  CHECK_FALSE(same_word);
}

// G245 (docs/experiments/grass-kinds.md, "The vertex's own shade"): off, no pipeline of any tier
// carries the constant, so each is the one it was; on, every tier's carries the same value, where
// the occlusion's fade ends for an instance with no hand-off band of its own.
TEST_CASE("renderer: renderer.sward.vertex_shade is off, and moves no pipeline while it is off") {
  const auto value = [](const gfx::Specialization& spec) {
    for (u32 i = 0; i < spec.count; ++i)
      if (spec.ids[i] == gfx::k_spec_sward_shade) return spec.values[i];
    return ~0u;
  };
  CHECK_FALSE(sward_vertex_shade_tunable());  // the default
  ScenePipelineFacts facts;
  for (const bool water : {false, true}) {
    for (const bool shadows : {false, true}) {
      CAPTURE(water);
      CAPTURE(shadows);
      facts.water = water;
      const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
      REQUIRE(tunables::apply_overrides("renderer.sward.vertex_shade=true"));
      const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
      REQUIRE(tunables::apply_overrides("renderer.sward.vertex_shade=false"));
      CHECK(value(off.specialization) == ~0u);
      // The default band starts at 25 m less half of 8: 21 m, as an instance's own word reads it.
      CHECK(value(on.specialization) == gfx::pack_sward_shade_fade(21.0f));
      CHECK(gfx::sward_shade_fade_end(value(on.specialization)) ==
            gfx::handoff_from_m(sward_handoff_band_tunable()));
      CHECK(on.specialization.count == off.specialization.count + 1u);
      CHECK(std::string(on.module) == std::string(off.module));
    }
  }
}

// G305 (docs/experiments/grass-sward.md, "The card's law (G305)"): the same of the card's law,
// whose constant is its own: off, no pipeline of any tier carries it, whichever way G245's switch
// is; on, every tier's does, and nothing else of the word moves.
TEST_CASE("renderer: renderer.sward.card_law is off, and moves no pipeline while it is off") {
  const auto value = [](const gfx::Specialization& spec, u32 id) {
    for (u32 i = 0; i < spec.count; ++i)
      if (spec.ids[i] == id) return spec.values[i];
    return ~0u;
  };
  CHECK_FALSE(sward_card_law_tunable());  // the default
  ScenePipelineFacts facts;
  for (const bool water : {false, true}) {
    for (const bool shadows : {false, true}) {
      for (const bool shade : {false, true}) {
        CAPTURE(water);
        CAPTURE(shadows);
        CAPTURE(shade);
        facts.water = water;
        REQUIRE(tunables::apply_overrides(shade ? "renderer.sward.vertex_shade=true"
                                                : "renderer.sward.vertex_shade=false"));
        const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
        REQUIRE(tunables::apply_overrides("renderer.sward.card_law=true"));
        const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
        REQUIRE(tunables::apply_overrides("renderer.sward.card_law=false"));
        REQUIRE(tunables::apply_overrides("renderer.sward.vertex_shade=false"));
        CHECK(value(off.specialization, gfx::k_spec_sward_card_law) == ~0u);
        CHECK(value(on.specialization, gfx::k_spec_sward_card_law) == 1u);
        CHECK(value(off.specialization, gfx::k_spec_sward_shade) ==
              value(on.specialization, gfx::k_spec_sward_shade));
        CHECK(on.specialization.count == off.specialization.count + 1u);
        CHECK(std::string(on.module) == std::string(off.module));
      }
    }
  }
}

// G366 (renderer.md, "The flutter eased with a blade's size"): off, no description of a scene that
// deforms carries the constant, so the pool pass is the pipeline it was; on, the pool pass alone
// does, as the setting's bits, and nothing else of any description moves.
TEST_CASE("renderer: renderer.flora.flutter_ease is off, and moves no pipeline while it is off") {
  const auto value = [](const gfx::Specialization& spec) {
    for (u32 i = 0; i < spec.count; ++i)
      if (spec.ids[i] == gfx::k_spec_flora_flutter_ease) return spec.values[i];
    return ~0u;
  };
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.flora.flutter_ease=0"); }
  } restore;
  CHECK(flora_flutter_ease_tunable() == 0.0f);  // the default
  ScenePipelineFacts facts;
  ResolvedSettings resolved;
  resolved.deform_pass = true;
  ScenePipelineOptions options;
  const Vector<ScenePipelineDesc> off =
      describe_scene_pipelines(facts, resolved, options, gfx::Format::R8G8B8A8Unorm);
  REQUIRE(tunables::apply_overrides("renderer.flora.flutter_ease=0.3"));
  const Vector<ScenePipelineDesc> on =
      describe_scene_pipelines(facts, resolved, options, gfx::Format::R8G8B8A8Unorm);
  REQUIRE(off.size() == on.size());
  u32 pools = 0;
  for (u32 i = 0; i < off.size(); ++i) {
    INFO(scene_pipeline_of(off[i]).shader << " " << scene_pipeline_of(off[i]).entry);
    CHECK(scene_pipeline_of(off[i]) == scene_pipeline_of(on[i]));
    const bool pool = off[i].slot == ScenePipelineSlot::deform;
    pools += pool ? 1u : 0u;
    CHECK(value(off[i].specialization) == ~0u);
    CHECK(value(on[i].specialization) == (pool ? std::bit_cast<u32>(0.3f) : ~0u));
    CHECK(on[i].specialization.count == off[i].specialization.count + (pool ? 1u : 0u));
  }
  CHECK(pools == 1u);
}

// R458 (docs/experiments/highlight-occlusion.md): off, no pipeline of any tier carries the constant
// and every id and value of its word is the one it was; on, the word is the same and that one more.
// R539 (docs/experiments/highlight-horizon.md): each choice writes its own value and no other.
TEST_CASE("renderer: renderer.ambient.highlight is off and moves no pipeline while it is off") {
  const auto value = [](const gfx::Specialization& spec, u32 id) {
    for (u32 i = 0; i < spec.count; ++i)
      if (spec.ids[i] == id) return spec.values[i];
    return ~0u;
  };
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.ambient.highlight=off"); }
  } restore;
  CHECK((highlight_occlusion_tunable() == AmbientHighlight::Off));  // the default
  struct Chosen {
    const char* text;
    u32 value;
  };
  constexpr Chosen k_chosen[] = {{"renderer.ambient.highlight=along_lobe", 1u},
                                 {"renderer.ambient.highlight=horizon", 2u}};
  // The switch it was is not one of the choices, and is refused rather than read as one.
  CHECK_FALSE(tunables::apply_overrides("renderer.ambient.highlight=true"));
  CHECK((highlight_occlusion_tunable() == AmbientHighlight::Off));
  ScenePipelineFacts facts;
  for (const bool water : {false, true}) {
    for (const bool terrain : {false, true}) {
      for (const bool shadows : {false, true}) {
        CAPTURE(water);
        CAPTURE(terrain);
        CAPTURE(shadows);
        facts.water = water;
        facts.terrain = terrain;
        REQUIRE(tunables::apply_overrides("renderer.ambient.highlight=off"));
        const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
        CHECK(value(off.specialization, gfx::k_spec_highlight_occlusion) == ~0u);
        for (const Chosen& chosen : k_chosen) {
          CAPTURE(chosen.text);
          REQUIRE(tunables::apply_overrides(chosen.text));
          const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
          CHECK(value(on.specialization, gfx::k_spec_highlight_occlusion) == chosen.value);
          CHECK(on.specialization.count == off.specialization.count + 1u);
          for (u32 i = 0; i < off.specialization.count; ++i) {
            const u32 id = off.specialization.ids[i];
            CHECK(value(on.specialization, id) == off.specialization.values[i]);
          }
          CHECK(std::string(on.module) == std::string(off.module));
        }
      }
    }
  }
}

// R585 (renderer.md, "One probe a level"): off, no resolve of any tier carries the constant and
// each word is the one it was; on, a traced resolve's word is the same and that one more, the
// reflection pass's too, so a hit is read by the pass as the resolve would have read it. A resolve
// that traces nothing has no cache: its word does not move and the setting is refused by name.
TEST_CASE(
    "renderer: the resolve's read by one probe is off and moves no pipeline while it is off") {
  const auto value = [](const gfx::Specialization& spec, u32 id) {
    for (u32 i = 0; i < spec.count; ++i)
      if (spec.ids[i] == id) return spec.values[i];
    return ~0u;
  };
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.gi.resolve_read_one=false"); }
  } restore;
  CHECK_FALSE(gi_resolve_read_one_tunable());  // the default
  const auto one_more = [&](const ResolvePipelineChoice& off, const ResolvePipelineChoice& on) {
    CHECK(value(off.specialization, gfx::k_spec_gi_resolve_read_one) == ~0u);
    CHECK(value(on.specialization, gfx::k_spec_gi_resolve_read_one) == 1u);
    CHECK(on.specialization.count == off.specialization.count + 1u);
    for (u32 i = 0; i < off.specialization.count; ++i) {
      const u32 id = off.specialization.ids[i];
      CHECK(value(on.specialization, id) == off.specialization.values[i]);
    }
    CHECK(std::string(on.module) == std::string(off.module));
  };
  for (u32 bits = 0; bits < 8; ++bits) {
    CAPTURE(bits);
    ScenePipelineFacts facts;
    facts.water = (bits & 1u) != 0;
    facts.terrain = (bits & 2u) != 0;
    const bool shadows = (bits & 4u) != 0;
    REQUIRE(tunables::apply_overrides("renderer.gi.resolve_read_one=false"));
    const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
    const ResolvePipelineChoice pass_off = water_reflect_pass_choice(facts, 0);
    CHECK(gi_resolve_read_one_refused(shadows) == nullptr);  // off, nothing is asked
    REQUIRE(tunables::apply_overrides("renderer.gi.resolve_read_one=true"));
    const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
    if (shadows) {
      one_more(off, on);
    } else {
      CHECK(on.specialization.count == off.specialization.count);
      CHECK(value(on.specialization, gfx::k_spec_gi_resolve_read_one) == ~0u);
    }
    CHECK((gi_resolve_read_one_refused(shadows) == nullptr) == shadows);
    one_more(pass_off, water_reflect_pass_choice(facts, 0));
  }
}

// W445 (texture.md, "Stage 1: the bound, built", item 6): off, no pipeline carries the hit's floor
// and the bound measures by the rule it had; on, exactly the resolves that shade what a ray met do,
// traced or walked through the depth buffer, and the bound measures by the other rule.
TEST_CASE("renderer: a hit's texture floor is off and is a constant of what shades hits alone") {
  const auto value = [](const gfx::Specialization& spec, u32 id) {
    for (u32 i = 0; i < spec.count; ++i)
      if (spec.ids[i] == id) return spec.values[i];
    return ~0u;
  };
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.textures.hit_floor=false");
      (void)tunables::apply_overrides("renderer.water.march_steps=0");
    }
  } restore;
  CHECK_FALSE(texture_hit_floor_tunable());  // the default
  CHECK(texture_bound_density_rule() == texture::LeastDensity::minor);
  u32 given = 0;
  u32 walked = 0;
  for (u32 bits = 0; bits < 16; ++bits) {
    CAPTURE(bits);
    ScenePipelineFacts facts;
    facts.water = (bits & 1u) != 0;
    facts.terrain = (bits & 2u) != 0;
    const bool shadows = (bits & 4u) != 0;
    const bool march = (bits & 8u) != 0;
    REQUIRE(tunables::apply_overrides(march ? "renderer.water.march_steps=16"
                                            : "renderer.water.march_steps=0"));
    REQUIRE(tunables::apply_overrides("renderer.textures.hit_floor=false"));
    const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
    const ResolvePipelineChoice pass_off = water_reflect_pass_choice(facts, 0);
    REQUIRE(tunables::apply_overrides("renderer.textures.hit_floor=true"));
    const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
    const ResolvePipelineChoice pass_on = water_reflect_pass_choice(facts, 0);
    CHECK(texture_bound_density_rule() == texture::LeastDensity::anisotropic);

    const bool walks = water_march_module(facts.water, shadows, facts.terrain, false) != nullptr;
    CHECK(walks == (march && facts.water && !shadows));
    const bool shades = shadows || walks;
    CHECK(value(off.specialization, gfx::k_spec_hit_density_floor) == ~0u);
    CHECK(value(on.specialization, gfx::k_spec_hit_density_floor) == (shades ? 1u : ~0u));
    CHECK(on.specialization.count == off.specialization.count + (shades ? 1u : 0u));
    for (u32 i = 0; i < off.specialization.count; ++i) {
      const u32 id = off.specialization.ids[i];
      CHECK(value(on.specialization, id) == off.specialization.values[i]);
    }
    CHECK(std::string(on.module) == std::string(off.module));
    // The water's reflection in a pass of its own traces whatever the resolve does.
    CHECK(value(pass_off.specialization, gfx::k_spec_hit_density_floor) == ~0u);
    CHECK(value(pass_on.specialization, gfx::k_spec_hit_density_floor) == 1u);
    given += shades ? 1u : 0u;
    walked += walks ? 1u : 0u;
  }
  CHECK(given == 10u);  // the eight traced, and the two of water untraced with the walk on
  CHECK(walked == 2u);
}

// R455 (docs/experiments/sun-disc-shadows.md): the sun's disc is off, and off no pipeline carries
// its constant. On, every resolve and sun pass that traces does, one entry more and nothing else of
// the word moved; a resolve whose shadows are the maps or none does not. The switch is the load's:
// set after it, with the renderer's word still off, it reaches no pipeline made later.
TEST_CASE("renderer: renderer.shadow.sun_disc is off, and moves no pipeline while it is off") {
  const auto held = [](const gfx::Specialization& spec) {
    for (u32 i = 0; i < spec.count; ++i)
      if (spec.ids[i] == gfx::k_spec_sun_disc) return true;
    return false;
  };
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.shadow.sun_disc=off"); }
  } restore;
  CHECK(sun_disc_tunable() == SunDisc::Off);  // the default
  ScenePipelineFacts facts;
  for (const bool water : {false, true}) {
    for (const bool shadows : {false, true}) {
      CAPTURE(water);
      CAPTURE(shadows);
      facts.water = water;
      ResolvedSettings resolved;
      resolved.shadows = shadows;
      ScenePipelineOptions options;
      options.diagnose = gfx::k_resolve_diagnose_sun_pass;  // so the sun pass is in the list
      const auto descs = [&] {
        return describe_scene_pipelines(facts, resolved, options, gfx::Format::R8G8B8A8Unorm);
      };
      facts.sun_disc = false;
      const Vector<ScenePipelineDesc> off = descs();
      REQUIRE(tunables::apply_overrides("renderer.shadow.sun_disc=on"));
      REQUIRE(sun_disc_tunable() == SunDisc::On);
      const Vector<ScenePipelineDesc> late = descs();
      REQUIRE(tunables::apply_overrides("renderer.shadow.sun_disc=off"));
      facts.sun_disc = true;
      const Vector<ScenePipelineDesc> on = descs();
      REQUIRE(on.size() == off.size());
      REQUIRE(late.size() == off.size());
      u32 carrying = 0;
      for (u32 i = 0; i < on.size(); ++i) {
        using Slot = ScenePipelineSlot;
        const bool asks = shadows && (on[i].slot == Slot::resolve || on[i].slot == Slot::half_sun ||
                                      on[i].slot == Slot::sun_pass);
        CHECK(on[i].slot == off[i].slot);
        CHECK_FALSE(held(off[i].specialization));
        CHECK_FALSE(held(late[i].specialization));
        CHECK(held(on[i].specialization) == asks);
        CHECK(on[i].specialization.count == off[i].specialization.count + (asks ? 1u : 0u));
        carrying += asks ? 1u : 0u;
      }
      if (shadows) CHECK(carrying >= 3u);  // the resolve, the half-rate pass and the sun pass
    }
  }
}

// G245: the shader's neutral word and the container's default record are one thing said in two
// modules that do not link each other; this is where both are in reach.
TEST_CASE("renderer: a sward vertex's neutral word is the container's default record") {
  const geometry::ClusterFileSwardVertex neutral{};
  u32 word = 0;
  static_assert(sizeof(word) == sizeof(neutral));
  std::memcpy(&word, &neutral, sizeof(word));
  CHECK(word == gfx::k_sward_shade_neutral);
}

// W365 (`renderer.water.live_flume_slope`; water-shading.md, "The lobe by a flume's runs"): off,
// its default, no pipeline's word carries its constant; on, the water modules' pipelines of a scene
// with a live body carry it, one entry more than off, and no other pipeline does.
TEST_CASE("renderer: a live body's lobe by a flume's runs keys its water pipelines alone") {
  struct Held {
    tunables::Tunable* tunable = tunables::find("renderer.water.live_flume_slope");
    std::string previous;
    Held() {
      REQUIRE(tunable != nullptr);
      tunable->append_value(previous);
    }
    ~Held() {
      if (tunable != nullptr) (void)tunable->set_from_text(previous);
    }
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;
  } held;
  const auto word = [](const gfx::Specialization& spec) {
    for (u32 i = 0; i < spec.count; ++i)
      if (spec.ids[i] == gfx::k_spec_water_live_flume) return spec.values[i];
    return ~0u;
  };
  REQUIRE(gfx::k_resolve_class_water_mask != 0u);
  CHECK_FALSE(water_live_flume_tunable());  // the default
  const u32 live = gfx::k_resolve_diagnose_water_live;
  ScenePipelineFacts wet;
  wet.water = true;
  for (const bool shadows : {true, false}) {
    CAPTURE(shadows);
    REQUIRE(held.tunable->set_from_text("false"));
    const ResolvePipelineChoice off = resolve_pipeline_choice(wet, shadows, live);
    CHECK(word(off.specialization) == ~0u);
    REQUIRE(held.tunable->set_from_text("true"));
    const ResolvePipelineChoice on = resolve_pipeline_choice(wet, shadows, live);
    CHECK(word(on.specialization) == 1u);
    CHECK(on.specialization.count == off.specialization.count + 1u);
    CHECK(std::string(on.module) == std::string(off.module));
    // Water with no live body, and no water.
    CHECK(word(resolve_pipeline_choice(wet, shadows, 0).specialization) == ~0u);
    CHECK(word(resolve_pipeline_choice(ScenePipelineFacts{}, shadows, live).specialization) == ~0u);
  }
  // The class fold's rule (its own call is read, not run): the water classes, on.
  for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
    CAPTURE(c);
    const bool water_class = (gfx::k_resolve_class_water_mask & (1u << c)) != 0u;
    gfx::Specialization on;
    water_live_flume_specialize_class(on, live, c);
    CHECK(word(on) == (water_class ? 1u : ~0u));
    gfx::Specialization still;
    water_live_flume_specialize_class(still, 0u, c);
    CHECK(still.count == 0u);
    REQUIRE(held.tunable->set_from_text("false"));
    gfx::Specialization off;
    water_live_flume_specialize_class(off, live, c);
    CHECK(off.count == 0u);
    REQUIRE(held.tunable->set_from_text("true"));
  }
}

// R274 (`renderer.water.live_detail`; water-shading.md, "The flow's own surface"): off, its
// default, no pipeline's word carries its constant and the word is the one without it; on, the
// water modules' pipelines of a scene with a live body carry it, one entry more, and no other
// pipeline does.
TEST_CASE("renderer: a live body's flow detail keys its water pipelines alone") {
  struct Held {
    tunables::Tunable* tunable = tunables::find("renderer.water.live_detail");
    std::string previous;
    Held() {
      REQUIRE(tunable != nullptr);
      tunable->append_value(previous);
    }
    ~Held() {
      if (tunable != nullptr) (void)tunable->set_from_text(previous);
    }
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;
  } held;
  const auto word = [](const gfx::Specialization& spec) {
    for (u32 i = 0; i < spec.count; ++i)
      if (spec.ids[i] == gfx::k_spec_water_live_detail) return spec.values[i];
    return ~0u;
  };
  REQUIRE(gfx::k_resolve_class_water_mask != 0u);
  CHECK_FALSE(water_live_detail_tunable());  // the default
  const u32 live = gfx::k_resolve_diagnose_water_live;
  ScenePipelineFacts wet;
  wet.water = true;
  for (const bool shadows : {true, false}) {
    CAPTURE(shadows);
    REQUIRE(held.tunable->set_from_text("false"));
    const ResolvePipelineChoice off = resolve_pipeline_choice(wet, shadows, live);
    CHECK(word(off.specialization) == ~0u);
    REQUIRE(held.tunable->set_from_text("true"));
    const ResolvePipelineChoice on = resolve_pipeline_choice(wet, shadows, live);
    CHECK(word(on.specialization) == 1u);
    CHECK(on.specialization.count == off.specialization.count + 1u);
    CHECK(std::string(on.module) == std::string(off.module));
    // Water with no live body, and no water.
    CHECK(word(resolve_pipeline_choice(wet, shadows, 0).specialization) == ~0u);
    CHECK(word(resolve_pipeline_choice(ScenePipelineFacts{}, shadows, live).specialization) == ~0u);
  }
  // The class fold's rule (its own call is read, not run): the water classes, on.
  for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
    CAPTURE(c);
    const bool water_class = (gfx::k_resolve_class_water_mask & (1u << c)) != 0u;
    gfx::Specialization on;
    water_live_detail_specialize_class(on, live, c);
    CHECK(word(on) == (water_class ? 1u : ~0u));
    gfx::Specialization still;
    water_live_detail_specialize_class(still, 0u, c);
    CHECK(still.count == 0u);
    REQUIRE(held.tunable->set_from_text("false"));
    gfx::Specialization off;
    water_live_detail_specialize_class(off, live, c);
    CHECK(off.count == 0u);
    REQUIRE(held.tunable->set_from_text("true"));
  }
}

// R270 (renderer.md, "A pane not seen through"): the default path pays nothing for the switch,
// because no description names its constant; with the fact set, exactly the pipelines that shade a
// material's diffuse do, the resolve and the bounce's sample, and every other description is the
// one it was. Off any device.
TEST_CASE("renderer: a pane's share is a constant of the pipelines that shade it, only when set") {
  // Named at all, at any value: a constant set to 0 is not one that is absent.
  const auto names = [](const gfx::Specialization& s) {
    for (u32 i = 0; i < s.count; ++i)
      if (s.ids[i] == gfx::k_spec_transmit_share) return true;
    return false;
  };
  const auto value = [](const gfx::Specialization& s) {
    for (u32 i = 0; i < s.count; ++i)
      if (s.ids[i] == gfx::k_spec_transmit_share) return s.values[i];
    return 0u;
  };
  const auto same_words = [](const gfx::Specialization& a, const gfx::Specialization& b) {
    return a.count == b.count && std::memcmp(a.ids, b.ids, sizeof(u32) * a.count) == 0 &&
           std::memcmp(a.values, b.values, sizeof(u32) * a.count) == 0;
  };
  for (u32 bits = 0; bits < 8; ++bits) {
    CAPTURE(bits);
    ScenePipelineFacts off;
    off.transmit = (bits & 1u) != 0;  // R235's switch is apart from this one
    off.water = (bits & 2u) != 0;
    ScenePipelineFacts on = off;
    on.pane_share = true;
    ResolvedSettings resolved;
    resolved.shadows = (bits & 4u) != 0;
    resolved.gi_mode = GiMode::Bounce;
    ScenePipelineOptions options;
    options.diagnose = gfx::k_resolve_diagnose_sun_pass;  // so the sun pass is described too
    const Vector<ScenePipelineDesc> base =
        describe_scene_pipelines(off, resolved, options, gfx::Format::R8G8B8A8Unorm);
    const Vector<ScenePipelineDesc> with =
        describe_scene_pipelines(on, resolved, options, gfx::Format::R8G8B8A8Unorm);
    REQUIRE(base.size() == with.size());
    u32 given = 0;
    for (u32 i = 0; i < base.size(); ++i) {
      INFO(scene_pipeline_of(base[i]).shader << " " << scene_pipeline_of(base[i]).entry);
      CHECK(scene_pipeline_of(base[i]) == scene_pipeline_of(with[i]));
      CHECK_FALSE(names(base[i].specialization));
      const bool shades = with[i].slot == ScenePipelineSlot::resolve ||
                          with[i].slot == ScenePipelineSlot::gi_sample;
      CHECK(names(with[i].specialization) == shades);
      if (shades) CHECK(value(with[i].specialization) == 1u);
      const bool same = same_words(base[i].specialization, with[i].specialization);
      CHECK(same == !shades);
      given += shades ? 1u : 0u;
    }
    CHECK(given == 2u);
  }
}

// R469 (renderer.md, "A clear coat"): the same promise for a coat's constant. The switch is off and
// no scene holds a coat, so no description names it; where one does, the resolve and the bounce's
// sample do and nothing else moves. Off any device.
TEST_CASE("renderer: a clear coat is a constant of the pipelines that shade it only when set") {
  CHECK_FALSE(clear_coat_enabled());
  const auto held = [](const gfx::Specialization& s) {
    for (u32 i = 0; i < s.count; ++i)
      if (s.ids[i] == gfx::k_spec_scene_coat) return static_cast<i32>(s.values[i]);
    return -1;
  };
  for (u32 bits = 0; bits < 8; ++bits) {
    CAPTURE(bits);
    ScenePipelineFacts off;
    off.specular = (bits & 1u) != 0;
    off.water = (bits & 2u) != 0;
    ScenePipelineFacts on = off;
    on.coat = true;
    ResolvedSettings resolved;
    resolved.shadows = (bits & 4u) != 0;
    resolved.gi_mode = GiMode::Bounce;
    ScenePipelineOptions options;
    options.diagnose = gfx::k_resolve_diagnose_sun_pass;  // so the sun pass is described too
    const Vector<ScenePipelineDesc> base =
        describe_scene_pipelines(off, resolved, options, gfx::Format::R8G8B8A8Unorm);
    const Vector<ScenePipelineDesc> with =
        describe_scene_pipelines(on, resolved, options, gfx::Format::R8G8B8A8Unorm);
    REQUIRE(base.size() == with.size());
    u32 given = 0;
    for (u32 i = 0; i < base.size(); ++i) {
      INFO(scene_pipeline_of(base[i]).shader << " " << scene_pipeline_of(base[i]).entry);
      CHECK(scene_pipeline_of(base[i]) == scene_pipeline_of(with[i]));
      CHECK(held(base[i].specialization) == -1);
      const bool shades = with[i].slot == ScenePipelineSlot::resolve ||
                          with[i].slot == ScenePipelineSlot::gi_sample;
      CHECK(held(with[i].specialization) == (shades ? 1 : -1));
      CHECK(with[i].specialization.count == base[i].specialization.count + (shades ? 1u : 0u));
      given += shades ? 1u : 0u;
    }
    CHECK(given == 2u);
  }
}

TEST_CASE("renderer: a load creates its pipeline list, and none after the first frame") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("skipped: no Vulkan device: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: " << device.adapter().name << " has no 64-bit buffer atomics");
    return;
  }
  SceneData data;
  REQUIRE_MESSAGE(load_scene(hills(), data, error), error);
  ResolvedSettings resolved;
  resolve_settings(RenderSettings{}, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    MESSAGE("skipped: the default settings are unavailable on this device");
    return;
  }
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);

  Vector<gfx::PipelineCreation> creations;
  gfx::pipeline_creations(device, creations);
  const u32 first = creations.size();  // the scene's own, before the renderer
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_width;
  rd.height = k_height;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);

  // The renderer's creations, but for the bakes, which are made and used at once and are not the
  // list's (scene_pipeline_list.h).
  creations.clear();
  gfx::pipeline_creations(device, creations);
  Vector<ScenePipeline> made;
  for (u32 i = first; i < creations.size(); ++i) {
    const gfx::PipelineCreation& c = creations[i];
    if (c.shader == "alpha_coverage" || c.shader == "opacity_micromap_bake") continue;
    CHECK_MESSAGE(c.ok, c.shader << " " << c.entry);
    made.push_back(ScenePipeline{c.shader, c.entry});
  }
  Vector<ScenePipeline> listed = renderer.pipeline_list();
  sort_list(made);
  sort_list(listed);
  CHECK(made.size() == listed.size());
  for (u32 i = 0; i < std::min(made.size(), listed.size()); ++i) {
    CHECK_MESSAGE(made[i] == listed[i], "made " << made[i].shader << " " << made[i].entry
                                                << ", listed " << listed[i].shader << " "
                                                << listed[i].entry);
  }

  // Two frames: the second's start marks the first frame done, and nothing was made in play.
  CaptureChannels channels;
  channels.color = true;
  CapturedFrame frame;
  REQUIRE_MESSAGE(renderer.capture(looking(), channels, frame, &error), error);
  REQUIRE_MESSAGE(renderer.capture(looking(), channels, frame, &error), error);
  REQUIRE(gfx::first_frame_marked(device));
  const gfx::PipelineLateCounts played = gfx::pipeline_late_counts(device);
  CHECK(played.after_first_frame == 0);
  CHECK(played.reloaded == 0);

  // A frame pass registered now is a late creation, counted by exactly what it adds to the list.
  const usize listed_before = listed.size();
  int user = 0;
  REQUIRE_MESSAGE(
      renderer.add_frame_pass(FramePassStage::AfterResolve, &nothing, &user, "nothing", &error),
      error);
  const Vector<ScenePipeline> grown = renderer.pipeline_list();
  REQUIRE(grown.size() > listed_before);
  const gfx::PipelineLateCounts late = gfx::pipeline_late_counts(device);
  CHECK(late.after_first_frame == grown.size() - listed_before);
  CHECK(late.reloaded == 0);
  renderer.remove_frame_pass(&nothing, &user);
}

// The first-frame mark is the load's, not the device's (pipeline_batch.h, `begin_pipeline_load`):
// a second renderer made on a device that has drawn frames — engine-view's `--verify-occlusion`,
// engine-host's next `render.load` — counts its own load before its own first frame.
TEST_CASE("renderer: two loads on one device each make none after their first frame") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("skipped: no Vulkan device: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: " << device.adapter().name << " has no 64-bit buffer atomics");
    return;
  }
  SceneData data;
  REQUIRE_MESSAGE(load_scene(hills(), data, error), error);
  ResolvedSettings resolved;
  resolve_settings(RenderSettings{}, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    MESSAGE("skipped: the default settings are unavailable on this device");
    return;
  }
  CaptureChannels channels;
  channels.color = true;
  CapturedFrame frame;
  for (u32 load = 0; load < 2; ++load) {
    CAPTURE(load);
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    REQUIRE_MESSAGE(renderer.capture(looking(), channels, frame, &error), error);
    REQUIRE_MESSAGE(renderer.capture(looking(), channels, frame, &error), error);
    REQUIRE(gfx::first_frame_marked(device));
    const gfx::PipelineLateCounts counts = gfx::pipeline_late_counts(device);
    CHECK(counts.after_first_frame == 0);
    CHECK(counts.reloaded == 0);
    CHECK(counts.before_first_frame > 0);
  }
}

namespace {

// R383: what the old `create_pipelines` gave each slot, written out from it (the side-by-side in
// roadmap R383's read) and not from `describe_scene_pipelines`: the push block, whether the
// bindless set is set 0, the stage kind, the attachments and depth state, and the
// specializations a case can name without the renderer's private helpers. Empty when every field
// is the old one; otherwise which field of which pipeline differs.
std::string field_error(const ScenePipelineDesc& d, const ScenePipelineFacts& facts,
                        const ResolvedSettings& resolved, const ScenePipelineOptions& options,
                        gfx::Format colour) {
  using Slot = ScenePipelineSlot;
  using Kind = ScenePipelineKind;
  const ScenePipeline name = scene_pipeline_of(d);
  const std::string who = name.shader + " " + name.entry + " (slot " +
                          std::to_string(static_cast<u32>(d.slot)) + ", index " +
                          std::to_string(static_cast<u32>(d.index)) + "): ";
  const bool mesh_path = !resolved.direct && !resolved.vertex_path && !resolved.ray_path &&
                         resolved.settings.raster != RasterMode::Software;
  u32 push = 0;
  bool set = false;
  Kind kind = Kind::compute;
  switch (d.slot) {
    case Slot::deform:
    case Slot::deform_cache: push = sizeof(gfx::DeformParams); break;
    case Slot::deform_alloc_tiles:
    case Slot::deform_alloc_scan:
    case Slot::deform_alloc_place: push = sizeof(gfx::DeformAllocParams); break;
    case Slot::live_fit_pyramid:
    case Slot::live_fit_spans:
    case Slot::live_fit_write: push = sizeof(LiveFitPush); break;
    case Slot::motion: push = sizeof(u64); break;
    case Slot::clas_chunks: push = sizeof(gfx::ClusterChunkParams); break;
    case Slot::tlas_references:
    case Slot::blas_compact: push = sizeof(gfx::TlasReferenceParams); break;
    case Slot::records:
    case Slot::record_count:
    case Slot::record_ranges:
    case Slot::record_keep_cut:
    case Slot::record_keep_ties:
    case Slot::record_keep_fine:
    case Slot::record_kept_count:
    case Slot::record_kept:
    case Slot::record_emit:
    case Slot::cache: push = sizeof(gfx::ClusterRecordParams); break;
    case Slot::pair_expand:
    case Slot::pair_shift:
    case Slot::pair_expand_runs: push = sizeof(PairExpandParams); break;
    case Slot::trace:
    case Slot::half_sun:
    case Slot::sun_pass:
    case Slot::water_reflect:
      push = sizeof(u64);
      set = true;
      break;
    case Slot::gi_sample:
    case Slot::gi_shade:
    case Slot::gi_fold:
      push = sizeof(gfx::GiStepPush);
      set = true;
      break;
    case Slot::expand: push = sizeof(gfx::VertexExpandParams); break;
    case Slot::software: push = sizeof(gfx::ClusterDrawParams); break;
    case Slot::fold: push = sizeof(gfx::FoldArgsParams); break;
    case Slot::cull:
    case Slot::cull_instances:
    case Slot::cull_items:
    case Slot::mesh_bounds:
    case Slot::cull_nodes:
    case Slot::cull_node_instances:
    case Slot::cull_node_measure:
    case Slot::cull_node_guard: push = sizeof(u64); break;
    case Slot::hiz: push = sizeof(gfx::HizParams); break;
    case Slot::direct:
    case Slot::hardware:
    case Slot::hardware_masked:
    case Slot::drawn_only:
    case Slot::drawn_only_masked: kind = Kind::mesh; break;
    case Slot::shadow:
    case Slot::shadow_masked: kind = mesh_path ? Kind::mesh : Kind::graphics; break;
    case Slot::vertex_fallback:
    case Slot::shadow_fallback:
    case Slot::vertex_fallback_masked:
    case Slot::vertex_masked:
    case Slot::shadow_fallback_masked:
    case Slot::vertex:
    case Slot::resolve: kind = Kind::graphics; break;
  }
  if (d.kind != kind) return who + "kind";
  if (d.push_bytes != push) return who + "push_bytes " + std::to_string(d.push_bytes);
  if (d.bindless_set != set) return who + "bindless_set";
  const bool atlas = d.slot == Slot::shadow || d.slot == Slot::shadow_fallback ||
                     d.slot == Slot::shadow_masked || d.slot == Slot::shadow_fallback_masked;
  const bool depth = atlas || d.slot == Slot::direct;
  const gfx::Format colour_wanted =
      d.slot == Slot::direct || d.slot == Slot::resolve ? colour : gfx::Format::Undefined;
  if (d.color_format != colour_wanted) return who + "color_format";
  if (d.depth_format != (depth ? gfx::Format::D32Sfloat : gfx::Format::Undefined))
    return who + "depth_format";
  if (d.depth_test != depth || d.depth_write != depth) return who + "depth test or write";
  // The specializations: only the sun pass's word, the bounce's and the resolve's are set.
  const bool specialized = d.slot == Slot::half_sun || d.slot == Slot::sun_pass ||
                           d.slot == Slot::gi_sample || d.slot == Slot::resolve ||
                           d.slot == Slot::water_reflect;
  if (!specialized && d.specialization.count != 0) return who + "specialization set";
  u32 word = 0;
  bool has_word = false;
  for (u32 i = 0; i < d.specialization.count; ++i) {
    if (d.specialization.ids[i] != gfx::k_spec_resolve_diagnose) continue;
    word = d.specialization.values[i];
    has_word = true;
  }
  if (d.slot == Slot::sun_pass) {
    const bool water_word = has_word && (word & gfx::k_resolve_diagnose_pass_water) != 0u;
    if (water_word != facts.water) return who + "the sun pass's water word";
  }
  if (d.slot == Slot::half_sun && has_word) return who + "a diagnose word on the half-rate sun";
  if (d.slot == Slot::resolve) {
    const ResolvePipelineChoice choice =
        resolve_pipeline_choice(facts, resolved.shadows, options.diagnose);
    const gfx::Specialization& want = choice.specialization;
    bool same = want.count == d.specialization.count;
    for (u32 i = 0; same && i < want.count; ++i)
      same = want.ids[i] == d.specialization.ids[i] && want.values[i] == d.specialization.values[i];
    if (!same) return who + "the resolve's specialization";
  }
  return {};
}

}  // namespace

// R383: `create_pipelines` creates `describe_scene_pipelines`' list, and the list's names are the
// hand-written list's (`scene_pipeline_list`) less the overlay's two, on every raster path and
// every switch the creation reads — so the descriptions a worker could compile before the upload
// are the pipelines the renderer asks for, and the device case above holds the creation to the
// same names. Each (slot, index) is filled once: a slot described twice would leak its first
// pipeline. Off any device.
TEST_CASE("renderer: the scene's pipeline descriptions are its list on every tier") {
  using Path = u32;
  constexpr Path k_mesh = 0, k_direct = 1, k_vertex = 2, k_indexed = 3, k_ray = 4, k_software = 5;
  u32 cases = 0;
  const auto compare = [&cases](const ScenePipelineFacts& facts, const ResolvedSettings& resolved,
                                const ScenePipelineOptions& options, const std::string& label) {
    const Vector<ScenePipelineDesc> descs =
        describe_scene_pipelines(facts, resolved, options, gfx::Format::R8G8B8A8Unorm);
    Vector<ScenePipeline> described;
    for (const ScenePipelineDesc& d : descs)
      described.push_back(scene_pipeline_of(d));
    ScenePipeline overlay;
    overlay.shader = "overlay";
    overlay.entry = "vs_overlay/fs_overlay";
    described.push_back(overlay);
    described.push_back(overlay);
    Vector<ScenePipeline> listed = scene_pipeline_list(facts, resolved, options);
    sort_list(described);
    sort_list(listed);
    INFO(label);
    const bool same = described == listed;
    CHECK(same);
    u32 repeated = 0;
    for (u32 i = 0; i < descs.size(); ++i) {
      for (u32 j = i + 1; j < descs.size(); ++j) {
        const bool twice = descs[i].slot == descs[j].slot && descs[i].index == descs[j].index;
        repeated += twice ? 1u : 0u;
      }
    }
    CHECK(repeated == 0);
    // Every field against the old function's, the first that differs named.
    u32 wrong = 0;
    std::string first;
    for (const ScenePipelineDesc& d : descs) {
      const std::string error =
          field_error(d, facts, resolved, options, gfx::Format::R8G8B8A8Unorm);
      if (!error.empty() && first.empty()) first = error;
      wrong += error.empty() ? 0u : 1u;
    }
    CHECK_MESSAGE(wrong == 0, first);
    ++cases;
  };
  // The rasterizers with what reads them: the maps, the masked variants, the shadow rays, the sun
  // pass's word, the bounce and the ground's layers.
  for (Path path = k_mesh; path <= k_software; ++path) {
    for (u32 bits = 0; bits < 256; ++bits) {
      ResolvedSettings resolved;
      resolved.direct = path == k_direct;
      resolved.vertex_path = path == k_vertex || path == k_indexed;
      resolved.vertex_indexed = path == k_indexed;
      resolved.ray_path = path == k_ray;
      resolved.trace_tie_count = path == k_ray && (bits & 1u) != 0;  // R298's entry, with the maps
      resolved.settings.raster = path == k_software ? RasterMode::Software : RasterMode::Hardware;
      resolved.csm = (bits & 1u) != 0;
      resolved.shadows = (bits & 4u) != 0;
      resolved.gi_mode = (bits & 16u) != 0 ? GiMode::Bounce : GiMode::Off;
      ScenePipelineFacts facts;
      facts.masked = (bits & 2u) != 0;
      facts.terrain = (bits & 32u) != 0;
      facts.water = (bits & 64u) != 0;     // the sun pass's word, the resolve's module
      facts.foliage = (bits & 128u) != 0;  // the shared specialization
      ScenePipelineOptions options;
      options.diagnose = (bits & 8u) != 0 ? gfx::k_resolve_diagnose_sun_pass : 0u;
      compare(facts, resolved, options,
              "path " + std::to_string(path) + " bits " + std::to_string(bits));
    }
  }
  // The passes beside the rasterizers: the deform pool with morphs and the trail, the chain with
  // its cache and R321's bucketing module, a streamed world's pairs and the motion pass.
  for (u32 bits = 0; bits < 256; ++bits) {
    ResolvedSettings resolved;
    resolved.deform_pass = (bits & 1u) != 0;
    resolved.rt_chain = (bits & 2u) != 0;
    resolved.reconstruction_inputs = (bits & 4u) != 0;
    resolved.trace_field_out = (bits & 128u) != 0;
    ScenePipelineFacts facts;
    facts.morphed = (bits & 8u) != 0;
    facts.trail = (bits & 16u) != 0;
    facts.rt_cache = (bits & 32u) != 0;
    facts.dynamic = (bits & 64u) != 0;
    compare(facts, resolved, ScenePipelineOptions{}, "passes bits " + std::to_string(bits));
  }
  // R226: the ray path with its drawn-only instances by the rasterizer, with and without an
  // alpha-tested material, shadow rays and the chain's passes.
  for (u32 bits = 0; bits < 8; ++bits) {
    ResolvedSettings resolved;
    resolved.ray_path = true;
    resolved.trace_raster_drawn_only = true;
    resolved.settings.raster = RasterMode::RayTrace;
    resolved.shadows = (bits & 2u) != 0;
    resolved.rt_chain = (bits & 4u) != 0;
    ScenePipelineFacts facts;
    facts.masked = (bits & 1u) != 0;
    compare(facts, resolved, ScenePipelineOptions{}, "drawn only bits " + std::to_string(bits));
  }
  // The resolve by class (R151) leaves the one draw out of both: the class split is not described.
  ScenePipelineOptions classes;
  classes.classes = ResolveClassMode::Draws;
  const Vector<ScenePipelineDesc> split = describe_scene_pipelines(
      ScenePipelineFacts{}, ResolvedSettings{}, classes, gfx::Format::R8G8B8A8Unorm);
  u32 resolves = 0;
  for (const ScenePipelineDesc& d : split)
    resolves += d.slot == ScenePipelineSlot::resolve ? 1u : 0u;
  CHECK(resolves == 0);
  CHECK(cases == 6 * 256 + 256 + 8);
}

TEST_CASE("renderer: the water's reflection pass is described only for a renderer that draws it") {
  // R380, over every module's facts: without the fact the list and the resolve's word are the ones
  // before it; with it one compute pipeline more, whose word is the resolve's own but for the
  // constant that makes the resolve read the pass; and nothing for a scene without water or a
  // resolve that traces nothing.
  const auto reads_pass = [](const gfx::Specialization& spec) {
    bool found = false;
    for (u32 i = 0; i < spec.count; ++i)
      found = found || spec.ids[i] == gfx::k_spec_water_reflect_pass;
    return found;
  };
  for (u32 bits = 0; bits < 16; ++bits) {
    INFO("bits " << bits);
    ScenePipelineFacts off;
    off.water = (bits & 1u) != 0;
    off.terrain = (bits & 2u) != 0;
    off.stochastic = (bits & 4u) != 0;
    ScenePipelineFacts on = off;
    on.water_reflect_pass = true;
    ResolvedSettings resolved;
    resolved.shadows = (bits & 8u) != 0;
    const bool made = off.water && resolved.shadows;
    const ScenePipelineOptions options;
    const Vector<ScenePipelineDesc> base =
        describe_scene_pipelines(off, resolved, options, gfx::Format::R8G8B8A8Unorm);
    const Vector<ScenePipelineDesc> with =
        describe_scene_pipelines(on, resolved, options, gfx::Format::R8G8B8A8Unorm);
    const gfx::Specialization traced =
        resolve_pipeline_choice(off, resolved.shadows, options.diagnose).specialization;
    CHECK(!reads_pass(traced));
    Vector<ScenePipeline> before;
    for (const ScenePipelineDesc& d : base) {
      CHECK(d.slot != ScenePipelineSlot::water_reflect);
      before.push_back(scene_pipeline_of(d));
    }
    Vector<ScenePipeline> rest;
    u32 passes = 0;
    for (const ScenePipelineDesc& d : with) {
      if (d.slot == ScenePipelineSlot::resolve) CHECK(reads_pass(d.specialization) == made);
      if (d.slot != ScenePipelineSlot::water_reflect) {
        rest.push_back(scene_pipeline_of(d));
        continue;
      }
      ++passes;
      CHECK(d.bindless_set);
      CHECK(std::strcmp(d.entry, "water_reflect_main") == 0);
      REQUIRE(d.specialization.count == traced.count);
      for (u32 i = 0; i < traced.count; ++i) {
        CHECK(d.specialization.ids[i] == traced.ids[i]);
        CHECK(d.specialization.values[i] == traced.values[i]);
      }
    }
    const bool same = rest == before;
    CHECK(same);
    CHECK(passes == (made ? 1u : 0u));
    CHECK(scene_pipeline_list(on, resolved, options).size() ==
          scene_pipeline_list(off, resolved, options).size() + passes);
  }
}

// R564 (`renderer.gi.split`): the sample pass's own module and entry with the hits' pass behind it,
// in the descriptions and in the hand-written list alike, and the two passes under one set of
// constants, since a hit is lit as the one-pass form lights it; with it off neither list names the
// split. Off any device.
TEST_CASE("renderer: the bounce is described in two passes only under its switch") {
  for (u32 bits = 0; bits < 32; ++bits) {
    INFO("bits " << bits);
    ScenePipelineFacts facts;
    facts.terrain = (bits & 1u) != 0;
    ResolvedSettings resolved;
    resolved.gi_mode = GiMode::Bounce;
    resolved.gi_hit_coarse_start = (bits & 16u) != 0;  // R588: a constant both must be given
    resolved.gi_split = (bits & 2u) != 0;
    resolved.gi_hit_read_one = (bits & 4u) != 0;  // R562: a constant both must be given
    resolved.gi_hit_sky_ray = (bits & 8u) != 0;   // R586: another
    const ScenePipelineOptions options;
    const ScenePipelineDesc* sample = nullptr;
    const ScenePipelineDesc* shade = nullptr;
    u32 folds = 0;
    const Vector<ScenePipelineDesc> all =
        describe_scene_pipelines(facts, resolved, options, gfx::Format::R8G8B8A8Unorm);
    for (const ScenePipelineDesc& d : all) {
      if (d.slot == ScenePipelineSlot::gi_sample) sample = &d;
      if (d.slot == ScenePipelineSlot::gi_shade) shade = &d;
      if (d.slot == ScenePipelineSlot::gi_fold) ++folds;
    }
    REQUIRE(sample != nullptr);
    CHECK(folds == 1);
    CHECK((shade != nullptr) == resolved.gi_split);
    const std::string module = std::string(resolved.gi_split ? "gi_split" : "gi_update") +
                               (facts.terrain ? "_terrain" : "");
    CHECK(sample->module == module);
    CHECK(std::strcmp(sample->entry, resolved.gi_split ? "gi_trace_main" : "gi_sample_main") == 0);
    if (shade != nullptr) {
      CHECK(shade->module == module);
      CHECK(std::strcmp(shade->entry, "gi_shade_main") == 0);
      CHECK(shade->push_bytes == sample->push_bytes);
      REQUIRE(shade->specialization.count == sample->specialization.count);
      for (u32 i = 0; i < shade->specialization.count; ++i) {
        CHECK(shade->specialization.ids[i] == sample->specialization.ids[i]);
        CHECK(shade->specialization.values[i] == sample->specialization.values[i]);
      }
    }
    u32 listed = 0;
    for (const ScenePipeline& p : scene_pipeline_list(facts, resolved, options))
      listed += p.shader == module && (p.entry == sample->entry || p.entry == "gi_shade_main");
    CHECK(listed == (resolved.gi_split ? 2u : 1u));
  }
}

// W241: a scene with no body `renderer.water.live_levels` left its levels (every scene with the
// switch off) is described without the fit's three pipelines, and one with a body is that list
// with the three added, in the descriptions and in the hand-written list alike. Off any device.
TEST_CASE("renderer: the live bodies' fit is described only for a scene that has one") {
  for (u32 bits = 0; bits < 4; ++bits) {
    INFO("bits " << bits);
    ResolvedSettings resolved;
    resolved.deform_pass = true;  // a live body is deformed under any settings
    resolved.rt_chain = (bits & 1u) != 0;
    resolved.vertex_path = (bits & 2u) != 0;
    ScenePipelineFacts none;
    none.water = true;
    ScenePipelineFacts fitted = none;
    fitted.live_fit = true;
    const ScenePipelineOptions options;
    const gfx::Format colour = gfx::Format::R8G8B8A8Unorm;
    const Vector<ScenePipelineDesc> base =
        describe_scene_pipelines(none, resolved, options, colour);
    const Vector<ScenePipelineDesc> with =
        describe_scene_pipelines(fitted, resolved, options, colour);
    const auto of_the_fit = [](const ScenePipelineDesc& d) {
      return std::strcmp(d.module, "live_fit") == 0;
    };
    u32 named = 0;
    for (const ScenePipelineDesc& d : base)
      named += of_the_fit(d) ? 1u : 0u;
    CHECK(named == 0u);
    // Every other description in its place, field for field as the name's and the slot's.
    REQUIRE(with.size() == base.size() + 3u);
    u32 at = 0;
    for (const ScenePipelineDesc& d : with) {
      const std::string wrong = field_error(d, fitted, resolved, options, colour);
      CHECK_MESSAGE(wrong.empty(), wrong);
      if (of_the_fit(d)) {
        ++named;
        continue;
      }
      REQUIRE(at < base.size());
      const bool same_slot = d.slot == base[at].slot && d.index == base[at].index;
      CHECK(same_slot);
      CHECK(std::strcmp(d.entry, base[at].entry) == 0);
      ++at;
    }
    CHECK(named == 3u);
    CHECK(at == base.size());
    CHECK(count_of(scene_pipeline_list(none, resolved, options), "live_fit") == 0u);
    CHECK(count_of(scene_pipeline_list(fitted, resolved, options), "live_fit") == 3u);
  }
}

// R226: the switch adds its own pipelines and moves no other. With
// `ResolvedSettings::trace_raster_drawn_only` clear the described list names nothing of
// cluster_mesh_drawn_only.slang, so a renderer made with the switch off asks for the pipelines it
// asked for before; set, the list is that one with the drawn-only draw added, and its masked
// variant where the scene has an alpha-tested material. Off any device.
TEST_CASE("renderer: the drawn-only rasterizer's pipelines are described only under its switch") {
  const auto is_module = [](const char* module) {
    return module != nullptr && std::strcmp(module, "cluster_mesh_drawn_only") == 0;
  };
  for (u32 bits = 0; bits < 4; ++bits) {
    ScenePipelineFacts facts;
    facts.masked = (bits & 1u) != 0;
    ResolvedSettings off;
    off.ray_path = true;
    off.settings.raster = RasterMode::RayTrace;
    off.rt_chain = true;
    off.shadows = (bits & 2u) != 0;
    ResolvedSettings on = off;
    on.trace_raster_drawn_only = true;
    const Vector<ScenePipelineDesc> base = describe_scene_pipelines(
        facts, off, ScenePipelineOptions{}, gfx::Format::R8G8B8A8Unorm);
    const Vector<ScenePipelineDesc> with = describe_scene_pipelines(
        facts, on, ScenePipelineOptions{}, gfx::Format::R8G8B8A8Unorm);
    INFO("bits " << bits);
    u32 named_off = 0;
    for (const ScenePipelineDesc& d : base) {
      const bool mine = d.slot == ScenePipelineSlot::drawn_only ||
                        d.slot == ScenePipelineSlot::drawn_only_masked || is_module(d.module) ||
                        is_module(d.fragment_module);
      named_off += mine ? 1u : 0u;
    }
    CHECK(named_off == 0);
    // Every other description is the base's, in the base's order.
    Vector<ScenePipeline> rest;
    u32 plain = 0;
    u32 masked = 0;
    for (const ScenePipelineDesc& d : with) {
      if (d.slot == ScenePipelineSlot::drawn_only) {
        ++plain;
        CHECK(d.kind == ScenePipelineKind::mesh);
        CHECK(is_module(d.module));
        CHECK(is_module(d.fragment_module));
        CHECK(std::strcmp(d.entry, "mesh_drawn_only_main") == 0);
        CHECK(std::strcmp(d.fragment_entry, "fs_visibility") == 0);
      } else if (d.slot == ScenePipelineSlot::drawn_only_masked) {
        ++masked;
        CHECK(d.kind == ScenePipelineKind::mesh);
        CHECK(std::strcmp(d.entry, "mesh_drawn_only_main_masked") == 0);
        CHECK(std::strcmp(d.fragment_entry, "fs_visibility_masked") == 0);
      } else {
        rest.push_back(scene_pipeline_of(d));
      }
    }
    Vector<ScenePipeline> before;
    for (const ScenePipelineDesc& d : base)
      before.push_back(scene_pipeline_of(d));
    const bool same = rest == before;
    CHECK(same);
    CHECK(plain == 1);
    CHECK(masked == (facts.masked ? 1u : 0u));
  }
}

// R435 (renderer.md, "A kept structure's instance leaves the traced lists"): where the switch
// applies, off any device, over every raster and shadow mode a device with rays resolves. A
// rasterized picture draws from the entries the switch would leave out, and so does a cascade; the
// cull's pipelines carry the switch for every run of theirs, so it may be on only in a renderer
// that traces its primary rays and draws no map. A path that ever gives a traced picture the maps
// fails here before it loses a caster.
TEST_CASE("renderer: the kept-structure switch is off wherever a rasterizer draws the lists") {
  struct Switch {
    tunables::Tunable* tunable = tunables::find("renderer.cull.kept_unlisted");
    std::string previous;
    Switch() {
      REQUIRE(tunable != nullptr);
      tunable->append_value(previous);
    }
    ~Switch() {
      if (tunable != nullptr) (void)tunable->set_from_text(previous);
    }
    Switch(const Switch&) = delete;
    Switch& operator=(const Switch&) = delete;
  };
  const Switch kept;
  std::string unset;
  kept.tunable->append_default(unset);
  CHECK(unset == "false");
  gfx::DeviceFeatures features;
  features.mesh_shader = features.buffer_int64_atomics = true;
  features.acceleration_structure = features.cluster_acceleration_structure = features.ray_query =
      true;
  u32 on = 0;
  u32 maps = 0;
  for (const char* asked : {"false", "true"}) {
    REQUIRE(kept.tunable->set_from_text(asked));
    for (const RasterMode raster :
         {RasterMode::Direct, RasterMode::Hardware, RasterMode::Software, RasterMode::Auto,
          RasterMode::Vertex, RasterMode::RayTrace}) {
      for (const ShadowMode shadows : {ShadowMode::Auto, ShadowMode::Off, ShadowMode::RayTraced,
                                       ShadowMode::Cascaded, ShadowMode::Hybrid}) {
        for (const bool forms : {false, true}) {
          RenderSettings settings;
          settings.raster = raster;
          settings.shadows = shadows;
          settings.rt_static_forms = forms;
          ResolvedSettings resolved;
          resolve_settings(settings, features, nullptr, resolved);
          const std::string value = asked;
          const u32 raster_mode = static_cast<u32>(raster);
          const u32 shadow_mode = static_cast<u32>(shadows);
          CAPTURE(value);
          CAPTURE(raster_mode);
          CAPTURE(shadow_mode);
          CAPTURE(forms);
          const bool wanted = value == "true" && forms && raster == RasterMode::RayTrace;
          CHECK(resolved.kept_unlisted == wanted);
          const bool on_with_maps = resolved.kept_unlisted && resolved.csm;
          CHECK_FALSE(on_with_maps);
          on += resolved.kept_unlisted ? 1u : 0u;
          maps += resolved.csm ? 1u : 0u;
        }
      }
    }
  }
  CHECK(on == 5);    // the ray path under each shadow mode, asked for, with forms kept
  CHECK(maps > 0u);  // the maps were among what was tried
}

// The constant (435) is on exactly the two pipelines that read it, the cull's instance passes —
// no ray's: a ray answers for a kept form from the instance's flag alone (R438) — and moves no
// name, no entry and no other word; clear, no description carries it, so a renderer made with the
// switch off asks for the pipelines it asked for before.
TEST_CASE("renderer: the kept-structure constant is on the cull's instance passes alone") {
  using Slot = ScenePipelineSlot;
  const auto reads = [](Slot slot) {
    return slot == Slot::cull_instances || slot == Slot::cull_node_instances;
  };
  // The value `spec` gives `id`, or ~0 for none.
  const auto value_of = [](const gfx::Specialization& spec, u32 id) {
    for (u32 i = 0; i < spec.count; ++i) {
      if (spec.ids[i] == id) return spec.values[i];
    }
    return ~0u;
  };
  u32 carried = 0;
  for (u32 bits = 0; bits < 16; ++bits) {
    ScenePipelineFacts facts;
    facts.masked = (bits & 1u) != 0;
    facts.foliage = facts.masked;
    facts.water = (bits & 2u) != 0;
    facts.terrain = (bits & 4u) != 0;
    facts.rt_cache = true;
    facts.dynamic = true;
    ResolvedSettings resolved;
    resolved.ray_path = true;
    resolved.rt_chain = true;
    resolved.settings.raster = RasterMode::RayTrace;
    resolved.shadows = (bits & 8u) != 0;
    resolved.gi_mode = resolved.shadows ? GiMode::Bounce : GiMode::Off;
    ScenePipelineOptions options;
    options.diagnose = gfx::k_resolve_diagnose_sun_pass;
    ResolvedSettings with = resolved;
    with.kept_unlisted = true;
    const Vector<ScenePipelineDesc> off =
        describe_scene_pipelines(facts, resolved, options, gfx::Format::R8G8B8A8Unorm);
    const Vector<ScenePipelineDesc> on =
        describe_scene_pipelines(facts, with, options, gfx::Format::R8G8B8A8Unorm);
    CAPTURE(bits);
    REQUIRE(off.size() == on.size());
    u32 here = 0;
    for (u32 i = 0; i < off.size(); ++i) {
      CAPTURE(i);
      const bool same_slot = off[i].slot == on[i].slot && off[i].index == on[i].index;
      CHECK(same_slot);
      const bool same_name = scene_pipeline_of(off[i]) == scene_pipeline_of(on[i]);
      CHECK(same_name);
      CHECK(value_of(off[i].specialization, gfx::k_spec_kept_unlisted) == ~0u);
      const bool wanted = reads(on[i].slot);
      CHECK(value_of(on[i].specialization, gfx::k_spec_kept_unlisted) == (wanted ? 1u : ~0u));
      here += wanted ? 1u : 0u;
      CHECK(on[i].specialization.count == off[i].specialization.count + (wanted ? 1u : 0u));
      for (u32 k = 0; k < off[i].specialization.count; ++k) {
        CHECK(value_of(on[i].specialization, off[i].specialization.ids[k]) ==
              off[i].specialization.values[k]);
      }
    }
    CHECK(here == 2u);
    carried += here;
  }
  CHECK(carried == 16u * 2u);
}

// R162: the sun's ray on alternating pixels takes the sun pass's slot and nothing else. Off, no
// description names its module; on, the descriptions and the hand-written list are the same but for
// that slot's module and entry, with the push constant and the constants of the pass it stands for;
// and with no sun pass described the switch moves nothing. Off any device.
TEST_CASE("renderer: the alternating sun pass is described only in the sun pass's place") {
  for (u32 bits = 0; bits < 8; ++bits) {
    ScenePipelineFacts facts;
    facts.water = (bits & 1u) != 0;
    facts.foliage = (bits & 2u) != 0;
    ScenePipelineOptions options;
    options.diagnose = (bits & 4u) != 0 ? gfx::k_resolve_diagnose_sun_pass : 0u;
    ResolvedSettings off;
    off.settings.raster = RasterMode::Hardware;
    off.shadows = true;
    ResolvedSettings on = off;
    on.sun_alternate = true;
    INFO("bits " << bits);
    const Vector<ScenePipelineDesc> base =
        describe_scene_pipelines(facts, off, options, gfx::Format::R8G8B8A8Unorm);
    const Vector<ScenePipelineDesc> with =
        describe_scene_pipelines(facts, on, options, gfx::Format::R8G8B8A8Unorm);
    REQUIRE(base.size() == with.size());
    u32 changed = 0;
    u32 named_off = 0;
    for (u32 i = 0; i < base.size(); ++i) {
      named_off += base[i].module != nullptr && std::strcmp(base[i].module, "sun_alternate") == 0
                       ? 1u
                       : 0u;
      CHECK(base[i].slot == with[i].slot);
      CHECK(base[i].push_bytes == with[i].push_bytes);
      const bool same = scene_pipeline_of(base[i]) == scene_pipeline_of(with[i]);
      if (same) continue;
      ++changed;
      CHECK(with[i].slot == ScenePipelineSlot::sun_pass);
      CHECK(std::strcmp(with[i].module, "sun_alternate") == 0);
      CHECK(std::strcmp(with[i].entry, "sun_alternate_main") == 0);
      CHECK(with[i].bindless_set == base[i].bindless_set);
    }
    CHECK(named_off == 0);
    CHECK(changed == (options.diagnose != 0u ? 1u : 0u));
    const Vector<ScenePipeline> listed_off = scene_pipeline_list(facts, off, options);
    const Vector<ScenePipeline> listed_on = scene_pipeline_list(facts, on, options);
    CHECK(count_of(listed_off, "sun_alternate") == 0);
    CHECK(count_of(listed_on, "sun_alternate") == changed);
    CHECK(count_of(listed_on, "resolve_half_sun") + changed ==
          count_of(listed_off, "resolve_half_sun"));
    CHECK(listed_on.size() == listed_off.size());
  }
}

// R162: **whatever specializes the sun pass specializes the alternating one**, or the two leave
// different pixels unasked and the resolve reads an answer nobody traced. Every description's
// constants are compared across the switch, plainly and with G267's blade section on, whose
// constant only the sun pass and the resolve carry; that half waits for the tunable to be in the
// tree and says so. It holds the descriptions. The queue makes the same pipeline by its own lines
// (`make_fact_pipelines`), which no case off a device reaches.
TEST_CASE("renderer: the alternating sun pass carries every constant the sun pass does") {
  ScenePipelineOptions options;
  options.diagnose = gfx::k_resolve_diagnose_sun_pass;
  ResolvedSettings off;
  off.settings.raster = RasterMode::Hardware;
  off.shadows = true;
  ResolvedSettings on = off;
  on.sun_alternate = true;
  // How many constants the sun pass has, after holding the two descriptions alike.
  const auto constants = [&](const ScenePipelineFacts& facts) {
    const Vector<ScenePipelineDesc> base =
        describe_scene_pipelines(facts, off, options, gfx::Format::R8G8B8A8Unorm);
    const Vector<ScenePipelineDesc> with =
        describe_scene_pipelines(facts, on, options, gfx::Format::R8G8B8A8Unorm);
    REQUIRE(base.size() == with.size());
    u32 count = 0;
    u32 sun_passes = 0;
    for (u32 i = 0; i < base.size(); ++i) {
      const gfx::Specialization& a = base[i].specialization;
      const gfx::Specialization& b = with[i].specialization;
      bool same = a.count == b.count;
      for (u32 k = 0; same && k < a.count; ++k)
        same = a.ids[k] == b.ids[k] && a.values[k] == b.values[k];
      INFO("description " << i);
      CHECK(same);
      if (base[i].slot != ScenePipelineSlot::sun_pass) continue;
      ++sun_passes;
      count = a.count;
    }
    CHECK(sun_passes == 1);
    return count;
  };
  tunables::Tunable* section = tunables::find("renderer.sward.blade_section");
  if (section == nullptr) MESSAGE("no renderer.sward.blade_section in this tree: compared plainly");
  for (const bool water : {false, true}) {
    ScenePipelineFacts facts;
    facts.water = water;
    INFO("water " << water);
    const u32 plain = constants(facts);
    if (section == nullptr) continue;
    std::string previous;
    section->append_value(previous);
    REQUIRE(section->set_from_text("true"));
    const u32 sectioned = constants(facts);
    REQUIRE(section->set_from_text(previous));
    CHECK(sectioned == plain + 1);  // or the comparison above compared nothing new
  }
}
