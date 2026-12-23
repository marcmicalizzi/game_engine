// End to end: engine-cli sends its one method to a host that is already running (roadmap A77;
// docs/subsystems/apps.md, "engine-cli attached to a running host"). The host is an engine-host
// --listen on a port the system chose, or an in-process server where the case is about what a
// listener that is not a working host does; both bind loopback, and both end with the case. What
// each case's failure would mean is said at the case.
#include <core/json/json.h>
#include <core/platform/process.h>
#include <foundation/net/server.h>
#include <foundation/net/socket.h>
#include <foundation/net/websocket.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iterator>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace engine;

namespace {

const std::string& cli_exe() {
  static const std::string path = test::app_path(ENGINE_APP_PATH);
  return path;
}
const std::string& host_exe() {
  static const std::string path = test::app_path(ENGINE_HOST_PATH);
  return path;
}

const JsonValue& at(const JsonValue& o, std::string_view key) {
  const JsonValue* v = o.is_object() ? o.find(key) : nullptr;
  REQUIRE_MESSAGE(v != nullptr, "no '" << key << "' in " << write_json(o));
  return *v;
}

void write_file(const std::string& path, std::string_view text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
}

std::string read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct Run {
  i32 exit_code = -1;
  std::string out;  // stdout alone, or with stderr in it when `said` ran it
  JsonValue result;
};

// One engine-cli with exactly these arguments: no --host is put in front, since that is one of the
// flags an attached call refuses. `merge` captures stderr with stdout.
Run cli(std::vector<std::string> args, bool merge = false) {
  args.insert(args.begin(), cli_exe());
  std::vector<std::string_view> argv(args.begin(), args.end());
  platform::Process p;
  std::string error;
  Run r;
  REQUIRE_MESSAGE(
      p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error, merge), error);
  p.close_stdin();
  p.read_all(r.out);
  r.exit_code = p.wait();
  if (!r.out.empty()) (void)parse_json(r.out, r.result);
  return r;
}
Run said(std::vector<std::string> args) { return cli(std::move(args), true); }

bool has(const std::string& text, std::string_view part) {
  return text.find(part) != std::string::npos;
}

// An engine-host --listen on a port the system chose, its first line read and its stdin kept: it
// is asked over stdio what it holds, and ends when its stdin closes.
struct ListeningHost {
  platform::Process process;
  std::string announcement;
  std::string url;
  std::string token;
  std::string session;
  u32 next_id = 1;
  bool ok = false;

  explicit ListeningHost(const std::vector<std::string>& flags) {
    std::vector<std::string> args = {host_exe(), "--listen", "127.0.0.1:0", "--root",
                                     test::scratch_root_spec()};
    args.insert(args.end(), flags.begin(), flags.end());
    std::vector<std::string_view> argv(args.begin(), args.end());
    std::string error;
    REQUIRE_MESSAGE(
        process.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error), error);
    ok = true;
    REQUIRE(process.read_line(announcement));
    JsonValue line;
    REQUIRE(parse_json(announcement, line).ok);
    url = std::string(at(line, "listen").as_string());
    token = std::string(at(line, "token").as_string());
    REQUIRE(!token.empty());
    if (const JsonValue* s = line.find("session"); s != nullptr) session = s->as_string();
  }
  ~ListeningHost() { stop(); }
  void stop() {
    if (!ok) return;
    ok = false;
    process.close_stdin();
    CHECK(process.wait() == 0);  // still there until now: no client's exit ended it
  }
  JsonValue stdio(std::string_view method, std::string_view params) {
    REQUIRE(process.write("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id++) +
                          ",\"method\":\"" + std::string(method) +
                          "\",\"params\":" + std::string(params) + "}\n"));
    std::string text;
    REQUIRE(process.read_line(text));
    JsonValue response;
    REQUIRE_MESSAGE(parse_json(text, response).ok, text);
    return at(response, "result");
  }
};

std::string token_line(std::string_view token) {
  JsonValue held = JsonValue::object();
  held.set("token", JsonValue(token));
  return write_json(held, JsonWriteOptions{.pretty = false}) + "\n";
}

std::string node(const char* id, const char* attribution) {
  return std::string(R"("commands":[{"kind":"CreateObject","id":")") + id +
         R"(","type":"engine.world.Node","value":{"position":[1,0,1]}}],"attribution":)" +
         attribution + "}";
}

const char* k_a = "00000000000000100000000000000001";
const char* k_b = "00000000000000100000000000000002";

// Made up here, and long enough that finding it in an output is no accident.
const char* k_unknown = "unknown-to-every-host-0";

// A listener that is not a working host. It counts the upgrades and the messages it is sent and
// notes the token presented; it refuses every connection, or admits it, answers the first message
// and leaves the second unanswered until the case drops the connection.
struct Stand final : net::ServerHandler {
  std::mutex mutex;
  std::condition_variable changed;
  bool admit = false;
  std::string seen;
  u32 upgrades = 0;
  std::vector<std::string> messages;

  void http(const net::HttpRequest&, net::HttpResponse& response) override {
    response = net::http_error(404);
  }
  bool accept(u64, const net::HttpRequest& request, u16& close, std::string& reason) override {
    const std::lock_guard<std::mutex> lock(mutex);
    ++upgrades;
    if (const std::string* token = request.header("x-engine-token")) seen = *token;
    close = net::close_code::k_policy;
    reason = "refused by the test";
    return admit;
  }
  std::string message(u64, std::string_view text) override {
    const std::lock_guard<std::mutex> lock(mutex);
    messages.emplace_back(text);
    changed.notify_all();
    if (messages.size() > 1) return {};
    JsonValue request;
    if (!parse_json(text, request).ok || request.find("id") == nullptr) return {};
    // What engine-view's listener says to engine.ping, which it does not have: an answer, so the
    // connection is admitted.
    return R"({"jsonrpc":"2.0","id":)" + write_json(*request.find("id")) +
           R"(,"error":{"code":-32601,"message":"no such method"}})";
  }
};

}  // namespace

// Fails when an attached call answers with anything but what the same method says over stdio, when
// the token or the address is read wrongly, or when a call leaves the host's session behind it.
TEST_CASE("cli --connect: session.info is the running host's, and the stdio form's but for ids") {
  test::TempDir tmp("engine_cli_attach_info");
  const std::string doc = tmp.file("doc");
  // The stdio form first, on the document the host then opens: one writer at a time.
  const Run made =
      cli({"--host", host_exe(), "--doc", doc, "--create", "--name", "World", "session.info"});
  REQUIRE(made.exit_code == 0);
  ListeningHost host({"--doc", doc});
  const std::string file = tmp.file("token.json");
  write_file(file, token_line(host.token));
  const std::string params = R"({"session":")" + host.session + "\"}";
  const Run asked = cli({"--connect", host.url, "--token-file", file, "session.info", params});
  REQUIRE(asked.exit_code == 0);
  for (const char* same : {"name", "path", "layers", "journal_length", "undo_position"}) {
    CHECK_MESSAGE(at(asked.result, same) == at(made.result, same), same);
  }
  // What differs is whose session it is: the stdio form's was a host's of its own. Nothing of the
  // attached client's stays: it opened no session, so it holds none.
  CHECK(at(asked.result, "session") == JsonValue(host.session));
  CHECK(at(asked.result, "holders") == at(host.stdio("session.info", params), "holders"));
  // The host forgets a client once its close is answered, which can be a moment after the client
  // has exited: asked again until it has, and a client that stayed fails at the last asking.
  usize clients = 1;
  for (int asked_again = 0; asked_again < 600 && clients != 0; ++asked_again) {
    if (asked_again != 0) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    clients = at(host.stdio("client.list", "{}"), "clients").size();
  }
  CHECK(clients == 0);

  // The host's own first line, saved: the address, the token and the session from one file.
  const std::string from = tmp.file("announcement.json");
  write_file(from, host.announcement + "\n");
  const Run again = cli({"--connect-from", from, "session.info"});
  REQUIRE(again.exit_code == 0);
  CHECK(again.result == asked.result);
  // The session is passed to a method that takes none too, as --doc passes it.
  CHECK(cli({"--connect-from", from, "session.list"}).exit_code == 0);

  // One line, and a report: the stdio form's, with the token in neither.
  const std::string report = tmp.file("report.json");
  const Run kept = said({"--connect-from", from, "--compact", "--report", report, "session.info"});
  CHECK(kept.exit_code == 0);
  // One line, however the platform's text mode ends it.
  CHECK(kept.result == asked.result);
  REQUIRE(!kept.out.empty());
  CHECK(kept.out.find('\n') == kept.out.size() - 1);
  JsonValue envelope;
  const std::string written = read_file(report);
  REQUIRE(parse_json(written, envelope).ok);
  CHECK(at(envelope, "method") == JsonValue("session.info"));
  CHECK(at(envelope, "result") == asked.result);
  CHECK_FALSE(has(written, host.token));
  CHECK_FALSE(has(kept.out, host.token));
}

// Fails when a write goes to a host of engine-cli's own instead of the running one, or when the
// identity given on the command line is not the connection's.
TEST_CASE("cli --connect: a write is seen by the next attached read and by the host itself") {
  test::TempDir tmp("engine_cli_attach_write");
  ListeningHost host({"--doc", tmp.file("doc"), "--create"});
  const std::string from = tmp.file("announcement.json");
  write_file(from, host.announcement + "\n");
  const auto call = [&](std::vector<std::string> args) {
    args.insert(args.begin(), {"--connect-from", from});
    return cli(std::move(args));
  };
  const Run wrote = call({"--actor", "shell-user", "--task", "t9", "doc.apply",
                          "{" + node(k_a, R"({"rationale":"from a shell"})")});
  REQUIRE(wrote.exit_code == 0);
  CHECK(at(wrote.result, "committed") == JsonValue(true));
  CHECK(at(call({"doc.objects"}).result, "total") == JsonValue(u32{1}));
  const std::string session = R"({"session":")" + host.session + "\"}";
  CHECK(at(host.stdio("doc.objects", session), "total") == JsonValue(u32{1}));
  const JsonValue journal = host.stdio("doc.journal", session);
  const JsonValue& who = at(at(journal, "patches")[0], "attribution");
  CHECK(at(who, "actor") == JsonValue("shell-user"));
  CHECK(at(who, "task") == JsonValue("t9"));

  // The host's own error, as the stdio form prints one: exit 1, nothing on stdout.
  const Run unknown = call({"no.such.method"});
  CHECK(unknown.exit_code == 1);
  CHECK(unknown.out.empty());
  CHECK(has(said({"--connect-from", from, "no.such.method"}).out, "error -32601"));
}

// Fails when a credential's holder is let in as anybody else, or a refusal comes in engine-cli's
// words instead of the protocol's.
TEST_CASE("cli --connect: an issued credential is its role, and the host refuses it the rest") {
  test::TempDir tmp("engine_cli_attach_credential");
  const std::string roles = tmp.file("roles.json");
  write_file(roles, R"({"default_role":"director","roles":[
    {"name":"director","methods":["*"],"layers":["*"],"object_types":["*"]},
    {"name":"builder","methods":["doc.apply"],"layers":["*"],"object_types":["*"]}]})");
  const std::string credentials = tmp.file("credentials.json");
  std::string printed;
  {
    platform::Process issue;
    const std::string_view argv[] = {
        host_exe(), "--issue-credential", credentials, "--name", "bot", "--actor", "bot", "--role",
        "builder"};
    std::string error;
    REQUIRE_MESSAGE(issue.spawn(argv, &error), error);
    issue.close_stdin();
    REQUIRE(issue.read_line(printed));
    REQUIRE(issue.wait() == 0);
  }
  // The printed line, saved as it is: what --token-file reads.
  const std::string file = tmp.file("bot.json");
  write_file(file, printed + "\n");
  JsonValue issued;
  REQUIRE(parse_json(printed, issued).ok);
  const std::string token(at(issued, "token").as_string());
  ListeningHost host(
      {"--roles", roles, "--credentials", credentials, "--doc", tmp.file("doc"), "--create"});
  const auto args = [&](std::vector<std::string> rest) {
    rest.insert(rest.begin(), {"--connect", host.url, "--token-file", file});
    return rest;
  };
  const std::string session = R"({"session":")" + host.session + "\",";

  const Run listed = cli(args({"client.list"}));
  REQUIRE(listed.exit_code == 0);
  const JsonValue& me = at(listed.result, "clients")[0];
  CHECK(at(me, "credential") == JsonValue("bot"));
  CHECK(at(me, "role") == JsonValue("builder"));
  CHECK_FALSE(has(listed.out, token));
  CHECK(cli(args({"doc.apply", session + node(k_a, R"({"rationale":"mine"})")})).exit_code == 0);

  const Run refused = said(args({"doc.add_layer", session + R"("name":"x"})"}));
  CHECK(refused.exit_code == 1);
  CHECK(has(refused.out, "error 1008"));
  CHECK(has(refused.out, "builder"));
  CHECK_FALSE(has(refused.out, token));
  // Another role on the command line does not get out of the credential's, and the call that was
  // to run in it is not made as the credential instead.
  const Run other = said(args(
      {"--role", "director", "doc.apply", session + node(k_b, R"({"rationale":"not mine"})")}));
  CHECK(other.exit_code == 1);
  CHECK(has(other.out, "error 1008"));
  CHECK(at(host.stdio("doc.objects", R"({"session":")" + host.session + "\"}"), "total") ==
        JsonValue(u32{1}));
}

// Fails when a wrong token is taken for a working connection, when the method goes to a listener
// that refused it, or when the token is printed.
TEST_CASE("cli --connect: a token the listener does not know is refused, and is in no output") {
  test::TempDir tmp("engine_cli_attach_refused");
  const std::string file = tmp.file("token.json");
  write_file(file, token_line(k_unknown));
  {
    ListeningHost host({});
    const std::string report = tmp.file("report.json");
    const Run r =
        said({"--connect", host.url, "--token-file", file, "--report", report, "engine.info"});
    CHECK(r.exit_code == 1);
    CHECK(has(r.out, "refused the connection (1008"));
    CHECK(has(r.out, "names no token or credential"));
    CHECK(has(r.out, "engine.info was not sent"));
    CHECK_FALSE(has(r.out, k_unknown));
    CHECK_FALSE(test::path_exists(report));
  }
  // The same seen from the listener's side: the file's token presented once, and no message.
  Stand stand;
  net::Server server;
  std::string error;
  REQUIRE_MESSAGE(server.start(0, stand, error), error);
  const std::string url = "ws://127.0.0.1:" + std::to_string(server.port()) + "/";
  CHECK(cli({"--connect", url, "--token-file", file, "engine.info"}).exit_code == 1);
  server.stop();
  CHECK(stand.upgrades == 1);
  CHECK(stand.seen == k_unknown);
  CHECK(stand.messages.empty());
}

// Fails when any of these reaches a listener, or is refused without saying which mistake it was.
// The address is a real listener's, so a refusal that came too late would be counted by it.
TEST_CASE("cli --connect: each mistake is refused by name before anything connects") {
  test::TempDir tmp("engine_cli_attach_usage");
  Stand stand;
  net::Server server;
  std::string error;
  REQUIRE_MESSAGE(server.start(0, stand, error), error);
  const std::string port = std::to_string(server.port());
  const std::string url = "ws://127.0.0.1:" + port + "/";
  const std::string file = tmp.file("token.json");
  write_file(file, token_line(k_unknown));
  const auto refused = [&](std::vector<std::string> args, std::string_view name) {
    const Run r = said(std::move(args));
    CHECK_MESSAGE(r.exit_code == 2, r.out);
    CHECK_MESSAGE(has(r.out, name), "no '" << name << "' in: " << r.out);
    CHECK_FALSE(has(r.out, k_unknown));
  };

  // A flag that configures a host engine-cli starts, each named.
  for (const char* flag : {"--host", "--doc", "--name", "--mount", "--root", "--roles"}) {
    refused({"--connect", url, "--token-file", file, flag, "x", "engine.info"},
            std::string(flag) + " configures a host");
  }
  refused({"--create", "--connect", url, "--token-file", file, "engine.info"},
          "--create configures a host");
  refused({"--connect", url, "--token-file", file, "--console", "x.luau"}, "--console runs");

  // Loopback and nothing else, and nothing but the address; what was given is not printed back.
  for (const std::string& bad :
       {std::string("ws://10.0.0.1:") + port + "/", std::string("ws://0.0.0.0:") + port + "/",
        std::string("wss://127.0.0.1:") + port + "/", std::string("127.0.0.1:") + port,
        std::string("ws://127.0.0.1:0/"), std::string("ws://127.0.0.1/"), std::string(),
        url + "?token=" + k_unknown, std::string("ws://") + k_unknown + "@127.0.0.1:" + port}) {
    refused({"--connect", bad, "--token-file", file, "engine.info"},
            "--connect: expected ws://127.0.0.1:<port>/");
  }

  // The token: from a file, and a file that holds one.
  refused({"--connect", url, "engine.info"}, "--connect needs --token-file");
  refused({"--token-file", file, "engine.info"}, "--token-file goes with --connect");
  refused({"--connect", url, "--token", k_unknown, "engine.info"}, "there is no --token");
  refused({"--connect", url, "engine.info", "--token", k_unknown}, "there is no --token");
  refused({"--connect", url, std::string("--token=") + k_unknown, "engine.info"},
          "there is no --token");
  // An option it does not know is named without the value it was given.
  refused({"--connect", url, std::string("--token-file=") + k_unknown, "engine.info"},
          "unknown option '--token-file'");
  refused({"--connect", url, std::string("-token=") + k_unknown, "engine.info"},
          "unknown option '-token'");
  refused({"--connect", url, "--token-file", tmp.file("missing.json"), "engine.info"},
          "missing.json: the file cannot be read");
  refused({"--connect", url, "--token-file", tmp.path(), "engine.info"}, "--token-file");
  const std::string bad = tmp.file("bad.json");
  write_file(bad, "");
  refused({"--connect", url, "--token-file", bad, "engine.info"}, "bad.json: the file is empty");
  for (const std::string& text : {std::string(k_unknown) + "\n", std::string(R"({"token":""})"),
                                  std::string(R"({"token":2})"), std::string(R"(["token"])"),
                                  std::string(R"({"token":"two\r\nlines"})")}) {
    write_file(bad, text);
    refused({"--connect", url, "--token-file", bad, "engine.info"},
            "bad.json: the first line is not one");
  }

  // A line past the bound is refused before it is parsed: this one is a token file but for its
  // length. One of exactly 4096 bytes is read, and refused for what it holds.
  write_file(bad, std::string(R"({"token":")") + k_unknown + "\"}" + std::string(5000, ' ') + "\n");
  refused({"--connect", url, "--token-file", bad, "engine.info"},
          "bad.json: the first line is longer than 4096 bytes");
  write_file(bad, std::string(4096, 'x') + "\n");
  refused({"--connect", url, "--token-file", bad, "engine.info"},
          "bad.json: the first line is not one");

  // The announcement: one that is none, and one that gives what the line gives already.
  const std::string from = tmp.file("from.json");
  for (const std::string& text : {std::string(R"({"listen":1,"token":2})"), std::string("7"),
                                  std::string(R"({"listen":")") + url + "\"}"}) {
    write_file(from, text);
    refused({"--connect-from", from, "engine.info"}, "from.json: the first line is not one");
  }
  // Its two fields the wrong way round: the token is where an address is refused from.
  write_file(from, std::string(R"({"listen":")") + k_unknown + R"(","token":")" + url + "\"}");
  refused({"--connect-from", from, "engine.info"}, "--connect: expected");
  refused({"--connect-from", from, "--token-file", file, "engine.info"}, "do not also pass");
  refused({"--connect-from", from, "--connect", url, "engine.info"}, "do not also pass");
  // No method at all.
  refused({"--connect", url, "--token-file", file}, "usage: engine-cli");

  server.stop();
  CHECK(stand.upgrades == 0);
}

// Fails when a host that is not there is waited for, or is reported as one that answered. The two
// messages checked are the ones a connection refused and a connection lost give; the ten-second
// bound on a listener that takes the connection and says nothing has another ("no answer to the
// upgrade request"), so a wait that ran into it fails here without a clock in the case.
TEST_CASE("cli --connect: a host that has gone, before the call or during it, is said to be gone") {
  test::TempDir tmp("engine_cli_attach_gone");
  const std::string file = tmp.file("token.json");
  {
    ListeningHost host({});
    write_file(file, token_line(host.token));
    const std::vector<std::string> args = {"--connect", host.url, "--token-file", file,
                                           "engine.info"};
    CHECK(cli(args).exit_code == 0);
    const std::string token = host.token;
    host.stop();
    const Run gone = said(args);
    CHECK(gone.exit_code == 2);
    CHECK(has(gone.out, "engine-cli: cannot connect to a host at ws://127.0.0.1:"));
    CHECK_FALSE(has(gone.out, "no answer to the upgrade request"));
    CHECK_FALSE(has(gone.out, token));
  }
  // It goes after it has taken the method: dropped only once the method is known to be there.
  Stand stand;
  stand.admit = true;
  net::Server server;
  std::string error;
  REQUIRE_MESSAGE(server.start(0, stand, error), error);
  const std::string url = "ws://127.0.0.1:" + std::to_string(server.port()) + "/";
  platform::Process p;
  const std::string_view argv[] = {cli_exe(),      "--connect", url,
                                   "--token-file", file,        "engine.info"};
  REQUIRE_MESSAGE(p.spawn(argv, &error, true), error);
  p.close_stdin();
  {
    std::unique_lock<std::mutex> lock(stand.mutex);
    const bool sent = stand.changed.wait_for(lock, std::chrono::minutes(2),
                                             [&] { return stand.messages.size() == 2; });
    CHECK(sent);
  }
  (void)server.drop_connections();
  std::string out;
  p.read_all(out);
  CHECK(p.wait() == 1);
  CHECK(has(out, "closed the connection before it answered engine.info"));
  server.stop();
  REQUIRE(stand.messages.size() == 2);
  CHECK(has(stand.messages[0], "engine.ping"));
  CHECK(has(stand.messages[1], "engine.info"));
}
