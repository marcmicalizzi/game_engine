#pragma once

// Thread affinity, priority, naming, and identification. All functions act on the calling
// thread unless stated otherwise and return false when the OS refuses.

#include <core/base/types.h>
#include <core/platform/topology.h>

namespace engine::platform {

enum class ThreadPriority : u8 { Low, BelowNormal, Normal, AboveNormal, High };

// Pins the calling thread to one logical CPU (engine id).
bool pin_current_thread(u16 cpu);
// Pins the calling thread to any CPU in the set (must be non-empty).
bool pin_current_thread(const CpuSet& cpus);
bool set_current_thread_priority(ThreadPriority priority);
// The calling thread's priority as the OS has it, in the same five steps (Linux: from its niceness,
// so never above Normal for an unprivileged thread).
ThreadPriority current_thread_priority();
// A hold on the calling thread, so that another thread can set its priority later (R228: the
// renderer gives a thread back the priority it had when its frames move elsewhere). Windows: a
// duplicated handle, which keeps the thread's id from naming another thread while it is held;
// Linux: the thread's id. 0 is no hold. Every hold is released once.
u64 hold_current_thread();
// The held thread's priority (it may be another thread, or gone: false then).
bool set_held_thread_priority(u64 hold, ThreadPriority priority);
void release_held_thread(u64 hold);
// Names are truncated to 63 characters (Linux: 15, the kernel's limit).
bool set_current_thread_name(const char* name);
// The calling thread's name as the OS holds it (Windows: its description; Linux: its 15-character
// name), copied into `out` (`capacity` bytes with the terminator, cut to fit); false, and `out`
// empty, when the OS cannot say. Cold: the cases' read of what a pool named its workers (W297).
bool current_thread_name(char* out, usize capacity);

// Engine id of the CPU the calling thread is running on right now, or k_invalid_cpu.
u16 current_cpu();

// Monotonic per-process thread identity (cheap, thread-local).
u32 current_thread_index();

void yield_thread() noexcept;
void pause_cpu() noexcept;  // spin-wait hint
void sleep_ms(u32 milliseconds) noexcept;

}  // namespace engine::platform
