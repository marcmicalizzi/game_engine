#pragma once

// An environment variable set for this test process and the processes it starts, and put back
// when the scope ends. For tests of behaviour an environment variable switches — the GPU lock's
// switch, path and deadline (foundation/gpu_lock/device_hold.h) — that must not leak into the
// next case of the same executable.
//
// Header-only, like the rest of tests/support; on Windows it sets both the C runtime's copy,
// which getenv reads, and the OS block, which is what CreateProcess hands a child.

#include <test_paths.h>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace engine::test {

// The switch the test main and the bench main set to `0` for every test, bench and child process,
// so none reads the machine's material pack (`materials::k_default_materials_env`, spelled here
// because this directory sits below every module; docs/subsystems/materials.md, "Where the hosts
// find it"). A test that wants the default lookup — one that builds a repository of its own with a
// pack in it — holds `ScopedEnv(k_default_materials_env, "1")` for its case.
inline constexpr const char* k_default_materials_env = "ENGINE_DEFAULT_MATERIALS";

// The switch the test main and the bench main set to `null` for every test, bench and child
// process, so engine-view's `--audio auto` never opens a real audio device under one (S112-3;
// `view::k_audio_auto_env`, spelled here for the same reason; docs/subsystems/audio.md, "No test
// opens the speakers"). An explicit `--audio <device>` is then the only way a case reaches them,
// and only the opt-in device test (`ENGINE_AUDIO_DEVICE_TEST=1`) may pass one.
inline constexpr const char* k_audio_auto_env = "ENGINE_AUDIO_AUTO";

// The switch the test main and the bench main set to `0` for every test, bench and child process,
// so no device keeps a pipeline cache (gfx.md, "The pipeline cache"; T239). An engine-view or
// engine-host a case starts with no `--ddc` or `ddc` of its own would otherwise read and rewrite
// `<checkout>/ddc/pipeline-cache/`, one file of tens of megabytes shared by every test process of
// every suite at once (AGENTS.md, "Test hygiene"). A case that tests the cache names a directory
// in its own scratch and holds `ScopedEnv(k_pipeline_cache_env, "1")` for the case.
inline constexpr const char* k_pipeline_cache_env = "ENGINE_PIPELINE_CACHE";

// **A run's one pipeline cache** (T269; gfx.md, "The pipeline cache"): a test run that starts
// several suites — the merge's gate — names one directory of its own here, outside every checkout
// and removed with the run's other scratch, so a heavy pipeline the first suite compiled is the
// next suite's from the cache rather than minutes of the card again (the traced water resolve with
// terrain cost gate b82 275 and 286 s, once a suite). Read by the test main alone.
inline constexpr const char* k_test_pipeline_cache_env = "ENGINE_TEST_PIPELINE_CACHE";

// **The one case a run asks for** (T524; docs/ci/one-case.md, "How the pattern reaches a case"): a
// doctest `--test-case` pattern, matched against a case's whole name, `*` and `?` its wildcards. A
// CTest test's command line is written by the configure, so a run hands the pattern to every test
// executable CTest starts by this variable. Read by the test main alone, which empties it before the
// first case, so that a test executable a case starts runs what its own command line says. Empty is
// the same as not set.
inline constexpr const char* k_test_case_env = "ENGINE_TEST_CASE";

// The value the test main gives `k_pipeline_cache_env` for every device this process and its
// children open: `0` (no cache, as every test had before T269) unless `run_dir` names an absolute
// directory, and then `<run_dir>/<program's name>`, one file per test executable however many
// presets, parts and suites run it — a device loads its executable's pipelines and not the run's
// whole set, and the hosts a test starts share their test's. `program` is the main's `argv[0]`.
inline std::string pipeline_cache_switch(std::string_view run_dir, std::string_view program) {
  if (run_dir.empty() || !std::filesystem::path(run_dir).is_absolute()) return "0";
  std::string name = std::filesystem::path(program).stem().string();
  if (name.empty()) name = "test";
  return (std::filesystem::path(run_dir) / name).generic_string();
}

// Sets `name` to `value` (empty removes it) and restores what it was.
class ScopedEnv {
 public:
  ScopedEnv(const char* name, const std::string& value)
      : name_(name), previous_(detail::environment(name)) {
    set(value);
  }
  ~ScopedEnv() { set(previous_); }
  ScopedEnv(const ScopedEnv&) = delete;
  ScopedEnv& operator=(const ScopedEnv&) = delete;

 private:
  void set(const std::string& value) {
#if defined(_WIN32)
    (void)::SetEnvironmentVariableA(name_, value.empty() ? nullptr : value.c_str());
    (void)_putenv_s(name_, value.c_str());
#else
    if (value.empty()) {
      (void)::unsetenv(name_);
    } else {
      (void)::setenv(name_, value.c_str(), 1);
    }
#endif
  }

  const char* name_;
  std::string previous_;
};

}  // namespace engine::test
