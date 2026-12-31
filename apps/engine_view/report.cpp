#include "report.h"

#include <core/json/json.h>
#include <core/platform/cpu_baseline.h>
#include <core/platform/cpu_features.h>
#include <core/schema/json_reflect.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/dark_room.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/request.h>
#include <systems/renderer/scene_renderer.h>

#include <engine_build_stamp.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/utsname.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

namespace engine::view {

void FrameTimes::enable() {
  if (!bins_.empty()) return;
  bins_.resize(k_bins);
  for (u32& b : bins_)
    b = 0;
}

void FrameTimes::add(f64 ms) noexcept {
  if (bins_.empty() || !(ms >= 0.0)) return;
  ++count_;
  if (ms > worst_) worst_ = ms;
  const f64 bin = std::floor(ms / k_bin_ms);
  if (bin >= static_cast<f64>(k_bins)) {
    ++over_;
    return;
  }
  ++bins_[static_cast<u32>(bin)];
}

f64 FrameTimes::percentile(f64 fraction) const noexcept {
  if (count_ == 0) return 0.0;
  const f64 wanted = std::ceil(fraction * static_cast<f64>(count_));
  const u64 rank = wanted < 1.0 ? 1u : static_cast<u64>(wanted);
  u64 seen = 0;
  for (u32 b = 0; b < bins_.size(); ++b) {
    seen += bins_[b];
    if (seen >= rank) return std::min(static_cast<f64>(b + 1) * k_bin_ms, worst_);
  }
  return worst_;  // in the frames past the last bin
}

JsonValue FrameTimes::summary_json() const {
  JsonValue out = JsonValue::object();
  out.set("count", count_);
  out.set("median_ms", percentile(0.5));
  out.set("p95_ms", percentile(0.95));
  out.set("p99_ms", percentile(0.99));
  out.set("worst_ms", worst_);
  out.set("resolution_ms", k_bin_ms);
  return out;
}

std::string os_version() {
#if defined(_WIN32)
  // GetVersionEx answers with the version the executable's manifest claims to know; the kernel's
  // own RtlGetVersion answers with the one that is running.
  using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  if (ntdll != nullptr) {
    const auto get = reinterpret_cast<RtlGetVersionFn>(
        reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")));
    OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof(info);
    if (get != nullptr && get(&info) == 0) {
      return "Windows " + std::to_string(info.dwMajorVersion) + "." +
             std::to_string(info.dwMinorVersion) + "." + std::to_string(info.dwBuildNumber);
    }
  }
  return "Windows";
#else
  utsname name{};
  if (uname(&name) != 0) return "unknown";
  return std::string(name.sysname) + " " + name.release + " " + name.machine;
#endif
}

const JsonValue& RunReport::note_renderer(const renderer::Stats& stats) {
  runs = renderer::runs_summary(stats);
  timer = schema::to_json(renderer::timer_block(stats.timer));
  return runs;
}

JsonValue report_json(const RunReport& report) {
  JsonValue out = JsonValue::object();
  out.set("format", "engine.view.report");
  out.set("version", static_cast<u32>(6));

  JsonValue exit = JsonValue::object();
  exit.set("code", static_cast<i64>(report.exit_code));
  exit.set("reason", report.reason.empty() ? std::string(report.exit_code == 0 ? "done" : "error")
                                           : report.reason);
  exit.set("error", report.error);
  out.set("exit", std::move(exit));

  JsonValue machine = JsonValue::object();
  machine.set("adapter", report.adapter);
  machine.set("driver", report.driver);
  machine.set("vulkan", report.vulkan);
  machine.set("tier", report.tier);
  machine.set("raster", report.raster);
  machine.set("shadows", report.shadows);
  machine.set("resolve_diagnose", report.resolve_diagnose);  // R283
  machine.set("trace_field_out", report.trace_field_out);    // R321
  machine.set("trace_raster_drawn_only", report.trace_raster_drawn_only);  // R226
  machine.set("gi_diagnose", report.gi_diagnose);                          // R431
  machine.set("gi_hit_read_one", report.gi_hit_read_one);                  // R562
  machine.set("gi_split", report.gi_split);                                // R564
  machine.set("gi_resolve_read_one", report.gi_resolve_read_one);          // R585
  // R576, R590: as asked, read now, so a run that made no device says it too. It is what the
  // pipelines were made with because this program sets the mask from its command line alone.
  machine.set("dark_room_terms", renderer::dark_room_terms_tunable());
  machine.set("device", report.have_device);
  machine.set("os", os_version());
  machine.set("cpu", std::string(platform::cpu_features().brand));
  machine.set("cpu_baseline", platform::cpu_baseline_name(platform::k_build_cpu_baseline));
  JsonValue build = JsonValue::object();
  build.set("commit", build_stamp::commit());
  build.set("dirty", build_stamp::dirty());
  machine.set("build", std::move(build));
  out.set("machine", std::move(machine));

  JsonValue frames = report.frames.summary_json();
  frames.set("width", report.width);
  frames.set("height", report.height);
  out.set("frames", std::move(frames));
  out.set("long_frames", report.long_frames.json());  // version 3 (T212)
  // Version 5 (T373): the frames on the wall clock, as a flight's summary names its repeats, for
  // tools/session-power.ps1's watts; empty when no frame was timed here.
  out.set("measured", report.frame_window.json());

  JsonValue walk = JsonValue::object();
  walk.set("walked", report.have_walk);
  walk.set("distance_m", report.walk_distance_m);
  walk.set("seconds", report.walk_seconds);
  walk.set("drops", report.walk_drops);
  out.set("walk", std::move(walk));

  out.set("game", report.game);
  out.set("device_lost", report.device_lost);  // version 2 (T212): null unless the device was lost
  out.set("crashed", report.crashed);          // version 4 (T216): null unless the process faulted
  out.set("runs", report.runs);                // version 4 (T216): the visible list's runs
  out.set("timer", report.timer);              // version 6 (T448): the GPU timer's room

  // The summary as the run printed it: parsed, so a field the summary gains reaches the report
  // with no change here; null for a run that ended before it had one.
  JsonValue summary;
  if (!report.summary_line.empty() && !parse_json(report.summary_line, summary).ok)
    summary = JsonValue(report.summary_line);
  out.set("summary", std::move(summary));
  return out;
}

bool write_report(const RunReport& report, std::string* error) {
  if (report.path.empty()) return true;
  const std::string text = write_json(report_json(report), JsonWriteOptions{.pretty = true}) + "\n";
  // Whole or not at all: a run cut short (a lost device's watchdog) leaves the last whole report
  // or a `.tmp` beside it, never a short file under the name a tester sends back (T212).
  const io::Status status = io::write_file_atomic(report.path, text);
  if (status != io::Status::Ok) {
    if (error != nullptr)
      *error = "cannot write " + report.path + ": " + std::string(io::status_name(status));
    return false;
  }
  return true;
}

}  // namespace engine::view
