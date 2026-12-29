#include <core/platform/process.h>

#include <doctest/doctest.h>

#include <cstdio>
#include <string>

#if !ENGINE_PLATFORM_WINDOWS
#include <signal.h>
#include <time.h>
#endif

using namespace engine;
using namespace engine::platform;

namespace {

#if ENGINE_PLATFORM_WINDOWS
const std::string_view k_echo[] = {"cmd.exe", "/c", "echo", "hello", "world"};
const std::string_view k_exit3[] = {"cmd.exe", "/c", "exit", "3"};
const std::string_view k_exit3_in_a_write[] = {"cmd.exe", "/c", "exit", "3"};
const std::string_view k_sort[] = {"sort"};
#else
const std::string_view k_echo[] = {"sh", "-c", "echo hello world"};
const std::string_view k_exit3[] = {"sh", "-c", "exit 3"};
const std::string_view k_exit3_in_a_write[] = {"sh", "-c", "head -c 1 >/dev/null; exit 3"};
const std::string_view k_sort[] = {"sort"};
#endif

}  // namespace

TEST_CASE("process: spawn, read a line, and collect the exit code") {
  Process p;
  std::string error;
  REQUIRE(p.spawn(k_echo, &error));
  CHECK(error.empty());
  CHECK(p.spawned());
  std::string line;
  REQUIRE(p.read_line(line));
  CHECK(line == "hello world");
  CHECK_FALSE(p.read_line(line));
  CHECK(p.wait() == 0);
  CHECK(p.wait() == 0);  // idempotent
}

TEST_CASE("process: piped input round-trips through a child") {
  Process p;
  REQUIRE(p.spawn(k_sort));
  CHECK(p.write("pear\napple\n"));
  CHECK(p.write("mango\n"));
  p.close_stdin();
  std::string line;
  REQUIRE(p.read_line(line));
  CHECK(line == "apple");
  REQUIRE(p.read_line(line));
  CHECK(line == "mango");
  REQUIRE(p.read_line(line));
  CHECK(line == "pear");
  CHECK_FALSE(p.read_line(line));
  CHECK(p.wait() == 0);
}

TEST_CASE("process: exit codes and read_all") {
  Process p;
  REQUIRE(p.spawn(k_exit3));
  std::string out;
  CHECK(p.read_all(out));
  CHECK(out.empty());
  CHECK(p.wait() == 3);
}

// Roadmap T422. The child is waited for before the write, so this is no race: its end of the pipe
// is closed every time. On Windows WriteFile fails and always did; on POSIX the same write raises
// SIGPIPE, whose default action ended this test executable before `write` could return. A process
// that ends so loses what doctest had still to print, so this case and the next say on stderr,
// which is not buffered, that they are about to write.
TEST_CASE("process: a write to a child that has exited returns false, and only that") {
  Process p;
  REQUIRE(p.spawn(k_exit3));
  REQUIRE(p.wait() == 3);
  std::fputs("process_tests: about to write to a child that has exited\n", stderr);
  CHECK_FALSE(p.write("nobody reads this\n"));
  CHECK_FALSE(p.write("nor this\n"));  // nor does a later one end the process
  CHECK(p.wait() == 3);
}

// The child goes while the write is under way: 4 MiB is more than a pipe holds on either platform,
// so the write cannot finish and ends when the child does. On Linux the call that was cut short
// returns the bytes it had placed and raises SIGPIPE all the same, so the signal has to be held off
// for every pass of the write's loop. There the child waits for a first byte before it goes, or it
// could be gone before the write began, which is the case above. On Windows it reads nothing and
// may be gone first; the write fails either way.
TEST_CASE("process: a write its child does not live to take returns false") {
  const std::string big(usize{4} << 20, 'x');
  Process p;
  REQUIRE(p.spawn(k_exit3_in_a_write));
  std::fputs("process_tests: about to write to a child that goes during the write\n", stderr);
  CHECK_FALSE(p.write(big));
  CHECK(p.wait() == 3);
}

#if !ENGINE_PLATFORM_WINDOWS
// The signal is kept from the one write and nothing else is changed: the calling thread's mask and
// the process's action for SIGPIPE are what they were, and a SIGPIPE the caller held blocked and
// pending before the write is still there after it.
TEST_CASE("process: a refused write leaves the caller's SIGPIPE as it was") {
  const auto blocked = [] {
    sigset_t mask;
    ::sigemptyset(&mask);
    REQUIRE(::pthread_sigmask(SIG_SETMASK, nullptr, &mask) == 0);
    return ::sigismember(&mask, SIGPIPE) == 1;
  };
  const auto pending = [] {
    sigset_t set;
    ::sigemptyset(&set);
    REQUIRE(::sigpending(&set) == 0);
    return ::sigismember(&set, SIGPIPE) == 1;
  };
  Process p;
  REQUIRE(p.spawn(k_exit3));
  REQUIRE(p.wait() == 3);

  struct sigaction before{};
  REQUIRE(::sigaction(SIGPIPE, nullptr, &before) == 0);
  // An ignored signal is inherited across exec, and under a parent that ignores this one the two
  // cases above pass with no guard at all.
  REQUIRE(before.sa_handler == SIG_DFL);
  REQUIRE_FALSE(blocked());
  CHECK_FALSE(p.write("x"));
  CHECK_FALSE(blocked());
  CHECK_FALSE(pending());
  struct sigaction after{};
  REQUIRE(::sigaction(SIGPIPE, nullptr, &after) == 0);
  CHECK(after.sa_handler == before.sa_handler);

  sigset_t pipe_set;
  ::sigemptyset(&pipe_set);
  ::sigaddset(&pipe_set, SIGPIPE);
  REQUIRE(::pthread_sigmask(SIG_BLOCK, &pipe_set, nullptr) == 0);
  CHECK_FALSE(p.write("x"));
  CHECK(blocked());
  CHECK_FALSE(pending());  // the write's own signal was taken off
  REQUIRE(::raise(SIGPIPE) == 0);
  CHECK_FALSE(p.write("x"));
  CHECK(pending());  // the caller's was not
  const timespec no_wait{};
  CHECK(::sigtimedwait(&pipe_set, nullptr, &no_wait) == SIGPIPE);
  REQUIRE(::pthread_sigmask(SIG_UNBLOCK, &pipe_set, nullptr) == 0);
}
#endif

TEST_CASE("process: spawn failure is reported, not fatal") {
  Process p;
  std::string error;
  const std::string_view argv[] = {"definitely-not-a-program-7f3a9c"};
  CHECK_FALSE(p.spawn(argv, &error));
  CHECK_FALSE(error.empty());
  CHECK_FALSE(p.spawned());
  CHECK(p.wait() == -1);
  Process q;
  CHECK_FALSE(q.spawn({}, &error));
}

// Roadmap T423. What asks for this code ends the process with it, so those cases start a test
// executable: foundation/gpu_lock/tests/give_up_tests.cpp.
TEST_CASE("process: a give-up's exit code is 75 unless a hook says otherwise") {
  const GaveUpExit before = set_gave_up_exit(nullptr);
  const i32 with_none = gave_up_exit_code();
  const GaveUpExit answers_41 = []() noexcept -> i32 { return 41; };
  const bool none_was_set = set_gave_up_exit(answers_41) == nullptr;
  const i32 with_one = gave_up_exit_code();
  const bool one_was_set = set_gave_up_exit(before) == answers_41;
  CHECK(with_none == k_exit_gpu_lock_gave_up);
  CHECK(none_was_set);
  CHECK(with_one == 41);
  CHECK(one_was_set);
  // The shared test main's own: every test executable carries it.
  const bool the_test_main_has_one = before != nullptr;
  CHECK(the_test_main_has_one);
}

TEST_CASE("process: executable_directory") {
  const std::string dir = executable_directory();
  CHECK_FALSE(dir.empty());
  CHECK(dir.back() != '/');
  CHECK(dir.find('\\') == std::string::npos);
}

TEST_CASE("process: merged standard error is captured") {
#if ENGINE_PLATFORM_WINDOWS
  const std::string_view argv[] = {"cmd.exe", "/c", "echo", "to-stderr", "1>&2"};
#else
  const std::string_view argv[] = {"sh", "-c", "echo to-stderr 1>&2"};
#endif
  Process p;
  REQUIRE(p.spawn(argv, nullptr, /*merge_stderr=*/true));
  std::string line;
  REQUIRE(p.read_line(line));
  while (!line.empty() && line.back() == ' ')
    line.pop_back();  // cmd.exe echoes a trailing space
  CHECK(line == "to-stderr");
  CHECK(p.wait() == 0);
}
