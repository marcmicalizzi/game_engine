#include "fault_report.h"

#include <core/platform/thread.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <thread>

#if ENGINE_PLATFORM_WINDOWS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <immintrin.h>
#include <windows.h>
#elif ENGINE_PLATFORM_LINUX
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <immintrin.h>
#endif
#endif

namespace engine::platform {

namespace {
std::atomic<u32> g_next_thread_index{0};
thread_local u32 t_thread_index = 0xFFFFFFFFu;
// The name this thread gave itself, for the fatal-fault line (fault_report.h): a plain array, so a
// handler reading it runs no initializer and calls nothing that allocates.
thread_local char t_thread_name[32] = {};

void remember_thread_name(const char* name) noexcept {
  usize n = 0;
  for (; n + 1 < sizeof(t_thread_name) && name[n] != '\0'; ++n)
    t_thread_name[n] = name[n];
  t_thread_name[n] = '\0';
}
}  // namespace

const char* detail::fault_thread_name() noexcept { return t_thread_name; }

u32 current_thread_index() {
  if (t_thread_index == 0xFFFFFFFFu)
    t_thread_index = g_next_thread_index.fetch_add(1, std::memory_order_relaxed);
  return t_thread_index;
}

#if ENGINE_PLATFORM_WINDOWS

bool pin_current_thread(u16 cpu) {
  const Topology& t = topology();
  if (cpu >= t.cpu_count()) return false;
  const LogicalCpu& c = t.cpus[cpu];
  GROUP_AFFINITY ga{};
  ga.Group = c.os_group;
  ga.Mask = static_cast<KAFFINITY>(u64{1} << c.os_index);
  return ::SetThreadGroupAffinity(::GetCurrentThread(), &ga, nullptr) != 0;
}

bool pin_current_thread(const CpuSet& cpus) {
  const Topology& t = topology();
  // A group affinity covers one processor group; use the group of the first CPU and every
  // requested CPU in that group.
  const u16 first = cpus.first();
  if (first == k_invalid_cpu || first >= t.cpu_count()) return false;
  const u16 group = t.cpus[first].os_group;
  GROUP_AFFINITY ga{};
  ga.Group = group;
  cpus.for_each([&](u16 id) {
    if (id < t.cpu_count() && t.cpus[id].os_group == group)
      ga.Mask |= static_cast<KAFFINITY>(u64{1} << t.cpus[id].os_index);
  });
  return ::SetThreadGroupAffinity(::GetCurrentThread(), &ga, nullptr) != 0;
}

static int windows_priority(ThreadPriority priority) {
  switch (priority) {
    case ThreadPriority::Low: return THREAD_PRIORITY_LOWEST;
    case ThreadPriority::BelowNormal: return THREAD_PRIORITY_BELOW_NORMAL;
    case ThreadPriority::Normal: return THREAD_PRIORITY_NORMAL;
    case ThreadPriority::AboveNormal: return THREAD_PRIORITY_ABOVE_NORMAL;
    case ThreadPriority::High: return THREAD_PRIORITY_HIGHEST;
  }
  return THREAD_PRIORITY_NORMAL;
}

bool set_current_thread_priority(ThreadPriority priority) {
  return ::SetThreadPriority(::GetCurrentThread(), windows_priority(priority)) != 0;
}

u64 hold_current_thread() {
  HANDLE self = nullptr;
  if (!::DuplicateHandle(::GetCurrentProcess(), ::GetCurrentThread(), ::GetCurrentProcess(), &self,
                         THREAD_SET_LIMITED_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, FALSE,
                         0))
    return 0;
  return reinterpret_cast<u64>(self);
}

bool set_held_thread_priority(u64 hold, ThreadPriority priority) {
  if (hold == 0) return false;
  return ::SetThreadPriority(reinterpret_cast<HANDLE>(hold), windows_priority(priority)) != 0;
}

void release_held_thread(u64 hold) {
  if (hold != 0) ::CloseHandle(reinterpret_cast<HANDLE>(hold));
}

ThreadPriority current_thread_priority() {
  const int p = ::GetThreadPriority(::GetCurrentThread());
  if (p >= THREAD_PRIORITY_HIGHEST) return ThreadPriority::High;
  if (p >= THREAD_PRIORITY_ABOVE_NORMAL) return ThreadPriority::AboveNormal;
  if (p >= THREAD_PRIORITY_NORMAL) return ThreadPriority::Normal;
  if (p >= THREAD_PRIORITY_BELOW_NORMAL) return ThreadPriority::BelowNormal;
  return ThreadPriority::Low;
}

bool set_current_thread_name(const char* name) {
  remember_thread_name(name);
  wchar_t wide[64];
  usize n = 0;
  for (; n < 63 && name[n] != '\0'; ++n)
    wide[n] = static_cast<wchar_t>(static_cast<unsigned char>(name[n]));
  wide[n] = L'\0';
  return SUCCEEDED(::SetThreadDescription(::GetCurrentThread(), wide));
}

bool current_thread_name(char* out, usize capacity) {
  if (out == nullptr || capacity == 0) return false;
  out[0] = '\0';
  PWSTR wide = nullptr;
  if (FAILED(::GetThreadDescription(::GetCurrentThread(), &wide)) || wide == nullptr) return false;
  // The names this tree sets are ASCII (set_current_thread_name widens byte by byte).
  usize n = 0;
  for (; n + 1 < capacity && wide[n] != L'\0'; ++n)
    out[n] = static_cast<char>(wide[n] < 128 ? wide[n] : L'?');
  out[n] = '\0';
  ::LocalFree(wide);
  return true;
}

u16 current_cpu() {
  PROCESSOR_NUMBER pn{};
  ::GetCurrentProcessorNumberEx(&pn);
  const LogicalCpu* c = topology().find(pn.Group, pn.Number);
  return c != nullptr ? c->id : k_invalid_cpu;
}

void yield_thread() noexcept { ::SwitchToThread(); }
void pause_cpu() noexcept { _mm_pause(); }
void sleep_ms(u32 milliseconds) noexcept { ::Sleep(milliseconds); }

#elif ENGINE_PLATFORM_LINUX

bool pin_current_thread(u16 cpu) {
  const Topology& t = topology();
  if (cpu >= t.cpu_count()) return false;
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(t.cpus[cpu].os_index, &set);
  return ::pthread_setaffinity_np(::pthread_self(), sizeof(set), &set) == 0;
}

bool pin_current_thread(const CpuSet& cpus) {
  const Topology& t = topology();
  if (cpus.empty()) return false;
  cpu_set_t set;
  CPU_ZERO(&set);
  cpus.for_each([&](u16 id) {
    if (id < t.cpu_count()) CPU_SET(t.cpus[id].os_index, &set);
  });
  return ::pthread_setaffinity_np(::pthread_self(), sizeof(set), &set) == 0;
}

bool set_current_thread_priority(ThreadPriority priority) {
  // Without elevated privileges only niceness can be lowered; treat everything at or above
  // Normal as success without change.
  int nice_value = 0;
  switch (priority) {
    case ThreadPriority::Low: nice_value = 15; break;
    case ThreadPriority::BelowNormal: nice_value = 5; break;
    default: return true;
  }
  return ::nice(nice_value) != -1;
}

ThreadPriority current_thread_priority() {
  // The calling thread's own niceness (Linux threads carry their own); what
  // set_current_thread_priority can change. errno distinguishes a niceness of -1 from a failure,
  // which reads as Normal.
  errno = 0;
  const int n = ::getpriority(PRIO_PROCESS, static_cast<id_t>(::syscall(SYS_gettid)));
  if (errno != 0 || n < 5) return ThreadPriority::Normal;
  return n >= 15 ? ThreadPriority::Low : ThreadPriority::BelowNormal;
}

u64 hold_current_thread() { return static_cast<u64>(::syscall(SYS_gettid)); }

bool set_held_thread_priority(u64 hold, ThreadPriority priority) {
  // As set_current_thread_priority: an unprivileged thread cannot be raised, so Normal and above
  // change nothing; below it the niceness is set outright, not added to.
  if (hold == 0) return false;
  int nice_value = 0;
  switch (priority) {
    case ThreadPriority::Low: nice_value = 15; break;
    case ThreadPriority::BelowNormal: nice_value = 5; break;
    default: return true;
  }
  return ::setpriority(PRIO_PROCESS, static_cast<id_t>(hold), nice_value) == 0;
}

void release_held_thread(u64) {}

bool set_current_thread_name(const char* name) {
  remember_thread_name(name);
  char buf[16];
  usize n = 0;
  for (; n < 15 && name[n] != '\0'; ++n)
    buf[n] = name[n];
  buf[n] = '\0';
  return ::pthread_setname_np(::pthread_self(), buf) == 0;
}

bool current_thread_name(char* out, usize capacity) {
  if (out == nullptr || capacity == 0) return false;
  out[0] = '\0';
  char buf[16] = {};
  if (::pthread_getname_np(::pthread_self(), buf, sizeof(buf)) != 0) return false;
  usize n = 0;
  for (; n + 1 < capacity && buf[n] != '\0'; ++n)
    out[n] = buf[n];
  out[n] = '\0';
  return true;
}

u16 current_cpu() {
  const int k = ::sched_getcpu();
  if (k < 0) return k_invalid_cpu;
  const LogicalCpu* c = topology().find(0, static_cast<u16>(k));
  return c != nullptr ? c->id : k_invalid_cpu;
}

void yield_thread() noexcept { ::sched_yield(); }
void pause_cpu() noexcept {
#if defined(__x86_64__)
  _mm_pause();
#else
  std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}
void sleep_ms(u32 milliseconds) noexcept {
  timespec ts{static_cast<time_t>(milliseconds / 1000),
              static_cast<long>(milliseconds % 1000) * 1000000L};
  ::nanosleep(&ts, nullptr);
}

#endif

}  // namespace engine::platform
