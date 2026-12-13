#pragma once

// **One request at a time from the load's thread to the main thread** (roadmap W227;
// docs/subsystems/apps.md, "The loading presentation"; water_live.md, "Beside baked water").
// The window's load runs its CPU stages on a load thread while the main thread pumps the window and
// presents loading frames on the device's queue, and the stages that use the device's queue stay on
// the main thread. A CPU stage that needs one answer from the device in the middle of its work (the
// scene's read asking whether a live domain's step can be made) asks through this hand-over: the
// load thread `ask`s and waits, the main thread `serve`s between loading frames, and the answer
// goes back. Header-only and window-free, so its case needs neither a window nor a device.
//
// **No ask waits for an answer that never comes.** An `ask` made while the hand-over is not open
// (never opened, or closed) answers no at once with `k_main_thread_closed`; `close` answers a
// request that is waiting the same way, and refuses every later one. The window's load opens it
// before it starts the load thread and closes it once the thread's work is done, and its main
// thread serves it on every turn of the loop that waits for that work, so while the work can still
// ask, the main thread is in that loop.
//
// **`open`, `serve` and `close` belong to one thread, the one that serves** (the main thread).
// A `close` from another thread while `serve`'s function runs would tell the asker no while that
// function still uses the asker's context, which the asker then lets go.

#include <core/base/types.h>

#include <condition_variable>
#include <mutex>
#include <string>

namespace engine::view {

inline constexpr const char* k_main_thread_closed =
    "the main thread no longer answers the load's questions (the load is ending)";

class MainThreadCall {
 public:
  using Fn = bool (*)(void* context, std::string& why);

  // On the main thread, before the load thread starts.
  void open() {
    std::lock_guard<std::mutex> lock(mutex_);
    open_ = true;
  }

  // On the serving thread, never another (the class comment says why): a waiting request, if any,
  // is refused with `k_main_thread_closed`, and so is every later one, until `open` again.
  void close() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      open_ = false;
      if (fn_ != nullptr) finish_locked(false, k_main_thread_closed);
    }
    answered_.notify_all();
  }

  // On the asking thread: `fn(context, why)` run on the main thread, and its answer. Waits until
  // the main thread `serve`s it or `close`s. One request at a time: a second asker waits its turn.
  bool ask(Fn fn, void* context, std::string& why) {
    std::unique_lock<std::mutex> lock(mutex_);
    // Its turn: no request held and no answer still unread by the asker before it.
    answered_.wait(lock, [this] { return (fn_ == nullptr && !done_) || !open_; });
    if (!open_) {
      why = k_main_thread_closed;
      return false;
    }
    fn_ = fn;
    context_ = context;
    done_ = false;
    const u64 ticket = ++asked_;
    answered_.wait(lock, [this, ticket] { return done_ && served_ == ticket; });
    why = why_;
    const bool answer = answer_;
    done_ = false;
    answered_.notify_all();  // the next asker, if one waits its turn
    return answer;
  }

  // On the main thread, on each turn of the loop that waits for the load: runs a waiting request.
  // True when it ran one.
  bool serve() {
    Fn fn = nullptr;
    void* context = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (fn_ == nullptr || !open_) return false;
      fn = fn_;
      context = context_;
    }
    std::string why;
    const bool answer = fn(context, why);  // outside the lock: the asker is waiting, nothing races
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (fn_ != nullptr) finish_locked(answer, why);  // held still: `close` is this thread's
    }
    answered_.notify_all();
    return true;
  }

  // True while a request waits unserved. For a caller that must know one is waiting before it
  // acts: the hand-over's case closes only once an ask waits, so the close meets it in every order.
  bool pending() {
    std::lock_guard<std::mutex> lock(mutex_);
    return fn_ != nullptr;
  }

 private:
  void finish_locked(bool answer, const std::string& why) {
    answer_ = answer;
    why_ = why;
    fn_ = nullptr;
    context_ = nullptr;
    served_ = asked_;
    done_ = true;
  }

  std::mutex mutex_;
  std::condition_variable answered_;
  bool open_ = false;
  Fn fn_ = nullptr;
  void* context_ = nullptr;
  bool done_ = false;
  bool answer_ = false;
  std::string why_;
  u64 asked_ = 0;
  u64 served_ = 0;
};

}  // namespace engine::view
