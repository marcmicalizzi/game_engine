// The machine-wide GPU lock from the harness's side: what a reading of it makes of the machine
// state (quiet or not, the description, the JSON, the WARNING) and what `--gpu-lock` does to a
// run. The lock itself — reading, the lease, breaking, releasing — is foundation/gpu_lock's and
// tested there (docs/subsystems/gpu_lock.md). Every case writes its lock into its own scratch
// directory and points the reader or the run at it, so the machine's real lock — and whoever
// holds it while the suite runs — never reaches a result.

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/time/time.h>
#include <foundation/bench/bench.h>
#include <foundation/bench/machine_state.h>
#include <foundation/gpu_lock/gpu_lock.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>

using namespace engine;

namespace {

i64 now_s() { return time::wall_unix_ms() / 1000; }

// A pid no test process has: the "somebody else" of every case.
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

bench::MachineState calm() {
  bench::MachineState s;
  s.cpu_valid = true;
  s.cpu_total_pct = 3.0;
  s.cpu_own_pct = 1.0;
  s.cpu_others_pct = 2.0;
  s.gpu_valid = true;
  s.gpu_util_pct = 2.0;
  s.gpu_memory_used_mib = 900;
  s.gpu_memory_total_mib = 32607;
  s.session_locked = bench::Tristate::No;
  return s;
}

class CalmSampler final : public bench::MachineSampler {
 public:
  bench::MachineState sample(i64) override {
    ++calls;
    return calm();
  }
  usize calls = 0;
};

// Sees the lock from inside a measured benchmark, which is the only place that can say whether
// the run held it *while* it measured.
std::string g_probe_path;
bool g_probe_saw_mine = false;

ENGINE_BENCH(gpulock_probe, "test.gpulock.probe") {
  if (!g_probe_path.empty()) {
    const gpu_lock::State s = gpu_lock::read(g_probe_path, gpu_lock::current_identity(), now_s());
    g_probe_saw_mine = g_probe_saw_mine || (s.present && s.mine);
  }
  u64 x = 0;
  while (state.keep_running()) {
    ++x;
    bench::keep(x);
  }
}

bench::Options probe_run(const std::string& lock_path, bench::MachineSampler* sampler) {
  bench::Options o;
  o.filter = "test.gpulock.probe";
  o.pin = false;
  o.quiet = true;
  o.repeats = 2;
  o.warmup_repeats = 0;
  o.min_time_ns = 100'000;
  o.sampler = sampler;
  o.gpu_lock_path = lock_path;
  o.gpu_lock_timeout_s = 0;  // one look: a case never waits on a lock it wrote itself
  return o;
}

// `--gpu-lock --wait-quiet=30`, looking every millisecond: a case that is right ends long before
// the thirty seconds, and one that is wrong ends at them.
bench::Options waiting_run(const std::string& lock_path, bench::MachineSampler* sampler) {
  bench::Options o = probe_run(lock_path, sampler);
  o.gpu_lock = true;
  o.wait_quiet_s = 30;
  o.wait_quiet_poll_ms = 1;
  return o;
}

// Answers from a list, the last one standing: `q` a quiet machine, `b` others at 64 % of the CPU,
// `g` a card at 97 %. Each sample also writes where the lock was when it was taken, so a case
// reads the order of the waits and the hold off `log`: "free free held held".
class LoggedSampler final : public bench::MachineSampler {
 public:
  LoggedSampler(std::string lock_path, std::string answers)
      : lock_path_(std::move(lock_path)), answers_(std::move(answers)) {}
  bench::MachineState sample(i64) override {
    const gpu_lock::State lock =
        gpu_lock::read(lock_path_, gpu_lock::current_identity(), now_s());
    if (!log.empty()) log += ' ';
    log += !lock.present ? "free" : lock.mine ? "held" : "other";
    bench::MachineState s = calm();
    const char answer = answers_[std::min(next_, answers_.size() - 1)];
    ++next_;
    if (answer == 'b') s.cpu_others_pct = 64.0;
    if (answer == 'g') s.gpu_util_pct = 97.0;
    return s;
  }
  std::string log;

 private:
  std::string lock_path_;
  std::string answers_;
  usize next_ = 0;
};

// The first line of a run's JSON: its header. Null when there is none, which every check fails on.
JsonValue read_header(const std::string& json_path) {
  std::ifstream in(json_path);
  std::string line;
  JsonValue header;
  if (std::getline(in, line)) (void)parse_json(line, header);
  return header;
}

}  // namespace

TEST_CASE("gpu lock: absent is quiet") {
  test::TempDir dir("gpu_lock_absent");
  bench::MachineState s = calm();
  s.gpu_lock = gpu_lock::read(dir.file("gpu.lock"), gpu_lock::current_identity(), now_s());
  CHECK_FALSE(s.gpu_lock.held_by_other());
  CHECK(bench::is_quiet(s, bench::QuietThresholds{}));
  CHECK(bench::describe(s).find("gpu lock free") != std::string::npos);
  CHECK(bench::machine_state_json(s)["gpu_lock"].is_null());
}

TEST_CASE("gpu lock: held by somebody else is not quiet, whatever the GPU sample says") {
  test::TempDir dir("gpu_lock_other");
  const std::string path = dir.file("gpu.lock");
  const gpu_lock::Identity self = gpu_lock::current_identity();

  // Another tool on the machine: the Blender agent, rendering, with an idle-looking GPU sample.
  write_file(path, lock_json("astra-blender", 4321, now_s() + 1800, self.host, "bake: desert"));
  bench::MachineState s = calm();
  s.gpu_lock = gpu_lock::read(path, self, now_s());
  CHECK(s.gpu_lock.held_by_other());
  CHECK_FALSE(bench::is_quiet(s, bench::QuietThresholds{}));
  CHECK(bench::describe(s).find("gpu lock held by 'astra-blender': bake: desert") !=
        std::string::npos);

  JsonValue json = bench::machine_state_json(s);
  REQUIRE(json["gpu_lock"].is_object());
  CHECK(json["gpu_lock"]["owner"] == JsonValue("astra-blender"));
  CHECK(json["gpu_lock"]["mine"] == JsonValue(false));
  CHECK(json["gpu_lock"]["expired"] == JsonValue(false));

  // The WARNING names the lock, in the one sentence write-ups already explain.
  const std::string warn_path = dir.file("warning.txt");
  std::FILE* f = nullptr;
#if ENGINE_COMPILER_MSVC
  (void)fopen_s(&f, warn_path.c_str(), "wb");
#else
  f = std::fopen(warn_path.c_str(), "wb");
#endif
  REQUIRE(f != nullptr);
  CHECK(bench::warn_if_busy(s, bench::QuietThresholds{}, f));
  std::fclose(f);
  CHECK(read_file(warn_path).find("the GPU lock was held by 'astra-blender'") != std::string::npos);

  // Another *engine* agent: the same owner label, a different process.
  write_file(path, lock_json(self.owner, k_other_pid, now_s() + 1800, self.host));
  s.gpu_lock = gpu_lock::read(path, self, now_s());
  CHECK_FALSE(bench::is_quiet(s, bench::QuietThresholds{}));

  // The worst of a run's two samples keeps the one somebody else held.
  bench::MachineState free_sample = calm();
  const bench::MachineState worst = bench::worst_of(free_sample, s);
  CHECK(worst.gpu_lock.held_by_other());
}

TEST_CASE("gpu lock: held by this process, or for it, is quiet") {
  test::TempDir dir("gpu_lock_self");
  const std::string path = dir.file("gpu.lock");
  gpu_lock::Identity self = gpu_lock::current_identity();

  // The harness took it itself (--gpu-lock).
  write_file(path, lock_json(self.owner, self.pid, now_s() + 1800, self.host));
  bench::MachineState s = calm();
  s.gpu_lock = gpu_lock::read(path, self, now_s());
  CHECK(bench::is_quiet(s, bench::QuietThresholds{}));
  CHECK(bench::describe(s).find("gpu lock ours") != std::string::npos);
  CHECK(bench::machine_state_json(s)["gpu_lock"]["mine"] == JsonValue(true));

  // A wrapper, or a process with a GPU device open, took it for this process.
  self.holder_pid = 4242;
  write_file(path, lock_json(self.owner, 4242, now_s() + 1800, self.host));
  s.gpu_lock = gpu_lock::read(path, self, now_s());
  CHECK(bench::is_quiet(s, bench::QuietThresholds{}));
}

TEST_CASE("gpu lock: expired is quiet — except a person's") {
  test::TempDir dir("gpu_lock_expired");
  const std::string path = dir.file("gpu.lock");
  const gpu_lock::Identity self = gpu_lock::current_identity();

  write_file(path, lock_json("astra-blender", 4321, now_s() - 60, self.host));
  bench::MachineState s = calm();
  s.gpu_lock = gpu_lock::read(path, self, now_s());
  CHECK(bench::is_quiet(s, bench::QuietThresholds{}));
  CHECK(bench::describe(s).find("gpu lock expired ('astra-blender')") != std::string::npos);
  CHECK(bench::machine_state_json(s)["gpu_lock"]["expired"] == JsonValue(true));

  write_file(path, lock_json("marc", 4321, now_s() - 60, self.host));
  s.gpu_lock = gpu_lock::read(path, self, now_s());
  CHECK_FALSE(bench::is_quiet(s, bench::QuietThresholds{}));
}

TEST_CASE("bench: --gpu-lock holds the lock for the whole run and releases it") {
  test::TempDir dir("gpu_lock_run");
  const std::string path = dir.file("gpu.lock");
  const std::string json_path = dir.file("run.jsonl");
  CalmSampler sampler;
  bench::Options o = probe_run(path, &sampler);
  o.gpu_lock = true;
  o.require_quiet = true;  // the run's own lock must not count against it
  o.json_path = json_path;
  g_probe_path = path;
  g_probe_saw_mine = false;
  Vector<bench::Result> results;
  CHECK(bench::run(o, &results) == 0);
  g_probe_path.clear();
  CHECK(results.size() == 1);
  CHECK(g_probe_saw_mine);    // held while the benchmark measured
  CHECK_FALSE(exists(path));  // and released when the run ended

  std::ifstream in(json_path);
  std::string header_line;
  REQUIRE(std::getline(in, header_line));
  in.close();
  JsonValue header;
  REQUIRE(parse_json(header_line, header).ok);
  JsonValue& start_lock = header["machine_state"]["start"]["gpu_lock"];
  REQUIRE(start_lock.is_object());
  CHECK(start_lock["mine"] == JsonValue(true));
  CHECK(start_lock["purpose"] == JsonValue("bench test.gpulock.probe"));
}

TEST_CASE("bench: somebody else's lock refuses --require-quiet and times out --gpu-lock") {
  test::TempDir dir("gpu_lock_refused");
  const std::string path = dir.file("gpu.lock");
  const gpu_lock::Identity self = gpu_lock::current_identity();
  const std::string theirs = lock_json(self.owner, k_other_pid, now_s() + 1800, self.host);
  write_file(path, theirs);

  CalmSampler sampler;
  Vector<bench::Result> results;
  bench::Options quiet = probe_run(path, &sampler);
  quiet.require_quiet = true;
  CHECK(bench::run(quiet, &results) == bench::k_exit_not_quiet);
  CHECK(results.empty());
  CHECK(sampler.calls == 1);

  bench::Options locked = probe_run(path, &sampler);
  locked.gpu_lock = true;
  CHECK(bench::run(locked, &results) == bench::k_exit_not_quiet);
  CHECK(results.empty());
  CHECK(read_file(path) == theirs);

  // Without either flag the run goes ahead and the result carries the caveat in the header.
  const std::string json_path = dir.file("run.jsonl");
  bench::Options plain = probe_run(path, &sampler);
  plain.json_path = json_path;
  CHECK(bench::run(plain, &results) == 0);
  CHECK(results.size() == 1);
  std::ifstream in(json_path);
  std::string header_line;
  REQUIRE(std::getline(in, header_line));
  in.close();
  JsonValue header;
  REQUIRE(parse_json(header_line, header).ok);
  CHECK(header["machine_state"]["end"]["gpu_lock"]["mine"] == JsonValue(false));
}

TEST_CASE("bench: --gpu-lock waits for quiet before the lock and looks once more with it") {
  test::TempDir dir("gpu_lock_turn");
  const std::string path = dir.file("gpu.lock");
  // Busy, quiet, quiet with the lock had; the last answer stands for the closing sample.
  LoggedSampler sampler(path, "bqq");
  bench::Options o = waiting_run(path, &sampler);
  const std::string json_path = dir.file("run.jsonl");  // outlives the run: Options keeps a view
  o.json_path = json_path;
  g_probe_path = path;
  g_probe_saw_mine = false;
  Vector<bench::Result> results;
  CHECK(bench::run(o, &results) == 0);
  g_probe_path.clear();
  CHECK(results.size() == 1);
  CHECK(sampler.log == "free free held held");
  CHECK(g_probe_saw_mine);
  CHECK_FALSE(exists(path));

  JsonValue header = read_header(dir.file("run.jsonl"));
  CHECK(header["machine_state"]["start"]["gpu_lock"]["mine"] == JsonValue(true));
  JsonValue& turn = header["lock_turn"];
  REQUIRE(turn.is_object());
  for (const char* name : {"waited_quiet_s", "waited_lock_s", "held_s"}) {
    CAPTURE(name);
    CHECK(turn[name].is_number());
  }
  CHECK(turn["wait_quiet_limit_s"] == JsonValue(30));
  CHECK(turn["held_by"] == JsonValue("this run"));
  CHECK(turn["handed_back"] == JsonValue(0));
  CHECK(turn["looks"] == JsonValue(3));
  CHECK(turn["last_look_quiet"] == JsonValue(true));
  CHECK(turn["last_others_cpu_pct"] == JsonValue(2.0));
  CHECK(turn["last_gpu_util_pct"] == JsonValue(2.0));
}

TEST_CASE("bench: the lock goes back when the machine is no longer quiet with it had") {
  test::TempDir dir("gpu_lock_handed_back");
  const std::string path = dir.file("gpu.lock");
  LoggedSampler sampler(path, "qbbqq");
  bench::Options o = waiting_run(path, &sampler);
  const std::string json_path = dir.file("run.jsonl");  // outlives the run: Options keeps a view
  o.json_path = json_path;
  Vector<bench::Result> results;
  CHECK(bench::run(o, &results) == 0);
  CHECK(results.size() == 1);
  CHECK(sampler.log == "free held free free held held");
  CHECK_FALSE(exists(path));
  JsonValue header = read_header(dir.file("run.jsonl"));
  CHECK(header["lock_turn"]["handed_back"] == JsonValue(1));
  CHECK(header["lock_turn"]["looks"] == JsonValue(5));
}

TEST_CASE("bench: a card still showing the last holder's work is read again before it is busy") {
  test::TempDir dir("gpu_lock_tail");
  const std::string path = dir.file("gpu.lock");
  // The look's first reading is a card at 97 %, its second a second later is quiet: one look.
  LoggedSampler sampler(path, "gqqq");
  bench::Options o = waiting_run(path, &sampler);
  const std::string json_path = dir.file("run.jsonl");  // outlives the run: Options keeps a view
  o.json_path = json_path;
  Vector<bench::Result> results;
  CHECK(bench::run(o, &results) == 0);
  CHECK(sampler.log == "free free held held");
  JsonValue header = read_header(dir.file("run.jsonl"));
  CHECK(header["lock_turn"]["looks"] == JsonValue(2));
  CHECK(header["lock_turn"]["handed_back"] == JsonValue(0));
}

TEST_CASE("bench: a machine never quiet is measured as it is once the wait is spent") {
  test::TempDir dir("gpu_lock_spent");
  const std::string path = dir.file("gpu.lock");
  LoggedSampler sampler(path, "b");
  bench::Options o = waiting_run(path, &sampler);
  o.wait_quiet_s = 1;
  o.wait_quiet_poll_ms = 200;
  const std::string json_path = dir.file("run.jsonl");  // outlives the run: Options keeps a view
  o.json_path = json_path;
  Vector<bench::Result> results;
  CHECK(bench::run(o, &results) == 0);
  REQUIRE(results.size() == 1);
  CHECK(results[0].worst_others_cpu_pct == doctest::Approx(64.0));
  // Every look was made with no lock held; held, there are the run's own two samples and no wait.
  const usize first_held = sampler.log.find("held");
  REQUIRE(first_held != std::string::npos);
  CHECK(sampler.log.substr(first_held) == "held held");
  CHECK(sampler.log.substr(0, 5) == "free ");
  CHECK_FALSE(exists(path));
  JsonValue header = read_header(dir.file("run.jsonl"));
  CHECK(header["lock_turn"]["last_look_quiet"] == JsonValue(false));
  CHECK(header["lock_turn"]["last_others_cpu_pct"] == JsonValue(64.0));
}

TEST_CASE("bench: somebody else's lock is waited for in its line and not looked through") {
  test::TempDir dir("gpu_lock_line");
  const std::string path = dir.file("gpu.lock");
  const gpu_lock::Identity self = gpu_lock::current_identity();
  const std::string theirs = lock_json("another-tool", k_other_pid, now_s() + 1800, self.host);
  write_file(path, theirs);
  LoggedSampler sampler(path, "q");
  bench::Options o = waiting_run(path, &sampler);  // the line's longest wait is 0 s
  Vector<bench::Result> results;
  CHECK(bench::run(o, &results) == bench::k_exit_not_quiet);
  CHECK(results.empty());
  CHECK(sampler.log.empty());
  CHECK(read_file(path) == theirs);
}

TEST_CASE("bench: a wait for quiet inside a caller's hold is refused") {
  test::TempDir dir("gpu_lock_caller");
  const std::string path = dir.file("gpu.lock");
  const test::ScopedEnv holder("ENGINE_GPU_LOCK_HOLDER", std::to_string(k_other_pid));
  const gpu_lock::Identity self = gpu_lock::current_identity();
  const std::string callers = lock_json(self.owner, k_other_pid, now_s() + 1800, self.host);
  write_file(path, callers);
  Vector<bench::Result> results;

  LoggedSampler sampler(path, "q");
  bench::Options o = waiting_run(path, &sampler);
  CHECK(bench::run(o, &results) == 2);
  CHECK(sampler.log.empty());  // refused before it looked at anything
  o.gpu_lock = false;          // the wait alone, wrapped: the same fault
  CHECK(bench::run(o, &results) == 2);
  CHECK(results.empty());

  // With no wait it measures under that hold and leaves it, as it always did.
  LoggedSampler under(path, "q");
  bench::Options at_once = waiting_run(path, &under);
  at_once.wait_quiet_s = 0;
  const std::string json_path = dir.file("run.jsonl");  // outlives the run: Options keeps a view
  at_once.json_path = json_path;
  CHECK(bench::run(at_once, &results) == 0);
  CHECK(results.size() == 1);
  CHECK(under.log == "held held");
  CHECK(read_file(path) == callers);
  JsonValue header = read_header(dir.file("run.jsonl"));
  JsonValue& turn = header["lock_turn"];
  REQUIRE(turn.is_object());
  CHECK(turn["held_by"] == JsonValue("the caller"));
  CHECK(turn["held_s"] == JsonValue(0));
  CHECK(turn["looks"] == JsonValue(0));
  CHECK(turn["last_look_quiet"].is_null());
}

TEST_CASE("bench: run_main parses --gpu-lock") {
  const char* bad[] = {"bench", "--gpu-lock=soon"};
  CHECK(bench::run_main(2, const_cast<char**>(bad)) == 2);
  const char* negative[] = {"bench", "--gpu-lock=-5"};
  CHECK(bench::run_main(2, const_cast<char**>(negative)) == 2);
  // A smoke run never takes the lock, so this touches nothing on the machine.
  const char* smoke[] = {"bench",   "test.gpulock.probe", "--smoke",
                         "--quiet", "--no-pin",           "--gpu-lock=0"};
  CHECK(bench::run_main(6, const_cast<char**>(smoke)) == 0);
}
