#pragma once

// How engine-view's end-to-end tests start a program (engine-view, engine-content): on this test
// process's own desktop where Windows gives one (tests/support/test_desktop.h, roadmap A40), so
// the windows the interactive, replay and present cases open are on nobody's screen, never take
// the owner's foreground, and behave the same whatever the owner's desktop is doing; an offscreen
// run opens no window and is the same run either way. Where no desktop can be made (another OS,
// or a window station that refuses one) the program runs on this desktop as before, and the first
// such run says why.

#include <core/base/types.h>
#include <core/json/json_value.h>
#include <core/platform/process.h>

#include <doctest/doctest.h>
#include <test_desktop.h>

// <windows.h>, which test_desktop.h includes, defines `near` and `far` as nothing, and engine
// headers name parameters so (core/math's projections); clang-format sorts this header first in
// its includer, ahead of them.
#if defined(_WIN32)
#undef near
#undef far
#endif

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace engine::view_test {

// Runs `exe` with `args` after it, with stdin at its end and stdout and stderr merged into
// `output`, and returns its exit code; fails the test (and returns -1) when it cannot be started.
// A child that gave up waiting for the GPU lock ends this process either way, with 75 (CTest's
// skip) or, when a case had failed before it, as failed (docs/subsystems/gpu_lock.md, "Failed
// beats skipped").
//
// The arguments are strings the list owns, not views (roadmap T382): a list of views can hold one
// of a string that is gone before the call, and does not compile here. A string made in the list's
// braces is the list's own. What no type refuses is a string copied from a view, or a `c_str()`,
// whose characters are already gone.
inline i32 run_program(const std::string& exe, const std::vector<std::string>& args,
                       std::string& output) {
  // Views for the two launchers below, of strings `exe` and `args` hold until this returns.
  std::vector<std::string_view> views;
  views.reserve(args.size() + 1);
  views.push_back(exe);
  for (const std::string& a : args)
    views.push_back(a);
  const std::span<const std::string_view> argv(views.data(), views.size());
  std::string error;
#if defined(_WIN32)
  const test::PrivateDesktop& desktop = test::private_desktop();
  if (desktop.valid()) {
    int code = -1;
    if (!test::run_on_desktop(desktop, argv, output, code, error)) {
      FAIL("cannot start " << argv[0] << " on " << desktop.name() << ": " << error);
      return -1;
    }
    return static_cast<i32>(code);
  }
  static bool said = false;
  if (!said) {
    said = true;
    MESSAGE("no desktop of its own here, so the programs run on this one: " << desktop.error());
  }
#endif
  platform::Process p;
  if (!p.spawn(argv, &error, /*merge_stderr=*/true)) {
    FAIL("cannot spawn " << argv[0] << ": " << error);
    return -1;
  }
  p.close_stdin();
  p.read_all(output);
  return p.wait();
}

// Whether a value is there and is a number (roadmap T503): what a case requires of a key before a
// check on its number. A key that is there is not enough: the writer puts null for a NaN or an
// infinity (core/json/json_format.h), and the helpers that read a number answer a null, as they do
// a missing key, with a stand-in that some bounds let by.
inline bool is_number(const JsonValue* value) { return value != nullptr && value->is_number(); }

// The same of an array: `size` elements, every one a number.
inline bool are_numbers(const JsonValue* value, usize size) {
  if (value == nullptr || !value->is_array() || value->size() != size) return false;
  for (usize i = 0; i < size; ++i)
    if (!(*value)[i].is_number()) return false;
  return true;
}

}  // namespace engine::view_test
