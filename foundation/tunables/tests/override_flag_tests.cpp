// The command line's `--tunable`, as every program that takes it reads it (F65; tunables.md, "On a
// command line"): repeated flags join in order, none changes nothing and says nothing, and a
// refusal is one line naming the program, the flag and the first problem.
#include <core/base/macros.h>
#include <core/base/types.h>
#include <foundation/tunables/override_flag.h>
#include <foundation/tunables/tunables.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cstdio>
#include <string>
#include <string_view>

using namespace engine;

namespace {

tunables::Int t_count{"test.override_flag.count", 0, 0, 8, "A count"};
tunables::Bool t_switch{"test.override_flag.switch", false, "A switch"};

struct ResetBoth {
  ~ResetBoth() {
    t_count.reset();
    t_switch.reset();
  }
};

std::FILE* open_file(const std::string& path, const char* mode) {
  std::FILE* f = nullptr;
#if ENGINE_COMPILER_MSVC
  (void)fopen_s(&f, path.c_str(), mode);
#else
  f = std::fopen(path.c_str(), mode);
#endif
  return f;
}

// `apply_override_flags` as "some-tool" calls it, and what it wrote for the person who started it.
bool apply(const test::TempDir& tmp, std::string_view overrides, std::string& said) {
  const std::string path = tmp.file("err.txt");
  std::FILE* out = open_file(path, "wb");
  REQUIRE(out != nullptr);
  const bool ok = tunables::apply_override_flags("some-tool", overrides, out);
  std::fclose(out);
  std::FILE* in = open_file(path, "rb");
  REQUIRE(in != nullptr);
  char text[512];
  said.assign(text, std::fread(text, 1, sizeof(text), in));
  std::fclose(in);
  return ok;
}

}  // namespace

TEST_CASE("override flag: repeated flags join in order and a later value for a name wins") {
  const ResetBoth guard;
  const test::TempDir tmp("tunables_override_flag_joined");
  REQUIRE(tmp.ok());
  std::string overrides;
  tunables::add_override_flag(overrides,
                              "test.override_flag.count=2,test.override_flag.switch=true");
  tunables::add_override_flag(overrides, "test.override_flag.count=3");
  CHECK(overrides ==
        "test.override_flag.count=2,test.override_flag.switch=true,test.override_flag.count=3");
  std::string said;
  CHECK(apply(tmp, overrides, said));
  CHECK(said.empty());
  CHECK(t_count.get() == 3);
  CHECK(t_switch.get());
}

TEST_CASE("override flag: with none given nothing changes and nothing is said") {
  const ResetBoth guard;
  const test::TempDir tmp("tunables_override_flag_none");
  REQUIRE(tmp.ok());
  REQUIRE(t_count.set(5));
  const u64 before = tunables::generation();
  std::string said;
  CHECK(apply(tmp, std::string_view(), said));
  CHECK(said.empty());
  CHECK(t_count.get() == 5);
  CHECK(tunables::generation() == before);
}

TEST_CASE("override flag: a refusal names the program and the flag and the first problem") {
  const ResetBoth guard;
  const test::TempDir tmp("tunables_override_flag_refused");
  REQUIRE(tmp.ok());
  std::string said;
  CHECK_FALSE(apply(tmp, "test.override_flag.nothing=1,garbage", said));
  CHECK(said == "some-tool: --tunable: unknown tunable 'test.override_flag.nothing'\n");
  CHECK_FALSE(apply(tmp, "garbage", said));
  CHECK(said == "some-tool: --tunable: malformed tunable override 'garbage'\n");
  // Outside the range: the tunable's own sentence, which starts with its name.
  CHECK_FALSE(apply(tmp, "test.override_flag.count=9", said));
  CHECK(said.starts_with("some-tool: --tunable: test.override_flag.count"));
  CHECK(t_count.get() == 0);
}
