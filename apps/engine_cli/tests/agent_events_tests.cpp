// End to end: a client's edits to a document whose world is running, logged as an agent's entries
// of the world's event log (roadmap D35; docs/subsystems/store.md, "Edits made to a live
// session"), through the real engine-host over stdio. What a commit, an undo and a redo write and
// what they do not hold; that an edit before the world, and the world's own write-back, are no
// agent's; that the log alone, applied to a copy of the starting document, gives the edited
// document; and that with the switch as it stands by default the log and its hash do not move.
// Nothing here opens a device.
#include <core/json/json.h>
#include <core/platform/process.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(ENGINE_CLI_TESTS_STORE)
#include <foundation/store/database.h>
#include <foundation/store/event_log.h>
#endif

using namespace engine;

namespace {

// One engine-host over stdio, a line at a time.
struct Host {
  platform::Process process;
  u32 next_id = 1;
  bool ok = false;

  Host() {
    const std::vector<std::string> args = {test::app_path(ENGINE_HOST_PATH), "--stdio", "--root",
                                           test::scratch_root_spec()};
    std::vector<std::string_view> argv(args.begin(), args.end());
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
    const std::string line = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id++) +
                             ",\"method\":\"" + std::string(method) +
                             "\",\"params\":" + std::string(params) + "}\n";
    REQUIRE(process.write(line));
    std::string reply;
    REQUIRE_MESSAGE(process.read_line(reply), "engine-host closed the connection");
    JsonValue response;
    REQUIRE(parse_json(reply, response).ok);
    return response;
  }

  // The same, which must succeed: the result.
  JsonValue result(std::string_view method, std::string_view params) {
    const JsonValue response = call(method, params);
    const JsonValue* error = response.find("error");
    REQUIRE_MESSAGE(error == nullptr, (error != nullptr ? write_json(*error) : std::string()));
    const JsonValue* value = response.find("result");
    REQUIRE(value != nullptr);
    return *value;
  }
};

const JsonValue& at(const JsonValue& o, std::string_view key) {
  const JsonValue* v = o.find(key);
  REQUIRE_MESSAGE(v != nullptr, "no '" << std::string(key) << "'");
  return *v;
}

std::string text_of(const JsonValue& o, std::string_view key) {
  std::string_view text;
  return at(o, key).get_string(text) ? std::string(text) : std::string();
}

// A JSON string literal of `text` (not `quoted`, which ADL would find in std for a std::string).
std::string json_quoted(std::string_view text) { return write_json(JsonValue(text)); }

const char* const k_yard = "00000000000000200000000000000035";
const char* const k_switch_on = R"({"name":"host.log_agent_edits","value":true})";

// Opens a new document: the start of every call's params.
std::string open_new(Host& host, const std::string& dir) {
  const JsonValue opened =
      host.result("session.open", "{\"path\":" + json_quoted(dir) + ",\"create\":true}");
  return "{\"session\":" + json_quoted(text_of(opened, "session"));
}

// One transaction; `commands` is the array's text.
void apply(Host& host, const std::string& s, const std::string& commands,
           std::string_view rationale = "the yard") {
  const JsonValue done = host.result(
      "doc.apply", s + ",\"commands\":" + commands +
                       ",\"attribution\":{\"actor\":\"builder-7\",\"role\":\"environment\","
                       "\"task\":\"t35\",\"rationale\":" +
                       json_quoted(rationale) + "}}");
  REQUIRE(at(done, "committed") == JsonValue(true));
}

std::string create_yard() {
  return std::string("[{\"kind\":\"CreateObject\",\"id\":\"") + k_yard +
         "\",\"type\":\"engine.world.Node\",\"value\":{\"name\":\"yard\",\"position\":[0,0,0]}}]";
}

std::string move_yard(int x) {
  return std::string("[{\"kind\":\"SetProperty\",\"id\":\"") + k_yard +
         "\",\"name\":\"position\",\"value\":[" + std::to_string(x) + ",0,0]}]";
}

}  // namespace

#if defined(ENGINE_CLI_TESTS_WORLD) && defined(ENGINE_CLI_TESTS_STORE)

namespace {

// The door's tile (systems/world/door_events.h), spelled out: this is a client's reading of the
// log, and the number is the format's.
constexpr store::TileId k_door_tile = 0x8000'0000'8000'0000ull;

void make_store(const std::string& dir) {
  store::Database db;
  REQUIRE(db.open(dir + "/world.db") == store::Status::Ok);
  store::EventLog log(db);
  REQUIRE(log.open() == store::Status::Ok);
}

struct Row {
  u64 tick = 0;
  i64 game_time_us = 0;
  u32 type = 0;
  store::TileId tile = 0;
  store::EventOrigin origin = store::EventOrigin::Deterministic;
  std::string payload;
};

// Every row of a document's log, once the host that wrote it has gone.
std::vector<Row> rows_of(const std::string& dir) {
  store::Database db;
  REQUIRE(db.open(dir + "/world.db") == store::Status::Ok);
  store::EventLog log(db);
  REQUIRE(log.open() == store::Status::Ok);
  std::vector<Row> rows;
  REQUIRE(log.visit_events(
              [](const store::EventRecord& record, void* user) {
                Row row;
                row.tick = record.sim_tick;
                row.game_time_us = record.game_time_us;
                row.type = record.type;
                row.tile = record.tile;
                row.origin = record.origin;
                row.payload.assign(reinterpret_cast<const char*>(record.payload.data()),
                                   record.payload.size());
                static_cast<std::vector<Row>*>(user)->push_back(std::move(row));
              },
              &rows) == store::Status::Ok);
  return rows;
}

}  // namespace

TEST_CASE("agent events: a live session's edits are the log's, and give the document back") {
  const test::TempDir tmp("agent_events");
  REQUIRE(tmp.ok());
  const std::string dir = tmp.file("live");
  std::string edited;
  {
    Host host;
    REQUIRE(host.ok);
    const std::string s = open_new(host, dir);
    make_store(dir);
    (void)host.result("tunables.set", k_switch_on);
    // Before the session has a world: the document it starts from, and no input to it.
    apply(host, s, create_yard());
    (void)host.result("session.materialize", s + "}");

    apply(host, s, move_yard(3), "before the first tick");
    (void)host.result("session.run_headless", s + ",\"seconds\":0.1}");  // six ticks
    apply(host, s, move_yard(5), "after the sixth");
    (void)host.result("doc.undo", s + "}");
    (void)host.result("doc.redo", s + "}");
    (void)host.result("doc.undo", s + ",\"steps\":2}");
    // Drops the two undone patches from the journal and takes the first one's index; the log keeps
    // what they did.
    apply(host, s, move_yard(8), "again");

    // `session.events` says an agent's edit was logged, when and how many bytes, not what it did.
    const JsonValue events =
        host.result("session.events", s + ",\"source\":\"store\",\"actor\":\"agent\"}");
    CHECK(at(events, "events").size() == 7);
    edited = text_of(host.result("session.state_hash", s + "}"), "document");
  }

  const std::vector<Row> rows = rows_of(dir);
  REQUIRE(rows.size() == 7);
  const char* const actions[7] = {"commit", "commit", "undo", "redo", "undo", "undo", "commit"};
  const i64 patches[7] = {1, 2, 2, 2, 2, 1, 1};
  std::vector<JsonValue> edits;
  for (u32 i = 0; i < 7; ++i) {
    CAPTURE(i);
    CHECK(rows[i].origin == store::EventOrigin::Agent);
    CHECK(rows[i].tile == k_door_tile);
    CHECK(rows[i].type == rows[0].type);
    // The next tick to run when it was made, and the game time then.
    CHECK(rows[i].tick == (i == 0 ? 1u : 7u));
    CHECK((rows[i].game_time_us == 0) == (i == 0));
    REQUIRE(rows[i].payload.size() > 1);
    CHECK(rows[i].payload[0] == '\x01');  // between two ticks
    JsonValue edit;
    REQUIRE(parse_json(std::string_view(rows[i].payload).substr(1), edit).ok);
    CHECK(text_of(edit, "action") == actions[i]);
    i64 patch = -1;
    CHECK(at(edit, "patch").get_i64(patch));
    CHECK(patch == patches[i]);
    CHECK(text_of(edit, "actor") == "builder-7");
    CHECK(text_of(edit, "role") == "environment");
    CHECK(text_of(edit, "task") == "t35");
    CHECK(at(edit, "commands").size() == 1);
    // Neither the wall clock, which would give two equal runs two logs, nor whose connection or
    // credential it was.
    for (const char* absent : {"timestamp", "connection", "credential", "token"})
      CHECK_MESSAGE(rows[i].payload.find(absent) == std::string::npos, std::string(absent));
    edits.push_back(std::move(edit));
  }
  CHECK(text_of(edits[0], "rationale") == "before the first tick");
  CHECK(text_of(edits[1], "rationale") == "after the sixth");

  // From the log and the starting document alone: the edited document. One line a request, so the
  // commands are written compact.
  const auto commands = [&](u32 i) {
    return write_json(at(edits[i], "commands"), JsonWriteOptions{.pretty = false});
  };
  Host host;
  REQUIRE(host.ok);
  const std::string copy = open_new(host, tmp.file("copy"));
  apply(host, copy, create_yard());
  apply(host, copy, commands(0));
  CHECK(text_of(host.result("session.state_hash", copy + "}"), "document") != edited);
  for (u32 i = 1; i < 7; ++i)
    apply(host, copy, commands(i));
  CHECK(text_of(host.result("session.state_hash", copy + "}"), "document") == edited);
}

TEST_CASE("agent events: off, which is the default, the log and its hash do not move") {
  const test::TempDir tmp("agent_events_off");
  REQUIRE(tmp.ok());
  const std::string dir = tmp.file("live");
  {
    Host host;
    REQUIRE(host.ok);
    const std::string s = open_new(host, dir);
    make_store(dir);
    apply(host, s, create_yard());
    (void)host.result("session.materialize", s + "}");
    const std::string before = text_of(host.result("session.state_hash", s + "}"), "events");
    apply(host, s, move_yard(3));
    (void)host.result("doc.undo", s + "}");
    const JsonValue after = host.result("session.state_hash", s + "}");
    CHECK(text_of(after, "store") == "read");
    CHECK(text_of(after, "events") == before);
    // And on, for a document that keeps no store: nothing to log to, and none is made.
    (void)host.result("tunables.set", k_switch_on);
    const std::string bare = open_new(host, tmp.file("bare"));
    apply(host, bare, create_yard());
    (void)host.result("session.materialize", bare + "}");
    apply(host, bare, move_yard(3));
    CHECK(text_of(host.result("session.state_hash", bare + "}"), "store") == "absent");
  }
  CHECK(rows_of(dir).empty());
}

#if defined(ENGINE_CLI_TESTS_KINEMATICS)
TEST_CASE("agent events: what the world writes back is the simulation's, never an agent's") {
  const test::TempDir tmp("agent_events_writeback");
  REQUIRE(tmp.ok());
  const std::string dir = tmp.file("live");
  {
    Host host;
    REQUIRE(host.ok);
    const std::string s = open_new(host, dir);
    make_store(dir);
    (void)host.result("tunables.set", k_switch_on);
    apply(host, s,
          "[{\"kind\":\"CreateObject\",\"id\":\"00000000000000200000000000000036\","
          "\"type\":\"engine.kinematics.Mover\",\"value\":{\"name\":\"cart\","
          "\"position\":[1,0,0],\"velocity\":[1,0,0]}}]");
    (void)host.result("session.run_headless", s + ",\"seconds\":0.5,\"write_back_every\":10}");
    apply(host, s, create_yard());
  }
  u32 agents = 0;
  u32 own = 0;
  for (const Row& row : rows_of(dir)) {
    if (row.origin == store::EventOrigin::Agent) {
      ++agents;
      CHECK(row.payload.find("CreateObject") != std::string::npos);
    } else {
      ++own;
      CHECK(row.origin == store::EventOrigin::Deterministic);
      CHECK(row.tile != k_door_tile);
    }
  }
  CHECK(agents == 1);
  CHECK(own > 0);
}
#endif

#else

TEST_CASE("agent events: without the world capability there is no switch, and edits are as ever") {
  const test::TempDir tmp("agent_events_absent");
  REQUIRE(tmp.ok());
  Host host;
  REQUIRE(host.ok);
  const JsonValue refused = host.call("tunables.set", k_switch_on);
  CHECK(refused.find("error") != nullptr);
  const std::string s = open_new(host, tmp.file("live"));
  apply(host, s, create_yard());
  apply(host, s, move_yard(3));
  (void)host.result("doc.undo", s + "}");
}

#endif
