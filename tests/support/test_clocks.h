#pragma once

// A reading of the wall clock that can tell a stepped clock from a late thread (roadmap T504). For
// a test that compares a Unix time the engine recorded with wall readings of its own: the system
// clock may be set between them, by the time service or by a person, and the test then fails with
// nothing wrong in the engine (2026-12-27: set back 1.8 s inside a flight).
//
// **The steady clock is read on both sides of each wall reading.** The wall reading was taken
// somewhere between the two, so the real time from one wall reading to a later one is known from
// both ends however the thread was scheduled: no less than the inner span (from the steady reading
// after the first to the one before the second), no more than the outer (from the one before the
// first to the one after the second). A thread put aside between two of the reads widens the outer
// span and is never taken for a step.
//
// **The rounding.** Let D be the real milliseconds between the two wall readings and F their
// difference as read, each reading being the clock's time rounded down to a millisecond. Then
// D - 1 < F < D + 1. With I and O the inner and outer spans rounded down, D >= I and D < O + 1,
// so I - 1 < F < O + 2, and F is whole: a clock that did not step gives I <= F <= O + 1. Outside
// that the wall clock moved against the steady one, and nothing here is a tolerance.
//
// What that leaves: a step no longer than the reads' own spread and rounding is not seen, and the
// test's ordinary bounds judge it. A clock slewed over the span, or the two clocks' own ticks, can
// put F outside by the last millisecond; that is a move of the clock like any other, so a test
// judges such a run by what one step allows, which holds there too.
//
// Header-only, like the rest of tests/support. It needs `engine::time`.

#include <core/base/types.h>
#include <core/time/time.h>

namespace engine::test {

struct ClockReading {
  i64 steady_before_ns = 0;
  i64 wall_ms = 0;
  i64 steady_after_ns = 0;
};

inline ClockReading read_clocks() noexcept {
  ClockReading r;
  r.steady_before_ns = time::monotonic_ns();
  r.wall_ms = time::wall_unix_ms();
  r.steady_after_ns = time::monotonic_ns();
  return r;
}

// The inner span, whole milliseconds rounded down: what ran between the two readings, a call the
// test timed among it, took at most this and the fraction dropped.
inline i64 inner_span_ms(const ClockReading& first, const ClockReading& second) noexcept {
  return (second.steady_before_ns - first.steady_after_ns) / 1'000'000;
}

// The outer span, whole milliseconds rounded down. So by the clock as `first` read it, the wall
// clock at `second` read at most `first.wall_ms + outer_span_ms(first, second) + 1`; and by the
// clock as `second` read it, it read at `first` at least
// `second.wall_ms - outer_span_ms(first, second) - 1`.
inline i64 outer_span_ms(const ClockReading& first, const ClockReading& second) noexcept {
  return (second.steady_after_ns - first.steady_before_ns) / 1'000'000;
}

// The least the wall clock must have stepped between the two readings, in milliseconds: negative
// for a step back, positive for one forward, zero where the clocks agree.
inline i64 clock_step_ms(const ClockReading& first, const ClockReading& second) noexcept {
  const i64 wall = second.wall_ms - first.wall_ms;
  const i64 least = inner_span_ms(first, second);
  const i64 most = outer_span_ms(first, second) + 1;
  if (wall < least) return wall - least;
  if (wall > most) return wall - most;
  return 0;
}

}  // namespace engine::test
