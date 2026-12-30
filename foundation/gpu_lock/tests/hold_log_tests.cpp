// A record beside the hold log (foundation/gpu_lock/hold_log.h; docs/subsystems/gpu_lock.md, "A
// record beside the hold log"; roadmap T417): its name, its line's first fields, and lines that
// stay whole with several writers. No device, no lock; every file is in the case's own scratch.
#include <core/json/json.h>
#include <core/json/json_value.h>
#include <foundation/gpu_lock/device_hold.h>
#include <foundation/gpu_lock/gpu_lock.h>
#include <foundation/gpu_lock/hold_log.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_temp_dir.h>

#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace engine;

TEST_CASE("a record beside the hold log: named after it, and none without it") {
  CHECK(gpu_lock::log_beside("logs/night-holds.jsonl", "pipelines") ==
        "logs/night-holds-pipelines.jsonl");
  CHECK(gpu_lock::log_beside("logs\\night-holds.jsonl", "pipelines") ==
        "logs\\night-holds-pipelines.jsonl");
  // A dot in a directory's name, or at the head of the file's, is not an extension.
  CHECK(gpu_lock::log_beside("run.1/holds", "pipelines") == "run.1/holds-pipelines");
  CHECK(gpu_lock::log_beside("run.1\\holds", "pipelines") == "run.1\\holds-pipelines");
  CHECK(gpu_lock::log_beside("logs/.holds", "pipelines") == "logs/.holds-pipelines");
  CHECK(gpu_lock::log_beside("holds.jsonl", "pipelines") == "holds-pipelines.jsonl");
  CHECK(gpu_lock::log_beside("", "pipelines").empty());
  {
    const test::ScopedEnv named(gpu_lock::k_env_log, "logs/night-holds.jsonl");
    CHECK(gpu_lock::hold_log_path() == "logs/night-holds.jsonl");
  }
  const test::ScopedEnv unset(gpu_lock::k_env_log, "");
  CHECK(gpu_lock::hold_log_path().empty());
}

TEST_CASE("a record beside the hold log: one whole line an event, with several writers") {
  const test::TempDir tmp("gpu_lock_hold_log");
  REQUIRE(tmp.ok());
  const std::string path = gpu_lock::log_beside(tmp.file("holds.jsonl"), "events");
  constexpr u32 k_writers = 4;
  constexpr u32 k_lines = 25;
  std::vector<std::thread> writers;
  for (u32 w = 0; w < k_writers; ++w) {
    writers.emplace_back([&path, w] {
      for (u32 i = 0; i < k_lines; ++i) {
        JsonValue event = gpu_lock::log_event("tested");
        event.set("n", w * k_lines + i);
        gpu_lock::append_log_event(path, event);
      }
    });
  }
  for (std::thread& writer : writers)
    writer.join();
  CHECK_FALSE(gpu_lock::append_log_event("", gpu_lock::log_event("nowhere")));  // no path: nothing
  CHECK_FALSE(gpu_lock::append_log_event(path + "/below-a-file", gpu_lock::log_event("nowhere")));

  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  std::vector<u32> seen(k_writers * k_lines, 0u);
  std::string line;
  u32 lines = 0;
  while (std::getline(in, line)) {
    ++lines;
    JsonValue event;
    REQUIRE_MESSAGE(parse_json(line, event).ok, line);
    REQUIRE(event.is_object());
    REQUIRE((event.find("event") != nullptr && event.find("pid") != nullptr &&
             event.find("exe") != nullptr && event.find("n") != nullptr));
    CHECK(event.find("event")->as_string() == "tested");
    u64 pid = 0;
    REQUIRE(event.find("pid")->get_u64(pid));
    CHECK(pid == gpu_lock::current_identity().pid);
    CHECK_FALSE(event.find("exe")->as_string().empty());
    CHECK(event.find("exe")->as_string().find('/') == std::string_view::npos);
    u64 n = 0;
    REQUIRE(event.find("n")->get_u64(n));
    REQUIRE(n < seen.size());
    CHECK(++seen[static_cast<usize>(n)] == 1u);  // each once
  }
  CHECK(lines == k_writers * k_lines);
}
