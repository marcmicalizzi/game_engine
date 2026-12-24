// End to end: engine-host's `script.types` and `script.check` (roadmap G49; docs/subsystems/
// scripting.md, "Checking a script before it runs") through the real executable over stdio. The
// typed API for one type, for none and for all, and an unknown name refused by name; a script that
// compiles, one that does not as an answer rather than a failed call, one that would edit the
// document and never end checked with the document untouched, a source past the limit refused with
// the limit in the words, and sources nested at the depth allowed and past it; a
// role that may write nothing calling both; and, in a build without the scripting capability,
// neither method in the catalogue. Nothing here opens a device.
//
// That what `script.types` returns loads into Luau's analyser is foundation/scripting's case
// (tests/compile_check_tests.cpp), where the analyser is linked.
#include <core/json/json.h>
#include <core/platform/process.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(ENGINE_CLI_TESTS_SCRIPTING)
#include <foundation/scripting/compile_check.h>

#include <fstream>
#endif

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
    std::string text;
    REQUIRE_MESSAGE(process.read_line(text), "engine-host closed the connection");
    JsonValue response;
    REQUIRE(parse_json(text, response).ok);
    return response;
  }
};

const JsonValue& at(const JsonValue& o, std::string_view key) {
  const JsonValue* v = o.find(key);
  REQUIRE_MESSAGE(v != nullptr, "no '" << std::string(key) << "'");
  return *v;
}

// The row of `method` in the host's catalogue, or null.
const JsonValue* row_of(const JsonValue& catalogue, std::string_view method) {
  const JsonValue& list = at(at(catalogue, "result"), "methods");
  for (usize i = 0; i < list.size(); ++i) {
    if (at(list[i], "name") == JsonValue(method)) return &list[i];
  }
  return nullptr;
}

}  // namespace

#if defined(ENGINE_CLI_TESTS_SCRIPTING)

namespace {

constexpr i64 k_not_found = 1003;
constexpr i64 k_invalid_argument = 1004;
constexpr i64 k_forbidden = 1008;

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

bool flag_of(const JsonValue& o, std::string_view key) {
  bool value = false;
  REQUIRE(at(o, key).get_bool(value));
  return value;
}

u64 number_of(const JsonValue& o, std::string_view key) {
  u64 value = ~u64{0};
  REQUIRE(at(o, key).get_u64(value));
  return value;
}

std::string check_params(const std::string& source) {
  return "{\"source\":" + write_json(JsonValue(source)) + ",\"path\":\"quests/q17.luau\"}";
}

// `depth` of `open`, then `core`, then as many of `close`.
std::string nested(std::string_view open, std::string_view core, std::string_view close,
                   usize depth) {
  std::string out = "local v = ";
  for (usize i = 0; i < depth; ++i)
    out += open;
  out += core;
  for (usize i = 0; i < depth; ++i)
    out += close;
  out += "\nreturn v\n";
  return out;
}

}  // namespace

TEST_CASE("host: script.types and script.check are reads in the catalogue") {
  Host host;
  const JsonValue catalogue = host.call("engine.methods", "{}");
  const JsonValue* types = row_of(catalogue, "script.types");
  REQUIRE(types != nullptr);
  CHECK(flag_of(*types, "read_only"));
  CHECK_FALSE(flag_of(*types, "leaves_files"));
  CHECK(text_of(*types, "params_type") == "engine.host.ScriptTypesParams");
  CHECK(text_of(*types, "result_type") == "engine.host.ScriptTypesResult");
  const JsonValue* check = row_of(catalogue, "script.check");
  REQUIRE(check != nullptr);
  CHECK(flag_of(*check, "read_only"));
  CHECK_FALSE(flag_of(*check, "leaves_files"));
  CHECK(text_of(*check, "params_type") == "engine.host.ScriptCheckParams");
  CHECK(text_of(*check, "result_type") == "engine.host.ScriptCheckResult");
}

TEST_CASE("host: script.types gives the types asked for, and refuses a name no type has") {
  Host host;
  const JsonValue one = host.call("script.types", R"({"types":["engine.doc.Attribution"]})");
  REQUIRE(code_of(one) == 0);
  const std::string attribution = text_of(at(one, "result"), "definitions");
  CHECK(attribution.find("declare engine: {") != std::string::npos);
  CHECK(attribution.find("declare extern type Attribution with") != std::string::npos);
  CHECK(attribution.find("    read actor: string\n") != std::string::npos);
  CHECK(attribution.find("-- engine.scene.Scene ") == std::string::npos);

  // An empty list is the engine API alone, and no list is every type the host has.
  const JsonValue none = host.call("script.types", R"({"types":[]})");
  REQUIRE(code_of(none) == 0);
  const std::string api = text_of(at(none, "result"), "definitions");
  CHECK(api.find("declare engine: {") != std::string::npos);
  CHECK(api.find("declare extern type") == std::string::npos);
  const JsonValue every = host.call("script.types", "{}");
  REQUIRE(code_of(every) == 0);
  const std::string all = text_of(at(every, "result"), "definitions");
  CHECK(all.find("-- engine.doc.Attribution ") != std::string::npos);
  CHECK(all.find("-- engine.scene.Scene ") != std::string::npos);
  CHECK(all.find("-- engine.host.ScriptCheckParams ") != std::string::npos);
  MESSAGE("script.types with no list: " << all.size() << " bytes");

  // One wrong name among right ones refuses the call, and says which.
  const JsonValue unknown =
      host.call("script.types", R"({"types":["engine.doc.Attribution","engine.doc.Atribution"]})");
  CHECK(code_of(unknown) == k_not_found);
  CHECK(text_of(at(unknown, "error"), "message").find("engine.doc.Atribution") !=
        std::string::npos);
}

TEST_CASE("host: script.check says whether a script compiles, and that no types were checked") {
  Host host;
  const JsonValue good = host.call(
      "script.check", check_params("local n = 0\nfor i = 1, 3 do n += i end\nreturn n\n"));
  REQUIRE(code_of(good) == 0);
  const JsonValue& valid = at(good, "result");
  CHECK(flag_of(valid, "ok"));
  CHECK_FALSE(flag_of(valid, "types_checked"));
  CHECK(at(valid, "diagnostics").size() == 0u);
  CHECK(number_of(valid, "left_out") == 0u);
  CHECK(text_of(valid, "path") == "quests/q17.luau");

  // A script nobody named is checked all the same.
  const JsonValue unnamed = host.call("script.check", R"({"source":"return 1"})");
  REQUIRE(code_of(unnamed) == 0);
  CHECK(flag_of(at(unnamed, "result"), "ok"));
  CHECK(text_of(at(unnamed, "result"), "path").empty());

  // A syntax error is what the check found, not a call that failed.
  const JsonValue bad =
      host.call("script.check", check_params("local a = 1\nlocal b = = 2\nreturn a\n"));
  REQUIRE(code_of(bad) == 0);
  const JsonValue& broken = at(bad, "result");
  CHECK_FALSE(flag_of(broken, "ok"));
  CHECK_FALSE(flag_of(broken, "types_checked"));
  REQUIRE(at(broken, "diagnostics").size() == 1u);
  CHECK(number_of(at(broken, "diagnostics")[0], "line") == 2u);
  CHECK_FALSE(text_of(at(broken, "diagnostics")[0], "message").empty());
  CHECK(number_of(broken, "left_out") == 0u);

  // A type error is a program that compiles: `ok`, beside the field that says nobody looked.
  const JsonValue mistyped =
      host.call("script.check", check_params("--!strict\nlocal n: number = \"text\"\nreturn n\n"));
  REQUIRE(code_of(mistyped) == 0);
  CHECK(flag_of(at(mistyped, "result"), "ok"));
  CHECK_FALSE(flag_of(at(mistyped, "result"), "types_checked"));
}

TEST_CASE("host: a checked script changes nothing, and does not run") {
  const test::TempDir tmp("script_check_no_effect");
  REQUIRE(tmp.ok());
  Host host;
  REQUIRE(code_of(host.call("session.open", "{\"path\":" + write_json(JsonValue(tmp.file("doc"))) +
                                                ",\"create\":true}")) == 0);
  REQUIRE(code_of(host.call(
              "doc.apply",
              R"({"session":"s1","commands":[{"kind":"CreateObject","id":"00000000000000100000000000000001","type":"engine.content.AssetProvenance"}],"attribution":{"actor":"e2e","rationale":"one entry"}})")) ==
          0);
  const JsonValue info_before = host.call("session.info", R"({"session":"s1"})");
  const JsonValue journal_before = host.call("doc.journal", R"({"session":"s1"})");
  REQUIRE(number_of(at(journal_before, "result"), "total") == 1u);

  // Run by the console this would take the object out again, and then never end.
  const JsonValue checked = host.call(
      "script.check", check_params("engine.doc.undo({ session = \"s1\" })\nwhile true do end\n"));
  REQUIRE(code_of(checked) == 0);
  CHECK(flag_of(at(checked, "result"), "ok"));

  const JsonValue info_after = host.call("session.info", R"({"session":"s1"})");
  CHECK(at(info_after, "result") == at(info_before, "result"));
  const JsonValue journal_after = host.call("doc.journal", R"({"session":"s1"})");
  CHECK(at(journal_after, "result") == at(journal_before, "result"));
}

TEST_CASE("host: script.check refuses a source past its limit and outlives a deep one") {
  Host host;
  constexpr usize k_limit = usize{1} << 20;
  // At the limit it is read; a byte past it is refused, naming the limit.
  const JsonValue longest = host.call("script.check", check_params(std::string(k_limit, ' ')));
  REQUIRE(code_of(longest) == 0);
  CHECK(flag_of(at(longest, "result"), "ok"));
  const JsonValue past = host.call("script.check", check_params(std::string(k_limit + 1, ' ')));
  CHECK(code_of(past) == k_invalid_argument);
  CHECK(text_of(at(past, "error"), "message").find("1048576") != std::string::npos);

  // The compiler recurses over a source's nesting. Whatever the depth and the construct, the host
  // answers; past the depth a script may have the answer is a diagnostic.
  struct Nesting {
    const char* open;
    const char* core;
    const char* close;
  };
  const Nesting nestings[] = {
      {"(", "1", ")"},
      {"{", "1", "}"},
      {"f(", "1", ")"},
      {"function() return ", "1", " end"},
  };
  for (const Nesting& n : nestings) {
    INFO(std::string(n.open));
    for (const usize depth : {usize{100}, usize{300}, usize{900}}) {
      INFO(depth);
      const JsonValue shallow =
          host.call("script.check", check_params(nested(n.open, n.core, n.close, depth)));
      CHECK(code_of(shallow) == 0);
    }
    const JsonValue deep =
        host.call("script.check", check_params(nested(n.open, n.core, n.close, 20000)));
    REQUIRE(code_of(deep) == 0);
    const JsonValue& refused = at(deep, "result");
    CHECK_FALSE(flag_of(refused, "ok"));
    REQUIRE(at(refused, "diagnostics").size() == 1u);
    CHECK(text_of(at(refused, "diagnostics")[0], "message").find("recursion depth") !=
          std::string::npos);
  }
  CHECK(code_of(host.call("engine.ping", "{}")) == 0);
}

TEST_CASE("host: script.check takes a script nested to the limit and names it to a deeper one") {
  Host host;
  // The block the statement stands in is a level and its expression another, so the parentheses are
  // two fewer than the levels; they stand on line 2.
  constexpr usize k_deepest = static_cast<usize>(scripting::k_max_script_nesting) - 2;
  const std::string first_line = "local a = 1\n";
  const JsonValue deepest =
      host.call("script.check", check_params(first_line + nested("(", "a", ")", k_deepest)));
  REQUIRE(code_of(deepest) == 0);
  CHECK(flag_of(at(deepest, "result"), "ok"));

  const JsonValue past =
      host.call("script.check", check_params(first_line + nested("(", "a", ")", k_deepest + 1)));
  REQUIRE(code_of(past) == 0);
  const JsonValue& refused = at(past, "result");
  CHECK_FALSE(flag_of(refused, "ok"));
  REQUIRE(at(refused, "diagnostics").size() == 1u);
  const JsonValue& diagnostic = at(refused, "diagnostics")[0];
  CHECK(number_of(diagnostic, "line") == 2u);
  const std::string message = text_of(diagnostic, "message");
  INFO(message);
  CHECK(message.find("a script may nest " + std::to_string(scripting::k_max_script_nesting) +
                     " levels") != std::string::npos);
  CHECK(message.find("table.concat") != std::string::npos);
  CHECK(code_of(host.call("engine.ping", "{}")) == 0);
}

TEST_CASE("host: a role that may write nothing calls script.types and script.check") {
  const test::TempDir tmp("script_check_role");
  REQUIRE(tmp.ok());
  const std::string roles = tmp.file("roles.json");
  {
    std::ofstream file(roles, std::ios::binary);
    file << R"({"default_role":"looker","roles":[{"name":"looker","methods":[]}]})";
    REQUIRE(file.good());
  }
  Host host({"--roles", roles, "--actor", "e2e", "--role", "looker"});
  // The role is in force: a write is refused.
  CHECK(code_of(host.call("tunables.set", R"({"name":"scripting.step_budget","value":1000})")) ==
        k_forbidden);
  CHECK(code_of(host.call("script.types", R"({"types":["engine.doc.Attribution"]})")) == 0);
  const JsonValue checked = host.call("script.check", check_params("return 1\n"));
  REQUIRE(code_of(checked) == 0);
  CHECK(flag_of(at(checked, "result"), "ok"));
}

#else

TEST_CASE("host: a build without scripting has neither script.types nor script.check") {
  Host host;
  const JsonValue catalogue = host.call("engine.methods", "{}");
  CHECK(row_of(catalogue, "engine.ping") != nullptr);
  CHECK(row_of(catalogue, "script.types") == nullptr);
  CHECK(row_of(catalogue, "script.check") == nullptr);
}

#endif
