// End to end: engine-host's `animation.library`, `animation.attach` and `animation.play` (roadmap
// S36; docs/subsystems/animation.md, "Through the protocol") through the real executable over
// stdio. A record materialized, a skinned GLB written at test time loaded and attached, a clip cut
// and cross-faded, the run stepped and the playhead read back through run_headless's own predicate;
// the refusals, each by its words; that the document, its journal and the state hash are as they
// were; that a role which names neither write is refused both and still lists the library; and, in
// a build without the capability, 1006 from all three. Nothing here opens a device.
#include <core/json/json.h>
#include <core/platform/process.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;

namespace {

// One engine-host over stdio, a line at a time.
struct Host {
  platform::Process process;
  u32 next_id = 1;
  bool ok = false;

  explicit Host(const std::vector<std::string>& flags = {}) {
    std::vector<std::string> args = {test::app_path(ENGINE_HOST_PATH), "--stdio", "--root",
                                     test::scratch_root_spec()};
    args.insert(args.end(), flags.begin(), flags.end());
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
};

const JsonValue& at(const JsonValue& o, std::string_view key) {
  const JsonValue* v = o.find(key);
  REQUIRE_MESSAGE(v != nullptr, "no '" << std::string(key) << "'");
  return *v;
}

const JsonValue& result_of(const JsonValue& response) {
  const JsonValue* error = response.find("error");
  REQUIRE_MESSAGE(error == nullptr, (error != nullptr ? write_json(*error) : std::string()));
  return at(response, "result");
}

i64 code_of(const JsonValue& response) {
  const JsonValue* error = response.find("error");
  if (error == nullptr) return 0;
  i64 code = -1;
  return at(*error, "code").get_i64(code) ? code : -1;
}

std::string text_of(const JsonValue& o, std::string_view key) {
  std::string_view text;
  return at(o, key).get_string(text) ? std::string(text) : std::string();
}

// A JSON string literal of `text` (not `quoted`, which ADL would find in std for a std::string).
std::string json_quoted(std::string_view text) { return write_json(JsonValue(text)); }

const char* const k_yard = "00000000000000200000000000000011";

std::string open_params(const std::string& dir) {
  return "{\"path\":" + json_quoted(dir) + ",\"create\":true,\"name\":\"Clips\"}";
}

}  // namespace

#if defined(ENGINE_CLI_TESTS_ANIMATION)

namespace {

constexpr i64 k_not_found = 1003;
constexpr i64 k_invalid_argument = 1004;
constexpr i64 k_forbidden = 1008;

const char* const k_gate = "00000000000000200000000000000012";

std::string message_of(const JsonValue& response) {
  const JsonValue* error = response.find("error");
  return error != nullptr ? text_of(*error, "message") : std::string();
}

bool says(const JsonValue& response, std::string_view words) {
  return message_of(response).find(words) != std::string::npos;
}

f64 number_of(const JsonValue& o, std::string_view key) {
  f64 value = std::nan("");
  return at(o, key).get_f64(value) ? value : std::nan("");
}

void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}

void put_floats(std::vector<u8>& out, std::initializer_list<f32> values) {
  for (const f32 v : values) {
    u32 bits = 0;
    std::memcpy(&bits, &v, 4);
    put_u32(out, bits);
  }
}

// A triangle on a two-joint chain with two clips: "walk", the tip turning a quarter about z over
// one second, and "idle", the root rising by `rise` over two. The numbers are the test's own
// expectations, and the file is written here because a binary in the tree is one nobody can review.
// `buffer_uri` names another file for the bytes, for the source that is refused.
bool write_rig(const std::string& path, const std::string& buffer_uri = {}, f32 rise = 4) {
  std::vector<u8> bin;
  std::string views;
  const auto view = [&](u32 offset) {
    if (!views.empty()) views += ",";
    views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) +
             ",\"byteLength\":" + std::to_string(bin.size() - offset) + "}";
  };
  const auto begin = [&] { return static_cast<u32>(bin.size()); };
  u32 from = begin();
  put_floats(bin, {-0.5f, 0, 0, 0.5f, 0, 0, 0, 2, 0});  // 0: positions
  view(from);
  from = begin();
  for (u32 v = 0; v < 3; ++v)
    put_u32(bin, v < 2 ? 0u : 1u);  // 1: joints, four bytes a vertex: the first is the one used
  view(from);
  from = begin();
  for (u32 v = 0; v < 3; ++v)
    put_floats(bin, {1, 0, 0, 0});  // 2: weights
  view(from);
  from = begin();
  for (const u32 i : {0u, 1u, 2u})
    put_u32(bin, i);  // 3: indices
  view(from);
  from = begin();  // 4: inverse binds, column-major; the tip's undoes its (0, 1, 0)
  put_floats(bin, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
  put_floats(bin, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1});
  view(from);
  from = begin();
  put_floats(bin, {0, 1});  // 5: walk's keys
  view(from);
  from = begin();
  put_floats(bin, {0, 0, 0, 1, 0, 0, 0.70710678f, 0.70710678f});  // 6: walk's rotations
  view(from);
  from = begin();
  put_floats(bin, {0, 2});  // 7: idle's keys
  view(from);
  from = begin();
  put_floats(bin, {0, 0, 0, 0, rise, 0});  // 8: idle's translations
  view(from);

  std::string json =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[)"
      R"({"name":"rig","children":[1,3]},{"name":"joint_root","children":[2]},)"
      R"({"name":"joint_tip","translation":[0,1,0]},{"name":"bar","mesh":0,"skin":0}],)"
      R"("skins":[{"name":"bar_skin","joints":[1,2],"skeleton":1,"inverseBindMatrices":4}],)"
      R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"JOINTS_0":1,"WEIGHTS_0":2},)"
      R"("indices":3}]}],"animations":[)"
      R"({"name":"walk","samplers":[{"input":5,"output":6}],)"
      R"("channels":[{"sampler":0,"target":{"node":2,"path":"rotation"}}]},)"
      R"({"name":"idle","samplers":[{"input":7,"output":8}],)"
      R"("channels":[{"sampler":0,"target":{"node":1,"path":"translation"}}]}],"accessors":[)"
      R"({"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[-0.5,0,0],)"
      R"("max":[0.5,2,0]},{"bufferView":1,"componentType":5121,"count":3,"type":"VEC4"},)"
      R"({"bufferView":2,"componentType":5126,"count":3,"type":"VEC4"},)"
      R"({"bufferView":3,"componentType":5125,"count":3,"type":"SCALAR"},)"
      R"({"bufferView":4,"componentType":5126,"count":2,"type":"MAT4"},)"
      R"({"bufferView":5,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]},)"
      R"({"bufferView":6,"componentType":5126,"count":2,"type":"VEC4"},)"
      R"({"bufferView":7,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[2]},)"
      R"({"bufferView":8,"componentType":5126,"count":2,"type":"VEC3"}],"bufferViews":[)";
  json += views + "],\"buffers\":[{\"byteLength\":" + std::to_string(bin.size());
  if (!buffer_uri.empty()) json += ",\"uri\":" + json_quoted(buffer_uri);
  json += "}]}";
  while (json.size() % 4 != 0)
    json += ' ';

  std::vector<u8> glb;
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(json.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  glb.insert(glb.end(), json.begin(), json.end());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  std::ofstream file(path, std::ios::binary);
  file.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return file.good();
}

// A document with two placed nodes in it, opened: the start of every call's params.
std::string open_yard(Host& host, const std::string& dir) {
  const JsonValue opened = host.call("session.open", open_params(dir));
  const std::string session = "{\"session\":" + json_quoted(text_of(result_of(opened), "session"));
  const auto node = [](const char* id) {
    return std::string("{\"kind\":\"CreateObject\",\"id\":\"") + id +
           "\",\"type\":\"engine.world.Node\",\"value\":{\"name\":\"n\",\"position\":[0,0,0]}}";
  };
  const JsonValue made = host.call(
      "doc.apply", session + ",\"commands\":[" + node(k_yard) + "," + node(k_gate) +
                       "],\"attribution\":{\"actor\":\"clips-test\",\"role\":\"environment\"}}");
  REQUIRE(at(result_of(made), "committed") == JsonValue(true));
  return session;
}

std::string object(const char* id) { return std::string(",\"object\":\"") + id + "\""; }

}  // namespace

TEST_CASE("animation methods: a clip is attached, played, faded and stepped through the protocol") {
  const test::TempDir tmp("animation_methods");
  REQUIRE(tmp.ok());
  const std::string rig = tmp.file("hero.glb");
  REQUIRE(write_rig(rig));
  Host host;
  REQUIRE(host.ok);
  const std::string s = open_yard(host, tmp.file("yard"));

  // Before a world: the library is empty and is not made, and there is nothing to attach to.
  const JsonValue none = host.call("animation.library", s + "}");
  CHECK(at(result_of(none), "skeletons").size() == 0);
  CHECK(at(result_of(none), "clips").size() == 0);
  const std::string attach =
      s + object(k_yard) + ",\"source\":" + json_quoted(rig) + ",\"clip\":\"hero/walk\"}";
  const JsonValue early = host.call("animation.attach", attach);
  CHECK(code_of(early) == k_not_found);
  CHECK(says(early, "session.materialize"));

  REQUIRE(code_of(host.call("session.materialize", s + "}")) == 0);
  const JsonValue journal_before = host.call("doc.journal", s + "}");

  const JsonValue attached = host.call("animation.attach", attach);
  const JsonValue& got = result_of(attached);
  CHECK(at(got, "loaded") == JsonValue(true));
  CHECK(number_of(got, "skeletons") == 1);
  CHECK(number_of(got, "clips") == 2);
  CHECK(number_of(got, "skipped_channels") == 0);
  CHECK(text_of(at(got, "state"), "object") == k_yard);
  CHECK(text_of(at(got, "state"), "skeleton") == "hero/bar_skin");
  CHECK(text_of(at(got, "state"), "clip") == "hero/walk");
  CHECK(number_of(at(got, "state"), "time") == 0.0);

  const JsonValue listed = host.call("animation.library", s + "}");
  const JsonValue& clips = at(result_of(listed), "clips");
  REQUIRE(at(result_of(listed), "skeletons").size() == 1);
  CHECK(number_of(at(result_of(listed), "skeletons")[usize{0}], "joints") == 2);
  REQUIRE(clips.size() == 2);
  CHECK(text_of(clips[usize{0}], "name") == "hero/walk");
  CHECK(text_of(clips[usize{0}], "skeleton") == "hero/bar_skin");
  CHECK(number_of(clips[usize{0}], "duration") == 1.0);
  CHECK(text_of(clips[usize{1}], "name") == "hero/idle");
  CHECK(number_of(clips[usize{1}], "duration") == 2.0);

  // The same file for the second node is the library's already, and no clip is the rest pose. The
  // skeleton is the source's only one.
  const JsonValue second =
      host.call("animation.attach", s + object(k_gate) + ",\"source\":" + json_quoted(rig) + "}");
  CHECK(at(result_of(second), "loaded") == JsonValue(false));
  CHECK(text_of(at(result_of(second), "state"), "skeleton") == "hero/bar_skin");
  CHECK(text_of(at(result_of(second), "state"), "clip").empty());

  // Half a second at 60 Hz: the playhead has moved, as run_headless's own predicate reads it.
  const std::string player = std::string("{\"object\":\"") + k_yard +
                             "\",\"component\":\"engine.animation.AnimationPlayer\",\"field\":";
  const JsonValue ran = host.call("session.run_headless",
                                  s + ",\"seconds\":2,\"until\":" + player +
                                      "\"time\",\"at_least\":0.5}}");
  CHECK(text_of(result_of(ran), "stopped") == "predicate");
  CHECK(number_of(result_of(ran), "ticks") >= 29);
  CHECK(number_of(result_of(ran), "ticks") <= 31);

  // A fade of a quarter of a second into a clip named by its id, started a second in at double the
  // rate: the outgoing clip keeps its place, and the fade ends on the incoming one.
  const JsonValue faded = host.call(
      "animation.play", s + object(k_yard) + ",\"clip\":\"" + text_of(clips[usize{1}], "id") +
                            "\",\"fade_seconds\":0.25,\"time\":1,\"speed\":2,\"looping\":false}");
  const JsonValue& fading = result_of(faded);
  CHECK(text_of(fading, "clip") == "hero/walk");
  CHECK(number_of(fading, "time") >= 0.5);
  CHECK(text_of(fading, "fade_clip") == "hero/idle");
  CHECK(number_of(fading, "fade_time") == 1.0);
  CHECK(number_of(fading, "fade_seconds") == 0.25);
  CHECK(number_of(fading, "speed") == 2.0);
  REQUIRE(code_of(host.call("session.run_headless", s + ",\"seconds\":1}")) == 0);
  // A cut on the other node, which was at rest; and what the first came to, read by a call that
  // changes nothing of it: a predicate that already holds runs no tick.
  const JsonValue cut =
      host.call("animation.play", s + object(k_gate) + ",\"clip\":\"hero/walk\",\"time\":0.25}");
  CHECK(text_of(result_of(cut), "clip") == "hero/walk");
  CHECK(text_of(result_of(cut), "fade_clip").empty());
  CHECK(number_of(result_of(cut), "time") == 0.25);
  const JsonValue settled = host.call(
      "session.run_headless",
      s + ",\"seconds\":1,\"until\":{\"all\":[" + player + "\"time\",\"at_least\":2}," + player +
          "\"looping\",\"equals\":false}," + player + "\"fade_seconds\",\"at_most\":0}]}}");
  CHECK(number_of(result_of(settled), "ticks") == 0);
  CHECK(at(result_of(settled), "predicate") == JsonValue(true));

  // None of it is the document's: the journal is what it was.
  const JsonValue journal_after = host.call("doc.journal", s + "}");
  CHECK(write_json(result_of(journal_after)) == write_json(result_of(journal_before)));
}

TEST_CASE("animation methods: what cannot be attached or played is refused by name") {
  const test::TempDir tmp("animation_refusals");
  REQUIRE(tmp.ok());
  const std::string rig = tmp.file("hero.glb");
  const std::string split = tmp.file("split.glb");
  const std::string other = tmp.file("other.gltf");
  REQUIRE(write_rig(rig));
  REQUIRE(write_rig(split, "hero.glb"));
  {
    // A JSON file whose buffer is the one beside it, its key spelled with an escape.
    std::ofstream file(other, std::ios::binary);
    file << "{\"asset\":{\"version\":\"2.0\"},\"buffers\":[{\"byteLength\":4,"
            "\"\\u0075ri\":\"hero.glb\"}]}";
    REQUIRE(file.good());
  }
  Host host;
  REQUIRE(host.ok);
  const std::string s = open_yard(host, tmp.file("yard"));
  REQUIRE(code_of(host.call("session.materialize", s + "}")) == 0);
  const std::string on_yard = s + object(k_yard);
  const auto attach = [&](const std::string& rest) {
    return host.call("animation.attach", on_yard + rest + "}");
  };
  const auto play = [&](const std::string& rest) {
    return host.call("animation.play", on_yard + rest + "}");
  };

  CHECK(code_of(host.call("animation.attach", s + "}")) == k_invalid_argument);
  const JsonValue stranger =
      host.call("animation.attach", s + object("000000000000002000000000000000ff") + "}");
  CHECK(code_of(stranger) == k_not_found);
  const JsonValue bare = play(",\"clip\":\"hero/walk\"");
  CHECK(code_of(bare) == k_invalid_argument);
  CHECK(says(bare, "animation.attach"));
  CHECK(says(attach(""), "holds no skeleton"));
  CHECK(says(attach(",\"prefix\":\"x\""), "no source"));
  CHECK(code_of(attach(",\"source\":" + json_quoted(tmp.file("absent.glb")))) == k_not_found);
  for (const std::string& path : {split, other}) {
    const JsonValue refused = attach(",\"source\":" + json_quoted(path));
    CHECK(code_of(refused) == k_invalid_argument);
    CHECK_MESSAGE(says(refused, "in another file"), message_of(refused));
  }

  // A clip the source lacks: the file is loaded, the object is still free, and the next call
  // attaches it.
  CHECK(says(attach(",\"source\":" + json_quoted(rig) + ",\"clip\":\"hero/run\""), "'hero/run'"));
  REQUIRE(code_of(attach(",\"clip\":\"hero/walk\"")) == 0);
  CHECK(says(attach(",\"clip\":\"hero/walk\""), "already rides skeleton 'hero/bar_skin'"));

  // The same content under another prefix is another skeleton, whose clips are not the yard's;
  // other content under a prefix that is taken is refused rather than put in its place.
  const std::string on_gate = s + object(k_gate);
  REQUIRE(code_of(host.call("animation.attach", on_gate + ",\"source\":" + json_quoted(rig) +
                                                    ",\"prefix\":\"twin\"}")) == 0);
  const JsonValue crossed = play(",\"clip\":\"twin/walk\"");
  CHECK(code_of(crossed) == k_invalid_argument);
  CHECK(says(crossed, "moves skeleton 'twin/bar_skin', not 'hero/bar_skin'"));

  CHECK(says(play(""), "clip is empty"));
  CHECK(says(play(",\"clip\":\"hero/walk\",\"fade_seconds\":-1"), "fade_seconds"));
  CHECK(says(play(",\"clip\":\"hero/walk\",\"time\":1.5"), "duration"));
  CHECK(code_of(host.call("animation.library", "{\"session\":\"nope\"}")) == 1000);
}

TEST_CASE("animation methods: other content under a taken name is refused, not put in its place") {
  const test::TempDir tmp("animation_names");
  REQUIRE(tmp.ok());
  const std::string rig = tmp.file("hero.glb");
  REQUIRE(write_rig(rig));
  Host host;
  REQUIRE(host.ok);
  const std::string s = open_yard(host, tmp.file("yard"));
  REQUIRE(code_of(host.call("session.materialize", s + "}")) == 0);
  REQUIRE(code_of(host.call("animation.attach",
                            s + object(k_yard) + ",\"source\":" + json_quoted(rig) + "}")) == 0);
  // The same names over another clip: the file as an artist exports it again.
  REQUIRE(write_rig(rig, {}, 5));
  const std::string again = s + object(k_gate) + ",\"source\":" + json_quoted(rig);
  const JsonValue refused = host.call("animation.attach", again + "}");
  CHECK(code_of(refused) == k_invalid_argument);
  CHECK_MESSAGE(says(refused, "pass another prefix"), message_of(refused));
  CHECK(code_of(host.call("animation.attach", again + ",\"prefix\":\"hero2\"}")) == 0);
}

TEST_CASE("animation methods: attach and play are writes a role must name; the library is a read") {
  const test::TempDir tmp("animation_roles");
  REQUIRE(tmp.ok());
  // The test's own roles file, in its scratch directory: a role that may materialize and no more.
  const std::string roles = tmp.file("roles.json");
  {
    std::ofstream file(roles, std::ios::binary);
    file << R"({"roles":[{"name":"looker","methods":["session.materialize"]}]})";
    REQUIRE(file.good());
  }
  Host host({"--roles", roles, "--role", "looker"});
  REQUIRE(host.ok);
  const JsonValue opened = host.call("session.open", open_params(tmp.file("yard")));
  const std::string s = "{\"session\":" + json_quoted(text_of(result_of(opened), "session"));
  CHECK(code_of(host.call("animation.library", s + "}")) == 0);
  CHECK(code_of(host.call("animation.attach", s + object(k_yard) + "}")) == k_forbidden);
  CHECK(code_of(host.call("animation.play", s + object(k_yard) + "}")) == k_forbidden);
}

#else

TEST_CASE("animation methods: without the capability each says so with 1006") {
  const test::TempDir tmp("animation_absent");
  REQUIRE(tmp.ok());
  Host host;
  REQUIRE(host.ok);
  const JsonValue opened = host.call("session.open", open_params(tmp.file("yard")));
  const std::string s = "{\"session\":" + json_quoted(text_of(result_of(opened), "session"));
  const std::string on = s + ",\"object\":\"" + k_yard + "\"}";
  const JsonValue library = host.call("animation.library", s + "}");
  CHECK(code_of(library) == 1006);
  CHECK(text_of(at(library, "error"), "message").find("ENGINE_WITH_ANIMATION") !=
        std::string::npos);
  CHECK(code_of(host.call("animation.attach", on)) == 1006);
  CHECK(code_of(host.call("animation.play", on)) == 1006);
  CHECK(code_of(host.call("animation.play", "{\"session\":\"nope\"}")) == 1000);
}

#endif
