// engine_gpu_lock_give_up_probe: a test executable, linked to the shared test main like every
// other, whose cases pass, fail or give up waiting for the GPU lock on request. It is no test of
// CTest's: `give_up_tests.cpp` starts it with the cases it wants (`--test-case=fails,gives up`) and
// reads what the process ended with (roadmap T423). It opens no device.
//
// The cases run in the order they stand in this file, doctest's default, so one that has to come
// before a give-up stands above it. The lock is the one ENGINE_GIVE_UP_PROBE_LOCK names, held by
// nobody of this process; every wait here has its deadline in the past, so it runs out at its first
// look and no case sleeps for it. One case takes five seconds, and says why.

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
#include <fstream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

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
  // Until a write to a child that has gone returns false by itself (roadmap T422).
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
// of the give-up is a failed REQUIRE of its own. The child's hold log stands in for the connection,
// for it is written just before the child ends.
TEST_CASE("loses the answer of a child that gives up") {
  const Child child;
  const std::string log = lock_path() + ".child-log";
  const test::ScopedEnv logged(gpu_lock::k_env_log, log);
  platform::Process p;
  REQUIRE(p.spawn(child.argv));
  bool answered = true;
  for (int tries = 0; answered; ++tries) {
    if (tries == 6000) outlived("a minute with no word of the child's give-up");
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::ifstream in(log, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    answered = text.find("gave_up") == std::string::npos;
  }
  REQUIRE(answered);
  outlived("an assert on the answer of a child whose wait ran out");
}

// The failure is the case's own: the child holds a lock of its own and is well. The assert looks at
// it for the five seconds a child is given to end, and then counts.
TEST_CASE("fails beside a child that lives and gives up later") {
  {
    const test::ScopedEnv on(gpu_lock::k_env_on_device, "1");
    const std::string exe = test::app_path(ENGINE_GPU_LOCK_PROBE_PATH);
    const std::string other_lock = lock_path() + ".other";
    const std::string_view argv[] = {exe, "--lock", other_lock, "hold", "60000"};
    platform::Process p;
    REQUIRE(p.spawn(argv));
    CHECK(no());
    p.kill();
    (void)p.wait();
  }
  give_up();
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
