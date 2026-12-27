// The bounce's sample pass with its terms out (roadmap R431; docs/experiments/
// frame-waits-on-the-card.md §20). `renderer.gi.diagnose` is a measurement that draws a wrong
// picture by design, so what matters off a card is where it cannot reach. Nothing here opens a
// device: the first case holds that the word arrives in the sample pipeline's description and
// changes no other pipeline's, and that 0 describes the list it described before; the second, that
// the shader's id, default and bits are the C++ header's and that no other shader source reads the
// word. That each term out still traces its rays is gi_cache_tests.cpp's case, and that each is
// another program to the driver hit_lamps_tests.cpp's; both need a device.
#include <domain/gfx/device.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/settings_swap.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_bits[] = {gfx::k_gi_diagnose_shading, gfx::k_gi_diagnose_material,
                          gfx::k_gi_diagnose_sun, gfx::k_gi_diagnose_read,
                          gfx::k_gi_diagnose_shell};

// What the settings resolve to on a device that traces, or one that does not.
ResolvedSettings resolved_on(bool traces) {
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  features.ray_query = traces;
  features.acceleration_structure = traces;
  features.cluster_acceleration_structure = traces;
  RenderSettings asked;
  asked.shadows = ShadowMode::RayTraced;
  ResolvedSettings out;
  resolve_settings(asked, features, nullptr, out);
  return out;
}

bool same_constants(const gfx::Specialization& a, const gfx::Specialization& b) {
  if (a.count != b.count) return false;
  for (u32 i = 0; i < a.count; ++i) {
    if (a.ids[i] != b.ids[i] || a.values[i] != b.values[i]) return false;
  }
  return true;
}

u32 times_given(const gfx::Specialization& spec, u32 id) {
  u32 times = 0;
  for (u32 i = 0; i < spec.count; ++i)
    times += spec.ids[i] == id ? 1u : 0u;
  return times;
}

std::vector<std::string> read_lines(const std::string& path) {
  std::vector<std::string> lines;
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line))
    lines.push_back(line);
  return lines;
}

}  // namespace

// Seen to fail with the word left out of `scene_gi_sample_specialization`; it also fails if the word
// is given to the fold or to a resolve, or is given as a 0.
TEST_CASE("gi diagnose: the word reaches the bounce's sample pipeline and no other") {
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.gi.diagnose=0,renderer.gi.mode=off");
    }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=bounce,renderer.gi.diagnose=0"));
  const ResolvedSettings base = resolved_on(true);
  REQUIRE(base.shadows);
  REQUIRE(base.gi_mode == GiMode::Bounce);
  REQUIRE(base.gi_diagnose == 0u);

  ScenePipelineFacts full;  // every fact that brings a constant or a module of the cache's
  full.water = true;
  full.terrain = true;
  full.foliage = true;
  full.light_cap = true;
  full.specular = true;
  full.reflect = true;
  full.transmit = true;
  full.projection = true;
  full.masked = true;
  full.vertex_color = true;      // R244
  full.tint = true;              // R261
  full.pane_share = true;        // R270
  full.coat = true;              // R469
  full.unshadowed_lamps = true;  // R464, set with the lamps' word below
  full.lamp_pictures = true;     // R459
  full.wet = true;               // W408
  full.standing_water = true;    // W409
  full.snow = true;              // W410
  full.decals = true;            // R467
  full.detail_map = true;        // R468
  ScenePipelineOptions lamps;  // the resolve's own word on as well: the two never mix
  lamps.diagnose = gfx::k_resolve_diagnose_hit_lamps | gfx::k_resolve_diagnose_webs |
                   gfx::k_resolve_diagnose_sun_pass;

  std::vector<u32> words(std::begin(k_bits), std::end(k_bits));
  words.push_back(gfx::k_gi_diagnose_all);
  for (const u32 word : words) {
    INFO("word " << word);
    REQUIRE(tunables::apply_overrides("renderer.gi.diagnose=" + std::to_string(word)));
    const ResolvedSettings worded = resolved_on(true);
    CHECK(worded.gi_diagnose == word);
    // A running renderer cannot take the word: its pipeline is made again.
    CHECK(settings_change(base, worded) == SettingsChange::rebuild);
    for (const bool everything : {false, true}) {
      const ScenePipelineFacts facts = everything ? full : ScenePipelineFacts{};
      const ScenePipelineOptions options = everything ? lamps : ScenePipelineOptions{};
      const Vector<ScenePipelineDesc> without =
          describe_scene_pipelines(facts, base, options, gfx::Format::R8G8B8A8Unorm);
      const Vector<ScenePipelineDesc> with =
          describe_scene_pipelines(facts, worded, options, gfx::Format::R8G8B8A8Unorm);
      REQUIRE(without.size() == with.size());
      u32 samples = 0;
      u32 folds = 0;
      for (u32 i = 0; i < with.size(); ++i) {
        const gfx::Specialization& now = with[i].specialization;
        const gfx::Specialization& was = without[i].specialization;
        REQUIRE(with[i].slot == without[i].slot);
        CHECK(std::string(with[i].module) == without[i].module);
        CHECK(std::string(with[i].entry) == without[i].entry);
        CHECK(times_given(was, gfx::k_spec_gi_sample_diagnose) == 0u);  // 0 is not given at all
        folds += with[i].slot == ScenePipelineSlot::gi_fold ? 1u : 0u;
        if (with[i].slot != ScenePipelineSlot::gi_sample) {
          CHECK(same_constants(now, was));
          continue;
        }
        ++samples;
        // The constants it had, in their places, and the word behind them.
        REQUIRE(now.count == was.count + 1u);
        gfx::Specialization expected = was;
        expected.set(gfx::k_spec_gi_sample_diagnose, word);
        CHECK(same_constants(now, expected));
      }
      CHECK(samples == 1u);
      CHECK(folds == 1u);
    }
  }

  // With the cache off, or on a device that cannot trace it, the word is nothing.
  CHECK(resolved_on(false).gi_diagnose == 0u);
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=off"));
  CHECK(resolved_on(true).gi_diagnose == 0u);
  const bool past_the_bits = tunables::apply_overrides("renderer.gi.diagnose=32");
  CHECK_FALSE(past_the_bits);  // no sixth term
}

// Reads the source tree, so a packaged run without one says so and passes nothing.
TEST_CASE("gi diagnose: the shader's bits are the header's and only the sample's file reads them") {
  const std::string dir =
      test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders");
  const std::string update = dir + "/gi_update.slang";
  if (!test::path_exists(update)) {
    MESSAGE("no shader sources here (" << update << "): nothing to read");
    return;
  }
  u32 every = 0;
  for (const u32 bit : k_bits) {
    CHECK((every & bit) == 0u);
    every |= bit;
  }
  CHECK(every == gfx::k_gi_diagnose_all);

  const struct {
    const char* name;
    u32 value;
  } k_values[] = {{"k_gi_out_shading = ", gfx::k_gi_diagnose_shading},
                  {"k_gi_out_material = ", gfx::k_gi_diagnose_material},
                  {"k_gi_out_sun = ", gfx::k_gi_diagnose_sun},
                  {"k_gi_out_read = ", gfx::k_gi_diagnose_read},
                  {"k_gi_out_shell = ", gfx::k_gi_diagnose_shell}};
  const std::string id_text = "[vk::constant_id(";
  u32 ids_found = 0;
  u32 values_found = 0;
  u32 tests_found = 0;
  for (const std::string& line : read_lines(update)) {
    if (line.find("gi_term_out(k_gi_out_") != std::string::npos) ++tests_found;
    const std::size_t id_at = line.find(id_text);
    if (id_at != std::string::npos && line.find("k_gi_sample_diagnose") != std::string::npos) {
      CHECK(std::stoul(line.substr(id_at + id_text.size())) == gfx::k_spec_gi_sample_diagnose);
      CHECK(line.find("k_gi_sample_diagnose = 0u;") != std::string::npos);  // off in the module
      ++ids_found;
    }
    for (const auto& v : k_values) {
      const std::size_t at = line.find(v.name);
      if (at == std::string::npos) continue;
      INFO(std::string(v.name));
      CHECK(std::stoul(line.substr(at + std::string(v.name).size())) == v.value);
      ++values_found;
    }
  }
  CHECK(ids_found == 1u);
  CHECK(values_found == 5u);
  CHECK(tests_found == 5u);  // one test a term

  // The resolve includes most of these files; a test of the word in one of them would put the
  // constant in its modules and change their bytes.
  u32 files = 0;
  u32 elsewhere = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().extension() != ".slang") continue;
    const std::string name = entry.path().filename().string();
    if (name == "gi_update.slang") continue;
    ++files;
    for (const std::string& line : read_lines(entry.path().string())) {
      if (line.find("gi_term_out") == std::string::npos &&
          line.find("k_gi_sample_diagnose") == std::string::npos)
        continue;
      ++elsewhere;
      MESSAGE("read outside gi_update.slang, in " << name << ": " << line);
    }
  }
  CHECK(files > 0u);
  CHECK(elsewhere == 0u);
}
