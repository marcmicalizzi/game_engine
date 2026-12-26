#include "test_device.h"

#include <domain/scene_gen/scene_gen.h>
#include <foundation/image/decode.h>
#include <foundation/image/metrics.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/terrain_materials.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <numbers>
#include <string>
#include <tuple>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {
void write_pixel(const std::string& path, u8 r, u8 g, u8 b) {
  const u8 pixel[] = {r, g, b, 255};
  REQUIRE(image::write_png(path, 1, 1, 4, pixel) == io::Status::Ok);
}

TerrainDesc ground(const std::string& colour) {
  TerrainDesc d;
  d.enabled = true;
  d.size = 17;
  d.extent = 8;
  d.dune_height = 0;
  d.materials.emplace();
  scene::TerrainMaterialLayer l;
  l.name = "ground";
  l.base_color = colour;
  d.materials->layers.push_back(l);
  return d;
}
}  // namespace

TEST_CASE("renderer: native terrain materials validate budgets, images and finite numbers") {
  const test::TempDir tmp("terrain_material_validation");
  const std::string colour = tmp.file("colour.png");
  write_pixel(colour, 64, 128, 192);
  auto t = ground(colour);
  std::string error;
  CHECK(validate_terrain_materials(*t.materials, &error));
  t.materials->layer_budget = 0;
  CHECK_FALSE(validate_terrain_materials(*t.materials, &error));
  CHECK(error.find("layer_budget") != std::string::npos);
  t.materials->layer_budget = 8;
  t.materials->detail_far_m = t.materials->detail_near_m;
  CHECK_FALSE(validate_terrain_materials(*t.materials, &error));
  t.materials->detail_far_m = 128;
  t.materials->layers[0].tile_m = std::numeric_limits<f32>::quiet_NaN();
  CHECK_FALSE(validate_terrain_materials(*t.materials, &error));
  t.materials->layers[0].tile_m = 1;
  t.materials->layers[0].normal = tmp.file("missing.png");
  CHECK_FALSE(validate_terrain_materials(*t.materials, &error));
  CHECK(error.find("missing.png") != std::string::npos);
}

TEST_CASE("renderer: a layer's far colour replaces its mean, and a layer without one keeps it") {
  // G141 (renderer.md, "A layer's far colour"): the colour a tiled layer's detail fades to.
  const test::TempDir tmp("terrain_far_color");
  const std::string colour = tmp.file("colour.png");
  write_pixel(colour, 64, 128, 192);
  auto t = ground(colour);
  std::string error;
  const u64 plain_hash = terrain_materials_hash(*t.materials);
  assets::MeshData plain;
  plain.materials.emplace_back();
  REQUIRE_MESSAGE(append_terrain_materials(t, plain, &error), error);
  // Without the field: the image's linear mean, to the bit, as before the field existed.
  const auto srgb = [](f64 v) { return static_cast<f32>(std::pow((v / 255 + .055) / 1.055, 2.4)); };
  CHECK(plain.materials[1].emissive.x == srgb(64));
  CHECK(plain.materials[1].emissive.y == srgb(128));
  CHECK(plain.materials[1].emissive.z == srgb(192));
  // With it: the far colour, and a scene that names one is keyed apart.
  t.materials->layers[0].far_color = Vec3{.04f, .085f, .025f};
  REQUIRE(validate_terrain_materials(*t.materials, &error));
  assets::MeshData far;
  far.materials.emplace_back();
  REQUIRE_MESSAGE(append_terrain_materials(t, far, &error), error);
  CHECK(far.materials[1].emissive.x == .04f);
  CHECK(far.materials[1].emissive.y == .085f);
  CHECK(far.materials[1].emissive.z == .025f);
  CHECK(far.materials[1].base_color_image == plain.materials[1].base_color_image);
  CHECK(terrain_materials_hash(*t.materials) != plain_hash);
  // Refused out of range, and on a layer that never fades to its mean.
  t.materials->layers[0].far_color = Vec3{1.5f, 0, 0};
  CHECK_FALSE(validate_terrain_materials(*t.materials, &error));
  CHECK(error.find("far_color") != std::string::npos);
  t.materials->layers[0].far_color = Vec3{.04f, .085f, .025f};
  t.materials->layers[0].sampling = scene::TerrainSampling::Stochastic;
  CHECK_FALSE(validate_terrain_materials(*t.materials, &error));
  t.materials->layers[0].sampling = scene::TerrainSampling::Tiled;
  t.materials->layers[0].projection = scene::TerrainProjection::Map;
  CHECK_FALSE(validate_terrain_materials(*t.materials, &error));
}

TEST_CASE("renderer: native terrain material images change cache identity and no height") {
  const test::TempDir tmp("terrain_material_cache");
  const std::string colour = tmp.file("colour.png");
  const std::string roughness = tmp.file("roughness.png");
  write_pixel(colour, 64, 128, 192);
  write_pixel(roughness, 73, 210, 244);
  auto t = ground(colour);
  t.materials->layers[0].roughness = roughness;
  std::string error;
  const u64 before = terrain_hash(t);
  write_pixel(colour, 65, 128, 192);
  CHECK(terrain_hash(t) != before);
  const f32 height = terrain_height(t, 0.5f, -1.25f);
  assets::MeshData mesh;
  mesh.materials.emplace_back();
  REQUIRE_MESSAGE(append_terrain_materials(t, mesh, &error), error);
  REQUIRE(mesh.materials.size() == 3);  // the root, the layer, and the terrain's record
  const auto& layer = mesh.materials[1];
  REQUIRE(layer.metallic_roughness_image >= 0);
  const auto& ref = mesh.images[static_cast<u32>(layer.metallic_roughness_image)];
  image::Image decoded;
  REQUIRE(image::decode_image({ref.bytes.data(), ref.bytes.size()}, decoded, 4, &error));
  CHECK(decoded.pixels[1] == 73);
  CHECK(decoded.pixels[2] == 0);
  CHECK(layer.metallic == doctest::Approx((73.0 / 255) * 0.9));
  t.materials.reset();
  CHECK(terrain_height(t, 0.5f, -1.25f) == height);
}

TEST_CASE(
    "renderer: native terrain material paths resolve from the scene and invalid blocks refuse") {
  const test::TempDir tmp("terrain_material_scene");
  write_pixel(tmp.file("ground.png"), 22, 110, 45);
  const std::string scene = tmp.file("scene.json");
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","terrain":{"size":17,"extent":8,
    "materials":{"layers":[{"base_color":"ground.png","projection":"Map"}]}}})") == io::Status::Ok);
  SceneDesc d;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(scene, d, error), error);
  REQUIRE(d.terrain.materials.has_value());
  CHECK(io::is_absolute_path(d.terrain.materials->layers[0].base_color));
  REQUIRE(io::write_file(scene,
                         R"({"format":"engine.scene.v1","terrain":{"materials":{"layers":[]}}})") ==
          io::Status::Ok);
  CHECK_FALSE(read_scene_file(scene, d, error));
  CHECK(error.find("layers") != std::string::npos);
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","terrain":{
    "materials":{"layers":[{}]},"detail":{}}})") == io::Status::Ok);
  CHECK_FALSE(read_scene_file(scene, d, error));
  CHECK(error.find("alternative surface-detail") != std::string::npos);
}

TEST_CASE(
    "renderer: native layers shade the one native surface and preserve depth across cache paths") {
  const test::TempDir tmp("terrain_material_gpu");
  const std::string colour = tmp.file("colour.png");
  write_pixel(colour, 24, 160, 48);
  write_pixel(tmp.file("blue.png"), 0, 0, 200);
  write_pixel(tmp.file("red.png"), 240, 0, 0);
  write_pixel(tmp.file("half.png"), 128, 128, 128);
  write_pixel(tmp.file("zero.png"), 0, 0, 0);
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  CapturedFrame first;
  for (const bool cache : {false, true}) {
    SceneDesc desc;
    desc.meshes.push_back("");
    desc.terrain = ground(colour);
    scene::TerrainMaterialLayer blue;
    blue.base_color = tmp.file("blue.png");
    blue.mask = tmp.file("half.png");
    desc.terrain.materials->layers.push_back(blue);
    scene::TerrainMaterialLayer red;
    red.base_color = tmp.file("red.png");
    red.mask = tmp.file("zero.png");
    desc.terrain.materials->layers.push_back(red);
    desc.cache = cache;
    desc.ddc = tmp.file("ddc");
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    RenderSettings settings;
    settings.shadows = ShadowMode::Off;
    settings.view_mode = static_cast<u32>(gfx::ResolveMode::Albedo);
    ResolvedSettings resolved;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      MESSAGE("rendering unavailable on this device");
      device.destroy();
      return;
    }
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = 96;
    rd.height = 96;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    FrameDesc frame;
    frame.camera.position = WorldPos{0, 8, 5};
    frame.camera.target = WorldPos{0, 0, 0};
    frame.view_mode = settings.view_mode;
    CaptureChannels channels;
    channels.depth = true;
    CapturedFrame shot;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, shot, &error), error);
    REQUIRE(shot.covered > 1000);
    u32 green = 0;
    for (u32 p = 0; p < shot.width * shot.height; ++p) {
      if (shot.depth[p] == 0) continue;
      green += shot.color[p * 4] < 40 && shot.color[p * 4 + 1] > 80 &&
                       shot.color[p * 4 + 2] > 100 && shot.color[p * 4 + 2] > shot.color[p * 4 + 1]
                   ? 1u
                   : 0u;
    }
    CHECK(green == shot.covered);
    if (cache) {
      REQUIRE(shot.depth.size() == first.depth.size());
      for (u32 p = 0; p < shot.depth.size(); ++p)
        CHECK(shot.depth[p] == first.depth[p]);
    } else {
      first = std::move(shot);
    }
    renderer.destroy();
    scene.destroy();
  }
  device.destroy();
}

// The ground under the hemisphere ambient weighs each layer by its coverage map (R185), and a load
// releases a built mesh's embedded image bytes (W51-3): the ground is measured before the release,
// so a load through the cache and one without it carry the same ground, and neither is the layers'
// weights alone (the stack's review found the release first and the maps gone).
TEST_CASE("renderer: a layered ground's albedo is its maps' with the cache on and off") {
  const test::TempDir tmp("terrain_material_albedo");
  const std::string colour = tmp.file("colour.png");
  write_pixel(colour, 24, 160, 48);
  write_pixel(tmp.file("blue.png"), 0, 0, 200);
  write_pixel(tmp.file("red.png"), 240, 0, 0);
  write_pixel(tmp.file("half.png"), 128, 128, 128);
  write_pixel(tmp.file("zero.png"), 0, 0, 0);
  Vec3 albedo[2];
  Vec3 weights_alone{};
  for (const bool cache : {false, true}) {
    SceneDesc desc;
    desc.meshes.push_back("");
    desc.terrain = ground(colour);
    scene::TerrainMaterialLayer blue;
    blue.base_color = tmp.file("blue.png");
    blue.mask = tmp.file("half.png");
    desc.terrain.materials->layers.push_back(blue);
    scene::TerrainMaterialLayer red;
    red.base_color = tmp.file("red.png");
    red.mask = tmp.file("zero.png");
    desc.terrain.materials->layers.push_back(red);
    REQUIRE_FALSE(desc.terrain.masks.has_value());
    desc.cache = cache;
    desc.ddc = tmp.file("ddc");
    SceneData data;
    std::string error;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    albedo[cache ? 1 : 0] = data.ground_albedo;
    if (!cache) {
      // The same terrain with its maps' bytes taken away: the layers by their weights alone.
      assets::MeshData bare = data.sources[0].data;
      for (assets::ImageRef& image : bare.images)
        image.bytes = Vector<u8>();
      weights_alone = terrain_ground_albedo(data.terrain, &bare);
    } else {
      CHECK(data.sources[0].image_bytes_released);  // the release this case is about happened
    }
  }
  MESSAGE("ground without the cache " << albedo[0].x << " " << albedo[0].y << " " << albedo[0].z
                                      << ", with it " << albedo[1].x << " " << albedo[1].y << " "
                                      << albedo[1].z);
  CHECK(albedo[0].x == albedo[1].x);
  CHECK(albedo[0].y == albedo[1].y);
  CHECK(albedo[0].z == albedo[1].z);
  // The red layer's map is black: by its weight alone it would cover the ground red.
  CHECK(std::abs(albedo[0].x - weights_alone.x) + std::abs(albedo[0].z - weights_alone.z) > 0.05f);
}

TEST_CASE("renderer: ground masks are a palette's, over a tile set, and refused otherwise") {
  const test::TempDir tmp("terrain_masks_scene");
  write_pixel(tmp.file("a.png"), 22, 110, 45);
  const std::string scene = tmp.file("scene.json");
  SceneDesc d;
  std::string error;
  // Masks with no materials: nothing for them to weigh.
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","terrain":{"provider":"tiles",
    "tiles":{"heightfield":"none.json"},"masks":{}}})") == io::Status::Ok);
  CHECK_FALSE(read_scene_file(scene, d, error));
  CHECK(error.find("palette of terrain.materials") != std::string::npos);
  // Masks over a ground that is not a tile set.
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","terrain":{"size":17,"extent":8,
    "materials":{"layer_budget":4,"layers":[{"name":"a","base_color":"a.png"}]},"masks":{}}})") ==
          io::Status::Ok);
  CHECK_FALSE(read_scene_file(scene, d, error));
  CHECK(error.find("authored tile set") != std::string::npos);
  // With masks the layers are a palette larger than the per-tile budget, which must be 1 to 4.
  scene::TerrainMaterials palette;
  for (const char* name : {"a", "b", "c", "d", "e", "f"}) {
    scene::TerrainMaterialLayer l;
    l.name = name;
    l.base_color = tmp.file("a.png");
    palette.layers.push_back(l);
  }
  palette.layer_budget = 4;
  CHECK_FALSE(validate_terrain_materials(palette, &error));
  CHECK(validate_terrain_materials(palette, &error, true));
  palette.layer_budget = 8;
  CHECK_FALSE(validate_terrain_materials(palette, &error, true));
  CHECK(error.find("per-tile budget") != std::string::npos);
  palette.layer_budget = 4;
  palette.layers[0].porosity = 1.5f;
  CHECK_FALSE(validate_terrain_materials(palette, &error, true));
  CHECK(error.find("porosity") != std::string::npos);
  // A region naming a water body the scene does not have.
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","terrain":{"provider":"tiles",
    "tiles":{"heightfield":"none.json"},
    "materials":{"layer_budget":4,"layers":[{"name":"a","base_color":"a.png"}]},
    "masks":{"regions":[{"name":"pond","water_body":"lake","bed":"a"}]}}})") == io::Status::Ok);
  CHECK_FALSE(read_scene_file(scene, d, error));
  CHECK(error.find("\"lake\"") != std::string::npos);
}

TEST_CASE("renderer: a terrain root is an ordinary material plus its flag and its record's index") {
  // Every reader not gated on k_material_terrain_layers reads the root's own normal scale,
  // occlusion strength and UV words; only uv_offset.z, an alpha-tested material's word, names the
  // record (visibility_resolve.h, "A terrain root is an ordinary material plus a flag").
  gfx::ResolveMaterial root;
  root.normal_scale = 0.75f;
  root.occlusion_strength = 0.5f;
  const gfx::ResolveMaterial before = root;
  gfx::set_terrain_root(root, 1234);
  CHECK(gfx::terrain_record_index(root) == 1234);
  CHECK(root.normal_scale == before.normal_scale);
  CHECK(root.occlusion_strength == before.occlusion_strength);
  CHECK((root.flags & gfx::k_material_uv_transform) == 0);
  CHECK(root.flags == (before.flags | gfx::k_material_terrain_layers));
  CHECK(root.uv_transform.x == before.uv_transform.x);
  CHECK(root.uv_transform.w == before.uv_transform.w);
  CHECK(root.uv_offset.x == before.uv_offset.x);
  CHECK(root.uv_offset.w == before.uv_offset.w);
  gfx::TerrainRecord record;
  record.first_layer = 7;
  record.detail_far_m = 96;
  record.mask = 0x123456789abcull;
  const gfx::ResolveMaterial packed = gfx::pack_terrain_record(record);
  CHECK(std::bit_cast<gfx::TerrainRecord>(packed).mask == record.mask);
  CHECK(std::bit_cast<gfx::TerrainRecord>(packed).first_layer == 7);
}

namespace {
// A test ground (scene_gen's registrar pattern) that is flat and answers a synthetic mask level:
// 16 m tiles of 8 cells at 2 m over [-32, 32] m, layer 0 west of x = 0 and layer 1 east of it (both
// halves on the seam's points), and wet north of z = 8 m — every tile holding an edge point holds
// the same bytes, as the builder guarantees (ground_masks.h).
constexpr u32 k_probe_cells = 8;
constexpr i64 k_probe_spacing = 2000;
f32 probe_height(const void*, f32, f32) noexcept { return 0.0f; }
f32 probe_height_mm(const void*, f64, i64, i64) noexcept { return 0.0f; }
f32 probe_surface_mm(const void*, i64, i64) noexcept { return 0.0f; }
void probe_grid(const void*, const scene_gen::Lattice&, i32, i32, u32 nx, u32 nz,
                std::span<f32> heights) noexcept {
  for (u32 i = 0; i < nx * nz; ++i)
    heights[i] = 0.0f;
}
bool probe_info(const void*, scene_gen::GroundMaskInfo& out) noexcept {
  out = scene_gen::GroundMaskInfo{};
  out.spacing_mm = k_probe_spacing;
  out.cells = k_probe_cells;
  out.tile_min_x = out.tile_min_z = -2;
  out.tile_max_x = out.tile_max_z = 1;
  out.palette = 2;
  out.budget = 2;
  return true;
}
struct ProbeReads {
  u32 reads = 0;
  bool sparse = false;
  bool fail_tile = false;
};
thread_local ProbeReads* probe_reads = nullptr;
bool probe_present(const void*, i32 tx, i32 tz) noexcept {
  return tx >= -2 && tx <= 1 && tz >= -2 && tz <= 1 &&
         !(probe_reads != nullptr && probe_reads->sparse && tx == -1 && tz == -1);
}
bool probe_tile(const void*, i32 tx, i32 tz, std::span<u32> words) noexcept {
  if (probe_reads != nullptr) {
    ++probe_reads->reads;
    if (probe_reads->fail_tile) return false;
  }
  if (tx < -2 || tx > 1 || tz < -2 || tz > 1) return false;
  for (u32& w : words)
    w = 0;
  words[0] = 0u | (1u << 8) | 0xFFFF0000u;
  const u32 points = scene_gen::mask_points(k_probe_cells);
  for (u32 m = 0; m < scene_gen::mask_mips(k_probe_cells); ++m) {
    const u32 side = scene_gen::mask_mip_side(k_probe_cells, m);
    for (u32 b = 0; b < side; ++b)
      for (u32 a = 0; a < side; ++a) {
        const i64 x = (static_cast<i64>(tx) * k_probe_cells + (static_cast<i64>(a) << m));
        const i64 z = (static_cast<i64>(tz) * k_probe_cells + (static_cast<i64>(b) << m));
        const u32 west = x < 0 ? 255u : (x == 0 ? 128u : 0u);
        const u32 p = scene_gen::mask_mip_offset(k_probe_cells, m) + b * side + a;
        words[1 + p] = west | ((255u - west) << 8);
        words[1 + points + p / 4] |= (z * k_probe_spacing > 8000 ? 255u : 0u) << (8 * (p % 4));
      }
  }
  return true;
}
constexpr scene_gen::GroundMaskOps k_probe_mask_ops{
    .present = &probe_present, .info = &probe_info, .tile = &probe_tile};
bool probe_masks(const void*, scene_gen::GroundMasks& out, std::string*) {
  out = scene_gen::GroundMasks{&k_probe_mask_ops, nullptr};
  return true;
}
constexpr scene_gen::GroundOps k_probe_ops{.destroy = nullptr,
                                           .height = &probe_height,
                                           .floor = nullptr,
                                           .grid = &probe_grid,
                                           .evaluate = nullptr,
                                           .travel_m = nullptr,
                                           .wind = nullptr,
                                           .transport = nullptr,
                                           .make_rings = nullptr,
                                           .open_tiles = nullptr,
                                           .record = nullptr,
                                           .height_mm = &probe_height_mm,
                                           .surface_mm = &probe_surface_mm,
                                           .floor_mm = &probe_surface_mm,
                                           .tile_source = nullptr,
                                           .masks = &probe_masks};
bool probe_make(const scene::Terrain&, const scene_gen::Context&, scene_gen::GroundProvider& out,
                std::string*) {
  out = scene_gen::GroundProvider(&k_probe_ops, nullptr);
  return true;
}
constexpr scene_gen::GroundProviderDesc k_probe_provider{
    .name = "mask_probe", .make = &probe_make, .flags = 0};
const scene_gen::Registrar k_probe_registrar{k_probe_provider};
}  // namespace

TEST_CASE("renderer: mask upload reads present tiles once and checks budget before payloads") {
  struct Counting {
    ProbeReads state;
    Counting() { probe_reads = &state; }
    ~Counting() { probe_reads = nullptr; }
  } counted;
  TerrainDesc desc;
  desc.enabled = true;
  desc.provider = "mask_probe";
  desc.size = 17;
  desc.extent = 32;
  TerrainMaskUpload upload;
  std::string error;
  counted.state.sparse = true;
  REQUIRE_MESSAGE(prepare_terrain_masks(desc, upload, &error), error);
  CHECK(upload.tiles == 15);
  CHECK(counted.state.reads == 15);
  CHECK(upload.words.size() == 16 + 15 * scene_gen::mask_tile_words(k_probe_cells));
  CHECK(upload.words[5] == gfx::k_terrain_no_mask_tile);
  for (u32 p = 0, slot = 0; p < 16; ++p) {
    if (p == 5) continue;
    CHECK(upload.words[p] == slot++);
  }
  // The budget is the scene's (T127): the provider's level carries none. 16 pages and 15 tiles of
  // 150 words (8 cells) are 9,064 bytes, so a figure of 0 refuses it before a payload is read.
  counted.state.reads = 0;
  desc.masks.emplace();
  desc.masks->resident_mib = 0;
  CHECK_FALSE(prepare_terrain_masks(desc, upload, &error));
  CHECK(counted.state.reads == 0);
  CHECK(error.find("over the block's resident_mib of 0") != std::string::npos);
  CHECK(error.find("(15 tiles of the 16 in its range)") != std::string::npos);
  desc.masks.reset();
  counted.state.fail_tile = true;
  CHECK_FALSE(prepare_terrain_masks(desc, upload, &error));
  CHECK(counted.state.reads == 1);
  CHECK(error.find("(-2, -2)") != std::string::npos);
}

TEST_CASE("renderer: the ambient's ground is the palette's layers by their share of the masks") {
  // R185 (renderer.md, "The ground's albedo is a scene value"). The probe's level is layer 0 west
  // of x = 0 and layer 1 east of it over four columns of tiles, the seam's points split 128 to
  // 127: half each, and no root.
  struct Counting {
    ProbeReads state;
    Counting() { probe_reads = &state; }
    ~Counting() { probe_reads = nullptr; }
  } counted;
  TerrainDesc desc;
  desc.enabled = true;
  desc.provider = "mask_probe";
  desc.size = 17;
  desc.extent = 32;
  desc.masks.emplace();
  const TerrainSampler ground(desc);
  REQUIRE(ground.ok());
  Vector<f32> cover;
  std::string error;
  REQUIRE_MESSAGE(terrain_mask_cover(desc, ground.provider(), cover, &error), error);
  REQUIRE(cover.size() == 3);
  CHECK(cover[0] == doctest::Approx(0.5).epsilon(1e-3));
  CHECK(cover[1] == doctest::Approx(0.5).epsilon(1e-3));
  CHECK(cover[2] == doctest::Approx(0.0).epsilon(1e-6));
  CHECK(counted.state.reads == 16);  // under `k_mask_cover_tiles`: every present tile, once
  // A tile with no mask is the root's: one of sixteen.
  counted.state.sparse = true;
  REQUIRE_MESSAGE(terrain_mask_cover(desc, ground.provider(), cover, &error), error);
  CHECK(cover[2] == doctest::Approx(1.0 / 16.0).epsilon(1e-4));
  CHECK(cover[0] + cover[1] + cover[2] == doctest::Approx(1.0).epsilon(1e-5));
  // The layers' means are what the content build carried in their entries' emissive; the root, a
  // ground with no feature, is the sand.
  desc.materials.emplace();
  desc.materials->layers.resize(2);
  assets::MeshData mesh;
  mesh.materials.resize(4);
  mesh.materials[1].emissive = Vec3{0.6f, 0.1f, 0.1f};
  mesh.materials[2].emissive = Vec3{0.1f, 0.1f, 0.5f};
  desc.mask_cover = {0.25f, 0.5f, 0.25f};
  const Vec3 sand = terrain_sand_albedo();
  const Vec3 masked = terrain_ground_albedo(desc, &mesh);
  CHECK(masked.x == doctest::Approx(0.25f * 0.6f + 0.5f * 0.1f + 0.25f * sand.x));
  CHECK(masked.z == doctest::Approx(0.25f * 0.1f + 0.5f * 0.5f + 0.25f * sand.z));
  // Not measured (a description built in code): the layers unweighted.
  desc.mask_cover.clear();
  CHECK(terrain_ground_albedo(desc, &mesh).y == doctest::Approx(0.1f));
  // Without masks, W68's layers over the root in order by weight: half of the second over all of
  // the first.
  desc.masks.reset();
  desc.materials->layers[1].weight = 0.5f;
  const Vec3 composed = terrain_ground_albedo(desc, &mesh);
  CHECK(composed.x == doctest::Approx(0.35f));
  CHECK(composed.z == doctest::Approx(0.3f));
  // And no terrain mesh to read: the root alone.
  CHECK(terrain_ground_albedo(desc, nullptr).x == sand.x);
}

// ---- The root by a layer's name (W438; renderer.md, "The root by a layer's name") --------------

namespace {
// Every texel of an RGBA8 map is these four bytes.
bool all_texels(const Vector<u8>& map, u8 r, u8 g, u8 b, u8 a) {
  for (u32 p = 0; p + 3 < map.size(); p += 4)
    if (map[p] != r || map[p + 1] != g || map[p + 2] != b || map[p + 3] != a) return false;
  return !map.empty();
}
// The maps a load bakes for `t`: the layers' entries first, then the root they name.
void bake_as_a_load(const TerrainDesc& t, u32 side, assets::MeshData& mesh, Vector<u8>& colour,
                    Vector<u8>& rough) {
  mesh.materials.emplace_back();  // the root's own entry
  std::string error;
  REQUIRE_MESSAGE(append_terrain_materials(t, mesh, &error), error);
  TerrainSurface root;
  const bool named = terrain_root_surface(t, mesh, root);
  bake_terrain_maps(t, side, colour, rough, named ? &root : nullptr);
}
}  // namespace

TEST_CASE("renderer: a terrain root that is not named keeps its key and its maps") {
  // Nothing here names the new field, so the case compiles on the tree before it, where its pin is
  // taken. No image: the key is then a function of the block's text and its layers' empty paths.
  TerrainDesc t = ground("");
  Vector<u8> colour, rough;
  bake_terrain_maps(t, 4, colour, rough);
  // The sand, 0.84, 0.69 and 0.47 linear at roughness 0.92. In sRGB, 1.055 v^(1/2.4) - 0.055 of 255
  // is 236.1, 216.5 (216.46) and 182.4; the roughness is 234.6, rounded.
  CHECK(all_texels(colour, 236, 216, 182, 255));
  CHECK(all_texels(rough, 255, 235, 0, 255));
  FAIL("pin owed at base: terrain_materials_hash of one unnamed-root layer \"ground\" = "
       << terrain_materials_hash(*t.materials));
}

TEST_CASE("renderer: a terrain root names a layer of the palette or is refused") {
  const test::TempDir tmp("terrain_root_names");
  scene::TerrainMaterials m;
  for (const char* name : {"meadow", "rock", ""}) {
    scene::TerrainMaterialLayer l;
    l.name = name;
    m.layers.push_back(l);
  }
  std::string error;
  CHECK(validate_terrain_materials(m, &error));
  for (const char* name : {"meadow", "rock"}) {
    m.root = name;
    CHECK_MESSAGE(validate_terrain_materials(m, &error), error);
  }
  m.root = "medow";
  CHECK_FALSE(validate_terrain_materials(m, &error));
  CHECK(error ==
        "terrain.materials: root names \"medow\", which the palette does not have; it could be one "
        "of \"meadow\", \"rock\"");
  // As a palette the masks weigh, by the same sentence.
  m.layer_budget = 4;
  CHECK_FALSE(validate_terrain_materials(m, &error, true));
  CHECK(error.find("root names \"medow\"") != std::string::npos);
  // A snow layer's colour is its grain's: refused, and not offered.
  m.layers[1].response = scene::TerrainResponse::Snow;
  m.root = "rock";
  CHECK_FALSE(validate_terrain_materials(m, &error));
  CHECK(error ==
        "terrain.materials: root names \"rock\", a Snow layer, whose colour is its grain's and not "
        "a mean the root can be baked from; it could be one of \"meadow\"");
  // A palette of one layer, and one whose layer has no name to be called by.
  m.layers.resize(1);
  m.root = "meadow";
  CHECK_MESSAGE(validate_terrain_materials(m, &error), error);
  m.layers[0].name.clear();
  CHECK_FALSE(validate_terrain_materials(m, &error));
  CHECK(error.find("no layer of it has a name it could be") != std::string::npos);
  // From a scene file, with the file's path before it.
  const std::string scene = tmp.file("scene.json");
  SceneDesc d;
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","terrain":{"size":17,"extent":8,
    "materials":{"root":"meadow","layers":[{"name":"meadow"}]}}})") == io::Status::Ok);
  REQUIRE_MESSAGE(read_scene_file(scene, d, error), error);
  CHECK(d.terrain.materials->root == "meadow");
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","terrain":{"size":17,"extent":8,
    "materials":{"root":"sand","layers":[{"name":"meadow"}]}}})") == io::Status::Ok);
  CHECK_FALSE(read_scene_file(scene, d, error));
  CHECK(error.find("root names \"sand\"") != std::string::npos);
}

TEST_CASE("renderer: a named root is the layer's mean colour and roughness") {
  const test::TempDir tmp("terrain_root_mean");
  // Black and white, half each: the mean is 0.5 linear, which is sRGB code 188, and not the codes'
  // own mean, 128. The roughness is linear: 0.5 of the factor 0.9 is 0.45, 114.75 of 255.
  const u8 halves[] = {0, 0, 0, 255, 255, 255, 255, 255};
  const std::string image = tmp.file("halves.png");
  REQUIRE(image::write_png(image, 2, 1, 4, halves) == io::Status::Ok);
  TerrainDesc t = ground(image);
  t.materials->layers[0].roughness = image;
  const u64 unnamed = terrain_materials_hash(*t.materials);
  TerrainSurface root;
  {
    assets::MeshData mesh;
    mesh.materials.emplace_back();
    std::string error;
    REQUIRE_MESSAGE(append_terrain_materials(t, mesh, &error), error);
    CHECK_FALSE(terrain_root_surface(t, mesh, root));  // none named
  }
  t.materials->root = "ground";
  CHECK(terrain_materials_hash(*t.materials) != unnamed);
  assets::MeshData bare;
  CHECK_FALSE(terrain_root_surface(t, bare, root));  // no entries to read
  assets::MeshData mesh;
  Vector<u8> colour, rough;
  bake_as_a_load(t, 4, mesh, colour, rough);
  CHECK(all_texels(colour, 188, 188, 188, 255));
  CHECK(all_texels(rough, 255, 115, 0, 255));
}

TEST_CASE("renderer: a named root takes the layer's far colour before its mean") {
  const test::TempDir tmp("terrain_root_far");
  const std::string image = tmp.file("colour.png");
  write_pixel(image, 64, 128, 192);
  TerrainDesc t = ground(image);
  t.materials->root = "ground";
  t.materials->layers[0].roughness_factor = 0.5f;
  {
    // One texel, no tint: the mean is the texel, and its code comes back.
    assets::MeshData mesh;
    Vector<u8> colour, rough;
    bake_as_a_load(t, 4, mesh, colour, rough);
    CHECK(all_texels(colour, 64, 128, 192, 255));
    CHECK(all_texels(rough, 255, 128, 0, 255));
  }
  t.materials->layers[0].far_color = Vec3{.04f, .085f, .025f};
  assets::MeshData mesh;
  Vector<u8> colour, rough;
  bake_as_a_load(t, 4, mesh, colour, rough);
  TerrainSurface root;
  REQUIRE(terrain_root_surface(t, mesh, root));
  CHECK(root.albedo.x == .04f);  // the authored floats, no image in them
  CHECK(root.albedo.y == .085f);
  CHECK(root.albedo.z == .025f);
  // 1.055 v^(1/2.4) - 0.055 of 255: 56.3, 82.3, 43.8. A far colour names no roughness: the mean's.
  CHECK(all_texels(colour, 56, 82, 44, 255));
  CHECK(all_texels(rough, 255, 128, 0, 255));
}

TEST_CASE("renderer: a ridge keeps its own rock over a named root") {
  const test::TempDir tmp("terrain_root_ridge");
  const std::string image = tmp.file("colour.png");
  write_pixel(image, 64, 128, 192);
  TerrainDesc t = ground(image);
  t.size = 33;
  t.extent = 100.0f;
  t.ridges.push_back(TerrainRidge{Vec2{-50, 0}, Vec2{50, 0}, 30.0f, 20.0f, 0.0f});
  t.materials->root = "ground";
  t.materials->layers[0].roughness_factor = 0.5f;
  const u32 side = terrain_map_side(t);
  assets::MeshData mesh;
  Vector<u8> colour, rough;
  bake_as_a_load(t, side, mesh, colour, rough);
  const TerrainSampler field(t);
  u32 rock = 0, plain = 0, wrong = 0;
  for (u32 row = 0; row < side; ++row)
    for (u32 col = 0; col < side; ++col) {
      const f32 x = -t.extent + 2.0f * t.extent * (static_cast<f32>(col) + 0.5f) / 32.0f;
      const f32 z = -t.extent + 2.0f * t.extent * (static_cast<f32>(row) + 0.5f) / 32.0f;
      const f32 weight = field.ridge_weight(x, z);
      const u32 o = (row * side + col) * 4;
      if (weight >= 0.5f) {
        // Past the blend's band (0.35) it is rock alone: 0.47, 0.39, 0.32 linear at roughness 0.78,
        // which are sRGB 182.4, 167.7, 153.3 and 198.9.
        ++rock;
        wrong += colour[o] != 182 || colour[o + 1] != 168 || colour[o + 2] != 153 ||
                         rough[o + 1] != 199
                     ? 1u
                     : 0u;
      } else if (weight == 0.0f) {
        ++plain;
        wrong += colour[o] != 64 || colour[o + 1] != 128 || colour[o + 2] != 192 ||
                         rough[o + 1] != 128
                     ? 1u
                     : 0u;
      }
    }
  REQUIRE(rock > 0);
  REQUIRE(plain > 0);
  CHECK(wrong == 0);
  // The ambient's root is the same surfaces by their share: the rock moves it off the plain.
  TerrainSurface root;
  REQUIRE(terrain_root_surface(t, mesh, root));
  const Vec3 mean = terrain_surface_mean_albedo(t, &root);
  CHECK(mean.x > root.albedo.x);  // 0.47 against 0.05
  CHECK(mean.z < root.albedo.z);  // 0.32 against 0.53
}

TEST_CASE("renderer: the ambient's ground takes the named root for its share") {
  TerrainDesc desc;
  desc.enabled = true;
  desc.size = 17;
  desc.extent = 32;
  desc.masks.emplace();
  desc.materials.emplace();
  desc.materials->layers.resize(2);
  desc.materials->layers[0].name = "red";
  desc.materials->layers[1].name = "blue";
  assets::MeshData mesh;
  mesh.materials.resize(4);
  mesh.materials[1].emissive = Vec3{0.6f, 0.1f, 0.1f};
  mesh.materials[2].emissive = Vec3{0.1f, 0.1f, 0.5f};
  desc.mask_cover = {0.25f, 0.5f, 0.25f};
  desc.materials->root = "blue";
  // A quarter red, half blue, and the root's quarter blue as well.
  const Vec3 masked = terrain_ground_albedo(desc, &mesh);
  CHECK(masked.x == doctest::Approx(0.25f * 0.6f + 0.75f * 0.1f));
  CHECK(masked.z == doctest::Approx(0.25f * 0.1f + 0.75f * 0.5f));
}

TEST_CASE("renderer: every reader of a terrain's root reads the maps its named layer was baked in") {
  // What makes the field reach the resolve, the hits, the probes, the water's reflections and the
  // path tracer: each shades the root by the terrain's one material, entry 0, whose colour and
  // roughness are these two images and nothing else; and the ambient reads the same layer entry.
  const test::TempDir tmp("terrain_root_load");
  const std::string image = tmp.file("colour.png");
  write_pixel(image, 64, 128, 192);
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.terrain = ground(image);
  desc.terrain.materials->layers[0].weight = 0.0f;  // no cover, so the ground is its root
  desc.terrain.materials->root = "ground";
  desc.ddc = tmp.file("ddc");
  std::string error;
  desc.cache = false;
  {
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    const assets::MeshData& mesh = data.sources[0].data;
    REQUIRE(mesh.materials.size() == 3);
    const assets::Material& root = mesh.materials[0];
    REQUIRE(root.base_color_image == 0);
    REQUIRE(root.metallic_roughness_image == 1);
    CHECK((root.base_color.x == 1.0f && root.base_color.y == 1.0f && root.base_color.z == 1.0f));
    CHECK(root.roughness == 1.0f);
    image::Image decoded;
    const auto& bytes = mesh.images[0].bytes;
    REQUIRE(image::decode_image({bytes.data(), bytes.size()}, decoded, 4, &error));
    u32 wrong = 0;
    for (u32 p = 0; p < decoded.pixels.size(); p += 4)
      wrong += decoded.pixels[p] != 64 || decoded.pixels[p + 1] != 128 ||
                       decoded.pixels[p + 2] != 192
                   ? 1u
                   : 0u;
    CHECK(decoded.width == 16);
    CHECK(wrong == 0);
    CHECK(data.ground_albedo.x == mesh.materials[1].emissive.x);
    CHECK(data.ground_albedo.y == mesh.materials[1].emissive.y);
    CHECK(data.ground_albedo.z == mesh.materials[1].emissive.z);
  }
  // Built, then read back: the same ground. A terrain that names no root is another entry.
  desc.cache = true;
  Vec3 ground_of[2];
  for (u32 pass = 0; pass < 2; ++pass) {
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    CHECK(std::string(data.sources[0].cache) == (pass == 0 ? "miss" : "hit"));
    ground_of[pass] = data.ground_albedo;
  }
  CHECK(ground_of[0].x == ground_of[1].x);
  CHECK(ground_of[0].y == ground_of[1].y);
  CHECK(ground_of[0].z == ground_of[1].z);
  desc.terrain.materials->root.clear();
  SceneData sand;
  REQUIRE_MESSAGE(load_scene(desc, sand, error), error);
  CHECK(std::string(sand.sources[0].cache) == "miss");
  CHECK(sand.ground_albedo.x == terrain_sand_albedo().x);
}

TEST_CASE("renderer: where no mask tile is the ground is the named root") {
  // Needs a card. The probe's level with its tile (-1, -1), x and z in [-16, 0) m, missing: a hole
  // of root with the west layer round it, which is what a set's edge shows from inside. The layer
  // fades to its far colour within a metre, so every pixel here is past its detail.
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  struct Sparse {
    ProbeReads state;
    Sparse() {
      state.sparse = true;
      probe_reads = &state;
    }
    ~Sparse() { probe_reads = nullptr; }
  } sparse;
  const test::TempDir tmp("terrain_root_gpu");
  const u8 checks[] = {40, 160, 60, 255, 90, 200, 110, 255, 90, 200, 110, 255, 40, 160, 60, 255};
  const std::string image = tmp.file("checks.png");
  REQUIRE(image::write_png(image, 2, 2, 4, checks) == io::Status::Ok);
  // No root named; the layer's mean; the layer's far colour.
  for (u32 mode = 0; mode < 3; ++mode) {
    CAPTURE(mode);
    SceneDesc desc;
    desc.meshes.push_back("");
    desc.terrain.enabled = true;
    desc.terrain.size = 17;
    desc.terrain.extent = 32;
    desc.terrain.provider = "mask_probe";
    desc.terrain.materials.emplace();
    scene::TerrainMaterials& palette = *desc.terrain.materials;
    palette.layer_budget = 2;
    palette.detail_near_m = 0.0f;
    palette.detail_far_m = 1.0f;
    scene::TerrainMaterialLayer west;
    west.name = "west";
    west.base_color = image;
    if (mode == 2) west.far_color = Vec3{.05f, .09f, .03f};
    palette.layers.push_back(west);
    scene::TerrainMaterialLayer east;
    east.name = "east";
    east.tint = Vec3{0.05f, 0.05f, 0.7f};
    palette.layers.push_back(east);
    if (mode > 0) palette.root = "west";
    desc.terrain.masks.emplace();
    desc.cache = false;
    desc.ddc = tmp.file("ddc");
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    // Traced shadows where the device has them, so the reference has structures to trace.
    RenderSettings settings;
    settings.shadows = ShadowMode::RayTraced;
    ResolvedSettings resolved;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      settings.shadows = ShadowMode::Off;
      resolve_settings(settings, device.features(), &data, resolved);
    }
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      MESSAGE("rendering unavailable on this device");
      break;
    }
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    CHECK(scene.terrain_mask_tiles() == 15);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = 160;
    rd.height = 120;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    Camera camera;
    camera.position = WorldPos{-8, 18, 10};
    camera.target = WorldPos{-8, 0, -4};
    FrameDesc frame;
    frame.camera = camera;
    frame.view_mode = static_cast<u32>(gfx::ResolveMode::Albedo);
    CaptureChannels channels;
    channels.depth = true;
    CapturedFrame shot;
    REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
    REQUIRE_MESSAGE(renderer.capture(frame, channels, shot, &error), error);
    const Mat4 inv = inverse(renderer.views()[0].view_proj);
    // The least and greatest code of each channel, inside the missing tile (0) and west of it (1).
    u32 count[2] = {};
    u8 lo[2][3] = {{255, 255, 255}, {255, 255, 255}};
    u8 hi[2][3] = {};
    for (u32 py = 0; py < shot.height; ++py)
      for (u32 px = 0; px < shot.width; ++px) {
        const u32 i = py * shot.width + px;
        if (shot.depth[i] == 0) continue;
        const f32 ndc_x = (static_cast<f32>(px) + 0.5f) / static_cast<f32>(shot.width) * 2 - 1;
        const f32 ndc_y = 1 - (static_cast<f32>(py) + 0.5f) / static_cast<f32>(shot.height) * 2;
        const Vec4 h = inv * Vec4{ndc_x, ndc_y, shot.depth[i], 1.0f};
        const f32 x = h.x / h.w - 8.0f, z = h.z / h.w + 10.0f;  // the frame's origin is the eye
        // A metre and a half inside each: the picture is one sample a pixel, a pixel a decimetre
        // or two of ground, and the layers' own seam is at x = 0.
        u32 region = 2;
        if (x > -14.5f && x < -1.5f && z > -14.5f && z < -1.5f) region = 0;
        if (x > -30.0f && x < -3.0f && z > 1.5f && z < 5.5f) region = 1;  // under the wet band
        if (region == 2) continue;
        ++count[region];
        for (u32 c = 0; c < 3; ++c) {
          lo[region][c] = std::min(lo[region][c], shot.color[i * 4 + c]);
          hi[region][c] = std::max(hi[region][c], shot.color[i * 4 + c]);
        }
      }
    MESSAGE("mode " << mode << ": root " << count[0] << " px, layer " << count[1] << " px, red "
                    << u32{lo[0][0]} << ".." << u32{hi[0][0]} << " against " << u32{lo[1][0]}
                    << ".." << u32{hi[1][0]});
    REQUIRE(count[0] > 200);
    REQUIRE(count[1] > 200);
    if (mode == 0) {
      CHECK(lo[0][0] > hi[1][0] + 20);  // the sand, redder than either texel of the layer
    } else {
      // The map's code is within half of the layer's own float, and each picture's code within half
      // of what it shows: 1.5, so 2.
      for (u32 c = 0; c < 3; ++c) {
        CAPTURE(c);
        CHECK(std::max(hi[0][c], hi[1][c]) - std::min(lo[0][c], lo[1][c]) <= 2);
      }
    }
    // The path tracer over the same ground, by the reference tests' bound for a diffuse plane.
    std::string why;
    if (mode == 2 && reference_available(resolved, device, &why)) {
      ReferenceRenderer reference;
      REQUIRE_MESSAGE(reference.create(device, scene, renderer, {}, &error), error);
      ReferenceSettings rs;
      rs.spp = 64;
      rs.max_bounces = 1;
      rs.pixel_center = true;
      ReferenceFrame traced;
      REQUIRE_MESSAGE(reference.render(camera, rs, traced, &error), error);
      FrameDesc lit;
      lit.camera = camera;
      CapturedFrame lit_shot;
      REQUIRE_MESSAGE(renderer.render_offscreen(lit, &error), error);
      REQUIRE_MESSAGE(renderer.capture(lit, CaptureChannels{}, lit_shot, &error), error);
      image::Image a, b;
      a.width = b.width = rd.width;
      a.height = b.height = rd.height;
      a.channels = b.channels = 4;
      a.pixels = traced.color;
      b.pixels = lit_shot.color;
      image::FloatImage map;
      REQUIRE(image::flip(a, b, map, image::FlipOptions{}, &error));
      const f32 flip = image::pool_mean(map);
      MESSAGE("FLIP mean, resolve against the path tracer over a named root: " << flip);
      CHECK(flip < 0.05f);
      reference.destroy();
    }
    renderer.destroy();
    scene.destroy();
  }
  device.destroy();
}

TEST_CASE("renderer: ground masks shade their layers, wet them, and agree with the path tracer") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  const test::TempDir tmp("terrain_masks_gpu");
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.terrain.enabled = true;
  desc.terrain.size = 17;
  desc.terrain.extent = 32;
  desc.terrain.provider = "mask_probe";
  desc.terrain.materials.emplace();
  desc.terrain.materials->layer_budget = 2;
  for (const auto& [name, tint] :
       {std::pair{"red", Vec3{0.7f, 0.05f, 0.05f}}, std::pair{"blue", Vec3{0.05f, 0.05f, 0.7f}}}) {
    scene::TerrainMaterialLayer l;
    l.name = name;
    l.tint = tint;
    l.porosity = 1.0f;
    desc.terrain.materials->layers.push_back(l);
  }
  desc.terrain.masks.emplace();
  desc.cache = false;
  desc.ddc = tmp.file("ddc");
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  // Traced shadows where the device has them, so the reference has the frame's structures to trace.
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    settings.shadows = ShadowMode::Off;
    resolve_settings(settings, device.features(), &data, resolved);
  }
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    MESSAGE("rendering unavailable on this device");
    device.destroy();
    return;
  }
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  CHECK(scene.terrain_mask_tiles() == 16);
  // The terrain's record is a table entry no cluster names, and its words are not flags (R141): its
  // mask's first tile row, negative here, once read as every flag from bit 3 up — water, the alpha
  // mask — so a masked ground with neither drew with the water module and the masked pipelines.
  CHECK_FALSE(scene.has_water());
  CHECK_FALSE(scene.has_masked());
  CHECK(scene.terrain_mask_bytes() ==
        (16u + 16u * scene_gen::mask_tile_words(k_probe_cells)) * sizeof(u32));
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = 160;
  rd.height = 120;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  Camera camera;
  camera.position = WorldPos{0, 18, 14};
  camera.target = WorldPos{0, 0, 2};
  FrameDesc frame;
  frame.camera = camera;
  frame.view_mode = static_cast<u32>(gfx::ResolveMode::Albedo);
  CaptureChannels channels;
  channels.depth = true;
  CapturedFrame albedo;
  REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
  REQUIRE_MESSAGE(renderer.capture(frame, channels, albedo, &error), error);
  // West red, east blue; north of z = 8 m (the picture's top) the same layers darker by porosity 1
  // at full wetness: Lagarde's 0.2 of the dry albedo.
  const Mat4 inv = inverse(renderer.views()[0].view_proj);
  u32 dry[2] = {}, wet[2] = {}, wrong = 0;
  f64 dry_sum[2] = {}, wet_sum[2] = {};
  for (u32 py = 0; py < albedo.height; ++py)
    for (u32 px = 0; px < albedo.width; ++px) {
      const u32 i = py * albedo.width + px;
      if (albedo.depth[i] == 0) continue;
      // The pixel's ground point, from its depth (reversed-Z, the frame's own projection).
      const f32 ndc_x = (static_cast<f32>(px) + 0.5f) / albedo.width * 2.0f - 1.0f;
      const f32 ndc_y = 1.0f - (static_cast<f32>(py) + 0.5f) / albedo.height * 2.0f;
      const Vec4 h = inv * Vec4{ndc_x, ndc_y, albedo.depth[i], 1.0f};
      const f32 x = h.x / h.w, z = h.z / h.w + 14.0f;  // the frame's origin is the eye (0, 18, 14)
      if (std::abs(x) < 2.5f || std::abs(z - 8.0f) < 2.5f || std::abs(x) > 30 || std::abs(z) > 30)
        continue;  // the blends' cells, and the grid's edge
      const u8* c = &albedo.color[i * 4];
      const u32 layer = x < 0 ? 0 : 1;
      const u32 strong = layer == 0 ? c[0] : c[2];
      const u32 weak = layer == 0 ? c[2] : c[0];
      if (strong <= 2 * weak) ++wrong;
      if (z > 8) {
        ++wet[layer];
        wet_sum[layer] += strong;
      } else {
        ++dry[layer];
        dry_sum[layer] += strong;
      }
    }
  MESSAGE("dry " << dry[0] << "/" << dry[1] << ", wet " << wet[0] << "/" << wet[1] << ", wrong "
                 << wrong);
  REQUIRE(dry[0] > 200);
  REQUIRE(dry[1] > 200);
  REQUIRE(wet[0] > 200);
  REQUIRE(wet[1] > 200);
  CHECK(wrong == 0);
  for (u32 l = 0; l < 2; ++l)
    CHECK(wet_sum[l] / wet[l] < 0.75 * dry_sum[l] / dry[l]);
  // The reference path tracer reads the same masks: FLIP between its picture and the resolve's
  // within the reference tests' own bound for a diffuse plane under the sun (0.05).
  std::string why;
  if (reference_available(resolved, device, &why)) {
    ReferenceRenderer reference;
    REQUIRE_MESSAGE(reference.create(device, scene, renderer, {}, &error), error);
    ReferenceSettings rs;
    rs.spp = 64;
    rs.max_bounces = 1;
    rs.pixel_center = true;
    ReferenceFrame traced;
    REQUIRE_MESSAGE(reference.render(camera, rs, traced, &error), error);
    FrameDesc lit;
    lit.camera = camera;
    CapturedFrame shot;
    REQUIRE_MESSAGE(renderer.render_offscreen(lit, &error), error);
    REQUIRE_MESSAGE(renderer.capture(lit, CaptureChannels{}, shot, &error), error);
    image::Image a, b;
    a.width = b.width = rd.width;
    a.height = b.height = rd.height;
    a.channels = b.channels = 4;
    a.pixels = traced.color;
    b.pixels = shot.color;
    image::FloatImage map;
    REQUIRE(image::flip(a, b, map, image::FlipOptions{}, &error));
    const f32 flip = image::pool_mean(map);
    MESSAGE("FLIP mean, resolve against the path tracer over masked ground: " << flip);
    CHECK(flip < 0.05f);
    reference.destroy();
  } else {
    MESSAGE("no reference here: " << why);
  }
  renderer.destroy();
  scene.destroy();
  device.destroy();
}

TEST_CASE(
    "renderer: stochastic sampling validates, keeps tiled scenes' keys and carries a height mean") {
  const test::TempDir tmp("terrain_stochastic_validation");
  const std::string colour = tmp.file("colour.png");
  const std::string height = tmp.file("height.png");
  write_pixel(colour, 64, 128, 192);
  write_pixel(height, 51, 51, 51);
  auto t = ground(colour);
  t.materials->layers[0].height = height;
  std::string error;
  const u64 tiled = terrain_materials_hash(*t.materials);
  // Tiled is the default and writes nothing new: the key and the container are what they were.
  assets::MeshData mesh;
  mesh.materials.emplace_back();
  REQUIRE_MESSAGE(append_terrain_materials(t, mesh, &error), error);
  CHECK(mesh.materials[1].alpha_cutoff == 0.5f);
  t.materials->layers[0].sampling = scene::TerrainSampling::Stochastic;
  CHECK(validate_terrain_materials(*t.materials, &error));
  CHECK(terrain_materials_hash(*t.materials) != tiled);
  assets::MeshData stochastic;
  stochastic.materials.emplace_back();
  REQUIRE_MESSAGE(append_terrain_materials(t, stochastic, &error), error);
  CHECK(stochastic.materials[1].alpha_cutoff == doctest::Approx(0.2));
  // A turn is a stochastic layer's; it is bounded; and a painting is never made stochastic.
  t.materials->layers[0].rotation_deg = 190;
  CHECK_FALSE(validate_terrain_materials(*t.materials, &error));
  t.materials->layers[0].rotation_deg = 30;
  CHECK(validate_terrain_materials(*t.materials, &error));
  // The turn is shading read at upload, not a container's identity.
  const u64 turned = terrain_materials_hash(*t.materials);
  t.materials->layers[0].rotation_deg = 0;
  CHECK(terrain_materials_hash(*t.materials) == turned);
  t.materials->layers[0].projection = scene::TerrainProjection::Map;
  CHECK_FALSE(validate_terrain_materials(*t.materials, &error));
  CHECK(error.find("triplanar") != std::string::npos);
  t.materials->layers[0].projection = scene::TerrainProjection::Triplanar;
  t.materials->layers[0].sampling = scene::TerrainSampling::Tiled;
  t.materials->layers[0].rotation_deg = 30;
  CHECK_FALSE(validate_terrain_materials(*t.materials, &error));
}

TEST_CASE(
    "renderer: a stochastic layer shades the same ground in the resolve and the path tracer") {
  // R96's three readers: the resolve (with traced shadows where the device has them, so its ray
  // module is the one drawn) and the reference path tracer read one lattice; FLIP between their
  // pictures stays within the reference tests' bound for a diffuse plane under the sun.
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  const test::TempDir tmp("terrain_stochastic_reference");
  constexpr u32 k_n = 32;
  Vector<u8> colour(k_n * k_n * 4u), normal(k_n * k_n * 4u);
  for (u32 z = 0; z < k_n; ++z)
    for (u32 x = 0; x < k_n; ++x) {
      const u32 p = (z * k_n + x) * 4;
      const f64 a = 2 * std::numbers::pi * (x + 2.0 * z) / k_n;
      colour[p] = static_cast<u8>(std::lround(120 + 70 * std::sin(a)));
      colour[p + 1] = static_cast<u8>(std::lround(100 + 50 * std::cos(a)));
      colour[p + 2] = 60;
      colour[p + 3] = 255;
      // A gentle OpenGL normal map of the height 0.02 sin(a) over a 2 m repeat.
      const f64 hu = 0.02 * std::cos(a) * 2 * std::numbers::pi / 2.0;
      const f64 hv = 2 * hu;
      const f64 len = std::sqrt(hu * hu + hv * hv + 1);
      normal[p] = static_cast<u8>(std::lround((-hu / len * 0.5 + 0.5) * 255));
      normal[p + 1] = static_cast<u8>(std::lround((hv / len * 0.5 + 0.5) * 255));
      normal[p + 2] = static_cast<u8>(std::lround((1 / len * 0.5 + 0.5) * 255));
      normal[p + 3] = 255;
    }
  REQUIRE(image::write_png(tmp.file("colour.png"), k_n, k_n, 4, {colour.data(), colour.size()}) ==
          io::Status::Ok);
  REQUIRE(image::write_png(tmp.file("normal.png"), k_n, k_n, 4, {normal.data(), normal.size()}) ==
          io::Status::Ok);
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.terrain = ground(tmp.file("colour.png"));
  desc.terrain.extent = 32;
  desc.terrain.materials->layers[0].normal = tmp.file("normal.png");
  desc.terrain.materials->layers[0].tile_m = 2.0f;
  desc.terrain.materials->layers[0].sampling = scene::TerrainSampling::Stochastic;
  desc.terrain.materials->layers[0].rotation_deg = 60;
  desc.cache = false;
  desc.ddc = tmp.file("ddc");
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    settings.shadows = ShadowMode::Off;
    resolve_settings(settings, device.features(), &data, resolved);
  }
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    MESSAGE("rendering unavailable on this device");
    device.destroy();
    return;
  }
  std::string why;
  if (!reference_available(resolved, device, &why)) {
    MESSAGE("no reference here: " << why);
    device.destroy();
    return;
  }
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = 160;
  rd.height = 120;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  Camera camera;
  camera.position = WorldPos{0, 9, 12};
  camera.target = WorldPos{0, 0, 2};
  FrameDesc lit;
  lit.camera = camera;
  CapturedFrame shot;
  REQUIRE_MESSAGE(renderer.render_offscreen(lit, &error), error);
  REQUIRE_MESSAGE(renderer.capture(lit, CaptureChannels{}, shot, &error), error);
  ReferenceRenderer reference;
  REQUIRE_MESSAGE(reference.create(device, scene, renderer, {}, &error), error);
  ReferenceSettings rs;
  rs.spp = 64;
  rs.max_bounces = 1;
  rs.pixel_center = true;
  ReferenceFrame traced;
  REQUIRE_MESSAGE(reference.render(camera, rs, traced, &error), error);
  image::Image a, b;
  a.width = b.width = rd.width;
  a.height = b.height = rd.height;
  a.channels = b.channels = 4;
  a.pixels = traced.color;
  b.pixels = shot.color;
  image::FloatImage map;
  REQUIRE(image::flip(a, b, map, image::FlipOptions{}, &error));
  const f32 flip = image::pool_mean(map);
  MESSAGE("FLIP mean, resolve against the path tracer over stochastic ground: " << flip);
  CHECK(flip < 0.05f);
  reference.destroy();
  renderer.destroy();
  scene.destroy();
  device.destroy();
}

namespace {
// A tunable set for one scope and put back after it, as a test that compares two settings needs.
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

// sRGB's decode: the resolve and the path tracer both end on the display encode, so their pictures
// are compared, and averaged, as the light they stand for.
f64 linear_of(u8 code) {
  const f64 c = static_cast<f64>(code) / 255.0;
  return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

// The picture's linear RGB, each `factor` x `factor` block averaged in light: a supersampled render
// brought to the size of the 1x ones.
Vector<f64> linear_picture(const Vector<u8>& rgba, u32 width, u32 height, u32 factor) {
  const u32 w = width / factor;
  const u32 h = height / factor;
  Vector<f64> out(w * h * 3, 0.0);
  const f64 share = 1.0 / static_cast<f64>(factor * factor);
  for (u32 y = 0; y < height; ++y)
    for (u32 x = 0; x < width; ++x)
      for (u32 c = 0; c < 3; ++c)
        out[((y / factor) * w + x / factor) * 3 + c] +=
            share * linear_of(rgba[(y * width + x) * 4 + c]);
  return out;
}

f64 rmse(const Vector<f64>& a, const Vector<f64>& b) {
  f64 sum = 0.0;
  for (u32 i = 0; i < a.size(); ++i)
    sum += (a[i] - b[i]) * (a[i] - b[i]);
  return std::sqrt(sum / static_cast<f64>(a.size()));
}

f64 mean_of(const Vector<f64>& a) {
  f64 sum = 0.0;
  for (const f64 v : a)
    sum += v;
  return sum / static_cast<f64>(a.size());
}
}  // namespace

TEST_CASE(
    "renderer: normal filtering holds a grazing normal-mapped plane to its converged picture") {
  // R97's fixture (normal-filtering.md, "The plane"): flat ground carrying a fine bump map — 8
  // periods of sin x sin z in a 64-texel image tiled every 0.5 m, so a bump is 6.25 cm — at a flat
  // roughness, dark, under a low sun straight ahead, seen at the sun's own elevation so the glint
  // lies on the image. Three distances, 1, 4 and 16 m, at one grazing angle and a 20° view: the
  // pixel's footprint grows fourfold each step, from a quarter of a bump to about four. The truth
  // is the reference path tracer's (level-zero textures, 256 jittered samples a pixel: it
  // integrates the footprint, and reads no variance chain). Beside it, for the record, the resolve
  // rendered at 8x a side and box-averaged in linear light: no truth for the unfiltered path, whose
  // sub-pixels' mips still flatten bumps the footprint holds (normal-filtering.md has the table).
  // The roughness is 0.7 so that no glint clips and the pictures' light can be compared.
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  if (!device.features().texture_compression_bc) {
    MESSAGE("no BC textures: the variance chain is a built texture's");
    device.destroy();
    return;
  }
  const test::TempDir tmp("terrain_normal_filter");
  constexpr u32 k_n = 64;
  constexpr f64 k_slope = 0.35;  // the bumps' largest slope
  Vector<u8> normal(k_n * k_n * 4u);
  for (u32 z = 0; z < k_n; ++z)
    for (u32 x = 0; x < k_n; ++x) {
      const u32 p = (z * k_n + x) * 4;
      const f64 u = 2 * std::numbers::pi * (x + 0.5) / 8.0;
      const f64 v = 2 * std::numbers::pi * (z + 0.5) / 8.0;
      const f64 hu = k_slope * std::cos(u) * std::sin(v);
      const f64 hv = k_slope * std::sin(u) * std::cos(v);
      const f64 len = std::sqrt(hu * hu + hv * hv + 1);
      normal[p] = static_cast<u8>(std::lround((-hu / len * 0.5 + 0.5) * 255));
      normal[p + 1] = static_cast<u8>(std::lround((hv / len * 0.5 + 0.5) * 255));
      normal[p + 2] = static_cast<u8>(std::lround((1 / len * 0.5 + 0.5) * 255));
      normal[p + 3] = 255;
    }
  REQUIRE(image::write_png(tmp.file("normal.png"), k_n, k_n, 4, {normal.data(), normal.size()}) ==
          io::Status::Ok);
  write_pixel(tmp.file("colour.png"), 20, 20, 20);
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.terrain = ground(tmp.file("colour.png"));
  desc.terrain.extent = 256;
  scene::TerrainMaterialLayer& layer = desc.terrain.materials->layers[0];
  layer.normal = tmp.file("normal.png");
  layer.tile_m = 0.5f;
  layer.roughness_factor = 0.7f;
  desc.ddc = tmp.file("ddc");  // built textures: the variance chain is a built texture's section
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.lights = false;
  // Traced shadows only so that the frame builds the structures the path tracer traces; a flat
  // plane casts nothing on itself.
  settings.shadows = ShadowMode::RayTraced;
  settings.sun_azimuth_deg = -90.0f;  // straight ahead of a camera looking along -z
  settings.sun_elevation_deg = 12.0f;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    MESSAGE("rendering unavailable on this device");
    device.destroy();
    return;
  }
  std::string why;
  if (!reference_available(resolved, device, &why)) {
    MESSAGE("no reference here: " << why);
    device.destroy();
    return;
  }
  GpuScene filtered;
  REQUIRE_MESSAGE(filtered.create(device, data, resolved, &error), error);
  REQUIRE(filtered.normal_variance_textures() == 1);
  GpuScene unfiltered;
  {
    const ScopedTunable off("renderer.material.normal_filter", "false");
    REQUIRE_MESSAGE(unfiltered.create(device, data, resolved, &error), error);
  }
  CHECK(unfiltered.normal_variance_textures() == 0);
  CHECK(unfiltered.texture_bytes() + filtered.normal_variance_bytes() == filtered.texture_bytes());
  constexpr u32 k_w = 160;
  constexpr u32 k_h = 120;
  constexpr u32 k_super = 8;
  SceneRenderer one_f, one_u, eight_f, eight_u;
  SceneRenderer::Desc rd;
  rd.width = k_w;
  rd.height = k_h;
  REQUIRE_MESSAGE(one_f.create(device, filtered, resolved, rd, &error), error);
  REQUIRE_MESSAGE(one_u.create(device, unfiltered, resolved, rd, &error), error);
  SceneRenderer::Desc big = rd;
  big.width = k_w * k_super;
  big.height = k_h * k_super;
  REQUIRE_MESSAGE(eight_f.create(device, filtered, resolved, big, &error), error);
  REQUIRE_MESSAGE(eight_u.create(device, unfiltered, resolved, big, &error), error);
  ReferenceRenderer reference;
  REQUIRE_MESSAGE(reference.create(device, filtered, one_f, {}, &error), error);
  const auto shoot = [&](SceneRenderer& renderer, const FrameDesc& frame, CapturedFrame& shot) {
    REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
    REQUIRE_MESSAGE(renderer.capture(frame, CaptureChannels{}, shot, &error), error);
  };
  const f64 tilt = std::tan(12.0 * std::numbers::pi / 180.0);
  for (const f64 distance : {1.0, 4.0, 16.0}) {
    Camera camera;
    camera.position = WorldPos{0, distance * tilt, 0};
    camera.target = WorldPos{0, 0, -distance};
    camera.fov_y = static_cast<f32>(20.0 * std::numbers::pi / 180.0);
    camera.znear = 0.01f;
    FrameDesc frame;
    frame.camera = camera;
    CapturedFrame f1, u1, f8, u8;
    shoot(one_f, frame, f1);
    shoot(one_u, frame, u1);
    shoot(eight_f, frame, f8);
    shoot(eight_u, frame, u8);
    ReferenceSettings rs;
    rs.spp = 256;
    rs.max_bounces = 1;
    ReferenceFrame traced;
    REQUIRE_MESSAGE(reference.render(camera, rs, traced, &error), error);
    const Vector<f64> truth = linear_picture(traced.color, k_w, k_h, 1);
    const Vector<f64> lf1 = linear_picture(f1.color, k_w, k_h, 1);
    const Vector<f64> lu1 = linear_picture(u1.color, k_w, k_h, 1);
    const Vector<f64> lf8 = linear_picture(f8.color, k_w * k_super, k_h * k_super, k_super);
    const Vector<f64> lu8 = linear_picture(u8.color, k_w * k_super, k_h * k_super, k_super);
    image::Image a, b;
    a.width = b.width = k_w;
    a.height = b.height = k_h;
    a.channels = b.channels = 4;
    a.pixels = traced.color;
    b.pixels = f1.color;
    image::FloatImage map;
    REQUIRE(image::flip(a, b, map, image::FlipOptions{}, &error));
    const f32 flip_filtered = image::pool_mean(map);
    b.pixels = u1.color;
    REQUIRE(image::flip(a, b, map, image::FlipOptions{}, &error));
    const f32 flip_unfiltered = image::pool_mean(map);
    const f64 e_f1 = rmse(lf1, truth);
    const f64 e_u1 = rmse(lu1, truth);
    const f64 m_truth = mean_of(truth);
    MESSAGE("distance " << distance << " m: mean linear, traced " << mean_of(truth)
                        << ", filtered 1x " << mean_of(lf1) << ", unfiltered 1x " << mean_of(lu1)
                        << ", 8x filtered " << mean_of(lf8) << ", 8x unfiltered " << mean_of(lu8));
    MESSAGE("distance " << distance << " m: RMSE against the path tracer, filtered 1x " << e_f1
                        << ", unfiltered 1x " << e_u1 << ", 8x filtered " << rmse(lf8, truth)
                        << ", 8x unfiltered " << rmse(lu8, truth)
                        << "; against the 8x unfiltered resolve, filtered 1x " << rmse(lf1, lu8)
                        << ", unfiltered 1x " << rmse(lu1, lu8) << "; FLIP against the path "
                        << "tracer, filtered " << flip_filtered << ", unfiltered "
                        << flip_unfiltered);
    // Nearer the truth pixel by pixel at every distance, by at least a third where the bumps are
    // unresolved; nearer in the picture's light; and no worse by FLIP. (FLIP's 0.05 of the
    // reference tests is a diffuse plane's: here the path tracer's box-integrated pixel and the
    // resolve's point sample differ wherever the bumps are resolved, filtered or not.)
    CHECK(e_f1 < e_u1);
    if (distance > 1.0) CHECK(e_f1 < e_u1 * (2.0 / 3.0));
    CHECK(std::abs(mean_of(lf1) - m_truth) < std::abs(mean_of(lu1) - m_truth));
    CHECK(flip_filtered <= flip_unfiltered);
  }
  reference.destroy();
  eight_u.destroy();
  eight_f.destroy();
  one_u.destroy();
  one_f.destroy();
  unfiltered.destroy();
  filtered.destroy();
  device.destroy();
}

TEST_CASE("renderer: a layer's sand or snow response parses, packs and keeps every key") {
  const test::TempDir tmp("terrain_response_parse");
  const std::string scene = tmp.file("scene.json");
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","terrain":{"size":17,"extent":8,
    "materials":{"layers":[{"name":"litter"},
      {"name":"snow","response":"Snow","snow":{"grain_mm":1.5,"lobe":2,"glints":0.2,"thickness":0.9}},
      {"name":"beach","response":"Sand","sand":{"kind":"Beach","wet_darkening":0.5}},
      {"name":"erg","response":"Sand"}]}}})") == io::Status::Ok);
  SceneDesc d;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(scene, d, error), error);
  REQUIRE(d.terrain.materials.has_value());
  const auto& layers = d.terrain.materials->layers;
  CHECK(layers[0].response == scene::TerrainResponse::Default);
  CHECK(layers[1].response == scene::TerrainResponse::Snow);
  CHECK(layers[1].snow->grain_mm == 1.5f);
  CHECK(layers[2].sand->kind == scene::TerrainSandKind::Beach);
  CHECK_FALSE(layers[3].sand.has_value());
  CHECK(terrain_materials_wind_sand(*d.terrain.materials));
  // Packed into the record's words: a default layer writes none of them and sets no bit, so a
  // palette without responses packs the table it always packed.
  const auto pack = [](const scene::TerrainMaterialLayer& l) {
    gfx::ResolveMaterial m;
    m.emissive = Vec4{0, 0, 0, 1};
    gfx::set_terrain_layer(m, terrain_layer_response(l));
    return m;
  };
  const gfx::ResolveMaterial plain = pack(layers[0]);
  CHECK(plain.flags == 0u);
  CHECK(plain.emissive.x == 0.0f);
  CHECK(plain.emissive.y == 0.0f);
  CHECK(plain.emissive.z == 0.0f);
  CHECK(plain.emissive.w == 1.0f);
  CHECK(plain.occlusion_strength == 1.0f);
  const gfx::ResolveMaterial snow = pack(layers[1]);
  CHECK(snow.flags == gfx::k_material_terrain_snow);
  CHECK(snow.emissive.x == 0.2f);
  CHECK(snow.emissive.y == 1.5f);
  CHECK(snow.emissive.z == 2.0f);
  CHECK(snow.emissive.w == 1.0f);
  CHECK(snow.occlusion_strength == 0.9f);
  const gfx::ResolveMaterial beach = pack(layers[2]);
  CHECK(beach.flags == (gfx::k_material_terrain_sand | gfx::k_material_terrain_beach));
  CHECK(beach.emissive.x == 0.15f);  // the sand block's default glints
  CHECK(beach.emissive.y == 0.5f);
  const gfx::ResolveMaterial erg = pack(layers[3]);
  CHECK(erg.flags == gfx::k_material_terrain_sand);
  // The response is shading read at upload: no scene's container key moves with it.
  scene::TerrainMaterials bare = *d.terrain.materials;
  const u64 key = terrain_materials_hash(bare);
  for (auto& l : bare.layers) {
    l.response = scene::TerrainResponse::Default;
    l.sand.reset();
    l.snow.reset();
  }
  CHECK(terrain_materials_hash(bare) == key);
  CHECK_FALSE(terrain_materials_wind_sand(bare));
  // Refusals, each a sentence: a block beside another response, and numbers out of their ranges.
  scene::TerrainMaterials m = *d.terrain.materials;
  m.layers[0].snow = scene::TerrainSnow{};
  CHECK_FALSE(validate_terrain_materials(m, &error));
  CHECK(error.find("snow block") != std::string::npos);
  m = *d.terrain.materials;
  m.layers[1].snow->grain_mm = 6;
  CHECK_FALSE(validate_terrain_materials(m, &error));
  m.layers[1].snow->grain_mm = 1;
  m.layers[1].snow->lobe = 0.5f;
  CHECK_FALSE(validate_terrain_materials(m, &error));
  m.layers[1].snow->lobe = 1;
  CHECK(validate_terrain_materials(m, &error));
  m.layers[2].sand->wet_darkening = 1.5f;
  CHECK_FALSE(validate_terrain_materials(m, &error));
  // The sand's detail block and a palette: alternatives, unless the palette has wind sand.
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","terrain":{
    "materials":{"layers":[{"response":"Sand","sand":{"kind":"Beach"}}]},"detail":{}}})") ==
          io::Status::Ok);
  CHECK_FALSE(read_scene_file(scene, d, error));
  CHECK(error.find("alternative surface-detail") != std::string::npos);
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","terrain":{
    "materials":{"layers":[{"response":"Sand"}]},"detail":{}}})") == io::Status::Ok);
  CHECK_MESSAGE(read_scene_file(scene, d, error), error);
}

TEST_CASE(
    "renderer: a snow layer whitens by its grain, a beach darkens wet, a default is its bytes") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  const test::TempDir tmp("terrain_response_gpu");
  // West: layer 0, white; east: layer 1, blue; north of z = 8 m both wet (the probe's masks).
  const auto shoot = [&](scene::TerrainResponse west, scene::TerrainResponse east,
                         CapturedFrame& out, Mat4& inv) {
    SceneDesc desc;
    desc.meshes.push_back("");
    desc.terrain.enabled = true;
    desc.terrain.size = 17;
    desc.terrain.extent = 32;
    desc.terrain.provider = "mask_probe";
    desc.terrain.materials.emplace();
    desc.terrain.materials->layer_budget = 2;
    for (const auto& [name, tint, response] :
         {std::tuple{"west", Vec3{1.0f, 1.0f, 1.0f}, west},
          std::tuple{"east", Vec3{0.05f, 0.05f, 0.7f}, east}}) {
      scene::TerrainMaterialLayer l;
      l.name = name;
      l.tint = tint;
      l.porosity = 1.0f;
      l.response = response;
      if (response == scene::TerrainResponse::Sand) {
        l.sand.emplace();
        l.sand->kind = scene::TerrainSandKind::Beach;
      }
      desc.terrain.materials->layers.push_back(l);
    }
    desc.terrain.masks.emplace();
    desc.cache = false;
    desc.ddc = tmp.file("ddc");
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    RenderSettings settings;
    settings.shadows = ShadowMode::Off;
    ResolvedSettings resolved;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) return false;
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = 160;
    rd.height = 120;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    FrameDesc frame;
    frame.camera.position = WorldPos{0, 18, 14};
    frame.camera.target = WorldPos{0, 0, 2};
    frame.view_mode = static_cast<u32>(gfx::ResolveMode::Albedo);
    CaptureChannels channels;
    channels.depth = true;
    REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
    REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
    inv = inverse(renderer.views()[0].view_proj);
    renderer.destroy();
    scene.destroy();
    return true;
  };
  CapturedFrame plain, snow, beach;
  Mat4 inv;
  if (!shoot(scene::TerrainResponse::Default, scene::TerrainResponse::Default, plain, inv)) {
    MESSAGE("rendering unavailable on this device");
    device.destroy();
    return;
  }
  REQUIRE(shoot(scene::TerrainResponse::Snow, scene::TerrainResponse::Default, snow, inv));
  REQUIRE(shoot(scene::TerrainResponse::Snow, scene::TerrainResponse::Sand, beach, inv));
  const auto decode = [](f64 byte) {
    const f64 c = byte / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
  };
  u32 east_changed = 0, east = 0, snow_dry = 0, beach_dry = 0, beach_wet = 0;
  f64 snow_sum[3] = {}, plain_wet = 0, beach_dry_sum = 0, beach_wet_sum = 0;
  for (u32 py = 0; py < plain.height; ++py)
    for (u32 px = 0; px < plain.width; ++px) {
      const u32 i = py * plain.width + px;
      if (plain.depth[i] == 0) continue;
      const f32 ndc_x = (static_cast<f32>(px) + 0.5f) / plain.width * 2.0f - 1.0f;
      const f32 ndc_y = 1.0f - (static_cast<f32>(py) + 0.5f) / plain.height * 2.0f;
      const Vec4 h = inv * Vec4{ndc_x, ndc_y, plain.depth[i], 1.0f};
      const f32 x = h.x / h.w, z = h.z / h.w + 14.0f;
      if (std::abs(x) < 2.5f || std::abs(z - 8.0f) < 2.5f || std::abs(x) > 30 || std::abs(z) > 30)
        continue;
      if (x > 0) {
        // A layer without a response draws its bytes beside a snow layer.
        ++east;
        if (std::memcmp(&plain.color[i * 4], &snow.color[i * 4], 4) != 0) ++east_changed;
        const f64 b = decode(beach.color[i * 4 + 2]);
        if (z > 8) {
          ++beach_wet;
          beach_wet_sum += b;
          plain_wet += decode(plain.color[i * 4 + 2]);
        } else {
          ++beach_dry;
          beach_dry_sum += b;
        }
      } else if (z < 8) {
        ++snow_dry;
        for (u32 c = 0; c < 3; ++c)
          snow_sum[c] += decode(snow.color[i * 4 + c]);
      }
    }
  REQUIRE(east > 200);
  REQUIRE(snow_dry > 200);
  REQUIRE(beach_dry > 200);
  REQUIRE(beach_wet > 200);
  CHECK(east_changed == 0);
  // Kokhanovsky's albedo at the default 0.25 mm grain: 0.9765, 0.9856, 0.9958 (the page's table),
  // within the dither's code step.
  const f64 want[3] = {0.9765, 0.9856, 0.9958};
  for (u32 c = 0; c < 3; ++c)
    CHECK(std::abs(snow_sum[c] / snow_dry - want[c]) < 0.006);
  CHECK(snow_sum[2] > snow_sum[0]);
  // The beach, saturated, keeps Lekner and Dorf's 0.735 of its blue (0.7) where porosity 1 kept
  // Lagarde's 0.2.
  const f64 ratio = (beach_wet_sum / beach_wet) / (beach_dry_sum / beach_dry);
  MESSAGE("beach wet/dry " << ratio << ", plain wet " << plain_wet / beach_wet);
  CHECK(std::abs(ratio - 0.4909 / (1.0 - 0.4744 * 0.7)) < 0.02);
  CHECK(plain_wet / beach_wet < 0.2);
  device.destroy();
}

namespace {
// A 2 m quad of the y = 0.02 plane over x, z in [0, 2], its UVs (x / 2, z / 2) — the ground's own
// mapping at a 2 m repeat — and one material whose normal map is `normal-<name>.png` beside it;
// written as `quad-<name>.gltf` and `.bin` in `dir`.
bool write_mapped_quad(const std::filesystem::path& dir, const std::string& name) {
  std::vector<u8> bin;
  auto put = [&](f32 v) {
    u32 bits = 0;
    std::memcpy(&bits, &v, 4);
    for (u32 i = 0; i < 4; ++i)
      bin.push_back(static_cast<u8>((bits >> (8 * i)) & 0xffu));
  };
  for (const f32 v : {0.f, .02f, 0.f, 2.f, .02f, 0.f, 2.f, .02f, 2.f, 0.f, .02f, 2.f})
    put(v);
  for (u32 i = 0; i < 4; ++i) {
    put(0.f);
    put(1.f);
    put(0.f);
  }
  for (const f32 v : {0.f, 0.f, 1.f, 0.f, 1.f, 1.f, 0.f, 1.f})
    put(v);
  for (const u16 i : {u16{0}, u16{3}, u16{2}, u16{0}, u16{2}, u16{1}}) {
    bin.push_back(static_cast<u8>(i & 0xff));
    bin.push_back(static_cast<u8>(i >> 8));
  }
  {
    std::ofstream out(dir / ("quad-" + name + ".bin"), std::ios::binary);
    out.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
    if (!out.good()) return false;
  }
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,"
      "\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.5,0.5,0.5,1],"
      "\"metallicFactor\":0,\"roughnessFactor\":0.8},\"normalTexture\":{\"index\":0}}],"
      "\"textures\":[{\"source\":0}],\"images\":[{\"uri\":\"normal-" +
      name +
      ".png\"}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\","
      "\"min\":[0,0.02,0],\"max\":[2,0.02,2]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":32},"
      "{\"buffer\":0,\"byteOffset\":128,\"byteLength\":12}],"
      "\"buffers\":[{\"uri\":\"quad-" +
      name + ".bin\",\"byteLength\":140}]}";
  std::ofstream out(dir / ("quad-" + name + ".gltf"), std::ios::binary);
  out.write(json.data(), static_cast<std::streamsize>(json.size()));
  return out.good();
}
}  // namespace

// **One normal map lights the same flank on a mesh and on the ground** (R202; gfx.md, "The
// author's tangent frame"; docs/experiments/tangent-space-convention.md). The ground's layer and a
// mesh quad lying on it read one constant map leaning the normal 45 degrees towards +Y of the
// image — up the image, against v, which on both surfaces runs along +z — so a correct reading
// leans both towards -z: under a low sun from -z the map makes both brighter than the same map
// with its green turned over. The mesh draws through the frame the resolve derives from its UVs,
// the ground through its projection's fixed frame; before R202 both read the map the other way up.
TEST_CASE("renderer: one normal map lights the same flank on a mesh and on the ground") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  const test::TempDir tmp("terrain_mesh_same_relief");
  write_pixel(tmp.file("colour.png"), 128, 128, 128);
  f64 mean[2][2] = {};  // [green up, green turned over][the quad, the ground]
  u32 count[2][2] = {};
  for (u32 flip = 0; flip < 2; ++flip) {
    const std::string name = flip == 0 ? "up" : "down";
    const std::filesystem::path dir = std::filesystem::path(tmp.file("colour.png")).parent_path();
    const u8 lean[4] = {128, static_cast<u8>(flip == 0 ? 218 : 37), 218, 255};
    Vector<u8> map;
    for (u32 i = 0; i < 4 * 4 * 4; ++i)
      map.push_back(lean[i % 4]);
    REQUIRE(image::write_png(tmp.file("normal-" + name + ".png"), 4, 4, 4,
                             {map.data(), map.size()}) == io::Status::Ok);
    REQUIRE(write_mapped_quad(dir, name));
    SceneDesc desc;
    desc.meshes.push_back(tmp.file("quad-" + name + ".gltf"));
    desc.terrain = ground(tmp.file("colour.png"));
    desc.terrain.materials->layers[0].normal = tmp.file("normal-" + name + ".png");
    desc.terrain.materials->layers[0].tile_m = 2.0f;
    desc.terrain.materials->layers[0].roughness_factor = 0.8f;
    desc.cache = false;
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    RenderSettings settings;
    settings.lights = false;
    settings.shadows = ShadowMode::Off;
    settings.sun_azimuth_deg = -90.0f;  // towards -z
    settings.sun_elevation_deg = 20.0f;
    ResolvedSettings resolved;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      MESSAGE("rendering unavailable on this device");
      device.destroy();
      return;
    }
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = 160;
    rd.height = 120;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    FrameDesc frame;
    frame.camera.position = WorldPos{1, 4, 2};
    frame.camera.target = WorldPos{1, 0, 1};
    CapturedFrame shot;
    REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
    CaptureChannels channels;
    channels.color = true;
    channels.ids = true;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, shot, &error), error);
    // The quad is under the picture's centre; every other covered pixel is the ground.
    const u32 centre = ((shot.height / 2) * shot.width + shot.width / 2) * k_id_words;
    for (u32 p = 0; p < shot.width * shot.height; ++p) {
      const u32 w = p * k_id_words;
      if (shot.ids[w] == k_no_id) continue;
      bool quad = true;
      for (u32 i = 0; i < k_id_words; ++i)
        quad = quad && shot.ids[w + i] == shot.ids[centre + i];
      const u32 s = quad ? 0u : 1u;
      mean[flip][s] +=
          static_cast<f64>(shot.color[p * 4]) + shot.color[p * 4 + 1] + shot.color[p * 4 + 2];
      ++count[flip][s];
    }
    renderer.destroy();
    scene.destroy();
  }
  for (u32 flip = 0; flip < 2; ++flip)
    for (u32 s = 0; s < 2; ++s) {
      REQUIRE(count[flip][s] > 1000);
      mean[flip][s] /= 3.0 * count[flip][s];
    }
  MESSAGE("the map leaning up the image against turned over, under a sun from -z: the quad "
          << mean[0][0] << " against " << mean[1][0] << ", the ground " << mean[0][1] << " against "
          << mean[1][1] << " (mean code)");
  // Up the image is -z on both, which faces the sun: both surfaces brighter with the map as made.
  CHECK(mean[0][0] > mean[1][0] + 5.0);
  CHECK(mean[0][1] > mean[1][1] + 5.0);
  device.destroy();
}

namespace {
// A test ground with walls facing all four ways: a square mesa 2 m high over |x|, |z| <= 1 m,
// standing on a flat floor. On the 33-point grid over 16 m (half-metre cells) each wall rises over
// one cell, 76 degrees, so its texture comes from the side projection of its own plane.
f32 mesa_height(const void*, f32 x, f32 z) noexcept {
  return std::fabs(x) <= 1.0f && std::fabs(z) <= 1.0f ? 2.0f : 0.0f;
}
constexpr scene_gen::GroundOps k_mesa_ops{.height = &mesa_height};
bool mesa_make(const scene::Terrain&, const scene_gen::Context&, scene_gen::GroundProvider& out,
               std::string*) {
  out = scene_gen::GroundProvider(&k_mesa_ops, nullptr);
  return true;
}
constexpr scene_gen::GroundProviderDesc k_mesa_provider{
    .name = "mesa_probe", .make = &mesa_make, .flags = 0};
const scene_gen::Registrar k_mesa_registrar{k_mesa_provider};
}  // namespace

// **The side projections read the map the same way** (R202;
// docs/experiments/tangent-space-convention.md, "The known relief"): a wall facing +x takes the
// projection over (z, y) and one
// facing +z the projection over (x, y), each with its tangent along +u and its bitangent -dP/dv,
// which is -y, whichever way the wall faces. One constant map leaning the normal 45 degrees up the
// image therefore leans every wall's normal down, so under a sun overhead every wall is darker with
// the map as made than with its green turned over; before R202 the sides' bitangent was +y and
// every wall was brighter. The tangent is held the same way: a second map leaning along +u leans
// the ±x walls' normals to +z and the ±z walls' to +x, which a sun from +z and one from +x see, so
// a tangent turned over on the walls facing -x or -z fails. Each wall's pixels are told by the
// surface normal, the mean of the two pictures' normals (the two leans cancel). Drawn with the
// layer's plain sampling and with its stochastic sampling under a turn of up to 60 degrees.
TEST_CASE("renderer: one normal map lights the ground's four walls through their own projections") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  const test::TempDir tmp("terrain_wall_relief");
  write_pixel(tmp.file("colour.png"), 128, 128, 128);
  // Two pairs of constant maps: leaning 45 degrees up the image (green) and turned over, and
  // leaning 45 degrees along +u (red) and turned over.
  const char* const map_names[4] = {"normal-up.png", "normal-down.png", "normal-right.png",
                                    "normal-left.png"};
  const u8 leans[4][4] = {
      {128, 218, 218, 255}, {128, 37, 218, 255}, {218, 128, 218, 255}, {37, 128, 218, 255}};
  for (u32 m = 0; m < 4; ++m) {
    Vector<u8> map;
    for (u32 i = 0; i < 4 * 4 * 4; ++i)
      map.push_back(leans[m][i % 4]);
    REQUIRE(image::write_png(tmp.file(map_names[m]), 4, 4, 4, {map.data(), map.size()}) ==
            io::Status::Ok);
  }
  const char* const wall_names[4] = {"+x", "-x", "+z", "-z"};
  for (u32 stochastic = 0; stochastic < 2; ++stochastic) {
    const auto shoot = [&](u32 map, f32 azimuth_deg, f32 elevation_deg, CapturedFrame& shot) {
      SceneDesc desc;
      desc.meshes.push_back("");
      desc.terrain = ground(tmp.file("colour.png"));
      desc.terrain.provider = "mesa_probe";
      desc.terrain.size = 33;
      scene::TerrainMaterialLayer& layer = desc.terrain.materials->layers[0];
      layer.normal = tmp.file(map_names[map]);
      layer.tile_m = 2.0f;
      layer.roughness_factor = 0.8f;
      if (stochastic != 0) {
        layer.sampling = scene::TerrainSampling::Stochastic;
        layer.rotation_deg = 60;
      }
      desc.cache = false;
      SceneData data;
      REQUIRE_MESSAGE(load_scene(desc, data, error), error);
      RenderSettings settings;
      settings.lights = false;
      settings.shadows = ShadowMode::Off;
      settings.sun_azimuth_deg = azimuth_deg;
      settings.sun_elevation_deg = elevation_deg;
      ResolvedSettings resolved;
      resolve_settings(settings, device.features(), &data, resolved);
      if (check_availability(resolved, device.features()) != RenderAvailability::Ok) return false;
      GpuScene scene;
      REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
      SceneRenderer renderer;
      SceneRenderer::Desc rd;
      rd.width = 160;
      rd.height = 160;
      REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
      FrameDesc frame;
      frame.camera.position = WorldPos{0.01, 6, 0.02};
      frame.camera.target = WorldPos{0, 0, 0};
      REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
      CaptureChannels channels;
      channels.color = true;
      channels.normals = true;
      REQUIRE_MESSAGE(renderer.capture(frame, channels, shot, &error), error);
      renderer.destroy();
      scene.destroy();
      return true;
    };
    // Each wall's pixels are told by the mean of a pair's normals (the two leans cancel); the
    // result is each wall's mean code in either picture.
    const auto walls = [&](const CapturedFrame& a, const CapturedFrame& b, f64(&mean)[2][4],
                           u32(&count)[4]) {
      REQUIRE(a.normals.size() == b.normals.size());
      for (u32 p = 0; p < a.width * a.height; ++p) {
        f64 n[3];
        for (u32 c = 0; c < 3; ++c)
          n[c] = (a.normals[p * 3 + c] + b.normals[p * 3 + c]) / 255.0 - 1.0;
        const f64 len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (len < 0.1) continue;
        const f64 x = n[0] / len;
        const f64 z = n[2] / len;
        i32 wall = -1;
        if (x > 0.8) wall = 0;
        if (x < -0.8) wall = 1;
        if (z > 0.8) wall = 2;
        if (z < -0.8) wall = 3;
        if (wall < 0) continue;
        ++count[wall];
        for (u32 f = 0; f < 2; ++f) {
          const CapturedFrame& s = f == 0 ? a : b;
          mean[f][wall] +=
              (static_cast<f64>(s.color[p * 4]) + s.color[p * 4 + 1] + s.color[p * 4 + 2]) / 3.0;
        }
      }
      for (u32 w = 0; w < 4; ++w) {
        REQUIRE_MESSAGE(count[w] > 100, std::string(wall_names[w])
                                            << " wall: " << count[w] << " pixels");
        mean[0][w] /= count[w];
        mean[1][w] /= count[w];
      }
    };
    const std::string mode = stochastic != 0 ? "stochastic" : "plain";
    // The bitangent: under a sun overhead (no wall faces it more than another) the green as made
    // leans every wall's normal down, -y, and every wall is darker than with it turned over.
    CapturedFrame up, down;
    if (!shoot(0, -90.0f, 89.0f, up)) {
      MESSAGE("rendering unavailable on this device");
      device.destroy();
      return;
    }
    REQUIRE(shoot(1, -90.0f, 89.0f, down));
    f64 mean[2][4] = {};  // [as made, turned over][+x, -x, +z, -z]
    u32 count[4] = {};
    walls(up, down, mean, count);
    for (u32 w = 0; w < 4; ++w) {
      MESSAGE(mode << " sampling, the " << std::string(wall_names[w]) << " wall (" << count[w]
                   << " pixels): the map as made " << mean[0][w] << ", turned over " << mean[1][w]
                   << " (mean code)");
      // Up the image is -y on every wall: the map as made leans it away from the sun overhead.
      CHECK_MESSAGE(mean[0][w] + 5.0 < mean[1][w], std::string(wall_names[w]) << " wall");
    }
    // The tangent: a side projection's u is world z on the walls facing +x and -x and world x on
    // those facing +z and -z, on both signs, so the red as made leans the ±x walls' normals to +z
    // and the ±z walls' to +x. Under a sun 45 degrees up from +z (azimuth 90) the ±x walls are
    // brighter as made than with the red turned over, and under one from +x (azimuth 0) the ±z
    // walls are; a tangent turned over on the -x or -z wall reads the other way there.
    for (u32 pair = 0; pair < 2; ++pair) {
      const f32 azimuth = pair == 0 ? 90.0f : 0.0f;
      CapturedFrame right, left;
      REQUIRE(shoot(2, azimuth, 45.0f, right));
      REQUIRE(shoot(3, azimuth, 45.0f, left));
      f64 lit[2][4] = {};
      u32 lit_count[4] = {};
      walls(right, left, lit, lit_count);
      for (u32 w = pair == 0 ? 0u : 2u; w < (pair == 0 ? 2u : 4u); ++w) {
        MESSAGE(mode << " sampling, the " << std::string(wall_names[w]) << " wall (" << lit_count[w]
                     << " pixels) under a sun from " << (pair == 0 ? "+z" : "+x")
                     << ": the map leaning along +u " << lit[0][w] << ", turned over " << lit[1][w]
                     << " (mean code)");
        CHECK_MESSAGE(lit[0][w] > lit[1][w] + 5.0, std::string(wall_names[w]) << " wall, +u");
      }
    }
  }
  device.destroy();
}
