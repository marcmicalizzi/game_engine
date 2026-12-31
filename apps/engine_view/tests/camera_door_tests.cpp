// A camera from outside with no GPU and no socket (camera_door.h; docs/subsystems/apps.md,
// "--listen: a camera from outside"; roadmap T241): the one-slot mailbox and the order its writes
// are taken in, the frame's half in a run with no session and in a live session that flies, the
// three methods through a dispatcher (the role gate, the refusals, a write nobody takes), and that
// no `--listen` makes no listener. No case here has a second thread: the frame's side is called
// by the case itself, so what is taken, and when, is the case's own order.
#include "../camera_door.h"
#include "../flags.h"
#include "../fly_camera.h"

#include <core/json/json.h>
#include <core/math/math.h>
#include <domain/protocol/policy.h>
#include <domain/protocol/rpc.h>

#include <doctest/doctest.h>

#include <string>

using namespace engine;

namespace {

view::CameraWrite set_at(WorldPos position, f32 yaw_deg, f32 pitch_deg) {
  view::CameraWrite w;
  w.kind = view::CameraWriteKind::set;
  w.position = position;
  w.yaw = radians(yaw_deg);
  w.pitch = radians(pitch_deg);
  return w;
}

JsonValue call(protocol::Dispatcher& d, std::string_view method, std::string_view params) {
  const std::string text = std::string(R"({"jsonrpc":"2.0","id":1,"method":")") +
                           std::string(method) + R"(","params":)" + std::string(params) + "}";
  JsonValue out;
  REQUIRE(parse_json(d.dispatch_text(text), out).ok);
  return out;
}

// Two roles: one may place the camera, the other names no write.
constexpr const char* k_roles =
    R"({"default_role":"","roles":[)"
    R"({"name":"camera","doc":"","methods":["camera.*"],"layers":[],"tiles":[],"object_types":[]},)"
    R"({"name":"viewer","doc":"","methods":[],"layers":[],"tiles":[],"object_types":[]}]})";

i64 code_of(const JsonValue& response) {
  const JsonValue* e = response.find("error");
  return e != nullptr ? e->find("code")->as_int() : 0;
}

}  // namespace

TEST_CASE("camera door: a write is taken once, and the last of two posted stands") {
  view::CameraDoor door;
  view::CameraWrite taken;
  CHECK_FALSE(door.take(taken));  // nothing posted
  CHECK(door.post(set_at(WorldPos{1.0, 2.0, 3.0}, 0.0f, 0.0f)) == 1u);
  CHECK(door.post(set_at(WorldPos{4.0, 5.0, 6.0}, 90.0f, 0.0f)) == 2u);
  REQUIRE(door.take(taken));
  CHECK(taken.number == 2u);
  CHECK(taken.position == WorldPos{4.0, 5.0, 6.0});
  CHECK_FALSE(door.take(taken));  // taken once
  CHECK(door.posted() == 2u);
}

TEST_CASE(
    "camera door: a set by angles is fly_view's camera, and one by a target is that point's") {
  renderer::Camera current;
  current.fov_y = radians(40.0f);
  current.znear = 0.25f;
  // Angles: the interactive camera's own function, the lens kept where the write gives 0.
  const view::CameraWrite by_angles = set_at(WorldPos{-419055.125, 90.0, -66781.5}, 30.0f, -10.0f);
  view::FlyState state;
  state.position = by_angles.position;
  state.yaw = by_angles.yaw;
  state.look_yaw = by_angles.yaw;
  state.pitch = by_angles.pitch;
  const renderer::Camera expected = view::fly_view(state, current.fov_y, current.znear);
  const renderer::Camera got = view::written_camera(by_angles, current);
  CHECK(got.position == expected.position);
  CHECK(got.target == expected.target);
  CHECK(got.fov_y == current.fov_y);
  CHECK(got.znear == current.znear);
  // A pitch past the pole is held where the fly camera holds it.
  view::CameraWrite steep = set_at(WorldPos{0.0, 0.0, 0.0}, 0.0f, 95.0f);
  state = view::FlyState{};
  state.pitch = view::FlyParams{}.pitch_limit;
  CHECK(view::written_camera(steep, current).target ==
        view::fly_view(state, current.fov_y, current.znear).target);
  // A target: the two world positions as given, the lens as asked.
  view::CameraWrite by_target = set_at(WorldPos{10.0, 2.0, 10.0}, 0.0f, 0.0f);
  by_target.has_target = 1;
  by_target.target = WorldPos{0.0, 1.0, 0.0};
  by_target.fov_y = radians(70.0f);
  by_target.znear = 0.1f;
  const renderer::Camera aimed = view::written_camera(by_target, current);
  CHECK(aimed.position == by_target.position);
  CHECK(aimed.target == by_target.target);
  CHECK(aimed.fov_y == radians(70.0f));
  CHECK(aimed.znear == 0.1f);
  // A32's shape gives the angles back: the fov's float whose radians are the camera's own.
  const view::FramedAngles angles = view::framed_angles(got);
  CHECK(radians(angles.fov_deg) == current.fov_y);
  CHECK(angles.yaw_deg == doctest::Approx(30.0).epsilon(1e-4));
  CHECK(angles.pitch_deg == doctest::Approx(-10.0).epsilon(1e-4));
}

TEST_CASE("camera door: a run with no session holds a set from its frame and refuses a teleport") {
  view::CameraDoor door;
  view::DoorFrame frame(&door);
  renderer::Camera orbit;
  orbit.position = WorldPos{0.0, 5.0, 20.0};
  frame.before_camera(orbit);  // nothing posted: the orbit goes on
  CHECK_FALSE(frame.holds());
  frame.drawn(orbit, 0, view::CameraMode::orbit);
  CHECK(door.drawn().mode == view::CameraMode::orbit);
  CHECK(door.last_answer().number == 0u);

  const u64 n = door.post(set_at(WorldPos{3.0, 4.0, 5.0}, 45.0f, 0.0f));
  frame.before_camera(orbit);
  REQUIRE(frame.holds());
  CHECK(frame.still().position == WorldPos{3.0, 4.0, 5.0});
  frame.drawn(frame.still(), 1, view::CameraMode::still);
  const view::CameraAnswer answer = door.last_answer();
  CHECK(answer.number == n);
  CHECK(answer.outcome == view::WriteOutcome::applied);
  CHECK(answer.frame == 1u);
  CHECK(answer.camera.position == WorldPos{3.0, 4.0, 5.0});
  CHECK(door.drawn().frame == 1u);

  view::CameraWrite teleport = set_at(WorldPos{9.0, 0.0, 9.0}, 0.0f, 0.0f);
  teleport.kind = view::CameraWriteKind::teleport;
  const u64 t = door.post(teleport);
  frame.before_camera(frame.still());
  CHECK(door.last_answer().number == t);
  CHECK(door.last_answer().outcome == view::WriteOutcome::refused_no_walker);
  CHECK(frame.still().position == WorldPos{3.0, 4.0, 5.0});  // the set still holds
}

TEST_CASE("camera door: a live session that flies takes a set at its next tick") {
  view::SessionHeader header;
  const input::ActionMap map = view::default_fly_map();  // outlives the session
  view::FlySession session;
  std::string error;
  REQUIRE_MESSAGE(session.start(map, header, &error), error);
  view::CameraDoor door;
  view::DoorFrame frame(&door);

  view::CameraWrite write = set_at(WorldPos{-1000.5, 12.0, 250.25}, -60.0f, 5.0f);
  write.fov_y = radians(35.0f);
  const u64 n = door.post(write);
  frame.before_ticks(session);
  // Not drawn until a tick has landed it: no answer yet.
  frame.drawn(session.camera(), 0, view::CameraMode::fly);
  CHECK(door.last_answer().number == 0u);
  (void)session.run({}, 0, SimTick{1});
  CHECK(session.state().position == write.position);
  CHECK(session.state().yaw == write.yaw);
  CHECK(session.state().pitch == write.pitch);
  CHECK(session.camera().fov_y == radians(35.0f));
  // The frame cuts to the new place: the interpolated camera is the tick's at any fraction.
  CHECK(session.camera_at(0.5f).position == write.position);
  frame.drawn(session.camera(), 4, view::CameraMode::fly);
  CHECK(door.last_answer().number == n);
  CHECK(door.last_answer().outcome == view::WriteOutcome::applied);
  CHECK(door.last_answer().frame == 4u);

  // A teleport is the walker's: refused while the session flies, and nothing moves.
  view::CameraWrite teleport = set_at(WorldPos{0.0, 0.0, 0.0}, 0.0f, 0.0f);
  teleport.kind = view::CameraWriteKind::teleport;
  const u64 t = door.post(teleport);
  frame.before_ticks(session);
  (void)session.run({}, 0, SimTick{2});
  CHECK(door.last_answer().number == t);
  CHECK(door.last_answer().outcome == view::WriteOutcome::refused_flying);
  CHECK(session.state().position == write.position);
}

TEST_CASE("camera door: a write taken and then withdrawn is never answered by a later teleport") {
  view::SessionHeader header;
  const input::ActionMap map = view::default_fly_map();  // outlives the session
  view::FlySession session;
  std::string error;
  REQUIRE_MESSAGE(session.start(map, header, &error), error);
  view::CameraDoor door;
  view::DoorFrame frame(&door);

  // Taken, then its handler's wait runs out: its handler has said `taken: false`, so nothing
  // answers it afterwards, not even its own landing, and camera.get's last answer stays at none
  // (W310).
  const u64 n = door.post(set_at(WorldPos{4.0, 3.0, 2.0}, 10.0f, 0.0f));
  frame.before_ticks(session);
  door.withdraw(n);
  (void)session.run({}, 0, SimTick{1});
  frame.drawn(session.camera(), 1, view::CameraMode::fly);
  CHECK(session.teleports() == 1u);
  CHECK(door.last_answer().number == 0u);
  frame.drawn(session.camera(), 2, view::CameraMode::fly);
  CHECK(door.last_answer().number == 0u);

  // A write whose wait ran out before the frame took it (a run still loading) stays posted and is
  // answered when its tick lands it, as before.
  const u64 m = door.post(set_at(WorldPos{-4.0, 3.0, 2.0}, 20.0f, 0.0f));
  door.withdraw(m);
  frame.before_ticks(session);
  (void)session.run({}, 0, SimTick{2});
  frame.drawn(session.camera(), 3, view::CameraMode::fly);
  CHECK(door.last_answer().number == m);
  CHECK(door.last_answer().outcome == view::WriteOutcome::applied);
  CHECK(door.last_answer().frame == 3u);
}

namespace {

// A game's one teleport, asked from the tick observer as game_runner.h's `walker_teleport` is.
struct GameAsks {
  view::FlySession* session = nullptr;
  u64 tick = 0;
  WorldPos to{};
};
void ask_once(void* user, const view::FlySession& session, const input::InputState&) {
  const GameAsks& asks = *static_cast<const GameAsks*>(user);
  if (session.tick().value == asks.tick) asks.session->request_teleport(asks.to, 0.0f, 0.0f);
}

}  // namespace

TEST_CASE("camera door: a game's teleport in the ticks of a set's frame answers nothing for it") {
  // W354. Flying, every teleport lands at the tick that takes it, so the two orders are the game's
  // request in the set's own tick, which replaces it, and in a later tick of the same frame.
  view::SessionHeader header;
  const input::ActionMap map = view::default_fly_map();  // outlives the session
  view::FlySession session;
  GameAsks asks;
  asks.session = &session;
  asks.to = WorldPos{100.0, 50.0, -100.0};
  session.set_tick_observer(&ask_once, &asks);
  std::string error;
  REQUIRE_MESSAGE(session.start(map, header, &error), error);
  view::CameraDoor door;
  view::DoorFrame frame(&door);

  // The same tick: the last request of a tick stands, so the camera is where the game sent it and
  // the set is refused by name. Until W354 the game's landing answered the set `applied`, since
  // the session's count of teleports had moved.
  asks.tick = 1;
  const u64 n = door.post(set_at(WorldPos{4.0, 3.0, 2.0}, 10.0f, 0.0f));
  frame.before_ticks(session);
  (void)session.run({}, 0, SimTick{1});
  frame.drawn(session.camera(), 1, view::CameraMode::fly);
  CHECK(session.state().position == asks.to);
  CHECK(session.teleports() == 1u);
  CHECK(door.last_answer().number == n);
  CHECK(door.last_answer().outcome == view::WriteOutcome::refused_replaced);
  const std::string said =
      view::write_refusal_at(view::WriteOutcome::refused_replaced, WorldPos{4.0, 3.0, 2.0});
  CHECK(said.find("the last one asked for stands") != std::string::npos);

  // A later tick of the frame: the set landed at tick 2 and is answered so, and the game moved the
  // camera on at tick 3, which is the camera that frame drew.
  asks.tick = 3;
  const u64 m = door.post(set_at(WorldPos{-4.0, 3.0, 2.0}, 20.0f, 0.0f));
  frame.before_ticks(session);
  (void)session.run({}, 0, SimTick{2});
  CHECK(session.state().position == WorldPos{-4.0, 3.0, 2.0});
  (void)session.run({}, 0, SimTick{3});
  frame.drawn(session.camera(), 2, view::CameraMode::fly);
  CHECK(session.state().position == asks.to);
  CHECK(session.teleports() == 3u);
  CHECK(door.last_answer().number == m);
  CHECK(door.last_answer().outcome == view::WriteOutcome::applied);
  CHECK(door.last_answer().frame == 2u);
}

TEST_CASE("camera door: the methods through a dispatcher, their gates and their refusals") {
  view::CameraDoor door;
  protocol::Policy policy;
  std::string error;
  // One role may place the camera; the other names no write.
  REQUIRE_MESSAGE(policy.load_roles("roles.json", k_roles, error), error);
  protocol::Context context;
  context.app = &door;
  context.policy = &policy;
  protocol::Dispatcher d(context);
  view::add_camera_methods(d);
  REQUIRE(d.find("camera.get") != nullptr);
  CHECK(d.find("camera.get")->read_only);
  CHECK_FALSE(d.find("camera.set")->read_only);
  CHECK_FALSE(d.find("camera.teleport")->read_only);

  // Before any frame: loading, nothing written.
  JsonValue got = call(d, "camera.get", R"({})");
  REQUIRE(code_of(got) == 0);
  CHECK(got.find("result")->find("mode")->as_string() == "loading");
  CHECK(got.find("result")->find("write")->as_int() == 0);

  // The role gate: a role whose methods do not name the write is refused, 1008.
  const char* viewer =
      R"({"position":[1,2,3],"attribution":{"actor":"t","role":"viewer","task":"","rationale":""}})";
  CHECK(code_of(call(d, "camera.set", viewer)) == protocol::codes::k_forbidden);
  CHECK(code_of(call(d, "camera.get", viewer)) == 0);  // a read passes any role
  CHECK(door.posted() == 0u);

  // What is not a camera is refused before it is posted.
  CHECK(code_of(call(d, "camera.set", R"({"position":[0,0,0],"fov_deg":200})")) ==
        protocol::codes::k_invalid_argument);
  CHECK(code_of(call(d, "camera.set", R"({"position":[0,0,0],"target":[0,0,0]})")) ==
        protocol::codes::k_invalid_argument);
  CHECK(code_of(call(d, "camera.set", R"({"position":[1,2]})")) ==
        protocol::codes::k_invalid_params);
  // A write that names no position (a turn, a null) is refused by the field's name, not read as
  // the world's origin (roadmap T319); a misspelt name is an unknown field, refused as params.
  for (const char* method : {"camera.set", "camera.teleport"}) {
    for (const char* params : {R"({"yaw_deg":30})", R"({"position":null,"yaw_deg":30})"}) {
      const JsonValue no_position = call(d, method, params);
      CHECK_MESSAGE(code_of(no_position) == protocol::codes::k_invalid_argument,
                    std::string(method) << " " << std::string(params) << ": "
                                        << write_json(no_position));
      const JsonValue* e = no_position.find("error");
      REQUIRE(e != nullptr);
      CHECK(e->find("message")->as_string().starts_with("position is missing"));
    }
    CHECK(code_of(call(d, method, R"({"posiiton":[1,2,3],"yaw_deg":30})")) ==
          protocol::codes::k_invalid_params);
  }
  CHECK(door.posted() == 0u);

  // A run with no session has no walker to teleport.
  CHECK(code_of(call(d, "camera.teleport", R"({"position":[0,0,0]})")) ==
        protocol::codes::k_unavailable);

  // A set the role may make, with no frame thread to take it: posted, answered untaken after the
  // wait, and taken at the next boundary by whoever reads the door.
  const char* camera_role =
      R"({"position":[1,2,3],"yaw_deg":90,"attribution":{"actor":"t","role":"camera","task":"","rationale":""}})";
  got = call(d, "camera.set", camera_role);
  REQUIRE(code_of(got) == 0);
  CHECK(got.find("result")->find("write")->as_int() == 1);
  CHECK_FALSE(got.find("result")->find("taken")->as_bool());
  CHECK(door.withdrawn() == 1u);  // its wait ran out: withdrawn, still posted (W310)
  view::CameraWrite taken;
  REQUIRE(door.take(taken));
  CHECK(taken.position == WorldPos{1.0, 2.0, 3.0});
  CHECK(taken.yaw == radians(90.0f));

  // How a refusal reaches the client: a write something newer replaced is 1012 Superseded, any
  // other refusal of the frame's 1006 (W354). The answer is left before the write is posted, under
  // the number it will get, so the handler finds it at its first look and no second thread is
  // needed.
  view::CameraAnswer refusal;
  refusal.number = door.posted() + 1u;
  refusal.outcome = view::WriteOutcome::refused_replaced;
  door.answer(refusal);
  CHECK(code_of(call(d, "camera.set", camera_role)) == protocol::codes::k_superseded);
  CHECK(protocol::codes::k_superseded == 1012);
  refusal.number = door.posted() + 1u;
  refusal.outcome = view::WriteOutcome::refused_walking;
  door.answer(refusal);
  CHECK(code_of(call(d, "camera.set", camera_role)) == protocol::codes::k_unavailable);
  CHECK(door.posted() == 3u);

  // A camera path holds the camera: both writes refused, 1006, and nothing posted.
  door.configure(true, true);
  CHECK(code_of(call(d, "camera.set", R"({"position":[0,0,1]})")) ==
        protocol::codes::k_unavailable);
  CHECK(code_of(call(d, "camera.teleport", R"({"position":[0,0,1]})")) ==
        protocol::codes::k_unavailable);
  CHECK(door.posted() == 3u);
}

TEST_CASE("camera door: no --listen makes no listener, and --listen refuses what it must") {
  {
    view::Options options;
    view::CameraListener listener;
    CHECK(listener.start(options) == 0);
    CHECK(listener.port() == 0);  // no socket was made
    CHECK(view::active_camera_door() == nullptr);
  }
  {
    view::Options options;
    options.roles = "roles.json";  // checks the writes of a listener there is not
    view::CameraListener listener;
    CHECK(listener.start(options) == 2);
    CHECK(listener.port() == 0);
  }
  {
    view::Options options;
    options.listen = "127.0.0.1:0";
    options.replay_input = "session.jsonl";  // a replay is bit for bit
    view::CameraListener listener;
    CHECK(listener.start(options) == 2);
    CHECK(listener.port() == 0);
    options.replay_input.clear();
    options.record_input = "session.jsonl";  // a recording would hold nothing of a write
    CHECK(listener.start(options) == 2);
    CHECK(listener.port() == 0);
    // Runs whose frame loops never read the door: every write would wait untaken.
    options.record_input.clear();
    options.reference = 64;
    CHECK(listener.start(options) == 2);
    CHECK(listener.port() == 0);
    options.reference = 0;
    options.verify_occlusion = true;
    CHECK(listener.start(options) == 2);
    CHECK(listener.port() == 0);
  }
}

TEST_CASE("camera door: the listener's line names the address and the token, and no shell") {
  const std::string line = view::listen_announcement(52341, "KmEe61mXoflJh8qj_-Jf2g");
  CHECK(line.find('\n') == std::string::npos);  // one line
  JsonValue parsed;
  REQUIRE_MESSAGE(parse_json(line, parsed).ok, line);
  REQUIRE(parsed.find("listen") != nullptr);
  CHECK(parsed.find("listen")->as_string() == "ws://127.0.0.1:52341/");
  REQUIRE(parsed.find("token") != nullptr);
  CHECK(parsed.find("token")->as_string() == "KmEe61mXoflJh8qj_-Jf2g");
  // engine-view serves no shell page, so it prints no shell address and makes no ticket.
  CHECK(parsed.find("shell") == nullptr);
  CHECK(parsed.find("session") == nullptr);
}
