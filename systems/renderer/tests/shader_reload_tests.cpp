// A shader reload never frees a module a pipeline runner is compiling from (roadmap R527;
// src/shader_reload.h; renderer.md, "A shader reload waits for the runners"). With no device: the
// runner's maker is a stand-in held in flight by a latch, and the library is a real one that
// recompiles a shader of the case's own through slangc, without modules. What the pipelines are
// made from on a card is not shown here.

#include "../src/shader_reload.h"

#include <core/containers/vector.h>
#include <domain/gfx/pipeline_runner.h>
#include <domain/gfx/shader_library.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>

using namespace engine;

namespace {

// A maker whose job reads a shader of the library as it starts and again as it ends, and stays in
// flight between the two until the case opens it: a compile from that shader's module.
struct HeldCompile {
  const gfx::Shader* shader = nullptr;  // none: the job is only held
  std::atomic<bool> started{false};
  std::atomic<bool> go{false};
  u64 hash_at_start = 0;  // the runner's thread writes these; read once it is drained
  u64 hash_at_end = 0;

  static bool make(void* context, const gfx::PipelineJob&) {
    auto* self = static_cast<HeldCompile*>(context);
    if (self->shader != nullptr) self->hash_at_start = self->shader->hash;
    self->started.store(true);
    self->started.notify_all();
    self->go.wait(false);
    if (self->shader != nullptr) self->hash_at_end = self->shader->hash;
    return true;
  }
  void wait_started() { started.wait(false); }
  void open() {
    go.store(true);
    go.notify_all();
  }
};

// Opens the job however the case ends, so that a failed REQUIRE does not leave the runner's
// destructor joining a held thread. Declared after the runner.
struct OpenAtEnd {
  HeldCompile& compile;
  ~OpenAtEnd() { compile.open(); }
};

gfx::PipelineQueueConfig one_job() {
  gfx::PipelineQueueConfig config;
  config.max_jobs = 1;
  config.cold_allowance_bytes = 0;
  config.cache_control = false;
  return config;
}

gfx::PipelineQueueEntryDesc entry_of(u64 key) {
  gfx::PipelineQueueEntryDesc entry;
  entry.key = key;
  entry.spirv_bytes = 4;
  entry.shader = "held";
  entry.entry = "held_main";
  return entry;
}

}  // namespace

// Whichever runner has the job, and until its maker has returned: a region let go does not end the
// job in flight, which still reads its modules. The reverts: `modules_in_use` without its first
// runner, the fact sets' queue (R402b), without its second, the poll before R527, and without its
// third, the accumulation switch's (R496).
TEST_CASE("shader reload: a runner with a job in flight keeps the library's modules in use") {
  HeldCompile compile;
  gfx::PipelineRunner busy(one_job(), gfx::PipelineMaker{&compile, &HeldCompile::make});
  const OpenAtEnd open_at_end{compile};
  gfx::PipelineRunner idle(one_job(), gfx::PipelineMaker{&compile, &HeldCompile::make});

  CHECK_FALSE(renderer::modules_in_use(nullptr, nullptr, nullptr));
  CHECK_FALSE(renderer::modules_in_use(&idle, &busy, &idle));  // nothing asked of any yet

  const gfx::PipelineQueueEntryDesc entry = entry_of(1);
  busy.want(10, &entry, 1, gfx::PipelineWantKind::settings);
  compile.wait_started();
  CHECK(renderer::modules_in_use(&busy, nullptr, nullptr));
  CHECK(renderer::modules_in_use(&busy, &idle, &idle));
  CHECK(renderer::modules_in_use(nullptr, &busy, nullptr));
  CHECK(renderer::modules_in_use(&idle, &busy, &idle));
  CHECK(renderer::modules_in_use(nullptr, nullptr, &busy));
  CHECK(renderer::modules_in_use(&idle, &idle, &busy));
  busy.release(10);
  CHECK(renderer::modules_in_use(&busy, &idle, &idle));
  CHECK(renderer::modules_in_use(&idle, &busy, &idle));
  CHECK(renderer::modules_in_use(&idle, &idle, &busy));

  compile.open();
  busy.drain();
  CHECK_FALSE(renderer::modules_in_use(&busy, &busy, &busy));
}

// The poll itself: a source saved while the settings swap's runner compiles from its shader is not
// reloaded under the job and is not lost, and the poll returns with the job still held (one that
// waited for the runner would never return here). The same runner is handed over alone in the
// accumulation switch's place and in the queue's as well. The reverts: as above, and
// `poll_shader_changes` handing on a null in any one place: the queue's, the swap's or the
// switch's.
TEST_CASE("shader reload: a source saved during a settings change's compile is reloaded after it") {
  const std::string build_manifest =
      test::data_path(ENGINE_SHADER_MANIFEST, "shaders/manifest.json");
  if (!test::path_exists(build_manifest)) {
    MESSAGE("not in this bundle: " << build_manifest << " (the case compiles a shader)");
    return;
  }
  std::string error;
  gfx::ShaderLibrary built;  // for the compiler's path alone
  REQUIRE(built.create(nullptr));
  REQUIRE_MESSAGE(built.load_manifest(build_manifest, &error), error);

  const test::TempDir dir("shader_reload");
  const std::string source = dir.file("held.slang");
  const auto write_source = [&](const char* value) {
    const std::string text =
        std::string(
            "[[vk::binding(0, 0)]] RWStructuredBuffer<uint> g_out;\n"
            "[shader(\"compute\")]\n[numthreads(1, 1, 1)]\n"
            "void held_main(uint3 id : SV_DispatchThreadID) { g_out[id.x] = ") +
        value + "; }\n";
    REQUIRE(io::write_file(source, text) == io::Status::Ok);
  };
  write_source("1");
  const std::string manifest = dir.file("manifest.json");
  REQUIRE(io::write_file(manifest, "{\"slangc\": \"" + built.compiler() +
                                       "\", \"shaders\": [{\"name\": \"held\", \"source\": \"" +
                                       source + "\", \"spirv\": \"" + dir.file("held.spv") +
                                       "\", \"args\": [\"-target\", \"spirv\", \"-profile\", "
                                       "\"spirv_1_6\", \"-emit-spirv-directly\", "
                                       "\"-fvk-use-entrypoint-name\"]}]}\n") == io::Status::Ok);
  gfx::ShaderLibrary library;
  REQUIRE(library.create(nullptr));
  REQUIRE_MESSAGE(library.load_manifest(manifest, &error), error);
  const gfx::Shader* shader = library.get("held", &error);
  REQUIRE_MESSAGE(shader != nullptr, error);
  REQUIRE(shader->generation == 0);
  const u64 first_hash = shader->hash;

  HeldCompile compile;
  compile.shader = shader;
  gfx::PipelineRunner swap(one_job(), gfx::PipelineMaker{&compile, &HeldCompile::make});
  const OpenAtEnd open_at_end{compile};
  const gfx::PipelineQueueEntryDesc entry = entry_of(1);
  swap.want(10, &entry, 1, gfx::PipelineWantKind::settings);
  compile.wait_started();

  // Saved with the job in flight; the file's time set ahead, so that it is a change on any clock.
  write_source("2");
  std::filesystem::last_write_time(
      source, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(2));
  Vector<std::string> changed;
  for (u32 poll = 0; poll < 3; ++poll) {
    changed.push_back("an earlier poll's");
    error = "an earlier poll's";
    CHECK(renderer::poll_shader_changes(library, nullptr, &swap, nullptr, changed, &error) == 0);
    CHECK(changed.empty());
    CHECK(error.empty());
    CHECK(shader->generation == 0);
  }
  CHECK(renderer::poll_shader_changes(library, nullptr, nullptr, &swap, changed, &error) == 0);
  CHECK(shader->generation == 0);
  CHECK(renderer::poll_shader_changes(library, &swap, nullptr, nullptr, changed, &error) == 0);
  CHECK(shader->generation == 0);

  compile.open();
  swap.drain();
  CHECK(compile.hash_at_start == first_hash);
  CHECK(compile.hash_at_end == first_hash);  // the job ended on the module it started from

  // Idle, it holds the poll back in no place.
  CHECK(renderer::poll_shader_changes(library, &swap, &swap, &swap, changed, &error) == 1);
  CHECK_MESSAGE(error.empty(), error);
  REQUIRE(changed.size() == 1);
  CHECK(changed[0] == "held");
  CHECK(shader->generation == 1);
  CHECK(shader->hash != first_hash);
}
