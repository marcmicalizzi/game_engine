// engine_gpu_lock_give_up_probe: a test executable, linked to the shared test main like every
// other, whose cases pass, fail or give up waiting for the GPU lock on request. It is no test of
// CTest's: `give_up_tests.cpp` starts it with the cases it wants (`--test-case=fails,gives up`) and
// reads what the process ended with (roadmap T423). It opens no device.
//
// The cases run in the order they stand in this file, doctest's default, so one that has to come
// before a give-up stands above it. The lock is the one ENGINE_GIVE_UP_PROBE_LOCK names, held by
// nobody of this process; every wait here has its deadline in the past, so it runs out at its first
// look and no case sleeps for it. Where the order of two processes matters, one waits for what the
// other has done, and no case rests on a clock but to end a run that has hung.

#include <core/platform/process.h>
#include <foundation/gpu_lock/device_hold.h>

#include <doctest/doctest.h>
#include <test_desktop.h>
#include <test_environment.h>
#include <test_paths.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/resource.h>
#endif

#if defined(_MSC_VER)
// "Unreachable code", from the optimizer: with `outlived` inlined, whatever a case would destroy
// after it is never reached, which is the point of it.
#pragma warning(disable : 4702)
#endif

using namespace engine;

namespace {

bool no() { return false; }

// A process that should have ended and did not: a code no other end here uses, so that no case of
// the reader's can take it for a failure or a skip.
void outlived(const char* what) {
  std::fprintf(stderr, "give-up probe: still running after %s\n", what);
  std::fflush(nullptr);
  std::_Exit(9);
}

std::string lock_path() {
  const std::string path = test::detail::environment("ENGINE_GIVE_UP_PROBE_LOCK");
  if (path.empty()) outlived("starting with no ENGINE_GIVE_UP_PROBE_LOCK");
  return path;
}

// This process's own wait, as gfx::Device::create makes it, with the deadline past.
void give_up() {
  gpu_lock::HoldConfig config;
  config.enabled = true;
  config.path = lock_path();
  config.self = gpu_lock::current_identity();
  config.self.holder_pid = 0;
  config.purpose = "give-up probe";
  config.wait_until_unix_s = 1;
  gpu_lock::DeviceHold hold;
  (void)hold.acquire(config);
  outlived("its own wait ran out");
}

// A child that gives up, and the switch that makes this process answer for it.
struct Child {
  test::ScopedEnv on{gpu_lock::k_env_on_device, "1"};
  test::ScopedEnv until{gpu_lock::k_env_wait_until, "1"};
  std::vector<std::string> args{test::app_path(ENGINE_GPU_LOCK_PROBE_PATH), "--lock", lock_path(),
                                "hold", "0"};
  std::vector<std::string_view> argv{args.begin(), args.end()};
};

// A child that does what its one case says once its input ends, and so when this process says: this
// probe again, which has a run and a directory of its own.
struct ToldChild {
  explicit ToldChild(const char* test_case)
      : args{test::detail::environment("ENGINE_GIVE_UP_PROBE_SELF"),
             std::string("--test-case=") + test_case},
        argv{args.begin(), args.end()} {}
  test::ScopedEnv on{gpu_lock::k_env_on_device, "1"};
  // This run's directory, for the child that leaves its word in it.
  test::ScopedEnv parents_run{"ENGINE_GIVE_UP_PROBE_PARENT_RUN",
                              test::detail::environment(platform::k_env_test_run)};
  std::vector<std::string> args;
  std::vector<std::string_view> argv;
};

void wait_to_be_told() {
  while (std::getchar() != EOF) {
  }
}

// Whether any process has left word in this run's directory that it gave up.
bool a_word_is_left() {
  std::error_code ec;
  const std::filesystem::path run = test::detail::environment(platform::k_env_test_run);
  for (std::filesystem::directory_iterator at(run, ec), end; !ec && at != end; at.increment(ec))
    if (at->path().filename().string().starts_with("gave-up-")) return true;
  return false;
}

// Until a child has given up, as its word says: a minute, and then this run has hung.
void wait_for_the_word() {
  for (int tries = 0; !a_word_is_left(); ++tries) {
    if (tries == 6000) outlived("a minute with no word of the child's give-up");
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

}  // namespace

TEST_CASE("passes") { CHECK_FALSE(no()); }

TEST_CASE("fails") { CHECK(no()); }

TEST_CASE("fails by message") { FAIL_CHECK("on request"); }

TEST_CASE("throws") { throw std::runtime_error("on request"); }

TEST_CASE("warns") { WARN(no()); }

TEST_CASE("may fail and does" * doctest::may_fail()) { CHECK(no()); }

TEST_CASE("should fail and does" * doctest::should_fail()) { CHECK(no()); }

TEST_CASE("should fail and does not" * doctest::should_fail()) { CHECK_FALSE(no()); }

TEST_CASE("fails then gives up") {
  CHECK(no());
  give_up();
}

TEST_CASE("may fail then gives up" * doctest::may_fail()) {
  CHECK(no());
  give_up();
}

TEST_CASE("expects one failure and gives up after it" * doctest::expected_failures(1)) {
  CHECK(no());
  give_up();
}

TEST_CASE("expects one failure and gives up after two" * doctest::expected_failures(1)) {
  CHECK(no());
  CHECK(no());
  give_up();
}

TEST_CASE("gives up") { give_up(); }

TEST_CASE("gives up on a thread") {
  std::thread worker([] { give_up(); });
  worker.join();
}

TEST_CASE("waits for a child that gives up") {
  const Child child;
  platform::Process p;
  REQUIRE(p.spawn(child.argv));
  p.close_stdin();
  (void)p.wait();
  outlived("a child's wait ran out");
}

// What an end-to-end case that talks to its child does: asks for a line. This one and the next do
// not assert that it came, so that `Process`'s own look is what ends them, and not the assert's
// ("loses the answer ...", below).
TEST_CASE("reads from a child that gives up") {
  const Child child;
  platform::Process p;
  REQUIRE(p.spawn(child.argv));
  std::string line;
  (void)p.read_line(line);
  outlived("reading from a child whose wait ran out");
}

TEST_CASE("writes to a child that gives up") {
#if !defined(_WIN32)
  // Not needed since roadmap T422: `write` keeps the signal of a refused write from its caller. Left
  // so that this case asks about the give-up alone, whatever becomes of the signal, which
  // core/platform/tests/process_tests.cpp holds.
  (void)std::signal(SIGPIPE, SIG_IGN);
#endif
  const Child child;
  platform::Process p;
  REQUIRE(p.spawn(child.argv));
  bool written = true;
  for (int tries = 0; written && tries < 1000; ++tries) {
    written = p.write("x\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  outlived("writing to a child whose wait ran out");
}

// A case that speaks to its child over a socket: `Process` is asked nothing, and what the case sees
// of the give-up is a failed REQUIRE of its own. The child's word stands in for the connection,
// which drops after it.
TEST_CASE("loses the answer of a child that gives up") {
  const Child child;
  platform::Process p;
  REQUIRE(p.spawn(child.argv));
  wait_for_the_word();
  const bool answered = no();
  REQUIRE(answered);
  outlived("an assert on the answer of a child whose wait ran out");
}

// The same with the child caught between its word and its end: it is still running when the assert
// fails, and would run until this process ends.
TEST_CASE("loses the answer of a child that has not ended yet") {
  const ToldChild child("told: leaves its word and stays");
  platform::Process p;
  REQUIRE(p.spawn(child.argv));
  wait_for_the_word();
  const bool answered = no();
  REQUIRE(answered);
  outlived("an assert on the answer of a child that had given up");
}

// The failure is the case's own and comes first: the child gives up when its input ends.
TEST_CASE("fails before its child gives up") {
  const ToldChild child("told: gives up");
  platform::Process p;
  REQUIRE(p.spawn(child.argv));
  CHECK(no());
  p.close_stdin();
  (void)p.wait();
  outlived("a child's wait ran out");
}

// The same by an exception. `~Process` ends the child's input and waits for it, and doctest would
// hear of the exception only after that.
TEST_CASE("throws before its child gives up") {
  const ToldChild child("told: gives up");
  platform::Process p;
  REQUIRE(p.spawn(child.argv));
  throw std::runtime_error("on request, before the child gave up");
}

TEST_CASE("throws after its child gave up") {
  const Child child;
  platform::Process p;
  REQUIRE(p.spawn(child.argv));
  wait_for_the_word();
  throw std::runtime_error("on request, for the child's answer");
}

// doctest hears of the abort in its own handler, with the child's word there to be found.
TEST_CASE("crashes after its child gave up") {
#if !defined(_WIN32)
  // No core file: the process still dies of its signal.
  const rlimit no_core{0, 0};
  (void)::setrlimit(RLIMIT_CORE, &no_core);
#endif
  const Child child;
  platform::Process p;
  REQUIRE(p.spawn(child.argv));
  wait_for_the_word();
  std::abort();
}

// A child started with no run named leaves no word: its give-up is read in its hold log. The
// failure counts, though the give-up came first.
TEST_CASE("fails after a child with no run gave up") {
  const Child child;
  const std::string log = lock_path() + ".child-log";
  platform::Process p;
  {
    const test::ScopedEnv logged(gpu_lock::k_env_log, log);
    const test::ScopedEnv no_run(platform::k_env_test_run, "");
    REQUIRE(p.spawn(child.argv));
  }
  for (int tries = 0;; ++tries) {
    if (tries == 6000) outlived("a minute with no line of the child's give-up");
    std::ifstream in(log, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (text.find("gave_up") != std::string::npos) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  CHECK(no());
  (void)p.wait();
  outlived("a child's wait ran out");
}

// A word in this run's directory that is no child's of this process explains nothing here.
TEST_CASE("fails beside a stranger's word") {
  const test::ScopedEnv on(gpu_lock::k_env_on_device, "1");
  {
    std::ofstream word(test::detail::environment(platform::k_env_test_run) + "/gave-up-1");
  }
  if (!a_word_is_left()) outlived("a word that was not written");
  CHECK(no());
  give_up();
}

// A child whose 75 this process waited for and wanted, as a test of the lock itself does: its
// give-up explains nothing after that, and its word goes with it.
TEST_CASE("fails after a child it let give up") {
  platform::Process p;
  {
    const Child child;
    REQUIRE(p.spawn(child.argv));
  }
  if (p.wait() != gpu_lock::k_exit_gave_up) outlived("a child that did not give up");
  if (a_word_is_left()) outlived("collecting a child whose word stayed");
  const test::ScopedEnv on(gpu_lock::k_env_on_device, "1");
  CHECK(no());
  give_up();
}

// What `ToldChild` starts, and nothing else does.
TEST_CASE("told: gives up") {
  wait_to_be_told();
  give_up();
}

TEST_CASE("told: leaves its word and stays") {
  {
    const test::ScopedEnv parents(platform::k_env_test_run,
                                  test::detail::environment("ENGINE_GIVE_UP_PROBE_PARENT_RUN"));
    platform::say_it_gave_up();
  }
  wait_to_be_told();
}

#if defined(_WIN32)
TEST_CASE("runs a child that gives up on a desktop") {
  const test::PrivateDesktop& desktop = test::private_desktop();
  if (!desktop.valid()) {
    MESSAGE("no desktop of its own here: " << desktop.error());
    std::fflush(nullptr);
    std::_Exit(10);  // give_up_tests.cpp says it was not tried
  }
  const Child child;
  std::string output;
  std::string error;
  int code = -1;
  REQUIRE_MESSAGE(test::run_on_desktop(desktop, child.argv, output, code, error), error);
  outlived("a child on a desktop gave up");
}
#endif
