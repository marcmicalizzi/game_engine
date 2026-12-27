// Shared entry point linked into every engine_<module>_bench executable. The CPU baseline check
// of ADR-0031 runs first, like it does in every app's main and in the test main.
#include <core/platform/cpu_baseline.h>
#include <foundation/bench/bench.h>

#include <test_environment.h>

int main(int argc, char** argv) {
  engine::platform::require_cpu_baseline();
  // A bench is a test (AGENTS.md, "Test hygiene"): it reads no machine's material pack either
  // (test_main.cpp, `read_no_default_materials`; docs/subsystems/materials.md, "Where the hosts
  // find it"). Held for the whole run.
  [[maybe_unused]] const engine::test::ScopedEnv no_default_materials(
      engine::test::k_default_materials_env, "0");
  // Nor opens the speakers: `--audio auto` in any engine-view it starts is the null backend
  // (test_main.cpp, `open_no_audio_device`; docs/subsystems/audio.md, "No test opens the
  // speakers").
  [[maybe_unused]] const engine::test::ScopedEnv no_audio_device(engine::test::k_audio_auto_env,
                                                                 "null");
  // Nor keeps a pipeline cache, under the checkout or a test run's (test_main.cpp,
  // `keep_the_runs_pipeline_cache`): a bench reads no ENGINE_TEST_PIPELINE_CACHE.
  [[maybe_unused]] const engine::test::ScopedEnv no_pipeline_cache(
      engine::test::k_pipeline_cache_env, "0");
  // No `platform::set_gave_up_exit` here (roadmap T423): a benchmark that fails ends the run at
  // once (ENGINE_VERIFY, or run_main's 2), so when a wait for the GPU lock runs out nothing has
  // failed before it, and 75, a skip, is the truth. A harness that learns to go on after a failed
  // benchmark owes the hook the test main sets.
  return engine::bench::run_main(argc, argv);
}
