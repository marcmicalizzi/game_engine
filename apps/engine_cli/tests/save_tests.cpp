// End to end: save and load of a running world, and the replay assertion of plan 05 §5.10 ("input
// log + event log => replay; CI runs replays and asserts identical persistent-state hashes";
// docs/subsystems/world.md, "Save and load"; protocol.md, "session.save_game").
//
// One document, three ways to the same tick:
//
//   (a) continuous  one engine-host runs it for K ticks, saves, and runs on to N
//   (b) loaded      a fresh engine-host loads the tick-K save and runs on to N
//   (c) replayed    a third runs a copy of the starting document from tick 0 to N in one call
//
// with the same scripted observer (a walk at a constant velocity), the same player (an observer an
// input log steers through an action map) and the same write-back cadence. The persistent-state
// hash (`session.state_hash`) of all three at N must be one number, and the save loaded and saved
// again must be the same files byte for byte. The world streams a partitioned document of places
// and — where the host has the kinematics capability — carts that drive across tile boundaries
// while the tiles round them come and go, which is what made a record's tile history-dependent
// before records followed their tile (world.md, "Records that move").
#include <core/json/json.h>
#include <core/platform/process.h>
#include <foundation/input/input.h>
#include <foundation/input/input_log.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

using namespace engine;

namespace {

const std::string& host_exe() {
  static const std::string path = test::app_path(ENGINE_HOST_PATH);
  return path;
}

// One engine-host fed a series of requests: a session's runtime world lives in the host.
struct Host {
  platform::Process process;
  u32 next_id = 1;
  bool ok = false;

  // `flags` after `--stdio`: the tests' scratch root unless a case names the host's roots itself.
  explicit Host(std::vector<std::string> flags = {"--root", test::scratch_root_spec()}) {
    flags.insert(flags.begin(), {host_exe(), "--stdio"});
    std::vector<std::string_view> argv(flags.begin(), flags.end());
    std::string error;
    if (!process.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error)) {
      FAIL("cannot spawn engine-host: " << error);
      return;
    }
    ok = true;
  }
  ~Host() {
    if (!ok) return;
    process.close_stdin();
    (void)process.wait();
  }

  JsonValue call(std::string_view method, std::string_view params) {
    JsonValue response;
    const std::string line = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id++) +
                             ",\"method\":\"" + std::string(method) +
                             "\",\"params\":" + std::string(params) + "}\n";
    if (!process.write(line)) {
      FAIL("cannot write to engine-host");
      return response;
    }
    std::string text;
    if (!process.read_line(text)) {
      FAIL("engine-host closed the connection");
      return response;
    }
    REQUIRE_MESSAGE(parse_json(text, response).ok, text);
    return response;
  }
};

i32 error_code(const JsonValue& response) {
  const JsonValue* error = response.find("error");
  if (error == nullptr) return 0;
  const JsonValue* code = error->find("code");
  i64 value = -1;
  return code != nullptr && code->get_i64(value) ? static_cast<i32>(value) : -1;
}

std::string json_string(std::string_view s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '\\' || c == '"') out.push_back('\\');
    out.push_back(c);
  }
  out.push_back('"');
  return out;
}

}  // namespace

#if defined(ENGINE_CLI_TESTS_WORLD)

namespace {

constexpr i32 k_invalid_argument = 1004;
constexpr i32 k_validation_failed = 1002;
constexpr i32 k_session_not_found = 1000;

std::string error_message(const JsonValue& response) {
  const JsonValue* error = response.find("error");
  const JsonValue* message = error != nullptr ? error->find("message") : nullptr;
  std::string_view text;
  return message != nullptr && message->get_string(text) ? std::string(text) : std::string();
}

const JsonValue& at(const JsonValue& o, std::string_view key) {
  const JsonValue* v = o.find(key);
  REQUIRE_MESSAGE(v != nullptr, "missing '" << std::string(key) << "'");
  return *v;
}

const JsonValue& result_of(const JsonValue& response) {
  const JsonValue* error = response.find("error");
  REQUIRE_MESSAGE(error == nullptr,
                  (error != nullptr ? write_json(*error, JsonWriteOptions{}) : std::string()));
  return at(response, "result");
}

u64 number(const JsonValue& o, std::string_view key) {
  u64 out = 0;
  const JsonValue* v = o.find(key);
  return v != nullptr && v->get_u64(out) ? out : ~u64{0};
}

std::string text(const JsonValue& o, std::string_view key) {
  std::string_view out;
  const JsonValue* v = o.find(key);
  return v != nullptr && v->get_string(out) ? std::string(out) : std::string();
}

std::string file_bytes(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string open_session(Host& host, const std::string& dir, bool create) {
  const JsonValue opened = host.call(
      "session.open", "{\"path\":" + json_string(dir) + (create ? ",\"create\":true}" : "}"));
  return text(result_of(opened), "session");
}

std::string attribution() {
  return R"("attribution":{"actor":"save-test","role":"environment","task":"t","rationale":"a world to replay"})";
}

std::string num(f64 v) {
  std::string out;
  write_json(JsonValue(v), out, JsonWriteOptions{false});
  return out;
}

std::string create(const std::string& id, const char* type, const std::string& value,
                   const std::string& parent = std::string()) {
  return "{\"kind\":\"CreateObject\",\"id\":\"" + id + "\",\"type\":\"" + type + "\"" +
         (parent.empty() ? "" : ",\"parent\":\"" + parent + "\"") + ",\"value\":" + value + "}";
}

std::string id_of(u32 n) {
  char buf[40];
  std::snprintf(buf, sizeof(buf), "0000000000000050%016x", n);
  return buf;
}

// The starting document: a partitioned layer of places on a strip of tiles along +x, and — where
// the host can move them — carts set to drive across the tiles' edges, one of them a place's child.
void make_world(Host& host, const std::string& dir) {
  const std::string s = "{\"session\":\"" + open_session(host, dir, true) + "\"";
  REQUIRE(at(result_of(host.call(
                 "doc.add_layer",
                 s + R"(,"name":"places","partition":{"property":"position","tile_size":32}})")),
             "layers")
              .is_array());
  std::string commands = "[";
  u32 n = 1;
  for (i32 x = -2; x <= 13; ++x) {
    for (i32 z = -1; z <= 1; ++z) {
      if (n > 1) commands += ",";
      commands += create(id_of(n++), "engine.world.Node",
                         "{\"name\":\"place\",\"position\":[" + num(x * 32.0 + 7.5) + ",0.0," +
                             num(z * 32.0 + 11.25) + "]}");
    }
  }
#if defined(ENGINE_CLI_TESTS_KINEMATICS)
  struct Cart {
    f64 x, z, vx, vz, spin;
  };
  const Cart carts[] = {{30.0, 5.0, 3.0, 0.0, 0.0},     {35.0, 30.0, 0.0, 2.5, 0.0},
                        {95.0, -3.0, -4.0, 1.5, 45.0},  {160.0, 20.0, 6.0, 0.0, 0.0},
                        {200.0, 33.0, 1.0, -3.0, 90.0}, {250.0, -30.0, 0.5, 5.0, 0.0}};
  const std::string parent = id_of(4);  // a place in tile (-1, 0): the first cart's parent
  u32 c = 0;
  for (const Cart& cart : carts) {
    commands += "," + create(id_of(1000 + c), "engine.kinematics.Mover",
                             "{\"name\":\"cart\",\"position\":[" + num(cart.x) + ",0.0," +
                                 num(cart.z) + "],\"velocity\":[" + num(cart.vx) + ",0.0," +
                                 num(cart.vz) + "],\"spin\":[0.0," + num(cart.spin) + ",0.0]}",
                             c == 0 ? parent : std::string());
    ++c;
  }
#endif
  commands += "]";
  const JsonValue applied =
      host.call("doc.apply", s + ",\"commands\":" + commands + "," + attribution() + "}");
  REQUIRE(at(result_of(applied), "committed") == JsonValue(true));
}

// The player's map and log: WASD on one Axis2, and a walk that turns four times over ten seconds.
void make_input(const std::string& map_path, const std::string& log_path) {
  input::ActionMap map;
  const input::ActionId move = map.add_action("move", input::ActionKind::Axis2);
  map.bind(move, input::Binding{input::Source::Key, 7, 1.0f, 0.0f}, 0);    // D
  map.bind(move, input::Binding{input::Source::Key, 4, -1.0f, 0.0f}, 0);   // A
  map.bind(move, input::Binding{input::Source::Key, 26, 1.0f, 0.0f}, 1);   // W
  map.bind(move, input::Binding{input::Source::Key, 22, -1.0f, 0.0f}, 1);  // S
  {
    std::ofstream out(map_path, std::ios::binary);
    out << write_json(map.to_json()) << "\n";
  }
  input::InputLog log;
  log.set_map(map);
  auto key = [&](u64 tick, u32 code, f32 value) {
    input::RawEvent e;
    e.tick = SimTick{tick};
    e.source = input::Source::Key;
    e.code = code;
    e.value = value;
    log.record(e);
  };
  key(30, 26, 1.0f);   // W: forward, -z
  key(90, 7, 1.0f);    // and D, the diagonal; D is still held when the save is taken at 300
  key(160, 26, 0.0f);  // D alone
  key(360, 22, 1.0f);  // S with D
  key(420, 7, 0.0f);
  key(480, 4, 1.0f);  // A with S
  key(520, 22, 0.0f);
  key(590, 4, 0.0f);
  REQUIRE(log.save(log_path) == io::Status::Ok);
}

std::string stream_params(const std::string& map_path, const std::string& log_path) {
  return ",\"stream\":{\"tile_size\":32,\"rings\":[1.5,3],\"simulated\":1,\"observers\":["
         "{\"position\":[0.0,1.7,0.0],\"velocity\":[20.0,0.0,0.0]},"
         "{\"position\":[16.0,1.7,16.0],\"velocity\":[0.0,0.0,0.0]}],"
         "\"player\":{\"log\":" +
         json_string(log_path) + ",\"map\":" + json_string(map_path) +
         ",\"action\":\"move\",\"speed\":10,\"observer\":1}}";
}

struct Hash {
  std::string value;
  JsonValue whole;
};

Hash state_hash(Host& host, const std::string& session) {
  const JsonValue r = host.call("session.state_hash", "{\"session\":\"" + session + "\"}");
  Hash h;
  h.whole = result_of(r);
  h.value = text(h.whole, "hash");
  return h;
}

void same_parts(const Hash& a, const Hash& b) {
  for (const char* part : {"hash", "clock", "document", "events", "projections", "snapshots"}) {
    CAPTURE(part);
    CHECK(text(a.whole, part) == text(b.whole, part));
  }
  for (const char* count : {"records", "event_count", "projection_count", "snapshot_count"}) {
    CAPTURE(count);
    CHECK(number(a.whole, count) == number(b.whole, count));
  }
}

}  // namespace

TEST_CASE(
    "save: a world saved at tick K and loaded runs on to the same state as one never stopped") {
  const test::TempDir tmp("cli_save");
  REQUIRE(tmp.ok());
  const std::string start = tmp.file("start");
  const std::string map_path = tmp.file("move-map.json");
  const std::string log_path = tmp.file("walk.jsonl");
  make_input(map_path, log_path);
  {
    Host maker;
    REQUIRE(maker.ok);
    make_world(maker, start);
  }
  // Two copies of the starting document, before anything has run in it.
  const std::string continuous = tmp.file("continuous");
  const std::string replayed = tmp.file("replayed");
  std::filesystem::copy(start, continuous, std::filesystem::copy_options::recursive);
  std::filesystem::copy(start, replayed, std::filesystem::copy_options::recursive);
  const std::string stream = stream_params(map_path, log_path);
  const std::string save = tmp.file("save-at-300");

  // (a) Continuous: 300 ticks, a save, 300 more with nothing declared — the world goes on.
  Hash a;
  Hash at_save;
  JsonValue saved_files;
  {
    Host host;
    REQUIRE(host.ok);
    const std::string session = open_session(host, continuous, false);
    const std::string s = "{\"session\":\"" + session + "\"";
    const JsonValue first = host.call("session.run_headless", s + ",\"seconds\":5" + stream + "}");
    const JsonValue& run = result_of(first);
    REQUIRE(number(run, "tick") == 300);
    CHECK(number(at(run, "streamed"), "activated") > 0);
    at_save = state_hash(host, session);
    CHECK(number(at_save.whole, "tick") == 300);

    const JsonValue saved =
        host.call("session.save_game", s + ",\"path\":" + json_string(save) + "}");
    const JsonValue& manifest = result_of(saved);
    CHECK(text(manifest, "state_hash") == at_save.value);
    CHECK(number(manifest, "tick") == 300);
    CHECK(at(manifest, "streamed") == JsonValue(true));
    CHECK(at(manifest, "player") == JsonValue(true));
    CHECK(number(manifest, "observers") == 2);
    CHECK(number(manifest, "tiles") > 0);
    CHECK(std::filesystem::exists(save + "/save.json"));
    CHECK(std::filesystem::exists(save + "/world.db"));
    CHECK(std::filesystem::exists(save + "/input.jsonl"));
    saved_files = at(manifest, "files");
    // Saving changed nothing.
    CHECK(state_hash(host, session).value == at_save.value);

    const JsonValue second = host.call("session.run_headless", s + ",\"seconds\":5}");
    const JsonValue& on = result_of(second);
    CHECK(number(on, "tick") == 600);
    // Continued, not refilled: one update a tick and none before the first.
    CHECK(number(at(on, "streamed"), "updates") == 300);
    a = state_hash(host, session);
  }
  MESSAGE("state hash at tick 300: " << at_save.value << ", at tick 600: " << a.value);
  CHECK(number(a.whole, "tick") == 600);
  // Every tile that went was written, whatever the build: a snapshot per tile.
  CHECK(number(a.whole, "snapshot_count") > 0);
  CHECK(text(a.whole, "store") == "read");
#if defined(ENGINE_CLI_TESTS_KINEMATICS)
  // With an entity store the tiles held entities, so their projections were written, and the carts
  // moved, so the write-back logged events. Without one (the *-no-ecs presets) nothing
  // materializes and both tables stay empty — the three runs must still agree, on less.
  CHECK(number(a.whole, "event_count") > 0);
  CHECK(number(a.whole, "projection_count") > 0);
#endif

  // (b) Loaded: a fresh host, the save loaded into a new directory, the same log handed over.
  Hash b;
  {
    Host host;
    REQUIRE(host.ok);
    const std::string loaded_dir = tmp.file("loaded");
    const JsonValue loaded =
        host.call("session.load_game",
                  "{\"path\":" + json_string(save) + ",\"dir\":" + json_string(loaded_dir) + "}");
    const JsonValue& load = result_of(loaded);
    const std::string session = text(load, "session");
    CHECK(number(load, "tick") == 300);
    CHECK(text(load, "saved_state_hash") == at_save.value);
    CHECK(text(load, "state_hash") == at_save.value);
    CHECK(at(load, "migrations").size() == 0);
    CHECK(at(load, "player") == JsonValue(true));
    const Hash loaded_hash = state_hash(host, session);
    same_parts(loaded_hash, at_save);

    // Saved again at once: the same files, byte for byte — the manifest among them.
    const std::string again = tmp.file("save-again");
    const JsonValue resaved =
        host.call("session.save_game",
                  "{\"session\":\"" + session + "\",\"path\":" + json_string(again) + "}");
    const JsonValue& files = at(result_of(resaved), "files");
    REQUIRE(files.size() == saved_files.size());
    CHECK(files.size() > 3);
    for (usize i = 0; i < files.size(); ++i) {
      const std::string path = text(files[i], "path");
      CAPTURE(path);
      CHECK(path == text(saved_files[i], "path"));
      CHECK(text(files[i], "hash") == text(saved_files[i], "hash"));
      CHECK(file_bytes(save + "/" + path) == file_bytes(again + "/" + path));
    }
    CHECK(file_bytes(save + "/save.json") == file_bytes(again + "/save.json"));

    // On to tick 600 with the whole log handed over again, observers where the save left them.
    const JsonValue run =
        host.call("session.run_headless",
                  "{\"session\":\"" + session +
                      "\",\"seconds\":5,\"stream\":{\"player\":{\"log\":" + json_string(log_path) +
                      ",\"map\":" + json_string(map_path) +
                      ",\"action\":\"move\",\"speed\":10,\"observer\":1}}}");
    CHECK(number(result_of(run), "tick") == 600);
    CHECK(number(at(result_of(run), "streamed"), "updates") == 300);
    b = state_hash(host, session);
  }

  // (c) Replayed: from tick 0, in one call, the same logs.
  Hash c;
  {
    Host host;
    REQUIRE(host.ok);
    const std::string session = open_session(host, replayed, false);
    const JsonValue run = host.call(
        "session.run_headless", "{\"session\":\"" + session + "\",\"seconds\":10" + stream + "}");
    CHECK(number(result_of(run), "tick") == 600);
    c = state_hash(host, session);
  }
  MESSAGE("continuous " << a.value << ", loaded " << b.value << ", replayed " << c.value);
  same_parts(a, b);
  same_parts(a, c);
  CHECK(a.value == b.value);
  CHECK(a.value == c.value);
#if defined(ENGINE_CLI_TESTS_KINEMATICS)
  // And the same number on every compiler and standard library the tree builds with: MSVC, and
  // Clang 18 and GCC 13 in the Linux container (docs/subsystems/world.md, "The persistent-state
  // hash"). A change that moves the world — the fixture, a system's arithmetic, the write-back, the
  // hash itself — moves this, and says so here; a change that moves it on one compiler only is a
  // determinism bug (ADR-0035's kind), not an expectation to update.
  // c2168e9307bca23b until 2026-10-05, when the carts began to integrate in f64 (ADR-0053);
  // 034b0fdc9cda96f0 until 2026-10-06, when a tile's projections began to keep its records' f64
  // positions (`TileProjection` 2) instead of the float32 each rounded to. The same on MSVC and
  // Clang 18. 15b4cd29460682f8 until 2026-11-19, when engine-host's write-back sink began keeping the
  // projections of the records each flush wrote current (`world::project_writeback`, S11).
  CHECK(a.value == "ebbd622d15c54250");
#endif
}

TEST_CASE("save: a save that is not what its manifest says is refused, naming what is wrong") {
  const test::TempDir tmp("cli_save_refused");
  REQUIRE(tmp.ok());
  const std::string doc = tmp.file("doc");
  Host host;
  REQUIRE(host.ok);
  make_world(host, doc);
  const std::string session = open_session(host, doc, false);
  const std::string s = "{\"session\":\"" + session + "\"";
  REQUIRE(number(result_of(host.call("session.run_headless", s + ",\"seconds\":0.5}")), "tick") ==
          30);
  const std::string save = tmp.file("save");
  REQUIRE(at(result_of(host.call("session.save_game", s + ",\"path\":" + json_string(save) + "}")),
             "streamed") == JsonValue(false));

  // A whole-document world saved and loaded: the same state, and the next half second the same.
  const JsonValue loaded =
      host.call("session.load_game", "{\"path\":" + json_string(save) +
                                         ",\"dir\":" + json_string(tmp.file("loaded")) + "}");
  const std::string other = text(result_of(loaded), "session");
  CHECK(other != session);
  CHECK(text(result_of(loaded), "state_hash") == text(result_of(loaded), "saved_state_hash"));
  REQUIRE(number(result_of(host.call("session.run_headless", s + ",\"seconds\":0.5}")), "tick") ==
          60);
  REQUIRE(number(result_of(host.call("session.run_headless",
                                     "{\"session\":\"" + other + "\",\"seconds\":0.5}")),
                 "tick") == 60);
  CHECK(state_hash(host, session).value == state_hash(host, other).value);

  // Refusals: a save inside the document; a directory that is not empty; a file changed since;
  // a load into a directory that is not empty; an unknown session.
  // A save inside the open document is refused by the host's roots before the save looks: the
  // document's own directory is never a client's to write but under its out/ (protocol.md, "The
  // host's file roots"), and the answer is the one a missing place gets.
  const JsonValue inside =
      host.call("session.save_game", s + ",\"path\":" + json_string(doc + "/saves/one") + "}");
  CHECK(error_code(inside) == 1003);
  CHECK(error_message(inside).find("no place this host may write") != std::string::npos);
  const JsonValue occupied =
      host.call("session.save_game", s + ",\"path\":" + json_string(save) + "}");
  CHECK(error_code(occupied) == k_invalid_argument);
  {
    std::ofstream touch(save + "/document/manifest.json", std::ios::binary | std::ios::app);
    touch << " ";
  }
  const JsonValue changed =
      host.call("session.load_game",
                "{\"path\":" + json_string(save) + ",\"dir\":" + json_string(tmp.file("x")) + "}");
  CHECK(error_code(changed) == k_validation_failed);
  CHECK(error_message(changed).find("document/manifest.json") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(tmp.file("x") + "/manifest.json"));
  const JsonValue into = host.call(
      "session.load_game", "{\"path\":" + json_string(save) + ",\"dir\":" + json_string(doc) + "}");
  CHECK(error_code(into) != 0);
  CHECK(error_code(host.call("session.state_hash", "{\"session\":\"nope\"}")) ==
        k_session_not_found);
}

// What a save and a load say went wrong named the save's directory and its files by the host's own
// paths. Each by its root now, as the answer's `path` is.
TEST_CASE("save: what a save or a load refuses names no path of the host") {
  const test::TempDir tmp("cli_save_shown");
  REQUIRE(tmp.ok());
  const std::string root = "tests://" + tmp.path().substr(test::scratch_root().size() + 1);
  const std::string map_path = tmp.file("move-map.json");
  const std::string log_path = tmp.file("walk.jsonl");
  make_input(map_path, log_path);
  Host host;
  REQUIRE(host.ok);
  const auto refused = [&](std::string_view method, const std::string& params, i32 code,
                           const std::string& says) {
    const JsonValue r = host.call(method, params);
    CHECK(error_code(r) == code);
    const std::string message = error_message(r);
    CAPTURE(message);
    CHECK(message.find(test::scratch_root()) == std::string::npos);
    CHECK(message.find(says) != std::string::npos);
  };

  const std::string doc = tmp.file("doc");
  make_world(host, doc);
  const std::string s = "{\"session\":\"" + open_session(host, doc, false) + "\"";
  REQUIRE(
      number(result_of(host.call("session.run_headless",
                                 s + ",\"seconds\":0.5" + stream_params(map_path, log_path) + "}")),
             "tick") == 30);
  const std::string save = json_string(root + "/save");
  REQUIRE(at(result_of(host.call("session.save_game", s + ",\"path\":" + save + "}")), "player") ==
          JsonValue(true));
  // Into a directory that holds something.
  refused("session.save_game", s + ",\"path\":" + save + "}", k_invalid_argument,
          "directory '" + root + "/save' is not empty");

  // A player's map that is no map, in a save whose manifest agrees with it: the load has made its
  // directory and opened it before the ring reads the map. As many bytes as before, so the hash
  // alone is refused first, in a sentence that gives the file's and the manifest's.
  const auto read_all = [](const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  std::string map = read_all(tmp.file("save/input-map.json"));
  REQUIRE_FALSE(map.empty());
  map[0] = '[';
  std::ofstream(tmp.file("save/input-map.json"), std::ios::binary) << map;
  const std::string hashes = error_message(
      host.call("session.load_game",
                "{\"path\":" + save + ",\"dir\":" + json_string(root + "/unread") + "}"));
  CAPTURE(hashes);
  const std::string has = "input-map.json hashes ";
  const std::string says = " where the manifest says ";
  const usize at_has = hashes.find(has);
  const usize at_says = hashes.find(says);
  REQUIRE(at_has != std::string::npos);
  REQUIRE(at_says != std::string::npos);
  std::string manifest = read_all(tmp.file("save/save.json"));
  const usize at_hash = manifest.find(hashes.substr(at_says + says.size(), 16));
  REQUIRE(at_hash != std::string::npos);
  manifest.replace(at_hash, 16, hashes.substr(at_has + has.size(), 16));
  std::ofstream(tmp.file("save/save.json"), std::ios::binary) << manifest;
  refused("session.load_game",
          "{\"path\":" + save + ",\"dir\":" + json_string(root + "/loaded") + "}",
          k_validation_failed, root + "/save/input-map.json is not an action map");
}

// ---- the migration corpus (content/migration-corpus/README.md; plan 03 section 3.8)
// --------------

namespace {

std::string environment(const char* name) {
#if defined(_MSC_VER)
  char* value = nullptr;
  size_t size = 0;
  if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) return {};
  std::string out(value);
  std::free(value);
  return out;
#else
  const char* value = std::getenv(name);
  return value != nullptr ? std::string(value) : std::string{};
#endif
}

// One save of the corpus and what loading it must produce, measured when it was committed: the tick
// it continues from, the state hash its manifest recorded and the one the loaded world has — which
// differ exactly when something migrated — every migration step, and the state hash after running
// on one game second with no new input (the player keeps the log its save kept). The hashes are the
// same on every compiler; a change that moves one of them on one compiler only is a determinism
// bug.
struct CorpusSave {
  const char* name;
  u64 tick;
  const char* saved;
  const char* loaded;
  std::vector<std::string> migrations;
  const char* continued;
  // The record types of the capability the save's world needs, the first naming the capability: a
  // build without it refuses the save naming the first of the save's types it does not have, which
  // is one of these but not always the first (a residents' save meets `engine.npc.Place` before
  // `engine.npc.Resident`): the carts' for the replay test's world, the residents' for theirs.
  std::vector<std::string> needs = {"engine.kinematics.Mover"};
};

// Whether this build has the capability a save's world needs (`CorpusSave::needs`).
bool can_load(const CorpusSave& save) {
  const std::string needs = save.needs.front();
#if defined(ENGINE_CLI_TESTS_NPC)
  if (needs == "engine.npc.Resident") return true;
#endif
#if defined(ENGINE_CLI_TESTS_KINEMATICS)
  if (needs == "engine.kinematics.Mover") return true;
#endif
  return false;
}

const std::vector<CorpusSave>& corpus() {
  static const std::vector<CorpusSave> saves = {
      // ADR-0053 moved `Node` and `Mover` to version 2 (their positions are f64): a step each, and
      // nothing to rewrite, since the JSON of a float32 position is the double it widens to. The
      // loaded hashes did not move; the hash a second later did, because the carts now move in
      // f64 from where the save left them.
      //
      // 2026-10-06: `LayerFile` 2 (a layer names its record types' versions), `TileProjection` 2
      // and `SaveObserver` 2 (their positions are f64) are three more steps for every older save,
      // and rewrite nothing: a file with no type table reads as before, and a float32 position's
      // JSON is the double it widens to.
      //
      // 2026-11-18: `Patch` 2 (a journal patch names the client transaction it commits, protocol.md
      // "Transactions a client opens") is one more step for every older save, rewriting nothing: a
      // patch with no `transaction` reads as 0. `v5` is the save it writes.
      //
      // 2026-11-19: the carts' saves continue to other hashes (v1 and v2 232aa2a53b31c9ac, v3 to v5
      // c9b72a04d230351f before), because engine-host's write-back now keeps the projections of the
      // records each flush wrote current (`world::project_writeback`, S11); the residents' do not.
      {"v1",
       300,
       "8a6d7d078e00bcbf",
       "3d528309eea2b9df",
       {"engine.doc.LayerFile 1 -> 2", "engine.doc.Patch 1 -> 2", "engine.kinematics.Mover 1 -> 2",
        "engine.world.Node 1 -> 2", "engine.world.SaveManifest 1 -> 2",
        "engine.world.SaveObserver 1 -> 2", "engine.world.TileProjection 1 -> 2",
        "store.tables 1 -> 2"},
       "62b5d7d8f5126517"},
      {"v2",
       300,
       "3d528309eea2b9df",
       "3d528309eea2b9df",
       {"engine.doc.LayerFile 1 -> 2", "engine.doc.Patch 1 -> 2", "engine.kinematics.Mover 1 -> 2",
        "engine.world.Node 1 -> 2", "engine.world.SaveObserver 1 -> 2",
        "engine.world.TileProjection 1 -> 2"},
       "62b5d7d8f5126517"},
      // Written by the build that made them version 2: the same world, its carts moved in f64 for
      // the 300 ticks before the save, which is why its hashes are not v2's.
      {"v3",
       300,
       "8cdae985e86ab1d5",
       "8cdae985e86ab1d5",
       {"engine.doc.LayerFile 1 -> 2", "engine.doc.Patch 1 -> 2",
        "engine.world.SaveObserver 1 -> 2", "engine.world.TileProjection 1 -> 2"},
       "3be7b6fddba56eb3"},
      // Written by the build that made those three version 2: the same world and the same state
      // at tick 300 as v3 — nothing the 300 ticks wrote depended on the change — in files that
      // name their versions.
      {"v4",
       300,
       "8cdae985e86ab1d5",
       "8cdae985e86ab1d5",
       {"engine.doc.Patch 1 -> 2"},
       "3be7b6fddba56eb3"},
      // Written by the build that made `Patch` version 2: v4's world and state in files whose
      // journal names its patches' transactions.
      {"v5", 300, "8cdae985e86ab1d5", "8cdae985e86ab1d5", {}, "3be7b6fddba56eb3"},
      // The npc capability's record types (D23): 400 generated residents and their places on 64 m
      // tiles, streamed round a walking and a still observer and saved at tick 300 by
      // npc_replay_tests.cpp's helper, in v4's formats. No player, so it continues on its own.
      {"v4-residents",
       300,
       "30fe42fed65a7a18",
       "30fe42fed65a7a18",
       {"engine.doc.Patch 1 -> 2", "engine.npc.Resident 2 -> 3"},
       "31278070c16babc9",
       {"engine.npc.Resident", "engine.npc.Place"}},
      // The residents at `Resident` version 3 (an override of its routine, S53): the same world in
      // v5's formats, one of its residents sent to eat from 2 s until 5.5 s, so its override is in
      // force in the save and ends in the second after it.
      {"v5-residents",
       300,
       "1afb9c0e47fad1b1",
       "1afb9c0e47fad1b1",
       {},
       "eb71a7d7f68aafc3",
       {"engine.npc.Resident", "engine.npc.Place"}},
  };
  return saves;
}

}  // namespace

// The save the current version writes, into `ENGINE_SAVE_CORPUS_OUT/<name>` when that is set
// (content/migration-corpus/README.md, "Adding a version"): the replay test's world, run to tick
// 300 and saved. Without the variable it does nothing, so the suite never writes into the
// repository.
TEST_CASE("save corpus: write the current version's save when asked") {
  const std::string out = environment("ENGINE_SAVE_CORPUS_OUT");
  if (out.empty()) return;
  const test::TempDir tmp("cli_save_corpus_write");
  REQUIRE(tmp.ok());
  const std::string doc = tmp.file("doc");
  const std::string map_path = tmp.file("move-map.json");
  const std::string log_path = tmp.file("walk.jsonl");
  make_input(map_path, log_path);
  Host host;
  REQUIRE(host.ok);
  make_world(host, doc);
  const std::string s = "{\"session\":\"" + open_session(host, doc, false) + "\"";
  REQUIRE(
      number(result_of(host.call("session.run_headless",
                                 s + ",\"seconds\":5" + stream_params(map_path, log_path) + "}")),
             "tick") == 300);
  const JsonValue saved = host.call("session.save_game", s + ",\"path\":" + json_string(out) + "}");
  MESSAGE("wrote " << out << ": " << write_json(result_of(saved), JsonWriteOptions{false}));
}

// The player's map and log are client paths (protocol.md, "The host's file roots"): before, both
// went through the vfs, which passes a native path through, so any file on the disk was read and
// parsed, and the two answers ("not an action map it can read" with or without a reason) told a
// file that is there from one that is not. Outside the roots, and missing under them: 1003.
TEST_CASE("save: run_headless reads the player's map and log only under the roots") {
  const test::TempDir tmp("cli_save_player_roots");
  REQUIRE(tmp.ok());
  const std::string start = tmp.file("start");
  const std::string map_path = tmp.file("move-map.json");
  const std::string log_path = tmp.file("walk.jsonl");
  make_input(map_path, log_path);
  {
    Host maker;
    REQUIRE(maker.ok);
    make_world(maker, start);
  }
  Host host;
  REQUIRE(host.ok);
  const std::string session = open_session(host, start, false);
  const std::string s = "{\"session\":\"" + session + "\",\"seconds\":1";
  CHECK(error_code(host.call("session.run_headless",
                             s + stream_params("tests://../escape.json", log_path) + "}")) == 1003);
  CHECK(error_code(host.call("session.run_headless",
                             s + stream_params(map_path, tmp.file("none.jsonl")) + "}")) == 1003);
  const JsonValue ran =
      host.call("session.run_headless", s + stream_params(map_path, log_path) + "}");
  CHECK(number(result_of(ran), "tick") == 60);
}

TEST_CASE("save corpus: every save loads, migrates, and runs on as it was measured to") {
  const std::string root = test::data_path(ENGINE_SOURCE_DIR "/content/migration-corpus/saves",
                                           "content/migration-corpus/saves");
  if (!test::path_exists(root)) {
    // Only a test bundle may leave it out; a build's source tree always has it.
    REQUIRE_MESSAGE(!test::bundle_root().empty(), "the migration corpus is missing: " << root);
    MESSAGE("not in this bundle: " << root);
    return;
  }
  // Every directory is a row of the table and every row a directory: a save nobody checks is not
  // in the corpus, and a row with no save is a save somebody lost.
  std::vector<std::string> on_disk;
  for (const auto& entry : std::filesystem::directory_iterator(root)) {
    if (entry.is_directory()) on_disk.push_back(entry.path().filename().string());
  }
  std::sort(on_disk.begin(), on_disk.end());
  std::vector<std::string> listed;
  for (const CorpusSave& save : corpus())
    listed.push_back(save.name);
  std::sort(listed.begin(), listed.end());
  CHECK(on_disk == listed);

  const test::TempDir tmp("cli_save_corpus");
  REQUIRE(tmp.ok());
  // The corpus is read under a root of its own, beside the tests' scratch root it loads into.
  Host host({"--root", test::scratch_root_spec(), "--root", "corpus=" + root});
  REQUIRE(host.ok);
  for (const CorpusSave& save : corpus()) {
    const std::string name = save.name;  // a string, so a failure prints the name, not a pointer
    CAPTURE(name);
    const std::string path = root + "/" + save.name;
    const JsonValue loaded =
        host.call("session.load_game", "{\"path\":" + json_string(path) +
                                           ",\"dir\":" + json_string(tmp.file(save.name)) + "}");
    if (can_load(save)) {
      const JsonValue& load = result_of(loaded);
      CHECK(number(load, "tick") == save.tick);
      CHECK(text(load, "saved_state_hash") == save.saved);
      CHECK(text(load, "state_hash") == save.loaded);
      const JsonValue& steps = at(load, "migrations");
      REQUIRE(steps.size() == save.migrations.size());
      for (usize i = 0; i < steps.size(); ++i)
        CHECK(steps[i].as_string() == save.migrations[i]);
      const std::string session = text(load, "session");
      const JsonValue run =
          host.call("session.run_headless", "{\"session\":\"" + session + "\",\"seconds\":1}");
      CHECK(number(result_of(run), "tick") == save.tick + 60);
      const Hash on = state_hash(host, session);
      MESSAGE(std::string(save.name)
              << " loaded " << text(load, "state_hash") << ", continued " << on.value);
      CHECK(on.value == std::string(save.continued));
    } else {
      // Its carts (or residents) are a capability's this build does not have: the load is refused
      // before it touches anything, naming the type, rather than loading a world whose records
      // would not move. It names the first of the save's types the build lacks, which is one of
      // the capability's (`CorpusSave::needs`).
      CHECK(error_code(loaded) == k_validation_failed);
      const std::string message = error_message(loaded);
      CAPTURE(message);
      CHECK(std::any_of(save.needs.begin(), save.needs.end(), [&](const std::string& type) {
        return message.find(type) != std::string::npos;
      }));
    }
  }
}

namespace {

// A document directory's files as a function of their paths, the journal left out: its layer files
// and its manifest, which are what a save of the document's content writes.
std::map<std::string, std::string> document_files(const std::string& dir) {
  std::map<std::string, std::string> out;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(dir)) {
    if (!entry.is_regular_file()) continue;
    const std::string relative = std::filesystem::relative(entry.path(), dir).generic_string();
    if (relative == "journal.jsonl") continue;
    out[relative] = file_bytes(entry.path().string());
  }
  return out;
}

}  // namespace

// **The corpus's documents** (content/migration-corpus/README.md, "The documents"; plan 03 section
// 3.8, "documents migrated on open and rewritten on the next checkpoint"; roadmap D24): every
// save's document, opened on its own as a session opens any document — not through a load — and
// saved. What a version wrote must open, and its next save must write what the current version
// writes: `v3`'s document, written before layer files named their record types' versions, saves to
// `v4`'s committed document byte for byte; `v1`'s, whose carts moved in float32, to what `v2`'s
// saves to; and a document already in the current form saves to itself.
TEST_CASE("document corpus: every save's document opens and saves to what this version writes") {
  const std::string root = test::data_path(ENGINE_SOURCE_DIR "/content/migration-corpus/saves",
                                           "content/migration-corpus/saves");
  if (!test::path_exists(root)) {
    REQUIRE_MESSAGE(!test::bundle_root().empty(), "the migration corpus is missing: " << root);
    MESSAGE("not in this bundle: " << root);
    return;
  }
  const test::TempDir tmp("cli_document_corpus");
  REQUIRE(tmp.ok());
  Host host;
  REQUIRE(host.ok);
  std::map<std::string, std::map<std::string, std::string>> saved;
  for (const CorpusSave& save : corpus()) {
    const std::string name = save.name;
    CAPTURE(name);
    const std::string copy = tmp.file(save.name);
    std::filesystem::copy(root + "/" + save.name + "/document", copy,
                          std::filesystem::copy_options::recursive);
    const std::string session = open_session(host, copy, false);
    const JsonValue written = host.call("doc.save", "{\"session\":\"" + session + "\"}");
    REQUIRE(error_code(written) == 0);
    // Saved twice, the second writes nothing new: the first is the canonical form.
    const std::map<std::string, std::string> once = document_files(copy);
    REQUIRE(error_code(host.call("doc.save", "{\"session\":\"" + session + "\"}")) == 0);
    CHECK(document_files(copy) == once);
    host.call("session.close", "{\"session\":\"" + session + "\"}");
    // A build without the capability a record type is a capability's keeps its records as data
    // and leaves the type out of the layer's table, so its bytes are not the corpus's.
    if (can_load(save)) {
      saved[save.name] = once;
    } else {
      MESSAGE(name << ": this build has no " << save.needs.front()
                   << ", so its saved bytes are not compared with the corpus's");
    }
  }
  const auto committed = [&](const char* name) {
    return document_files(root + "/" + name + "/document");
  };
  if (saved.count("v1") != 0 && saved.count("v2") != 0) CHECK(saved["v1"] == saved["v2"]);
  if (saved.count("v3") != 0) CHECK(saved["v3"] == committed("v4"));
  if (saved.count("v4") != 0) CHECK(saved["v4"] == committed("v4"));
  if (saved.count("v5") != 0) CHECK(saved["v5"] == committed("v5"));
  if (saved.count("v5-residents") != 0) CHECK(saved["v5-residents"] == committed("v5-residents"));
  if (saved.count("v4-residents") != 0) {
    // Written before a resident could hold an override (`Resident` version 3, roadmap S53), which
    // none of its residents has: what this version saves differs in the version its layers' type
    // tables give the type, and in nothing else.
    std::map<std::string, std::string> expected = committed("v4-residents");
    const std::string before = "\"name\": \"engine.npc.Resident\",\n      \"version\": 2";
    const std::string after = "\"name\": \"engine.npc.Resident\",\n      \"version\": 3";
    u32 tables = 0;
    for (auto& [file, text] : expected) {
      const usize at = text.find(before);
      if (at == std::string::npos) continue;
      text.replace(at, before.size(), after);
      ++tables;
    }
    CHECK(tables > 0);
    CHECK(saved["v4-residents"] == expected);
  }
}

// session.save_game and session.load_game are read-only, so every role reaches them: before the
// roots a role that may write nothing made a directory anywhere and copied the document and its
// store into it, or a save's into it and opened a session there (the survey's rows 21-23). Now
// both write only under a writable root, never into an open document, and answer root and path.
TEST_CASE("save: a save and a load write only under the host's writable roots") {
  const test::TempDir tmp("cli_save_roots");
  REQUIRE(tmp.ok());
  const std::string work = tmp.file("work");
  Host host({"--root", "work=" + work + ":rw"});
  REQUIRE(host.ok);
  const std::string doc = work + "/world";
  make_world(host, doc);
  const std::string session = open_session(host, doc, false);
  const std::string s = "{\"session\":\"" + session + "\"";
  // Outside every root, and into the open document's own files: one answer, nothing made.
  const std::string outside = tmp.file("outside") + "/save";
  const JsonValue far =
      host.call("session.save_game", s + ",\"path\":" + json_string(outside) + "}");
  CHECK(error_code(far) == 1003);
  CHECK(error_message(far) == "path: no place this host may write at '" + outside + "'");
  CHECK_FALSE(std::filesystem::exists(tmp.file("outside")));
  CHECK(error_code(host.call("session.save_game", s + ",\"path\":\"layers/x\"}")) == 1003);
  CHECK(error_code(host.call("session.save_game", s + ",\"path\":\"work://world/layers/x\"}")) ==
        1003);
  CHECK(error_code(host.call("session.save_game", s + ",\"path\":\"work://../outside/save\"}")) ==
        1003);
  CHECK_FALSE(std::filesystem::exists(doc + "/layers/x"));
  // Under the root: written, and answered as the root and the path under it.
  const JsonValue saved = host.call("session.save_game", s + ",\"path\":\"work://saves/one\"}");
  CHECK(text(result_of(saved), "path") == "work://saves/one");
  CHECK(std::filesystem::exists(work + "/saves/one/save.json"));
  // A load reads under a root and makes its directory under a writable one.
  const JsonValue away =
      host.call("session.load_game",
                "{\"path\":\"work://saves/one\",\"dir\":" + json_string(tmp.file("loaded")) + "}");
  CHECK(error_code(away) == 1003);
  CHECK_FALSE(std::filesystem::exists(tmp.file("loaded")));
  const JsonValue loaded =
      host.call("session.load_game", R"({"path":"work://saves/one","dir":"work://loaded"})");
  CHECK(text(result_of(loaded), "dir") == "work://loaded");
  // The loaded document is open, so its own files are protected as the first one's are.
  const std::string other = text(result_of(loaded), "session");
  CHECK(error_code(host.call("session.save_game", "{\"session\":\"" + other +
                                                      "\",\"path\":\"work://loaded/layers/y\"}")) ==
        1003);
}

// A load makes its directory a document and opens it, and an open document is protected: so a load
// into `out://` (empty or missing) made the host's out/ a document, and every capture, save and
// trace a client wrote under `out://` after it was refused; the same at a writable root's own
// directory. Refused now as session.open's `create` is there (io::Roots::may_make_document).
TEST_CASE("save: a load does not make the host's out/ or a root's own directory a document") {
  const test::TempDir tmp("cli_save_load_places");
  REQUIRE(tmp.ok());
  const std::string work = tmp.file("work");
  const std::string empty = tmp.file("empty");
  const std::string doc = tmp.file("doc");
  Host host({"--root", "work=" + work + ":rw", "--root", "empty=" + empty + ":rw", "--doc", doc,
             "--create"});
  REQUIRE(host.ok);
  make_world(host, work + "/world");
  const std::string s = "{\"session\":\"" + open_session(host, work + "/world", false) + "\"";
  REQUIRE(text(result_of(host.call("session.save_game", s + ",\"path\":\"work://saves/one\"}")),
               "path") == "work://saves/one");
  const auto refused = [&](std::string_view dir) {
    const JsonValue loaded = host.call(
        "session.load_game", R"({"path":"work://saves/one","dir":")" + std::string(dir) + "\"}");
    CHECK(error_code(loaded) == 1003);
    CHECK(error_message(loaded) ==
          "dir: no place this host may write at '" + std::string(dir) + "'");
  };
  refused("out://");
  CHECK_FALSE(std::filesystem::exists(doc + "/out/manifest.json"));
  CHECK(text(result_of(host.call("session.save_game", s + ",\"path\":\"out://saves/two\"}")),
             "path") == "out://saves/two");
  refused("empty://");
  CHECK_FALSE(std::filesystem::exists(empty + "/manifest.json"));
  CHECK(text(result_of(host.call("session.save_game", s + ",\"path\":\"empty://saves/three\"}")),
             "path") == "empty://saves/three");
  // Below them, a load is a document's place, as before.
  CHECK(text(result_of(host.call("session.load_game",
                                 R"({"path":"work://saves/one","dir":"empty://loaded"})")),
             "dir") == "empty://loaded");
}

#else

// A build without the world capability has no save format, no state hash and no ring to restore:
// the three methods are in the catalogue and answer 1006 Unavailable, naming the switch.
TEST_CASE("save: without the world capability the save methods say so") {
  const test::TempDir tmp("cli_save_absent");
  REQUIRE(tmp.ok());
  Host host;
  REQUIRE(host.ok);
  const JsonValue opened =
      host.call("session.open", "{\"path\":" + json_string(tmp.file("doc")) + ",\"create\":true}");
  const JsonValue* result = opened.find("result");
  REQUIRE(result != nullptr);
  const JsonValue* id = result->find("session");
  std::string_view session;
  REQUIRE((id != nullptr && id->get_string(session)));
  const std::string s = "{\"session\":\"" + std::string(session) + "\"";
  constexpr i32 k_unavailable = 1006;
  CHECK(error_code(host.call("session.state_hash", s + "}")) == k_unavailable);
  CHECK(error_code(host.call("session.save_game", s + ",\"path\":" + json_string(tmp.file("save")) +
                                                      "}")) == k_unavailable);
  CHECK(error_code(host.call("session.load_game", "{\"path\":" + json_string(tmp.file("save")) +
                                                      ",\"dir\":" + json_string(tmp.file("x")) +
                                                      "}")) == k_unavailable);
}

#endif
