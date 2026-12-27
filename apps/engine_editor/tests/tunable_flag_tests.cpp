// engine-editor's `--tunable` (F65; docs/subsystems/apps.md, "Its tunables at the start"): what the
// executable refuses, with no window and no device, and that a document's load as the viewport asks
// for it — `doc_scene::read_document_scene`, then `renderer::load_scene` with no count named — runs
// on the pool the flag's text says. That the editor's own first load does is not held here: it
// comes after the device. `main` applies the flag before it opens the document, which the refusals
// show.
#include <core/platform/process.h>
#include <domain/doc/document.h>
#include <foundation/tunables/override_flag.h>
#include <foundation/tunables/tunables.h>
#include <systems/doc_scene/doc_scene.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cstdio>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace engine;

namespace {

constexpr const char* k_workers = "renderer.load.workers";

// engine-editor's exit code and what it said, for a start that ends before any device. Each start
// is `--offscreen --frames 1`: should the refusal or the document's own ever let one through, it
// draws a frame into the renderer's target and exits, 0, 1 or 3, where a plain start would open a
// window and stay until somebody closed it.
i32 run_editor(const std::vector<std::string_view>& args, std::string& said) {
  const std::string exe = test::app_path(ENGINE_APP_PATH);
  std::vector<std::string_view> argv{exe, "--offscreen", "--frames", "1"};
  argv.insert(argv.end(), args.begin(), args.end());
  platform::Process p;
  std::string error;
  REQUIRE_MESSAGE(p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error,
                          /*merge_stderr=*/true),
                  error);
  p.close_stdin();
  said.clear();
  p.read_all(said);
  return p.wait();
}

struct WorkersBack {
  ~WorkersBack() {
    if (tunables::Tunable* t = tunables::find(k_workers)) t->reset();
  }
};

// `SceneLoadReport::threads` of a document with nothing placed (the stand-in ground), read and
// loaded as the viewport does. A small grid: the count is asked, not the ground.
u32 threads_of_a_load(const test::TempDir& tmp) {
  doc::Document document;
  document.add_layer("base", doc::LayerRole::Base);
  doc_scene::DocumentScene scene;
  std::string error;
  REQUIRE_MESSAGE(
      doc_scene::read_document_scene(document, tmp.path(), std::string_view(), scene, error),
      error);
  REQUIRE(scene.desc.meshes.size() == 1);
  REQUIRE(scene.desc.load_jobs == 0);
  renderer::SceneDesc desc = scene.desc;
  desc.heightfield_grid = 9;
  desc.cache = false;
  renderer::SceneData data;
  REQUIRE_MESSAGE(renderer::load_scene(desc, data, error), error);
  return data.load.threads;
}

}  // namespace

TEST_CASE("engine-editor: --tunable is refused before the document is opened") {
  const test::TempDir tmp("engine_editor_tunable_refused");
  REQUIRE(tmp.ok());
  // `--create` would make the document: a refusal that came after it would leave one.
  const std::string doc = tmp.file("doc");
  const auto made = [&] {
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::path(doc), ec);
  };
  std::string said;
  CHECK(run_editor({"--doc", doc, "--create", "--tunable", "renderer.load.nothing=1"}, said) == 2);
  CHECK_MESSAGE(said.find("engine-editor: --tunable: unknown tunable 'renderer.load.nothing'") !=
                    std::string::npos,
                said);
  CHECK_FALSE(made());
  CHECK(run_editor({"--doc", doc, "--create", "--tunable", "renderer.load.workers=-1"}, said) == 2);
  CHECK_MESSAGE(said.find("engine-editor: --tunable: renderer.load.workers") != std::string::npos,
                said);
  CHECK_FALSE(made());
  // A bad entry in an earlier flag is not dropped by a later one.
  CHECK(run_editor({"--doc", doc, "--create", "--tunable", "renderer.load.nothing=1", "--tunable",
                    "renderer.load.workers=1"},
                   said) == 2);
  CHECK_FALSE(made());
  CHECK(run_editor({"--doc", doc, "--create", "--tunable"}, said) == 2);
  CHECK_MESSAGE(said.find("--tunable needs <name=value,...>") != std::string::npos, said);
  CHECK_FALSE(made());
}

TEST_CASE("engine-editor: an accepted --tunable goes on to the document as a start without it") {
  const test::TempDir tmp("engine_editor_tunable_accepted");
  REQUIRE(tmp.ok());
  // A directory that holds no document, and no `--create`: the start ends at the document, exit 1,
  // with no window and no device, whether the flag was there or not.
  const std::string doc = tmp.file("absent");
  std::string without;
  REQUIRE(run_editor({"--doc", doc}, without) == 1);
  std::string with;
  CHECK(run_editor({"--doc", doc, "--tunable", "renderer.load.workers=1"}, with) == 1);
  CHECK(with == without);
}

TEST_CASE("engine-editor: the flag's text sizes the pool a document loads on") {
  const test::TempDir tmp("engine_editor_tunable_pool");
  REQUIRE(tmp.ok());
  const WorkersBack guard;
  const tunables::Tunable* workers = tunables::find(k_workers);
  REQUIRE(workers != nullptr);
  REQUIRE(workers->is_default());
  // No flag: the list is empty and the load is the one there was.
  const u32 before = threads_of_a_load(tmp);
  REQUIRE(tunables::apply_override_flags("engine-editor", std::string_view(), stderr));
  CHECK(workers->is_default());
  CHECK(threads_of_a_load(tmp) == before);
  // The workers, the job system's one efficiency worker and the thread that waits: n + 2.
  for (const u32 n : {1u, 3u}) {
    CAPTURE(n);
    std::string overrides;
    tunables::add_override_flag(overrides, "renderer.load.workers=" + std::to_string(n));
    REQUIRE(tunables::apply_override_flags("engine-editor", overrides, stderr));
    CHECK(threads_of_a_load(tmp) == n + 2);
  }
}
