#pragma once

// Child processes with piped standard input and output, for tools: engine-cli drives
// engine-host through one, content-build and generator services will run behind them, and
// end-to-end tests spawn both sides. The child's standard error is inherited so its diagnostics
// reach the terminal. Arguments and paths are UTF-8.

#include <core/base/macros.h>
#include <core/base/types.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::platform {

// The exit code of a process that gave up waiting for the machine-wide GPU lock before it used
// the GPU (foundation/gpu_lock/device_hold.h): sysexits' EX_TEMPFAIL, "try again later", and no
// other exit of this tree uses it. CTest reports a test that ends with it as skipped.
inline constexpr i32 k_exit_gpu_lock_gave_up = 75;
// The exit code of a host that lost its graphics device and wrote what it had first (roadmap
// T212; domain/gfx/device_lost.h, docs/subsystems/apps.md "When the device is lost"): next to
// 75 and used by nothing else, so a script can tell a lost device from an abort (3) and from a
// failure (1). It is not a skip: CTest reports it as a failure.
inline constexpr i32 k_exit_device_lost = 76;

class Process {
 public:
  Process() noexcept = default;
  ~Process();
  ENGINE_NON_COPYABLE(Process);

  // argv[0] is the executable (a path, or a name found through PATH). False with a
  // description in `error` when the process cannot be started. With `merge_stderr` the
  // child's standard error is captured into the same stream as its standard output. With
  // `no_window`, a console child of a windowed process gets no console window of its own (Windows'
  // CREATE_NO_WINDOW; nothing elsewhere): a tool the editor runs behind the user's back — the git a
  // document's checkpoint runs (domain/doc/checkpoint.h) — must not flash one per call.
  bool spawn(std::span<const std::string_view> argv, std::string* error = nullptr,
             bool merge_stderr = false, bool no_window = false);
  bool spawned() const noexcept { return spawned_; }

  // Writes every byte to the child's standard input. False when they could not all be written: the
  // child has exited or closed its input, before the call or during it, or close_stdin() was
  // called. The caller gets the false on every platform and lives to act on it: no SIGPIPE reaches
  // it on POSIX, and the caller's own handling of that signal is untouched (roadmap T422). True
  // says the pipe took the bytes, not that the child read them, so a child that dies just after
  // is noticed by read_line and wait.
  bool write(std::string_view data) noexcept;
  // Signals end of input to the child.
  void close_stdin() noexcept;
  // Next line of the child's standard output without its terminator ("\n" or "\r\n"). False
  // at end of output with nothing pending.
  bool read_line(std::string& line);
  // Everything remaining on the child's standard output.
  bool read_all(std::string& out);

  // Waits for the child to exit and returns its exit code (-1 when unknown). Idempotent.
  //
  // A child that exits with k_exit_gpu_lock_gave_up while this process takes part in the GPU
  // lock (ENGINE_GPU_LOCK_ON_DEVICE=1, which a test's processes inherit) ends this process
  // with the same code, after one line on stderr, instead of returning: the child's wait for
  // the GPU ran out before it did anything, so whatever this process asked of it did not
  // happen, and the code has to reach the test at the root of the tree for CTest to report a
  // skip rather than whatever failure the missing answer would otherwise turn into
  // (docs/subsystems/gpu_lock.md, "A wait is bounded"). Everywhere else it is returned like any
  // code.
  i32 wait() noexcept;
  void kill() noexcept;

 private:
  bool fill_pending();
  void close_handles() noexcept;

#if ENGINE_PLATFORM_WINDOWS
  void* process_ = nullptr;
  void* stdin_write_ = nullptr;
  void* stdout_read_ = nullptr;
#else
  i64 pid_ = -1;
  int stdin_write_ = -1;
  int stdout_read_ = -1;
#endif
  std::string pending_;
  i32 exit_code_ = -1;
  bool spawned_ = false;
  bool exited_ = false;
  bool eof_ = false;
};

// Directory holding the running executable, UTF-8 with forward slashes and no trailing slash.
std::string executable_directory();

// **What this process is holding in physical memory right now**, in bytes: the working set on
// Windows (`GetProcessMemoryInfo`) and the resident set on Linux (`/proc/self/statm`). Zero when
// the OS will not say.
//
// It is here because a claim like "streaming bounds host memory" is only worth making if it can
// be measured, and the number a reader can check is the one the task manager shows. It is a
// coarse instrument on purpose: it counts the allocator's free lists, the driver's mappings and
// every mapped file, so it answers "did this run hold less" and not "how large is this array".
// A frame path must not call it — it is a system call.
u64 process_memory_bytes() noexcept;
// And the high-water mark of the same figure over the process's life (the peak working set;
// `VmHWM` on Linux), which is what says whether a load ever *materialized* what it later freed.
u64 peak_process_memory_bytes() noexcept;

}  // namespace engine::platform
