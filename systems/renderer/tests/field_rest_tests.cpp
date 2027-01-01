// The far field at rest (docs/subsystems/renderer.md, "The far field at rest"; roadmap R152). Past
// `renderer.flora.field_rest_m` a field's blades take no wind, an instance wholly past it takes no
// pool block, and in the ray tracing chain it references its mesh's resident structures instead of
// having the frame build its own. These cases hold the rule's arithmetic on the CPU (the mirror
// the shaders follow operation for operation) and, where the flora capability is built, the rule
// on a row of sward patches from short of the fade band to well past the distance (6.4 to 20.6 m
// from the eye, the rule at 15 m over a band of 3 m): a patch short
// of the band is drawn exactly as with the rule off, one past the distance exactly as in a calm,
// fewer entries take a block, and on the ray path the frame builds fewer structures, references
// the rest, and draws the bytes the per-frame build of the same poses draws.

#include "shadow_fixture.h"

#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/flora_motion.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/motion_census.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;
using namespace engine::renderer::shadow_fixture;

namespace {

// A frame's block with the rule at 10 m over a 2.5 m band, two field records from entry 4, roots
// within 0.7 m of an instance's origin.
gfx::FloraFieldFrame rule() {
  gfx::FloraFieldFrame f;
  f.rest = Vec4{10.0f, 1.0f / 2.5f, 0.7f, 0.0f};
  f.field_first = 4;
  f.field_count = 2;
  return f;
}

gfx::InstanceDesc field_instance() {
  gfx::InstanceDesc i{};
  i.scale_max = 1.0f;
  i.deform = 5;
  return i;
}

}  // namespace

TEST_CASE("renderer: the far field's fade is whole short of its band and nothing from its margin") {
  const gfx::FloraFieldFrame f = rule();
  // The band ends the margin short of the distance and is 2.5 m wide: [7.25, 9.75).
  CHECK(gfx::field_fade(f, 0.0f) == 1.0f);
  CHECK(gfx::field_fade(f, 7.25f) == 1.0f);
  CHECK(gfx::field_fade(f, 8.5f) == doctest::Approx(0.5f));
  CHECK(gfx::field_fade(f, 10.0f - gfx::k_field_rest_margin_m) == 0.0f);
  CHECK(gfx::field_fade(f, 10.0f) == 0.0f);
  CHECK(gfx::field_fade(f, 1000.0f) == 0.0f);
  // It never rises with distance and never steps: a centimetre moves it a centimetre of the band.
  f32 last = 1.0f;
  for (f32 d = 0.0f; d < 12.0f; d += 0.01f) {
    const f32 share = gfx::field_fade(f, d);
    CHECK(share <= last);
    CHECK(last - share <= 0.01f / 2.5f + 1.0e-5f);
    last = share;
  }
  // No rule: every blade sways whole.
  gfx::FloraFieldFrame off = f;
  off.rest = Vec4{};
  CHECK(gfx::field_fade(off, 5000.0f) == 1.0f);
}

TEST_CASE("renderer: a field instance rests when its every root is past the distance") {
  const gfx::FloraFieldFrame f = rule();
  const gfx::InstanceDesc patch = field_instance();
  // Its roots lie within 0.7 m of its origin, so it rests from 10.7 m.
  CHECK(gfx::field_rests(patch, Vec3{0.0f, 0.0f, -10.71f}, f));
  CHECK_FALSE(gfx::field_rests(patch, Vec3{0.0f, 0.0f, -10.69f}, f));
  CHECK(gfx::field_rests(patch, Vec3{6.2f, -6.2f, 6.2f}, f));  // 10.74 m, off every axis
  // A larger instance's roots reach farther.
  gfx::InstanceDesc scaled = patch;
  scaled.scale_max = 2.0f;
  CHECK_FALSE(gfx::field_rests(scaled, Vec3{0.0f, 0.0f, -11.0f}, f));
  CHECK(gfx::field_rests(scaled, Vec3{0.0f, 0.0f, -11.41f}, f));
  // Only a field's record: a tree's, a rigid instance, and the entries either side of the run.
  gfx::InstanceDesc other = patch;
  for (const u32 deform : {gfx::k_invalid_deform, 0u, 3u, 6u, 7u}) {
    other.deform = deform;
    CHECK_FALSE(gfx::field_rests(other, Vec3{0.0f, 0.0f, -50.0f}, f));
  }
  other.deform = 4;
  CHECK(gfx::field_rests(other, Vec3{0.0f, 0.0f, -50.0f}, f));
  // A hand-off's near form never (past its band it draws nothing, not its rest pose); its far form
  // only past its band's end, where it keeps every part.
  gfx::InstanceDesc near_form = patch;
  gfx::set_instance_handoff(near_form, gfx::k_instance_handoff_near,
                            gfx::pack_handoff_band(21.0f, 29.0f), 0);
  CHECK_FALSE(gfx::field_rests(near_form, Vec3{0.0f, 0.0f, -50.0f}, f));
  gfx::InstanceDesc far_form = patch;
  gfx::set_instance_handoff(far_form, gfx::k_instance_handoff_far,
                            gfx::pack_handoff_band(11.0f, 14.0f), 0);
  CHECK_FALSE(gfx::field_rests(far_form, Vec3{0.0f, 0.0f, -12.0f}, f));
  CHECK_FALSE(gfx::field_rests(far_form, Vec3{0.0f, 0.0f, -14.6f}, f));
  CHECK(gfx::field_rests(far_form, Vec3{0.0f, 0.0f, -14.8f}, f));
  // Never where the walker can reach a blade of it: its feet from the eye, and its reach.
  gfx::FloraFieldFrame walked = f;
  walked.walker = Vec4{0.0f, 0.0f, -20.0f, 0.3f};
  walked.rest.w = 0.3f + 0.05f + 0.4f;
  CHECK_FALSE(gfx::field_rests(patch, Vec3{0.0f, 0.0f, -20.0f}, walked));
  CHECK_FALSE(gfx::field_rests(patch, Vec3{1.4f, 0.0f, -20.0f}, walked));
  CHECK(gfx::field_rests(patch, Vec3{1.5f, 0.0f, -20.0f}, walked));
  // No rule, no rest.
  gfx::FloraFieldFrame off = f;
  off.rest = Vec4{};
  CHECK_FALSE(gfx::field_rests(patch, Vec3{0.0f, 0.0f, -5000.0f}, off));
}

// G366 (renderer.md, "The flutter eased with a blade's size"): the arithmetic the pool pass follows
// operation for operation (domain/gfx/tests/deform_tests.cpp holds the two together on a device).
TEST_CASE("renderer: a blade's flutter is eased by its width on the screen and by nothing else") {
  constexpr f32 k_ease = 0.3f;
  constexpr f32 k_blade = 0.008f;
  gfx::FloraFieldFrame f;
  CHECK(f.pixel_scale == 0.0f);  // a block nobody wrote the scale into eases nothing
  // Exactly 1 where any of the three words is 0: the setting, the picture's scale, the width.
  f.pixel_scale = 2000.0f;
  CHECK(gfx::field_flutter_share(f, k_blade, 500.0f, 0.0f) == 1.0f);
  CHECK(gfx::field_flutter_share(f, 0.0f, 500.0f, k_ease) == 1.0f);
  gfx::FloraFieldFrame unsaid = f;
  unsaid.pixel_scale = 0.0f;
  CHECK(gfx::field_flutter_share(unsaid, k_blade, 500.0f, k_ease) == 1.0f);
  // 16 pixels of width at a metre: whole to 9.6 m (1.66 pixels), and the whole of the setting off
  // from 12.3 m (1.3 pixels) on.
  CHECK(gfx::field_flutter_share(f, k_blade, 0.0f, k_ease) == 1.0f);
  CHECK(gfx::field_flutter_share(f, k_blade, 9.6f, k_ease) == 1.0f);
  CHECK(gfx::field_flutter_share(f, k_blade, 10.7f, k_ease) ==
        doctest::Approx(1.0f - (1.66f - 16.0f / 10.7f) / 1.2f).epsilon(1e-5));
  CHECK(gfx::field_flutter_share(f, k_blade, 12.4f, k_ease) == 1.0f - k_ease);
  CHECK(gfx::field_flutter_share(f, k_blade, 5000.0f, k_ease) == 1.0f - k_ease);
  // It never rises with distance.
  f32 last = 1.0f;
  for (f32 d = 0.0f; d < 20.0f; d += 0.01f) {
    const f32 share = gfx::field_flutter_share(f, k_blade, d, k_ease);
    CHECK(share <= last);
    last = share;
  }
  // Pixels decide, not metres: half the picture, or half the blade, is twice the distance.
  gfx::FloraFieldFrame half = f;
  half.pixel_scale = 1000.0f;
  for (const f32 d : {4.0f, 5.0f, 5.3f, 5.6f, 9.0f}) {
    CAPTURE(d);
    const f32 whole = gfx::field_flutter_share(f, k_blade, 2.0f * d, k_ease);
    CHECK(gfx::field_flutter_share(half, k_blade, d, k_ease) == whole);
    CHECK(gfx::field_flutter_share(f, 0.5f * k_blade, d, k_ease) == whole);
  }
  // A setting of 1 takes the whole flutter of a blade narrow enough, and never more.
  CHECK(gfx::field_flutter_share(f, k_blade, 5000.0f, 1.0f) == 0.0f);
}

// The two words the pool pass is given: a field record's width, from what its mesh declares, and
// the block's scale, which is written only while the setting is on.
TEST_CASE("renderer: a field record says its blades' width, and the block its scale when asked") {
  Vector<SceneMeshInfo> info;
  info.resize(3);
  info[1].leaf_width_m = 0.005f;
  info[2].leaf_width_m = -1.0f;
  CHECK(flora_blade_width_word(info, 0) == 0u);
  CHECK(flora_blade_width_word(info, 1) == std::bit_cast<u32>(0.005f));
  CHECK(flora_blade_width_word(info, 2) == 0u);
  CHECK(flora_blade_width_word(info, 3) == 0u);  // a mesh past the table
  CHECK(flora_flutter_ease_tunable() == 0.0f);   // the default
  CHECK(flora_flutter_pixel_scale(1870.0f) == 0.0f);
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.flora.flutter_ease=0"); }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.flora.flutter_ease=0.3"));
  CHECK(flora_flutter_pixel_scale(1870.0f) == 1870.0f);
  CHECK(flora_flutter_pixel_scale(0.0f) == 0.0f);
}

#if ENGINE_RENDERER_TESTS_FLORA

namespace {

// The sward patch the hand-off's cases cook (handoff_tests.cpp), its leaf floor named: the 2.5 mm
// these counts were taken at, before the default became 8 mm (G302). At 8 mm one pixel of a resting
// patch keeps its triangle and parts from the calm's in the last bits of its depth. The likely
// cause is the grid's decode, compiled once in the pool's pass and once in the rasterizer's with
// nothing holding the two to one rounding (R409; the floor can go from here with its mend).
constexpr const char* k_sward =
    R"({"species":"sward","sward":{"species":"perennial_ryegrass","blades_m2":192,"density":0.5,)"
    R"("tillers_per_clump":4,"leaves_per_tiller":3,"leaf_floor_mm":2.5,"clumpiness":0.6,)"
    R"("seed":8801,)"
    R"("triangle_budget":2400,"card_px":32}})";

// The flora tests' young palm (flora_motion_tests.cpp), for the census's case.
constexpr const char* k_census_palm =
    R"({"species":"date_palm","palm":{"seed":4,"height_m":3.5,"frond_count":10,)"
    R"("leaflet_count":12,"dead_skirt_fronds":3,"triangle_budget":9000}})";

constexpr u32 k_w = 1280;
constexpr u32 k_h = 960;
constexpr u32 k_patches = 9;
constexpr f32 k_step = 2.0f;  // metres between patches, away from the eye
// The eye stands 5 m up and 4 m back from the first patch and looks down the row at 32 degrees,
// so every patch is in view, none hides another's blades, and the row runs from 6.4 m to 20.6 m
// from it.
const Vec3 k_eye{0.0f, 5.0f, 4.0f};
const Vec3 k_target{0.0f, 0.0f, -4.0f};
constexpr f32 k_rest = 15.0f;
constexpr f32 k_fade = 3.0f;
constexpr const char* k_rest_m = "15";
constexpr const char* k_fade_m = "3";

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

struct RowShot {
  CapturedFrame frame;
  Stats stats;
  f32 root_reach = 0.0f;
  bool available = true;
  std::string why;
};

// The row drawn by `raster` in a wind of `strength`, two seconds into the sway; `lit` with the
// scene's lights and traced shadows.
bool draw_row(const gfx::Device& device, const test::TempDir& tmp, RasterMode raster, f32 strength,
              RowShot& out, std::string& error, bool lit = false) {
  SceneDesc desc;
  desc.meshes.push_back(tmp.file("sward.flora.json"));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  for (u32 i = 0; i < k_patches; ++i) {
    SceneInstance p;
    p.mesh = 0;
    p.transform.position = Vec3{0.0f, 0.0f, -k_step * static_cast<f32>(i)};
    desc.instances.push_back(p);
  }
  SceneData data;
  if (!load_scene(desc, data, error)) return false;
  RenderSettings settings;
  settings.raster = raster;
  settings.shadows = lit ? ShadowMode::RayTraced : ShadowMode::Off;
  settings.lights = lit;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok) {
    out.available = false;
    out.why = unavailable_reason(availability, device);
    return true;
  }
  if (!resolved.flora_motion) {
    out.available = false;
    out.why = "the field is not posed here";
    return true;
  }
  GpuScene scene;
  if (!scene.create(device, data, resolved, &error)) return false;
  out.root_reach = scene.field_rest_scene().root_reach;
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_w;
  rd.height = k_h;
  if (!renderer.create(device, scene, resolved, rd, &error)) return false;
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), k_eye);
  frame.camera.target = absolute(WorldPos::origin(), k_target);
  frame.world_time_s = 2.0;
  frame.flora.wind_set = true;
  frame.flora.wind_to = Vec2{1.0f, 0.0f};
  frame.flora.wind_strength = strength;
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  // Three frames: the statistics are a frame behind, and the cache's first frame builds.
  bool ok = renderer.capture(frame, channels, out.frame, &error) &&
            renderer.capture(frame, channels, out.frame, &error) &&
            renderer.capture(frame, channels, out.frame, &error);
  out.stats = renderer.stats();
  renderer.destroy();
  scene.destroy();
  return ok;
}

f32 patch_distance(u32 i) {
  const Vec3 at{0.0f, 0.0f, -k_step * static_cast<f32>(i)};
  return length(at - k_eye);
}

// How instance `i` compares in two captures: the pixels either shows it at, and those of them
// where the two differ in id or depth.
struct PatchDiff {
  u32 pixels = 0;
  u32 differ = 0;     // in id or in the depth's bits
  u32 ids = 0;        // in id alone (or covered by it in one capture only)
  f32 depth_rel = 0;  // the largest relative depth difference where the ids agree
};
PatchDiff compare(const CapturedFrame& a, const CapturedFrame& b, u32 instance) {
  PatchDiff c;
  for (u32 px = 0; px < k_w * k_h; ++px) {
    const u32 ia = a.ids[u64{px} * k_id_words];
    const u32 ib = b.ids[u64{px} * k_id_words];
    const bool covered_a = a.depth[px] != 0.0f && ia == instance;
    const bool covered_b = b.depth[px] != 0.0f && ib == instance;
    if (!covered_a && !covered_b) continue;
    ++c.pixels;
    const bool same_id = covered_a && covered_b &&
                         std::memcmp(&a.ids[u64{px} * k_id_words], &b.ids[u64{px} * k_id_words],
                                     k_id_words * sizeof(u32)) == 0;
    const bool same = same_id && std::memcmp(&a.depth[px], &b.depth[px], sizeof(f32)) == 0;
    c.differ += same ? 0u : 1u;
    c.ids += same_id ? 0u : 1u;
    if (same_id && a.depth[px] > 0.0f) {
      c.depth_rel = std::fmax(c.depth_rel, std::fabs(a.depth[px] - b.depth[px]) / a.depth[px]);
    }
  }
  return c;
}

u32 differing(const CapturedFrame& a, const CapturedFrame& b) {
  u32 n = 0;
  for (u32 px = 0; px < k_w * k_h; ++px) {
    const bool same = std::memcmp(&a.ids[u64{px} * k_id_words], &b.ids[u64{px} * k_id_words],
                                  k_id_words * sizeof(u32)) == 0 &&
                      std::memcmp(&a.depth[px], &b.depth[px], sizeof(f32)) == 0 &&
                      std::memcmp(&a.color[u64{px} * 4], &b.color[u64{px} * 4], 4) == 0;
    n += same ? 0u : 1u;
  }
  return n;
}

}  // namespace

TEST_CASE(
    "renderer: past its rest distance a field stands as in a calm, short of the band it "
    "sways as before") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_field_rest");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  const f32 rest_m = k_rest;
  const f32 band_from = rest_m - gfx::k_field_rest_margin_m - k_fade;
  for (const RasterMode raster : {RasterMode::Hardware, RasterMode::RayTrace}) {
    CAPTURE(static_cast<u32>(raster));
    std::string error;
    RowShot off;   // the wind, no rule
    RowShot calm;  // no wind
    RowShot on;    // the wind, the rule
    {
      const ScopedTunable none("renderer.flora.field_rest_m", "0");
      REQUIRE_MESSAGE(draw_row(gpu.device, tmp, raster, 1.0f, off, error), error);
      if (!off.available) {
        MESSAGE("path " << static_cast<u32>(raster) << " unavailable here: " << off.why);
        continue;
      }
      REQUIRE_MESSAGE(draw_row(gpu.device, tmp, raster, 0.0f, calm, error), error);
    }
    {
      const ScopedTunable rest("renderer.flora.field_rest_m", k_rest_m);
      const ScopedTunable fade("renderer.flora.field_rest_fade_m", k_fade_m);
      REQUIRE_MESSAGE(draw_row(gpu.device, tmp, raster, 1.0f, on, error), error);
    }
    REQUIRE(on.root_reach > 0.0f);
    u32 near_patches = 0;
    u32 rest_patches = 0;
    u32 moved_off = 0;
    for (u32 i = 0; i < k_patches; ++i) {
      const f32 d = patch_distance(i);
      const PatchDiff swayed = compare(off.frame, calm.frame, i);
      const PatchDiff to_off = compare(on.frame, off.frame, i);
      const PatchDiff to_calm = compare(on.frame, calm.frame, i);
      MESSAGE("patch " << i << " at " << d << " m: " << swayed.pixels << " px, the wind moves "
                       << swayed.differ << "; with the rule " << to_off.differ
                       << " differ from the wind's, " << to_calm.differ << " from the calm's");
      REQUIRE(swayed.pixels > 50);
      if (d + on.root_reach < band_from - 0.05f) {
        // Wholly short of the band: the rule has not touched it.
        ++near_patches;
        CHECK(to_off.differ == 0);
        CHECK(swayed.differ > 0);  // and the wind does move it, so the case can tell
      } else if (d - on.root_reach >= rest_m + 0.05f) {
        // Wholly past the distance: its rest pose. A rasterizer reads the grid for an entry with
        // no block and the pool wrote the grid's positions in the calm, so there it is the calm
        // picture to the id and the depth's bits. The ray path's structures of a resting instance
        // are built from the mesh's float positions, as a rigid instance's are, where a calm
        // frame's are built from the pool's grid positions, tens of micrometres away: the same
        // triangles, so the same ids but for a pixel on an edge, and the depth to parts in ten
        // thousand (measured on the RTX 5090: no id of the three patches' 51, 36 and 36 pixels
        // differs, and the depth by 3.6e-6 at the most, which is 29 to 41 depths a patch in their
        // last bits).
        ++rest_patches;
        if (raster == RasterMode::RayTrace) {
          MESSAGE("patch " << i << " at rest on the ray path: " << to_calm.ids << " of "
                           << to_calm.pixels << " pixels differ from the calm's in id, depth by "
                           << to_calm.depth_rel << " at the most");
          CHECK(to_calm.ids * 50 <= to_calm.pixels);
          CHECK(to_calm.depth_rel <= 1.0e-4f);
        } else {
          CHECK(to_calm.differ == 0);
        }
        moved_off += swayed.differ;
      }
    }
    CHECK(near_patches >= 2);
    CHECK(rest_patches >= 2);
    CHECK(moved_off > 0);  // the wind moved what the rule put at rest
    // Fewer entries take a block, and the pool pass writes fewer vertices.
    MESSAGE("path " << static_cast<u32>(raster) << ": pool entries " << off.stats.deform_entries
                    << " -> " << on.stats.deform_entries << ", vertices "
                    << off.stats.deform_vertices << " -> " << on.stats.deform_vertices
                    << "; structures built " << off.stats.rt.built << " -> " << on.stats.rt.built
                    << ", references " << off.stats.rt.references << " -> "
                    << on.stats.rt.references);
    CHECK(on.stats.deform_entries < off.stats.deform_entries);
    CHECK(on.stats.deform_vertices < off.stats.deform_vertices);
    CHECK(on.stats.deform_overflow_entries == 0);
    if (raster != RasterMode::RayTrace) continue;
    // The chain: what rests is referenced, not built, and nothing is lost between the two.
    CHECK(off.stats.rt.references == 0);
    CHECK(on.stats.rt.references > 0);
    CHECK(on.stats.rt.built < off.stats.rt.built);
    CHECK(on.stats.rt.built + on.stats.rt.references == off.stats.rt.built);
    CHECK(on.stats.rt.built == on.stats.rt.wanted);
    // And the picture is the per-frame build's of the same poses, byte for byte.
    RowShot built;
    {
      const ScopedTunable rest("renderer.flora.field_rest_m", k_rest_m);
      const ScopedTunable fade("renderer.flora.field_rest_fade_m", k_fade_m);
      const ScopedTunable no_cache("renderer.rt.cache", "false");
      REQUIRE_MESSAGE(draw_row(gpu.device, tmp, raster, 1.0f, built, error), error);
    }
    CHECK(built.stats.rt.references == 0);
    CHECK(built.stats.rt.built == off.stats.rt.built);
    CHECK(differing(on.frame, built.frame) == 0);
  }
}

// R583: a ray that shades what it meets, landing on a blade at rest, names the blade's cached
// structure and no visible entry. The blade's pool block was looked up by the marked index all the
// same, far outside the table, and the device was lost. No case above could tell: a field is
// untraced by default, so only the picture's own rays met it, and those shade nothing. **Three
// routes led there**: grass casters that reach past the rest distance and the field's own reach
// (`renderer.sward.caster_m`, this case's), whose blades the bounce, a reflection or a refraction
// shades; a scene whose `caster_policy.untraced` is false for a field's mesh, at any distance past
// the rest one; and, with every setting at its default, the reference render, whose camera ray
// meets the untraced field in the frame built for it whole (`FrameDesc::rt_complete`) and shades
// it.
//
// Every patch is at rest here, no entry takes a block and the frame builds nothing of its own, so
// whatever a bounce ray meets is a blade under a marked index; the last draw, whose second pass
// counts the hits it lights (`renderer.gi.split`), says they are met. What is held between the
// cache on and off is what the ids and the depth say: the same blades at the same rest pose. The
// colours are printed and not held, because the bounce's light is known to part a little between
// the two for a reason of its own (R584). That a marked index reads the rest pose is held to the
// position by gfx's cached_hit_tests.cpp, which stays in bounds without the rule.
TEST_CASE("renderer: a bounce off a field at rest reads its rest pose, cached or built") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_field_rest_bounce");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  // The nearest patch is 6.4 m from the eye; that its every root is past this is checked below.
  constexpr f32 k_all_rest = 4.0f;
  const ScopedTunable rest("renderer.flora.field_rest_m", "4");
  const ScopedTunable fade("renderer.flora.field_rest_fade_m", "1");
  const ScopedTunable casts("renderer.sward.caster_m", "200");
  const ScopedTunable bounce("renderer.gi.mode", "bounce");
  std::string error;
  RowShot cached;
  RowShot built;
  RowShot counted;
  REQUIRE_MESSAGE(draw_row(gpu.device, tmp, RasterMode::RayTrace, 1.0f, cached, error, true),
                  error);
  if (!cached.available) {
    MESSAGE("the ray path is unavailable here: " << cached.why);
    return;
  }
  REQUIRE(patch_distance(0) - cached.root_reach > k_all_rest + 0.05f);
  {
    const ScopedTunable no_cache("renderer.rt.cache", "false");
    REQUIRE_MESSAGE(draw_row(gpu.device, tmp, RasterMode::RayTrace, 1.0f, built, error, true),
                    error);
  }
  {
    const ScopedTunable split("renderer.gi.split", "true");
    REQUIRE_MESSAGE(draw_row(gpu.device, tmp, RasterMode::RayTrace, 1.0f, counted, error, true),
                    error);
  }
  u32 posed = 0;  // pixels whose id or depth parts
  for (u32 i = 0; i < k_patches; ++i)
    posed += compare(cached.frame, built.frame, i).differ;
  MESSAGE("references " << cached.stats.rt.references << ", the bounce's rays "
                        << cached.stats.gi.rays << ", hits lit " << counted.stats.gi.hits
                        << "; pixels that part in id or depth " << posed << ", in colour as well "
                        << differing(cached.frame, built.frame) << "; instances dropped "
                        << cached.stats.rt.dropped_instances << " and "
                        << built.stats.rt.dropped_instances);
  for (const RowShot* shot : {&cached, &counted}) {
    CHECK(shot->stats.deform_entries == 0);
    CHECK(shot->stats.rt.references > 0);
    CHECK(shot->stats.rt.built == 0);
    CHECK(shot->stats.gi.rays > 0);
  }
  CHECK(counted.stats.gi.hits > 0);
  CHECK(built.stats.rt.references == 0);
  CHECK(posed == 0);
}

// R413 (renderer.md, "What a ring's sway costs"): the census says which mover's entries a frame
// built its structures for, and the device's own counts agree. One of each kind that matters to a
// walk: a palm that sways, a sward patch inside the rest distance and one past it, and a rigid
// mesh. Under a traced picture the patch past the distance and the rigid mesh build nothing once
// the cache holds them, the near patch's structures are the drawn-only ones (no light's ray meets
// an untraced instance), and the palm's are not; under a rasterized picture with traced shadows the
// sward is in none of the frame's structures at all.
TEST_CASE("renderer: the census of what a frame builds, by mover, is the device's own count") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  if (!gpu.device.features().ray_query || !gpu.device.features().acceleration_structure) {
    MESSAGE("skipped: the device has no ray queries");
    return;
  }
  const test::TempDir tmp("renderer_built_census");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  REQUIRE(write_text(tmp.file("palm.flora.json"), k_census_palm));
  REQUIRE(write_ground_glb(tmp.file("slab.glb")));
  SceneDesc desc;
  desc.meshes.push_back(tmp.file("sward.flora.json"));
  desc.meshes.push_back(tmp.file("palm.flora.json"));
  desc.meshes.push_back(tmp.file("slab.glb"));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  // The near patch (6.4 m from the eye), the far one (20.6 m, past the rule's 15), and beside the
  // row, in view and hiding neither, the palm and the slab.
  const struct {
    u32 mesh;
    Vec3 at;
  } placed[] = {{0, Vec3{0.0f, 0.0f, 0.0f}},
                {0, Vec3{0.0f, 0.0f, -16.0f}},
                {1, Vec3{4.0f, 0.0f, -5.0f}},
                {2, Vec3{-3.0f, 0.0f, -4.0f}}};
  for (const auto& p : placed) {
    SceneInstance instance;
    instance.mesh = p.mesh;
    instance.transform.position = p.at;
    desc.instances.push_back(instance);
  }
  std::string error;
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  const ScopedTunable rest("renderer.flora.field_rest_m", k_rest_m);
  const ScopedTunable fade("renderer.flora.field_rest_fade_m", k_fade_m);
  for (const RasterMode raster : {RasterMode::Hardware, RasterMode::RayTrace}) {
    CAPTURE(static_cast<u32>(raster));
    RenderSettings settings;
    settings.raster = raster;
    settings.shadows = ShadowMode::RayTraced;
    settings.lights = false;
    ResolvedSettings resolved;
    resolve_settings(settings, gpu.device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, gpu.device.features());
    if (availability != RenderAvailability::Ok || !resolved.flora_motion || !resolved.rt_chain) {
      MESSAGE("path " << static_cast<u32>(raster) << " unavailable here");
      continue;
    }
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = k_w;
    rd.height = k_h;
    REQUIRE_MESSAGE(renderer.create(gpu.device, scene, resolved, rd, &error), error);
    VisibleCensus census;
    REQUIRE_MESSAGE(census.create(gpu.device, scene, &error), error);
    FrameDesc frame;
    frame.camera.position = absolute(WorldPos::origin(), k_eye);
    frame.camera.target = absolute(WorldPos::origin(), k_target);
    frame.world_time_s = 2.0;
    frame.flora.wind_set = true;
    frame.flora.wind_to = Vec2{1.0f, 0.0f};
    frame.flora.wind_strength = 1.0f;
    Vector<u32> levels;
    Vector<u32> meshes;
    // Three frames settle the occlusion history and fill the cache; the third is read with the
    // switch off, which counts nothing and leaves the summary's block as it was handed over.
    for (u32 f = 0; f < 3; ++f)
      REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
    REQUIRE_MESSAGE(census.count(data, scene, renderer.stats(), levels, meshes, &error), error);
    CHECK(census.built().frames() == 0);
    CHECK(census.with_built(JsonValue{}).is_null());
    const ScopedTunable counting("renderer.flora.ring_census", "true");
    constexpr u32 k_counted = 2;
    u64 blocks = 0;
    u64 vertices = 0;
    for (u32 f = 0; f < k_counted; ++f) {
      REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
      REQUIRE_MESSAGE(census.count(data, scene, renderer.stats(), levels, meshes, &error), error);
      CHECK(renderer.stats().rt.built == renderer.stats().rt.wanted);  // nothing dropped
      blocks += renderer.stats().deform_entries;
      vertices += renderer.stats().deform_vertices;
    }
    const BuiltCensus& built = census.built();
    CHECK(built.frames() == k_counted);
    CHECK(built.frames_agreeing() == k_counted);
    const auto sum = [&built](Mover mover, BuiltCensus::Column column) {
      return built.sum(mover, 0, column);  // a scene read whole: every instance is the load's
    };
    MESSAGE("path " << static_cast<u32>(raster) << ", two frames: the palm's "
                    << sum(Mover::tree, BuiltCensus::built_drawn) << " drawn and "
                    << sum(Mover::tree, BuiltCensus::built_casters)
                    << " caster structures, the near patch's "
                    << sum(Mover::field, BuiltCensus::built_drawn) << " of "
                    << sum(Mover::field, BuiltCensus::drawn) << " entries, the far patch's "
                    << sum(Mover::field_rest, BuiltCensus::built_drawn) << " of "
                    << sum(Mover::field_rest, BuiltCensus::drawn) << ", the slab's "
                    << sum(Mover::rigid, BuiltCensus::built_drawn) << " of "
                    << sum(Mover::rigid, BuiltCensus::drawn));
    // Every one of the four is drawn, so a zero below is a count and not an absence.
    CHECK(sum(Mover::tree, BuiltCensus::drawn) > 0);
    CHECK(sum(Mover::field, BuiltCensus::drawn) > 0);
    CHECK(sum(Mover::field_rest, BuiltCensus::drawn) > 0);
    CHECK(sum(Mover::rigid, BuiltCensus::drawn) > 0);
    // The palm is posed and built every frame, and lights' rays meet it.
    CHECK(sum(Mover::tree, BuiltCensus::blocks) > 0);
    CHECK(sum(Mover::tree, BuiltCensus::built_drawn) == sum(Mover::tree, BuiltCensus::drawn));
    CHECK(sum(Mover::tree, BuiltCensus::drawn_only) == 0);
    // The near patch is posed on either path, and built only where the structures are the picture.
    const bool traced = raster == RasterMode::RayTrace;
    CHECK(sum(Mover::field, BuiltCensus::blocks) > 0);
    CHECK(sum(Mover::field, BuiltCensus::drawn_only) ==
          (traced ? sum(Mover::field, BuiltCensus::drawn) : u64{0}));
    CHECK(sum(Mover::field, BuiltCensus::built_drawn) ==
          sum(Mover::field, BuiltCensus::drawn_only));
    CHECK(sum(Mover::field, BuiltCensus::built_casters) == 0);
    // The far patch takes no block; it and the slab name the cache's structures.
    CHECK(sum(Mover::field_rest, BuiltCensus::blocks) == 0);
    CHECK(sum(Mover::rigid, BuiltCensus::blocks) == 0);
    if (scene.rt_cache()) {
      CHECK(sum(Mover::field_rest, BuiltCensus::built_drawn) == 0);
      CHECK(sum(Mover::rigid, BuiltCensus::built_drawn) == 0);
      CHECK(sum(Mover::rigid, BuiltCensus::referenced) > 0);
      if (traced) {
        CHECK(sum(Mover::field_rest, BuiltCensus::referenced) ==
              sum(Mover::field_rest, BuiltCensus::drawn));
      }
    }
    // The pool's blocks and vertices, every mover together, are the allocator's.
    u64 census_blocks = 0;
    u64 census_vertices = 0;
    for (u32 m = 0; m < k_movers; ++m) {
      census_blocks += sum(static_cast<Mover>(m), BuiltCensus::blocks);
      census_vertices += sum(static_cast<Mover>(m), BuiltCensus::vertices);
    }
    CHECK(census_blocks == blocks);
    CHECK(census_vertices == vertices);
    const JsonValue flora = census.with_built(JsonValue{});
    REQUIRE(flora.find("built") != nullptr);
    CHECK(flora.find("built")->find("rows") != nullptr);
    census.destroy();
    renderer.destroy();
    scene.destroy();
  }
}

#endif  // ENGINE_RENDERER_TESTS_FLORA
