// engine_platform_crash_probe: a test executable, linked to the shared test main like every other,
// whose cases die of a fault on request. It is no test of CTest's: `test_crash_tests.cpp` starts it
// with the one case it wants and reads what its death printed (roadmap T526;
// docs/subsystems/platform.md, "What a dying test prints").
//
// Every address comes through a volatile, so no compiler can see the fault coming and fold it away
// or refuse it (fault_probe_main.cpp has the ways one tried).

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/platform/thread.h>

#include <doctest/doctest.h>

#include <cstdlib>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/resource.h>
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

TEST_CASE("aborts") {
  leave_no_core();
  std::abort();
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
