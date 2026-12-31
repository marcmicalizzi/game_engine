// Puddles (roadmap W409; docs/subsystems/terrain.md, "Standing water").
//
// With no device: the hollows of a lattice of heights and the level the water stands at in each,
// worked by hand — a cambered street with water along its kerbs and none on its crown, a gully that
// drains one of them, a dip that fills and one that spills, a pit too deep for a film — then the
// same map from the same heights whatever way they are walked, the buffer read back through the
// lookup a pixel uses, the numbers a scene may not state, and a scene that states none, which gives
// no pipeline a constant and its ground no question.
//
// On a device: the street drawn, its crown's bytes unmoved, and the mirror rays its puddles add
// counted by the word that counts every surface's.
#include "test_device.h"

#include <domain/gfx/standing_water.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/standing_water.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// **A street**: seven metres across, falling 2 percent from its crown (x = 0, 70 mm) to a kerb at
// each side (0), between verges 120 mm up, and closed by the same verge at |z| = 6 m. Heights and
// nothing else: no road, lane or generator is named, as nothing in the finder names one.
f32 street_height_mm(i64 x_mm, i64 z_mm) noexcept {
  const i64 ax = x_mm < 0 ? -x_mm : x_mm, az = z_mm < 0 ? -z_mm : z_mm;
  if (ax > 3500 || az > 6000) return 0.12f;
  return static_cast<f32>(static_cast<f64>(3500 - ax) * 0.02 / 1000.0);
}

// The same as a ground provider, which counts what it is asked.
std::atomic<u64> g_street_asked{0};
f32 street_height(const void*, f32 x, f32 z) noexcept {
  return street_height_mm(scene_gen::nearest_mm(static_cast<f64>(x)),
                          scene_gen::nearest_mm(static_cast<f64>(z)));
}
f32 street_at_mm(const void*, f64, i64 x_mm, i64 z_mm) noexcept {
  g_street_asked.fetch_add(1, std::memory_order_relaxed);
  return street_height_mm(x_mm, z_mm);
}
f32 street_surface_mm(const void*, i64 x_mm, i64 z_mm) noexcept {
  return street_height_mm(x_mm, z_mm);
}
constexpr scene_gen::GroundOps k_street_ops{.destroy = nullptr,
                                            .height = &street_height,
                                            .floor = nullptr,
                                            .grid = nullptr,
                                            .evaluate = nullptr,
                                            .travel_m = nullptr,
                                            .wind = nullptr,
                                            .transport = nullptr,
                                            .make_rings = nullptr,
                                            .open_tiles = nullptr,
                                            .record = nullptr,
                                            .height_mm = &street_at_mm,
                                            .surface_mm = &street_surface_mm,
                                            .floor_mm = &street_surface_mm,
                                            .tile_source = nullptr,
                                            .masks = nullptr};
bool street_make(const scene::Terrain&, const scene_gen::Context&, scene_gen::GroundProvider& out,
                 std::string*) {
  out = scene_gen::GroundProvider(&k_street_ops, nullptr);
  return true;
}
constexpr scene_gen::GroundProviderDesc k_street_provider{
    .name = "puddle_street", .make = &street_make, .flags = 0};
const scene_gen::Registrar k_street_registrar{k_street_provider};

struct Lattice {
  StandingWaterGrid grid;
  Vector<f32> heights;
  u32 at(i64 i, i64 j) const {
    return static_cast<u32>((j - grid.j0) * grid.nx + (i - grid.i0));
  }
};
template <class F>
Lattice lattice(i64 i0, i64 j0, u32 nx, u32 nz, F&& height) {
  Lattice out;
  out.grid = StandingWaterGrid{i0, j0, nx, nz, 100};
  for (u32 b = 0; b < nz; ++b)
    for (u32 a = 0; a < nx; ++a)
      out.heights.push_back(height(i0 + a, j0 + b));
  return out;
}
StandingWaterField found(const Lattice& l, f32 amount_mm, const Vector<u8>& drains = {}) {
  StandingWaterField out;
  std::string error;
  REQUIRE_MESSAGE(
      find_standing_water(l.grid, std::span<const f32>(l.heights.data(), l.heights.size()),
                          std::span<const u8>(drains.data(), drains.size()), amount_mm, out, &error),
      error);
  REQUIRE(out.depth.size() == l.heights.size());
  return out;
}

TerrainDesc street_terrain(const std::string& colour) {
  TerrainDesc d;
  d.enabled = true;
  d.provider = "puddle_street";
  d.size = 161;  // a vertex every tenth of a metre
  d.extent = 8;
  d.materials.emplace();
  scene::TerrainMaterialLayer layer;
  layer.name = "asphalt";
  layer.base_color = colour;
  layer.projection = scene::TerrainProjection::Map;
  d.materials->layers.push_back(layer);
  return d;
}
scene::TerrainStandingWater five_millimetres() {
  scene::TerrainStandingWater w;
  w.amount_mm = 5.0f;
  w.half_m = 7.0f;
  w.cell_mm = 100;
  return w;
}

u32 constant_of(const gfx::Specialization& spec, u32 id) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return spec.values[i];
  return ~0u;  // not given
}

}  // namespace

TEST_CASE("standing water: a cambered street holds it along its kerbs and none on its crown") {
  const Lattice street = lattice(-40, -65, 81, 131, [](i64 i, i64 j) {
    return street_height_mm(i * 100, j * 100);
  });
  const StandingWaterField field = found(street, 5.0f);
  // One hollow, since the verge stands over the crown. A row of it is 71 points, so 5 mm of rain is
  // 3,550 tenths of a millimetre over the row; the 13 lowest points of each side stand 0 to 24 mm
  // up, 3,120 in all, and (3,550 + 3,120) / 26 is a level of 256: 25.6 mm at the kerb.
  CHECK(field.hollows == 1u);
  CHECK(field.spilled == 0u);
  CHECK(field.left_to_bodies == 0u);
  CHECK(field.deepest == 256);
  CHECK(field.wet_points == 26u * 121u);
  for (i64 j = -60; j <= 60; ++j) {
    for (const i64 side : {i64{-1}, i64{1}}) {
      CHECK(field.depth[street.at(35 * side, j)] == 256);
      CHECK(field.depth[street.at(23 * side, j)] == 16);   // the last wet point, 2.3 m out
      CHECK(field.depth[street.at(22 * side, j)] == -4);   // the first dry one, and by how much
      CHECK(field.depth[street.at(36 * side, j)] == -944);  // the verge beside it
    }
    // The crown and two metres either side of it: no water, and none near.
    for (i64 i = -21; i <= 21; ++i)
      CHECK(field.depth[street.at(i, j)] == gfx::k_standing_water_dry);
  }
}

TEST_CASE("standing water: a gully drains its own side of the street and not the other") {
  const Lattice street = lattice(-40, -65, 81, 131, [](i64 i, i64 j) {
    return street_height_mm(i * 100, j * 100);
  });
  Vector<u8> drains;
  drains.assign(street.heights.size(), u8{0});
  drains[street.at(35, 0)] = 1;
  const StandingWaterField field = found(street, 5.0f, drains);
  // The east side runs down to the gully. The west has the crown for its way out: 35 points a row,
  // 1,750 tenths, and (1,750 + 1,560) / 13 is a level of 254.
  CHECK(field.hollows == 1u);
  CHECK(field.deepest == 254);
  CHECK(field.wet_points == 13u * 121u);
  for (i64 j = -60; j <= 60; ++j) {
    CHECK(field.depth[street.at(-35, j)] == 254);
    for (i64 i = -21; i <= 40; ++i)
      CHECK(field.depth[street.at(i, j)] == gfx::k_standing_water_dry);
  }
}

TEST_CASE("standing water: a dip fills by what fell on it, spills past its rim, and is no pond") {
  // One point a centimetre under level ground.
  const Lattice dip =
      lattice(0, 0, 5, 5, [](i64 i, i64 j) { return i == 2 && j == 2 ? -0.01f : 0.0f; });
  const StandingWaterField filled = found(dip, 5.0f);
  CHECK(filled.hollows == 1u);
  CHECK(filled.spilled == 0u);
  CHECK(filled.depth[dip.at(2, 2)] == 50);
  CHECK(filled.depth[dip.at(1, 2)] == -50);
  CHECK(filled.depth[dip.at(0, 2)] == gfx::k_standing_water_dry);
  const StandingWaterField spilled = found(dip, 20.0f);
  CHECK(spilled.spilled == 1u);
  CHECK(spilled.depth[dip.at(2, 2)] == 100);  // to the rim and no higher
  CHECK(spilled.depth[dip.at(1, 1)] == -1);   // dry, though level with it

  // Five metres square, 50 mm down with a pit 300 mm down in it: 60 mm of rain fills the pit past
  // what a film stands for, so the hollow is left dry and said to be; 5 mm stands in the pit, 1,250
  // tenths over one point, and is left too; one part in fifty of that is a puddle.
  const Lattice pit = lattice(-3, -3, 7, 7, [](i64 i, i64 j) {
    if (i == 0 && j == 0) return -0.3f;
    return i > -3 && i < 3 && j > -3 && j < 3 ? -0.05f : 0.0f;
  });
  for (const f32 amount : {60.0f, 5.0f}) {
    CAPTURE(amount);
    const StandingWaterField left = found(pit, amount);
    CHECK(left.hollows == 0u);
    CHECK(left.left_to_bodies == 1u);
    CHECK(left.wet_points == 0u);
    StandingWaterUpload none;
    pack_standing_water(left, none);
    CHECK(none.words.empty());  // so the terrain's record names no buffer
    CHECK(none.left_to_bodies == 1u);
  }
  const StandingWaterField little = found(pit, 0.1f);
  CHECK(little.hollows == 1u);
  CHECK(little.depth[pit.at(0, 0)] == 25);
  // Level ground, and ground that falls one way, hold nothing at any amount.
  CHECK(found(lattice(0, 0, 9, 9, [](i64, i64) { return 1.0f; }), 100.0f).wet_points == 0u);
  CHECK(found(lattice(0, 0, 9, 9, [](i64 i, i64) { return static_cast<f32>(i) * 0.01f; }), 100.0f)
            .wet_points == 0u);
}

TEST_CASE("standing water: rough ground's map is level, holds no more than fell, and has no order") {
  const auto rough = [](i64 i, i64 j) {
    u64 h = static_cast<u64>(i) * 0x9e3779b97f4a7c15ull ^ static_cast<u64>(j) * 0xbf58476d1ce4e5b9ull;
    h = (h ^ (h >> 30u)) * 0x94d049bb133111ebull;
    return static_cast<f32>(static_cast<f64>((h >> 40u) % 400u) * 1e-4);
  };
  constexpr u32 side = 97;
  const Lattice l = lattice(-50, 13, side, side, rough);
  const StandingWaterField field = found(l, 3.0f);
  CHECK(field.hollows > 20u);
  i64 held = 0;
  u32 broken = 0;
  const auto units = [&](u32 p) {
    return static_cast<i32>(std::floor(static_cast<f64>(l.heights[p]) * 10000.0 + 0.5));
  };
  for (u32 z = 0; z < side; ++z)
    for (u32 x = 0; x < side; ++x) {
      const u32 p = z * side + x;
      const i32 depth = field.depth[p];
      if (depth <= 0) continue;
      held += depth;
      REQUIRE(x > 0);
      REQUIRE(z > 0);
      REQUIRE(x + 1 < side);
      REQUIRE(z + 1 < side);
      for (const i64 dz : {-1, 0, 1})
        for (const i64 dx : {-1, 0, 1}) {
          const u32 q = static_cast<u32>(static_cast<i64>(p) + dz * side + dx);
          // Beside water: the same level where it is wet, and ground no lower where it is not.
          if (field.depth[q] > 0 ? field.depth[q] + units(q) != depth + units(p)
                                 : (units(q) < depth + units(p) ||
                                    field.depth[q] == gfx::k_standing_water_dry))
            ++broken;
        }
    }
  CHECK(broken == 0u);
  CHECK(held > 0);
  CHECK(held <= i64{30} * side * side);
  // The same heights walked by columns: the same map, turned.
  const Lattice turned = lattice(13, -50, side, side, [&](i64 i, i64 j) { return rough(j, i); });
  const StandingWaterField other = found(turned, 3.0f);
  CHECK(other.hollows == field.hollows);
  CHECK(other.spilled == field.spilled);
  CHECK(other.deepest == field.deepest);
  u32 differ = 0;
  for (u32 z = 0; z < side; ++z)
    for (u32 x = 0; x < side; ++x)
      differ += field.depth[z * side + x] != other.depth[x * side + z] ? 1u : 0u;
  CHECK(differ == 0u);

  // And the buffer, read as a pixel reads it, at every point of the lattice.
  StandingWaterUpload upload;
  pack_standing_water(field, upload);
  REQUIRE(upload.tiles > 0u);
  const std::span<const u32> words(upload.words.data(), upload.words.size());
  u32 lost = 0, wrong = 0;
  for (u32 z = 0; z < side; ++z)
    for (u32 x = 0; x < side; ++x) {
      const i64 x_mm = (l.grid.i0 + x) * 100, z_mm = (l.grid.j0 + z) * 100;
      const i32 cx = x_mm < 0 ? -1 : 0, cz = z_mm < 0 ? -1 : 0;  // the square is within one cell
      f32 got = 0.0f;
      const bool ok = gfx::standing_water_depth_m(
          words, cx, cz, static_cast<f32>(x_mm - i64{cx} * 64000),
          static_cast<f32>(z_mm - i64{cz} * 64000), got);
      const i32 depth = field.depth[z * side + x];
      if (depth > 0 && !ok) ++lost;
      if (ok && got != static_cast<f32>(depth) * gfx::k_standing_water_unit_m) ++wrong;
    }
  CHECK(lost == 0u);
  CHECK(wrong == 0u);
}

TEST_CASE("standing water: the load asks the ground, and only a scene that states it") {
  TerrainDesc terrain = street_terrain("asphalt.png");
  StandingWaterUpload upload;
  std::string error;
  g_street_asked = 0;
  CHECK_FALSE(standing_water_stated(terrain));
  REQUIRE_MESSAGE(prepare_standing_water(terrain, upload, &error), error);
  CHECK(upload.words.empty());
  CHECK(g_street_asked.load() == 0u);

  terrain.standing_water = five_millimetres();
  CHECK(standing_water_stated(terrain));
  REQUIRE_MESSAGE(prepare_standing_water(terrain, upload, &error), error);
  CHECK(g_street_asked.load() == 141u * 141u);
  CHECK(upload.hollows == 1u);
  CHECK(upload.deepest == 256);
  // The street's heights through the scene's square are the lattice case's above.
  const std::span<const u32> words(upload.words.data(), upload.words.size());
  f32 depth = 0.0f;
  REQUIRE(gfx::standing_water_depth_m(words, 0, 0, 3500.0f, 1000.0f, depth));
  CHECK(depth == 256.0f * gfx::k_standing_water_unit_m);
  REQUIRE(gfx::standing_water_depth_m(words, 0, 0, 0.0f, 1000.0f, depth));
  CHECK(depth < 0.0f);
  CHECK(gfx::standing_water_cover(depth) == 0.0f);
  // Twice is the same words.
  StandingWaterUpload again;
  REQUIRE_MESSAGE(prepare_standing_water(terrain, again, &error), error);
  REQUIRE(again.words.size() == upload.words.size());
  CHECK(std::memcmp(again.words.data(), upload.words.data(),
                    usize{upload.words.size()} * sizeof(u32)) == 0);
}

TEST_CASE("standing water: what a scene may not state is refused by its name") {
  std::string error;
  const auto refused = [&](const TerrainDesc& terrain, const char* why) {
    CAPTURE(std::string(why));
    error.clear();
    CHECK_FALSE(check_standing_water(terrain, &error));
    CHECK_MESSAGE(error.find("terrain.standing_water: ") == 0, error);
    CHECK_MESSAGE(error.find(why) != std::string::npos, error);
  };
  TerrainDesc good = street_terrain("asphalt.png");
  good.standing_water = five_millimetres();
  REQUIRE_MESSAGE(check_standing_water(good, &error), error);
  TerrainDesc t = good;
  t.materials.reset();
  refused(t, "give the terrain materials");
  for (const f32 amount : {0.0f, -1.0f, 100.5f, std::nanf("")}) {
    t = good;
    t.standing_water->amount_mm = amount;
    refused(t, "amount_mm must be 0.1 to 100");
  }
  for (const i64 cell : {i64{0}, i64{49}, i64{1001}, i64{-100}}) {
    t = good;
    t.standing_water->cell_mm = cell;
    refused(t, "cell_mm must be 50 to 1000");
  }
  for (const f32 half : {0.0f, -4.0f, std::nanf("")}) {
    t = good;
    t.standing_water->half_m = half;
    refused(t, "half_m must be above 0");
  }
  t = good;
  t.standing_water->half_m = 102.5f;  // 2,050 cells of a tenth of a metre
  refused(t, "more than 2048 cells a side");
  t = good;
  t.standing_water->center.x = 2e9;
  refused(t, "center must be within");
  // A terrain that is switched off states nothing.
  t = good;
  t.enabled = false;
  t.materials.reset();
  CHECK(check_standing_water(t, &error));
  CHECK_FALSE(standing_water_stated(t));
}

TEST_CASE("scene file: standing water is read, and a file that leaves a number out refused") {
  const test::TempDir tmp("renderer_standing_water_read");
  REQUIRE(tmp.ok());
  const u8 pixel[] = {90, 90, 90, 255};
  REQUIRE(image::write_png(tmp.file("ground.png"), 1, 1, 4, pixel) == io::Status::Ok);
  const std::string path = tmp.file("scene.json");
  const auto read = [&](const char* water, SceneDesc& desc, std::string& error) {
    const std::string text =
        std::string(R"({"format":"engine.scene.v1","name":"puddles",)"
                    R"("meshes":[{"name":"a","path":"a.glb"}],"instances":[)"
                    R"({"mesh":0,"translation":[0,0,0]}],"terrain":{"size":17,"extent":8,)"
                    R"("materials":{"layers":[{"base_color":"ground.png","projection":"Map"}]})") +
        water + "}}";
    REQUIRE(io::write_file(path, text) == io::Status::Ok);
    return read_scene_file(path, desc, error);
  };
  std::string error;
  SceneDesc plain;
  REQUIRE_MESSAGE(read("", plain, error), error);
  CHECK_FALSE(plain.terrain.standing_water.has_value());
  SceneDesc wet;
  REQUIRE_MESSAGE(
      read(R"(,"standing_water":{"amount_mm":5,"center":[1,0,2],"half_m":4,"cell_mm":100})", wet,
           error),
      error);
  REQUIRE(wet.terrain.standing_water.has_value());
  CHECK(wet.terrain.standing_water->amount_mm == 5.0f);
  CHECK(wet.terrain.standing_water->half_m == 4.0f);
  CHECK(wet.terrain.standing_water->cell_mm == 100);
  CHECK(wet.terrain.standing_water->center.x == 1.0);
  CHECK(wet.terrain.standing_water->center.z == 2.0);
  // Shading only: the ground is the entry it was.
  CHECK(terrain_hash(wet.terrain) == terrain_hash(plain.terrain));
  SceneDesc bad;
  CHECK_FALSE(read(R"(,"standing_water":{"half_m":4,"cell_mm":100})", bad, error));
  CHECK_MESSAGE(error.find("amount_mm must be") != std::string::npos, error);
  CHECK_FALSE(read(R"(,"standing_water":{"amount_mm":5,"half_m":4})", bad, error));
  CHECK_MESSAGE(error.find("cell_mm must be") != std::string::npos, error);
}

TEST_CASE("standing water: every pipeline that shades the ground is told, and none without it") {
  // Turned red by one line: `if (stated)` in `scene_standing_water_specialize`.
  constexpr u32 id = gfx::k_spec_scene_standing_water;
  CHECK(gfx::TerrainRecord{}.standing_water == 0u);
  ResolvedSettings resolved;
  resolved.shadows = true;
  resolved.gi_mode = GiMode::Bounce;
  ScenePipelineOptions options;
  options.diagnose = gfx::k_resolve_diagnose_sun_pass;
  const gfx::Format format = gfx::Format::R8G8B8A8Unorm;
  for (const bool water : {false, true}) {
    CAPTURE(water);
    ScenePipelineFacts facts;
    facts.terrain = true;
    facts.water = water;
    const Vector<ScenePipelineDesc> off = describe_scene_pipelines(facts, resolved, options, format);
    facts.standing_water = true;
    const Vector<ScenePipelineDesc> on = describe_scene_pipelines(facts, resolved, options, format);
    REQUIRE(on.size() == off.size());
    u32 told = 0;
    for (u32 i = 0; i < on.size(); ++i) {
      CAPTURE(std::string(on[i].entry));
      CHECK(std::string(on[i].module) == off[i].module);
      CHECK(constant_of(off[i].specialization, id) == ~0u);
      const std::string fragment = on[i].fragment_entry != nullptr ? on[i].fragment_entry : "";
      const std::string entry = on[i].entry;
      const bool shades = fragment == "fs_resolve" || entry == "half_sun_main" ||
                          entry == "sun_pass_main" || entry == "gi_sample_main";
      CHECK(constant_of(on[i].specialization, id) == (shades ? 1u : ~0u));
      CHECK(on[i].specialization.count == off[i].specialization.count + (shades ? 1u : 0u));
      told += shades ? 1u : 0u;
    }
    CHECK(told == 4u);  // the resolve, the two sun passes, the bounce's sample
  }
  // The early compile reads the file's own word, so the load finds the key it started.
  SceneDesc desc;
  desc.terrain = street_terrain("asphalt.png");
  CHECK_FALSE(predict_resolve_variant(desc, resolved, format).standing_water);
  desc.terrain.standing_water = five_millimetres();
  CHECK(predict_resolve_variant(desc, resolved, format).standing_water);
}

namespace {

struct Drawn {
  CapturedFrame shot;
  u32 rays = 0;
  bool ok = false;
};

// The street from twelve metres straight above, traced; x runs along the picture's rows, so the
// crown is its middle columns.
Drawn draw(const gfx::Device& device, const std::string& colour, bool water) {
  Drawn out;
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.terrain = street_terrain(colour);
  if (water) desc.terrain.standing_water = five_millimetres();
  desc.cache = false;
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.raster = RasterMode::RayTrace;
  settings.shadows = ShadowMode::RayTraced;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  resolved.gi_mode = GiMode::Off;  // the bounce would carry the puddles' light to the crown
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) return out;
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  CHECK(scene.has_reflective_materials() == water);
  CHECK((scene.terrain_standing_water.address != 0u) == water);
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = 256;
  rd.height = 256;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  FrameDesc frame;
  frame.camera.position = WorldPos{0, 12, 0.1};
  frame.camera.target = WorldPos{0, 0, 0};
  // Two frames, so the counts the second reads back are the first's.
  REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
  REQUIRE_MESSAGE(renderer.capture(frame, CaptureChannels{}, out.shot, &error), error);
  out.rays = renderer.stats().surface_reflect_rays;
  out.ok = true;
  renderer.destroy();
  scene.destroy();
  return out;
}

}  // namespace

TEST_CASE("standing water: a street's puddles trace the mirror rays they add, and its crown none") {
  const test::TempDir tmp("renderer_standing_water_street");
  REQUIRE(tmp.ok());
  const std::string colour = tmp.file("asphalt.png");
  const u8 pixel[] = {110, 110, 110, 255};
  REQUIRE(image::write_png(colour, 1, 1, 4, pixel) == io::Status::Ok);
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  const Drawn dry = draw(device, colour, false);
  if (!dry.ok) {
    MESSAGE("this device traces no rays: the street is not drawn");
    device.destroy();
    return;
  }
  const Drawn wet = draw(device, colour, true);
  REQUIRE(wet.ok);
  REQUIRE(wet.shot.color.size() == dry.shot.color.size());
  const u32 w = wet.shot.width, h = wet.shot.height;
  const auto moved = [&](u32 x, u32 y) {
    return std::memcmp(&wet.shot.color[u64{y} * w * 4 + u64{x} * 4],
                       &dry.shot.color[u64{y} * w * 4 + u64{x} * 4], 3) != 0;
  };
  u32 changed = 0, crown = 0;
  for (u32 y = 0; y < h; ++y)
    for (u32 x = 0; x < w; ++x) {
      if (!moved(x, y)) continue;
      ++changed;
      if (x + 8 >= w / 2 && x < w / 2 + 8) ++crown;
    }
  MESSAGE("a street from above, " << w << " x " << h << ": " << changed << " pixels changed, "
                                  << wet.rays << " mirror rays (dry: " << dry.rays << ")");
  REQUIRE_MESSAGE(wet.rays > 0u, "the street's puddles are in the picture and are traced");
  CHECK(dry.rays == 0u);
  // At most one a pixel, and only where the film is most of whole: never more than what changed by
  // more than the pixels whose darkening and mirror cancel to a code, a tenth of them.
  CHECK(wet.rays * 10u <= changed * 11u);
  CHECK(changed > 1000u);
  CHECK(crown == 0u);
  device.destroy();
}
