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

// **What a process that gives up waiting for the GPU lock ends with** (roadmap T423). 75 says "not
// run, try again", which is false of a process that has already seen something fail: a test whose
// first case failed and whose second gave up was reported as skipped. So whoever ends a process
// for a wait that ran out — its own (foundation/gpu_lock/device_hold.h) or a child's
// (`Process::wait` below, tests/support/test_desktop.h) — asks `gave_up_exit_code()` for the code,
// as the last thing before the end. With no hook it is k_exit_gpu_lock_gave_up, which is every
// app, tool and bench; the shared test main sets one that knows the run's failed cases.
//
// The hook is called on whatever thread learned of the give-up, possibly on two at once, may print
// its account to stderr, and must not wait for another process. Returns the previous hook; null for
// none.
using GaveUpExit = i32 (*)() noexcept;
GaveUpExit set_gave_up_exit(GaveUpExit hook) noexcept;
i32 gave_up_exit_code() noexcept;

// **The word a process leaves before it ends with that 75** (ADR-0093): an empty file named by its
// pid, `gave-up-<pid>`, in the scratch directory of the test run it belongs to. The shared test
// main makes that directory new for every run and removes it, and every process the run starts
// inherits its name. The word is there before anything of the process closes, so whoever sees its
// connection drop finds out at once, with no wait, whether a give-up is the reason
// (`Process::any_gave_up`). For the two that end a process this way: the lock's device hold and
// `end_with_a_child_that_gave_up`. A process that ends with another code leaves none. Best effort:
// outside a run, or where the file cannot be made, nothing is said, and a failure counts.
inline constexpr const char* k_env_test_run = "ENGINE_TEST_RUN";
void say_it_gave_up() noexcept;

// Called each time a `Process` is about to block on its child (`wait`, a read, a write), on the
// thread that will. The shared test main sets it: an exception on its way out of a case runs
// `~Process`, which waits for the child, before doctest hears of the exception, so the start of
// that wait is where the exception can be seen to have come before a give-up. It may end the
// process, and must not wait or throw. Returns the previous hook; null for none, as in every app.
using BeforeAWait = void (*)() noexcept;
BeforeAWait set_before_a_wait(BeforeAWait hook) noexcept;

// Ends this process for a child that gave up, `child_code` being k_exit_gpu_lock_gave_up, when this
// process takes part in the lock (ENGINE_GPU_LOCK_ON_DEVICE=1): one line on stderr, then
// `gave_up_exit_code()`. Returns when it does not take part, or `child_code` is another. For
// whoever starts a child without `Process` (tests/support/test_desktop.h), or asked `any_gave_up`.
void end_with_a_child_that_gave_up(i32 child_code) noexcept;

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
  // is noticed by read_line and wait. One refused write ends the caller instead of returning: where
  // this process takes part in the GPU lock and its child gave up on it, seen as the child's exit
  // with 75 within five seconds of the refusal. That end is `wait`'s, below, with its code. A write
  // after close_stdin() does not look, and is only false.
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
  // with `gave_up_exit_code()` (the same 75, or a test's failure if a case had failed before),
  // after one line on stderr, instead of returning: the child's wait for the GPU ran out before
  // it did anything, so whatever this process asked of it did not happen, and the code has to
  // reach the test at the root of the tree for CTest to report a skip rather than whatever
  // failure the missing answer would otherwise turn into (docs/subsystems/gpu_lock.md, "A wait is
  // bounded"). Everywhere else it is returned like any code.
  //
  // **The end of the child's output, and a refused write, are asked the same question first**
  // (roadmap T423): `read_line`, `read_all` and `write` look whether the child has given up before
  // they return, because a caller that asserts on the answer would otherwise record a failure
  // which is only the give-up's shadow, and then end as failed.
  i32 wait() noexcept;
  void kill() noexcept;

  // **For whoever is about to record a failure that a child's give-up may have caused** where no
  // call above could see it: a child spoken to over a socket, or judged by a file it never wrote.
  // Whether a child of this process that `wait` has not collected has left the word that it gave up
  // (`say_it_gave_up`). Waits for nothing, and a child that is only about to give up has not. False
  // when this process takes no part in the lock. A child `wait` has collected does not count: its
  // 75 went to a caller that wanted it. Any thread. The shared test main asks it at the first
  // failure of a run (tests/support/test_main.cpp).
  static bool any_gave_up() noexcept;

 private:
  enum class Seen : u8 { Running, GaveUp, Ended };

  bool fill_pending();
  // What the child is at this moment, without waiting for it or collecting it.
  Seen look() const noexcept;
  // At the end of the child's output or after a refused write: ends this process if the child gave
  // up (see `wait`). Changes nothing of this object, so a reader on another thread may call it.
  void end_if_the_child_gave_up() const noexcept;
  void enter_the_live_list() noexcept;
  void leave_the_live_list() noexcept;
  void close_handles() noexcept;

#if ENGINE_PLATFORM_WINDOWS
  void* process_ = nullptr;
  void* stdin_write_ = nullptr;
  void* stdout_read_ = nullptr;
#else
  int stdin_write_ = -1;
  int stdout_read_ = -1;
#endif
  i64 pid_ = -1;
  Process* next_live_ = nullptr;  // from spawn until `wait` has the exit code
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
