// What a level of a script's nesting costs the stack, and the rule `k_max_script_nesting` is sized
// by (compile_check.h; docs/subsystems/scripting.md, "What bounds it"; roadmap G49): the deepest
// script allowed uses at most half of the stack a thread is given. The figures are printed under
// `script-nesting-stack:`, one line a shape and one for the worst, and are what the page quotes.
//
// How far the stack went is asked of the system and not of the program. The recursion is inside
// Luau, which calls nothing of ours at its deepest, and comparing the addresses of two frames'
// locals would be undefined and would see our own frames alone. So each compile gets a thread with
// a new stack, and afterwards that thread asks which pages of it were ever touched: the lowest one
// is as deep as anything went, Luau's parser and compiler, the C++ runtime and the allocator
// together. Nothing reads or writes the stack's own bytes.
//   Windows: a stack is committed a page at a time as it is reached and never given back, so
//   VirtualQuery finds the lowest committed page that is not the guard.
//   Linux: the stack is a mapping made here, and mincore says which of its pages are resident.
//
// What that leaves out: anything finer than a page (so a level's cost is taken between two depths,
// and is good to a few tens of bytes); the frames a real request has above the compile, which the
// half left free is for; shapes other than those in nested_source.h; and, under Clang's
// AddressSanitizer on Linux, the locals its runtime moves to a stack of its own on the heap.
#include "nested_source.h"

#include <core/base/macros.h>  // ENGINE_PLATFORM_WINDOWS: undefined, the test below reads as 0
#include <foundation/scripting/compile_check.h>

#include <doctest/doctest.h>

#include <string>
#include <thread>
#include <vector>

#if ENGINE_PLATFORM_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// clang-format off: process.h's flags are windows.h's.
#include <windows.h>
#include <process.h>
// clang-format on
#else
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

using namespace engine;
using scripting::check_compiles;
using scripting::CompileCheck;
using scripting::k_max_script_nesting;
using scripting::test::k_nested_shapes;
using scripting::test::NestedShape;

namespace {

// The measured thread's own stack: far more than any depth here wants, so that a level that costs
// more than was thought is a figure and not a process that ends.
constexpr usize k_measured_stack = usize{16} << 20;

struct Measured {
  std::string source;
  CompileCheck check;
  usize touched = 0;      // bytes from the stack's top to the lowest page touched; 0 when not known
  void* stack = nullptr;  // Linux: the lowest address of the stack made for the thread
};

#if ENGINE_PLATFORM_WINDOWS

usize this_thread_stack() {
  ULONG_PTR low = 0;
  ULONG_PTR high = 0;
  ::GetCurrentThreadStackLimits(&low, &high);
  return static_cast<usize>(high - low);
}

usize touched_here() {
  ULONG_PTR low = 0;
  ULONG_PTR high = 0;
  ::GetCurrentThreadStackLimits(&low, &high);
  MEMORY_BASIC_INFORMATION region{};
  ULONG_PTR at = low;
  while (at < high && ::VirtualQuery(reinterpret_cast<const void*>(at), &region, sizeof(region)) ==
                          sizeof(region)) {
    if (region.State == MEM_COMMIT && (region.Protect & PAGE_GUARD) == 0)
      return static_cast<usize>(high - at);
    at = reinterpret_cast<ULONG_PTR>(region.BaseAddress) + region.RegionSize;
  }
  return 0;
}

unsigned __stdcall compile_and_look(void* context) {
  Measured& m = *static_cast<Measured*>(context);
  m.check = check_compiles(m.source);
  m.touched = touched_here();
  return 0;
}

void run_measured(Measured& m) {
  const uintptr_t handle =
      ::_beginthreadex(nullptr, static_cast<unsigned>(k_measured_stack), &compile_and_look, &m,
                       STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
  REQUIRE(handle != 0);
  const HANDLE thread = reinterpret_cast<HANDLE>(handle);
  CHECK(::WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0);
  ::CloseHandle(thread);
}

#else

usize this_thread_stack() {
  pthread_attr_t attr;
  if (::pthread_getattr_np(::pthread_self(), &attr) != 0) return 0;
  void* low = nullptr;
  size_t bytes = 0;
  const int got = ::pthread_attr_getstack(&attr, &low, &bytes);
  (void)::pthread_attr_destroy(&attr);
  return got == 0 ? static_cast<usize>(bytes) : 0;
}

usize page_bytes() { return static_cast<usize>(::sysconf(_SC_PAGESIZE)); }

usize touched_here(void* stack) {
  const usize page = page_bytes();
  std::vector<unsigned char> resident(k_measured_stack / page);
  if (::mincore(stack, k_measured_stack, resident.data()) != 0) return 0;
  for (usize i = 0; i < resident.size(); ++i) {
    if ((resident[i] & 1u) != 0) return k_measured_stack - i * page;
  }
  return 0;
}

void* compile_and_look(void* context) {
  Measured& m = *static_cast<Measured*>(context);
  m.check = check_compiles(m.source);
  m.touched = touched_here(m.stack);
  return nullptr;
}

void run_measured(Measured& m) {
  // A page nothing may touch below the stack, so that running past it is a fault and not a write
  // into a neighbour. No huge pages: one would make two megabytes resident at the first touch.
  const usize page = page_bytes();
  const usize mapped = k_measured_stack + page;
  void* base =
      ::mmap(nullptr, mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  const bool made = base != MAP_FAILED;
  REQUIRE(made);
  REQUIRE(::mprotect(base, page, PROT_NONE) == 0);
  m.stack = static_cast<u8*>(base) + page;
  (void)::madvise(m.stack, k_measured_stack, MADV_NOHUGEPAGE);

  pthread_attr_t attr;
  REQUIRE(::pthread_attr_init(&attr) == 0);
  REQUIRE(::pthread_attr_setstack(&attr, m.stack, k_measured_stack) == 0);
  pthread_t thread{};
  REQUIRE(::pthread_create(&thread, &attr, &compile_and_look, &m) == 0);
  CHECK(::pthread_join(thread, nullptr) == 0);
  (void)::pthread_attr_destroy(&attr);
  (void)::munmap(base, mapped);
}

#endif

Measured measure(const NestedShape& shape, i32 levels) {
  Measured m;
  m.source = shape.source(levels);
  run_measured(m);
  return m;
}

// The stack of a thread nobody gave a size, which is every thread a host compiles a script on:
// engine-host sets none, so this executable's is the same as its.
usize default_thread_stack() {
  usize bytes = 0;
  std::thread([&bytes] { bytes = this_thread_stack(); }).join();
  return bytes;
}

}  // namespace

TEST_CASE("scripting compile check: the deepest script leaves half of a thread's stack free") {
  const usize thread_stack = default_thread_stack();
  REQUIRE(thread_stack > 0u);
  const usize allowed = thread_stack / 2;

  constexpr i32 k_deep = k_max_script_nesting;
  constexpr i32 k_shallow = k_deep / 2;
  usize worst = 0;
  std::string worst_shape;
  for (const NestedShape& shape : k_nested_shapes) {
    const std::string label = shape.label;
    INFO(label);
    const Measured half = measure(shape, k_shallow);
    const Measured full = measure(shape, k_deep);
    // Read to its end: whatever else the compiler says of it, it was not too deep.
    INFO(full.check.message);
    CHECK(full.check.message.find("recursion depth") == std::string::npos);
    // One level more is refused from the parser's deepest frame, by an exception whose own handling
    // stands on top of that: what a source written to go too deep uses.
    const Measured past = measure(shape, k_deep + 1);
    CHECK(past.check.message.find("recursion depth") != std::string::npos);
    REQUIRE(half.touched > 0u);
    REQUIRE(full.touched > half.touched);
    REQUIRE(past.touched > 0u);

    const usize level = (full.touched - half.touched) / static_cast<usize>(k_deep - k_shallow);
    REQUIRE(level > 0u);
    // The depth at which this shape would use the half allowed, from the two that were measured.
    const usize fits = half.touched < allowed
                           ? static_cast<usize>(k_shallow) + (allowed - half.touched) / level
                           : 0;
    MESSAGE("script-nesting-stack: " << label << ": " << level << " bytes a level, "
                                     << half.touched << " bytes at " << k_shallow << " levels, "
                                     << full.touched << " at " << k_deep << ", " << past.touched
                                     << " refused at one more; half a thread's stack holds "
                                     << fits << " levels");
    for (const usize touched : {full.touched, past.touched}) {
      if (touched <= worst) continue;
      worst = touched;
      worst_shape = label;
    }
  }
  MESSAGE("script-nesting-stack: worst: " << worst_shape << ", " << worst << " bytes, the limit "
                                          << k_deep << " levels; allowed " << allowed
                                          << ", half of a thread's " << thread_stack);
  // The rule itself. Red means the limit is too deep for this build: compile_check.h says what to
  // do about it, and it is never to raise the stack or to loosen this line.
  CHECK(worst <= allowed);
}
