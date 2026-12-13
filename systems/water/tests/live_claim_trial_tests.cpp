// W227 (docs/subsystems/water_live.md, "Beside baked water"; ADR-0081 decision 12): the scene's read
// asks the host whether it can run a live domain before it claims the domain's start body
// (`SceneFileOptions::live_water_trial`), and a host that cannot leaves the body drawn baked, its
// sentence kept for the load to say. The host here is the case's own answer through that
// registration point: engine-view's (which makes the domain's step on its device) is held by
// systems/water_live/tests/live_water_trial_tests.cpp and its device file, since no valid block makes
// this machine's device refuse a step. And the claimed body is read by the water capability as a
// drawn one is, every body numbered by its place in the file (W227's third part). No device.
//
// The scene is engine-view's claim scene (apps/engine_view/tests/live_water_claim_tests.cpp): a
// circle pond of 4 m at the origin, a 64 x 64 grid body at 0.25 m to draw the domain, and a live
// domain over both that starts from the pond.

#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

namespace {

// `grid_body`: the grid body that draws the domain (without it nothing claims the pond). `tail`: a
// body after the grid body, as JSON, or empty.
std::string claim_scene(bool grid_body, const std::string& pond_radius, const std::string& tail) {
  std::string text = R"({"format": "engine.scene.v1", "name": "claimed pond",
  "terrain": {"size": 65, "extent": 32, "seed": 1, "dune_height": 0.05, "dune_wavelength": 40},
  "water": [
    {"name": "pond", "level_m": 0.2, "shape": {"circle": {"center": [0, 0, 0], "radius_m": )";
  text += pond_radius;
  text += R"(}},
     "shore_m": 1, "wet_m": 0.5, "depth_fade_m": 1.5, "roughness": 0.06})";
  if (grid_body)
    text += R"(,
    {"name": "live", "level_m": 0.2,
     "shape": {"grid": {"corner": [-8, -0.5, -8], "nx": 64, "nz": 64, "cell_m": 0.25}},
     "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0, "depth_fade_m": 1.5, "roughness": 0.06})";
  if (!tail.empty()) text += ",\n    " + tail;
  text += R"(],
  "live_water": [{"name": "claim", "tier": "Live", "origin": [-8, -0.5, -8], "size": [16, 16],
    "cell_m": 0.25, "manning": 0.03, "start_body": "pond"}]
}
)";
  return text;
}

struct Host {
  bool runs = true;
  u32 asked = 0;
  std::string area;
};

bool answer(const void* context, const scene::LiveWater& area, std::string& why) {
  Host& host = *static_cast<Host*>(const_cast<void*>(context));
  ++host.asked;
  host.area = area.name;
  if (!host.runs) why = "the case's device refused it";
  return host.runs;
}

// The bodies the read drew baked: each a water mesh that is not a channel's, by name.
u32 drawn(const SceneDesc& desc, const char* name) {
  u32 n = 0;
  for (const SceneMeshInfo& info : desc.mesh_info)
    n += info.water && !info.water->channel && info.water->body.name == name ? 1u : 0u;
  return n;
}

bool read(const test::TempDir& tmp, const std::string& text, Host* host, SceneDesc& desc,
          std::string& error) {
  const std::string path = tmp.file("scene.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << text;
  }
  SceneFileOptions options;
  options.live_water = true;
  if (host != nullptr) options.live_water_trial = {&answer, host};
  return read_scene_file(path, options, desc, error);
}

}  // namespace

TEST_CASE("water: a read whose host cannot run the live domain draws its start body baked") {
  const test::TempDir tmp("water_live_claim_trial");
  const std::string scene = claim_scene(true, "4", "");
  std::string error;
  // No question asked (a host that gives none): claimed, as R266 left it.
  SceneDesc claimed;
  REQUIRE_MESSAGE(read(tmp, scene, nullptr, claimed, error), error);
  REQUIRE(claimed.live_water_start.has_value());
  CHECK(claimed.live_water_start->name == "pond");
  CHECK(drawn(claimed, "pond") == 0u);
  CHECK(claimed.live_water_refused.empty());
  // A host that can run it: asked once, for the live area, and the pond claimed the same way.
  Host yes;
  SceneDesc ran;
  REQUIRE_MESSAGE(read(tmp, scene, &yes, ran, error), error);
  CHECK(yes.asked == 1u);
  CHECK(yes.area == "claim");
  REQUIRE(ran.live_water_start.has_value());
  CHECK(drawn(ran, "pond") == 0u);
  CHECK(ran.instances.size() == claimed.instances.size());
  // A host that cannot: the pond is drawn baked, one instance more than the claimed read (its
  // mesh's), its description not kept as the start, and the host's sentence kept for the load.
  Host no;
  no.runs = false;
  SceneDesc refused;
  REQUIRE_MESSAGE(read(tmp, scene, &no, refused, error), error);
  CHECK(no.asked == 1u);
  CHECK_FALSE(refused.live_water_start.has_value());
  CHECK(drawn(refused, "pond") == 1u);
  CHECK(refused.instances.size() == claimed.instances.size() + 1);
  CHECK(refused.live_water_refused == "the case's device refused it");
  // With no grid body nothing would claim the pond, so the host is not asked at all.
  Host unasked;
  SceneDesc no_grid;
  REQUIRE_MESSAGE(read(tmp, claim_scene(false, "4", ""), &unasked, no_grid, error), error);
  CHECK(unasked.asked == 0u);
  CHECK(drawn(no_grid, "pond") == 1u);
  CHECK(no_grid.live_water_refused.empty());
}

TEST_CASE("water: a claimed body is read as a drawn one, and the bodies after it keep the index") {
  const test::TempDir tmp("water_live_claim_index");
  std::string error;
  // The claimed pond with a radius the capability refuses: the read is refused as it would be for
  // the same body drawn baked, naming it by its place in the file, 0.
  SceneDesc bad_pond;
  CHECK_FALSE(read(tmp, claim_scene(true, "-1", ""), nullptr, bad_pond, error));
  MESSAGE(error);
  CHECK(error.find(": water 0: ") != std::string::npos);
  CHECK(error.find("radius_m") != std::string::npos);
  // A refused body after the claimed one is named by the file's index, 2, not by its place in the
  // list the claimed body was taken out of (1, as it was until W227).
  const std::string puddle =
      R"({"name": "puddle", "level_m": 0.1, "shape": {"circle": {"center": [12, 0, 12], )"
      R"("radius_m": -1}}})";
  SceneDesc bad_puddle;
  error.clear();
  CHECK_FALSE(read(tmp, claim_scene(true, "4", puddle), nullptr, bad_puddle, error));
  MESSAGE(error);
  CHECK(error.find(": water 2: ") != std::string::npos);
  CHECK(error.find(": water 1: ") == std::string::npos);
  // The claimed pond read well and the puddle as well: the pond makes no mesh, the other two do.
  const std::string good_puddle =
      R"({"name": "puddle", "level_m": 0.1, "shape": {"circle": {"center": [12, 0, 12], )"
      R"("radius_m": 2}}})";
  SceneDesc read_well;
  REQUIRE_MESSAGE(read(tmp, claim_scene(true, "4", good_puddle), nullptr, read_well, error), error);
  CHECK(drawn(read_well, "pond") == 0u);
  CHECK(drawn(read_well, "live") == 1u);
  CHECK(drawn(read_well, "puddle") == 1u);
}

#endif
