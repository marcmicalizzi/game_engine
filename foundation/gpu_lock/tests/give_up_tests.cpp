// What a test executable ends with when a wait for the GPU lock runs out part-way through its run
// (roadmap T423; docs/subsystems/gpu_lock.md, "Failed beats skipped"). Each case starts
// `engine_gpu_lock_give_up_probe`, a test executable with the shared test main, at a lock in this
// case's own scratch directory that somebody else holds, with a chosen run of cases, and reads the
// code and the output. No GPU, no wait: the deadline is past when the probe asks. (One case takes
// five seconds, the bound of the look an assert takes at a child that lives.)

#include <core/platform/process.h>
#include <core/time/time.h>
#include <foundation/gpu_lock/device_hold.h>
#include <foundation/gpu_lock/gpu_lock.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

using namespace engine;

namespace {

constexpr const char* k_gave_up = "gave up waiting for the GPU lock";
// doctest's summary, and the string tools/lib/Gate.psm1 takes for a run that finished.
constexpr const char* k_summary = "[doctest] test cases:";

std::string read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Ended {
  i32 code = -1;
  std::string output;
  bool says(std::string_view text) const { return output.find(text) != std::string::npos; }
};

// The probe's cases by name, comma-separated, in the order the probe's file has them.
Ended run_cases(const std::string& cases) {
  const std::string exe = test::app_path(ENGINE_GPU_LOCK_GIVE_UP_PROBE_PATH);
  REQUIRE_MESSAGE(test::path_exists(exe), exe);
  const test::TempDir dir("gpu_give_up");
  const std::string lock = dir.file("gpu.lock");
  const std::string theirs =
      R"({"owner":"astra-blender","purpose":"bake: desert","pid":4321,"started":")" +
      gpu_lock::format_iso8601_utc(time::wall_unix_ms() / 1000) + R"(","expires":")" +
      gpu_lock::format_iso8601_utc(time::wall_unix_ms() / 1000 + 600) + R"(","host":")" +
      gpu_lock::current_identity().host + R"("})";
  {
    std::ofstream out(lock, std::ios::binary | std::ios::trunc);
    out << theirs;
  }
  // The run around this one may have set these. The switch is off, so the probe takes no part in
  // the lock but where a case of its own says so, and its 75 does not end this test.
  const test::ScopedEnv on(gpu_lock::k_env_on_device, "0");
  const test::ScopedEnv owner("ENGINE_GPU_LOCK_OWNER", "");
  const test::ScopedEnv holder(gpu_lock::k_env_holder, "");
  const test::ScopedEnv hold_log(gpu_lock::k_env_log, "");
  const test::ScopedEnv alive(gpu_lock::k_env_alive, "");
  const test::ScopedEnv where("ENGINE_GIVE_UP_PROBE_LOCK", lock);
  // The probe's test main makes scratch of its own, and a run that gives up removes none of it: it
  // goes inside this case's, which does.
  const test::ScopedEnv scratch_tmp("TMP", dir.path());
  const test::ScopedEnv scratch_temp("TEMP", dir.path());
  const test::ScopedEnv scratch_tmpdir("TMPDIR", dir.path());

  const std::string filter = "--test-case=" + cases;
  const std::string_view argv[] = {exe, filter};
  platform::Process p;
  std::string error;
  REQUIRE_MESSAGE(p.spawn(argv, &error, /*merge_stderr=*/true), error);
  p.close_stdin();
  Ended ended;
  p.read_all(ended.output);
  ended.code = p.wait();
  CHECK(read_file(lock) == theirs);  // a give-up takes nothing and breaks nothing
  return ended;
}

// A run cut short by a give-up: its code, and an account in place of doctest's summary.
void check_cut_short(const Ended& run, i32 code) {
  CHECK_MESSAGE(run.code == code, run.output);
  CHECK_MESSAGE(run.says(k_gave_up), run.output);
  CHECK_MESSAGE(run.says("engine-test: a wait for the GPU lock ran out"), run.output);
  CHECK_MESSAGE(run.says("No doctest summary follows"), run.output);
  CHECK_MESSAGE(!run.says(k_summary), run.output);
  CHECK_MESSAGE(run.says("this test ends here with exit " + std::to_string(code)), run.output);
}

constexpr i32 k_failed = 1;
constexpr i32 k_skipped = gpu_lock::k_exit_gave_up;

}  // namespace

TEST_CASE("give up: a run in which a case has failed ends failed, not skipped") {
  const Ended run = run_cases("passes,fails,gives up");
  check_cut_short(run, k_failed);
  CHECK_MESSAGE(run.says("in the middle of the case \"gives up\", which neither passed nor failed"),
                run.output);
  CHECK_MESSAGE(
      run.says("Cases ended: 2, of them failed: 1; the first failure was in \"fails\"."),
      run.output);
}

TEST_CASE("give up: a run in which nothing has failed is still a skip") {
  const Ended first = run_cases("gives up");
  check_cut_short(first, k_skipped);
  CHECK_MESSAGE(first.says("Cases ended: 0, of them failed: 0."), first.output);
  const Ended later = run_cases("passes,gives up");
  check_cut_short(later, k_skipped);
  CHECK_MESSAGE(later.says("Cases ended: 1, of them failed: 0."), later.output);
}

TEST_CASE("give up: every way a case fails counts, the case in progress included") {
  for (const char* cases :
       {"fails by message,gives up", "throws,gives up", "should fail and does not,gives up",
        "fails then gives up", "expects one failure and gives up after two"}) {
    CAPTURE(cases);
    check_cut_short(run_cases(cases), k_failed);
  }
  CHECK(run_cases("fails then gives up").says("\"fails then gives up\", which had failed already"));
}

TEST_CASE("give up: what doctest would not have failed the run for does not count") {
  for (const char* cases :
       {"warns,gives up", "may fail and does,gives up", "should fail and does,gives up",
        "may fail then gives up", "expects one failure and gives up after it"}) {
    CAPTURE(cases);
    check_cut_short(run_cases(cases), k_skipped);
  }
}

TEST_CASE("give up: a wait on another thread ends the run by the same rule") {
  check_cut_short(run_cases("fails,gives up on a thread"), k_failed);
  check_cut_short(run_cases("passes,gives up on a thread"), k_skipped);
}

TEST_CASE("give up: a child's 75 ends the run by the same rule") {
  const Ended failed = run_cases("fails,waits for a child that gives up");
  check_cut_short(failed, k_failed);
  CHECK_MESSAGE(failed.says("something had failed in this one before that"), failed.output);
  const Ended skipped = run_cases("passes,waits for a child that gives up");
  check_cut_short(skipped, k_skipped);
  CHECK_MESSAGE(skipped.says("this one ends the same way"), skipped.output);
}

// The other way to be wrong: a case that asserts on an answer its child never gave would record a
// failure that is only the give-up seen early, and a busy card would turn the suite red.
TEST_CASE("give up: a child's missing answer is the give-up, not a failure of the case") {
  check_cut_short(run_cases("reads from a child that gives up"), k_skipped);
  check_cut_short(run_cases("writes to a child that gives up"), k_skipped);
  check_cut_short(run_cases("fails,reads from a child that gives up"), k_failed);
}

// The same where `Process` is never asked, as with a host spoken to over a socket: the case's own
// assert fails first, and asks before it counts.
TEST_CASE("give up: an assert that fails as a child gives up is not a failure of the case") {
  const Ended skipped = run_cases("loses the answer of a child that gives up");
  check_cut_short(skipped, k_skipped);
  CHECK_MESSAGE(skipped.says("is not counted"), skipped.output);
  const Ended failed = run_cases("fails,loses the answer of a child that gives up");
  check_cut_short(failed, k_failed);
  CHECK_MESSAGE(!failed.says("is not counted"), failed.output);
}

TEST_CASE("give up: an assert that fails beside a child that lives is a failure") {
  const Ended run = run_cases("fails beside a child that lives and gives up later");
  check_cut_short(run, k_failed);
  CHECK_MESSAGE(run.says("which had failed already"), run.output);
}

#if ENGINE_PLATFORM_WINDOWS
TEST_CASE("give up: a child on a private desktop ends the run by the same rule") {
  const Ended failed = run_cases("fails,runs a child that gives up on a desktop");
  if (failed.code == 10) {
    MESSAGE("not tried: this window station gives no private desktop\n" << failed.output);
    return;
  }
  check_cut_short(failed, k_failed);
  check_cut_short(run_cases("passes,runs a child that gives up on a desktop"), k_skipped);
}
#endif

TEST_CASE("give up: a run that ends by itself is doctest's, code and summary") {
  const Ended passed = run_cases("passes");
  CHECK_MESSAGE(passed.code == 0, passed.output);
  CHECK_MESSAGE(passed.says(k_summary), passed.output);
  CHECK_FALSE(passed.says("engine-test: a wait"));
  const Ended failed = run_cases("passes,fails");
  CHECK_MESSAGE(failed.code == k_failed, failed.output);
  CHECK_MESSAGE(failed.says(k_summary), failed.output);
  CHECK_FALSE(failed.says("engine-test: a wait"));
}
