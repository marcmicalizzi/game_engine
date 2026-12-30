// engine_platform_crash_probe: a test executable, linked to the shared test main like every other,
// whose cases die of a fault on request. It is no test of CTest's: `test_crash_tests.cpp` starts it
// with the one case it wants and reads what its death printed (roadmap T526;
// docs/subsystems/platform.md, "What a dying test prints").
//
// Every address comes through a volatile, so no compiler can see the fault coming and fold it away
// or refuse it (fault_probe_main.cpp has the ways one tried).

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/platform/crash.h>
#include <core/platform/thread.h>

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <signal.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

using namespace engine;

namespace {

volatile uintptr_t g_bad_address = 0x10;
volatile int g_after = 0;

ENGINE_NO_INLINE void fault_write() { *reinterpret_cast<volatile int*>(g_bad_address) = 1; }

// No core file: the process still dies of its signal.
void leave_no_core() {
#if !defined(_WIN32)
  const rlimit no_core{0, 0};
  (void)::setrlimit(RLIMIT_CORE, &no_core);
#endif
}

// The probe's own time limit, for a case that would otherwise stand for ever if what it is about
// did not work: a minute, then a status nothing else here ends with (test_crash_tests.cpp's
// `k_ran_out_of_time`), and nothing of a broken process asked for on the way.
void end_this_run_in_a_minute() {
  std::thread([] {
    std::this_thread::sleep_for(std::chrono::seconds(60));
#if defined(_WIN32)
    ::TerminateProcess(::GetCurrentProcess(), 98);
#else
    ::_exit(98);
#endif
  }).detach();
}

// A framework's handler that stands still, as one would that waits for a lock.
std::atomic<bool> g_standing_still{false};

#if defined(_WIN32)
LONG WINAPI stands_still(EXCEPTION_POINTERS*) {
  g_standing_still.store(true);
  for (;;)
    ::Sleep(1000);
}

void stand_still_on_a_fault() { (void)::SetUnhandledExceptionFilter(stands_still); }

// A failure that doctest takes no handler for, so that the engine's first set answers it.
void fail_past_the_framework() { ::_invalid_parameter_noinfo(); }
#else
void stands_still(int) {
  g_standing_still.store(true);
  for (;;)
    (void)::pause();
}

void stand_still_on_a_fault() {
  struct sigaction still{};
  still.sa_handler = stands_still;
  still.sa_flags = SA_ONSTACK;
  sigemptyset(&still.sa_mask);
  (void)::sigaction(SIGSEGV, &still, nullptr);
}

void fail_past_the_framework() { (void)::raise(SIGBUS); }
#endif

// The first fault is handed on to a handler that never ends the process, and a second thread fails
// after it.
void fail_on_a_second_thread(void (*fail)()) {
  leave_no_core();
  end_this_run_in_a_minute();
  stand_still_on_a_fault();
  REQUIRE(platform::report_faults_before_others());
  std::thread second([fail] {
    while (!g_standing_still.load())
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    fail();
  });
  fault_write();
  second.join();
}

}  // namespace

TEST_CASE("passes") {
  const int after = g_after;
  CHECK(after == 0);
}

TEST_CASE("writes through a bad pointer") {
  leave_no_core();
  fault_write();
  g_after = 1;  // not a tail call, so this frame is on the stack
}

TEST_CASE("writes through a bad pointer on a thread") {
  leave_no_core();
  std::thread worker([] {
    (void)platform::set_current_thread_name("crash-worker");
    fault_write();
    g_after = 1;
  });
  worker.join();
}

// Two passes of one case, and doctest takes its handlers out and puts them back between them.
TEST_CASE("writes through a bad pointer in its second subcase") {
  leave_no_core();
  SUBCASE("the first lives") {
    const int after = g_after;
    CHECK(after == 0);
  }
  SUBCASE("the second faults") {
    fault_write();
    g_after = 1;
  }
}

TEST_CASE("aborts") {
  leave_no_core();
  std::abort();
}

TEST_CASE("terminates") {
  leave_no_core();
  std::terminate();
}

// The note is read inside the engine's handler, so this faults there a second time.
TEST_CASE("faults again inside the engine's own line") {
  leave_no_core();
  end_this_run_in_a_minute();
  platform::set_fault_note(reinterpret_cast<const char*>(static_cast<uintptr_t>(g_bad_address)));
  fault_write();
  g_after = 1;
}

TEST_CASE("fails on a second thread while the first stands still") {
  fail_on_a_second_thread(fail_past_the_framework);
}

// The second failure is of the kind the first was, so the handler that stands still would take it.
TEST_CASE("faults on a second thread while the first stands still") {
  fail_on_a_second_thread(fault_write);
}

#if defined(_WIN32)
namespace {

// Apart from the case, which has objects to unwind: MSVC allows no `__try` beside those.
bool handles_its_own_fault() {
  __try {
    fault_write();
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return true;
  }
  return false;
}

}  // namespace

// As a driver may do inside a call of ours: nothing of it is a fault of this process.
TEST_CASE("handles a fault of its own") {
  const bool handled = handles_its_own_fault();
  CHECK(handled);
}
#endif
