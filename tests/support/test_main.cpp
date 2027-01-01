// Shared doctest entry point linked into every engine_<module>_tests executable.
//
// A main() of our own rather than DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN, for two reasons. The CPU
// baseline check of ADR-0031 has to be the first thing a binary of this tree does, and a test
// binary is a binary of this tree — the one that would otherwise be the first to meet a machine
// too old for the build, since `ctest` is what a new machine runs first. And a test is what takes
// the machine-wide GPU lock when it opens a GPU device (ADR-0049), which is decided here, once,
// for every test executable and every process one starts.
// engine-lint: allow-exceptions test harness
#define DOCTEST_CONFIG_IMPLEMENT
#include <core/platform/cpu_baseline.h>
#include <core/platform/crash.h>
#include <core/platform/process.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_temp_dir.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#ifndef ENGINE_TEST_GPU_LOCK_WAIT_S
#error "cmake/EngineTesting.cmake defines ENGINE_TEST_GPU_LOCK_WAIT_S, the queue budget of a test"
#endif

namespace {

std::string environment(const char* name) {
#if defined(_MSC_VER)
  char* value = nullptr;
  size_t size = 0;
  if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) return {};
  std::string out(value);
  std::free(value);
  return out;
#else
  const char* value = std::getenv(name);
  return value != nullptr ? std::string(value) : std::string{};
#endif
}

void set_environment(const char* name, const std::string& value) {
#if defined(_WIN32)
  (void)::SetEnvironmentVariableA(name, value.c_str());
  (void)_putenv_s(name, value.c_str());
#else
  (void)::setenv(name, value.c_str(), 1);
#endif
}

// The GPU lock (foundation/gpu_lock/device_hold.h, docs/subsystems/gpu_lock.md). A GPU device
// opened by this process or by any process it starts takes the machine-wide lock for as long as
// the device lives, so a test run holds the GPU for exactly the tests that use it and nobody has
// to wrap `ctest` in `tools/gpu-lock.ps1 run`. Set only when unset, so `0` in the environment
// turns it off for a run. Nothing but a test sets it: the owner's own engine-view and engine-host
// sessions never take the lock and never wait for it.
//
// And the deadline of every wait for it in this test's tree: now plus the queue budget, which
// CMake also adds to the TIMEOUT of every test that can wait (cmake/EngineModule.cmake), so a
// test that runs out of queue ends with its own message and exit code 75, reported as skipped (1
// and failed when a case had failed: `end_of_a_run_that_gave_up`), before CTest's timeout could
// make it look like a hang. Always this test's own: a deadline inherited from whatever started the
// test would be somebody else's budget.
void take_part_in_the_gpu_lock() {
  if (environment("ENGINE_GPU_LOCK_ON_DEVICE").empty()) {
    set_environment("ENGINE_GPU_LOCK_ON_DEVICE", "1");
  }
  const long long deadline =
      static_cast<long long>(std::time(nullptr)) + (ENGINE_TEST_GPU_LOCK_WAIT_S);
  set_environment("ENGINE_GPU_LOCK_WAIT_UNTIL", std::to_string(deadline));
}

// No test reads the machine's material pack (docs/subsystems/materials.md, "Where the hosts find
// it"; T103). The default lookup is a host's whatever its derived-data root, so a load in this
// process, or in any `engine-view`, `engine-host` or `engine-content` it starts, would otherwise
// draw with whatever pack this checkout has fetched or generated, and a test would pass or fail by
// the machine. `materials::default_pack_dir` answers none while this is `0`; a test that wants a
// pack names one, or holds `test::ScopedEnv(k_default_materials_env, "1")` for its case. Always
// set, never inherited: a developer's shell does not decide what a test reads.
void read_no_default_materials() { set_environment(engine::test::k_default_materials_env, "0"); }

// No test plays through the machine's speakers (S112-3; docs/subsystems/audio.md, "No test opens
// the speakers"): every engine-view a case starts inherits this, and its `--audio auto` answers
// the null backend however it was started — a window, `--interactive`, a game module. Always set,
// never inherited, like the pack's switch.
void open_no_audio_device() { set_environment(engine::test::k_audio_auto_env, "null"); }

// No test keeps a pipeline cache of its own (T239; test_environment.h, `k_pipeline_cache_env`):
// every device this process or a child opens makes its pipelines with none, so nothing writes the
// checkout's `ddc/pipeline-cache/` — unless the run names one directory for all its suites
// (`k_test_pipeline_cache_env`, T269), and then every device keeps its cache there, in this
// executable's own file, whatever its options name. Always set, never inherited, like the switches
// above.
void keep_the_runs_pipeline_cache(const char* program) {
  set_environment(
      engine::test::k_pipeline_cache_env,
      engine::test::pipeline_cache_switch(environment(engine::test::k_test_pipeline_cache_env),
                                          program != nullptr ? program : ""));
}

// A test's label against its devices (roadmap T170; foundation/gpu_lock/device_hold.h). The
// configure gives a test labelled `gpu` ENGINE_TEST_DEVICES=report; here it becomes a file in a
// scratch directory of this run's own, which `gfx::Device::create` in this process or any process
// it starts writes a line to. A run that passed and left no file never tried to open a device, and
// says so: a report, never a failure, since a part may hold only CPU cases and a weaker machine's
// skips can end a case before it asks. `forbidden` (a test without the label) is device_hold's to
// enforce and needs nothing here.
struct DeviceReport {
  std::optional<engine::test::TempDir> dir;
  std::string marker;

  void begin() {
    if (environment("ENGINE_TEST_DEVICES") != "report") return;
    dir.emplace("devices");
    marker = dir->file("opened");
    set_environment("ENGINE_TEST_DEVICES", marker);
  }

  void end(int code) const {
    if (marker.empty() || code != 0) return;
    std::error_code ec;
    if (std::filesystem::exists(std::filesystem::path(marker), ec)) return;
    std::fprintf(stderr,
                 "engine-test: labelled gpu and opened no device: nothing in this test's tree "
                 "called gfx::Device::create (docs/ci/what-to-run.md, \"Tests that open no "
                 "device\")\n");
  }
};

// The proof that a process runs under a test's main (roadmap T181; docs/subsystems/apps.md,
// "Running as a weaker card"): `ENGINE_TEST_RUN` names a scratch directory this main made and
// removes as it returns, so `engine-view` honours `ENGINE_GFX_TEST_DEVICE` only while the test that
// started it is alive. Always this run's own, never inherited, as the variables above.
struct TestRun {
  std::optional<engine::test::TempDir> dir;

  // The directory is also where a process of the run leaves word that it gave up on the GPU lock
  // (`platform::say_it_gave_up`). It is new with the run, so no word in it is an earlier run's;
  // where it cannot be made the variable is empty, no word is left, and every failure counts.
  void begin() {
    dir.emplace("run");
    set_environment(engine::platform::k_env_test_run, dir->path());
  }
};

// **A run that has seen a failure never ends as a skip** (roadmap T423;
// docs/subsystems/gpu_lock.md, "Failed beats skipped"). A wait for the GPU lock that runs out ends
// this process from inside whatever case was asking, on whatever thread, with `_Exit`: doctest
// never returns, so its count of failures never became an exit code and its summary was never
// printed, and 75 said "skipped" over a case that had failed. This is the run's account as far as
// it had got: a listener writes it, and `end_of_a_run_that_gave_up`, which the lock's code asks for
// the exit code, reads it.
//
// Atomics of our own rather than doctest's counters, which are private to its implementation, are
// partly plain integers, and count a case only once it has ended. At namespace scope because
// doctest deletes its listeners before `run()` returns.
struct RunAccount {
  std::atomic<int> cases_ended{0};
  std::atomic<int> cases_failed{0};           // of those
  std::atomic<const char*> current{nullptr};  // the case in progress; doctest owns the name
  std::atomic<bool> current_failed{false};    // something that counts has failed in it
  std::atomic<int> failures_left{0};          // failed asserts it may have before one counts
  std::atomic<bool> allows_failures{false};   // it is may_fail, should_fail or expected_failures
  std::atomic<const char*> first_failed{nullptr};
  std::atomic<int> asking{0};          // failures between their look for a give-up and their count
  std::atomic<bool> unwinding{false};  // see `note_an_exception_in_flight`
  std::atomic<bool> ended{false};      // doctest has printed its summary
};
RunAccount g_run;
thread_local bool t_unwinding = false;      // it is this thread that set `g_run.unwinding`
thread_local bool t_after_give_up = false;  // what this thread saw fail came after a give-up

// Ends the run for a child that gave up, whose word was found: does not return in a process that
// takes part in the lock, and in another no word is ever found.
void end_as_the_give_up() noexcept {
  t_after_give_up = true;
  std::fflush(stderr);
  engine::platform::end_with_a_child_that_gave_up(engine::platform::k_exit_gpu_lock_gave_up);
}

// `platform::set_before_a_wait`'s. **An exception on its way out of a case is judged here**, at the
// first wait of its unwinding: doctest tells the listener of it only when the case has unwound, and
// by then `~Process` has waited for the child, up to the whole of its wait for the lock, and a
// child that gave up in that time has ended this process. A child that had given up already is the
// exception's cause, and the run ends here; otherwise the exception came first. It is not counted
// yet, for a test may still catch it; `end_of_a_run_that_gave_up` counts it if the run ends before
// anybody does.
void note_an_exception_in_flight() noexcept {
  if (std::uncaught_exceptions() == 0) {
    if (t_unwinding) g_run.unwinding.store(false);
    t_unwinding = false;
    return;
  }
  if (t_unwinding || g_run.allows_failures.load()) return;
  if (engine::platform::Process::any_gave_up()) end_as_the_give_up();
  t_unwinding = true;
  g_run.unwinding.store(true);
}

void no_exception_in_flight() noexcept {
  t_unwinding = false;
  g_run.unwinding.store(false);
}

// `failures_left` for a case decorated may_fail or should_fail: whether what fails in it is a
// failure is known only at its end.
constexpr int k_decided_at_its_end = std::numeric_limits<int>::max();

void note_failure() noexcept {
  const char* none = nullptr;
  (void)g_run.first_failed.compare_exchange_strong(none, g_run.current.load());
  g_run.current_failed.store(true);
}

// Counts a failure, unless it is the run's first and a child has given up: then false, and the
// caller says what failed and ends the run.
//
// **The first failure of a run asks first whether a child has said that it gave up**: a case that
// speaks to its host over a socket learns of the host's give-up as a connection that dropped, and
// its REQUIRE is that give-up's shadow and not a failure. The host leaves its word before the
// connection drops, so this decides at once and waits for nobody: no word, and the failure came
// first. Later failures ask nothing: the run is a failed one already.
bool count_a_failure() noexcept {
  // `asking` closes the moment between the look and the count: a run that ends in it for a give-up
  // on another thread waits for the count (`end_of_a_run_that_gave_up`).
  g_run.asking.fetch_add(1);
  const bool first = !g_run.current_failed.load() && g_run.cases_failed.load() == 0;
  const bool counts = !first || !engine::platform::Process::any_gave_up();
  if (counts) note_failure();
  g_run.asking.fetch_sub(1);
  return counts;
}

// Called for every assert, passed or failed, from the thread that made it, before doctest throws
// for a REQUIRE. A WARN never counts, and neither does what a decorator allows. `what` is the
// assert's own text, for doctest has not printed it when the run ends here.
void note_assert(bool failed, doctest::assertType::Enum at, const char* file, int line,
                 const char* what, const char* values) noexcept {
  if (!failed || (at & doctest::assertType::is_warn) != 0) return;
  if (g_run.failures_left.load() > 0 && g_run.failures_left.fetch_sub(1) > 0) return;
  if (count_a_failure()) return;
  std::fprintf(stderr,
               "engine-test: what failed at %s:%d is not counted: a process this one started had "
               "given up on the GPU lock before it. It was: %s  %s\n",
               file, line, what, values);
  end_as_the_give_up();
}

// **A case that dies of a fault says where** (roadmap T526; docs/subsystems/platform.md, "What a
// dying test prints"). For the length of each case doctest stands its own fault handlers over the
// engine's: its report names the signal and the case, on stdout, and no address, module or thread.
// So the engine's line goes in front of doctest's handlers, with the case named beside it on
// stderr, and doctest then reports and ends the process as it always has.
//
// The case's name, file and line are kept as text of our own, because a fault's handler reads them
// and may ask nothing of doctest. Two buffers, so the one a handler may be reading is not the one
// being written.
class FaultNote {
 public:
  void set(const char* name, const char* file, unsigned line) noexcept {
    char* text = text_[next_];
    next_ ^= 1;
    (void)std::snprintf(text, k_size, "engine-test: the case that was running: \"%s\" at %s:%u",
                        name, file, line);
    engine::platform::set_fault_note(text);
  }
  void clear() noexcept { engine::platform::set_fault_note(nullptr); }

 private:
  static constexpr size_t k_size = 1024;
  char text_[2][k_size] = {};
  unsigned next_ = 0;
};
FaultNote g_fault_note;
doctest::detail::funcType g_body = nullptr;  // the case in progress, as it was registered

// What doctest calls in the place of a case's body, once a pass of it. doctest installs its
// handlers right before that call and tells nobody, so there is no earlier place to be after them;
// it takes them out, and the engine's line with them, when the pass has ended.
void run_the_body() {
  (void)engine::platform::report_faults_before_others();
  g_body();
}

// The registered case that a listener is handed for `test_case_start`: doctest passes the object
// it is about to run, which it holds as const and which is not.
doctest::detail::TestCase& registered(const doctest::TestCaseData& data) {
  return const_cast<doctest::detail::TestCase&>(
      static_cast<const doctest::detail::TestCase&>(data));
}

class RunListener : public doctest::IReporter {
 public:
  explicit RunListener(const doctest::ContextOptions&) {}
  void report_query(const doctest::QueryData&) override {}
  void test_run_start() override {}
  void test_run_end(const doctest::TestRunStats&) override {
    g_run.ended.store(true);
    g_run.first_failed.store(nullptr);  // doctest's to free from here on; its summary has it
  }
  void test_case_start(const doctest::TestCaseData& data) override {
    const bool either = data.m_may_fail || data.m_should_fail;
    g_run.allows_failures.store(either || data.m_expected_failures > 0);
    no_exception_in_flight();
    g_run.failures_left.store(either ? k_decided_at_its_end : data.m_expected_failures);
    g_run.current_failed.store(false);
    g_run.current.store(data.m_name);
    g_fault_note.set(data.m_name, data.m_file.c_str(), data.m_line);
    running_ = &registered(data);
    g_body = running_->m_test;
    running_->m_test = &run_the_body;
  }
  void test_case_reenter(const doctest::TestCaseData&) override { no_exception_in_flight(); }
  void test_case_end(const doctest::CurrentTestCaseStats& stats) override {
    if (running_ != nullptr) running_->m_test = g_body;
    running_ = nullptr;
    g_fault_note.clear();
    if (!stats.testCaseSuccess) {
      note_failure();
      g_run.cases_failed.fetch_add(1);
    }
    g_run.cases_ended.fetch_add(1);
    // After the counts, so a give-up on another thread finds the failure in one place or the other.
    g_run.current.store(nullptr);
    g_run.current_failed.store(false);
  }
  void test_case_exception(const doctest::TestCaseException& data) override {
    // doctest reports a crash here too, from its signal handler or exception filter. No child's
    // give-up makes this process crash, so it counts whatever a child said and whatever a decorator
    // allows, and nothing is looked up in a process that is already broken.
    if (data.is_crash) {
      note_failure();
      return;
    }
    // doctest weighs an exception against all three decorators at the case's end.
    if (g_run.allows_failures.load()) return;
    if (g_run.unwinding.load()) {
      note_failure();  // judged at the first wait of its unwinding: it came before any give-up
      return;
    }
    if (count_a_failure()) return;
    std::fprintf(stderr,
                 "engine-test: an exception is not counted: a process this one started had given "
                 "up on the GPU lock before it. It was: %s\n",
                 data.error_string.c_str());
    end_as_the_give_up();
  }
  void subcase_start(const doctest::SubcaseSignature&) override {}
  void subcase_end() override {}
  void log_assert(const doctest::AssertData& data) override {
    note_assert(data.m_failed, data.m_at, data.m_file, data.m_line, data.m_expr,
                data.m_threw ? data.m_exception.c_str() : data.m_decomp.c_str());
  }
  // FAIL and FAIL_CHECK are messages to doctest, not asserts; MESSAGE is one of a WARN's severity.
  void log_message(const doctest::MessageData& data) override {
    note_assert(true, data.m_severity, data.m_file, data.m_line, data.m_string.c_str(), "");
  }
  void test_case_skipped(const doctest::TestCaseData&) override {}

 private:
  doctest::detail::TestCase* running_ = nullptr;
};

// The exit code of a run that ends here because a wait for the GPU lock ran out, and one line that
// stands where doctest's summary would have been. **The line must not hold doctest's own
// "[doctest] test cases:"**: tools/lib/Gate.psm1 reads a record with that string as a run that
// finished.
engine::i32 end_of_a_run_that_gave_up() noexcept {
  // Another thread's failure is between its look for a give-up and its count: the time of one look
  // at a file a child. This thread is never in there itself.
  while (g_run.asking.load() > 0)
    std::this_thread::yield();
  // An exception on its way out of the case that no give-up had come before is a failure doctest
  // has not heard of. This thread's: one judged at the first wait of its unwinding, or one a
  // destructor opened a device under, whose own wait this is. Another thread's: one judged there.
  const bool mine = std::uncaught_exceptions() > 0 &&
                    (t_unwinding || (!t_after_give_up && !g_run.allows_failures.load()));
  const bool others = !t_unwinding && g_run.unwinding.load();
  const bool threw = !g_run.current_failed.load() && (mine || others);
  if (threw) note_failure();
  const bool in_case_failed = g_run.current_failed.load();
  const int failed = g_run.cases_failed.load();
  const engine::i32 code =
      in_case_failed || failed > 0 ? EXIT_FAILURE : engine::platform::k_exit_gpu_lock_gave_up;
  const char* current = g_run.current.load();
  const char* first = g_run.first_failed.load();
  const bool ended = g_run.ended.load();
  std::fprintf(
      stderr,
      "engine-test: a wait for the GPU lock ran out %s%s%s, and this test ends here with exit %d "
      "(%s). Cases ended: %d, of them failed: %d%s%s%s. %s\n",
      current != nullptr ? "in the middle of the case \"" : "", current != nullptr ? current : "",
      current == nullptr ? "outside any case"
      : in_case_failed   ? "\", which had failed already"
                         : "\", which neither passed nor failed",
      static_cast<int>(code), code == EXIT_FAILURE ? "failed" : "not run to its end: a skip",
      g_run.cases_ended.load(), failed, first != nullptr ? "; the first failure was in \"" : "",
      first != nullptr ? first : "", first != nullptr ? "\"" : "",
      ended ? "doctest's summary is above."
            : "No doctest summary follows: it is printed at the end of a run, and this one has "
              "none.");
  if (threw) {
    std::fputs(
        "engine-test: what failed in that case is an exception on its way out of it, thrown before "
        "the wait ran out; doctest had not caught it yet, so its text is lost\n",
        stderr);
  }
  return code;
}

// One case of this executable, by name (roadmap T524; test_environment.h, `k_test_case_env`). What
// it is for is a case behind a sanitizer's first report, which ends the process where it stands:
// each case therefore says that it begins as it begins, so the count of the cases that ran is in the
// log of a test that never came to its end. No case at all is exit 0 here, since of the tests a run
// selects only the ones that hold the case can run it: whether any did is the run's to judge.
int g_cases_begun = 0;

class NamedCaseListener : public doctest::IReporter {
 public:
  explicit NamedCaseListener(const doctest::ContextOptions&) {}
  void report_query(const doctest::QueryData&) override {}
  void test_run_start() override {}
  void test_run_end(const doctest::TestRunStats&) override {}
  void test_case_start(const doctest::TestCaseData& data) override {
    ++g_cases_begun;
    std::fprintf(stderr, "engine-test: case %d begins: %s\n", g_cases_begun, data.m_name);
    std::fflush(stderr);
  }
  void test_case_reenter(const doctest::TestCaseData&) override {}
  void test_case_end(const doctest::CurrentTestCaseStats&) override {}
  void test_case_exception(const doctest::TestCaseException&) override {}
  void subcase_start(const doctest::SubcaseSignature&) override {}
  void subcase_end() override {}
  void log_assert(const doctest::AssertData&) override {}
  void log_message(const doctest::MessageData&) override {}
  void test_case_skipped(const doctest::TestCaseData&) override {}
};

// Whether the command line has a `--test-case` of its own, in any of doctest's spellings of it. Two
// such filters are an either-or to doctest, so a named case would be run beside the test's own.
bool names_its_own_cases(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    std::string_view word(argv[i]);
    if (!word.starts_with('-')) continue;
    while (word.starts_with('-')) word.remove_prefix(1);
    if (word.starts_with("dt-")) word.remove_prefix(3);
    if (word.starts_with("test-case=") || word.starts_with("tc=")) return true;
  }
  return false;
}

int run_named_case(int argc, char** argv, const std::string& pattern) {
  if (names_its_own_cases(argc, argv)) {
    std::fprintf(stderr,
                 "engine-test: %s is set, and this test's command line names its cases itself: "
                 "ran none\n",
                 engine::test::k_test_case_env);
    return 0;
  }
  doctest::registerReporter<NamedCaseListener>("engine_named_case", 1, /*isReporter=*/false);
  doctest::Context context(argc, argv);
  context.addFilter("test-case", pattern.c_str());
  const int code = context.run();
  std::fprintf(stderr, "engine-test: %s '%s': ran %d case(s)\n", engine::test::k_test_case_env,
               pattern.c_str(), g_cases_begun);
  return code;
}

}  // namespace

REGISTER_LISTENER("engine_run_account", 0, RunListener);

int main(int argc, char** argv) {
  engine::platform::require_cpu_baseline();
  (void)engine::platform::set_gave_up_exit(&end_of_a_run_that_gave_up);
  (void)engine::platform::set_before_a_wait(&note_an_exception_in_flight);
  take_part_in_the_gpu_lock();
  read_no_default_materials();
  open_no_audio_device();
  keep_the_runs_pipeline_cache(argc > 0 ? argv[0] : nullptr);
  TestRun run;
  run.begin();
  DeviceReport devices;
  devices.begin();
  const std::string only = environment(engine::test::k_test_case_env);
  if (!only.empty()) {
    set_environment(engine::test::k_test_case_env, "");
    // No `devices.end`: one case that opened no device says nothing of the test's label.
    return run_named_case(argc, argv, only);
  }
  const int code = doctest::Context(argc, argv).run();
  devices.end(code);
  return code;
}
