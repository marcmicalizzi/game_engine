#include <core/platform/process.h>

#include <doctest/doctest.h>

#include <string>

using namespace engine;
using namespace engine::platform;

namespace {

#if ENGINE_PLATFORM_WINDOWS
const std::string_view k_echo[] = {"cmd.exe", "/c", "echo", "hello", "world"};
const std::string_view k_exit3[] = {"cmd.exe", "/c", "exit", "3"};
const std::string_view k_sort[] = {"sort"};
#else
const std::string_view k_echo[] = {"sh", "-c", "echo hello world"};
const std::string_view k_exit3[] = {"sh", "-c", "exit 3"};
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
