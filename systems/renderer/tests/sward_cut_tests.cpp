// The pairs the keep drops whole (docs/subsystems/renderer.md, "The hand-off by distance"; roadmap
// G285; docs/experiments/sward-pairs-dropped-whole.md). A sward patch the hand-off's keep thins — a
// painted edge whose line leaves most of the patch on its zero side, and a near form whose band
// lies across it — drawn with the cull pass's cut and without it (`SceneRenderer::field_cut`): the
// cut leaves out a pair only when the pool pass would collapse every part it holds to its root, so
// on every path the ids and the depth are the same bytes either way, and the ray path stands to the
// rasterized cut as it stood without it. A second case counts what the cut left out on the edge, so
// the first cannot pass by the cut doing nothing.

#include "shadow_fixture.h"

#include <domain/gfx/cluster_cull.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#if ENGINE_RENDERER_TESTS_FLORA
#include <domain/scene_gen/scene_gen.h>
#endif

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cstring>
#include <fstream>
#include <string>
#include <utility>

#if ENGINE_RENDERER_TESTS_FLORA

using namespace engine;
using namespace engine::renderer;
using namespace engine::renderer::shadow_fixture;

namespace {

// The sward patch handoff_tests.cpp cooks, as a field mesh.
constexpr const char* k_sward =
    R"({"species":"sward","sward":{"species":"perennial_ryegrass","blades_m2":192,"density":0.5,)"
    R"("tillers_per_clump":4,"leaves_per_tiller":3,"clumpiness":0.6,"seed":8801,)"
    R"("triangle_budget":2400,"card_px":32}})";

constexpr u32 k_cut_width = 256;
constexpr u32 k_cut_height = 192;
// handoff_tests.cpp's stand: a little over knee height, 0.8 m from the patch's root, looking down.
const Vec3 k_cut_eye{0.0f, 0.7f, 0.8f};
const Vec3 k_cut_target{0.0f, 0.05f, 0.0f};
constexpr f32 k_cut_d = 1.063f;  // the patch's distance from the eye, near enough

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

// The two thinned patches. **Edge**: G278's edge, whole amplitude (bit 4), along the patch's +x,
// the line at its last place (bits 0-2 = 7: 0.4375 m), so every root short of 0.1875 m — about 69 %
// of the patch's square — keeps nothing, and the clusters wholly there are the pairs the cut leaves
// out. **Band**: the near form, no thinning, its band 0.4 m wide centred 0.1 m short of the patch,
// so the far side of the patch keeps nothing and the near side some.
enum class Patch : u8 { edge, band };

u8 patch_handoff(Patch which) {
  if (which == Patch::band) return static_cast<u8>(scene_gen::k_handoff_near);
  return static_cast<u8>(((16u | 7u) << scene_gen::k_handoff_thin_shift) |
                         scene_gen::k_handoff_edge);
}

struct CutShot {
  CapturedFrame frame;
  u32 visible_pairs = 0;  // the last folded frame's (`Stats::visible_pairs`)
  u32 patch_pixels = 0;   // the patch's (instance 1's)
};

// The patch at the origin behind an anchor patch of no role well behind the eye (so the patch is
// the second instance, as in handoff_tests.cpp), drawn by `raster` with the cut on or off. False
// with `error` when the path or the field is not drawn here (`unavailable` set) or a step failed.
bool draw_cut(const gfx::Device& device, const test::TempDir& tmp, RasterMode raster, Patch which,
              bool cut, CutShot& out, bool& unavailable, std::string& error) {
  unavailable = false;
  SceneDesc desc;
  desc.meshes.push_back(tmp.file("sward.flora.json"));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  SceneInstance anchor;
  anchor.mesh = 0;
  anchor.transform.position = Vec3{0.0f, 0.0f, 60.0f};
  desc.instances.push_back(anchor);
  SceneInstance patch;
  patch.mesh = 0;
  patch.handoff = patch_handoff(which);
  desc.instances.push_back(patch);
  SceneData data;
  if (!load_scene(desc, data, error)) return false;
  if (which == Patch::band) {
    const u32 band = gfx::pack_handoff_band(k_cut_d - 0.3f, k_cut_d + 0.1f);
    gfx::set_instance_handoff(data.instances[1], gfx::k_instance_handoff_near, band, 0);
  }
  RenderSettings settings;
  settings.raster = raster;
  settings.shadows = ShadowMode::Off;
  settings.lights = false;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok) {
    unavailable = true;
    error = unavailable_reason(availability, device);
    return false;
  }
  if (!resolved.flora_motion) {
    unavailable = true;
    error = "the field is not posed here";
    return false;
  }
  GpuScene scene;
  if (!scene.create(device, data, resolved, &error)) return false;
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_cut_width;
  rd.height = k_cut_height;
  if (!renderer.create(device, scene, resolved, rd, &error)) {
    scene.destroy();
    return false;
  }
  renderer.field_cut(cut);
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), k_cut_eye);
  frame.camera.target = absolute(WorldPos::origin(), k_cut_target);
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  // Three frames: the second is the first that draws the field (handoff_tests.cpp), and the third's
  // capture has folded the second's counts into `stats()`.
  const bool ok = renderer.capture(frame, channels, out.frame, &error) &&
                  renderer.capture(frame, channels, out.frame, &error) &&
                  renderer.capture(frame, channels, out.frame, &error);
  if (ok) {
    out.visible_pairs = renderer.stats().visible_pairs();
    for (u32 px = 0; px < k_cut_width * k_cut_height; ++px)
      out.patch_pixels += out.frame.ids[u64{px} * k_id_words] == 1u ? 1u : 0u;
  }
  renderer.destroy();
  scene.destroy();
  return ok;
}

// Every id word and every depth of two captures the same.
bool same_frame(const CapturedFrame& a, const CapturedFrame& b) {
  if (a.ids.size() != b.ids.size() || a.depth.size() != b.depth.size()) return false;
  for (u32 i = 0; i < a.ids.size(); ++i)
    if (a.ids[i] != b.ids[i]) return false;
  return std::memcmp(a.depth.data(), b.depth.data(), a.depth.size() * sizeof(a.depth[0])) == 0;
}

// The pixels whose first id word (the instance) differs between two captures.
u32 differing_pixels(const CapturedFrame& a, const CapturedFrame& b) {
  u32 n = 0;
  for (u32 px = 0; px < k_cut_width * k_cut_height; ++px)
    n += a.ids[u64{px} * k_id_words] != b.ids[u64{px} * k_id_words] ? 1u : 0u;
  return n;
}

}  // namespace

TEST_CASE("renderer: the pairs the keep drops whole leave the cut and change no picture (G285)") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_sward_cut");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  for (const Patch which : {Patch::edge, Patch::band}) {
    CAPTURE(static_cast<u32>(which));
    CutShot hardware[2];  // without the cut, with it: the ray path is held against these
    bool have_hardware = false;
    for (const RasterMode raster :
         {RasterMode::Hardware, RasterMode::Vertex, RasterMode::Software, RasterMode::RayTrace}) {
      CAPTURE(static_cast<u32>(raster));
      CutShot plain;
      CutShot cut;
      bool unavailable = false;
      std::string error;
      if (!draw_cut(gpu.device, tmp, raster, which, false, plain, unavailable, error)) {
        REQUIRE_MESSAGE(unavailable, error);
        MESSAGE("path " << static_cast<u32>(raster) << " not drawn here: " << error);
        continue;
      }
      REQUIRE_MESSAGE(draw_cut(gpu.device, tmp, raster, which, true, cut, unavailable, error),
                      error);
      MESSAGE("patch " << static_cast<u32>(which) << ", path " << static_cast<u32>(raster)
                       << ": pixels " << plain.patch_pixels << " without the cut, "
                       << cut.patch_pixels << " with it; visible pairs " << plain.visible_pairs
                       << " and " << cut.visible_pairs);
      CHECK(plain.patch_pixels > 0);  // the patch is in the picture, thinned and not gone
      CHECK(same_frame(cut.frame, plain.frame));
      CHECK(cut.visible_pairs <= plain.visible_pairs);  // a cut, never a pair more
      if (raster == RasterMode::Hardware) {
        hardware[0] = std::move(plain);
        hardware[1] = std::move(cut);
        have_hardware = true;
        continue;
      }
      if (raster == RasterMode::RayTrace && have_hardware) {
        // The ray path traces the structures built from the cut, so it stands to the rasterized
        // picture with the cut exactly as it stood without it (handoff_tests.cpp: the two paths
        // differ in a silhouette pixel on some fixtures with no role in play, so the relation is
        // held, not an equality the paths do not keep without the cut either).
        const u32 before = differing_pixels(plain.frame, hardware[0].frame);
        const u32 after = differing_pixels(cut.frame, hardware[1].frame);
        MESSAGE("the ray path against the hardware rasterizer: " << before
                                                                 << " pixels differ without "
                                                                    "the cut, "
                                                                 << after << " with it");
        CHECK(after == before);
      }
    }
  }
}

// The count: on the edge patch the cut leaves pairs out (the clusters wholly on the line's zero
// side), so the case above holds a cut that does something. The band's near form is counted and
// said, not held: whether a cluster there is past the band's end by its roots and not by its padded
// sphere (`handoff_outside`, which drops it already) depends on the cook's clusters.
TEST_CASE("renderer: the cut leaves out the edge's pairs dropped whole (G285)") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_sward_cut_count");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  for (const Patch which : {Patch::edge, Patch::band}) {
    CAPTURE(static_cast<u32>(which));
    CutShot plain;
    CutShot cut;
    bool unavailable = false;
    std::string error;
    if (!draw_cut(gpu.device, tmp, RasterMode::Hardware, which, false, plain, unavailable, error)) {
      REQUIRE_MESSAGE(unavailable, error);
      MESSAGE("field not drawn here: " << error);
      return;
    }
    REQUIRE_MESSAGE(
        draw_cut(gpu.device, tmp, RasterMode::Hardware, which, true, cut, unavailable, error),
        error);
    MESSAGE("patch " << static_cast<u32>(which) << ": visible pairs " << plain.visible_pairs
                     << " without the cut, " << cut.visible_pairs << " with it");
    CHECK(plain.visible_pairs > 0);
    CHECK(cut.visible_pairs <= plain.visible_pairs);
    if (which == Patch::edge) CHECK(cut.visible_pairs < plain.visible_pairs);
  }
}

#endif  // ENGINE_RENDERER_TESTS_FLORA
