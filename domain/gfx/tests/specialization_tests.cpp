// How many specialization constants a pipeline may set (pipeline.h, `Specialization`; gfx.md,
// "Specialization constants"; roadmap R501): the table takes sixty-four, a constant set again takes
// no room, and one past the limit ends the process. No device is opened: compute_tests.cpp makes a
// pipeline from a full table, and pipeline_key_tests.cpp holds that the room is in no key.
#include <core/platform/process.h>
#include <domain/gfx/pipeline.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <string>
#include <string_view>

using namespace engine;

TEST_CASE("specialization: the table fills to sixty-four and a constant set again takes no room") {
  REQUIRE(gfx::k_max_specialization == 64u);
  gfx::Specialization spec;
  for (u32 i = 0; i < 64u; ++i) {
    spec.set(1000u + i, 3u * i);
    CHECK(spec.count == i + 1u);
  }
  // On a full table a constant it holds is still set, in its own place and in no other's.
  spec.set(1000u + 40u, 7u).set(1000u, 8u).set(1000u + 63u, 9u);
  CHECK(spec.count == 64u);
  u32 wrong = 0;
  for (u32 i = 0; i < 64u; ++i) {
    const u32 want = i == 40u ? 7u : i == 0u ? 8u : i == 63u ? 9u : 3u * i;
    if (spec.ids[i] != 1000u + i || spec.values[i] != want) ++wrong;
  }
  CHECK(wrong == 0u);
}

TEST_CASE("specialization: one constant past the limit is refused by ending the process") {
  const std::string probe = test::app_path(ENGINE_GFX_SPECIALIZATION_PROBE_PATH);
  const std::string_view argv[] = {probe, "past-limit"};
  platform::Process child;
  std::string error;
  REQUIRE_MESSAGE(child.spawn(argv, &error, /*merge_stderr=*/true), error);
  child.close_stdin();
  std::string output;
  child.read_all(output);
  const i32 code = child.wait();
  INFO("the probe printed: " << output);
  // It filled the table, and did not come back from the one constant more.
  const std::string full =
      "probe: " + std::to_string(gfx::k_max_specialization) + " constants set";
  CHECK(output.find(full) != std::string::npos);
  CHECK(output.find("Specialization: at most k_max_specialization") != std::string::npos);
  CHECK(output.find("one past the limit was taken") == std::string::npos);
  CHECK(code != 0);
}
