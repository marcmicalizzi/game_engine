// The bounce's sample pass with its terms out (roadmap R431; docs/experiments/
// frame-waits-on-the-card.md §20). `renderer.gi.diagnose` is a measurement that draws a wrong
// picture by design, so what matters off a card is where it cannot reach. Nothing here opens a
// device: the first case holds that the word arrives in the sample pipeline's description and
// changes no other pipeline's, and that 0 describes the list it described before; the second, that
// the shader's id, default and bits are the C++ header's and that no other shader source reads the
// word. That each term out still traces its rays is gi_cache_tests.cpp's case, and that each is
// another program to the driver hit_lamps_tests.cpp's; both need a device.
//
// A second bit rides in that constant and is no term out: a hit's read of the cache by one probe
// (`renderer.gi.hit_read_one`, R562), held here the same two ways. A third is how far a hit walks
// the ladder (`renderer.gi.hit_two_levels`, R591), held here to be a switch of its own beside
// `renderer.gi.hit_fallback`, which did both.
//
// And the same two questions of the pass's other switch, the order it takes its windows in
// (`renderer.gi.tile_windows`, R561): that the setting reaches the step's flags, and that the
// shader's flag and order are the header's. That the two orders draw one picture is
// gi_cache_tests.cpp's case, on a device.
//
// And of the hit that asks the sky (`renderer.gi.hit_sky_ray`, R586): where its constant goes, and
// what the shader asks before it casts. Its pictures are gi_hit_sky_tests.cpp's, on a device. And
// of the hit's read that starts coarser (`renderer.gi.hit_coarse_start`, R588), which has none yet.
//
// And of the pass split in two (`renderer.gi.split`, R564): where it is refused, and that its
// shader's list and questions are the header's and the one-pass form's.
#include <core/log/log.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gi_preroll.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/settings_swap.h>
#include <systems/renderer/water_march.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <cstddef>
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

// R562. The setting is a bit of the same constant beside the terms: given to the sample pipeline
// and no other, and with it off the pipelines are described as they were. Seen to fail with the bit
// left out of `ResolvedSettings::gi_sample_word`.
TEST_CASE("gi one probe: the setting gives the sample pipeline its bit and no other pipeline") {
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides(
          "renderer.gi.hit_read_one=false,renderer.gi.diagnose=0,renderer.gi.mode=off");
    }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=bounce,renderer.gi.diagnose=0"));
  const ResolvedSettings base = resolved_on(true);
  REQUIRE(base.gi_mode == GiMode::Bounce);
  CHECK_FALSE(base.gi_hit_read_one);  // off by default
  CHECK(base.gi_sample_word() == 0u);
  for (const u32 terms : {0u, gfx::k_gi_diagnose_sun, gfx::k_gi_diagnose_all}) {
    INFO("terms out " << terms);
    REQUIRE(tunables::apply_overrides("renderer.gi.hit_read_one=true,renderer.gi.diagnose=" +
                                      std::to_string(terms)));
    const ResolvedSettings one = resolved_on(true);
    CHECK(one.gi_hit_read_one);
    CHECK(settings_change(base, one) == SettingsChange::rebuild);  // read at load
    CHECK(one.gi_sample_word() == (terms | gfx::k_gi_sample_read_one));
    const Vector<ScenePipelineDesc> without = describe_scene_pipelines(
        ScenePipelineFacts{}, base, ScenePipelineOptions{}, gfx::Format::R8G8B8A8Unorm);
    const Vector<ScenePipelineDesc> with = describe_scene_pipelines(
        ScenePipelineFacts{}, one, ScenePipelineOptions{}, gfx::Format::R8G8B8A8Unorm);
    REQUIRE(without.size() == with.size());
    u32 samples = 0;
    for (u32 i = 0; i < with.size(); ++i) {
      const gfx::Specialization& now = with[i].specialization;
      const gfx::Specialization& was = without[i].specialization;
      REQUIRE(with[i].slot == without[i].slot);
      CHECK(times_given(was, gfx::k_spec_gi_sample_diagnose) == 0u);
      if (with[i].slot != ScenePipelineSlot::gi_sample) {
        CHECK(same_constants(now, was));
        continue;
      }
      ++samples;
      gfx::Specialization expected = was;
      expected.set(gfx::k_spec_gi_sample_diagnose, terms | gfx::k_gi_sample_read_one);
      CHECK(same_constants(now, expected));
    }
    CHECK(samples == 1u);
  }
  // With the cache off, or on a device that cannot trace it, the setting is nothing.
  CHECK_FALSE(resolved_on(false).gi_hit_read_one);
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=off"));
  CHECK_FALSE(resolved_on(true).gi_hit_read_one);
}

// R585. The resolve's own switch for that read: the resolve's constant and never the bounce's,
// whose passes are described as they were; off by default, and with the cache off no setting at
// all.
TEST_CASE("gi one probe: the resolve's setting gives the resolve its constant and no other pass") {
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.gi.resolve_read_one=false,renderer.gi.mode=off");
    }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=bounce,renderer.gi.resolve_read_one=false"));
  const ResolvedSettings base = resolved_on(true);
  REQUIRE(base.gi_mode == GiMode::Bounce);
  CHECK_FALSE(base.gi_resolve_read_one);  // off by default
  ScenePipelineFacts facts;
  facts.water = true;
  facts.water_reflect_pass = true;  // R380: the pass that reads a hit in the resolve's place
  const Vector<ScenePipelineDesc> without =
      describe_scene_pipelines(facts, base, ScenePipelineOptions{}, gfx::Format::R8G8B8A8Unorm);
  REQUIRE(tunables::apply_overrides("renderer.gi.resolve_read_one=true"));
  const ResolvedSettings one = resolved_on(true);
  CHECK(one.gi_resolve_read_one);
  CHECK_FALSE(one.gi_hit_read_one);  // the hit's is a setting of its own
  CHECK(one.gi_sample_word() == base.gi_sample_word());
  CHECK(settings_change(base, one) == SettingsChange::rebuild);  // read at load
  const Vector<ScenePipelineDesc> with =
      describe_scene_pipelines(facts, one, ScenePipelineOptions{}, gfx::Format::R8G8B8A8Unorm);
  REQUIRE(without.size() == with.size());
  u32 resolves = 0;
  u32 passes = 0;
  for (u32 i = 0; i < with.size(); ++i) {
    REQUIRE(with[i].slot == without[i].slot);
    CHECK(times_given(without[i].specialization, gfx::k_spec_gi_resolve_read_one) == 0u);
    gfx::Specialization expected = without[i].specialization;
    const bool resolve = with[i].slot == ScenePipelineSlot::resolve;
    const bool pass = with[i].slot == ScenePipelineSlot::water_reflect;
    if (resolve || pass) {
      CHECK(times_given(with[i].specialization, gfx::k_spec_gi_resolve_read_one) == 1u);
      expected.set(gfx::k_spec_gi_resolve_read_one, 1u);
      CHECK(with[i].specialization.count == expected.count);
      resolves += resolve ? 1u : 0u;
      passes += pass ? 1u : 0u;
      continue;
    }
    CHECK(same_constants(with[i].specialization, expected));
  }
  CHECK(resolves == 1u);
  CHECK(passes > 0u);
  // Where nothing is traced there is no cache, so no module without rays can have one to read, the
  // water's march among them (`water_march_module` has none for a resolve that traces); and the
  // setting asked for there is refused once a resolving, never silently.
  struct CaptureLog {
    log::RingSink sink{256};
    CaptureLog() { log::add_sink(&sink); }
    ~CaptureLog() { log::remove_sink(&sink); }
  } capture;
  const auto refusals = [&](bool traced) {
    const u64 since = capture.sink.next_sequence();
    const ResolvedSettings resolved = resolved_on(traced);
    CHECK((resolved.gi_mode != GiMode::Off) == traced);
    CHECK(resolved.gi_resolve_read_one == traced);
    u32 lines = 0;
    capture.sink.for_each(since, [&](const log::RingSink::Entry& entry) {
      if (entry.message == "the ambient not read by one probe a level") ++lines;
    });
    return lines;
  };
  CHECK(refusals(true) == 0u);
  CHECK(refusals(false) == 1u);
  REQUIRE(tunables::apply_overrides("renderer.water.march_steps=32"));
  CHECK(water_march_module(true, false, true, false) != nullptr);
  CHECK(water_march_module(true, true, true, false) == nullptr);
  REQUIRE(tunables::apply_overrides("renderer.water.march_steps=0"));
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=off"));
  CHECK_FALSE(resolved_on(true).gi_resolve_read_one);
}

// Reads the source tree. The constant is one declaration, the header's id, false in the module, in
// the one file every reader of the cache's ambient includes; and the read makes no seed of its own.
TEST_CASE("gi one probe: the shader's constant is the header's and the read seeds nothing") {
  const std::string dir =
      test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders");
  if (!test::path_exists(dir + "/material.slang")) {
    MESSAGE("no shader sources here (" << dir << "): nothing to read");
    return;
  }
  const std::string id_text = "[vk::constant_id(";
  u32 ids = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().extension() != ".slang") continue;
    const std::string name = entry.path().filename().string();
    for (const std::string& line : read_lines(entry.path().string())) {
      const std::size_t at = line.find(id_text);
      if (at == std::string::npos) continue;
      const bool named = line.find("k_gi_resolve_read_one") != std::string::npos;
      const bool numbered =
          std::stoul(line.substr(at + id_text.size())) == gfx::k_spec_gi_resolve_read_one;
      CHECK(named == numbered);  // the id is this constant's and no other's
      if (!named) continue;
      INFO(name);
      CHECK(name == "material.slang");
      CHECK(line.find("k_gi_resolve_read_one = false;") != std::string::npos);
      ++ids;
    }
  }
  CHECK(ids == 1u);
  // A seed made in here, or kept in a static, would be drawn by one program and not by the other.
  u32 lines = 0;
  for (const std::string& line : read_lines(dir + "/gi_read_one.slang")) {
    const std::string code = line.substr(0, line.find("//"));
    CHECK(code.find("rng_seed") == std::string::npos);
    if (code.find("static") != std::string::npos)
      CHECK(code.find("static const") != std::string::npos);
    ++lines;
  }
  CHECK(lines > 0u);
}

// R591. `renderer.gi.hit_fallback` took the fallback's light out and cut a hit's ladder to two
// levels; each is a setting now and moves its own word alone: the fallback a flag the frame hands
// every pass, the ladder's length a bit of the sample pipeline's constant. The defaults are what
// they were, the fallback in and four levels, so a pipeline is given nothing it was not.
TEST_CASE("gi hit: the fallback and the ladder's length are two settings and each moves one word") {
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides(
          "renderer.gi.hit_fallback=true,renderer.gi.hit_two_levels=false,renderer.gi.mode=off");
    }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=bounce"));
  const ResolvedSettings base = resolved_on(true);
  REQUIRE(base.gi_mode == GiMode::Bounce);
  REQUIRE(base.gi_hit_fallback);  // the defaults
  REQUIRE_FALSE(base.gi_hit_two_levels);
  REQUIRE(base.gi_sample_word() == 0u);
  REQUIRE((gi_frame_flags(base) & gfx::k_gi_hit_fallback) != 0u);
  const u32 other_flags = gi_frame_flags(base) & ~gfx::k_gi_hit_fallback;
  const Vector<ScenePipelineDesc> without = describe_scene_pipelines(
      ScenePipelineFacts{}, base, ScenePipelineOptions{}, gfx::Format::R8G8B8A8Unorm);

  for (const bool fallback : {true, false}) {
    for (const bool two_levels : {false, true}) {
      INFO("fallback " << fallback << ", two levels " << two_levels);
      REQUIRE(tunables::apply_overrides(
          std::string("renderer.gi.hit_fallback=") + (fallback ? "true" : "false") +
          ",renderer.gi.hit_two_levels=" + (two_levels ? "true" : "false")));
      const ResolvedSettings asked = resolved_on(true);
      CHECK(asked.gi_hit_fallback == fallback);
      CHECK(asked.gi_hit_two_levels == two_levels);
      CHECK(gi_frame_flags(asked) == (other_flags | (fallback ? gfx::k_gi_hit_fallback : 0u)));
      CHECK(asked.gi_sample_word() == (two_levels ? gfx::k_gi_sample_two_levels : 0u));
      if (two_levels) CHECK(settings_change(base, asked) == SettingsChange::rebuild);
      const Vector<ScenePipelineDesc> with = describe_scene_pipelines(
          ScenePipelineFacts{}, asked, ScenePipelineOptions{}, gfx::Format::R8G8B8A8Unorm);
      REQUIRE(without.size() == with.size());
      u32 samples = 0;
      for (u32 i = 0; i < with.size(); ++i) {
        REQUIRE(with[i].slot == without[i].slot);
        gfx::Specialization expected = without[i].specialization;
        if (with[i].slot == ScenePipelineSlot::gi_sample) {
          ++samples;
          if (two_levels) expected.set(gfx::k_spec_gi_sample_diagnose, gfx::k_gi_sample_two_levels);
        }
        CHECK(same_constants(with[i].specialization, expected));
      }
      CHECK(samples == 1u);
    }
  }
  // With the cache off, or on a device that cannot trace it, the ladder's setting is nothing.
  REQUIRE(tunables::apply_overrides("renderer.gi.hit_two_levels=true"));
  CHECK_FALSE(resolved_on(false).gi_hit_two_levels);
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=off"));
  CHECK_FALSE(resolved_on(true).gi_hit_two_levels);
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
                  {"k_gi_out_shell = ", gfx::k_gi_diagnose_shell},
                  {"k_gi_hit_read_one = ", gfx::k_gi_sample_read_one},  // R562: no term out
                  {"k_gi_hit_two_levels = ", gfx::k_gi_sample_two_levels}};  // R591: nor this
  const std::string id_text = "[vk::constant_id(";
  u32 ids_found = 0;
  u32 values_found = 0;
  u32 tests_found = 0;
  u32 one_probe_tests = 0;  // R562: the choice of the hit's read
  u32 ladder_tests = 0;     // R591: the length of the hit's ladder
  u32 fallback_reads = 0;   // R591: the fallback's flag as the hit reads it
  for (const std::string& line : read_lines(update)) {
    if (line.find("gi_term_out(k_gi_out_") != std::string::npos) ++tests_found;
    if (line.find("gi_term_out(k_gi_hit_read_one)") != std::string::npos) ++one_probe_tests;
    if (line.find("gi_term_out(k_gi_hit_two_levels)") != std::string::npos) ++ladder_tests;
    if (line.substr(0, line.find("//")).find("fallback ?") != std::string::npos) ++fallback_reads;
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
  CHECK(values_found == 7u);
  CHECK(tests_found == 5u);  // one test a term
  CHECK(one_probe_tests == 1u);
  CHECK(ladder_tests == 1u);
  CHECK(fallback_reads == 1u);  // the light alone: the ladder's length asks the other setting
  CHECK((gfx::k_gi_sample_read_one & every) == 0u);
  CHECK((gfx::k_gi_sample_two_levels & (every | gfx::k_gi_sample_read_one)) == 0u);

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

// R561. `gi_sample_step_flags` is what the frame pushes to every sample step: the sward's flags as
// they are, and the order's bit only where the setting asks for it, so off is the word it was.
TEST_CASE("gi windows: the setting reaches the sample step's flags and no other setting") {
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.gi.tile_windows=false,renderer.gi.mode=off");
    }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=bounce"));
  const ResolvedSettings base = resolved_on(true);
  CHECK_FALSE(base.gi_tile_windows);  // off by default
  REQUIRE(tunables::apply_overrides("renderer.gi.tile_windows=true"));
  const ResolvedSettings tiled = resolved_on(true);
  CHECK(tiled.gi_tile_windows);
  // Read at load: a running renderer is made again for it.
  CHECK(settings_change(base, tiled) == SettingsChange::rebuild);
  for (const u32 sward : {0u, gfx::k_gi_step_bounce_mask}) {
    CHECK(gi_sample_step_flags(base, sward) == sward);
    CHECK(gi_sample_step_flags(tiled, sward) == (sward | gfx::k_gi_step_tiles));
  }
}

// The function from the line holding `opening` to its closing brace, its signature with it, without
// comments and blanks, with C++'s name for the type turned into Slang's and with the two words of a
// C++ signature that Slang has no use for left out. Empty where the opening is not found once.
static std::string function_text(const std::vector<std::string>& lines,
                                 const std::string& opening) {
  std::string out;
  u32 found = 0;
  bool inside = false;
  for (const std::string& line : lines) {
    if (line.find(opening) != std::string::npos) {
      ++found;
      inside = true;
    }
    if (!inside) continue;
    if (line == "}") {
      inside = false;
      continue;
    }
    std::string code = line.substr(0, line.find("//"));
    for (std::size_t at = code.find("u32"); at != std::string::npos; at = code.find("u32", at + 4))
      code.replace(at, 3, "uint");
    for (const char c : code) {
      if (c != ' ') out += c;
    }
  }
  for (const std::string word : {"constexpr", "noexcept"}) {
    const std::size_t at = out.find(word);
    if (at < out.find('{')) out.erase(at, word.size());  // the signature's, never the body's
  }
  return found == 1u && !inside ? out : std::string();
}

// R561. The order is written twice, for the pass and for the CPU case that holds it to be the
// windows each once (`gi cache key: the windows in blocks are the windows, each once`), and that
// case runs the header's alone. So the two are held to be one text, and the shader's flags to be
// the header's, without a device. Reads the source tree, as the case above does.
TEST_CASE("gi windows: the shader's order and its flag are the header's") {
  const std::string update =
      test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders") +
      "/gi_update.slang";
  const std::string header = test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/include/domain/gfx",
                                             "domain/gfx/include/domain/gfx") +
                             "/gi_cache.h";
  if (!test::path_exists(update) || !test::path_exists(header)) {
    MESSAGE("no sources here (" << update << ", " << header << "): nothing to read");
    return;
  }
  const std::vector<std::string> shader_lines = read_lines(update);
  // The parameters are compared with the statements: `width` and `height` changed about in one list
  // alone leave every statement as it was and the order wrong.
  const std::string shader_order = function_text(shader_lines, "uint gi_window_tiled(");
  const std::string header_order = function_text(read_lines(header), "u32 gi_window_tiled(");
  CHECK_FALSE(shader_order.empty());
  CHECK(shader_order == header_order);

  const struct {
    const char* name;
    u32 value;
  } k_flags[] = {{"uint k_gi_step_reset = ", gfx::k_gi_step_reset},
                 {"uint k_gi_step_count = ", gfx::k_gi_step_count},
                 {"uint k_gi_step_hold = ", gfx::k_gi_step_hold},
                 {"uint k_gi_step_bounce_mask = ", gfx::k_gi_step_bounce_mask},
                 {"uint k_gi_step_tiles = ", gfx::k_gi_step_tiles}};
  u32 every = 0;
  u32 values_found = 0;
  u32 asked = 0;  // the entry point's test of the bit, and the order taken under it
  for (const auto& flag : k_flags) {
    CHECK((every & flag.value) == 0u);  // a bit each
    every |= flag.value;
  }
  for (std::size_t i = 0; i < shader_lines.size(); ++i) {
    const std::string& line = shader_lines[i];
    for (const auto& flag : k_flags) {
      const std::size_t at = line.find(flag.name);
      if (at == std::string::npos) continue;
      INFO(std::string(flag.name));
      CHECK(std::stoul(line.substr(at + std::string(flag.name).size())) == flag.value);
      ++values_found;
    }
    if (line.find("if ((g_push.gi_step_flags & k_gi_step_tiles) != 0u) {") != std::string::npos &&
        i + 1 < shader_lines.size() &&
        shader_lines[i + 1].find("t = gi_window_tiled(t, params->width, params->height, "
                                 "params->gi_stride);") != std::string::npos)
      ++asked;
  }
  CHECK(values_found == 5u);
  CHECK(asked == 1u);
  CHECK((every >> gfx::k_gi_step_view_shift) == 0u);  // R564: the top byte is the view's number
}

// R564. Where the split cannot do its work the bounce is drawn in one pass, and the log says why:
// past the hits one indirect dispatch may light, past the directions a hit's record can number, and
// in the mode whose hits bring no light back.
TEST_CASE("gi split: refused where its list or its record would not hold the frame") {
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides(
          "renderer.gi.split=false,renderer.gi.rays_per_frame=2000000,"
          "renderer.gi.shell_rays=65536,renderer.gi.mode=off");
    }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=bounce"));
  const ResolvedSettings base = resolved_on(true);
  REQUIRE(base.gi_mode == GiMode::Bounce);
  CHECK_FALSE(base.gi_split);  // off by default
  REQUIRE(tunables::apply_overrides("renderer.gi.split=true"));
  const ResolvedSettings split = resolved_on(true);
  CHECK(split.gi_split);  // at the defaults of everything else, the shell's 65,536 among them
  CHECK(split.gi_shell_rays == gfx::k_gi_split_max_shell);
  CHECK(settings_change(base, split) == SettingsChange::rebuild);  // read at load
  const struct {
    const char* asked;
    bool stands;
  } cases[] = {{"renderer.gi.rays_per_frame=4193216", true},
               {"renderer.gi.rays_per_frame=4193217", false},
               {"renderer.gi.rays_per_frame=2000000,renderer.gi.shell_rays=65537", false},
               {"renderer.gi.shell_rays=0", true},
               {"renderer.gi.mode=sky", false},
               {"renderer.gi.mode=off", false}};
  for (const auto& c : cases) {
    INFO(std::string(c.asked));
    REQUIRE(tunables::apply_overrides(c.asked));
    CHECK(resolved_on(true).gi_split == c.stands);
  }
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=bounce"));
  CHECK(resolved_on(true).gi_split);
  CHECK_FALSE(resolved_on(false).gi_split);  // a device that cannot trace has no bounce to split
}

// R564. The list is laid out twice, by gi_cache.h, which sizes and empties it, and by
// gi_split.slang, which fills and reads it by hand, and the two forms of the pass must ask for the
// same young rays over the same windows. Both held here by reading the sources, without a device;
// that the forms draw one picture is gi_cache_tests.cpp's case. Seen to fail with `gi_young_asks`
// made to answer differently under GI_SPLIT.
TEST_CASE("gi split: the shader's list is the header's and its questions the one-pass form's") {
  const std::string dir =
      test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders");
  const std::string split = dir + "/gi_split.slang";
  const std::string update = dir + "/gi_update.slang";
  if (!test::path_exists(split) || !test::path_exists(update)) {
    MESSAGE("no shader sources here (" << split << "): nothing to read");
    return;
  }
  const auto word_of = [](std::size_t bytes) { return static_cast<u32>(bytes / sizeof(u32)); };
  const struct {
    const char* name;
    u32 value;
  } k_values[] = {{"uint k_gi_list_groups = ", word_of(offsetof(gfx::GiHitListHeader, groups))},
                  {"uint k_gi_list_hits = ", word_of(offsetof(gfx::GiHitListHeader, hits))},
                  {"uint k_gi_list_capacity = ", word_of(offsetof(gfx::GiHitListHeader, capacity))},
                  {"uint k_gi_list_block = ", word_of(offsetof(gfx::GiHitListHeader, block_bytes))},
                  {"uint k_gi_list_lit = ", word_of(offsetof(gfx::GiHitListHeader, lit))},
                  {"uint k_gi_list_header_bytes = ", sizeof(gfx::GiHitListHeader)},
                  {"uint k_gi_list_group = ", gfx::k_gi_workgroup},
                  {"uint k_gi_step_view_shift = ", gfx::k_gi_step_view_shift},
                  {"uint k_gi_hit_rows = ", gfx::k_gi_hit_bytes / 16u}};
  const std::vector<std::string> lines = read_lines(split);
  u32 values_found = 0;
  std::string code;  // without comments and blanks
  for (const std::string& line : lines) {
    for (const auto& v : k_values) {
      const std::size_t at = line.find(v.name);
      if (at == std::string::npos) continue;
      INFO(std::string(v.name));
      CHECK(std::stoul(line.substr(at + std::string(v.name).size())) == v.value);
      ++values_found;
    }
    for (const char c : line.substr(0, line.find("//"))) {
      if (c != ' ') code += c;
    }
  }
  CHECK(values_found == std::size(k_values));

  // A row is four words: each field's place in the store and in the load is the header's offset.
  const auto place = [](std::size_t bytes) {
    return std::to_string(bytes / 16) + "]" + (bytes % 16 == 0 ? "" : ".") +
           std::string(1, "xyzw"[bytes % 16 / 4]);
  };
  CHECK(place(offsetof(gfx::GiHitRecord, pixel)) == "1].w");
  const struct {
    const char* load;
    std::size_t bytes;
  } k_loads[] = {{"r.t=asfloat(row[", offsetof(gfx::GiHitRecord, t)},
                 {"r.pixel=row[", offsetof(gfx::GiHitRecord, pixel)},
                 {"r.geometry=row[", offsetof(gfx::GiHitRecord, geometry)},
                 {"r.instance_id=row[", offsetof(gfx::GiHitRecord, instance_id)},
                 {"r.counts=asfloat(row[", offsetof(gfx::GiHitRecord, counts)},
                 {"r.guide=row[", offsetof(gfx::GiHitRecord, guide)},
                 {"r.primitive=row[", offsetof(gfx::GiHitRecord, primitive)}};
  for (const auto& l : k_loads) {
    INFO(std::string(l.load));
    CHECK(code.find(l.load + place(l.bytes)) != std::string::npos);
  }
  const auto row = [](std::size_t bytes) { return std::to_string(bytes / 16) + "]"; };
  for (const std::string& text :
       {"r.dir=asfloat(row[" + row(offsetof(gfx::GiHitRecord, dir)) + ".xyz)",
        "r.origin=asfloat(row[" + row(offsetof(gfx::GiHitRecord, origin)) + ".xyz)",
        "r.bary=asfloat(row[" + row(offsetof(gfx::GiHitRecord, bary)) + ".xy)",
        "r.base=asfloat(row[" + row(offsetof(gfx::GiHitRecord, base)) + ".x)",
        "r.slots=row[" + row(offsetof(gfx::GiHitRecord, slots)) + ";",
        std::string("row[0]=uint4(asuint(r.dir),asuint(r.t));"),
        std::string("row[1]=uint4(asuint(r.origin),r.pixel);"),
        std::string("row[2]=uint4(asuint(r.bary),r.geometry,r.instance_id);"),
        std::string("row[3]=uint4(asuint(r.base),asuint(r.counts),r.guide,r.primitive);"),
        std::string("row[4]=r.slots;")}) {
    INFO(text);
    CHECK(code.find(text) != std::string::npos);
  }

  // The questions both forms ask are one function each, in gi_update.slang: gi_split.slang calls
  // them and has none of their tests, and none of them answers by which form it is compiled into.
  for (const std::string call : {"gi_young_asks(params,s,crown)", "gi_young_given(params,want)",
                                 "gi_window_of(params,t)", "gi_shell_in()"}) {
    INFO(call);
    CHECK(code.find(call) != std::string::npos);
  }
  for (const std::string own : {"k_gi_step_tiles", "gi_samples(", "gi_young_level(", "half_left"}) {
    INFO(own);
    CHECK(code.find(own) == std::string::npos);
  }
  const std::vector<std::string> shared = read_lines(update);
  for (const std::string opening : {"bool gi_young_asks(", "bool gi_young_given(",
                                    "uint gi_window_of(", "float3 gi_shade_hit("}) {
    INFO(opening);
    const std::string text = function_text(shared, opening);
    CHECK_FALSE(text.empty());
    CHECK(text.find("GI_SPLIT") == std::string::npos);
  }
}

// R586. The setting is a constant of its own, given to the pipelines that light a hit (the sample,
// and the hits' own under the split) and to no other, never as a 0; and it is nothing where no hit
// is lit or none falls back.
TEST_CASE("gi hit sky ray: the setting reaches the pipelines that light a hit and no other") {
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides(
          "renderer.gi.hit_sky_ray=false,renderer.gi.split=false,renderer.gi.hit_fallback=true,"
          "renderer.gi.mode=off");
    }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=bounce"));
  REQUIRE(resolved_on(true).gi_mode == GiMode::Bounce);
  CHECK_FALSE(resolved_on(true).gi_hit_sky_ray);  // off by default
  for (const bool split : {false, true}) {
    INFO("split " << split);
    REQUIRE(tunables::apply_overrides(split ? "renderer.gi.split=true,renderer.gi.hit_sky_ray=false"
                                            : "renderer.gi.hit_sky_ray=false"));
    const ResolvedSettings base = resolved_on(true);
    REQUIRE(base.gi_split == split);
    REQUIRE(tunables::apply_overrides("renderer.gi.hit_sky_ray=true"));
    const ResolvedSettings asks = resolved_on(true);
    CHECK(asks.gi_hit_sky_ray);
    CHECK(asks.gi_sample_word() == base.gi_sample_word());          // no term out, no measurement
    CHECK(settings_change(base, asks) == SettingsChange::rebuild);  // read at load
    // What it adds behind the guides: a head to count in, or nothing where the lists have one.
    CHECK(base.gi_tail() == split);
    CHECK(asks.gi_tail());
    CHECK(asks.gi_tail_bytes(3) ==
          (split ? base.gi_tail_bytes(3) : u64{sizeof(gfx::GiHitListHeader)}));
    if (!split) CHECK(base.gi_tail_bytes(3) == 0u);
    const Vector<ScenePipelineDesc> without = describe_scene_pipelines(
        ScenePipelineFacts{}, base, ScenePipelineOptions{}, gfx::Format::R8G8B8A8Unorm);
    const Vector<ScenePipelineDesc> with = describe_scene_pipelines(
        ScenePipelineFacts{}, asks, ScenePipelineOptions{}, gfx::Format::R8G8B8A8Unorm);
    REQUIRE(without.size() == with.size());
    u32 given = 0;
    for (u32 i = 0; i < with.size(); ++i) {
      const gfx::Specialization& now = with[i].specialization;
      const gfx::Specialization& was = without[i].specialization;
      REQUIRE(with[i].slot == without[i].slot);
      CHECK(times_given(was, gfx::k_spec_gi_hit_sky_ray) == 0u);
      if (with[i].slot != ScenePipelineSlot::gi_sample &&
          with[i].slot != ScenePipelineSlot::gi_shade) {
        CHECK(same_constants(now, was));
        continue;
      }
      ++given;
      gfx::Specialization expected = was;
      expected.set(gfx::k_spec_gi_hit_sky_ray, 1u);
      CHECK(same_constants(now, expected));
    }
    CHECK(given == (split ? 2u : 1u));
  }
  CHECK_FALSE(resolved_on(false).gi_hit_sky_ray);  // a device that cannot trace
  for (const char* none :
       {"renderer.gi.hit_fallback=false", "renderer.gi.hit_fallback=true,renderer.gi.mode=sky",
        "renderer.gi.mode=off"}) {
    INFO(std::string(none));
    REQUIRE(tunables::apply_overrides(none));
    CHECK_FALSE(resolved_on(true).gi_hit_sky_ray);
  }
}

// R586. The shader's side of it, read from the source: the constant's id and its off, the word its
// rays are counted in, the one place that asks and what it asks there, and that the hit's light is
// still one function for both forms of the pass.
TEST_CASE("gi hit sky ray: the shader's constant, its count and its one question") {
  const std::string update =
      test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders") +
      "/gi_update.slang";
  if (!test::path_exists(update)) {
    MESSAGE("no shader sources here (" << update << "): nothing to read");
    return;
  }
  const std::string id_text = "[vk::constant_id(";
  const std::string word_text = "uint k_gi_list_sky_rays = ";
  u32 ids_found = 0;
  u32 words_found = 0;
  std::string code;  // without comments and blanks
  for (const std::string& line : read_lines(update)) {
    const std::size_t id_at = line.find(id_text);
    if (id_at != std::string::npos && line.find("k_gi_hit_sky_ray") != std::string::npos) {
      CHECK(std::stoul(line.substr(id_at + id_text.size())) == gfx::k_spec_gi_hit_sky_ray);
      CHECK(line.find("k_gi_hit_sky_ray = false;") != std::string::npos);  // off in the module
      ++ids_found;
    }
    const std::size_t word_at = line.find(word_text);
    if (word_at != std::string::npos) {
      CHECK(std::stoul(line.substr(word_at + word_text.size())) ==
            offsetof(gfx::GiHitListHeader, sky_rays) / sizeof(u32));
      ++words_found;
    }
    for (const char c : line.substr(0, line.find("//"))) {
      if (c != ' ') code += c;
    }
  }
  CHECK(ids_found == 1u);
  CHECK(words_found == 1u);
  const auto times = [&code](const std::string& text) {
    u32 found = 0;
    for (std::size_t at = code.find(text); at != std::string::npos; at = code.find(text, at + 1))
      ++found;
    return found;
  };
  CHECK(times("k_gi_hit_sky_ray") == 2u);  // the declaration and the one test
  CHECK(times("gi_hit_sky(") == 2u);       // the function and the one call
  // Never on foliage, in a scene with no sky, or where the cells answer whole.
  CHECK(times("if(k_gi_hit_sky_ray&&fallback&&!foliage&&params->sky_params!=0&&"
              "gi_confidence_weight(taken)<1.0){ambient=gi_hit_sky(") == 1u);
  CHECK(gfx::k_gi_stat_sky_rays == gfx::k_gi_stat_copy_words);  // behind the header's copy
  CHECK(gfx::k_gi_stat_block_words == gfx::k_gi_stat_sky_rays + 1u);
}

// R588 (`renderer.gi.hit_coarse_start`): off by default, a constant of its own on the pipelines
// that light a hit and on no other, beside the sky ray's and not in its place; and the shader's
// rule is the header's text (whose numbers gfx's `gi cache key: a hit starts no coarser ...`
// holds), asked once and never of foliage. What it does to a picture no case here says: the leak
// and dark-room cases have not been run with it.
TEST_CASE("gi hit coarse start: its own constant on the hits' pipelines, and one rule") {
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides(
          "renderer.gi.hit_coarse_start=false,renderer.gi.hit_sky_ray=false,"
          "renderer.gi.split=false,renderer.gi.mode=off");
    }
  } restore;
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=bounce"));
  CHECK_FALSE(resolved_on(true).gi_hit_coarse_start);
  for (const char* others : {"renderer.gi.split=false,renderer.gi.hit_sky_ray=false",
                             "renderer.gi.split=true,renderer.gi.hit_sky_ray=true"}) {
    INFO(std::string(others));
    REQUIRE(tunables::apply_overrides(others));
    REQUIRE(tunables::apply_overrides("renderer.gi.hit_coarse_start=false"));
    const ResolvedSettings base = resolved_on(true);
    REQUIRE(tunables::apply_overrides("renderer.gi.hit_coarse_start=true"));
    const ResolvedSettings coarse = resolved_on(true);
    CHECK(coarse.gi_hit_coarse_start);
    CHECK(coarse.gi_hit_sky_ray == base.gi_hit_sky_ray);
    CHECK(settings_change(base, coarse) == SettingsChange::rebuild);  // read at load
    const Vector<ScenePipelineDesc> without = describe_scene_pipelines(
        ScenePipelineFacts{}, base, ScenePipelineOptions{}, gfx::Format::R8G8B8A8Unorm);
    const Vector<ScenePipelineDesc> with = describe_scene_pipelines(
        ScenePipelineFacts{}, coarse, ScenePipelineOptions{}, gfx::Format::R8G8B8A8Unorm);
    REQUIRE(without.size() == with.size());
    u32 given = 0;
    for (u32 i = 0; i < with.size(); ++i) {
      gfx::Specialization expected = without[i].specialization;
      CHECK(times_given(expected, gfx::k_spec_gi_hit_coarse_start) == 0u);
      if (with[i].slot == ScenePipelineSlot::gi_sample ||
          with[i].slot == ScenePipelineSlot::gi_shade) {
        ++given;
        expected.set(gfx::k_spec_gi_hit_coarse_start, 1u);
      }
      CHECK(same_constants(with[i].specialization, expected));
    }
    CHECK(given == (base.gi_split ? 2u : 1u));
  }
  CHECK_FALSE(resolved_on(false).gi_hit_coarse_start);
  REQUIRE(tunables::apply_overrides("renderer.gi.mode=sky"));
  CHECK_FALSE(resolved_on(true).gi_hit_coarse_start);  // no hit is lit there

  const std::string update =
      test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders") +
      "/gi_update.slang";
  const std::string header = test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/include/domain/gfx",
                                             "domain/gfx/include/domain/gfx") +
                             "/gi_cache.h";
  if (!test::path_exists(update) || !test::path_exists(header)) {
    MESSAGE("no sources here (" << update << ", " << header << "): nothing to read");
    return;
  }
  const std::vector<std::string> lines = read_lines(update);
  const std::string rule = function_text(lines, "uint gi_hit_levels_up(");
  std::string header_rule = function_text(read_lines(header), "u32 gi_hit_levels_up(");
  for (std::size_t at = header_rule.find("f32"); at != std::string::npos;
       at = header_rule.find("f32", at + 5))
    header_rule.replace(at, 3, "float");
  CHECK_FALSE(rule.empty());
  CHECK(rule == header_rule);
  const std::string id_text = "[vk::constant_id(";
  const std::string share_text = "float k_gi_hit_coarse_share = ";
  u32 ids_found = 0;
  u32 shares_found = 0;
  u32 asked = 0;
  for (const std::string& line : lines) {
    const std::size_t id_at = line.find(id_text);
    if (line.find("k_gi_hit_coarse_start") != std::string::npos) {
      if (id_at != std::string::npos) {
        CHECK(std::stoul(line.substr(id_at + id_text.size())) == gfx::k_spec_gi_hit_coarse_start);
        CHECK(line.find("k_gi_hit_coarse_start = false;") != std::string::npos);  // off in it
        ++ids_found;
      } else if (line.find("if (k_gi_hit_coarse_start && !foliage) {") != std::string::npos) {
        ++asked;
      }
    }
    const std::size_t share_at = line.find(share_text);
    if (share_at != std::string::npos) {
      CHECK(std::stof(line.substr(share_at + share_text.size())) == gfx::k_gi_hit_coarse_share);
      ++shares_found;
    }
  }
  CHECK(ids_found == 1u);
  CHECK(shares_found == 1u);
  CHECK(asked == 1u);
}
