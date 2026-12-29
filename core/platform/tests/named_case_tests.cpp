// The shared test main's half of `-Case` (tests/support/test_main.cpp, `ENGINE_TEST_CASE`; roadmap
// T524; docs/ci/one-case.md, "How the pattern reaches a case"): this executable started once more as
// a child with the variable set, and what the child says it ran. Here because the platform module
// owns the process a test starts one with.
#include <core/base/types.h>
#include <core/platform/process.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_paths.h>

#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;

namespace {

struct Child {
  std::string output;  // stdout and stderr together
  i32 code = -1;
};

// Set for a child, which never starts one of its own: were the filter ever to choose nothing out, the
// child would run the cases below as well, and each of them would start this executable again.
constexpr const char* k_child_env = "ENGINE_NAMED_CASE_CHILD";

// This executable with `pattern` in the variable and `more` on its command line.
Child run_self(const std::string& pattern, std::string_view more = {}) {
  REQUIRE(test::detail::environment(k_child_env).empty());
  const test::ScopedEnv mark(k_child_env, "1");
#if defined(_WIN32)
  const std::string self = platform::executable_directory() + "/engine_platform_tests.exe";
#else
  const std::string self = platform::executable_directory() + "/engine_platform_tests";
#endif
  std::vector<std::string_view> argv{self};
  if (!more.empty()) argv.push_back(more);
  Child child;
  const test::ScopedEnv named(test::k_test_case_env, pattern);
  platform::Process process;
  std::string error;
  const std::span<const std::string_view> words(argv);
  REQUIRE_MESSAGE(process.spawn(words, &error, /*merge_stderr=*/true), error);
  process.close_stdin();
  process.read_all(child.output);
  child.code = process.wait();
  return child;
}

bool holds(const Child& child, std::string_view text) {
  return child.output.find(text) != std::string::npos;
}

}  // namespace

// Also what the child of the next case runs: there it fails if the main left the variable set.
TEST_CASE("named case: the variable is gone before the first case") {
  CHECK(test::detail::environment(test::k_test_case_env).empty());
}

TEST_CASE("named case: one case runs and says that it begins") {
  const Child child = run_self("named case: the variable is gone before the first case");
  INFO(child.output);
  CHECK(child.code == 0);
  CHECK(holds(child,
              "engine-test: case 1 begins: named case: the variable is gone before the first "
              "case"));
  CHECK_FALSE(holds(child, "engine-test: case 2 begins: "));
  CHECK(holds(child, "ran 1 case(s)"));
}

TEST_CASE("named case: a question mark stands for the comma doctest would split at") {
  // The case is process_tests.cpp's, whose name holds two commas.
  const Child child = run_self("process: spawn? read a line? and collect the exit code");
  INFO(child.output);
  CHECK(child.code == 0);
  CHECK(holds(child, "case 1 begins: process: spawn, read a line, and collect the exit code"));
  CHECK(holds(child, "ran 1 case(s)"));
}

TEST_CASE("named case: a name no case has runs none and says so") {
  const Child child = run_self("named case: no case of this name");
  INFO(child.output);
  CHECK(child.code == 0);
  CHECK_FALSE(holds(child, " begins: "));
  CHECK(holds(child, "ran 0 case(s)"));
}

TEST_CASE("named case: a command line with a filter of its own runs none") {
  // doctest would run both: the named case and the command line's.
  const Child child = run_self("named case: the variable is gone before the first case",
                               "--test-case=process: executable_directory");
  INFO(child.output);
  CHECK(child.code == 0);
  CHECK_FALSE(holds(child, " begins: "));
  CHECK(holds(child, "names its cases itself: ran none"));
}
