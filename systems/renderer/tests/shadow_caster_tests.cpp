// Shadow casters: a cluster the normal-cone test keeps out of the picture still casts its shadow.
//
// The cull pass drops a cluster whose triangles all face away from the **camera**, and the shadow
// rays trace the acceleration structures the frame builds from the cull output, so until
// 2026-09-24 such a cluster stopped casting as well — which is not a statement about the **light**
// at all. The fixture puts a caster between the sun and a ground plane with the camera on the far
// side, so the caster's lit face is the face the camera cannot see, and draws the ground's shadow
// three ways: cones off (the shadow the caster really casts), cones on with the casters dropped
// (what the renderer did), and cones on with the casters kept (what it does now). The comparison is
// the **set of shadowed ground pixels**, read through the resolve's shadow view
// (`gfx::ResolveMode::Shadow`: black where the sun's shadow ray is blocked), over the pixels that
// are ground in both pictures — cones off draws the back of a single-sided card, which covers some
// ground.
//
// Four casters, one scene each (docs/subsystems/geometry.md, "Normal cones", has the counts):
//
//   card    a single-sided square facing the sun: the whole shadow goes with the cone test.
//   slab    a closed box six hundredths thick. A ray that enters by the bottom and leaves by the
//           lit face crosses only faces the camera cannot see, but the bottom is too thin to have
//           a cluster of its own, so from this camera nothing is lost.
//   cube    a closed floating cube: **the convex case can lose too**. Lit from one side and seen
//           from the other and from above, its bottom and its lit face are both back-facing, and
//           a ray that enters by the bottom leaves by the lit face; where both are clusters with a
//           cone of their own, that part of its shadow goes.
//   ell     a closed L: a post with a foot reaching towards the sun, the concave case.
//
// The meshes are the LOD builder's leaves made into roots rather than the DAG it builds: a flat
// face simplifies with no error at all, so a built DAG draws its root — one cluster spanning every
// face, with no cone to test — and the case would not exist at any threshold. Real content has
// curvature, and its leaves have cones; the samples' numbers are in geometry.md.
#include "shadow_fixture.h"

#include <core/math/math.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/device.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

// The fixture — the ground, the four casters, the camera on their dark side and the helpers that
// draw and compare it — is shared with the cascaded shadow maps' tests (shadow_fixture.h).
using namespace engine::renderer::shadow_fixture;

TEST_CASE("renderer: a cluster the cone test drops from the picture still casts its shadow") {
  // The witness, on the CPU and so on every machine: from the fixture's camera the cone test drops
  // clusters of every caster, and all of the card's. Without that the comparison below could not
  // fail, and a test that cannot fail says nothing.
  for (const Caster caster : k_casters) {
    SceneData data;
    std::string error;
    REQUIRE_MESSAGE(make_scene(caster, data, error), error);
    u32 clusters = 0;
    const u32 culled = cone_culled(data, clusters);
    MESSAGE(std::string(caster_name(caster))
            << ": " << culled << " of " << clusters << " clusters face away from the camera");
    CHECK(culled > 0);
    if (caster == Caster::card) CHECK(culled == clusters);
  }

  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  // Both raster paths that trace shadows: the mesh shaders and the vertex path. They count their
  // drawn pairs in different words of their argument blocks, and the casters in neither, so both
  // are asked. `hw` on a device without mesh shaders is the vertex path, which has its own turn.
  const RasterMode modes[2] = {RasterMode::Hardware, RasterMode::Vertex};
  for (const RasterMode mode : modes) {
    if (mode == RasterMode::Hardware && !gpu.device.features().mesh_shader) {
      MESSAGE("hw path unavailable here: " << gpu.device.adapter().name
                                           << " has no VK_EXT_mesh_shader");
      continue;
    }
    for (const Caster caster : k_casters) {
      const Shot off = render(gpu.device, caster, mode, false, true);
      if (!off.available) {
        MESSAGE("ray-traced shadows unavailable here: " << off.why);
        return;
      }
      const Shot dropped = render(gpu.device, caster, mode, true, false);
      const Shot kept = render(gpu.device, caster, mode, true, true);
      const Compared lost = compare_ground(off, dropped);
      const Compared fixed = compare_ground(off, kept);
      MESSAGE(std::string(raster_name(mode))
              << " " << std::string(caster_name(caster)) << ": ground " << lost.ground
              << " px; shadowed with cones off " << lost.shadow_a << ", cones on without casters "
              << lost.shadow_b << " (" << lost.differ << " differ), with " << kept.casters
              << " casters " << fixed.shadow_b << " (" << fixed.differ << " differ); visible pairs "
              << off.visible << " / " << dropped.visible << " / " << kept.visible);
      CHECK(lost.shadow_a > 200);  // the caster throws a real shadow onto the ground in view
      // Dropping the casters loses the card's whole shadow and part of the closed cube's. The slab
      // and the L keep theirs from this camera: every ray that reaches them crosses a cluster the
      // camera can see, because their back faces share clusters with faces that it can.
      if (caster == Caster::card) CHECK(lost.shadow_b == 0);
      if (caster == Caster::card || caster == Caster::cube) {
        CHECK(lost.differ > 0);
        CHECK(lost.shadow_b < lost.shadow_a);
      }
      // And the casters restore every pixel of it, with the picture's own cut: the kept frame draws
      // exactly the pairs the dropped one does, and builds the rest only into the shadows.
      CHECK(fixed.differ == 0);
      CHECK(kept.casters > 0);
      CHECK(kept.visible == dropped.visible);
      CHECK(kept.visible + kept.casters == off.visible);
      // The ids of the two cones-on pictures are the same words: a caster is never drawn.
      CHECK(id_differences(kept, dropped) == 0);
    }
  }
}

TEST_CASE("renderer: the ray path traces the casters' shadows and not the casters") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  // The card: every cluster of it is a caster, so it is the case where a primary ray that saw the
  // casters would draw something the raster path does not.
  const Shot dropped = render(gpu.device, Caster::card, RasterMode::RayTrace, true, false);
  if (!dropped.available) {
    MESSAGE("rt path unavailable here: " << dropped.why);
    return;
  }
  const Shot kept = render(gpu.device, Caster::card, RasterMode::RayTrace, true, true);
  const Shot off = render(gpu.device, Caster::card, RasterMode::RayTrace, false, true);
  const u32 differing_ids = id_differences(kept, dropped);
  const Compared lost = compare_ground(off, dropped);
  const Compared fixed = compare_ground(off, kept);
  MESSAGE("rt path, card: " << differing_ids << " id words differ with the casters in the "
                            << "structures; shadowed ground " << lost.shadow_a << " cones off, "
                            << lost.shadow_b << " without casters, " << fixed.shadow_b << " with "
                            << kept.casters);
  // The primary rays cull non-opaque geometry, and a caster is the only non-opaque geometry.
  CHECK(differing_ids == 0);
  CHECK(kept.casters > 0);
  CHECK(lost.differ > 0);
  CHECK(fixed.differ == 0);
}

// **The casters in instances of their own** (R140; renderer.md, "The casters in instances of their
// own"): with `renderer.rt.caster_instances` a caster is built into a structure of its own under a
// top-level record the camera's rays leave out, opaque where its material is; without it, into its
// instance's structure, non-opaque. Every caster of the fixture, cone-culled (the default camera)
// and outside the frustum (a camera turned away from the casters, `off_view`), deformed by the
// pool or rigid, on both raster paths that trace shadows and on the ray path, shaded and in the
// shadow view: the same bytes and the same ids both ways, the same casters counted.
namespace {
struct CasterTunable {
  explicit CasterTunable(bool own) {
    REQUIRE(tunables::apply_overrides(own ? "renderer.rt.caster_instances=true"
                                          : "renderer.rt.caster_instances=false"));
  }
  ~CasterTunable() { (void)tunables::apply_overrides("renderer.rt.caster_instances=false"); }
  CasterTunable(const CasterTunable&) = delete;
  CasterTunable& operator=(const CasterTunable&) = delete;
};

Shot render_caster_records(const gfx::Device& device, Caster caster, ShotOptions options,
                           bool own) {
  CasterTunable scope(own);
  return render(device, caster, options);
}

u32 color_differences(const Shot& a, const Shot& b) {
  REQUIRE(a.frame.color.size() == b.frame.color.size());
  u32 differ = 0;
  const u32 bytes = static_cast<u32>(a.frame.color.size());
  for (u32 p = 0; p + 4 <= bytes; p += 4)
    differ += std::memcmp(&a.frame.color[p], &b.frame.color[p], 4) != 0 ? 1u : 0u;
  return differ;
}
}  // namespace

TEST_CASE(
    "renderer: casters in records of their own draw the bytes casters in their instance's did") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  struct Case {
    const char* name;
    RasterMode raster;
    u32 view_mode;
    bool off_frustum;
    bool deform;
  };
  const u32 shadow_view = static_cast<u32>(gfx::ResolveMode::Shadow);
  const u32 shaded_view = static_cast<u32>(gfx::ResolveMode::Shaded);
  const Case cases[] = {
      {"hw, shadow view", RasterMode::Hardware, shadow_view, false, false},
      {"hw, shaded", RasterMode::Hardware, shaded_view, false, false},
      {"vertex, shadow view", RasterMode::Vertex, shadow_view, false, false},
      {"rt, shaded", RasterMode::RayTrace, shaded_view, false, false},
      {"hw, off the frustum", RasterMode::Hardware, shadow_view, true, false},
      {"hw, off the frustum, deformed", RasterMode::Hardware, shadow_view, true, true},
      {"rt, off the frustum", RasterMode::RayTrace, shaded_view, true, false},
  };
  u32 compared = 0;
  for (const Case& c : cases) {
    if (c.raster == RasterMode::Hardware && !gpu.device.features().mesh_shader) {
      MESSAGE(c.name << ": no mesh shaders here");
      continue;
    }
    for (const Caster caster : k_casters) {
      ShotOptions options;
      options.raster = c.raster;
      options.view_mode = c.view_mode;
      options.deform = c.deform;
      if (c.off_frustum) {
        // shadow_map_tests.cpp's off-frustum camera: low over the ground, looking down beside the
        // caster, which is outside the frustum and casts into it.
        options.eye = Vec3{-0.85f, 0.6f, 0.0f};
        options.target = Vec3{-0.85f, 0.0f, 0.05f};
      }
      const Shot own = render_caster_records(gpu.device, caster, options, true);
      if (!own.available) {
        MESSAGE(c.name << ": unavailable here: " << own.why);
        break;
      }
      const Shot shared = render_caster_records(gpu.device, caster, options, false);
      REQUIRE(shared.available);
      const u32 ids = id_differences(own, shared);
      const u32 colors = color_differences(own, shared);
      MESSAGE(c.name << " " << caster_name(caster) << ": " << own.casters << " casters; " << ids
                     << " id words and " << colors << " pixels differ");
      CHECK(own.casters == shared.casters);
      CHECK(own.visible == shared.visible);
      CHECK(ids == 0);
      CHECK(colors == 0);
      if (own.casters > 0) ++compared;
    }
  }
  // Somewhere the frames had casters to put in records of their own, or the case said nothing.
  if (gpu.device.features().ray_query) CHECK(compared > 0);
}

TEST_CASE("renderer: the casters' own records are laid out only where there are casters") {
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  features.acceleration_structure = true;
  features.cluster_acceleration_structure = true;
  features.ray_query = true;
  ResolvedSettings resolved;
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  resolve_settings(settings, features, nullptr, resolved);
  CHECK(resolved.casters);
  CHECK_FALSE(resolved.caster_instances);  // the default: off until it is free at 4K (R140)
  {
    CasterTunable on(true);
    resolve_settings(settings, features, nullptr, resolved);
    CHECK(resolved.casters);
    CHECK(resolved.caster_instances);  // a session opts in
    settings.shadow_casters = false;
    resolve_settings(settings, features, nullptr, resolved);
    CHECK_FALSE(resolved.caster_instances);  // no casters, no records for them
    settings.shadow_casters = true;
  }
  CasterTunable off(false);
  resolve_settings(settings, features, nullptr, resolved);
  CHECK(resolved.casters);
  CHECK_FALSE(resolved.caster_instances);  // the tunable turns it back
}

TEST_CASE("renderer: the casters are on only where they mean something") {
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  features.acceleration_structure = true;
  features.cluster_acceleration_structure = true;
  features.ray_query = true;
  ResolvedSettings resolved;
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  resolve_settings(settings, features, nullptr, resolved);
  CHECK(resolved.casters);  // the default: shadows traced, cones on
  settings.cone = false;
  resolve_settings(settings, features, nullptr, resolved);
  CHECK_FALSE(resolved.casters);  // nothing is cone-culled
  settings.cone = true;
  settings.shadow_casters = false;
  resolve_settings(settings, features, nullptr, resolved);
  CHECK_FALSE(resolved.casters);  // asked not to
  settings.shadow_casters = true;
  settings.shadows = ShadowMode::Off;
  settings.raster = RasterMode::RayTrace;
  resolve_settings(settings, features, nullptr, resolved);
  CHECK_FALSE(resolved.casters);  // the ray path without shadows has no shadow ray to serve
  settings.shadows = ShadowMode::RayTraced;
  settings.rt_templates = true;
  resolve_settings(settings, features, nullptr, resolved);
  CHECK_FALSE(resolved.casters);  // a template's flags are opaque: a caster could not be hidden
  settings.rt_templates = false;
  features.ray_query = false;
  settings.shadows = ShadowMode::Auto;
  settings.raster = RasterMode::Hardware;
  resolve_settings(settings, features, nullptr, resolved);
  CHECK_FALSE(resolved.casters);  // no shadows at all
}

// ---- the Khronos samples: what the casters restore, and what they cost ------------------------
//
// The measurement the decision rests on (docs/subsystems/geometry.md, "Normal cones"), kept as code
// so it can be re-taken rather than re-argued. Skipped by default: it needs the samples
// (`tools/fetch-samples.ps1`), it renders a few hundred frames, and it asserts only what the
// fixture above already pins. Run it, in a release build and under the GPU lock, with
//
//     engine_renderer_tests -tc='renderer: shadow casters on the Khronos samples' -ns -s
//
// Every sample is drawn alone and standing on a ground plane (the realistic case for a cast
// shadow), from eight yaws of the orbit engine-view uses, three ways: cones off, cones on with the
// casters dropped, cones on with them kept. The pixel counts compare the two cones-on frames, whose
// ids are the same words, so any pixel that differs is a shadow and nothing else.
namespace {

// One configuration of the three, alive for a whole sample so every yaw is drawn by the same GPU
// scene.
struct SampleRig {
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  bool open(const gfx::Device& device, const SceneData& data, bool cone, bool casters, u32 width,
            u32 height, std::string& error) {
    RenderSettings settings;
    settings.raster = RasterMode::Hardware;
    settings.shadows = ShadowMode::RayTraced;
    settings.cone = cone;
    settings.shadow_casters = casters;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc desc;
    desc.width = width;
    desc.height = height;
    return renderer.create(device, scene, resolved, desc, &error);
  }
};

}  // namespace

TEST_CASE("renderer: shadow casters on the Khronos samples" * doctest::skip()) {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  if (!gpu.device.features().cluster_acceleration_structure || !gpu.device.features().ray_query) {
    MESSAGE("ray-traced shadows unavailable here");
    return;
  }
  test::TempDir dir("shadow-casters");
  const std::string ground = dir.file("ground.glb");
  REQUIRE(write_ground_glb(ground));
  const char* k_samples[] = {"FlightHelmet/FlightHelmet.gltf",
                             "SciFiHelmet/SciFiHelmet.gltf",
                             "BoomBox/BoomBox.glb",
                             "Lantern/Lantern.glb",
                             "Corset/Corset.glb",
                             "Avocado/Avocado.glb",
                             "Suzanne/Suzanne.gltf",
                             "Fox/Fox.glb",
                             "RiggedFigure/RiggedFigure.glb"};
  constexpr u32 k_w = 1280;
  constexpr u32 k_h = 720;
  constexpr u32 k_yaws = 8;
  constexpr u32 k_timed_frames = 240;
  for (const char* relative : k_samples) {
    const std::string path =
        test::data_path(std::string(ENGINE_SOURCE_DIR "/content/samples/") + relative,
                        std::string("content/samples/") + relative);
    if (!test::path_exists(path)) {
      MESSAGE("skipped, not fetched (tools/fetch-samples.ps1): " << path);
      continue;
    }
    const std::string sample(relative);
    // The sample alone (its shadows fall on itself), standing on a ground six radii wide (the
    // realistic case for a cast shadow), and — for the FlightHelmet — the 3x3 grid engine-view's
    // `--grid-instances 3` draws, where a helmet's casters could shadow its neighbours. The camera
    // frames the sample's own bounds, not the ground's.
    for (u32 variant = 0; variant < 3; ++variant) {
      if (variant == 2 && sample.find("FlightHelmet") == std::string::npos) continue;
      SceneDesc desc;
      desc.meshes.push_back(path);
      desc.ddc = dir.path() + "/ddc";
      std::string error;
      SceneData probe;
      REQUIRE_MESSAGE(load_scene(desc, probe, error), error);
      if (variant == 1) {
        f32 lowest = 1e30f;
        for (const Vec3& v : probe.lod.mesh.vertices)
          lowest = std::min(lowest, v.y);
        desc.meshes.push_back(ground);
        SceneInstance model;
        model.mesh = 0;
        desc.instances.push_back(model);
        SceneInstance floor;
        floor.mesh = 1;
        // A sample by the origin. (`relative` is the sample's path in this loop.)
        const Vec3 probe_center = engine::relative(probe.center, WorldPos::origin());
        floor.transform.position = Vec3{probe_center.x, lowest, probe_center.z};
        floor.transform.scale = Vec3{6.0f * probe.radius, 1.0f, 6.0f * probe.radius};
        desc.instances.push_back(floor);
      }
      if (variant == 2) desc.grid_instances = 3;
      SceneData data;
      REQUIRE_MESSAGE(load_scene(desc, data, error), error);
      const WorldPos focus = variant == 1 ? probe.center : data.center;
      const f32 reach = variant == 1 ? probe.radius : data.radius;
      const std::string where =
          sample + (variant == 0 ? " alone" : (variant == 1 ? " on a ground" : " 3x3 grid"));

      SampleRig rigs[3];  // cones off; cones on, casters dropped; cones on, casters kept
      const bool cones[3] = {false, true, true};
      const bool keep[3] = {true, false, true};
      for (u32 k = 0; k < 3; ++k)
        REQUIRE_MESSAGE(rigs[k].open(gpu.device, data, cones[k], keep[k], k_w, k_h, error), error);

      // Eight yaws at engine-view's pitch, and eight more low over the horizon, which is where a
      // camera looks back towards the sun under an object.
      const f32 pitches[2] = {k_orbit_pitch, 0.12f};
      u32 worst_view = 0;
      u32 worst_casters = 0;
      u64 total_sun = 0;
      u64 total_shaded = 0;
      u64 total_restore = 0;
      u64 total_ids = 0;
      u64 total_casters = 0;
      u64 total_pairs_on = 0;
      for (u32 view = 0; view < 2 * k_yaws; ++view) {
        const u32 y = view % k_yaws;
        const f32 pitch = pitches[view / k_yaws];
        const f32 yaw = k_two_pi * static_cast<f32>(y) / static_cast<f32>(k_yaws);
        FrameDesc frame;
        frame.camera = orbit_camera_at(focus, reach, 0.0f, yaw, pitch);
        CaptureChannels channels;
        channels.ids = true;
        CapturedFrame shadow[3];
        CapturedFrame shaded[3];
        u32 pairs[3] = {};
        u32 casters = 0;
        for (u32 k = 0; k < 3; ++k) {
          frame.view_mode = static_cast<u32>(gfx::ResolveMode::Shadow);
          REQUIRE_MESSAGE(rigs[k].renderer.capture(frame, channels, shadow[k], &error), error);
          pairs[k] = rigs[k].renderer.stats().visible_pairs();
          if (k == 2) casters = rigs[k].renderer.stats().shadow_casters;
          frame.view_mode = static_cast<u32>(gfx::ResolveMode::Shaded);
          REQUIRE_MESSAGE(rigs[k].renderer.capture(frame, channels, shaded[k], &error), error);
        }
        // Dropped against kept. Their ids are the same words except where two surfaces tie in
        // depth and the atomic's order picks one (a coincident pair of the FlightHelmet's, for
        // one), so a pixel whose ids agree and whose colour does not is a shadow and nothing else.
        u32 ids_differ = 0;
        u32 sun_differ = 0;
        u32 shaded_differ = 0;
        u32 sun_shadowed = 0;
        u32 restore_differ = 0;  // kept against cones off, where both show the same triangle
        const u32 pixels = k_w * k_h;
        for (u32 p = 0; p < pixels; ++p) {
          bool same_ids = true;
          bool same_as_off = true;
          for (u32 c = 0; c < k_id_words; ++c) {
            const u32 w = p * k_id_words + c;
            same_ids = same_ids && shadow[1].ids[w] == shadow[2].ids[w];
            same_as_off = same_as_off && shadow[0].ids[w] == shadow[2].ids[w];
          }
          ids_differ += same_ids ? 0u : 1u;
          sun_shadowed += shadow[2].color[u64{p} * 4] == 0 ? 1u : 0u;
          if (!same_ids) continue;
          sun_differ += shadow[1].color[u64{p} * 4] != shadow[2].color[u64{p} * 4] ? 1u : 0u;
          bool shade_same = true;
          for (u32 c = 0; c < 3; ++c)
            shade_same =
                shade_same && shaded[1].color[u64{p} * 4 + c] == shaded[2].color[u64{p} * 4 + c];
          shaded_differ += shade_same ? 0u : 1u;
          if (same_as_off && shadow[2].ids[p * k_id_words] != k_no_id) {
            restore_differ += shadow[0].color[u64{p} * 4] != shadow[2].color[u64{p} * 4] ? 1u : 0u;
          }
        }
        MESSAGE(where << " yaw " << y * 45 << " pitch " << pitch << ": pairs " << pairs[0]
                      << " off / " << pairs[1] << " on, " << casters << " casters; covered "
                      << shadow[2].covered << ", sun-shadowed " << sun_shadowed
                      << "; casters change the sun's shadow on " << sun_differ
                      << " px and the shaded picture on " << shaded_differ << " px; ids differ "
                      << ids_differ << "; kept vs cones off differ on " << restore_differ);
        total_sun += sun_differ;
        total_shaded += shaded_differ;
        total_restore += restore_differ;
        total_ids += ids_differ;
        total_casters += casters;
        total_pairs_on += pairs[1];
        if (casters > worst_casters) {
          worst_casters = casters;
          worst_view = view;
        }
      }
      MESSAGE(where << ", all 16 views: casters " << total_casters << " beside " << total_pairs_on
                    << " drawn pairs; sun " << total_sun << " px, shaded " << total_shaded
                    << " px, kept vs off " << total_restore << ", tied ids " << total_ids);

      // The cost, at the view with the most casters: the same frames three ways, timed. Each
      // configuration is warmed up first and the three are timed twice, forwards and backwards,
      // because a GPU that is still raising its clocks makes whichever runs first look slowest.
      // The FlightHelmet alone is also timed at the finest cut (`lod_px` 0), which is the most
      // clusters — and so the most casters — a frame of it can have.
      FrameDesc timed;
      timed.camera = orbit_camera_at(
          focus, reach, 0.0f,
          k_two_pi * static_cast<f32>(worst_view % k_yaws) / static_cast<f32>(k_yaws),
          pitches[worst_view / k_yaws]);
      const bool finest = variant == 0 && sample.find("FlightHelmet") != std::string::npos;
      for (u32 cut = 0; cut < (finest ? 2u : 1u); ++cut) {
        timed.lod_px = cut == 0 ? -1.0f : 0.0f;
        for (u32 pass = 0; pass < 6; ++pass) {
          const u32 k = pass < 3 ? pass : 5 - pass;
          SceneRenderer& r = rigs[k].renderer;
          for (u32 f = 0; f < 60; ++f) {
            timed.frame_index = f;
            REQUIRE_MESSAGE(r.render_offscreen(timed, &error), error);
          }
          r.reset_stats();
          for (u32 f = 0; f < k_timed_frames; ++f) {
            timed.frame_index = f;
            REQUIRE_MESSAGE(r.render_offscreen(timed, &error), error);
          }
          const Stats& s = r.stats();
          const std::string name = k == 0 ? "cones off" : (k == 1 ? "dropped" : "kept");
          MESSAGE(where << std::string(cut == 0 ? "" : " finest cut") << " view " << worst_view
                        << " " << name << ": " << s.visible_pairs() << " pairs + "
                        << s.shadow_casters << " casters; ms cull " << s.cull_ms() << " hw "
                        << s.hw_ms() << " rt " << s.rt_ms() << " (clas " << s.clas_ms()
                        << ") resolve " << s.resolve_ms() << " total " << s.total_ms() << " over "
                        << s.timed_frames << " frames");
        }
      }
    }
  }
}

// **The sun's shadow in a pass of its own** (R283; docs/experiments/resolve-in-passes.md): under
// `renderer.shadow.sun_pass` the sun's ray is asked by a compute pass before the resolve and the
// resolve reads its bit, so the picture is the same bytes — the shadow view and the shaded picture,
// a rigid caster and the same caster read out of the deformed-vertex pool (a wave, so the pool's
// positions are not the rest pose), on every raster path that traces. The witnesses: the caster
// throws a shadow the comparison covers, and the diagnostic mask's sun bit
// (`renderer.resolve.diagnose=1`, a wrong picture by design) takes it away, which says the
// specialization reaches the resolve's pipeline. Alpha-tested casters are alpha_mask_tests.cpp's.
TEST_CASE("renderer: the sun pass draws the resolve's own sun shadow, byte for byte") {
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.shadow.sun_pass=false");
      (void)tunables::apply_overrides("renderer.resolve.diagnose=0");
    }
  } restore;
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const RasterMode modes[2] = {RasterMode::Hardware, RasterMode::Vertex};
  u32 compared = 0;
  for (const RasterMode mode : modes) {
    if (mode == RasterMode::Hardware && !gpu.device.features().mesh_shader) {
      MESSAGE("hw path unavailable here: " << gpu.device.adapter().name
                                           << " has no VK_EXT_mesh_shader");
      continue;
    }
    for (const bool deform : {false, true}) {
      for (const u32 view : {static_cast<u32>(gfx::ResolveMode::Shadow),
                             static_cast<u32>(gfx::ResolveMode::Shaded)}) {
        ShotOptions options;
        options.raster = mode;
        options.view_mode = view;
        options.deform = deform;
        options.deform_kind = gfx::k_deform_wave;
        options.frame_index = 17;
        REQUIRE(tunables::apply_overrides("renderer.shadow.sun_pass=false"));
        const Shot off = render(gpu.device, Caster::cube, options);
        if (!off.available) {
          MESSAGE("ray-traced shadows unavailable here: " << off.why);
          return;
        }
        REQUIRE(tunables::apply_overrides("renderer.shadow.sun_pass=true"));
        const Shot on = render(gpu.device, Caster::cube, options);
        REQUIRE(tunables::apply_overrides("renderer.shadow.sun_pass=false"));
        // The pass ran (R283 S4): its bit in the resolve's word and its pipeline made; off, neither.
        CHECK(on.resolve_diagnose == gfx::k_resolve_diagnose_sun_pass);
        CHECK(on.sun_pass_built);
        CHECK(off.resolve_diagnose == 0u);
        CHECK(!off.sun_pass_built);
        // The control: the same picture drawn again with the switch off, by a renderer of its own.
        const Shot again = render(gpu.device, Caster::cube, options);
        u32 shadow = 0;
        u32 differ = 0;
        u32 control = 0;
        const u32 pixels = off.frame.width * off.frame.height;
        for (u32 p = 0; p < pixels; ++p) {
          if (is_ground(off, p) && shadowed(off, p)) ++shadow;
          if (std::memcmp(&off.frame.color[u64{p} * 4], &on.frame.color[u64{p} * 4], 4) != 0) {
            if (differ < 12)
              MESSAGE("differs at " << p % off.frame.width << "," << p / off.frame.width
                                    << (is_ground(off, p) ? " ground " : " caster ")
                                    << u32{off.frame.color[u64{p} * 4]} << " -> "
                                    << u32{on.frame.color[u64{p} * 4]});
            ++differ;
          }
          if (std::memcmp(&off.frame.color[u64{p} * 4], &again.frame.color[u64{p} * 4], 4) != 0)
            ++control;
        }
        MESSAGE("control (off twice): " << control << " px differ");
        MESSAGE(std::string(raster_name(mode))
                << std::string(deform ? " deformed" : " rigid") << " view " << view << ": " << shadow
                << " shadowed ground px, " << differ << " differ with the sun pass");
        if (view == static_cast<u32>(gfx::ResolveMode::Shadow)) CHECK(shadow > 200);
        CHECK(differ == 0);
        CHECK(id_differences(off, on) == 0);
        if (deform) CHECK(on.deform_entries > 0);
        ++compared;
      }
    }
  }
  // The diagnostic mask reaches the pipeline: with the sun's rays taken out, nothing is shadowed.
  REQUIRE(tunables::apply_overrides("renderer.resolve.diagnose=1"));
  ShotOptions options;
  options.raster = gpu.device.features().mesh_shader ? RasterMode::Hardware : RasterMode::Vertex;
  const Shot lit = render(gpu.device, Caster::cube, options);
  REQUIRE(tunables::apply_overrides("renderer.resolve.diagnose=0"));
  u32 shadow = 0;
  for (u32 p = 0; p < lit.frame.width * lit.frame.height; ++p)
    if (is_ground(lit, p) && shadowed(lit, p)) ++shadow;
  MESSAGE("diagnose=1: " << shadow << " shadowed ground px; " << compared << " pairs compared");
  CHECK(shadow == 0);
  CHECK(compared > 0);
  // R283 M5: the renderer names the word a wrong picture was drawn with, which both hosts copy
  // into a flight's summary (`FlythroughSummary::resolve_diagnose`) and engine-view into its report
  // (`renderer::resolve_diagnose_of`, the same word before the renderer exists).
  CHECK(lit.resolve_diagnose == 1u);
}

// **The sun pass over water** (R283 M1): the pass leaves a water pixel to the resolve only where
// the resolve shades it by the water's own model, which asks its own rays — the shaded view. The
// shadow view asks a water pixel's sun before the water branch and reads the pass's bit, so the
// pass traces it there; without that the shadow view under the switch drew every water pixel lit.
// A ground that is a water body under the cube's shadow, the shadow view and the shaded picture,
// the switch off against on: the same bytes, with the shadowed water pixels as the witness.
TEST_CASE("renderer: the sun pass draws the same shadow over water") {
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.shadow.sun_pass=false"); }
  } restore;
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const RasterMode mode =
      gpu.device.features().mesh_shader ? RasterMode::Hardware : RasterMode::Vertex;
  for (const u32 view : {static_cast<u32>(gfx::ResolveMode::Shadow),
                         static_cast<u32>(gfx::ResolveMode::Shaded)}) {
    ShotOptions options;
    options.raster = mode;
    options.view_mode = view;
    options.water_ground = true;
    REQUIRE(tunables::apply_overrides("renderer.shadow.sun_pass=false"));
    const Shot off = render(gpu.device, Caster::cube, options);
    if (!off.available) {
      MESSAGE("ray-traced shadows unavailable here: " << off.why);
      return;
    }
    REQUIRE(tunables::apply_overrides("renderer.shadow.sun_pass=true"));
    const Shot on = render(gpu.device, Caster::cube, options);
    REQUIRE(tunables::apply_overrides("renderer.shadow.sun_pass=false"));
    CHECK(off.water);
    CHECK(on.resolve_diagnose == gfx::k_resolve_diagnose_sun_pass);
    CHECK(on.sun_pass_built);
    u32 shadow = 0;
    u32 differ = 0;
    const u32 pixels = off.frame.width * off.frame.height;
    for (u32 p = 0; p < pixels; ++p) {
      if (is_ground(off, p) && shadowed(off, p)) ++shadow;
      if (std::memcmp(&off.frame.color[u64{p} * 4], &on.frame.color[u64{p} * 4], 4) != 0) {
        if (differ < 12)
          MESSAGE("differs at " << p % off.frame.width << "," << p / off.frame.width
                                << std::string(is_ground(off, p) ? " water " : " caster ")
                                << u32{off.frame.color[u64{p} * 4]} << " -> "
                                << u32{on.frame.color[u64{p} * 4]});
        ++differ;
      }
    }
    MESSAGE(std::string(raster_name(mode)) << " view " << view << ": " << shadow
                                           << " shadowed water px, " << differ
                                           << " differ with the sun pass");
    if (view == static_cast<u32>(gfx::ResolveMode::Shadow)) CHECK(shadow > 200);
    CHECK(differ == 0);
    CHECK(id_differences(off, on) == 0);
  }
}

// **The resolve's sweep** (R316; docs/experiments/resolve-in-passes.md, "Each term timed out"): the
// word a frame takes out at run time, from its index. Off, 0 on every frame; a step of n frames,
// the word 0 for the first n of every cycle and then each term for n; -t, term t on every frame.
TEST_CASE("renderer: the resolve's sweep steps its word by the frame") {
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.resolve.sweep=0"); }
  } restore;
  CHECK(!resolve_sweep_tunable());
  CHECK(resolve_sweep_word(7) == 0u);
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=2"));
  CHECK(resolve_sweep_tunable());
  const u32 cycle = 2u * (gfx::k_resolve_sweep_term_count + 1u);
  for (u32 f = 0; f < 2u * cycle; ++f) {
    const u32 step = (f / 2u) % (gfx::k_resolve_sweep_term_count + 1u);
    const u32 want = step == 0u ? 0u : gfx::k_resolve_sweep_terms[step - 1u];
    CHECK(resolve_sweep_word(f) == want);
  }
  CHECK(resolve_sweep_word(2) == 7u);                              // every ray first
  CHECK(resolve_sweep_word(18) == gfx::k_resolve_diagnose_water);  // R316's terms keep their places
  // R319's split after them, the three parts together its last; then R325's three, the water's
  // pixels with the sun's ray last of all.
  CHECK(resolve_sweep_word(20) == gfx::k_resolve_diagnose_water_pixels);
  CHECK(resolve_sweep_word(30) == (gfx::k_resolve_diagnose_water_pixels |
                                   gfx::k_resolve_diagnose_wet | gfx::k_resolve_diagnose_open_sea));
  CHECK(resolve_sweep_word(32) == gfx::k_resolve_diagnose_water_reflect);
  CHECK(resolve_sweep_word(34) == gfx::k_resolve_diagnose_water_reflect_shade);
  CHECK(resolve_sweep_word(36) ==
        (gfx::k_resolve_diagnose_water_pixels | gfx::k_resolve_diagnose_sun));
  // R329's two halves last of all.
  CHECK(resolve_sweep_word(38) == gfx::k_resolve_diagnose_water_reflect_ambient);
  CHECK(resolve_sweep_word(cycle - 1u) == gfx::k_resolve_diagnose_water_reflect_root);
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=-2"));
  CHECK(resolve_sweep_word(0) == gfx::k_resolve_diagnose_sun);
  CHECK(resolve_sweep_word(12345) == gfx::k_resolve_diagnose_sun);
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=-20"));  // the last term, held
  CHECK(resolve_sweep_word(3) == gfx::k_resolve_sweep_terms[gfx::k_resolve_sweep_term_count - 1u]);
  // R325's two bits are the last the word holds above the stop word: each fits, bit 21 at 31.
  for (const u32 part : {gfx::k_resolve_diagnose_water_pixels, gfx::k_resolve_diagnose_wet,
                         gfx::k_resolve_diagnose_open_sea, gfx::k_resolve_diagnose_water_reflect,
                         gfx::k_resolve_diagnose_water_reflect_shade})
    CHECK(((part << gfx::k_resolve_sweep_shift) >> gfx::k_resolve_sweep_shift) == part);
  // Every term is a measurement bit and fits above the stop word as the run-time word carries it:
  // every term before R329's as it always did, R329's two at bits 3 and 4
  // (gfx::resolve_sweep_pack), where no term's own bit is. Fails if a term's packed form loses a
  // bit or meets the stop word.
  for (const u32 term : gfx::k_resolve_sweep_terms) {
    const u32 packed = gfx::resolve_sweep_pack(term);
    CHECK((term & ~gfx::k_resolve_diagnose_measure) == 0u);
    CHECK(((packed << gfx::k_resolve_sweep_shift) & 0x1ffu) == 0u);
    CHECK(((packed << gfx::k_resolve_sweep_shift) >> gfx::k_resolve_sweep_shift) == packed);
    CHECK((((packed & 24u) << 24u) | (packed & ~24u)) == term);  // the shader's unpacking
    if ((term & gfx::k_resolve_sweep_packed) == 0u) CHECK(packed == term);
  }
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=2"));
  CHECK(resolve_stop_word(38) == (8u << gfx::k_resolve_sweep_shift));   // the ambient half, bit 3
  CHECK(resolve_stop_word(40) == (16u << gfx::k_resolve_sweep_shift));  // the root half, bit 4
  // R325's shortcut keys the pipeline and never rides the run-time word: on, it is bit 22 of the
  // word a renderer is made with wherever the resolve traces shadows, and nowhere else; off, the
  // word is the one the tree makes without it. Fails if the switch reaches the run-time word.
  struct RestoreLite {
    ~RestoreLite() { (void)tunables::apply_overrides("renderer.water.reflect_lite=false"); }
  } restore_lite;
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=2"));
  ResolvedSettings traced;
  traced.shadows = true;
  ResolvedSettings maps;  // the cascaded maps: no traced shadows
  ResolvedSettings direct;
  direct.shadows = true;
  direct.direct = true;
  const u32 stop_off = resolve_stop_word(32);
  const u32 traced_off = resolve_diagnose_of(traced);
  CHECK((traced_off & gfx::k_resolve_diagnose_water_reflect_lite) == 0u);
  REQUIRE(tunables::apply_overrides("renderer.water.reflect_lite=true"));
  CHECK(resolve_stop_word(32) == stop_off);
  CHECK(stop_off == (gfx::k_resolve_diagnose_water_reflect << gfx::k_resolve_sweep_shift));
  CHECK(resolve_diagnose_of(traced) == (traced_off | gfx::k_resolve_diagnose_water_reflect_lite));
  CHECK((resolve_diagnose_of(maps) & gfx::k_resolve_diagnose_water_reflect_lite) == 0u);
  CHECK(resolve_diagnose_of(direct) == 0u);
  // R329: a half each, bits 22 and 26 of the pipeline's word, and `true` both. With the switch
  // off and no measurement asked, neither half's bit nor either measurement word is in the word a
  // renderer is made with: the pipeline the tree compiled before R329.
  REQUIRE(tunables::apply_overrides("renderer.water.reflect_lite=ambient"));
  CHECK(resolve_diagnose_of(traced) ==
        (traced_off | gfx::k_resolve_diagnose_water_reflect_lite_ambient));
  REQUIRE(tunables::apply_overrides("renderer.water.reflect_lite=root"));
  CHECK(resolve_diagnose_of(traced) ==
        (traced_off | gfx::k_resolve_diagnose_water_reflect_lite_root));
  CHECK(resolve_stop_word(32) == stop_off);
  REQUIRE(tunables::apply_overrides("renderer.water.reflect_lite=false"));
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=0"));
  constexpr u32 k_r329 = gfx::k_resolve_diagnose_water_reflect_lite |
                         gfx::k_resolve_diagnose_water_reflect_ambient |
                         gfx::k_resolve_diagnose_water_reflect_root;
  CHECK((resolve_diagnose_of(traced) & k_r329) == 0u);
  CHECK(resolve_stop_word(38) == resolve_stop_tunable(38));
  // R330's count is a bit of the pipeline's word on both tiers, the one measurement the untraced
  // tier keeps, and never a sweep's term. Fails if `resolve_diagnose_word` drops it untraced.
  struct RestoreDiagnose {
    ~RestoreDiagnose() { (void)tunables::apply_overrides("renderer.resolve.diagnose=0"); }
  } restore_diagnose;
  CHECK((resolve_diagnose_of(maps) & gfx::k_resolve_diagnose_wet_count) == 0u);
  REQUIRE(tunables::apply_overrides("renderer.resolve.diagnose=536870912"));
  CHECK(resolve_diagnose_of(maps) == gfx::k_resolve_diagnose_wet_count);
  CHECK((resolve_diagnose_of(traced) & gfx::k_resolve_diagnose_wet_count) != 0u);
  CHECK(resolve_diagnose_of(direct) == 0u);
  for (const u32 term : gfx::k_resolve_sweep_terms)
    CHECK((term & gfx::k_resolve_diagnose_wet_count) == 0u);
}

// **The measurement form draws the frame as set at its word 0** (R316): a resolve pipeline made
// with `gfx::k_resolve_diagnose_sweep` holding the word 0 draws the bytes the resolve draws without
// it, on both tiers (the rays and the vertex path with the maps); a held term reaches the pixels at
// run time — the water tier out turns the water ground's pixels, and on the ray tier the sun's ray
// out takes the cube's shadow away — with the same ids. Fails if the frame's word does not reach
// the resolve (`resolve_stop`'s bits above `gfx::k_resolve_sweep_shift`).
TEST_CASE("renderer: the resolve's sweep at its word 0 draws the frame as set") {
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.resolve.sweep=0"); }
  } restore;
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const bool rays = gpu.device.features().ray_query;
  ShotOptions options;
  options.raster = gpu.device.features().mesh_shader ? RasterMode::Hardware : RasterMode::Vertex;
  options.shadows = rays ? ShadowMode::RayTraced : ShadowMode::Cascaded;
  options.view_mode = static_cast<u32>(gfx::ResolveMode::Shaded);
  options.water_ground = true;
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=0"));
  const Shot plain = render(gpu.device, Caster::cube, options);
  if (!plain.available) {
    MESSAGE("this tier's shadows are unavailable here: " << plain.why);
    return;
  }
  CHECK(plain.water);
  CHECK((plain.resolve_diagnose & gfx::k_resolve_diagnose_sweep) == 0u);
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=1000000"));  // the word 0 throughout
  const Shot form = render(gpu.device, Caster::cube, options);
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=-9"));  // the water tier, held
  const Shot dry = render(gpu.device, Caster::cube, options);
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=0"));
  CHECK((form.resolve_diagnose & gfx::k_resolve_diagnose_sweep) != 0u);
  const u32 pixels = plain.frame.width * plain.frame.height;
  u32 differ = 0;
  u32 turned = 0;
  for (u32 p = 0; p < pixels; ++p) {
    if (std::memcmp(&plain.frame.color[u64{p} * 4], &form.frame.color[u64{p} * 4], 4) != 0)
      ++differ;
    if (is_ground(plain, p) &&
        std::memcmp(&plain.frame.color[u64{p} * 4], &dry.frame.color[u64{p} * 4], 4) != 0)
      ++turned;
  }
  MESSAGE(std::string(raster_name(options.raster))
          << (rays ? " rays" : " maps") << ": the form at word 0 differs in " << differ
          << " px; the water tier out turns " << turned << " water px");
  CHECK(differ == 0);
  CHECK(id_differences(plain, form) == 0);
  CHECK(turned > 1000);
  CHECK(id_differences(plain, dry) == 0);
  if (!rays) return;
  // The sun's ray, held: the shadow view's cube casts nothing, where the word 0's casts.
  options.view_mode = static_cast<u32>(gfx::ResolveMode::Shadow);
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=1000000"));
  const Shot shade = render(gpu.device, Caster::cube, options);
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=-2"));
  const Shot lit = render(gpu.device, Caster::cube, options);
  REQUIRE(tunables::apply_overrides("renderer.resolve.sweep=0"));
  u32 shadow = 0;
  u32 shadow_lit = 0;
  for (u32 p = 0; p < pixels; ++p) {
    if (is_ground(shade, p) && shadowed(shade, p)) ++shadow;
    if (is_ground(lit, p) && shadowed(lit, p)) ++shadow_lit;
  }
  MESSAGE("the sun's ray: " << shadow << " shadowed ground px at word 0, " << shadow_lit
                            << " with the term held");
  CHECK(shadow > 200);
  CHECK(shadow_lit == 0);
}
