#pragma once

// **The session's frames on the wall clock** (roadmap T373; docs/subsystems/apps.md, "--report:
// what a tester sends back", and bench.md, "The card's watts beside a window session"). A flight's
// summary names the wall-clock window of each repeat's frames (`measured`, T257) so a sampler of the
// card's watts beside it is reduced over the frames and not the load; a window session's report
// names its own the same way, one window from the first live frame's start to the last one's, so
// `tools/session-power.ps1` reduces a walk's watts over the walk.
//
// **It costs a frame nothing it did not already pay.** The window loop hands each frame's
// start-to-start milliseconds to the report already; the window reads the wall clock once, on the
// first of them, and the rest is a sum. An offscreen replay, which folds its frames into the report
// after they ran, names its window once, when its timed frames end (`ended`).

#include <core/base/types.h>
#include <core/json/json_value.h>

#include <chrono>
#include <cmath>
#include <utility>

namespace engine::view {

class SessionWindow {
 public:
  // The wall clock, Unix milliseconds.
  static i64 wall_now_ms() noexcept {
    return static_cast<i64>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::system_clock::now().time_since_epoch())
                                .count());
  }
  // One live frame, `ms` from its start to the next frame's start: the first reads the clock once
  // and starts the window `ms` before now; every one moves its end `ms` on.
  void add(f64 ms) noexcept { add_at(ms, frames_ == 0 ? wall_now_ms() : 0); }
  // The same with the clock given; `now_unix_ms` is read on the first frame only (the test's seam).
  void add_at(f64 ms, i64 now_unix_ms) noexcept {
    if (!(ms >= 0.0)) return;
    if (frames_ == 0) start_ms_ = static_cast<f64>(now_unix_ms) - ms;
    span_ms_ += ms;
    ++frames_;
  }
  // Frames that ran `span_ms` and ended now (an offscreen replay's timed pass).
  void ended(f64 span_ms) noexcept { ended_at(span_ms, wall_now_ms()); }
  void ended_at(f64 span_ms, i64 now_unix_ms) noexcept {
    if (!(span_ms >= 0.0)) return;
    start_ms_ = static_cast<f64>(now_unix_ms) - span_ms;
    span_ms_ = span_ms;
    frames_ = frames_ == 0 ? 1 : frames_;
  }
  bool empty() const noexcept { return frames_ == 0; }
  i64 start_unix_ms() const noexcept { return static_cast<i64>(std::llround(start_ms_)); }
  i64 end_unix_ms() const noexcept { return static_cast<i64>(std::llround(start_ms_ + span_ms_)); }
  // The report's `measured`: as a flight's summary names its repeats (`scene::MeasuredWindow`'s
  // `repeat`, `start_unix_ms`, `end_unix_ms`), one window, repeat 0; empty when no frame ran.
  JsonValue json() const {
    JsonValue out = JsonValue::array();
    if (empty()) return out;
    JsonValue w = JsonValue::object();
    w.set("repeat", static_cast<u32>(0));
    w.set("start_unix_ms", start_unix_ms());
    w.set("end_unix_ms", end_unix_ms());
    out.push_back(std::move(w));
    return out;
  }

 private:
  f64 start_ms_ = 0.0;
  f64 span_ms_ = 0.0;
  u64 frames_ = 0;
};

}  // namespace engine::view
