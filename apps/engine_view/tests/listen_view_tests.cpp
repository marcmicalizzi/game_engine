// A camera from outside, end to end (docs/subsystems/apps.md, "--listen: a camera from outside";
// roadmap T241): engine-view offscreen with `--listen 127.0.0.1:0`, driven through foundation/net's
// own WebSocket client. A client without the token is closed with 1008 before any method runs; a
// role whose methods do not name the write is refused 1008; a write that names no position is
// refused 1004 and moves nothing (roadmap T319); a client in a role that may places the
// camera, and the run's capture is the same bytes as a run started at that camera (a one-key
// camera path); an address that is not loopback, and a replay beside the flag, are refused before
// anything binds. Every run is `--offscreen`: no window, and no audio device.
#include <core/json/json.h>
#include <core/platform/process.h>
#include <foundation/image/decode.h>
#include <foundation/io/vfs.h>
#include <foundation/net/socket.h>
#include <foundation/net/websocket.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace engine;

namespace {

const std::string& view_exe() {
  static const std::string path = test::app_path(ENGINE_APP_PATH);
  return path;
}

// Two roles: one may place the camera, the other names no write.
constexpr const char* k_roles =
    R"({"default_role":"","roles":[)"
    R"({"name":"camera","doc":"","methods":["camera.*"],"layers":[],"tiles":[],"object_types":[]},)"
    R"({"name":"viewer","doc":"","methods":[],"layers":[],"tiles":[],"object_types":[]}]})";

// The camera both runs draw from: the procedural heightfield seen from above one corner.
constexpr const char* k_position = "[9.5,7.25,11]";
constexpr const char* k_target = "[0,0,0]";
constexpr const char* k_fov_deg = "50";
constexpr const char* k_znear = "0.1";

// The flags both runs share: a small offscreen picture, six frames, the last captured.
std::vector<std::string> shared_flags(const std::string& capture) {
  return {"--offscreen", "--audio", "off",      "--grid", "33",         "--width",   "160",
          "--height",    "120",     "--frames", "6",      "--no-vsync", "--capture", capture};
}

// A JSON-RPC request with the given params.
std::string request(u32 id, std::string_view method, const std::string& params) {
  return R"({"jsonrpc":"2.0","id":)" + std::to_string(id) + R"(,"method":")" + std::string(method) +
         R"(","params":)" + params + "}";
}

i64 error_code(const JsonValue& response) {
  const JsonValue* e = response.find("error");
  return e != nullptr ? e->find("code")->as_int() : 0;
}

JsonValue call(net::WebSocket& ws, u32 id, std::string_view method, const std::string& params) {
  REQUIRE(ws.send_text(request(id, method, params)));
  net::Message m;
  // Half an hour and more: nothing here waits for the GPU lock, but a busy machine is slow.
  REQUIRE_MESSAGE(ws.receive(m, 40 * 60 * 1000),
                  "closed " << ws.close_code() << " " << ws.close_reason());
  JsonValue out;
  REQUIRE_MESSAGE(parse_json(m.data, out).ok, m.data);
  return out;
}

std::string attributed(std::string_view role) {
  return std::string(R"("attribution":{"actor":"listen-test","role":")") + std::string(role) +
         R"(","task":"t241","rationale":"a camera from outside"})";
}

std::vector<std::pair<std::string, std::string>> token_header(std::string_view token) {
  return {{"X-Engine-Token", std::string(token)}};
}

bool read_bytes(const std::string& path, std::string& out) {
  return io::read_file(path, out) == io::Status::Ok;
}

}  // namespace

TEST_CASE("listen: --listen refuses a host that is not loopback, and a recording beside it") {
  for (const char* address : {"0.0.0.0:0", "192.168.1.10:0", "example.com:80"}) {
    std::vector<std::string_view> argv = {view_exe(), "--offscreen", "--audio",
                                          "off",      "--listen",    address};
    platform::Process p;
    std::string error;
    REQUIRE_MESSAGE(p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error,
                            /*merge_stderr=*/true),
                    error);
    p.close_stdin();
    std::string output;
    p.read_all(output);
    CHECK_MESSAGE(p.wait() == 2, output);
    CHECK(output.find("\"listen\"") == std::string::npos);  // nothing announced, nothing bound
  }
  std::vector<std::string_view> argv = {
      view_exe(), "--offscreen", "--audio",        "off",
      "--listen", "127.0.0.1:0", "--replay-input", "session.jsonl"};
  platform::Process p;
  std::string error;
  REQUIRE(p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error, true));
  p.close_stdin();
  std::string output;
  p.read_all(output);
  CHECK_MESSAGE(p.wait() == 2, output);
  CHECK(output.find("\"listen\"") == std::string::npos);
}

TEST_CASE("listen: a client sets the camera, and the capture is a run started at that camera's") {
  const test::TempDir tmp("engine_view_listen");
  REQUIRE(tmp.ok());

  // The reference: a run started at the camera, a camera path of one key.
  const std::string path = tmp.file("standing.json");
  REQUIRE(
      io::write_file(path, std::string(R"({"format":"engine.camera-path.v1","name":"standing",)") +
                               R"("description":"","fps":60,"znear":)" + k_znear +
                               R"(,"keys":[{"time":0,"position":)" + k_position + R"(,"target":)" +
                               k_target + R"(,"fov_deg":)" + k_fov_deg + "}]}") == io::Status::Ok);
  const std::string reference = tmp.file("reference.png");
  {
    std::vector<std::string> args = shared_flags(reference);
    args.insert(args.begin(), view_exe());
    args.push_back("--camera-path");
    args.push_back(path);
    std::vector<std::string_view> argv(args.begin(), args.end());
    platform::Process p;
    std::string error;
    REQUIRE(p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error, true));
    p.close_stdin();
    std::string output;
    p.read_all(output);
    const i32 code = p.wait();
    if (code == 3) {
      MESSAGE("engine-view cannot draw here: " << output);
      return;
    }
    REQUIRE_MESSAGE(code == 0, output);
  }

  // The listener's run: it waits for its first set before its first frame.
  const std::string roles = tmp.file("roles.json");
  REQUIRE(io::write_file(roles, k_roles) == io::Status::Ok);
  const std::string got = tmp.file("listened.png");
  std::vector<std::string> args = shared_flags(got);
  args.insert(args.begin(), view_exe());
  for (const char* a : {"--listen", "127.0.0.1:0", "--roles"})
    args.push_back(a);
  args.push_back(roles);
  std::vector<std::string_view> argv(args.begin(), args.end());
  platform::Process p;
  std::string error;
  REQUIRE_MESSAGE(p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error),
                  error);
  std::string line;
  REQUIRE(p.read_line(line));
  JsonValue announcement;
  REQUIRE_MESSAGE(parse_json(line, announcement).ok, line);
  const JsonValue* listen = announcement.find("listen");
  const JsonValue* token = announcement.find("token");
  REQUIRE(listen != nullptr);
  REQUIRE(token != nullptr);
  CHECK(announcement.find("shell") == nullptr);  // no shell page, so no ticket printed for one
  const std::string_view url = listen->as_string();
  REQUIRE(url.starts_with("ws://127.0.0.1:"));
  u16 port = 0;
  std::string why;
  REQUIRE_MESSAGE(net::parse_loopback_address(url.substr(5, url.size() - 6), port, why), why);

  // No token: closed with 1008 before any method runs.
  {
    net::WebSocket ws;
    REQUIRE_MESSAGE(net::websocket_connect(port, "/", {}, ws, error), error);
    net::Message m;
    CHECK_FALSE(ws.receive(m, 10000));
    CHECK(ws.close_code() == net::close_code::k_policy);
  }
  // A token that is not the run's: the same.
  {
    net::WebSocket ws;
    REQUIRE(net::websocket_connect(port, "/", token_header("AAAAAAAAAAAAAAAAAAAAAA"), ws, error));
    net::Message m;
    CHECK_FALSE(ws.receive(m, 10000));
    CHECK(ws.close_code() == net::close_code::k_policy);
  }

  net::WebSocket ws;
  REQUIRE_MESSAGE(net::websocket_connect(port, "/", token_header(token->as_string()), ws, error),
                  error);
  const std::string camera = std::string(R"("position":)") + k_position + R"(,"target":)" +
                             k_target + R"(,"fov_deg":)" + k_fov_deg + R"(,"znear":)" + k_znear;
  // A role whose methods do not name the write: refused, 1008, and nothing posted.
  const JsonValue refused =
      call(ws, 1, "camera.set", "{" + camera + "," + attributed("viewer") + "}");
  CHECK(error_code(refused) == 1008);
  // A read passes any role.
  const JsonValue before = call(ws, 2, "camera.get", "{" + attributed("viewer") + "}");
  REQUIRE(error_code(before) == 0);
  CHECK(before.find("result")->find("write")->as_int() == 0);
  // A write that names no position, from the role that may write: refused 1004 by the field's
  // name, and nothing posted, so the camera has not moved and the run still waits (roadmap T319).
  const JsonValue turn =
      call(ws, 3, "camera.set", R"({"yaw_deg":90,"pitch_deg":-10,)" + attributed("camera") + "}");
  CHECK_MESSAGE(error_code(turn) == 1004, write_json(turn));
  CHECK(write_json(turn).find("position is missing") != std::string::npos);
  const JsonValue unmoved = call(ws, 4, "camera.get", "{" + attributed("camera") + "}");
  REQUIRE(error_code(unmoved) == 0);
  CHECK(unmoved.find("result")->find("write")->as_int() == 0);
  CHECK(unmoved.find("result")->find("mode")->as_string() == "loading");
  // The role that may: posted, and taken at the run's first frame (now or after the answer).
  const JsonValue set = call(ws, 5, "camera.set", "{" + camera + "," + attributed("camera") + "}");
  REQUIRE_MESSAGE(error_code(set) == 0, write_json(set));
  CHECK(set.find("result")->find("write")->as_int() == 1);
  const std::string when = set.find("result")->find("taken")->as_bool() ? "" : "not yet ";
  MESSAGE("the set was " << when << "taken when it was answered");
  ws.close(1000, "done");

  std::string rest;
  p.read_all(rest);
  const i32 code = p.wait();
  REQUIRE_MESSAGE(code == 0, rest);

  // The same bytes: the same camera, the same frames from 0, the same history (apps.md).
  std::string a;
  std::string b;
  REQUIRE(read_bytes(reference, a));
  REQUIRE(read_bytes(got, b));
  CHECK(a == b);
  // And a picture of something: the heightfield covers part of the frame, not none of it.
  image::Image picture;
  REQUIRE(image::read_image(got, picture) == io::Status::Ok);
  u32 differing = 0;
  for (u32 i = 4; i < picture.pixels.size(); i += 4)
    differing += picture.pixels[i] != picture.pixels[0] ? 1u : 0u;
  CHECK(differing > picture.width * picture.height / 20);
}
