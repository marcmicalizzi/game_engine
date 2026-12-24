// A camera from outside (camera_door.h; docs/subsystems/apps.md, "--listen: a camera from outside";
// roadmap T241).
#include "camera_door.h"

#include "flags.h"
#include "fly_camera.h"

#include <core/json/json.h>
#include <core/math/math.h>
#include <core/time/time.h>
#include <domain/protocol/listener.h>
#include <domain/protocol/policy.h>
#include <domain/protocol/rpc.h>
#include <foundation/io/vfs.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <schemas/protocol.h>
#include <thread>

namespace engine::view {
namespace {

static_assert(std::is_trivially_copyable_v<WorldPos>);
static_assert(std::is_trivially_copyable_v<renderer::Camera>);

// How long a write waits for the frame thread before it answers `taken: false` and leaves the write
// posted: a running window takes one within a frame; a run still loading, or waiting for the GPU
// lock, takes it at its first frame.
constexpr i64 k_answer_wait_ms = 2000;
// How long an offscreen run with no camera path waits for its first set.
constexpr i64 k_first_set_wait_ms = 60 * 1000;

CameraDoor* g_door = nullptr;

bool finite(const WorldPos& p) noexcept {
  return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

// Yaw and pitch in the fly convention, forward = (-cos p sin y, sin p, -cos p cos y), from the
// two world positions in f64.
void look_angles(const WorldPos& position, const WorldPos& target, f64& yaw, f64& pitch) noexcept {
  const DVec3 d = target - position;
  const f64 length = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
  yaw = 0.0;
  pitch = 0.0;
  if (!(length > 0.0)) return;
  const f64 y = d.y / length;
  pitch = std::asin(y < -1.0 ? -1.0 : (y > 1.0 ? 1.0 : y));
  yaw = std::atan2(-d.x, -d.z);
}

// The float whose radians are `value`'s own, nearest its plain conversion (engine-host's rule for
// A32's `fov_deg`, render_methods.cpp): the plain conversion can come back a float step off.
f32 exact_degrees(f32 value) noexcept {
  f32 deg = static_cast<f32>(static_cast<f64>(value) * (180.0 / 3.14159265358979323846));
  for (u32 step = 0; step < 16 && radians(deg) != value; ++step) {
    deg = std::nextafter(deg, radians(deg) < value ? std::numeric_limits<f32>::infinity()
                                                   : -std::numeric_limits<f32>::infinity());
  }
  return deg;
}

protocol::RenderFramedCamera framed(const renderer::Camera& camera) {
  protocol::RenderFramedCamera out;
  const FramedAngles angles = framed_angles(camera);
  out.position = camera.position;
  out.target = camera.target;
  out.fov_deg = angles.fov_deg;
  out.znear = camera.znear;
  out.yaw_deg = angles.yaw_deg;
  out.pitch_deg = angles.pitch_deg;
  out.roll_deg = camera.roll != 0.0f ? exact_degrees(camera.roll) : 0.0f;
  return out;
}

bool refused(protocol::RpcError& error, i32 code, std::string message) {
  error = protocol::make_error(code, std::move(message));
  return false;
}

constexpr const char* k_path_holds =
    "engine-view's camera follows --camera-path: a flight is a measurement, and a camera moved "
    "from outside is not the path's";

bool camera_get(protocol::Context& ctx, protocol::ViewCameraResult& out, protocol::RpcError&) {
  const CameraDoor& door = *static_cast<const CameraDoor*>(ctx.app);
  const CameraDrawn drawn = door.drawn();
  out.camera = framed(drawn.camera);
  out.frame = drawn.frame;
  out.mode = camera_mode_name(drawn.drawn != 0 ? drawn.mode : CameraMode::loading);
  out.write = door.posted();
  out.taken = out.write != 0 && door.last_answer().number == out.write;
  return true;
}

// Both writes: checked against what holds the camera, posted, and answered with the frame that
// first drew it, or `taken: false` when the frame thread has not reached it yet.
bool write_camera(protocol::Context& ctx, const CameraWrite& write, protocol::ViewCameraResult& out,
                  protocol::RpcError& error) {
  CameraDoor& door = *static_cast<CameraDoor*>(ctx.app);
  if (door.path_holds()) return refused(error, protocol::codes::k_unavailable, k_path_holds);
  if (write.kind == CameraWriteKind::teleport && !door.session()) {
    return refused(error, protocol::codes::k_unavailable,
                   write_refusal(WriteOutcome::refused_no_walker));
  }
  const u64 number = door.post(write);
  out.write = number;
  CameraAnswer answer;
  if (door.wait_answer(number, k_answer_wait_ms, answer) && answer.number == number) {
    if (answer.outcome != WriteOutcome::applied) {
      // A write something newer took the place of is no refusal of this host's (W354).
      const i32 code = answer.outcome == WriteOutcome::refused_replaced
                           ? protocol::codes::k_superseded
                           : protocol::codes::k_unavailable;
      return refused(error, code, write_refusal_at(answer.outcome, write.position));
    }
    out.camera = framed(answer.camera);
    out.frame = answer.frame;
    out.taken = true;
    const CameraDrawn drawn = door.drawn();
    out.mode = camera_mode_name(drawn.mode);
    return true;
  }
  door.withdraw(number);  // the handlers post one at a time: `number` is still the last posted
  const CameraDrawn drawn = door.drawn();
  out.camera = framed(drawn.camera);
  out.frame = drawn.frame;
  out.mode = camera_mode_name(drawn.drawn != 0 ? drawn.mode : CameraMode::loading);
  out.taken = false;
  return true;
}

bool check_angles(f32 yaw_deg, f32 pitch_deg, protocol::RpcError& error) {
  if (!std::isfinite(yaw_deg) || !std::isfinite(pitch_deg)) {
    return refused(error, protocol::codes::k_invalid_argument,
                   "yaw_deg and pitch_deg must be finite numbers");
  }
  return true;
}

// A write's position is optional in the schema only so that its absence can be told from the
// origin: a request that leaves it out (a client that meant to turn the camera, or misspelt the
// field) is refused by name rather than moving the eye to cell zero (roadmap T319).
constexpr const char* k_no_position =
    "position is missing: a camera write names where the eye stands (camera.get answers where it "
    "is now)";

bool camera_set(protocol::Context& ctx, const protocol::ViewCameraSetParams& p,
                protocol::ViewCameraResult& out, protocol::RpcError& error) {
  if (!p.position.has_value()) {
    return refused(error, protocol::codes::k_invalid_argument, k_no_position);
  }
  const WorldPos position = *p.position;
  if (!finite(position) || (p.target.has_value() && !finite(*p.target))) {
    return refused(error, protocol::codes::k_invalid_argument,
                   "position and target must be finite world positions");
  }
  if (p.target.has_value() && *p.target == position) {
    return refused(error, protocol::codes::k_invalid_argument,
                   "target is the position itself: the camera would look nowhere");
  }
  if (!check_angles(p.yaw_deg, p.pitch_deg, error)) return false;
  if (!(p.fov_deg == 0.0f || (p.fov_deg > 1.0f && p.fov_deg < 179.0f))) {
    return refused(error, protocol::codes::k_invalid_argument,
                   "fov_deg must be 0 (kept) or within (1, 179)");
  }
  if (!(p.znear >= 0.0f) || !std::isfinite(p.znear)) {
    return refused(error, protocol::codes::k_invalid_argument,
                   "znear must be 0 (kept) or a positive number of metres");
  }
  CameraWrite write;
  write.kind = CameraWriteKind::set;
  write.position = position;
  write.has_target = p.target.has_value() ? 1u : 0u;
  if (p.target.has_value()) write.target = *p.target;
  write.yaw = radians(p.yaw_deg);
  write.pitch = radians(p.pitch_deg);
  write.fov_y = p.fov_deg > 0.0f ? radians(p.fov_deg) : 0.0f;
  write.znear = p.znear;
  return write_camera(ctx, write, out, error);
}

bool camera_teleport(protocol::Context& ctx, const protocol::ViewCameraTeleportParams& p,
                     protocol::ViewCameraResult& out, protocol::RpcError& error) {
  if (!p.position.has_value()) {
    return refused(error, protocol::codes::k_invalid_argument, k_no_position);
  }
  if (!finite(*p.position)) {
    return refused(error, protocol::codes::k_invalid_argument,
                   "position must be a finite world position");
  }
  if (!check_angles(p.yaw_deg, p.pitch_deg, error)) return false;
  CameraWrite write;
  write.kind = CameraWriteKind::teleport;
  write.position = *p.position;
  write.yaw = radians(p.yaw_deg);
  write.pitch = radians(p.pitch_deg);
  return write_camera(ctx, write, out, error);
}

}  // namespace

const char* camera_mode_name(CameraMode mode) noexcept {
  switch (mode) {
    case CameraMode::loading: return "loading";
    case CameraMode::still: return "still";
    case CameraMode::orbit: return "orbit";
    case CameraMode::path: return "path";
    case CameraMode::fly: return "fly";
    case CameraMode::walk: return "walk";
  }
  return "loading";
}

const char* write_refusal(WriteOutcome outcome) noexcept {
  switch (outcome) {
    case WriteOutcome::applied: return "";
    case WriteOutcome::refused_walking:
      return "the session walks: camera.set would lift the body off its ground; press walk to "
             "fly, or send camera.teleport";
    case WriteOutcome::refused_flying:
      return "the session flies: camera.teleport sets a walker on its ground; press walk to walk, "
             "or send camera.set";
    case WriteOutcome::refused_no_walker:
      return "this run has no walker (it is not a live --interactive session): camera.teleport "
             "sets a walker on its ground; send camera.set";
    case WriteOutcome::refused_over_nothing:
      return "nothing is under that place to stand on (a scene with no terrain has ground only "
             "where its meshes and props collide): the walker stands where it stood";
    case WriteOutcome::refused_replaced:
      return "the game asked for a teleport of its own after this write and before it landed, and "
             "the last one asked for stands: the camera did not go where this write sent it; send "
             "it again";
  }
  return "";
}

std::string write_refusal_at(WriteOutcome outcome, const WorldPos& position) {
  if (outcome != WriteOutcome::refused_over_nothing) return write_refusal(outcome);
  char place[160];
  std::snprintf(place, sizeof(place), "camera.teleport to (%.3f, %.3f, %.3f) refused: ", position.x,
                position.y, position.z);
  return std::string(place) + write_refusal(outcome);
}

// ---- the door -------------------------------------------------------------------------------

u64 CameraDoor::post(CameraWrite write) noexcept {
  write.number = posted_.load(std::memory_order_relaxed) + 1;
  slot_.write(write);
  posted_.store(write.number, std::memory_order_release);
  return write.number;
}

bool CameraDoor::wait_answer(u64 number, i64 wait_ms, CameraAnswer& out) const {
  const i64 deadline = time::monotonic_ns() + wait_ms * 1000000;
  for (;;) {
    CameraAnswer answer;
    if (answer_.read(answer) && answer.number >= number) {
      out = answer;
      return true;
    }
    if (time::monotonic_ns() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

CameraDrawn CameraDoor::drawn() const noexcept {
  CameraDrawn out;
  // A read that met the frame thread's write is read again: the write is a few stores long.
  for (u32 i = 0; i < 1000 && !drawn_.read(out); ++i)
    std::this_thread::yield();
  return out;
}

CameraAnswer CameraDoor::last_answer() const noexcept {
  CameraAnswer out;
  out.number = 0;
  for (u32 i = 0; i < 1000 && !answer_.read(out); ++i)
    std::this_thread::yield();
  return out;
}

bool CameraDoor::take(CameraWrite& out) noexcept {
  if (posted_.load(std::memory_order_acquire) == taken_) return false;
  CameraWrite write;
  if (!slot_.read(write) || write.number == taken_) return false;  // met a post: the next frame's
  taken_ = write.number;
  out = write;
  return true;
}

CameraDoor* active_camera_door() noexcept { return g_door; }

// ---- the frame's half -----------------------------------------------------------------------

renderer::Camera written_camera(const CameraWrite& write,
                                const renderer::Camera& current) noexcept {
  const f32 fov = write.fov_y > 0.0f ? write.fov_y : current.fov_y;
  const f32 znear = write.znear > 0.0f ? write.znear : current.znear;
  renderer::Camera out;
  if (write.has_target != 0) {
    out.position = write.position;
    out.target = write.target;
    out.fov_y = fov;
    out.znear = znear;
    return out;
  }
  FlyState state;
  state.position = write.position;
  state.yaw = write.yaw;
  const f32 limit = FlyParams{}.pitch_limit;
  state.pitch = write.pitch < -limit ? -limit : (write.pitch > limit ? limit : write.pitch);
  state.look_yaw = write.yaw;
  return fly_view(state, fov, znear);
}

FramedAngles framed_angles(const renderer::Camera& camera) noexcept {
  FramedAngles out;
  out.fov_deg = exact_degrees(camera.fov_y);
  f64 yaw = 0.0;
  f64 pitch = 0.0;
  look_angles(camera.position, camera.target, yaw, pitch);
  const f64 to_deg = 180.0 / 3.14159265358979323846;
  out.yaw_deg = static_cast<f32>(yaw * to_deg);
  out.pitch_deg = static_cast<f32>(pitch * to_deg);
  return out;
}

void DoorFrame::before_ticks(FlySession& session) {
  CameraWrite write;
  if (door_ == nullptr || !door_->take(write)) return;
  const bool walking = session.walking();
  if (write.kind == CameraWriteKind::set && walking) {
    door_->answer(CameraAnswer{write.number, WriteOutcome::refused_walking, 0, {}});
    return;
  }
  if (write.kind == CameraWriteKind::teleport && !walking) {
    door_->answer(CameraAnswer{write.number, WriteOutcome::refused_flying, 0, {}});
    return;
  }
  f32 yaw = write.yaw;
  f32 pitch = write.pitch;
  if (write.has_target != 0) {
    f64 y = 0.0;
    f64 p = 0.0;
    look_angles(write.position, write.target, y, p);
    yaw = static_cast<f32>(y);
    pitch = static_cast<f32>(p);
  }
  if (write.kind == CameraWriteKind::set) session.set_lens(write.fov_y, write.znear);
  session_ = &session;
  session.watch_teleport(session.request_teleport(write.position, yaw, pitch));
  pending_ = true;
  pending_number_ = write.number;
  withdrawable_ = door_->withdrawn() != write.number;
}

void DoorFrame::before_camera(const renderer::Camera& current) {
  CameraWrite write;
  if (door_ == nullptr || !door_->take(write)) return;
  if (write.kind == CameraWriteKind::teleport) {
    door_->answer(CameraAnswer{write.number, WriteOutcome::refused_no_walker, 0, {}});
    return;
  }
  still_ = written_camera(write, current);
  holds_ = true;
  pending_ = true;
  pending_number_ = write.number;
  withdrawable_ = false;  // answered by the frame that draws it, this one
  session_ = nullptr;
}

bool DoorFrame::await_first(const renderer::Camera& current, std::string& error) {
  if (door_ == nullptr || door_->path_holds()) return true;
  const i64 deadline = time::monotonic_ns() + k_first_set_wait_ms * 1000000;
  for (;;) {
    before_camera(current);
    if (holds_) return true;
    if (time::monotonic_ns() >= deadline) {
      error =
          "--listen: no camera.set came within a minute; an offscreen run with no camera path "
          "draws its frames from the first set";
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void DoorFrame::drawn(const renderer::Camera& camera, u64 frame, CameraMode mode) {
  if (door_ == nullptr) return;
  door_->publish(camera, frame, mode);
  // A write taken and then withdrawn is never answered: its handler has said `taken: false` (W310).
  if (pending_ && withdrawable_ && door_->withdrawn() == pending_number_) pending_ = false;
  if (!pending_) return;
  // A set with no session draws at once. A session's write is answered by the end of the teleport
  // it asked for and of no other (W354): a game's teleports in the same ticks end for themselves.
  WriteOutcome outcome = WriteOutcome::applied;
  if (session_ != nullptr) {
    switch (session_->watched_teleport_end()) {
      case FlySession::TeleportEnd::waiting: return;
      case FlySession::TeleportEnd::landed: break;
      case FlySession::TeleportEnd::refused: outcome = WriteOutcome::refused_over_nothing; break;
      case FlySession::TeleportEnd::replaced: outcome = WriteOutcome::refused_replaced; break;
    }
  }
  door_->answer(CameraAnswer{pending_number_, outcome, frame, camera});
  pending_ = false;
}

// ---- the listener ---------------------------------------------------------------------------

CameraListener::CameraListener() = default;

CameraListener::~CameraListener() {
  if (g_door == &door_) g_door = nullptr;
  if (listener_) listener_->stop();
}

u16 CameraListener::port() const noexcept { return listener_ ? listener_->port() : u16{0}; }

int listen_flags_refused(const Options& options) {
  if (options.listen.empty()) {
    if (options.roles.empty()) return 0;
    std::fprintf(stderr,
                 "engine-view: --roles checks the writes of --listen's clients; give --listen\n");
    return 2;
  }
  if (!options.record_input.empty() || !options.replay_input.empty()) {
    std::fprintf(stderr,
                 "engine-view: --listen and %s refuse each other: a replay is bit for bit, and a "
                 "recording holds nothing of a camera written from outside, so its replay would "
                 "fly elsewhere\n",
                 options.record_input.empty() ? "--replay-input" : "--record-input");
    return 2;
  }
  if (options.reference != 0 || options.verify_occlusion) {
    std::fprintf(stderr,
                 "engine-view: --listen and %s refuse each other: that run's frames take no "
                 "camera from outside, so every write would wait untaken\n",
                 options.reference != 0 ? "--reference" : "--verify-occlusion");
    return 2;
  }
  return 0;
}

std::string listen_announcement(u16 port, std::string_view token) {
  JsonValue line = JsonValue::object();
  line.set("listen", "ws://127.0.0.1:" + std::to_string(port) + "/");
  line.set("token", std::string(token));
  JsonWriteOptions compact;
  compact.pretty = false;  // one line: the first line of stdout, which a client reads as one
  return write_json(line, compact);
}

int CameraListener::start(const Options& options) {
  if (const int refused = listen_flags_refused(options); refused != 0) return refused;
  if (options.listen.empty()) return 0;
  door_.configure(!options.camera_path.empty(), options.interactive);
  policy_ = std::make_unique<protocol::Policy>();
  if (!options.roles.empty()) {
    std::string text;
    if (const io::Status s = io::read_file(options.roles, text); s != io::Status::Ok) {
      std::fprintf(stderr, "engine-view: cannot read roles file '%s': %s\n", options.roles.c_str(),
                   io::status_name(s));
      return 2;
    }
    std::string error;
    if (!policy_->load_roles(options.roles, text, error)) {
      std::fprintf(stderr, "engine-view: %s\n", error.c_str());
      return 2;
    }
  }
  protocol::Context context;
  context.app = &door_;
  context.policy = policy_->roles_loaded() ? policy_.get() : nullptr;
  dispatcher_ = std::make_unique<protocol::Dispatcher>(context);
  add_camera_methods(*dispatcher_);
  listener_ = std::make_unique<protocol::Listener>(*dispatcher_, lock_);
  std::string error;
  if (!listener_->start(options.listen_port, std::string(), std::string(), error)) {
    std::fprintf(stderr, "engine-view: --listen: %s\n", error.c_str());
    return 1;
  }
  // The first line on stdout, before anything is served, so a client can be started from it.
  const std::string line = listen_announcement(listener_->port(), listener_->token());
  std::fwrite(line.data(), 1, line.size(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
  g_door = &door_;
  return 0;
}

void add_camera_methods(protocol::Dispatcher& dispatcher) {
  dispatcher.add(
      protocol::read_only(protocol::method_no_params<protocol::ViewCameraResult, &camera_get>(
          "camera.get", "The camera engine-view's last frame drew, and what holds it")));
  dispatcher.add(
      protocol::method<protocol::ViewCameraSetParams, protocol::ViewCameraResult, &camera_set>(
          "camera.set",
          "Place engine-view's camera: a world position, and a target or the fly convention's "
          "yaw and pitch; taken at a frame's boundary"));
  dispatcher.add(protocol::method<protocol::ViewCameraTeleportParams, protocol::ViewCameraResult,
                                  &camera_teleport>(
      "camera.teleport",
      "Set a walking session's body on the ground under a world position, looking as given"));
}

}  // namespace engine::view
