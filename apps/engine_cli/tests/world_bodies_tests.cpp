// End to end: rigid bodies in a session's runtime world (docs/subsystems/bodies.md, "In
// engine-host"), through the protocol alone. `PhysicsProp` records are made with doc.apply,
// session.run_headless drops them, and where they came to rest is read back with doc.get.
//
// Nothing here opens a device: engine-host opens none for these methods.
#include <core/json/json.h>
#include <core/platform/process.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;

namespace {

const char* const k_ground = "000000000000b0d10000000000000001";
const char* const k_crate = "000000000000b0d10000000000000002";
const char* const k_prop = "engine.bodies.PhysicsProp";

const std::string& host_exe() {
  static const std::string path = test::app_path(ENGINE_HOST_PATH);
  return path;
}

// One engine-host fed a series of requests: a session's runtime world lives in the host.
struct Host {
  platform::Process process;
  u32 next_id = 1;
  bool ok = false;

  Host() {
    const std::string roots = test::scratch_root_spec();
    const std::vector<std::string_view> argv = {host_exe(), "--stdio", "--root", roots};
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
    std::string answer;
    if (!process.read_line(answer)) {
      FAIL("engine-host closed the connection");
      return response;
    }
    REQUIRE_MESSAGE(parse_json(answer, response).ok, answer);
    return response;
  }
};

const JsonValue& at(const JsonValue& o, std::string_view key) {
  const JsonValue* v = o.find(key);
  REQUIRE_MESSAGE(v != nullptr, "missing '" << std::string(key) << "'");
  return *v;
}

// The result by value, so it outlives the response it came in.
JsonValue result_of(const JsonValue& response) {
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

std::string json_string(std::string_view s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '\\' || c == '"') out.push_back('\\');
    out.push_back(c);
  }
  out.push_back('"');
  return out;
}

std::string create(const char* id, std::string_view value) {
  return std::string("{\"kind\":\"CreateObject\",\"id\":\"") + id + "\",\"type\":\"" + k_prop +
         "\",\"value\":" + std::string(value) + "}";
}

// A slab whose top is at y = 0, and a metre cube three metres up.
std::string yard() {
  return create(k_ground,
                R"({"name":"ground","position":[0,-0.5,0],"half_extent":[20,0.5,20],)"
                R"("motion":"Static"})") +
         "," +
         create(k_crate, R"({"name":"crate","position":[0,3,0],"half_extent":[0.5,0.5,0.5]})");
}

// One document in one host, and the calls the cases make on it.
struct World {
  Host host;
  std::string session;

  explicit World(const std::string& dir) {
    REQUIRE(host.ok);
    const JsonValue opened = result_of(
        host.call("session.open", "{\"path\":" + json_string(dir) + ",\"create\":true}"));
    session = "{\"session\":\"" + text(opened, "session") + "\"";
  }

  void apply(const std::string& commands) {
    const JsonValue applied = result_of(host.call(
        "doc.apply", session + ",\"commands\":[" + commands +
                         "],\"attribution\":{\"actor\":\"bodies-test\",\"role\":\"environment\","
                         "\"task\":\"t\",\"rationale\":\"things to drop\"}}"));
    REQUIRE(at(applied, "committed") == JsonValue(true));
  }
  JsonValue run(std::string_view seconds) {
    return result_of(host.call("session.run_headless",
                               session + ",\"seconds\":" + std::string(seconds) + "}"));
  }
};

}  // namespace

#if defined(ENGINE_CLI_TESTS_BODIES)

namespace {

const char* const k_sizeless = "000000000000b0d10000000000000003";

// How far a resting box may be from where its size says it rests, metres: the physics module's
// allowed penetration is 2 cm, and one more for what its solver leaves.
constexpr f64 k_rest_m = 0.03;

JsonValue position(World& world, const char* id) {
  const JsonValue got =
      result_of(world.host.call("doc.get", world.session + ",\"id\":\"" + id + "\"}"));
  const JsonValue where = at(at(got, "properties"), "position");
  REQUIRE(where.size() == 3);
  return where;
}

f64 height(World& world, const char* id) {
  f64 y = 0.0;
  REQUIRE(position(world, id)[1].get_f64(y));
  return y;
}

// Whether a prop's record says it rests; one without the property does not.
bool says_it_rests(World& world, const char* id) {
  const JsonValue got =
      result_of(world.host.call("doc.get", world.session + ",\"id\":\"" + id + "\"}"));
  const JsonValue* rests = at(got, "properties").find("resting");
  return rests != nullptr && *rests == JsonValue(true);
}

bool lists(const JsonValue& names, std::string_view name) {
  for (usize i = 0; i < names.size(); ++i) {
    if (names[i].as_string() == name) return true;
  }
  return false;
}

const char* const k_systems[] = {"bodies.push", "bodies.step", "bodies.read_back"};

// A record that is somewhere and has no body.
std::string post() {
  return R"({"kind":"CreateObject","id":"000000000000b0d10000000000000004",)"
         R"("type":"engine.world.Node","value":{"name":"post","position":[8,0,0]}})";
}

std::string delete_object(const char* id) {
  return std::string("{\"kind\":\"DeleteObject\",\"id\":\"") + id + "\"}";
}

}  // namespace

TEST_CASE("world bodies: a record's box falls through the protocol and its record says where") {
  const test::TempDir tmp("world_bodies_fall");
  REQUIRE(tmp.ok());
  World world(tmp.file("yard"));
  world.apply(yard() + "," + create(k_sizeless, R"({"name":"sizeless","position":[5,0.5,0]})"));

  // A tenth of a second in, it is falling: half of g t squared is 0.05 m, less the damping.
  const JsonValue start = world.run("0.1");
  CHECK(number(start, "ticks") == 6);
  CHECK(number(start, "materialized") == 3);
  for (const char* const name : k_systems)
    CHECK(lists(at(start, "systems"), name));
  const JsonValue& falling = at(start, "bodies");
  REQUIRE_FALSE(falling.is_null());
  // The world is stepped once a tick, by the capability and by nobody else.
  CHECK(number(falling, "steps") == 6);
  CHECK(number(falling, "failed_steps") == 0);
  CHECK(number(falling, "entities") == 3);
  CHECK(number(falling, "bodies") == 2);
  CHECK(number(falling, "made") == 2);
  CHECK(number(falling, "active") == 1);
  const f64 high = height(world, k_crate);
  CHECK(high < 2.97);
  CHECK(high > 2.90);

  // The record with no size has an entity and no body, and the report names it.
  CHECK(number(falling, "refused") == 1);
  const JsonValue& refusals = at(falling, "refusals");
  REQUIRE(refusals.size() == 1);
  CHECK(text(refusals[0], "id") == k_sizeless);
  CHECK(text(refusals[0], "reason") == "size");

  // Ten seconds on it lies on the slab, asleep, and the document says where.
  const JsonValue rest = world.run("10");
  CHECK(number(rest, "ticks") == 600);
  const JsonValue& resting = at(rest, "bodies");
  CHECK(number(resting, "steps") == 600);
  CHECK(number(resting, "made") == 0);
  CHECK(number(resting, "active") == 0);
  const JsonValue rested = position(world, k_crate);
  CHECK(std::abs(height(world, k_crate) - 0.5) < k_rest_m);
  // The slab was never written back: it is where its author put it.
  CHECK(height(world, k_ground) == -0.5);

  // At rest it is written no more, and an author's edit still reaches it: the record that had no
  // size gets one, and with it a body. No second is run, so a call can ask without ticking.
  const JsonValue still = world.run("1");
  CHECK(number(at(still, "bodies"), "steps") == 60);
  CHECK(number(still, "written_fields") == 0);
  CHECK(position(world, k_crate) == rested);
  world.apply(std::string("{\"kind\":\"SetProperty\",\"id\":\"") + k_sizeless +
              "\",\"name\":\"half_extent\",\"value\":[0.5,0.5,0.5]}");
  const JsonValue mended = world.run("0");
  CHECK(number(mended, "ticks") == 0);
  const JsonValue& all = at(mended, "bodies");
  CHECK(number(all, "steps") == 0);
  CHECK(number(all, "made") == 1);
  CHECK(number(all, "bodies") == 3);
  CHECK(number(all, "refused") == 0);
  CHECK(at(all, "refusals").size() == 0);
}

TEST_CASE("world bodies: a run made in one call and in two ends on one state") {
  const test::TempDir tmp("world_bodies_split");
  REQUIRE(tmp.ok());
  World whole(tmp.file("whole"));
  World split(tmp.file("split"));
  whole.apply(yard());
  split.apply(yard());

  CHECK(number(at(whole.run("5"), "bodies"), "steps") == 300);
  // The first call ends with the crate in the air, so its speed has to outlive the call.
  const JsonValue first = split.run("0.5");
  CHECK(number(at(first, "bodies"), "active") == 1);
  CHECK(height(split, k_crate) > 1.0);
  const JsonValue second = split.run("4.5");
  CHECK(number(at(second, "bodies"), "steps") == 270);
  CHECK(number(at(second, "bodies"), "made") == 0);
  CHECK(number(second, "tick") == 300);

  // To the bit, and it did fall.
  CHECK(position(split, k_crate) == position(whole, k_crate));
  CHECK(height(whole, k_crate) < 1.0);
#if defined(ENGINE_CLI_TESTS_WORLD)
  const JsonValue a = result_of(whole.host.call("session.state_hash", whole.session + "}"));
  const JsonValue b = result_of(split.host.call("session.state_hash", split.session + "}"));
  CHECK(number(a, "tick") == 300);
  CHECK(number(a, "records") == 2);
  REQUIRE_FALSE(text(a, "hash").empty());
  CHECK(text(a, "hash") == text(b, "hash"));
#else
  MESSAGE("no world capability in this build, so no state hash: the two records were compared");
#endif
}

TEST_CASE("world bodies: a session has no physics world until a record has a body") {
  const test::TempDir tmp("world_bodies_first");
  REQUIRE(tmp.ok());
  World world(tmp.file("yard"));

  // An entity and no body: nothing steps, and none of the capability's systems is in the tick.
  world.apply(post());
  const JsonValue none = world.run("0.5");
  CHECK(number(none, "ticks") == 30);
  CHECK(number(none, "materialized") == 1);
  CHECK(at(none, "bodies").is_null());
  for (const char* const name : k_systems)
    CHECK_FALSE(lists(at(none, "systems"), name));

  // The first body makes the world before the call's first tick, so its steps are the call's ticks
  // and not the session's.
  world.apply(yard());
  const JsonValue first = world.run("0.5");
  CHECK(number(first, "tick") == 60);
  const JsonValue& falling = at(first, "bodies");
  REQUIRE_FALSE(falling.is_null());
  CHECK(number(falling, "steps") == 30);
  CHECK(number(falling, "made") == 2);
  CHECK(number(falling, "bodies") == 2);
  CHECK(height(world, k_crate) < 2.5);
  for (const char* const name : k_systems)
    CHECK(lists(at(first, "systems"), name));
  CHECK(at(first, "systems").size() == at(none, "systems").size() + 3);

  // It stays when the last body goes, and so do its steps.
  world.apply(delete_object(k_crate) + "," + delete_object(k_ground));
  const JsonValue last = world.run("0.5");
  CHECK(number(last, "materialized") == 1);
  const JsonValue& empty = at(last, "bodies");
  REQUIRE_FALSE(empty.is_null());
  CHECK(number(empty, "steps") == 30);
  CHECK(number(empty, "removed") == 2);
  CHECK(number(empty, "entities") == 0);
  CHECK(number(empty, "bodies") == 0);
  CHECK(at(last, "systems").size() == at(first, "systems").size());
}

TEST_CASE("world bodies: a box falls the same whichever tick the first body arrives on") {
  const test::TempDir tmp("world_bodies_late");
  REQUIRE(tmp.ok());
  World fresh(tmp.file("fresh"));
  World late(tmp.file("late"));
  const JsonValue before = late.run("5");
  CHECK(number(before, "tick") == 300);
  CHECK(at(before, "bodies").is_null());
  fresh.apply(yard());
  late.apply(yard());

  // To the bit in the air, and again at rest.
  for (const char* const seconds : {"0.5", "4.5"}) {
    const JsonValue a = fresh.run(seconds);
    const JsonValue b = late.run(seconds);
    CHECK(number(b, "tick") == number(a, "tick") + 300);
    CHECK(number(at(b, "bodies"), "steps") == number(a, "ticks"));
    CHECK(number(at(b, "bodies"), "active") == number(at(a, "bodies"), "active"));
    CHECK(position(late, k_crate) == position(fresh, k_crate));
  }
  // And it did fall.
  CHECK(height(late, k_crate) < 1.0);
}

// A host of its own opens the document the first one left, so all it has is what was saved.
TEST_CASE("world bodies: a settled crate lies still after a load, and one caught falling falls") {
  const test::TempDir tmp("world_bodies_load");
  REQUIRE(tmp.ok());
  const std::string settled = tmp.file("settled");
  JsonValue rested;
  {
    World world(settled);
    world.apply(yard());
    CHECK(number(at(world.run("10"), "bodies"), "active") == 0);
    rested = position(world, k_crate);
    CHECK(says_it_rests(world, k_crate));
  }
  {
    World world(settled);
    const JsonValue still = world.run("1");
    CHECK(number(at(still, "bodies"), "made") == 2);
    CHECK(number(at(still, "bodies"), "active") == 0);
    CHECK(number(still, "written_fields") == 0);
    CHECK(position(world, k_crate) == rested);
  }

  const std::string caught = tmp.file("caught");
  JsonValue left;
  {
    World world(caught);
    world.apply(yard());
    CHECK(number(at(world.run("0.5"), "bodies"), "active") == 1);
    left = position(world, k_crate);
    CHECK_FALSE(says_it_rests(world, k_crate));
  }
  {
    World world(caught);
    CHECK(position(world, k_crate) == left);
    CHECK(height(world, k_crate) > 1.0);
    const JsonValue fallen = world.run("5");
    CHECK(number(at(fallen, "bodies"), "active") == 0);
    CHECK(std::abs(height(world, k_crate) - 0.5) < k_rest_m);
    CHECK(says_it_rests(world, k_crate));
  }
}

// What an editor does before anyone presses play: the place is set and nothing else.
TEST_CASE("world bodies: a settled crate lifted before a session's first run falls in it") {
  const test::TempDir tmp("world_bodies_lifted");
  REQUIRE(tmp.ok());
  const std::string dir = tmp.file("yard");
  {
    World world(dir);
    world.apply(yard());
    CHECK(number(at(world.run("10"), "bodies"), "active") == 0);
    REQUIRE(says_it_rests(world, k_crate));
  }
  World world(dir);
  world.apply(std::string("{\"kind\":\"SetProperty\",\"id\":\"") + k_crate +
              "\",\"name\":\"position\",\"value\":[0,2,0]}");
  const JsonValue lifted = world.run("0.1");
  CHECK(number(at(lifted, "bodies"), "active") == 1);
  CHECK(height(world, k_crate) < 1.97);
  CHECK_FALSE(says_it_rests(world, k_crate));
  CHECK(number(at(world.run("5"), "bodies"), "active") == 0);
  CHECK(std::abs(height(world, k_crate) - 0.5) < k_rest_m);
  CHECK(says_it_rests(world, k_crate));
}

#else

TEST_CASE("world bodies: a host without the capability says what a prop's record is to it") {
  MESSAGE("no bodies capability in this build: nothing falls, and the report has to say so");
  const test::TempDir tmp("world_bodies_off");
  REQUIRE(tmp.ok());
  World world(tmp.file("yard"));
  world.apply(yard());
  const JsonValue run = world.run("0.1");
  CHECK(number(run, "ticks") == 6);
  CHECK(number(run, "materialized") == 0);
  CHECK(at(run, "bodies").is_null());
  const JsonValue& pass = at(run, "materialize");
  CHECK(number(pass, "skipped") == 2);
  const JsonValue& types = at(pass, "types");
  REQUIRE(types.size() == 1);
  CHECK(text(types[0], "type") == k_prop);
  CHECK(text(types[0], "reason") == "unknown type");
}

#endif
