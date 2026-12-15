// engine-content facts: a scene's facts record at the content build (roadmap R378; ADR-0087;
// docs/subsystems/apps.md, "engine-content facts"; renderer.md, "The scene's facts at the content
// build").
//
//   facts <scene.json> [--ddc <root>] [--world]
//
// Reads the scene as engine-view reads it (`--world` as engine-view's: a world's own instances
// read too), reads each mesh file it names once, and writes `<ddc>/scene-facts/<key>.json`, the
// record a load's early compile then takes instead of opening a mesh file: the union of what the
// files declare, the start's share of it, and for a world that streams its own instances each
// region's (scene_facts.h). One JSON line: the facts, the key, the meshes, the files opened, the
// record's path, how many regions and whether it was written (false: the same bytes were there).
// The key is the scene's description under these options, so a load with other options (an
// overlay, `--no-world-instances`) keys and writes a record of its own.
// Exit 0, 1 for a scene that does not read, a mesh file whose identity cannot be read or a record
// that cannot be written, 2 for usage.
#include "content_commands.h"

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/platform/process.h>
#include <domain/geometry/cluster_file.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_facts.h>

#include <cstdio>
#include <string>
#include <string_view>

namespace engine::content {

namespace {

constexpr int k_exit_ok = 0;
constexpr int k_exit_failed = 1;
constexpr int k_exit_usage = 2;

const char* k_usage =
    "usage: engine-content facts <scene.json> [--ddc <root>] [--world]\n"
    "  writes <ddc>/scene-facts/<key>.json: what the scene's mesh files declare, by region for a\n"
    "  world that streams its own instances, which a load then reads instead of the files\n";

int usage(const char* why) {
  std::fprintf(stderr, "engine-content facts: %s\n%s", why, k_usage);
  return k_exit_usage;
}

int failed(const std::string& why) {
  std::fprintf(stderr, "engine-content facts: %s\n", why.c_str());
  return k_exit_failed;
}

}  // namespace

int facts_command(int argc, char** argv) {
  // argv[1] is "facts", argv[2] the scene.
  if (argc < 3) return usage("no scene");
  const std::string scene = argv[2];
  std::string ddc;
  bool world = false;
  for (int i = 3; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--ddc" && i + 1 < argc) {
      ddc = argv[++i];
    } else if (arg == "--world") {
      world = true;
    } else {
      return usage("unknown argument");
    }
  }
  renderer::SceneDesc desc;
  desc.cache = true;
  renderer::SceneFileOptions options;
  options.world = world;
  std::string error;
  if (!renderer::read_scene_file(scene, options, desc, error)) return failed(error);
  // The root a load finds: named, or the one above this executable, as `load_scene`'s.
  if (ddc.empty()) ddc = geometry::find_ddc_root(platform::executable_directory());
  if (ddc.empty()) return failed("no derived-data root: name one with --ddc");
  desc.ddc = ddc;

  // The switch a load's worker keys by (G237), read once here as the worker reads it.
  const bool blades = renderer::sward_transmission_tunable();
  const renderer::SceneFactsInput input = renderer::scene_facts_input(desc);
  u64 key = 0;
  if (!renderer::scene_facts_key(input, blades, key))
    return failed("a mesh file the scene names cannot be read for its identity");
  const std::string path = renderer::scene_facts_path(ddc, key);
  renderer::ReflectRecords records = renderer::reflect_records_of(desc);
  records.ddc = ddc;
  u32 opened = 0;
  const renderer::SceneFactsRecord record =
      renderer::build_scene_facts(input, records, blades, &opened);
  const u64 writes_before = renderer::scene_facts_writes();
  if (!renderer::write_scene_facts(path, record)) return failed("the record was not written");

  JsonValue line = JsonValue::object();
  JsonValue names = JsonValue::array();
  for (u32 bit = 0; bit < renderer::k_scene_fact_count; ++bit) {
    if ((record.facts & (1u << bit)) != 0)
      names.push_back(JsonValue(renderer::scene_fact_name(bit)));
  }
  char hex[17];
  std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(key));
  line.set("facts", std::move(names));
  line.set("key", JsonValue(std::string_view(hex)));
  line.set("meshes", JsonValue(record.meshes));
  line.set("opened", JsonValue(opened));
  line.set("record", JsonValue(std::string_view(path)));
  line.set("regions", JsonValue(record.regions.size()));
  line.set("written", JsonValue(renderer::scene_facts_writes() != writes_before));
  JsonWriteOptions compact;
  compact.pretty = false;
  std::printf("%s\n", write_json(line, compact).c_str());
  return k_exit_ok;
}

}  // namespace engine::content
