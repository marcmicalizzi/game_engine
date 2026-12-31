#pragma once

// What a run left on disk under a directory of a test's own (roadmap W459; scene_gen.md, "The
// derived-data root"): how a case holds a generator, or a whole load, to keeping nothing. Header
// and standard library only, on every test target's include path as test_temp_dir.h is.
//
//   REQUIRE(engine::test::left_under(tmp.file("kept"), ".ledge.json") > 0u);  // the premise
//   CHECK(engine::test::left_under(tmp.file("none")) == 0u);                  // nothing at all

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace engine::test {

// The files at any depth under `dir` whose name ends with `suffix`; with no suffix every entry
// there, directories included, since a directory made for a file is something left. A directory
// that does not exist holds nothing.
inline unsigned left_under(const std::string& dir, std::string_view suffix = {}) {
  unsigned count = 0;
  std::error_code ec;
  std::filesystem::recursive_directory_iterator at(dir, ec);
  const std::filesystem::recursive_directory_iterator end;
  while (!ec && at != end) {
    const std::string name = at->path().filename().string();
    if (suffix.empty() || (at->is_regular_file() && name.ends_with(suffix))) ++count;
    at.increment(ec);
  }
  return count;
}

}  // namespace engine::test
