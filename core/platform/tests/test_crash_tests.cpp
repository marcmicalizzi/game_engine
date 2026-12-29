// What a test executable that dies of a fault leaves behind (roadmap T526;
// docs/subsystems/platform.md, "What a dying test prints"). Each case starts
// `engine_platform_crash_probe`, a test executable with the shared test main, with one case that
// dies on request, and reads its stderr, doctest's own report and how it ended. No device.
//
// doctest's report goes to a file of this case's scratch directory (`--out`), so everything that
// comes through the pipe is the child's stderr.
//
// Under a sanitizer (ENGINE_FAULT_UNDER_SANITIZER) the engine installs nothing and puts nothing in
// front of doctest: there the child still has to die, and no line of the engine's joins the
// runtime's report.

#include <core/base/types.h>
#include <core/platform/crash.h>
#include <core/platform/process.h>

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

struct Ended {
  i32 code = 0;  // `Process::wait`'s: -1 for a child that died of a signal
  std::string stderr_text;
  std::string report;  // doctest's
};

bool holds(const std::string& text, std::string_view what) {
  return text.find(what) != std::string::npos;
}

// `name` is doctest's filter: one case, or several with commas between, run in the file's order.
Ended run_case(const std::string& name) {
  const std::string exe = test::app_path(ENGINE_PLATFORM_CRASH_PROBE_PATH);
  REQUIRE_MESSAGE(test::path_exists(exe), exe);
  const test::TempDir dir("test_crash");
  // The probe's test main makes scratch of its own, and a run that dies removes none of it: it goes
  // inside this case's, which does.
  const test::ScopedEnv scratch_tmp("TMP", dir.path());
  const test::ScopedEnv scratch_temp("TEMP", dir.path());
  const test::ScopedEnv scratch_tmpdir("TMPDIR", dir.path());
  const std::string filter = "--test-case=" + name;
  const std::string out = "--out=" + dir.file("report.txt");
  const std::string_view argv[] = {exe, filter, out};
  platform::Process p;
  std::string error;
  REQUIRE_MESSAGE(p.spawn(argv, &error, /*merge_stderr=*/true), error);
  p.close_stdin();
  Ended ended;
  p.read_all(ended.stderr_text);
  ended.code = p.wait();
  std::ifstream in(dir.file("report.txt"), std::ios::binary);
  ended.report.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return ended;
}

// The child died and doctest said so; answers whether there is a line of the engine's to read.
bool check_died(const Ended& ended) {
#if ENGINE_FAULT_UNDER_SANITIZER
  MESSAGE("the line is not looked for: in a sanitizer build the runtime reports the fault");
  REQUIRE(ended.code != 0);
  CHECK_FALSE(holds(ended.stderr_text, "engine: fatal:"));
  return false;
#else
  // The end is doctest's, as before T526: exit 1 on Windows, and elsewhere the signal.
  constexpr i32 k_died = ENGINE_PLATFORM_WINDOWS ? 1 : -1;
  REQUIRE(ended.code == k_died);
  CHECK(holds(ended.report, "FATAL ERROR: test case CRASHED: "));
  return true;
#endif
}

// The fault's line, without its newline, or "": the first of them, and there is never a second.
std::string fault_line(const Ended& ended) {
  constexpr std::string_view k_lead = "engine: fatal: ";
  const usize at = ended.stderr_text.find(k_lead);
  if (at == std::string::npos) return {};
  CHECK(ended.stderr_text.find(k_lead, at + 1) == std::string::npos);
  CHECK((at == 0 || ended.stderr_text[at - 1] == '\n'));
  return ended.stderr_text.substr(at, ended.stderr_text.find('\n', at) - at);
}

void check_names_the_case(const Ended& ended, const std::string& name) {
  // The case by name, file and line, a line of its own before the fault's.
  const usize at =
      ended.stderr_text.find("engine-test: the case that was running: \"" + name + "\" at ");
  const bool named = at != std::string::npos;
  CHECK(named);
  if (!named) return;
  const std::string line = ended.stderr_text.substr(at, ended.stderr_text.find('\n', at) - at);
  CHECK(holds(line, "crash_probe.cpp:"));
}

}  // namespace

TEST_CASE("test crash: a case that dies of a fault names itself and the fault's place") {
  const std::string name = "writes through a bad pointer";
  const Ended ended = run_case(name);
  INFO("the probe's stderr: " << ended.stderr_text);
  INFO("doctest's report: " << ended.report);
  if (!check_died(ended)) return;
  check_names_the_case(ended, name);
  const std::string line = fault_line(ended);
  MESSAGE(line);
  // What, the address, the instruction as module plus offset, the thread and a stack.
  CHECK(holds(line, "writing 0x10 at engine_platform_crash_probe"));
  CHECK(holds(line, "(main)"));
  CHECK(holds(line, "passed on; stack: engine_platform_crash_probe"));
}

// doctest puts its handlers in anew for every case and every pass of one, so the engine's have to
// go in front of them anew: with an install made once, only the first pass of a run would have the
// line, and every case above would still hold.
TEST_CASE("test crash: a case that dies after another has passed names itself and the place") {
  const std::string name = "writes through a bad pointer";
  const Ended ended = run_case("passes," + name);
  INFO("the probe's stderr: " << ended.stderr_text);
  INFO("doctest's report: " << ended.report);
  if (!check_died(ended)) return;
  CHECK(holds(ended.report, "1 passed | 1 failed"));
  check_names_the_case(ended, name);
  const std::string line = fault_line(ended);
  CHECK(holds(line, "writing 0x10 at engine_platform_crash_probe"));
  CHECK(holds(line, "passed on; stack: engine_platform_crash_probe"));
}

TEST_CASE("test crash: a case that dies in its second subcase names itself and the place") {
  const std::string name = "writes through a bad pointer in its second subcase";
  const Ended ended = run_case(name);
  INFO("the probe's stderr: " << ended.stderr_text);
  INFO("doctest's report: " << ended.report);
  if (!check_died(ended)) return;
  CHECK(holds(ended.report, "the second faults"));
  check_names_the_case(ended, name);
  const std::string line = fault_line(ended);
  CHECK(holds(line, "writing 0x10 at engine_platform_crash_probe"));
  CHECK(holds(line, "passed on; stack: engine_platform_crash_probe"));
}

// A fault may be a driver's thread's, which doctest answers for as well.
TEST_CASE("test crash: a fault on another thread names that thread and the case") {
  const std::string name = "writes through a bad pointer on a thread";
  const Ended ended = run_case(name);
  INFO("the probe's stderr: " << ended.stderr_text);
  INFO("doctest's report: " << ended.report);
  if (!check_died(ended)) return;
  check_names_the_case(ended, name);
  const std::string line = fault_line(ended);
  CHECK(holds(line, "writing 0x10 at engine_platform_crash_probe"));
  CHECK(holds(line, "\"crash-worker\""));
  CHECK_FALSE(holds(line, "(main)"));
}

TEST_CASE("test crash: a case that aborts names itself and the call's stack") {
  const Ended ended = run_case("aborts");
  INFO("the probe's stderr: " << ended.stderr_text);
  INFO("doctest's report: " << ended.report);
  if (!check_died(ended)) return;
  check_names_the_case(ended, "aborts");
  const std::string line = fault_line(ended);
  CHECK(holds(line, "abort()"));
  CHECK(holds(line, "engine_platform_crash_probe"));
}

// On Windows a handler of its own answers, on the thread that runs the cases; on Linux it is the
// abort's, and the line still says which of the two it was.
TEST_CASE("test crash: a case that terminates names itself and says so") {
  const Ended ended = run_case("terminates");
  INFO("the probe's stderr: " << ended.stderr_text);
  INFO("doctest's report: " << ended.report);
  if (!check_died(ended)) return;
  check_names_the_case(ended, "terminates");
  const std::string line = fault_line(ended);
  CHECK(holds(line, "std::terminate()"));
  CHECK(holds(line, "passed on; stack: "));
  CHECK(holds(line, "engine_platform_crash_probe"));
}

// The line is lost, being what the second fault stopped, and its end says so; what doctest says and
// how the run ends are not. Without the mark the case would hold with nothing of the engine's in
// front of doctest at all.
TEST_CASE("test crash: a fault inside the engine's own line still reaches doctest") {
  const Ended ended = run_case("faults again inside the engine's own line");
  INFO("the probe's stderr: " << ended.stderr_text);
  INFO("doctest's report: " << ended.report);
  if (!check_died(ended)) return;
  CHECK_FALSE(holds(ended.stderr_text, "engine: fatal:"));
  CHECK(holds(ended.stderr_text, "; cut short by a second fault\n"));
}

namespace {

// The first fault goes on to a handler that never returns, and a second thread fails meanwhile: it
// waits, and then ends the process as that failure would have, with `windows_code` there and by its
// signal elsewhere. About ten seconds a case, which is the wait's bound; the probe's own limit is a
// minute, so a wait with no bound is a red here and not a hang.
void check_the_second_ends_it(const std::string& name, u32 windows_code) {
#if ENGINE_FAULT_UNDER_SANITIZER
  (void)name;
  (void)windows_code;
  MESSAGE("not run: in a sanitizer build nothing of the engine's stands there to wait");
#else
  constexpr i32 k_ran_out_of_time = 98;
  const i32 code = ENGINE_PLATFORM_WINDOWS ? static_cast<i32>(windows_code) : -1;
  const Ended ended = run_case(name);
  INFO("the probe's stderr: " << ended.stderr_text);
  REQUIRE(ended.code != k_ran_out_of_time);
  CHECK(ended.code == code);
  check_names_the_case(ended, name);
  CHECK(holds(fault_line(ended), "writing 0x10 at engine_platform_crash_probe"));
#endif
}

}  // namespace

// Where the engine's first set answers the second failure: an invalid parameter's code.
TEST_CASE("test crash: a second thread's failure ends a run whose first fault does not") {
  check_the_second_ends_it("fails on a second thread while the first stands still", 0xC0000409u);
}

// Where the second is a fault as the first was. Handed on as well, it would stand in the same
// handler, as it could at a lock of doctest's that the first thread holds.
TEST_CASE("test crash: a second thread's fault is not handed on, and ends the run") {
  check_the_second_ends_it("faults on a second thread while the first stands still", 0xC0000005u);
}

// The other half: a run that lives prints nothing of this, whatever faults were handled in it.
TEST_CASE("test crash: a run that does not die prints no line of it") {
#if ENGINE_PLATFORM_WINDOWS && !ENGINE_FAULT_UNDER_SANITIZER
  const std::string names[] = {"passes", "handles a fault of its own"};
#else
  // Only Windows has a fault that a frame handles, and a sanitizer may take it for an error.
  MESSAGE("no case that handles a fault of its own on this system or in a sanitizer build");
  const std::string names[] = {"passes"};
#endif
  for (const std::string& name : names) {
    CAPTURE(name);
    const Ended ended = run_case(name);
    INFO("the probe's stderr: " << ended.stderr_text);
    CHECK(ended.code == 0);
    CHECK(holds(ended.report, "1 passed"));
    CHECK_FALSE(holds(ended.stderr_text, "engine: fatal:"));
    CHECK_FALSE(holds(ended.stderr_text, "engine-test: the case that was running"));
  }
}
