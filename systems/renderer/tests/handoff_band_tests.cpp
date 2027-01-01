// A mesh's own hand-off band, by size (G246; handoff_band.h; docs/experiments/
// sward-band-by-leaf-width.md): the distance at which a declared width covers a stated share of a
// pixel, at native resolution, turned into the instance record's band word; never past the
// session's band; the same word on both forms of a patch, on every mesh made from them, and on
// none of a scene that declares nothing. On the CPU: the arithmetic, and a load of a scene whose
// placement generator is this test's own, so it needs no capability and no device.
#include <core/math/world.h>
#include <domain/geometry/cluster_file.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/sward_shade.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/handoff_band.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cstring>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>

using namespace engine;
using namespace engine::renderer;

namespace {

// The projection a host's load is given at `height` and a vertical field of `fov_deg`.
f32 load_projection(u32 height, f32 fov_deg) {
  RenderSettings settings;
  AuthoredStreaming rules;
  authored_rules(settings, height, fov_deg * 0.017453292f, rules);
  return rules.proj_scale;
}

// The band word of `to` centimetres and `steps` 2 cm steps of width.
constexpr u32 word(u32 to_cm, u32 steps) { return (to_cm << 16) | steps; }

std::string json_path(std::string path) {
  for (char& c : path)
    if (c == '\\') c = '/';
  return path;
}

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

// One resident mesh under the band its entry's parameters declare, placed once a tile as its near
// form and its far form: what any generator with a near form hands.
struct Scatter {
  scene_gen::PlacementMesh mesh;
};
bool scatter_open(const JsonValue& params, const scene_gen::Context&, void** state,
                  std::string* error) {
  const JsonValue* path = params.find("path");
  std::string_view text;
  if (path == nullptr || !path->get_string(text)) {
    if (error != nullptr) *error = "handoff-band-scatter needs a path";
    return false;
  }
  auto* s = new Scatter;
  s->mesh = scene_gen::PlacementMesh{std::string(text), "handoff-band-patch"};
  f64 value = 0;
  if (const JsonValue* v = params.find("pixel_m"); v != nullptr && v->get_f64(value))
    s->mesh.handoff.pixel_m = static_cast<f32>(value);
  if (const JsonValue* v = params.find("fade"); v != nullptr && v->get_f64(value))
    s->mesh.handoff.fade = static_cast<f32>(value);
  if (const JsonValue* v = params.find("leaf_m"); v != nullptr && v->get_f64(value))
    s->mesh.leaf_width_m = static_cast<f32>(value);
  *state = s;
  return true;
}
void scatter_close(void* state) noexcept { delete static_cast<Scatter*>(state); }
bool scatter_expand(void* state, const scene_gen::Context&, scene_gen::Placements& out,
                    std::string*) {
  out.meshes.push_back(static_cast<const Scatter*>(state)->mesh);
  scene_gen::Placement p;
  p.handoff = scene_gen::k_handoff_near;
  out.instances.push_back(p);
  p.handoff = scene_gen::k_handoff_far;
  out.instances.push_back(p);
  return true;
}
bool scatter_meshes(void* state, const scene_gen::Context&, Vector<scene_gen::PlacementMesh>& out,
                    std::string*) {
  out.push_back(static_cast<const Scatter*>(state)->mesh);
  return true;
}
bool scatter_tile(void*, scene_gen::TileCoord, const scene_gen::Context&, scene_gen::Placements&,
                  std::string*) {
  return true;
}
u8 scatter_representation(const void*, const scene_gen::Context&) noexcept { return 0; }
constexpr scene_gen::PlacementGeneratorDesc k_scatter{.name = "handoff-band-scatter",
                                                      .open = &scatter_open,
                                                      .close = &scatter_close,
                                                      .expand = &scatter_expand,
                                                      .meshes = &scatter_meshes,
                                                      .tile = &scatter_tile,
                                                      .representation = &scatter_representation};
const scene_gen::Registrar k_scatter_registrar{k_scatter};

// The procedural grid's DAG as a container, once a directory.
void write_patch(const test::TempDir& tmp) {
  std::string error;
  SceneDesc grid;
  grid.meshes.push_back("");
  grid.heightfield_grid = 33;
  grid.cache = false;
  SceneData built;
  REQUIRE_MESSAGE(load_scene(grid, built, error), error);
  geometry::ClusterFileData file;
  file.mesh = std::move(built.lod);
  REQUIRE_MESSAGE(geometry::write_cluster_file(tmp.file("patch.clusters"), file, &error), error);
}

// A scene of one entry for each of `bands` (its parameters past the path, `""` for none) over the
// one file, streamed or read whole, loaded at a projection of 1000: a pixel is a millimetre a metre
// of distance. The far rings are far enough out for the grid to drop levels, so a streamed entry's
// mesh has ring forms.
void load_scatter(const test::TempDir& tmp, std::span<const char* const> bands, bool streamed,
                  SceneData& scene) {
  std::string text = R"({"format":"engine.scene.v1","name":"handoff-band","placements":[)";
  for (u32 e = 0; e < bands.size(); ++e) {
    if (e != 0) text += ",";
    text += R"({"generator":"handoff-band-scatter","params":{"path":")" +
            json_path(tmp.file("patch.clusters")) + "\"" + bands[e] + "}}";
  }
  text += "],";
  if (streamed)
    text += R"("world":{"tile_size":8,"rings":[{"radius":1.5},{"radius":300},{"radius":600}]},)";
  text += R"("terrain":{"size":17,"extent":40,"seed":3,"dune_height":0.0}})";
  REQUIRE(write_text(tmp.file("scene.json"), text));
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(tmp.file("scene.json"), desc, error), error);
  desc.cache = false;
  desc.authored.proj_scale = 1000.0f;
  REQUIRE_MESSAGE(load_scene(desc, scene, error), error);
}

gfx::InstanceDesc made(const SceneData& scene, u32 mesh, u8 handoff) {
  SceneInstance source;
  source.mesh = mesh;
  source.handoff = handoff;
  gfx::InstanceDesc out;
  std::string error;
  REQUIRE_MESSAGE(make_instance(scene, source, 7, out, &error), error);
  return out;
}

constexpr const char* k_five_mm = R"(,"pixel_m":0.005,"fade":0.32)";
constexpr const char* k_eight_mm = R"(,"pixel_m":0.008,"fade":0.32)";

}  // namespace

TEST_CASE("handoff band: a width's band is where it covers a pixel, at two fields of view") {
  // The page's table, by hand: proj = height / 2 / tan(fov / 2), the centre w proj, its ends 16 %
  // either side, in whole centimetres and 2 cm steps.
  const f32 wide = load_projection(2160, 55.0f);
  const f32 wider = load_projection(2160, 70.0f);
  CHECK(wide == doctest::Approx(2074.66).epsilon(1e-5));
  CHECK(wider == doctest::Approx(1542.40).epsilon(1e-5));
  const scene_gen::HandoffBand eight{0.008f, 0.32f};
  const scene_gen::HandoffBand five{0.005f, 0.32f};
  CHECK(declared_handoff_band(eight, wide) == word(1925, 265));   // 16.60 m: 13.95 to 19.25
  CHECK(declared_handoff_band(five, wide) == word(1203, 166));    // 10.37 m: 8.71 to 12.03
  CHECK(declared_handoff_band(eight, wider) == word(1431, 197));  // 12.34 m: 10.37 to 14.31
  CHECK(declared_handoff_band(five, wider) == word(895, 123));    // 7.71 m: 6.49 to 8.95
  // Half the height, half the distance: the default camera at 1080p.
  CHECK(declared_handoff_band(eight, k_default_form_proj_scale) == word(963, 133));
  // Half a pixel is twice the distance: the same width over half the pixels.
  const scene_gen::HandoffBand half_pixel{0.005f / 0.5f, 0.32f};
  CHECK(gfx::handoff_to_m(declared_handoff_band(half_pixel, wide)) ==
        doctest::Approx(24.07).epsilon(1e-3));
}

TEST_CASE("handoff band: nothing declared and numbers no band can hold give no band") {
  const f32 nan = std::numeric_limits<f32>::quiet_NaN();
  const f32 inf = std::numeric_limits<f32>::infinity();
  CHECK(declared_handoff_band({}, 1000.0f) == 0u);
  for (const f32 bad : {0.0f, -0.008f, nan, inf, 1.0f}) {
    CAPTURE(bad);
    CHECK(declared_handoff_band({bad, 0.32f}, 1000.0f) == 0u);  // 1 m: 1,000 m, past the word
  }
  for (const f32 bad : {0.0f, -1.0f, nan, inf}) {
    CAPTURE(bad);
    CHECK(declared_handoff_band({0.008f, 0.32f}, bad) == 0u);
  }
  // A fade out of range is held to it: none is a hard edge at the centre, past one starts at the
  // eye.
  CHECK(declared_handoff_band({0.008f, nan}, 1000.0f) == word(800, 0));
  CHECK(declared_handoff_band({0.008f, -1.0f}, 1000.0f) == word(800, 0));
  CHECK(declared_handoff_band({0.008f, 9.0f}, 1000.0f) == word(1200, 400));
}

TEST_CASE("handoff band: a mesh's band never ends past the session's, and none is the session's") {
  const u32 session = sward_handoff_band_tunable();
  REQUIRE(session == gfx::pack_handoff_band(21.0f, 29.0f));  // the defaults
  Vector<SceneMeshInfo> info;
  info.resize(4);
  Vector<u32> bands;
  mesh_handoff_bands({info.data(), info.size()}, 1000.0f, bands);
  CHECK(bands.empty());
  CHECK(mesh_handoff_band({bands.data(), bands.size()}, 2, session) == session);
  info[1].handoff = {0.005f, 0.32f};
  info[2].handoff = {0.030f, 0.32f};  // centred at 30 m
  info[3].handoff = {0.025f, 0.32f};  // the session's own band, by size
  mesh_handoff_bands({info.data(), info.size()}, 1000.0f, bands);
  REQUIRE(bands.size() == 4u);
  CHECK(bands[0] == 0u);
  const std::span<const u32> of(bands.data(), bands.size());
  CHECK(mesh_handoff_band(of, 0, session) == session);
  CHECK(mesh_handoff_band(of, 1, session) == word(580, 80));
  CHECK(mesh_handoff_band(of, 2, session) == session);
  CHECK(mesh_handoff_band(of, 3, session) == session);
  CHECK(mesh_handoff_band(of, 4, session) == session);  // a mesh past the table: a tile's own
  // A session whose band is nearer than the mesh's keeps its own.
  const u32 nearer = gfx::pack_handoff_band(3.0f, 5.0f);
  CHECK(mesh_handoff_band(of, 1, nearer) == nearer);
}

TEST_CASE("handoff band: across a short band the two forms keep the whole patch between them") {
  const u32 band = declared_handoff_band({0.005f, 0.32f}, load_projection(2160, 55.0f));
  const f32 from = gfx::handoff_from_m(band);
  const f32 to = gfx::handoff_to_m(band);
  REQUIRE(from < to);
  const u32 settled = gfx::k_handoff_ramp_frames;
  for (u32 cm = 0; cm <= 3000; cm += 5) {
    const f32 d = static_cast<f32>(cm) * 0.01f;
    const f32 blades = gfx::handoff_keep(gfx::k_instance_handoff_near, band, d, settled);
    const f32 cards = gfx::handoff_keep(gfx::k_instance_handoff_far, band, d, settled);
    CAPTURE(d);
    CHECK(blades + cards == doctest::Approx(1.0f).epsilon(1e-5));
    if (d <= from) CHECK(blades == 1.0f);
    if (d >= to) CHECK(blades == 0.0f);
  }
  // The density share and the painted edge ride in the word as they do in the session's.
  gfx::InstanceDesc instance;
  const u8 placed =
      static_cast<u8>(scene_gen::k_handoff_near | scene_gen::k_handoff_edge | (9u << 2u));
  apply_handoff(instance, placed, band);
  CHECK(gfx::handoff_thinning(instance.band) == 9u);
  CHECK((instance.band & gfx::k_band_edge) != 0u);
  CHECK(gfx::handoff_to_m(instance.band) == to);
  CHECK(gfx::handoff_from_m(instance.band) == from);
  // The blades' own shade fades out by the start of the instance's band, whatever the session's
  // constant says (visibility_resolve.slang's choice, G245).
  CHECK(gfx::sward_shade_end_m(instance, gfx::pack_sward_shade_fade(21.0f)) == from);
}

TEST_CASE("handoff band: two entries of one file under two bands are two meshes, each its own") {
  const test::TempDir tmp("renderer_handoff_band");
  REQUIRE(tmp.ok());
  write_patch(tmp);
  const char* const entries[] = {k_five_mm, k_eight_mm, "", k_five_mm};
  SceneData scene;
  load_scatter(tmp, entries, true, scene);
  REQUIRE(scene.streamed.size() == 4u);
  u32 mesh[4] = {};
  for (u32 e = 0; e < 4; ++e) {
    REQUIRE(scene.streamed[e].meshes.size() == 1u);
    mesh[e] = scene.streamed[e].meshes[0];
  }
  CHECK(mesh[0] != mesh[1]);
  CHECK(mesh[0] != mesh[2]);
  CHECK(mesh[1] != mesh[2]);
  CHECK(mesh[3] == mesh[0]);  // the same band: the one mesh, as before
  const u32 session = sward_handoff_band_tunable();
  const u32 expected[3] = {word(580, 80), word(928, 128), session};
  for (u32 e = 0; e < 3; ++e) {
    CAPTURE(e);
    const gfx::InstanceDesc blades = made(scene, mesh[e], scene_gen::k_handoff_near);
    const gfx::InstanceDesc cards = made(scene, mesh[e], scene_gen::k_handoff_far);
    CHECK(blades.band == expected[e]);
    CHECK(cards.band == expected[e]);
    CHECK((blades.flags & gfx::k_instance_handoff_mask) == gfx::k_instance_handoff_near);
    CHECK((cards.flags & gfx::k_instance_handoff_mask) == gfx::k_instance_handoff_far);
    // With no role there is no band to carry, the mesh's or the session's.
    CHECK(made(scene, mesh[e], 0).band == 0u);
  }
  // Every form a ring draws in a mesh's place hands over where the mesh does.
  REQUIRE(scene.handoff_bands.size() == scene.mesh_info.size());
  u32 forms = 0;
  for (u32 m = 0; m < scene.form_source.size(); ++m) {
    const u32 source = scene.form_source[m];
    if (source == m || source >= scene.handoff_bands.size()) continue;
    ++forms;
    CHECK(scene.handoff_bands[m] == scene.handoff_bands[source]);
  }
  CHECK(forms > 0u);
}

TEST_CASE("handoff band: a scene that declares none is placed to the byte as it was") {
  const test::TempDir tmp("renderer_handoff_band_off");
  REQUIRE(tmp.ok());
  write_patch(tmp);
  const char* const entries[] = {""};
  for (const bool streamed : {true, false}) {
    CAPTURE(streamed);
    SceneData scene;
    load_scatter(tmp, entries, streamed, scene);
    CHECK(scene.handoff_bands.empty());
    const u32 mesh = 0;  // the entry's: the terrain is the last mesh
    const Mat4 fit = mesh < scene.mesh_fit.size() ? scene.mesh_fit[mesh] : Mat4::identity();
    for (const u8 role : {u8{0}, scene_gen::k_handoff_near, scene_gen::k_handoff_far}) {
      SceneInstance source;
      source.mesh = mesh;
      source.handoff = role;
      gfx::InstanceDesc placed;
      place_instance(source, fit, 7, placed);
      const gfx::InstanceDesc through = made(scene, mesh, role);
      CHECK(std::memcmp(&placed, &through, sizeof(placed)) == 0);
    }
  }
}

// G366: the width a mesh's blades are drawn at takes the band's way through the load, to every form
// a ring draws in the mesh's place, and a mesh that says none carries none.
TEST_CASE("a mesh's leaf width reaches the scene, whole or streamed, and its every ring form") {
  const test::TempDir tmp("renderer_leaf_width");
  REQUIRE(tmp.ok());
  write_patch(tmp);
  constexpr const char* k_leaf = R"(,"pixel_m":0.005,"fade":0.32,"leaf_m":0.005)";
  const char* const entries[] = {k_leaf, ""};
  for (const bool streamed : {true, false}) {
    CAPTURE(streamed);
    SceneData scene;
    load_scatter(tmp, entries, streamed, scene);
    u32 said = 0;
    for (const SceneMeshInfo& info : scene.mesh_info) {
      const bool leaf = info.handoff.pixel_m > 0.0f;  // the entry that names both
      said += leaf ? 1u : 0u;
      CHECK(info.leaf_width_m == (leaf ? 0.005f : 0.0f));
    }
    CHECK(said >= (streamed ? 2u : 1u));  // streamed, the ring forms too
  }
}

TEST_CASE("handoff band: a scene read whole carries a mesh's own band on both its forms") {
  const test::TempDir tmp("renderer_handoff_band_whole");
  REQUIRE(tmp.ok());
  write_patch(tmp);
  const char* const entries[] = {k_eight_mm};
  SceneData scene;
  load_scatter(tmp, entries, false, scene);
  u32 roles = 0;
  for (const gfx::InstanceDesc& instance : scene.instances) {
    if ((instance.flags & gfx::k_instance_handoff_mask) == 0) continue;
    ++roles;
    CHECK(instance.band == word(928, 128));
  }
  CHECK(roles == 2u);
}
