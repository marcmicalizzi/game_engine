// A ray that meets a cluster its frame's cull did not list (roadmap R438;
// docs/subsystems/renderer.md, "The cross-fade").
//
// The cull pass writes a pair's cross-fade word (alpha_mask.slang, `fade_keeps`) where it lists the
// pair, and the table is neither cleared nor written anywhere else. A rasterizer draws listed pairs
// only; a ray meets whatever its structure holds, and three structures hold more than the ray's own
// view listed:
//
// - a rigid form's, built once at the load whole and referenced by every live instance;
// - a frame of several views', which is the union of the views' lists;
// - a reflection's far field, one coarse cut of the scene built at the load.
//
// **What is held**: the picture is a function of the scene and the frame, never of what the table
// held before it. Every case fills the whole table with a word of its own choosing before its first
// frame and asks for the same bytes whatever that word was. The word that keeps every pixel is what
// an unlisted cluster must draw as; the word that keeps none is what a buffer of zeros reads as;
// the third is a word an older frame could have left, half of a screen door. Where the setting
// allows it the reference is the same frame with the cluster listed: only the list differs.
//
// Every case turns the micromaps off: a baked mask answers most of an alpha-tested triangle inside
// the traversal, and only a candidate the traversal hands to the loop reads the word.
//
// **The fault was found by reading, so these cases are its proof, and they are run first without
// the mend.** If "a kept form no view lists shades the ground" is green there with its other checks
// passing, there was no fault: the row is void and the mend is not joined.
//
// **The floors on pixel counts are worked by hand and no run has seen them.** They are owed to the
// first run on a device, which prints every count beside them. A count under its floor means the
// subject is not in the picture as this file says it is: find out why. A floor is never lowered to
// make a case pass.
#include "test_device.h"

#include <core/math/math.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <foundation/image/png.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/rt_capacity.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_size = 128;  // one view's side, pixels
constexpr u32 k_texels = 8;

// The scene's meshes and, in the same order, its instances.
constexpr u32 k_ground = 0;
constexpr u32 k_sheet = 1;

// The table filled with one 32-bit pattern, which is both halves of every entry: the splits (own in
// the low 16 bits, parent in the high) and the seed.
constexpr u32 k_word_everything = 0xffff0000u;  // splits 0 and 65535: every pixel kept
constexpr u32 k_word_nothing = 0u;              // splits 0 and 0: none
constexpr u32 k_word_half = 0x80000000u;        // splits 0 and 32768: half, by the pixel's hash

bool write_file(const std::string& path, const void* data, usize size) {
  std::ofstream f(path, std::ios::binary);
  f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
  return f.good();
}

void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((bits >> (8 * i)) & 0xffu));
}

// alpha_mask_tests.cpp's mask: 2x2-texel blocks of an 8x8 image in a checker, half of it cut.
bool write_mask_image(const std::filesystem::path& dir) {
  std::vector<u8> rgba(k_texels * k_texels * 4);
  for (u32 y = 0; y < k_texels; ++y) {
    for (u32 x = 0; x < k_texels; ++x) {
      const u8 v = ((x / 2 + y / 2) & 1u) == 0 ? u8{255} : u8{0};
      for (u32 c = 0; c < 4; ++c)
        rgba[(y * k_texels + x) * 4 + c] = v;
    }
  }
  Vector<u8> png;
  if (!image::encode_png(k_texels, k_texels, 4, std::span<const u8>(rgba.data(), rgba.size()), png))
    return false;
  return write_file((dir / "mask.png").string(), png.data(), png.size());
}

// A flat square of half-width `half` at y = 0 facing up, one cluster, double-sided: `masked` gives
// it the checker as an alpha-tested material, otherwise it is a plain light surface.
bool write_sheet(const std::filesystem::path& dir, const std::string& name, f32 half, bool masked,
                 const std::string& metallic, const std::string& roughness) {
  std::vector<u8> bin;
  const f32 positions[12] = {-half, 0, half, half, 0, half, half, 0, -half, -half, 0, -half};
  const f32 normals[12] = {0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0};
  const f32 uvs[8] = {0, 1, 1, 1, 1, 0, 0, 0};
  for (const f32 v : positions)
    put_f32(bin, v);  // 0
  for (const f32 v : normals)
    put_f32(bin, v);  // 48
  for (const f32 v : uvs)
    put_f32(bin, v);                          // 96
  const u16 indices[6] = {0, 1, 2, 0, 2, 3};  // 128
  for (const u16 i : indices) {
    bin.push_back(static_cast<u8>(i & 0xff));
    bin.push_back(static_cast<u8>(i >> 8));
  }
  if (!write_file((dir / (name + ".bin")).string(), bin.data(), bin.size())) return false;
  const std::string side = std::to_string(half);
  const std::string surface = ",\"metallicFactor\":" + metallic +
                              ",\"roughnessFactor\":" + roughness + "},\"doubleSided\":true";
  const std::string material =
      masked ? "{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0}" + surface +
                   ",\"alphaMode\":\"MASK\",\"alphaCutoff\":0.5}"
             : "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.9,0.9,0.9,1]" + surface + "}";
  const std::string textures =
      masked ? "\"samplers\":[{\"magFilter\":9728,\"minFilter\":9728}],"
               "\"textures\":[{\"source\":0,\"sampler\":0}],"
               "\"images\":[{\"uri\":\"mask.png\"}],"
             : "";
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,"
      "\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
      "\"materials\":[" +
      material + "]," + textures +
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\","
      "\"min\":[-" +
      side + ",0,-" + side + "],\"max\":[" + side + ",0," + side +
      "]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":32},"
      "{\"buffer\":0,\"byteOffset\":128,\"byteLength\":12}],"
      "\"buffers\":[{\"uri\":\"" +
      name + ".bin\",\"byteLength\":140}]}";
  return write_file((dir / (name + ".gltf")).string(), json.data(), json.size());
}

struct Fixture {
  test::TempDir tmp{"fade_word"};
  std::string ground;  // 6 units across, rough
  std::string mirror;  // the same, a smooth metal
  std::string sheet;   // 2 units across, alpha-tested
  Fixture() {
    REQUIRE(tmp.ok());
    const std::filesystem::path dir(tmp.path());
    REQUIRE(write_mask_image(dir));
    REQUIRE(write_sheet(dir, "ground", 3.0f, false, "0", "1"));
    REQUIRE(write_sheet(dir, "mirror", 3.0f, false, "1", "0.05"));
    REQUIRE(write_sheet(dir, "sheet", 1.0f, true, "0", "1"));
    ground = (dir / "ground.gltf").string();
    mirror = (dir / "mirror.gltf").string();
    sheet = (dir / "sheet.gltf").string();
  }
};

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
  ScopedTunable(const ScopedTunable&) = delete;
  ScopedTunable& operator=(const ScopedTunable&) = delete;
};

// The NVIDIA tier: cluster acceleration structures, which a structure built once, a far field and
// the loops' records all need, and ray queries.
struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    std::string error;
    if (!device.create(renderer_test::device_options(), &error)) {
      why = "no Vulkan device: " + error;
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      why = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return;
    }
    if (!device.features().cluster_acceleration_structure || !device.features().ray_query) {
      why = unavailable_reason(RenderAvailability::NoAccelerationStructures, device);
      return;
    }
    ok = true;
  }
};

// The one view: from a corner down at the ground's middle. The stand-in sun is (0.4, 0.8, 0.45)
// before it is normalized, so a sheet 4 units up at (2, 4, 2.25) shades the square round the origin
// while the whole of its sphere stands 38 degrees and more over the view's top plane. The mirror
// direction of the ground's middle points at the same sheet.
constexpr Vec3 k_eye{-1.5f, 3.0f, -1.5f};
constexpr Vec3 k_sheet_at{2.0f, 4.0f, 2.25f};
// R435's: the sheet in the view, a unit over the ground's middle and whole inside the frame, its
// nearest corner 3 px from a side. It is a quadrilateral of about 5,600 px by hand, half of it cut,
// so about 2,800 show it. Its shadow is moved half a unit towards the eye on both axes: over half
// falls on ground the sheet does not hide, about 1,800 px with what the holes show.
constexpr Vec3 k_sheet_in_view{0.0f, 1.0f, 0.0f};
// The surround: the centre view looks along -z and 45 degrees down at the same middle, the side
// views are turned 60 degrees, and the sun stands 30 degrees up along +x. A sheet 2 units up and
// 2 / tan(30) along +x shades the centre view's ground, stands past the centre view's right plane
// by more than its sphere (1.77 units against 1.41), and is inside the right view, seen from a unit
// above it.
constexpr Vec3 k_surround_eye{0.0f, 3.0f, 3.0f};
constexpr Vec3 k_surround_sheet_at{3.4641016f, 2.0f, 0.0f};
constexpr f32 k_surround_yaw_deg = 60.0f;
// The surround's sheet inside a fade band. It is one cluster with no coarser version, so its
// parent's error is terminal and its parent's sphere its own: a coverage error for the parent alone
// decides the split. The sheet stands 4.690 units from the eye and its sphere's radius is 1.414;
// 0.1333 units over the 3.276 between, times the centre view's projection scale of 122.9 px (55
// degrees over 128 px), is 5.00 px: the foliage threshold set below, and so a split of a half. The
// band is the widest there is, 0.5 to 1.5 of the threshold, since these numbers are worked by hand.
constexpr f32 k_band_coverage = 0.1333f;
constexpr f32 k_band_foliage_px = 5.0f;
constexpr f32 k_band_fade = 0.5f;

struct Ask {
  RasterMode raster = RasterMode::Hardware;
  bool sheet = true;      // the alpha-tested sheet is in the scene
  bool kept = false;      // it is a rigid form's instance: its structure is built once, at the load
  bool listed = false;    // the lights' volumes list it, though no view's frustum holds it
  bool surround = false;  // three views
  bool band = false;      // the sheet stands inside a fade band (the surround's distances)
  bool mirror = false;    // the ground reflects
  bool in_view = false;   // the sheet stands in the one view (R435)
  u32 word = k_word_everything;  // what the fade table holds before the first frame
  u32 frames = 2;                // the last is captured; its counts are the frame before's
};

struct Run {
  CapturedFrame frame;
  std::string skip;
  u32 drawn = 0;           // clusters listed for the picture
  u32 casters = 0;         // clusters listed for the rays alone
  u32 kept_instances = 0;  // instances whose structure was built once
  u32 reflect_rays = 0;
  bool far_field = false;
};

Run draw(const gfx::Device& device, const Fixture& fx, const Ask& ask) {
  Run out;
  std::string error;
  SceneDesc desc;
  desc.meshes.push_back(ask.mirror ? fx.mirror : fx.ground);
  desc.meshes.push_back(fx.sheet);
  desc.cache = false;
  desc.instances.push_back(SceneInstance{});  // the ground, at the origin
  SceneInstance sheet;
  sheet.mesh = k_sheet;
  sheet.transform.position = ask.surround  ? k_surround_sheet_at
                             : ask.in_view ? k_sheet_in_view
                                           : k_sheet_at;
  if (ask.sheet && !ask.kept) desc.instances.push_back(sheet);
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), "scene: " << error);
  REQUIRE(data.sources.size() == 2);
  REQUIRE(data.parts.size() == 2);
  // A scene has a fade table where a mesh carries coverage errors. The sheet's say "none" for every
  // cluster, which is outside every band: the only word the cull writes for it keeps every pixel.
  // With `band` its parent has one, and the word keeps about half.
  data.sources[k_sheet].lod_coverage.assign(
      data.parts[k_sheet].cluster_count,
      ask.band ? geometry::pack_lod_coverage(0.0f, k_band_coverage) : geometry::k_lod_no_coverage);
  if (ask.kept) {
    // As a streamed world hands a distance form over: a mesh of its own, rigid, placed by the tail.
    data.dynamic = true;
    data.form_source.push_back(k_ground);
    data.form_source.push_back(k_ground);  // not itself, which is what makes it a form
    data.form_rigid.push_back(u8{0});
    data.form_rigid.push_back(u8{1});
  }
  // The same bounds with and without the sheet: the rays' offset and the lights' volumes read them.
  data.center = WorldPos{};
  data.radius = 14.0f;

  RenderSettings settings;
  settings.raster = ask.raster;
  settings.shadows = ShadowMode::RayTraced;
  settings.lights = false;  // the sun alone
  settings.off_frustum_casters = ask.listed;
  settings.foliage_px = k_band_foliage_px;
  settings.lod_fade = k_band_fade;
  if (ask.surround) {
    settings.views = ViewLayout::Surround3;
    settings.side_yaw = radians(k_surround_yaw_deg);
    settings.sun_azimuth_deg = 0.0f;
    settings.sun_elevation_deg = 30.0f;
  }
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok) {
    out.skip = unavailable_reason(availability, device);
    return out;
  }
  REQUIRE(resolved.shadows);  // Gpu holds the device to it
  GpuScene scene;
  SceneRenderer renderer;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), "gpu scene: " << error);
  REQUIRE(scene.has_masked());
  REQUIRE(scene.has_coverage());
  out.far_field = scene.reflect_far().built();
  SceneRenderer::Desc rd;
  rd.width = ask.surround ? 3 * k_size : k_size;
  rd.height = k_size;
  rd.views.layout = resolved.settings.views;
  rd.views.surround.side_yaw = resolved.settings.side_yaw;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), "renderer: " << error);
  if (ask.sheet && ask.kept) {
    const std::span<const SceneInstance> tail(&sheet, 1);
    REQUIRE_MESSAGE(renderer.set_dynamic_instances(tail, &error), "tail: " << error);
  }

  // The table as an older frame, or the allocation, could have left it. Nothing is in flight, and
  // the submission is waited for.
  REQUIRE(scene.fade.address != 0);
  const u64 filled = scene.fade.address;
  const gfx::BufferHandle table = scene.fade.buffer;
  const u32 word = ask.word;
  REQUIRE_MESSAGE(gfx::submit_immediate(
                      device,
                      [table, word](gfx::CommandList cb) {
                        cb.fill_buffer(table, 0, gfx::k_whole_size, word);
                      },
                      &error),
                  error);

  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), ask.surround ? k_surround_eye : k_eye);
  frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, 0.0f});
  for (u32 f = 0; f + 1 < ask.frames; ++f) {
    frame.frame_index = f;
    REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
  }
  frame.frame_index = ask.frames - 1;
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
  // The frames read the table that was filled, not one made since.
  REQUIRE(scene.fade.address == filled);
  out.drawn = renderer.stats().visible_pairs();
  out.casters = renderer.stats().shadow_casters;
  out.kept_instances = renderer.stats().rt.static_instances;
  out.reflect_rays = renderer.stats().surface_reflect_rays;
  renderer.destroy();
  scene.destroy();
  return out;
}

bool same_pixel(const CapturedFrame& a, const CapturedFrame& b, u32 p) {
  return std::memcmp(&a.color[u64{p} * 4], &b.color[u64{p} * 4], 4) == 0 &&
         std::memcmp(&a.ids[u64{p} * k_id_words], &b.ids[u64{p} * k_id_words],
                     k_id_words * sizeof(u32)) == 0;
}

// Pixels whose colour or id differs, in the columns [x0, x1); every pixel for two sizes. No
// assertion of its own, since it is called inside the cases' messages and checks.
u32 apart(const Run& a, const Run& b, u32 x0 = 0, u32 x1 = ~0u) {
  if (a.frame.width != b.frame.width || a.frame.height != b.frame.height) return ~0u;
  u32 n = 0;
  for (u32 y = 0; y < a.frame.height; ++y)
    for (u32 x = x0; x < a.frame.width && x < x1; ++x)
      n += same_pixel(a.frame, b.frame, y * a.frame.width + x) ? 0u : 1u;
  return n;
}

// Pixels that show `instance`, in the columns [x0, x1).
u32 shows(const Run& r, u32 instance, u32 x0 = 0, u32 x1 = ~0u) {
  u32 n = 0;
  for (u32 y = 0; y < r.frame.height; ++y)
    for (u32 x = x0; x < r.frame.width && x < x1; ++x)
      n += r.frame.ids[u64{y * r.frame.width + x} * k_id_words] == instance ? 1u : 0u;
  return n;
}

struct Tier {
  std::string name;  // streamed as text: a const char* member prints as its address in doctest
  RasterMode raster;
};
const Tier k_tiers[] = {{"--raster hw --shadows rt", RasterMode::Hardware},
                        {"--raster rt --shadows rt", RasterMode::RayTrace}};

}  // namespace

// No device: which block of the table a view, or the cascades, take.
TEST_CASE("fade word: the views of a traced frame share a table and the cascades keep their own") {
  constexpr u64 base = 0x10000;
  constexpr u32 stride = 100;  // pairs, 8 bytes each
  for (u32 views = 1; views <= 3; ++views) {
    for (u32 v = 0; v < views; ++v) {
      CHECK(fade_table_address(base, stride, views, true, v) == base);
      CHECK(fade_table_address(base, stride, views, false, v) == base + u64{v} * stride * 8u);
    }
    // The cascades' block is behind every view's with the chain and without it.
    CHECK(fade_table_address(base, stride, views, true, views) == base + u64{views} * stride * 8u);
    CHECK(fade_table_address(base, stride, views, false, views) == base + u64{views} * stride * 8u);
  }
  // A scene with no table has no address at any block: null is what a reader tests.
  CHECK(fade_table_address(0, stride, 3, true, 2) == 0);
  CHECK(fade_table_address(0, stride, 3, false, 2) == 0);
}

// The resolve's shadow query, both of its reads: the mask's own answer, and the opaque proxy's,
// which at 0.45 takes the half-covered checker as solid.
TEST_CASE("fade word: a kept form no view lists shades the ground as it does listed") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const Fixture fx;
  const ScopedTunable micromaps("renderer.shadow.micromaps", "false");
  for (const Tier& tier : k_tiers) {
    for (const char* proxy : {"0", "0.45"}) {
      const std::string threshold = proxy;
      CAPTURE(tier.name);
      CAPTURE(threshold);
      const ScopedTunable solid("renderer.shadow.opaque_coverage", proxy);
      Ask ask;
      ask.raster = tier.raster;
      ask.kept = true;
      Ask listed_ask = ask;
      listed_ask.listed = true;
      listed_ask.word = k_word_nothing;  // a listed pair's word is written before it is read
      const Run listed = draw(gpu.device, fx, listed_ask);
      if (!listed.skip.empty()) {
        MESSAGE(tier.name << " skipped: " << listed.skip);
        continue;
      }
      Ask bare_ask = ask;
      bare_ask.sheet = false;
      const Run bare = draw(gpu.device, fx, bare_ask);
      const Run everything = draw(gpu.device, fx, ask);
      ask.word = k_word_nothing;
      const Run nothing = draw(gpu.device, fx, ask);
      ask.word = k_word_half;
      const Run half = draw(gpu.device, fx, ask);
      const u32 shadow = apart(listed, bare);
      MESSAGE(tier.name << ", proxy " << threshold << ": the sheet's shadow is " << shadow
                        << " px; against the listed frame, unlisted over a table that keeps "
                        << "everything " << apart(everything, listed) << " px, nothing "
                        << apart(nothing, listed) << ", half " << apart(half, listed)
                        << "; over nothing, " << apart(nothing, bare)
                        << " px from the ground with no sheet");
      // The subject: a structure built once, in no view, listed by one run and not by the others,
      // whose shadow is in the picture.
      CHECK(listed.kept_instances == 1);
      CHECK(everything.kept_instances == 1);
      CHECK(listed.casters > 0);
      CHECK(everything.casters == 0);
      CHECK(shows(listed, k_sheet) == 0);
      CHECK(shows(listed, k_ground) > 1000);
      CHECK(shadow > 500);
      // Listing it changes nothing where the word is the one the cull would have written.
      CHECK(apart(everything, listed) == 0);
      // And nothing where it is not (R438).
      CHECK(apart(nothing, listed) == 0);
      CHECK(apart(half, listed) == 0);
    }
  }
}

// Roadmap R435 (renderer.md, "A kept structure's instance leaves the traced lists"). With
// `renderer.cull.kept_unlisted` on, a kept form in plain view is listed by nobody, so no frame ever
// writes its word: what the table held stays, and the primary rays, the shadow rays and every other
// loop answer without it. The reference is the switch off over a table that keeps nothing, where
// the cull lists the sheet and writes its word before a ray reads it.
//
// **The edit that turns this red**: drop `|| (instance.flags & k_instance_static_rt) != 0u` from
// `ray_fade_keeps` (alpha_mask.slang). The sheet and its shadow then go from the run over a table
// that keeps nothing, and half of each from the run over half a screen door. The `loops` leg of
// engine-view's case for the switch turns red by it only where the memory it was given does not
// happen to keep everything.
TEST_CASE("fade word: a kept form left out of the traced lists draws as it does in them") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const Fixture fx;
  const ScopedTunable micromaps("renderer.shadow.micromaps", "false");
  Ask ask;
  ask.raster = RasterMode::RayTrace;  // the switch is off wherever the picture is rasterized
  ask.kept = true;
  ask.in_view = true;
  ask.word = k_word_nothing;
  Run off;
  {
    const ScopedTunable lists("renderer.cull.kept_unlisted", "false");
    off = draw(gpu.device, fx, ask);
  }
  // Gpu held the device to all the ray path asks for, so a run refused here is a fault, not a skip.
  REQUIRE_MESSAGE(off.skip.empty(), off.skip);
  Ask bare_ask = ask;
  bare_ask.sheet = false;
  const Run bare = draw(gpu.device, fx, bare_ask);
  const ScopedTunable lists("renderer.cull.kept_unlisted", "true");
  const Run nothing = draw(gpu.device, fx, ask);
  ask.word = k_word_half;
  const Run half = draw(gpu.device, fx, ask);
  ask.word = k_word_everything;
  const Run everything = draw(gpu.device, fx, ask);
  // The shadow's own pixels: the ground's in both pictures, and another colour.
  u32 shadow = 0;
  for (u32 p = 0; p < off.frame.width * off.frame.height; ++p) {
    const bool ground = off.frame.ids[u64{p} * k_id_words] == k_ground;
    shadow += ground && !same_pixel(off.frame, bare.frame, p) ? 1u : 0u;
  }
  MESSAGE("the sheet shows on " << shows(off, k_sheet) << " px and shades " << shadow << "; "
                                << off.drawn << " clusters listed, " << nothing.drawn
                                << " with the kept one out; against the listed frame, over a table "
                                << "that keeps nothing " << apart(nothing, off) << " px, half "
                                << apart(half, off) << ", everything " << apart(everything, off));
  // The subject: a structure built once, in the picture and shading it, listed by the one run and
  // by none of the others.
  CHECK(off.kept_instances == 1);
  CHECK(nothing.kept_instances == 1);
  CHECK(nothing.drawn > 0);
  CHECK(nothing.drawn < off.drawn);
  CHECK(nothing.casters == 0);
  CHECK(shows(off, k_sheet) > 1000);
  CHECK(shadow > 300);
  // Leaving it out moves nothing, whatever the table holds.
  CHECK(apart(everything, off) == 0);
  CHECK(apart(nothing, off) == 0);
  CHECK(apart(half, off) == 0);
}

// A hit's own loop (hit_shade.slang), which the reflection, the ray through a pane and the water
// share.
TEST_CASE("fade word: a kept form no view lists is reflected as it is listed") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const Fixture fx;
  const ScopedTunable micromaps("renderer.shadow.micromaps", "false");
  // The eye's shell would list the sheet for the reflection's rays: without it no run does.
  const ScopedTunable shell("renderer.reflect.shell_m", "0");
  for (const Tier& tier : k_tiers) {
    CAPTURE(tier.name);
    Ask ask;
    ask.raster = tier.raster;
    ask.kept = true;
    ask.mirror = true;
    Ask listed_ask = ask;
    listed_ask.listed = true;
    const Run listed = draw(gpu.device, fx, listed_ask);
    if (!listed.skip.empty()) {
      MESSAGE(tier.name << " skipped: " << listed.skip);
      continue;
    }
    Ask bare_ask = ask;
    bare_ask.sheet = false;
    const Run bare = draw(gpu.device, fx, bare_ask);
    const Run everything = draw(gpu.device, fx, ask);
    ask.word = k_word_nothing;
    const Run nothing = draw(gpu.device, fx, ask);
    const u32 seen = apart(listed, bare);
    MESSAGE(tier.name << ": the sheet moves " << seen << " px of the mirror; against the listed "
                      << "frame, unlisted over a table that keeps everything "
                      << apart(everything, listed) << " px, nothing " << apart(nothing, listed));
    CHECK(everything.kept_instances == 1);
    CHECK(listed.casters > 0);
    CHECK(everything.casters == 0);
    CHECK(everything.reflect_rays > 0);
    CHECK(seen > 100);
    CHECK(apart(everything, listed) == 0);
    CHECK(apart(nothing, listed) == 0);
  }
}

// The bounce's loop (gi_update.slang). The cache is lit by the sun's shadow as well as by its own
// rays, so the pixels its rays alone move are those that differ with it and not without it; they
// are printed, and the whole picture is held. **So a red without the mend does not prove this
// reader**: the sun's shadow may be all of it. What proves it is this case red with the mend in and
// `k_instance_static_rt` cleared from the instance gi_update.slang's loop asks with, there alone;
// if it stays green so, the reader is unproven.
TEST_CASE("fade word: the bounce does not read what the table held for an unlisted kept form") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const Fixture fx;
  const ScopedTunable micromaps("renderer.shadow.micromaps", "false");
  const ScopedTunable shell("renderer.gi.shell_m", "0");
  const ScopedTunable shell_rays("renderer.gi.shell_rays", "0");
  Ask ask;
  ask.kept = true;
  ask.frames = 6;
  Run runs[2][2];  // [the bounce off, on][over everything, over nothing]
  for (u32 mode = 0; mode < 2; ++mode) {
    const ScopedTunable gi("renderer.gi.mode", mode == 0 ? "off" : "bounce");
    for (u32 w = 0; w < 2; ++w) {
      ask.word = w == 0 ? k_word_everything : k_word_nothing;
      runs[mode][w] = draw(gpu.device, fx, ask);
      if (!runs[mode][w].skip.empty()) {
        MESSAGE("skipped: " << runs[mode][w].skip);
        return;
      }
    }
  }
  u32 bounce_alone = 0;
  const u32 pixels = runs[0][0].frame.width * runs[0][0].frame.height;
  for (u32 p = 0; p < pixels; ++p) {
    bounce_alone += same_pixel(runs[0][0].frame, runs[0][1].frame, p) &&
                            !same_pixel(runs[1][0].frame, runs[1][1].frame, p)
                        ? 1u
                        : 0u;
  }
  MESSAGE("over everything against over nothing: " << apart(runs[0][0], runs[0][1])
                                                   << " px without the bounce, "
                                                   << apart(runs[1][0], runs[1][1])
                                                   << " with it, " << bounce_alone
                                                   << " of them the bounce's alone");
  CHECK(runs[1][0].kept_instances == 1);
  CHECK(runs[1][0].casters == 0);
  // The bounce ran: it moves the picture.
  CHECK(apart(runs[0][0], runs[1][0]) > 0);
  CHECK(apart(runs[1][0], runs[1][1]) == 0);
}

// Three views over one set of structures: the right view draws the sheet, the centre view's ground
// takes its shadow and never listed it. Nothing here is built once.
TEST_CASE("fade word: a view's shadow ray keeps a caster that only another view lists") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const Fixture fx;
  const ScopedTunable micromaps("renderer.shadow.micromaps", "false");
  for (const Tier& tier : k_tiers) {
    CAPTURE(tier.name);
    Ask ask;
    ask.raster = tier.raster;
    ask.surround = true;
    Ask listed_ask = ask;
    listed_ask.listed = true;
    const Run listed = draw(gpu.device, fx, listed_ask);
    if (!listed.skip.empty()) {
      MESSAGE(tier.name << " skipped: " << listed.skip);
      continue;
    }
    Ask bare_ask = ask;
    bare_ask.sheet = false;
    const Run bare = draw(gpu.device, fx, bare_ask);
    const Run everything = draw(gpu.device, fx, ask);
    ask.word = k_word_nothing;
    const Run nothing = draw(gpu.device, fx, ask);
    const u32 shadow = apart(everything, bare, k_size, 2 * k_size);
    MESSAGE(tier.name << ": the sheet's shadow is " << shadow << " px of the centre view and "
                      << shows(everything, k_sheet, 2 * k_size) << " px of the right view show it; "
                      << "over a table that keeps nothing " << apart(nothing, everything)
                      << " px move, " << apart(nothing, everything, k_size, 2 * k_size)
                      << " of them the centre view's");
    // The subject: in the right view alone, a caster of no other, its shadow in the centre view.
    CHECK(everything.kept_instances == 0);
    CHECK(listed.casters > 0);
    CHECK(everything.casters == 0);
    CHECK(shows(everything, k_sheet, 0, 2 * k_size) == 0);
    CHECK(shows(everything, k_sheet, 2 * k_size) > 100);
    CHECK(shadow > 300);
    CHECK(apart(everything, listed) == 0);
    CHECK(apart(nothing, everything) == 0);
  }
}

// **What makes one table right for three views: they write one word.** The surround's scene with
// the sheet inside a fade band, where the word is a split and not "everything". Listed, the views
// that hold the sheet all write it, in no order; unlisted, the right view alone does, and the
// centre's shadow rays read that one. The bytes are the same only if the word is, so a scale, a
// threshold or a hidden share of a view's own in the cull's splits shows here as another dither.
TEST_CASE("fade word: inside a band the views of a traced frame write one word") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const Fixture fx;
  const ScopedTunable micromaps("renderer.shadow.micromaps", "false");
  for (const Tier& tier : k_tiers) {
    CAPTURE(tier.name);
    Ask ask;
    ask.raster = tier.raster;
    ask.surround = true;
    const Run whole = draw(gpu.device, fx, ask);  // the sheet outside every band
    if (!whole.skip.empty()) {
      MESSAGE(tier.name << " skipped: " << whole.skip);
      continue;
    }
    ask.band = true;
    Ask bare_ask = ask;
    bare_ask.sheet = false;
    const Run bare = draw(gpu.device, fx, bare_ask);
    Ask listed_ask = ask;
    listed_ask.listed = true;
    const Run listed = draw(gpu.device, fx, listed_ask);
    const Run everything = draw(gpu.device, fx, ask);
    ask.word = k_word_nothing;
    const Run nothing = draw(gpu.device, fx, ask);
    const u32 kept = apart(listed, bare, k_size, 2 * k_size);
    const u32 dropped = apart(listed, whole, k_size, 2 * k_size);
    MESSAGE(tier.name << ": of the sheet's shadow in the centre view the band keeps " << kept
                      << " px and drops " << dropped << "; against the listed frame, unlisted over "
                      << "a table that keeps everything " << apart(everything, listed)
                      << " px, nothing " << apart(nothing, listed));
    // The subject: a caster of the centre view's in one run alone, and a word that keeps some of
    // its pixels and not others.
    CHECK(listed.casters > 0);
    CHECK(everything.casters == 0);
    CHECK(kept > 100);
    CHECK(dropped > 100);
    CHECK(apart(everything, listed) == 0);
    CHECK(apart(nothing, listed) == 0);
  }
}

// The reflection's far field: a coarse cut built at the load, which the frame's cull knows nothing
// of. Off by default (`renderer.reflect.far`).
TEST_CASE("fade word: a far field's masked cluster is reflected whatever the table holds") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const Fixture fx;
  const ScopedTunable micromaps("renderer.shadow.micromaps", "false");
  const ScopedTunable shell("renderer.reflect.shell_m", "0");
  const ScopedTunable far_field("renderer.reflect.far", "1");
  for (const Tier& tier : k_tiers) {
    CAPTURE(tier.name);
    Ask ask;
    ask.raster = tier.raster;
    ask.mirror = true;
    const Run everything = draw(gpu.device, fx, ask);
    if (!everything.skip.empty()) {
      MESSAGE(tier.name << " skipped: " << everything.skip);
      continue;
    }
    if (!everything.far_field) {
      MESSAGE(tier.name << " skipped: this device builds no far field (its log line says why)");
      continue;
    }
    Ask bare_ask = ask;
    bare_ask.sheet = false;
    const Run bare = draw(gpu.device, fx, bare_ask);
    ask.word = k_word_nothing;
    const Run nothing = draw(gpu.device, fx, ask);
    const u32 seen = apart(everything, bare);
    MESSAGE(tier.name << ": the far sheet moves " << seen << " px of the mirror; over a table that "
                      << "keeps nothing " << apart(nothing, everything) << " px move");
    CHECK(everything.casters == 0);
    CHECK(everything.kept_instances == 0);
    CHECK(everything.reflect_rays > 0);
    CHECK(seen > 100);
    CHECK(apart(nothing, everything) == 0);
  }
}
