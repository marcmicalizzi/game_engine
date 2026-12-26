#pragma once

// A camera from outside (docs/subsystems/apps.md, "--listen: a camera from outside"; roadmap T241,
// the Toronto proof of concept's G-T62): `engine-view --listen 127.0.0.1:<port>` runs the
// protocol's own loopback listener (domain/protocol/listener.h) over a dispatcher of three methods,
// `camera.get`, `camera.set` and `camera.teleport`, so a tool can place the camera of a running
// window.
//
// **The frame thread takes no lock a client can hold.** A method runs on the listener's thread
// under the dispatch lock; engine-view's frame thread never takes that lock. A write goes through a
// one-slot mailbox (`CameraDoor`): its fields as atomic words beside a sequence count (a seqlock,
// `Seqlocked`), written by the handlers one at a time and read by the frame thread at a frame's
// boundary with no lock and no allocation. The frame thread answers the same way, and publishes the
// camera each frame drew for `camera.get`. A second write before the first is taken replaces it.
//
// **Off unless asked.** Without `--listen` nothing here is made: no socket, no thread, and every
// frame-side call is a test of a null pointer.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/math/world.h>
#include <systems/renderer/view_set.h>

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>

namespace engine::protocol {
class Dispatcher;
class Listener;
class Policy;
}  // namespace engine::protocol

namespace engine::view {

class FlySession;
struct Options;

// A value two threads read and write whole with no lock: its bytes as atomic words and a sequence
// count, odd while a write is under way. One writer at a time (the caller's to ensure). A read that
// met a write says so, and the reader keeps what it had or reads again.
template <class T>
class Seqlocked {
  static_assert(std::is_trivially_copyable_v<T>);

 public:
  void write(const T& value) noexcept {
    u64 words[k_words] = {};
    std::memcpy(words, &value, sizeof(T));
    const u64 s = seq_.load(std::memory_order_relaxed);
    seq_.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    for (u32 i = 0; i < k_words; ++i)
      words_[i].store(words[i], std::memory_order_relaxed);
    seq_.store(s + 2, std::memory_order_release);
  }
  bool read(T& out) const noexcept {
    const u64 s = seq_.load(std::memory_order_acquire);
    if ((s & 1u) != 0) return false;
    u64 words[k_words];
    for (u32 i = 0; i < k_words; ++i)
      words[i] = words_[i].load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (seq_.load(std::memory_order_relaxed) != s) return false;
    std::memcpy(&out, words, sizeof(T));
    return true;
  }

 private:
  static constexpr u32 k_words = static_cast<u32>((sizeof(T) + 7) / 8);
  std::atomic<u64> seq_{0};
  std::atomic<u64> words_[k_words] = {};
};

// What holds the camera, as `camera.get` names it.
enum class CameraMode : u32 { loading = 0, still, orbit, path, fly, walk };
const char* camera_mode_name(CameraMode mode) noexcept;

enum class CameraWriteKind : u32 { set = 1, teleport = 2 };

// One write, as the handler posts it: angles in radians, a field of view or near plane of 0 kept.
struct CameraWrite {
  u64 number = 0;  // 1 for the first write of the run
  CameraWriteKind kind = CameraWriteKind::set;
  u32 has_target = 0;
  WorldPos position{};
  WorldPos target{};
  f32 yaw = 0.0f;
  f32 pitch = 0.0f;
  f32 fov_y = 0.0f;
  f32 znear = 0.0f;
};

// What the frame thread made of a write. `refused_over_nothing` is a walker's teleport to a place
// with nothing under it to stand on, on a scene with no terrain (W310, W353): the walker stands
// where it stood. `refused_replaced` is a write a game's teleport took the place of before it
// landed (W354): the last request of a tick stands, and one that waits for its ground gives way to
// the next.
enum class WriteOutcome : u32 {
  applied = 1,
  refused_walking,
  refused_flying,
  refused_no_walker,
  refused_over_nothing,
  refused_replaced
};
const char* write_refusal(WriteOutcome outcome) noexcept;
// The refusal's sentence for a write to `position`: `write_refusal`'s, and for a teleport over
// nothing the place it asked for, by name (W353).
std::string write_refusal_at(WriteOutcome outcome, const WorldPos& position);

struct CameraAnswer {
  u64 number = 0;
  WriteOutcome outcome = WriteOutcome::applied;
  u64 frame = 0;
  renderer::Camera camera{};  // the first frame drawn with it, when applied
};

struct CameraDrawn {
  renderer::Camera camera{};
  u64 frame = 0;
  CameraMode mode = CameraMode::loading;
  u32 drawn = 0;  // 1 once a frame has been drawn
};

class CameraDoor {
 public:
  // ---- set once, before the listener serves ---------------------------------------------------
  // `--camera-path` holds the camera (both writes refused); a live `--interactive` session has a
  // body to teleport.
  void configure(bool path_holds, bool session) noexcept {
    path_holds_ = path_holds;
    session_ = session;
  }
  bool path_holds() const noexcept { return path_holds_; }
  bool session() const noexcept { return session_; }

  // ---- the handlers' side, one at a time under the dispatch lock ------------------------------
  // Posts `write` with the next number, which it returns.
  u64 post(CameraWrite write) noexcept;
  // Waits up to `wait_ms` for the frame thread's answer to write `number` (its own answer, or a
  // later write's, which replaced it). False when none came.
  bool wait_answer(u64 number, i64 wait_ms, CameraAnswer& out) const;
  u64 posted() const noexcept { return posted_.load(std::memory_order_acquire); }
  // A write whose wait ran out withdraws its number: a write the frame thread had taken by then is
  // never answered after it, its handler having said `taken: false` (W310). A write taken after it
  // is answered as before.
  void withdraw(u64 number) noexcept { withdrawn_.store(number, std::memory_order_release); }
  u64 withdrawn() const noexcept { return withdrawn_.load(std::memory_order_acquire); }
  CameraDrawn drawn() const noexcept;
  CameraAnswer last_answer() const noexcept;

  // ---- the frame thread's side ----------------------------------------------------------------
  // A write posted since the last take, or false.
  bool take(CameraWrite& out) noexcept;
  void answer(const CameraAnswer& answer) noexcept { answer_.write(answer); }
  void publish(const renderer::Camera& camera, u64 frame, CameraMode mode) noexcept {
    drawn_.write(CameraDrawn{camera, frame, mode, 1u});
  }

 private:
  bool path_holds_ = false;
  bool session_ = false;
  std::atomic<u64> posted_{0};
  std::atomic<u64> withdrawn_{0};
  u64 taken_ = 0;  // the frame thread's alone
  Seqlocked<CameraWrite> slot_;
  Seqlocked<CameraAnswer> answer_;
  Seqlocked<CameraDrawn> drawn_;
};

// The door the running listener serves, or null: what the frame loops reach it by.
CameraDoor* active_camera_door() noexcept;

// The frame loop's half, one per loop: what it took and has not answered yet, and the camera a set
// holds in a run with no session. Every call does nothing without a door.
class DoorFrame {
 public:
  explicit DoorFrame(CameraDoor* door) noexcept : door_(door) {}
  // A live session, before a frame's ticks run: a write taken goes to the session as a teleport
  // at its next tick (FlySession::request_teleport), or is refused by the mode the session is in.
  void before_ticks(FlySession& session);
  // A run with no session, before a frame's camera: a set taken holds the camera from this frame
  // on (`holds`, `still`); `current` is the camera the frame would draw, whose field of view and
  // near plane a set of 0 keeps.
  void before_camera(const renderer::Camera& current);
  // Offscreen with no camera path: the first set, waited for before the first frame (a minute at
  // most). True at once without a door or when the path holds the camera.
  bool await_first(const renderer::Camera& current, std::string& error);
  bool holds() const noexcept { return holds_; }
  const renderer::Camera& still() const noexcept { return still_; }
  // After the frame's camera is known: published for `camera.get`, and a write this frame drew
  // answered. A live session's write is answered by how the teleport it asked for ended
  // (FlySession::watched_teleport_end, of the session `before_ticks` was given; W354): landed is
  // `applied`, over nothing `refused_over_nothing` (W353), replaced by a game's `refused_replaced`,
  // and one still waiting is not answered yet.
  void drawn(const renderer::Camera& camera, u64 frame, CameraMode mode);

 private:
  CameraDoor* door_ = nullptr;
  bool holds_ = false;
  renderer::Camera still_{};
  // Taken, applied, and waiting for the frame that draws it.
  bool pending_ = false;
  u64 pending_number_ = 0;
  bool withdrawable_ = false;  // taken before its wait ran out (CameraDoor::withdraw)
  // The live session the pending write went to, which watches its teleport; null with none.
  const FlySession* session_ = nullptr;
};

// The camera a write asks for, from the camera it replaces (`current`'s field of view and near
// plane kept where the write gives 0). The look is `target` when given, else the fly convention's
// angles through `fly_view`, the function the interactive camera draws with.
renderer::Camera written_camera(const CameraWrite& write, const renderer::Camera& current) noexcept;

// `render.capture`'s camera shape (roadmap A32) of `camera`: `fov_deg` the float whose radians are
// the camera's own, yaw and pitch in the fly convention.
struct FramedAngles {
  f32 fov_deg = 0.0f;
  f32 yaw_deg = 0.0f;
  f32 pitch_deg = 0.0f;
};
FramedAngles framed_angles(const renderer::Camera& camera) noexcept;

// The flags `--listen` refuses beside it (`--record-input`, `--replay-input`, and `--reference` and
// `--verify-occlusion`, whose frame loops never read the door) and `--roles` given alone: 0, or 2
// once it said why on stderr. run_view asks it with the other usage checks, before anything is
// read, and `CameraListener::start` again.
int listen_flags_refused(const Options& options);

// The listener's first line on stdout: the address and the token, one compact JSON object. Not
// `protocol::Listener::announcement`, whose `shell` address makes a one-time ticket for a page
// engine-view does not serve: a second secret printed for nothing.
std::string listen_announcement(u16 port, std::string_view token);

// The listener, its dispatcher and the door, for one run of engine-view.
class CameraListener {
 public:
  CameraListener();
  ~CameraListener();
  ENGINE_NON_COPYABLE(CameraListener);

  // Nothing without `--listen` (and `--roles` refused alone). Otherwise checks the flags it
  // refuses beside (`--record-input`, `--replay-input`), loads `--roles`, starts the listener and
  // prints its line first on stdout. 0, or the exit code once it said why on stderr.
  int start(const Options& options);
  u16 port() const noexcept;

 private:
  CameraDoor door_;
  std::unique_ptr<protocol::Policy> policy_;
  std::mutex lock_;
  std::unique_ptr<protocol::Dispatcher> dispatcher_;
  std::unique_ptr<protocol::Listener> listener_;  // last: stopped before what it serves goes
};

// The three methods on `dispatcher`, whose context's `app` is a `CameraDoor`.
void add_camera_methods(protocol::Dispatcher& dispatcher);

}  // namespace engine::view
