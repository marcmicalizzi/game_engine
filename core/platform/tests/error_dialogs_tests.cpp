#include <core/base/macros.h>
#include <core/platform/crash.h>
#include <core/platform/error_dialogs.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#if ENGINE_PLATFORM_WINDOWS
#include <crtdbg.h>
#include <stdlib.h>
#else
#include <signal.h>
#endif

namespace {

using namespace engine;

// What the process was set to when an initializer of this file ran: where a registrar runs, at the
// default priority and before main (roadmap T413; docs/subsystems/platform.md, "No engine binary
// opens a dialog when it fails"). Every look is a query that changes nothing.
#if ENGINE_PLATFORM_WINDOWS

struct AtRegistration {
  // The system's error mode. A process inherits it, so a quiet parent makes this true by itself:
  // the runtime's own modes below, which no parent hands on, are what holds the order.
  bool system_quiet = false;
  int error_mode = 0;
  unsigned int abort_behavior = 0;
#if defined(_DEBUG)
  int report_modes[3] = {};  // warnings, errors (abort's box is one), assertions
#endif
};

AtRegistration look() noexcept {
  AtRegistration seen;
  seen.system_quiet = platform::error_dialogs_quiet();
  seen.error_mode = ::_set_error_mode(_REPORT_ERRMODE);
  seen.abort_behavior = ::_set_abort_behavior(0, 0);  // no flag in the mask: none is changed
#if defined(_DEBUG)
  seen.report_modes[0] = ::_CrtSetReportMode(_CRT_WARN, _CRTDBG_REPORT_MODE);
  seen.report_modes[1] = ::_CrtSetReportMode(_CRT_ERROR, _CRTDBG_REPORT_MODE);
  seen.report_modes[2] = ::_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_REPORT_MODE);
#endif
  return seen;
}

#else

struct AtRegistration {
  // A SIGABRT handler taking the signal's details, as the fault report's does. A parent can hand on
  // an ignored signal but no handler, so SA_SIGINFO is asked for and not merely "not the default".
  bool abort_handled = false;
};

AtRegistration look() noexcept {
  AtRegistration seen;
  struct sigaction now{};
  const bool answered = ::sigaction(SIGABRT, nullptr, &now) == 0;
  seen.abort_handled = answered && (now.sa_flags & SA_SIGINFO) != 0;
  return seen;
}

#endif

const AtRegistration k_at_registration = look();

TEST_CASE("error dialogs: quiet before an initializer of ours runs") {
  // The case below asks after the test main has called require_cpu_baseline() again; this one asks
  // what a registrar that aborts would have met.
  if (test::detail::environment("ENGINE_ERROR_DIALOGS") == "1") {
    MESSAGE("ENGINE_ERROR_DIALOGS=1: the boxes were asked for, and the order is not checked");
    return;
  }
#if ENGINE_PLATFORM_WINDOWS
  // SOURCE-OWED (Microsoft's pages for _set_error_mode, _set_abort_behavior and _CrtSetReportMode):
  // that a process starts with _OUT_TO_DEFAULT and, in a debug build, with errors and assertions
  // reported to a window. The case fails without the startup check's initializer only if it does.
  REQUIRE(k_at_registration.error_mode == _OUT_TO_STDERR);
  REQUIRE((k_at_registration.abort_behavior & _CALL_REPORTFAULT) == 0u);
  REQUIRE(k_at_registration.system_quiet);
#if defined(_DEBUG)
  for (const int mode : k_at_registration.report_modes) {
    REQUIRE((mode & _CRTDBG_MODE_WNDW) == 0);
    REQUIRE((mode & _CRTDBG_MODE_FILE) != 0);
  }
#endif
#else
  // No box here: what the order decides is whether the fatal line follows a failing registrar's.
  MESSAGE("this platform opens no dialog: only the startup check's place in the order is held");
  if (ENGINE_FAULT_UNDER_SANITIZER != 0) {
    MESSAGE("a sanitizer's build installs no fault handler: the order is not held here");
  } else {
    REQUIRE(k_at_registration.abort_handled);
  }
#endif
}

TEST_CASE("error dialogs: this process was made quiet before main") {
  // The test main links this module, so the initializer beside the CPU baseline check has run.
  // A developer who set ENGINE_ERROR_DIALOGS=1 asked for the boxes and gets them; nothing to
  // assert in that case.
  if (!platform::error_dialogs_quiet()) {
    MESSAGE("ENGINE_ERROR_DIALOGS is set: the boxes were asked for");
    return;
  }
  CHECK(platform::error_dialogs_quiet());

#if ENGINE_PLATFORM_WINDOWS && defined(_DEBUG)
  // Asking with _CRTDBG_REPORT_MODE changes nothing and answers the mode in force. What is
  // asserted is that no report type opens a window, not that the mode is exactly ours: doctest
  // sets the assertion reports to a file and the debugger output for the length of a test case
  // (which is why a test never showed a box and a bench did), and that is as quiet as ours.
  const int report_types[] = {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT};
  for (const int type : report_types) {
    const int mode = ::_CrtSetReportMode(type, _CRTDBG_REPORT_MODE);
    CHECK((mode & _CRTDBG_MODE_WNDW) == 0);
    CHECK((mode & _CRTDBG_MODE_FILE) != 0);
  }
#endif
}

TEST_CASE("error dialogs: asking twice is asking once") {
  const bool before = platform::error_dialogs_quiet();
  platform::quiet_error_dialogs();
  platform::quiet_error_dialogs();
  CHECK(platform::error_dialogs_quiet() == before);
}

}  // namespace
