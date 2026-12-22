// The GPU lock held for as long as a process has a GPU device open
// (foundation/gpu_lock/device_hold.h; docs/subsystems/gpu_lock.md; ADR-0049).
//
// The first half runs in this process with an explicit configuration: counting devices, the
// modes a first device can find, the keeper's refresh, a parent's hold going away, the hold log,
// and a give-up that returns instead of exiting. The second half starts
// `engine_gpu_lock_probe`, which holds the lock the way a process with a device does, for what
// only several processes can show: a child does not wait on its parent, a wait that runs out ends
// the process with 75 and so does its parent, a crash leaves the lock for one lease, a parent
// that dies first hands the lock to its child, and a command wrapped in `tools/gpu-lock.ps1 run`
// finds the lock its own.
//
// Every lock file is in the case's own scratch directory, and every case clears the variables
// that would otherwise reach in from the run around it (a suite wrapped in `gpu-lock.ps1 run`
// sets ENGINE_GPU_LOCK_HOLDER; a measured suite sets ENGINE_GPU_LOCK_LOG).

#include "../src/lock_file.h"

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/platform/crash.h>
#include <core/platform/process.h>
#include <core/time/time.h>
#include <foundation/gpu_lock/device_hold.h>
#include <foundation/gpu_lock/gpu_lock.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace engine;

namespace {

i64 now_s() { return time::wall_unix_ms() / 1000; }

constexpr u64 k_other_pid = 999'999'937;

std::string lock_json(std::string_view owner, u64 pid, i64 expires_unix_s, std::string_view host,
                      std::string_view purpose = "a test holder") {
  JsonValue o = JsonValue::object();
  o.set("owner", owner);
  o.set("purpose", purpose);
  o.set("pid", pid);
  o.set("started", gpu_lock::format_iso8601_utc(expires_unix_s - 600));
  o.set("expires", gpu_lock::format_iso8601_utc(expires_unix_s));
  o.set("host", host);
  return write_json(o, JsonWriteOptions{.pretty = false});
}

void write_file(const std::string& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
}

std::string read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

bool exists(const std::string& path) {
  std::error_code ec;
  return std::filesystem::exists(std::filesystem::path(path), ec);
}

bool eventually(const std::function<bool()>& condition, int timeout_ms) {
  for (int waited = 0; waited < timeout_ms; waited += 50) {
    if (condition()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return condition();
}

// The keeper refreshes the file by renaming over it, and a reader that opens it in that moment is
// told it is present and being written (unreadable, not expired; gpu_lock.md). A case that reads
// once at a fixed time lands in that window now and then (gate b42, 2026-10-27: the keeper case
// failed on an `expires` it never got), so read again until the file is readable or gone.
gpu_lock::State lock_at(const std::string& path) {
  gpu_lock::Identity self = gpu_lock::current_identity();
  self.holder_pid = 0;
  for (int attempt = 0;; ++attempt) {
    const gpu_lock::State state = gpu_lock::read(path, self, now_s());
    if (!state.present || state.readable || attempt >= 50) return state;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

// The variables a run around this one may have set, cleared for one case. The switch is off in
// this process — so that a child's 75 does not end the test too — and the probes turn it on for
// themselves with --on. The owner too: every agent runs with ENGINE_GPU_LOCK_OWNER set, and the
// probes' tickets carried the agent's name where the cases expect the default (T140).
struct Isolated {
  test::ScopedEnv owner{"ENGINE_GPU_LOCK_OWNER", ""};
  test::ScopedEnv on{gpu_lock::k_env_on_device, "0"};
  test::ScopedEnv holder{gpu_lock::k_env_holder, ""};
  test::ScopedEnv hold_log{gpu_lock::k_env_log, ""};
  test::ScopedEnv until{gpu_lock::k_env_wait_until, ""};
  // Unset is the lock as it was (T387), which is what every case but "a holder that ends" is about.
  test::ScopedEnv alive{gpu_lock::k_env_alive, ""};
  // CTest's name for this very test, which a default purpose would carry (T397).
  test::ScopedEnv test_name{gpu_lock::k_env_test_name, ""};
};

// Marks asked for, by this case's probes at this case's own lock. Declared after Isolated.
struct Marks {
  test::ScopedEnv alive{gpu_lock::k_env_alive, "1"};
};

gpu_lock::HoldConfig config_at(const std::string& path) {
  gpu_lock::HoldConfig config;
  config.enabled = true;
  config.path = path;
  config.self = gpu_lock::current_identity();
  config.self.holder_pid = 0;
  config.purpose = "device hold test";
  config.out = nullptr;
  config.exit_on_give_up = false;
  return config;
}

}  // namespace

// ---- in this process ------------------------------------------------------------------------

TEST_CASE("device hold: off, it touches nothing") {
  const Isolated isolated;
  test::TempDir dir("gpu_hold_off");
  gpu_lock::HoldConfig config = config_at(dir.file("gpu.lock"));
  config.enabled = false;
  gpu_lock::DeviceHold hold;
  CHECK(hold.acquire(config) == gpu_lock::HoldMode::Off);
  CHECK_FALSE(exists(dir.file("gpu.lock")));
  CHECK(gpu_lock::hold_status().devices == 1);
  CHECK_FALSE(gpu_lock::hold_status().keeper_running);
  hold.release();
  CHECK(gpu_lock::hold_status().devices == 0);

  // And the switch is exactly "1": the test main sets it, "0" or anything else is off.
  {
    const test::ScopedEnv on(gpu_lock::k_env_on_device, "1");
    CHECK(gpu_lock::hold_config_from_environment().enabled);
  }
  {
    const test::ScopedEnv on(gpu_lock::k_env_on_device, "yes");
    CHECK_FALSE(gpu_lock::hold_config_from_environment().enabled);
  }
  // The marks' switch is exactly "1" as well, and unset is off (T387).
  CHECK_FALSE(gpu_lock::hold_config_from_environment().alive);
  for (const char* value : {"0", "yes", "1"}) {
    const test::ScopedEnv alive(gpu_lock::k_env_alive, value);
    CHECK(gpu_lock::hold_config_from_environment().alive == (std::string_view(value) == "1"));
  }
  const test::ScopedEnv until(gpu_lock::k_env_wait_until, "1790035200");
  CHECK(gpu_lock::hold_config_from_environment().wait_until_unix_s == 1790035200);
}

TEST_CASE("device hold: the first device takes the lock, later ones share it, the last lets go") {
  const Isolated isolated;
  test::TempDir dir("gpu_hold_count");
  const std::string path = dir.file("gpu.lock");
  const gpu_lock::HoldConfig config = config_at(path);

  gpu_lock::DeviceHold first;
  gpu_lock::DeviceHold second;
  REQUIRE(first.acquire(config) == gpu_lock::HoldMode::Taken);
  const gpu_lock::State held = lock_at(path);
  CHECK(held.pid == config.self.pid);
  CHECK(held.owner == config.self.owner);
  CHECK(held.purpose == "device hold test");
  i64 expires = 0;
  REQUIRE(gpu_lock::parse_iso8601_utc(held.expires, expires));
  CHECK(expires <= now_s() + gpu_lock::k_device_lease_s + 1);  // a short lease, kept alive
  CHECK(gpu_lock::hold_status().keeper_running);
  // Children started now find the lock held for them.
  CHECK(test::detail::environment(gpu_lock::k_env_holder) == std::to_string(config.self.pid));

  CHECK(second.acquire(config) == gpu_lock::HoldMode::Taken);
  CHECK(gpu_lock::hold_status().devices == 2);
  CHECK(lock_at(path).started == held.started);  // one file, still the first device's

  first.release();
  CHECK(exists(path));  // the second device still has it
  first.release();      // idempotent
  CHECK(gpu_lock::hold_status().devices == 1);
  second.release();
  CHECK_FALSE(exists(path));
  CHECK_FALSE(gpu_lock::hold_status().keeper_running);
  CHECK(test::detail::environment(gpu_lock::k_env_holder).empty());  // put back as it was
}

TEST_CASE("device hold: the lock says which test its holder belongs to") {
  // The configure names every test to its processes (cmake/EngineTesting.cmake's finalize): under
  // CTest, which is where ENGINE_TEST_DEVICES is set, the name is there too.
  if (!test::detail::environment(gpu_lock::k_env_test_devices).empty())
    CHECK_FALSE(test::detail::environment(gpu_lock::k_env_test_name).empty());

  const Isolated isolated;
  test::TempDir dir("gpu_hold_test_name");
  const std::string path = dir.file("gpu.lock");
  gpu_lock::HoldConfig config = config_at(path);
  config.purpose.clear();  // the default: what gfx::Device's hold writes
  // Read from the file and not through gpu_lock::read, which keeps 200 bytes of a purpose.
  const auto purpose_written = [&] {
    gpu_lock::DeviceHold hold;
    REQUIRE(hold.acquire(config) == gpu_lock::HoldMode::Taken);
    JsonValue body;
    REQUIRE(parse_json(read_file(path), body).ok);
    const JsonValue* purpose = body.find("purpose");
    std::string_view text;
    REQUIRE(purpose != nullptr);
    REQUIRE(purpose->get_string(text));
    return std::string(text);
  };
  const std::string outside = purpose_written();
  CHECK(outside.rfind("gpu device: ", 0) == 0);
  CHECK(outside.find(", test ") == std::string::npos);
  const test::ScopedEnv named(gpu_lock::k_env_test_name, "engine_view.4");
  CHECK(purpose_written() == outside + ", test engine_view.4");
}

TEST_CASE("device hold: the keeper keeps a short lease alive while the device lives") {
  const Isolated isolated;
  test::TempDir dir("gpu_hold_keeper");
  const std::string path = dir.file("gpu.lock");
  gpu_lock::HoldConfig config = config_at(path);
  config.lease_s = 3;
  config.refresh_s = 1;
  gpu_lock::DeviceHold hold;
  REQUIRE(hold.acquire(config) == gpu_lock::HoldMode::Taken);
  i64 first = 0;
  REQUIRE(gpu_lock::parse_iso8601_utc(lock_at(path).expires, first));
  // Past the first lease: still held, not expired, and its expiry has moved.
  std::this_thread::sleep_for(std::chrono::milliseconds(4200));
  const gpu_lock::State later = lock_at(path);
  CHECK(later.present);
  CHECK_FALSE(later.expired);
  i64 moved = 0;
  REQUIRE(gpu_lock::parse_iso8601_utc(later.expires, moved));
  CHECK(moved > first);
  hold.release();
  CHECK_FALSE(exists(path));
}

TEST_CASE("device hold: a lock held for this process is used as it is") {
  const Isolated isolated;
  test::TempDir dir("gpu_hold_mine");
  const std::string path = dir.file("gpu.lock");
  gpu_lock::HoldConfig config = config_at(path);

  // Another path in this process holds it: the bench harness's --gpu-lock.
  {
    gpu_lock::Lease::Config lease_config;
    lease_config.path = path;
    lease_config.self = config.self;
    lease_config.purpose = "bench";
    lease_config.timeout_s = 0;
    lease_config.log = nullptr;
    gpu_lock::Lease lease;
    REQUIRE(lease.acquire(lease_config) == gpu_lock::Lease::Outcome::Taken);
    const std::string before = read_file(path);
    gpu_lock::DeviceHold hold;
    CHECK(hold.acquire(config) == gpu_lock::HoldMode::InProcess);
    CHECK_FALSE(gpu_lock::hold_status().keeper_running);
    hold.release();
    CHECK(read_file(path) == before);  // the lease's, and the lease's to release
  }
  CHECK_FALSE(exists(path));

  // A parent holds it for this process (ENGINE_GPU_LOCK_HOLDER): neither waits nor releases.
  config.self.holder_pid = 4242;
  const std::string parents = lock_json(config.self.owner, 4242, now_s() + 600, config.self.host);
  write_file(path, parents);
  {
    gpu_lock::DeviceHold hold;
    CHECK(hold.acquire(config) == gpu_lock::HoldMode::Parents);
    CHECK(gpu_lock::hold_status().parent_pid == 4242);
    CHECK(gpu_lock::hold_status().keeper_running);
  }
  CHECK(read_file(path) == parents);

  // The same parent's lock, expired: the parent is dead, and its lock is broken and taken.
  write_file(path, lock_json(config.self.owner, 4242, now_s() - 5, config.self.host));
  {
    gpu_lock::DeviceHold hold;
    CHECK(hold.acquire(config) == gpu_lock::HoldMode::Taken);
    CHECK(lock_at(path).pid == config.self.pid);
  }
  CHECK_FALSE(exists(path));
}

TEST_CASE("device hold: a parent's hold that goes while the device lives is taken over") {
  const Isolated isolated;
  test::TempDir dir("gpu_hold_adopt");
  const std::string path = dir.file("gpu.lock");
  gpu_lock::HoldConfig config = config_at(path);
  config.self.holder_pid = 4242;
  config.refresh_s = 1;
  write_file(path, lock_json(config.self.owner, 4242, now_s() + 600, config.self.host));
  gpu_lock::DeviceHold hold;
  REQUIRE(hold.acquire(config) == gpu_lock::HoldMode::Parents);

  // The parent released (or died and somebody cleaned up) while this device is still open.
  std::filesystem::remove(std::filesystem::path(path));
  CHECK(eventually([&] { return lock_at(path).pid == config.self.pid; }, 5000));
  CHECK(gpu_lock::hold_status().mode == gpu_lock::HoldMode::Taken);
  hold.release();
  CHECK_FALSE(exists(path));
}

TEST_CASE(
    "device hold: somebody else's lock is waited for, an expired one broken, a person's not") {
  const Isolated isolated;
  test::TempDir dir("gpu_hold_contended");
  const std::string path = dir.file("gpu.lock");
  const std::string log_path = dir.file("holds.jsonl");
  gpu_lock::HoldConfig config = config_at(path);
  config.log_path = log_path;
  config.poll_s = 1;

  // Held by another engine agent until well past this case's deadline: the wait gives up at
  // the deadline, says so in the log, and leaves the lock alone.
  const std::string theirs = lock_json(config.self.owner, k_other_pid, now_s() + 600,
                                       config.self.host, "another agent's suite");
  write_file(path, theirs);
  config.wait_until_unix_s = now_s() + 1;
  {
    gpu_lock::DeviceHold hold;
    CHECK(hold.acquire(config) == gpu_lock::HoldMode::GaveUp);
    CHECK_FALSE(hold.counted());
    CHECK(gpu_lock::hold_status().devices == 0);
  }
  CHECK(read_file(path) == theirs);
  JsonValue gave_up;
  REQUIRE(parse_json(read_file(log_path), gave_up).ok);
  CHECK(gave_up["event"] == JsonValue("gave_up"));
  CHECK(gave_up["holder_purpose"] == JsonValue("another agent's suite"));
  CHECK(gave_up["lock"] == JsonValue(path));

  // Released part way through the wait: taken then.
  config.wait_until_unix_s = now_s() + 30;
  std::thread releaser([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    std::filesystem::remove(std::filesystem::path(path));
  });
  {
    gpu_lock::DeviceHold hold;
    CHECK(hold.acquire(config) == gpu_lock::HoldMode::Taken);
    releaser.join();
  }
  // One line a hold, with how long it waited and held.
  std::ifstream lines(log_path);
  std::string line;
  std::vector<std::string> all;
  while (std::getline(lines, line))
    all.push_back(line);
  REQUIRE(all.size() == 2);
  JsonValue hold_line;
  REQUIRE(parse_json(all[1], hold_line).ok);
  CHECK(hold_line["event"] == JsonValue("hold"));
  i64 waited = 0;
  REQUIRE(hold_line["waited_ms"].get_i64(waited));
  CHECK(waited >= 1000);

  // Expired: broken without a wait. A person's, expired or not: never.
  write_file(path, lock_json("astra-blender", 4321, now_s() - 5, config.self.host));
  config.wait_until_unix_s = now_s();
  {
    gpu_lock::DeviceHold hold;
    CHECK(hold.acquire(config) == gpu_lock::HoldMode::Taken);
  }
  const std::string persons = lock_json("marc", 4321, now_s() - 5, config.self.host);
  write_file(path, persons);
  {
    gpu_lock::DeviceHold hold;
    CHECK(hold.acquire(config) == gpu_lock::HoldMode::GaveUp);
  }
  CHECK(read_file(path) == persons);

  // A machine without the lock's directory does not use the protocol.
  gpu_lock::HoldConfig elsewhere = config_at(dir.file("no-such-directory/gpu.lock"));
  gpu_lock::DeviceHold hold;
  CHECK(hold.acquire(elsewhere) == gpu_lock::HoldMode::NoDirectory);
}

// T171: a test whose own work on the card outlasts its queue budget still has the budget to wait
// in. The deadline the environment gives moves by the time this process has held the lock; one a
// caller gives outright does not. (The process's holds of earlier cases move it further, which
// only makes the wait below longer, never a give-up.)
TEST_CASE("device hold: a deadline from the environment moves by the time this process held") {
  const Isolated isolated;
  test::TempDir dir("gpu_hold_moves");
  const std::string path = dir.file("gpu.lock");
  gpu_lock::HoldConfig config = config_at(path);
  config.poll_s = 1;
  config.wait_until_unix_s = now_s() + 2;
  // As gfx::Device's configuration has it, the deadline from ENGINE_GPU_LOCK_WAIT_UNTIL.
  {
    const test::ScopedEnv until(gpu_lock::k_env_wait_until, "1790035200");
    CHECK(gpu_lock::hold_config_from_environment().deadline_moves_with_holds);
  }
  CHECK_FALSE(config.deadline_moves_with_holds);
  config.deadline_moves_with_holds = true;
  {
    // The card held past the deadline: the work, not a wait.
    gpu_lock::DeviceHold hold;
    REQUIRE(hold.acquire(config) == gpu_lock::HoldMode::Taken);
    std::this_thread::sleep_for(std::chrono::milliseconds(5000));
  }
  REQUIRE(now_s() > config.wait_until_unix_s);
  // Somebody else has it now. The deadline is past, but this process held the card for five of
  // the seconds since, so it waits, and takes the lock when they let it go.
  const std::string theirs = lock_json(config.self.owner, k_other_pid, now_s() + 600,
                                       config.self.host, "another agent's suite");
  write_file(path, theirs);
  std::thread releaser([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    std::filesystem::remove(std::filesystem::path(path));
  });
  {
    gpu_lock::DeviceHold hold;
    CHECK(hold.acquire(config) == gpu_lock::HoldMode::Taken);
    releaser.join();
  }
  // The same lock with the deadline as given: past it, the wait gives up at once.
  write_file(path, theirs);
  config.deadline_moves_with_holds = false;
  {
    gpu_lock::DeviceHold hold;
    CHECK(hold.acquire(config) == gpu_lock::HoldMode::GaveUp);
  }
  CHECK(read_file(path) == theirs);
}

// ---- several processes ----------------------------------------------------------------------

namespace {

const std::string& probe_exe() {
  static const std::string path = test::app_path(ENGINE_GPU_LOCK_PROBE_PATH);
  return path;
}

struct Run {
  i32 exit_code = -1;
  std::string output;
};

// Runs the probe with stdout and stderr captured, and waits for it.
Run probe(std::vector<std::string> args) {
  std::vector<std::string_view> argv;
  argv.push_back(probe_exe());
  for (const std::string& a : args)
    argv.push_back(a);
  platform::Process p;
  std::string error;
  Run run;
  if (!p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error,
               /*merge_stderr=*/true)) {
    FAIL("cannot start the probe: " << error);
    return run;
  }
  p.close_stdin();
  p.read_all(run.output);
  run.exit_code = p.wait();
  return run;
}

// "<pid> <mode>" lines, in order.
std::vector<std::pair<u64, std::string>> reports(const std::string& path) {
  std::vector<std::pair<u64, std::string>> out;
  std::ifstream in(path);
  u64 pid = 0;
  std::string mode;
  while (in >> pid >> mode)
    out.emplace_back(pid, mode);
  return out;
}

bool have_probe() {
  if (test::path_exists(probe_exe())) return true;
  MESSAGE("not in this bundle: " << probe_exe());
  return false;
}

}  // namespace

TEST_CASE("device hold: a child finds its parent's hold and neither waits nor releases") {
  if (!have_probe()) return;
  const Isolated isolated;
  test::TempDir dir("gpu_hold_child");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");
  const Run run = probe({"--on", "--lock", path, "--report", report, "parent", "0", "--", "--lock",
                         path, "--report", report, "hold", "0"});
  CHECK_MESSAGE(run.exit_code == 0, run.output);
  const auto seen = reports(report);
  REQUIRE(seen.size() == 2);
  CHECK(seen[0].second == "taken");    // the parent
  CHECK(seen[1].second == "parents");  // the child, which inherited the switch
  CHECK(seen[0].first != seen[1].first);
  CHECK_FALSE(exists(path));  // the parent released when it was done

  // Off, a probe takes nothing at all.
  const Run off = probe({"--lock", path, "--report", report, "hold", "0"});
  CHECK(off.exit_code == 0);
  CHECK(reports(report).back().second == "off");
  CHECK_FALSE(exists(path));
}

// A test's label against its devices (roadmap T170; docs/ci/what-to-run.md, "Tests that open no
// device"): what gfx::Device::create does first, in a probe, since one answer ends the process.
TEST_CASE("device hold: a device opened outside the gpu label fails, inside it is noted") {
  if (!have_probe()) return;
  test::TempDir dir("gpu_note_device");
  const std::string marker = dir.file("opened");
  {
    // This suite is not labelled gpu, so the run around it set `forbidden`; each case says its own.
    const test::ScopedEnv devices(gpu_lock::k_env_test_devices, "forbidden");
    const Run run = probe({"note"});
    CHECK(run.exit_code == gpu_lock::k_exit_device_unlabelled);
    CHECK(run.output.find("not labelled gpu") != std::string::npos);
  }
  {
    const test::ScopedEnv devices(gpu_lock::k_env_test_devices, marker);
    const Run run = probe({"note"});
    CHECK_MESSAGE(run.exit_code == 0, run.output);
    CHECK(exists(marker));
  }
  for (const char* inert : {"", "report"}) {
    const test::ScopedEnv devices(gpu_lock::k_env_test_devices, inert);
    const Run run = probe({"note"});
    CHECK_MESSAGE(run.exit_code == 0, run.output);
  }
}

TEST_CASE("device hold: a wait that runs out ends the process with 75, and its parent with it") {
  if (!have_probe()) return;
  const Isolated isolated;
  test::TempDir dir("gpu_hold_give_up");
  const std::string path = dir.file("gpu.lock");
  const gpu_lock::Identity self = gpu_lock::current_identity();
  const std::string theirs =
      lock_json("astra-blender", 4321, now_s() + 600, self.host, "bake: desert");
  write_file(path, theirs);
  const test::ScopedEnv until(gpu_lock::k_env_wait_until, std::to_string(now_s() + 2));

  const Run alone = probe({"--on", "--lock", path, "--poll", "1", "hold", "0"});
  CHECK(alone.exit_code == gpu_lock::k_exit_gave_up);
  CHECK_MESSAGE(alone.output.find("gave up waiting for the GPU lock") != std::string::npos,
                alone.output);
  CHECK_MESSAGE(alone.output.find("bake: desert") != std::string::npos, alone.output);

  // The same child under a parent that holds nothing (an end-to-end test starting an app): the
  // parent learns the code in platform::Process::wait() and ends with it too, so the test at the
  // root of the tree is reported as skipped rather than as a failure of whatever it asked for.
  const Run tree = probe({"--on", "spawn", "--", "--lock", path, "--poll", "1", "hold", "0"});
  CHECK(tree.exit_code == gpu_lock::k_exit_gave_up);
  CHECK_MESSAGE(tree.output.find("gave up waiting for the GPU lock (exit 75)") != std::string::npos,
                tree.output);
  CHECK(read_file(path) == theirs);
}

TEST_CASE("device hold: a crash leaves the lock for one lease, no longer") {
  if (!have_probe()) return;
  const Isolated isolated;
  test::TempDir dir("gpu_hold_crash");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");

  std::vector<std::string> args = {probe_exe(), "--on", "--lock",   path,   "--lease", "3",
                                   "--refresh", "1",    "--report", report, "hold",    "60000"};
  std::vector<std::string_view> argv(args.begin(), args.end());
  platform::Process p;
  REQUIRE(p.spawn(std::span<const std::string_view>(argv.data(), argv.size())));
  p.close_stdin();
  REQUIRE(eventually([&] { return !reports(report).empty(); }, 10000));
  const u64 holder = reports(report)[0].first;
  CHECK(reports(report)[0].second == "taken");
  CHECK(lock_at(path).pid == holder);

  // Alive past its first lease: the keeper kept it.
  std::this_thread::sleep_for(std::chrono::milliseconds(4000));
  CHECK_FALSE(lock_at(path).expired);

  p.kill();  // no release, no signal handler: TerminateProcess / SIGKILL
  (void)p.wait();
  CHECK(lock_at(path).pid == holder);                              // left behind...
  CHECK(eventually([&] { return lock_at(path).expired; }, 6000));  // ...for one lease

  const Run next = probe({"--on", "--lock", path, "--report", report, "hold", "0"});
  CHECK_MESSAGE(next.exit_code == 0, next.output);
  CHECK(reports(report).back().second == "taken");  // broke the expired lock without waiting
  CHECK_FALSE(exists(path));
}

TEST_CASE("device hold: a parent that dies first hands the lock to its child") {
  if (!have_probe()) return;
  const Isolated isolated;
  test::TempDir dir("gpu_hold_orphan");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");
  // Not `probe()`: the child inherits the parent's end of the output pipe, so reading it to the
  // end would wait for the child as well, and this case has to look while the child still runs.
  const std::vector<std::string> args = {
      probe_exe(), "--on", "--lock",      path,   "--lease", "3",   "--refresh", "1",
      "--report",  report, "parent-dies", "--",   "--lock",  path,  "--lease",   "3",
      "--refresh", "1",    "--report",    report, "hold",    "9000"};
  const std::vector<std::string_view> argv(args.begin(), args.end());
  platform::Process parent;
  REQUIRE(parent.spawn(std::span<const std::string_view>(argv.data(), argv.size())));
  parent.close_stdin();
  CHECK(parent.wait() == 0);
  const auto seen = reports(report);
  REQUIRE(seen.size() == 2);
  CHECK(seen[0].second == "taken");
  CHECK(seen[1].second == "parents");
  const u64 child = seen[1].first;
  // The parent's lease runs out unrefreshed and the child, still holding its "device", takes the
  // lock in its own name rather than leave the GPU unspoken for.
  CHECK(eventually([&] { return lock_at(path).pid == child; }, 8000));
  // And lets it go when it is done.
  CHECK(eventually([&] { return !exists(path); }, 12000));
}

TEST_CASE("device hold: a command wrapped in gpu-lock.ps1 run finds the lock its own") {
  if (!have_probe()) return;
  const std::string script =
      test::data_path(ENGINE_SOURCE_DIR "/tools/gpu-lock.ps1", "tools/gpu-lock.ps1");
  if (!test::path_exists(script)) {
    MESSAGE("not in this bundle: " << script);
    return;
  }
  // The three ways a run is still wrapped: under the default owner; by a gate that sets
  // ENGINE_GPU_LOCK_OWNER in its environment; and by one that passes -Owner to the wrapper alone,
  // whose children's environment names the default owner unless the wrapper hands its own down.
  struct Case {
    const char* what;
    const char* env_owner;
    const char* owner_arg;
  };
  const Case cases[] = {{"the default owner", "", ""},
                        {"an owner in the environment", "fable-merge-env", ""},
                        {"an owner given with -Owner", "", "fable-merge-arg"}};
  for (const Case& c : cases) {
    const Isolated isolated;
    const test::ScopedEnv owner("ENGINE_GPU_LOCK_OWNER", c.env_owner);
    // A regression would have the probe wait for its own parent: let it give up in seconds.
    const test::ScopedEnv until(gpu_lock::k_env_wait_until, std::to_string(now_s() + 20));
    test::TempDir dir("gpu_hold_wrapped");
    const std::string path = dir.file("gpu.lock");
    const std::string report = dir.file("report.txt");
    const std::string exec = "& '" + probe_exe() + "' --on --lock '" + path + "' --report '" +
                             report + "' hold 0; exit $LASTEXITCODE";
    std::vector<std::string> args = {"pwsh",    "-NoProfile", "-File", script,  "run", "-Purpose",
                                     "wrapped", "-LockFile",  path,    "-Exec", exec};
    if (c.owner_arg[0] != '\0') {
      args.push_back("-Owner");
      args.push_back(c.owner_arg);
    }
    const std::vector<std::string_view> argv(args.begin(), args.end());
    platform::Process p;
    std::string error;
    if (!p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error, true)) {
      MESSAGE("skipped: no pwsh to run tools/gpu-lock.ps1: " << error);
      return;
    }
    p.close_stdin();
    std::string output;
    p.read_all(output);
    CHECK_MESSAGE(p.wait() == 0, c.what << ": " << output);
    CHECK_MESSAGE(output.find("waiting for the GPU lock") == std::string::npos, c.what);
    const auto seen = reports(report);
    REQUIRE_MESSAGE(seen.size() == 1, c.what);
    // The wrapper's hold, found through ENGINE_GPU_LOCK_HOLDER and the owner it runs under.
    CHECK_MESSAGE(seen[0].second == "parents", c.what);
    CHECK_MESSAGE(!exists(path), c.what);  // and the wrapper's to release
  }
}

// ---- the line (gpu_lock.h, "the line"; roadmap T96) -------------------------------------------
//
// Several probes at one lock in the case's own scratch directory. Each case first writes a plain
// lock file — a holder that knows nothing of tickets, which is every tool built before the line —
// so that the probes it starts all wait, checks that each one's ticket is in the line before it
// starts the next (which is what makes the arrival order the case's and not the scheduler's), and
// then deletes the file as that holder's release.

namespace {

// Starts a probe and leaves it running.
void start_probe(platform::Process& p, const std::vector<std::string>& args) {
  std::vector<std::string_view> argv;
  argv.push_back(probe_exe());
  for (const std::string& a : args)
    argv.push_back(a);
  std::string error;
  REQUIRE_MESSAGE(p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error),
                  error);
  p.close_stdin();
}

usize line_size(const std::string& lock) { return gpu_lock::read_line(lock, now_s()).size(); }

// The file replaced as every writer of a lock replaces it (`detail::replace_atomically`): written
// beside it, renamed over it, and the rename tried again for up to a second (20 tries 50 ms apart).
// On Windows a rename over a file fails for the moment another process has the target or the new
// file open — here the probes, which read the lock four times a second each (`--look 50` beside
// the line's own reads), or the system's scanner on a file just written — and a busy machine
// stretches that moment (T215: `device_hold_tests.cpp(674)` failed once in a gate, 675 s into the
// suite, and passed alone). The lock's own writers have always retried for it; until T215 this one
// tried once. A file held open past the second still fails the case, as it would fail a writer.
// Returns the tries it took.
int replace_file(const std::string& path, const std::string& text) {
  write_file(path + ".next", text);
  std::error_code ec;
  for (int attempt = 0; attempt < 20; ++attempt) {
    ec.clear();
    std::filesystem::rename(std::filesystem::path(path + ".next"), std::filesystem::path(path), ec);
    if (!ec) return attempt + 1;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  REQUIRE_MESSAGE(!ec, "the rename over the lock still failed after a second: " << ec.message());
  return 20;
}

i64 elapsed_ms(i64 since_ns) { return (time::monotonic_ns() - since_ns) / 1'000'000; }

}  // namespace

// ---- a holder that ends (gpu_lock.h, "a holder that ends"; roadmap T387) ------------------------
//
// Probes at a lock in the case's own scratch directory, and no device anywhere. A holder is ended
// the way this file's crash cases always ended one — Process::kill(), TerminateProcess / SIGKILL —
// so nothing of the probe's own runs: what lets its mark go is the system. Every case but the first
// asks for marks itself (Marks, or HoldConfig::alive in this process): they are off otherwise.

namespace {

usize marks_in(const std::string& lock) {
  usize n = 0;
  std::error_code ec;
  for (std::filesystem::directory_iterator
           it(std::filesystem::path(gpu_lock::alive_directory(lock)), ec),
       end;
       !ec && it != end; it.increment(ec)) {
    ++n;
  }
  return n;
}

// A text field of the lock's body, "" when it has none. Read again while the file is mid-rename.
std::string lock_field(const std::string& path, const char* key) {
  for (int attempt = 0; attempt < 50; ++attempt) {
    JsonValue root;
    if (parse_json(read_file(path), root).ok && root.is_object()) {
      const JsonValue* v = root.find(key);
      std::string_view s;
      return v != nullptr && v->get_string(s) ? std::string(s) : std::string();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return {};
}

// Somebody who is not the holder and not held for: every waiter's view.
gpu_lock::Identity stranger() {
  gpu_lock::Identity self = gpu_lock::current_identity();
  self.holder_pid = 0;
  return self;
}

gpu_lock::HolderLife life_at(const std::string& path) {
  return gpu_lock::holder_life(path, stranger());
}

// The least a waiter that waits out `holder`'s lease at `path` has still to wait, in milliseconds:
// read from the lock itself, since a keeper starved on a loaded machine leaves less of a lease than
// its refresh interval says. Whole seconds, one off for each end's rounding; 0 when the lock is no
// longer that holder's.
i64 lease_left_ms(const std::string& path, u64 holder) {
  const gpu_lock::State seen = lock_at(path);
  i64 expires = 0;
  if (seen.pid != holder || !gpu_lock::parse_iso8601_utc(seen.expires, expires)) return 0;
  return std::max<i64>(expires - now_s() - 1, 0) * 1000;
}

// The parent of a tree whose child outlives it: takes the lock, starts `child`, waits until the
// child has reported, and ends without releasing.
void run_parent_that_dies(const std::string& path, const std::string& report,
                          const std::vector<std::string>& child) {
  std::vector<std::string> args = {
      probe_exe(),   "--on", "--lock", path, "--lease", "60", "--refresh", "1", "--report", report,
      "parent-dies", "--",   "--lock", path, "--lease", "60", "--refresh", "1", "--report", report};
  args.insert(args.end(), child.begin(), child.end());
  const std::vector<std::string_view> argv(args.begin(), args.end());
  platform::Process parent;
  REQUIRE(parent.spawn(std::span<const std::string_view>(argv.data(), argv.size())));
  parent.close_stdin();
  CHECK(parent.wait() == 0);
}

}  // namespace

TEST_CASE("a holder that ends: with marks not asked for, the lock is what it was") {
  const Isolated isolated;
  test::TempDir dir("gpu_alive_off");
  const std::string path = dir.file("gpu.lock");
  const gpu_lock::HoldConfig config = config_at(path);
  gpu_lock::DeviceHold hold;
  REQUIRE(hold.acquire(config) == gpu_lock::HoldMode::Taken);
  JsonValue body;
  REQUIRE(parse_json(read_file(path), body).ok);
  for (const char* field : {"alive", "alive_kind", "alive_id"})
    CHECK(body.find(field) == nullptr);
  CHECK_FALSE(exists(gpu_lock::alive_directory(path)));  // no file, and no directory for one
  CHECK(life_at(path) == gpu_lock::HolderLife::Unknown);
  hold.release();
  CHECK_FALSE(exists(path));
}

TEST_CASE("a holder that ends: a killed holder's lock is broken at once, not after its lease") {
  if (!have_probe()) return;
  const Isolated isolated;
  const Marks asked;
  test::TempDir dir("gpu_alive_killed");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");

  // A lease of a minute: nothing below can pass by waiting it out.
  platform::Process holder, waiter;
  start_probe(holder, {"--on", "--lock", path, "--lease", "60", "--refresh", "1", "--report",
                       report, "hold", "120000"});
  REQUIRE(eventually([&] { return reports(report).size() == 1; }, 20000));
  CHECK(reports(report)[0].second == "taken");
  const u64 holder_pid = reports(report)[0].first;
  CHECK_FALSE(lock_field(path, "alive").empty());
  CHECK(marks_in(path) == 1);
  // `Unknown` is also the answer for the instant the keeper renames over the lock, so look again.
  CHECK(eventually([&] { return life_at(path) == gpu_lock::HolderLife::Alive; }, 2000));

  start_probe(waiter, {"--on", "--lock", path, "--look", "50", "--report", report, "hold", "0"});
  REQUIRE(eventually([&] { return line_size(path) == 1; }, 20000));
  // A live holder, looked at twenty times a second by the waiter and by this case for a second
  // and a half: never called ended, never broken.
  for (int look = 0; look < 30; ++look) {
    CHECK(life_at(path) != gpu_lock::HolderLife::Ended);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  CHECK(reports(report).size() == 1);
  CHECK(lock_at(path).pid == holder_pid);

  holder.kill();  // TerminateProcess / SIGKILL: no release, no handler, the mark's name stays
  (void)holder.wait();
  const i64 killed = time::monotonic_ns();
  CHECK(waiter.wait() == 0);
  const i64 waited_ms = elapsed_ms(killed);
  MESSAGE("the waiter behind a killed holder was done " << waited_ms << " ms after the kill, of a "
                                                        << "lease with about 59 s left");
  // One look (50 ms) and the break; the rest is the machine. A third of the lease is the bound
  // because the claim is "not the lease", and a loaded gate has stretched a look to seconds.
  CHECK(waited_ms < 20000);
  const auto seen = reports(report);
  REQUIRE(seen.size() == 2);
  CHECK(seen[1].second == "taken");
  CHECK_FALSE(exists(path));
  // The dead holder's mark went with its lock (the waiter that broke it removed it), and the
  // waiter's own with its release.
  CHECK(marks_in(path) == 0);
  CHECK(line_size(path) == 0);
}

TEST_CASE("a holder that ends: a holder that keeps no mark is waited out by its lease, as before") {
  if (!have_probe()) return;
  const Isolated isolated;
  const Marks asked;
  test::TempDir dir("gpu_alive_old_holder");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");

  // The holder is a binary built before marks, as far as the lock can tell; the waiter is not.
  platform::Process holder, waiter;
  start_probe(holder, {"--on", "--no-alive", "--lock", path, "--lease", "4", "--refresh", "1",
                       "--report", report, "hold", "120000"});
  REQUIRE(eventually([&] { return reports(report).size() == 1; }, 20000));
  CHECK(lock_field(path, "alive").empty());  // the body is the protocol's six fields and no more
  CHECK(marks_in(path) == 0);
  CHECK(life_at(path) == gpu_lock::HolderLife::Unknown);
  start_probe(waiter, {"--on", "--lock", path, "--look", "50", "--report", report, "hold", "0"});
  REQUIRE(eventually([&] { return line_size(path) == 1; }, 20000));

  holder.kill();
  (void)holder.wait();
  const i64 killed = time::monotonic_ns();
  const i64 left_ms = lease_left_ms(path, reports(report)[0].first);  // nobody refreshes it now
  CHECK(waiter.wait() == 0);
  const i64 waited_ms = elapsed_ms(killed);
  MESSAGE("the waiter behind a killed holder with no mark was done after "
          << waited_ms << " ms, of a lease with " << left_ms << " ms left at least");
  CHECK(waited_ms >= left_ms);
  CHECK(waited_ms < 5000 + 50 + 4000);
  const auto seen = reports(report);
  REQUIRE(seen.size() == 2);
  CHECK(seen[1].second == "taken");
  CHECK_FALSE(exists(path));
}

TEST_CASE("a holder that ends: a waiter that judges nobody waits out a marked holder's lease") {
  if (!have_probe()) return;
  const Isolated isolated;
  const Marks asked;
  test::TempDir dir("gpu_alive_old_waiter");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");

  // The other pairing: the holder keeps a mark, the waiter was built before there were any.
  platform::Process holder, waiter;
  start_probe(holder, {"--on", "--lock", path, "--lease", "4", "--refresh", "1", "--report", report,
                       "hold", "120000"});
  REQUIRE(eventually([&] { return reports(report).size() == 1; }, 20000));
  CHECK_FALSE(lock_field(path, "alive").empty());
  // What a reader that knows nothing of marks reads is what it always read.
  const gpu_lock::State held = lock_at(path);
  CHECK(held.readable);
  CHECK(held.pid == reports(report)[0].first);
  CHECK(held.owner == "claude-engine");
  CHECK_FALSE(held.expired);
  start_probe(waiter, {"--on", "--no-alive", "--lock", path, "--look", "50", "--report", report,
                       "hold", "0"});
  REQUIRE(eventually([&] { return line_size(path) == 1; }, 20000));

  holder.kill();
  (void)holder.wait();
  const i64 killed = time::monotonic_ns();
  const i64 left_ms = lease_left_ms(path, reports(report)[0].first);
  CHECK(waiter.wait() == 0);
  const i64 waited_ms = elapsed_ms(killed);
  MESSAGE("a waiter without the judgement was done after " << waited_ms << " ms, of a lease with "
                                                           << left_ms << " ms left at least");
  CHECK(waited_ms >= left_ms);
  CHECK(waited_ms < 5000 + 50 + 4000);
  REQUIRE(reports(report).size() == 2);
  CHECK(reports(report)[1].second == "taken");
  CHECK_FALSE(exists(path));
  // It broke the lock by the rule it knows and left the dead holder's mark where it was; and a
  // later holder that does know marks leaves a young one alone (k_alive_orphan_s).
  CHECK(marks_in(path) == 1);
  const Run next = probe({"--on", "--lock", path, "--report", report, "hold", "0"});
  CHECK_MESSAGE(next.exit_code == 0, next.output);
  CHECK(marks_in(path) == 1);
}

TEST_CASE("a holder that ends: a child still on the card keeps its dead parent's mark held") {
  if (!have_probe()) return;
  const Isolated isolated;
  const Marks asked;
  test::TempDir dir("gpu_alive_child");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");
  // As "a parent that dies first hands the lock to its child", with a lease so long that the
  // child (3 s) is done with most of the dead parent's lease still to run: nothing below waits
  // for it, so its length costs the case nothing.
  run_parent_that_dies(path, report, {"hold", "3000"});
  const auto seen = reports(report);
  REQUIRE(seen.size() == 2);
  CHECK(seen[0].second == "taken");
  CHECK(seen[1].second == "parents");

  // The parent is gone and its lock stands. The child uses the card on that hold and joined its
  // mark, so the system still says "held": no waiter may call this hold ended.
  const gpu_lock::State left = lock_at(path);
  REQUIRE(left.pid == seen[0].first);
  REQUIRE_FALSE(left.expired);
  CHECK(life_at(path) == gpu_lock::HolderLife::Alive);
  // The child ends inside the lease. From then nobody holds the mark, and the next process to ask
  // breaks the dead parent's lock without waiting for what is left of it.
  REQUIRE(eventually([&] { return life_at(path) == gpu_lock::HolderLife::Ended; }, 20000));
  CHECK_FALSE(lock_at(path).expired);
  const Run next = probe({"--on", "--lock", path, "--report", report, "hold", "0"});
  CHECK_MESSAGE(next.exit_code == 0, next.output);
  CHECK(next.output.find("a holder whose process has ended") != std::string::npos);
  CHECK(reports(report).back().second == "taken");
  CHECK_FALSE(exists(path));
  CHECK(marks_in(path) == 0);
}

TEST_CASE("a holder that ends: a child that knows nothing of marks holds its dead parent's too") {
  if (!have_probe()) return;
  const Isolated isolated;
  const Marks asked;
  test::TempDir dir("gpu_alive_inherited");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");
  // --no-alive: the child joins nothing, as a binary built before marks would not. It holds the
  // mark all the same, because it was started with its parent's handles; that is also what covers
  // a child from its first instruction, before it could have joined anything.
  run_parent_that_dies(path, report, {"--no-alive", "hold", "3000"});
  const auto seen = reports(report);
  REQUIRE(seen.size() == 2);
  CHECK(seen[1].second == "parents");
  const gpu_lock::State left = lock_at(path);
  REQUIRE(left.pid == seen[0].first);
  REQUIRE_FALSE(left.expired);
  CHECK(life_at(path) == gpu_lock::HolderLife::Alive);
  REQUIRE(eventually([&] { return life_at(path) == gpu_lock::HolderLife::Ended; }, 20000));
  CHECK_FALSE(lock_at(path).expired);  // the child's end, not the lease's
}

TEST_CASE("a holder that ends: a mark somebody joined is held until the last of them lets go") {
  test::TempDir dir("gpu_alive_joined");
  const std::string path = dir.file("gpu.lock");
  const gpu_lock::Identity self = stranger();
  if (self.host.empty()) {
    MESSAGE("this machine has no host name: no mark is judged here");
    return;
  }
  gpu_lock::detail::MarkHandle maker, child;
  REQUIRE(maker.make(path, self.pid));
  const std::string body =
      gpu_lock::detail::lock_body("claude-engine", "a holder", self.pid, "2026-12-21T00:00:00Z",
                                  now_s() + 600, self.host, &maker.mark());
  write_file(path, body);
  REQUIRE(child.join(path, gpu_lock::detail::parse_lock(body)));
  CHECK(child.joined());
  // The maker's process ends: its handle goes and its mark's name stays.
  REQUIRE(maker.stray_close_for_test(/*past_the_protection=*/true));
  CHECK(life_at(path) == gpu_lock::HolderLife::Alive);
  child.release();
  CHECK(marks_in(path) == 1);  // a joined mark's name is its maker's to remove
  CHECK(life_at(path) == gpu_lock::HolderLife::Ended);
  maker.abandon();  // the handle is gone already: only the name is left to remove
  CHECK(marks_in(path) == 0);
  CHECK(life_at(path) == gpu_lock::HolderLife::Unknown);
}

TEST_CASE("a holder that ends: a live holder whose mark was closed goes back to its lease") {
  const Isolated isolated;
  test::TempDir dir("gpu_alive_stray_close");
  const std::string path = dir.file("gpu.lock");
  if (stranger().host.empty()) {
    MESSAGE("this machine has no host name: no mark is judged here");
    return;
  }
  gpu_lock::HoldConfig config = config_at(path);
  config.alive = true;
  config.refresh_s = 1;
  gpu_lock::DeviceHold hold;
  REQUIRE(hold.acquire(config) == gpu_lock::HoldMode::Taken);
  REQUIRE(life_at(path) == gpu_lock::HolderLife::Alive);
#if defined(_WIN32)
  // A close of the mark's number by somebody who does not know what it is: refused here, and
  // nothing has changed. (Elsewhere nothing can refuse one.)
  CHECK_FALSE(gpu_lock::detail::stray_close_of_the_holds_mark_for_test(false));
  CHECK(eventually([&] { return life_at(path) == gpu_lock::HolderLife::Alive; }, 2000));
#endif
  // One that got through: the holder finds it at its next refresh, and its lock names no mark from
  // then on, so no waiter can call this process ended.
  REQUIRE(gpu_lock::detail::stray_close_of_the_holds_mark_for_test(true));
  CHECK(eventually([&] { return lock_field(path, "alive").empty(); }, 20000));
  CHECK(life_at(path) == gpu_lock::HolderLife::Unknown);
  CHECK(marks_in(path) == 0);
  const gpu_lock::State held = lock_at(path);  // and the hold itself goes on
  CHECK(held.pid == config.self.pid);
  CHECK_FALSE(held.expired);
  CHECK(gpu_lock::hold_status().keeper_running);
  hold.release();
  CHECK_FALSE(exists(path));
}

TEST_CASE("a holder that ends: only a mark at its name, free, and the file named is an end") {
  const Isolated isolated;
  test::TempDir dir("gpu_alive_judge");
  const std::string path = dir.file("gpu.lock");
  gpu_lock::HoldConfig config = config_at(path);
  config.alive = true;
  const gpu_lock::Identity self = stranger();
  if (self.host.empty()) {
    MESSAGE("this machine has no host name: no mark is judged here");
    return;
  }
  const gpu_lock::HolderLife unknown = gpu_lock::HolderLife::Unknown;

  std::string name, kind, id;
  {
    gpu_lock::DeviceHold hold;
    REQUIRE(hold.acquire(config) == gpu_lock::HoldMode::Taken);
    name = lock_field(path, "alive");
    kind = lock_field(path, "alive_kind");
    id = lock_field(path, "alive_id");
    REQUIRE_FALSE(name.empty());
    CHECK_FALSE(kind.empty());
    CHECK_FALSE(id.empty());
    CHECK(marks_in(path) == 1);
    // Held, by this very process: the answer is the system's, whoever asks.
    CHECK(gpu_lock::holder_life(path, self) == gpu_lock::HolderLife::Alive);
    // A waiter on another host cannot ask this host's system, and concludes nothing.
    gpu_lock::Identity elsewhere = self;
    elsewhere.host = "another-host";
    CHECK(gpu_lock::holder_life(path, elsewhere) == unknown);
    hold.release();
  }
  CHECK_FALSE(exists(path));
  CHECK(marks_in(path) == 0);  // a release removes its mark, name first

  const std::string host = self.host;
  auto crafted = [&](std::string_view owner, std::string_view alive, std::string_view alive_kind,
                     std::string_view alive_id, std::string_view at_host) {
    JsonValue o = JsonValue::object();
    o.set("owner", owner);
    o.set("purpose", std::string_view("a crafted holder"));
    o.set("pid", k_other_pid);
    o.set("started", gpu_lock::format_iso8601_utc(now_s() - 10));
    o.set("expires", gpu_lock::format_iso8601_utc(now_s() + 600));
    o.set("host", at_host);
    o.set("alive", alive);
    o.set("alive_kind", alive_kind);
    o.set("alive_id", alive_id);
    return write_json(o, JsonWriteOptions{.pretty = false});
  };
  // The lock names a mark that is not there (what a release looks like to a late reader).
  write_file(path, crafted("claude-engine", name, kind, id, host));
  CHECK(gpu_lock::holder_life(path, self) == unknown);
  // A file at the name that nobody holds and that is not the file the lock names.
  write_file(gpu_lock::alive_directory(path) + "/" + name, "");
  write_file(path, crafted("claude-engine", name, kind, id + "x", host));
  CHECK(gpu_lock::holder_life(path, self) == unknown);
  // Another platform's kind of mark; another host's lock; a person's; a name that is no mark's.
  write_file(path, crafted("claude-engine", name, "some-other-kind", id, host));
  CHECK(gpu_lock::holder_life(path, self) == unknown);
  write_file(path, crafted("claude-engine", name, kind, id, "another-host"));
  CHECK(gpu_lock::holder_life(path, self) == unknown);
  write_file(path, crafted("marc", name, kind, id, host));
  CHECK(gpu_lock::holder_life(path, self) == unknown);
  write_file(path, crafted("claude-engine", "../" + name, kind, id, host));
  CHECK(gpu_lock::holder_life(path, self) == unknown);
  // And a lock as every other tool writes it, with no mark at all.
  write_file(path, lock_json("astra-blender", 4321, now_s() + 600, host));
  CHECK(gpu_lock::holder_life(path, self) == unknown);
}

TEST_CASE("device hold: a process about to end without its exit handlers lets the lock go") {
  const Isolated isolated;
  // With marks asked for and without: a holder that lets go of its own lock judges nobody (T397).
  for (const bool alive : {false, true}) {
    CAPTURE(alive);
    test::TempDir dir("gpu_hold_release_for_exit");
    const std::string path = dir.file("gpu.lock");
    gpu_lock::HoldConfig config = config_at(path);
    config.alive = alive;
    gpu_lock::DeviceHold hold;
    REQUIRE(hold.acquire(config) == gpu_lock::HoldMode::Taken);
    CHECK(exists(path));
    CHECK(marks_in(path) == (alive ? 1u : 0u));
    gpu_lock::release_for_exit();
    CHECK_FALSE(exists(path));
    CHECK(marks_in(path) == 0);
    CHECK(gpu_lock::hold_status().devices == 0);
    CHECK_FALSE(gpu_lock::hold_status().keeper_running);
    hold.release();  // the device going afterwards finds nothing left to do
    CHECK(gpu_lock::hold_status().devices == 0);
    gpu_lock::release_for_exit();  // and with no hold it does nothing
    CHECK_FALSE(exists(path));
  }
}

TEST_CASE("device hold: a fault's hook deletes the lock this process wrote, once, and only that") {
  const Isolated isolated;
  test::TempDir dir("gpu_hold_release_after_fault");
  const std::string path = dir.file("gpu.lock");
  gpu_lock::HoldConfig config = config_at(path);
  gpu_lock::release_after_fault();  // nothing held: nothing to do
  {
    gpu_lock::DeviceHold hold;
    REQUIRE(hold.acquire(config) == gpu_lock::HoldMode::Taken);
    gpu_lock::release_after_fault();
    CHECK_FALSE(exists(path));
    // One file deleted and nothing else: no mutex was asked for, no thread was stopped.
    CHECK(gpu_lock::hold_status().devices == 1);
    CHECK(gpu_lock::hold_status().keeper_running);
    // What stands at the path from here on is the next holder's, whatever this process still does.
    const std::string next =
        lock_json("astra-blender", k_other_pid, now_s() + 600, config.self.host);
    write_file(path, next);
    gpu_lock::release_after_fault();
    CHECK(read_file(path) == next);
    hold.release();
    CHECK(read_file(path) == next);
    std::filesystem::remove(std::filesystem::path(path));
  }
  // A lock held on this process's behalf is its parent's to let go.
  config.self.holder_pid = 4242;
  const std::string parents = lock_json(config.self.owner, 4242, now_s() + 600, config.self.host);
  write_file(path, parents);
  {
    gpu_lock::DeviceHold hold;
    REQUIRE(hold.acquire(config) == gpu_lock::HoldMode::Parents);
    gpu_lock::release_after_fault();
    CHECK(read_file(path) == parents);
  }
  CHECK(read_file(path) == parents);
  std::filesystem::remove(std::filesystem::path(path));
  // A lock that names a mark is left to it: the system lets the mark go when the process ends.
  config.self.holder_pid = 0;
  config.alive = true;
  gpu_lock::DeviceHold marked;
  REQUIRE(marked.acquire(config) == gpu_lock::HoldMode::Taken);
  REQUIRE(marks_in(path) == 1);
  gpu_lock::release_after_fault();
  CHECK(lock_at(path).pid == config.self.pid);
  CHECK(marks_in(path) == 1);
  marked.release();
  CHECK_FALSE(exists(path));
}

TEST_CASE("device hold: a holder that ends hard has let go, and the next is served at once") {
  if (!have_probe()) return;
  // The two ends engine-view makes, by a probe that opens no device: `_Exit` after the exit's
  // release, and an abort() whose hook makes the fault's (roadmap T397). Marks are not asked for,
  // so nothing but the holder's own release can serve the waiter inside the lease of a minute.
  struct End {
    const char* how;
    i32 code;
  };
  for (const End& end : {End{"lost", platform::k_exit_device_lost},
                         End{"fault", platform::k_exit_crashed}}) {
    CAPTURE(end.how);
    const Isolated isolated;
    test::TempDir dir("gpu_hold_ends_hard");
    const std::string path = dir.file("gpu.lock");
    const std::string report = dir.file("report.txt");
    const std::string go = dir.file("end-now");

    platform::Process holder, waiter;
    start_probe(holder, {"--on", "--lock", path, "--lease", "60", "--report", report, "ends-hard",
                         end.how, go});
    REQUIRE(eventually([&] { return reports(report).size() == 1; }, 20000));
    CHECK(reports(report)[0].second == "taken");
    CHECK(lock_field(path, "alive").empty());
    start_probe(waiter, {"--on", "--lock", path, "--look", "50", "--report", report, "hold", "0"});
    REQUIRE(eventually([&] { return line_size(path) == 1; }, 20000));
    CHECK(reports(report).size() == 1);  // behind a live holder, and not served

    write_file(go, "now");
    CHECK(holder.wait() == end.code);
    const i64 ended = time::monotonic_ns();
    CHECK(waiter.wait() == 0);
    const i64 waited_ms = elapsed_ms(ended);
    MESSAGE("the waiter behind a holder that ended by '" << end.how << "' was done " << waited_ms
                                                         << " ms after it, of a lease of 60 s");
    // A third of the lease, as the killed holder's case has it: the claim is "not the lease".
    CHECK(waited_ms < 20000);
    const auto seen = reports(report);
    REQUIRE(seen.size() == 2);
    CHECK(seen[1].second == "taken");
    CHECK_FALSE(exists(path));
    CHECK(line_size(path) == 0);
  }
}

TEST_CASE("the line: waiters are served in arrival order, and one that asks again goes last") {
  if (!have_probe()) return;
  const Isolated isolated;
  test::TempDir dir("gpu_line_order");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");
  write_file(path,
             lock_json("astra-blender", 4321, now_s() + 600, gpu_lock::current_identity().host));

  // The one that will ask twice arrives first; three more arrive behind it, one at a time.
  platform::Process again, first, second, third;
  start_probe(again,
              {"--on", "--lock", path, "--look", "50", "--report", report, "holds", "2", "300"});
  REQUIRE(eventually([&] { return line_size(path) == 1; }, 20000));
  platform::Process* later[] = {&first, &second, &third};
  for (usize i = 0; i < 3; ++i) {
    start_probe(*later[i],
                {"--on", "--lock", path, "--look", "50", "--report", report, "hold", "300"});
    REQUIRE(eventually([&] { return line_size(path) == i + 2; }, 20000));
  }
  const Vector<gpu_lock::Waiter> line = gpu_lock::read_line(path, now_s());
  REQUIRE(line.size() == 4);
  CHECK(reports(report).empty());  // nobody passed the holder

  const i64 released = time::monotonic_ns();
  (void)std::filesystem::remove(std::filesystem::path(path));
  CHECK(again.wait() == 0);
  CHECK(first.wait() == 0);
  CHECK(second.wait() == 0);
  CHECK(third.wait() == 0);
  MESSAGE("five holds of 300 ms served in " << elapsed_ms(released) << " ms");

  // Served as they stood, and the first one's second ask after the three that were waiting when
  // it let go: without the line it would have had the lock back before any of them looked.
  const auto seen = reports(report);
  REQUIRE(seen.size() == 5);
  for (u32 i = 0; i < 4; ++i) {
    CHECK(seen[i].first == line[i].pid);
    CHECK(seen[i].second == "taken");
  }
  CHECK(seen[4].first == line[0].pid);
  CHECK(seen[4].second == "taken");
  CHECK_FALSE(exists(path));
  CHECK(line_size(path) == 0);
}

TEST_CASE("the line: a waiter killed in the line stops counting within its ticket's lease") {
  if (!have_probe()) return;
  const Isolated isolated;
  test::TempDir dir("gpu_line_dead_waiter");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");
  write_file(path,
             lock_json("astra-blender", 4321, now_s() + 600, gpu_lock::current_identity().host));

  platform::Process doomed, behind;
  start_probe(doomed, {"--on", "--lock", path, "--look", "50", "--ticket", "3", "--report", report,
                       "hold", "60000"});
  REQUIRE(eventually([&] { return line_size(path) == 1; }, 20000));
  start_probe(behind, {"--on", "--lock", path, "--look", "50", "--report", report, "hold", "0"});
  REQUIRE(eventually([&] { return line_size(path) == 2; }, 20000));

  doomed.kill();  // TerminateProcess / SIGKILL: its ticket stays, refreshed by nobody
  (void)doomed.wait();
  const i64 killed = time::monotonic_ns();
  (void)std::filesystem::remove(std::filesystem::path(path));  // and the lock is free
  CHECK(behind.wait() == 0);
  const i64 waited_ms = elapsed_ms(killed);
  MESSAGE("the waiter behind a killed one had the free lock after " << waited_ms << " ms");
  // The dead ticket's lease (3 s, counted in whole seconds, so under 4) and one look; the rest
  // is the machine.
  CHECK(waited_ms < 4000 + 50 + 4000);
  const auto seen = reports(report);
  REQUIRE(seen.size() == 1);
  CHECK(seen[0].second == "taken");
  CHECK_FALSE(exists(path));
  CHECK(line_size(path) == 0);  // the one behind removed the dead ticket as it passed
}

TEST_CASE(
    "the line: a holder that is killed is broken after its lease, and the line keeps its order") {
  if (!have_probe()) return;
  const Isolated isolated;
  test::TempDir dir("gpu_line_dead_holder");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");

  platform::Process holder, first, second;
  start_probe(holder, {"--on", "--lock", path, "--lease", "3", "--refresh", "1", "--report", report,
                       "hold", "60000"});
  REQUIRE(eventually([&] { return reports(report).size() == 1; }, 20000));
  start_probe(first, {"--on", "--lock", path, "--look", "50", "--report", report, "hold", "200"});
  REQUIRE(eventually([&] { return line_size(path) == 1; }, 20000));
  start_probe(second, {"--on", "--lock", path, "--look", "50", "--report", report, "hold", "200"});
  REQUIRE(eventually([&] { return line_size(path) == 2; }, 20000));
  const Vector<gpu_lock::Waiter> line = gpu_lock::read_line(path, now_s());
  REQUIRE(line.size() == 2);

  holder.kill();
  (void)holder.wait();
  const i64 killed = time::monotonic_ns();
  CHECK(first.wait() == 0);
  CHECK(second.wait() == 0);
  const i64 waited_ms = elapsed_ms(killed);
  MESSAGE("two waiters behind a killed holder were both done after " << waited_ms << " ms");
  CHECK(waited_ms < 4000 + 2 * 250 + 4000);  // its lease, as before the line; then two short holds
  const auto seen = reports(report);
  REQUIRE(seen.size() == 3);
  CHECK(seen[1].first == line[0].pid);  // the head broke the expired lock and took it
  CHECK(seen[2].first == line[1].pid);
  CHECK_FALSE(exists(path));
}

TEST_CASE("the line: a late short job is not starved by holders that keep asking again") {
  if (!have_probe()) return;
  const Isolated isolated;
  test::TempDir dir("gpu_line_late");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");
  const std::string late_report = dir.file("late.txt");

  // Two holders that each take the lock thirty times, 100 ms a hold, asking again the moment they
  // let go: six seconds of holds between them and a look of the line between each two, which is
  // the least this case can take (the loop has to outlast a third process's start on a busy
  // machine, or the case shows nothing). Before the line, whichever held it took it back before
  // anyone looked.
  platform::Process one, two, late;
  const std::vector<std::string> loop = {"--on",     "--lock", path,    "--look", "50",
                                         "--report", report,   "holds", "30",     "100"};
  start_probe(one, loop);
  start_probe(two, loop);
  REQUIRE(eventually([&] { return reports(report).size() >= 4; }, 20000));
  start_probe(late, {"--on", "--lock", path, "--look", "50", "--report", late_report, "hold", "0"});
  // The moment the late one is seen in the line (its purpose says "hold", theirs "holds"), or has
  // already been served.
  usize holds_before = 0;
  REQUIRE(eventually(
      [&] {
        holds_before = reports(report).size();
        if (!reports(late_report).empty()) return true;
        for (const gpu_lock::Waiter& w : gpu_lock::read_line(path, now_s())) {
          if (w.purpose == "gpu lock probe: hold") return true;
        }
        return false;
      },
      20000));
  CHECK(late.wait() == 0);
  const usize holds_after = reports(report).size();
  CHECK(one.wait() == 0);
  CHECK(two.wait() == 0);
  REQUIRE(reports(late_report).size() == 1);
  CHECK(reports(report).size() == 60);
  // Ahead of it when it arrived: the hold in progress and the other holder, already waiting.
  // Three more allow for the holds that ended between this case's two looks.
  MESSAGE("the late job was served after " << (holds_after - holds_before)
                                           << " more holds, of 60 in all; it arrived after "
                                           << holds_before);
  CHECK(holds_after - holds_before <= 2 + 3);
  CHECK(holds_before < 45);  // or the case showed nothing: it must arrive while they still loop
}

// T215: the case below replaces the lock under two probes that read it four times a second, and on
// a busy machine its one rename met a reader (`device_hold_tests.cpp(674)`). Here a reader holds
// the lock open for a fifth of a second, as a slow probe's read or the scanner would, while the
// file is replaced: the replace waits it out, as the lock's own writers do, and the new bytes are
// the lock's. (On Windows the first tries fail while the reader has it; elsewhere a rename never
// waits for a reader.)
TEST_CASE("the line: a lock replaced under a reader that holds it open is replaced") {
  test::TempDir dir("gpu_line_replace_read");
  const std::string path = dir.file("gpu.lock");
  write_file(path, "old");
  std::atomic<bool> open{false};
  std::thread reader([&] {
    std::ifstream in(path, std::ios::binary);
    open.store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  });
  while (!open.load())
    std::this_thread::yield();
  const int tries = replace_file(path, "new");
  reader.join();
  MESSAGE("the replace took " << tries << " tries");
  CHECK(read_file(path) == "new");
#if defined(_WIN32)
  CHECK(tries > 1);  // the reader was in its way: the case shows what it is for
#endif
}

TEST_CASE("the line: a holder without a ticket is waited for, and takes nothing from the order") {
  if (!have_probe()) return;
  const Isolated isolated;
  test::TempDir dir("gpu_line_old");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");
  const std::string host = gpu_lock::current_identity().host;
  // A tool built before the line holds the lock: a lock file, and no ticket anywhere.
  write_file(path, lock_json("astra-blender", 4321, now_s() + 600, host, "bake: desert"));

  platform::Process first, second;
  start_probe(first, {"--on", "--lock", path, "--look", "50", "--report", report, "hold", "200"});
  REQUIRE(eventually([&] { return line_size(path) == 1; }, 20000));
  start_probe(second, {"--on", "--lock", path, "--look", "50", "--report", report, "hold", "200"});
  REQUIRE(eventually([&] { return line_size(path) == 2; }, 20000));
  const Vector<gpu_lock::Waiter> line = gpu_lock::read_line(path, now_s());
  REQUIRE(line.size() == 2);

  // It lets go, and a second such tool — another worktree's older binary, whose own look landed
  // in that instant — has the lock before the head of the line does. That is the worst an old
  // binary does to a line of new ones: it is not in the line, so it can be served out of turn;
  // the line sees one more holder, waits for it, and loses neither its order nor a file.
  const std::string barged =
      lock_json("claude-engine", k_other_pid, now_s() + 600, host, "an older test");
  (void)replace_file(path, barged);
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  CHECK(reports(report).empty());
  CHECK(read_file(path) == barged);
  CHECK(line_size(path) == 2);

  (void)std::filesystem::remove(std::filesystem::path(path));
  CHECK(first.wait() == 0);
  CHECK(second.wait() == 0);
  const auto seen = reports(report);
  REQUIRE(seen.size() == 2);
  CHECK(seen[0].first == line[0].pid);
  CHECK(seen[1].first == line[1].pid);
  CHECK_FALSE(exists(path));
}

TEST_CASE("the line: a wait that runs out says where the process stood") {
  const Isolated isolated;
  test::TempDir dir("gpu_line_give_up");
  const std::string path = dir.file("gpu.lock");
  const gpu_lock::Identity self = gpu_lock::current_identity();
  write_file(path, lock_json("astra-blender", 4321, now_s() + 600, self.host, "bake: desert"));

  // Another process has been in the line for twelve seconds; this one stands behind it, and its
  // give-up line names the lock's holder, its own place and who is first.
  const std::string out_path = dir.file("out.txt");
  std::FILE* out = nullptr;
#if defined(_MSC_VER)
  (void)fopen_s(&out, out_path.c_str(), "wb");
#else
  out = std::fopen(out_path.c_str(), "wb");
#endif
  REQUIRE(out != nullptr);
  {
    // Another process's ticket, as that process would have written it: ahead of this one.
    const std::string directory = gpu_lock::line_directory(path);
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(directory), ec);
    const i64 arrived_ms = time::wall_unix_ms() - 12'000;
    char name[96];
    std::snprintf(name, sizeof(name), "t-%016lld-%016lld-%010llu-0000.json",
                  static_cast<long long>(arrived_ms + 120'000), static_cast<long long>(arrived_ms),
                  static_cast<unsigned long long>(k_other_pid));
    write_file(directory + "/" + name,
               lock_json("claude-engine", k_other_pid, now_s() + 600, self.host, "gfx tests"));
  }
  gpu_lock::HoldConfig config = config_at(path);
  config.out = out;
  config.look_ms = 50;
  // The deadline is whole Unix seconds and a look gives up once the clock's second reaches it, so
  // `now + 1` waits anywhere from a second to nothing: a run that reads `now` late in its second
  // reaches the deadline at its first look and gives up with no wait, and a give-up with no wait
  // owes no "waiting" line (its give-up line already names the holder and the place). This case is
  // about a wait that happened, so its deadline holds at least the first look: that look comes
  // before any sleep, after a few file operations (a ticket written, the line and the lock read),
  // far under the clock's one-second resolution, so one second past the resolution is enough —
  // `now + 2` waits between one and two seconds, and the first look always finds the second
  // before the deadline. (The 50 ms looks after it only decide how soon past the deadline it ends.)
  config.wait_until_unix_s = now_s() + 2;
  {
    gpu_lock::DeviceHold hold;
    CHECK(hold.acquire(config) == gpu_lock::HoldMode::GaveUp);
  }
  std::fclose(out);
  const std::string said = read_file(out_path);
  CHECK_MESSAGE(said.find("waiting for the GPU lock, held by 'astra-blender'") != std::string::npos,
                said);
  CHECK_MESSAGE(said.find("gave up waiting for the GPU lock") != std::string::npos, said);
  CHECK_MESSAGE(said.find("bake: desert") != std::string::npos, said);
  CHECK_MESSAGE(said.find("behind 1 of the 2 in the line, first 'claude-engine' (pid 999999937): "
                          "gfx tests, waiting 1") != std::string::npos,
                said);
  CHECK(line_size(path) == 1);  // this process's ticket went with its give-up
}

TEST_CASE("the line: gpu-lock.ps1 status prints the holder and the line a C++ waiter stands in") {
  if (!have_probe()) return;
  const std::string script =
      test::data_path(ENGINE_SOURCE_DIR "/tools/gpu-lock.ps1", "tools/gpu-lock.ps1");
  if (!test::path_exists(script)) {
    MESSAGE("not in this bundle: " << script);
    return;
  }
  const Isolated isolated;
  test::TempDir dir("gpu_line_status");
  const std::string path = dir.file("gpu.lock");
  const std::string report = dir.file("report.txt");
  write_file(path, lock_json("astra-blender", 4321, now_s() + 600,
                             gpu_lock::current_identity().host, "bake: desert"));
  platform::Process first, second;
  start_probe(first, {"--on", "--lock", path, "--look", "50", "--report", report, "hold", "0"});
  REQUIRE(eventually([&] { return line_size(path) == 1; }, 20000));
  start_probe(second,
              {"--on", "--lock", path, "--look", "50", "--report", report, "holds", "1", "0"});
  REQUIRE(eventually([&] { return line_size(path) == 2; }, 20000));

  const std::vector<std::string> args = {"pwsh",   "-NoProfile", "-File", script,
                                         "status", "-LockFile",  path};
  const std::vector<std::string_view> argv(args.begin(), args.end());
  platform::Process status;
  std::string error;
  std::string output;
  const bool ran =
      status.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error, true);
  if (ran) {
    status.close_stdin();
    status.read_all(output);
    CHECK_MESSAGE(status.wait() == 2, output);  // held
    // The two tickets this module wrote, read by the PowerShell half, in the line's order.
    const usize holder = output.find("bake: desert");
    const usize one = output.find("1. 'claude-engine'");
    const usize hold = output.find("gpu lock probe: hold,");
    const usize two = output.find("2. 'claude-engine'");
    const usize holds = output.find("gpu lock probe: holds,");
    CHECK_MESSAGE(holder != std::string::npos, output);
    CHECK_MESSAGE((one != std::string::npos && hold != std::string::npos && one < hold), output);
    CHECK_MESSAGE(
        (two != std::string::npos && holds != std::string::npos && hold < two && two < holds),
        output);
  } else {
    MESSAGE("skipped: no pwsh to run tools/gpu-lock.ps1: " << error);
  }
  (void)std::filesystem::remove(std::filesystem::path(path));
  CHECK(first.wait() == 0);
  CHECK(second.wait() == 0);
}
