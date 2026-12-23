// engine-cli (docs/plan/02-architecture.md §2.2): the thin scriptable client. Spawns
// engine-host, optionally opens a document, sends one method call, and prints the result.
// Because sessions persist their journal and undo position on disk, a sequence of separate
// invocations behaves like one editing session. `--console <file>` runs a Luau script against one
// host instead (engine-host --console; docs/subsystems/apps.md, "The console"). `--connect` starts
// no host: the one call goes to a host that is already running, over its loopback WebSocket
// (apps.md, "engine-cli attached to a running host").
#include "../mcp_bridge/attach.h"

#include <core/json/json.h>
#include <core/platform/cpu_baseline.h>
#include <core/platform/process.h>
#include <domain/sim/hash_log.h>
#include <foundation/io/vfs.h>
#include <foundation/net/websocket.h>

#include <cstdio>
#include <ctime>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>

#if ENGINE_PLATFORM_WINDOWS
#include <fcntl.h>
#include <io.h>
#endif

using namespace engine;

namespace {

const char* k_usage =
    "usage: engine-cli [options] <method> [params-json]\n"
    "       engine-cli [options] --console <file.luau | -> [-- <script args>...]\n"
    "       engine-cli --connect ws://127.0.0.1:<port>/ --token-file <file> [--actor <name>]\n"
    "                  [--role <name>] [--task <id>] [--compact] [--report <file>]\n"
    "                  <method> [params-json]\n"
    "       engine-cli --connect-from <file> ... <method> [params-json]\n"
    "       engine-cli --bisect <a.hashlog> <b.hashlog> [<a.capture.json> <b.capture.json>]\n"
    "\n"
    "  --bisect           the divergence bisector, on files and with no host: the first tick,\n"
    "                     phase and tables two state-hash logs differ at, and with two captures\n"
    "                     of that table the entities and fields that differ. Exit 0 when the\n"
    "                     logs agree, 1 when they differ, 2 when a file cannot be read, 4 when\n"
    "                     a comparison would say nothing (an empty log, one cut short, logs of\n"
    "                     different phases, captures of different points)\n"
    "\n"
    "  --host <path>      engine-host executable (default: beside engine-cli)\n"
    "  --doc <dir>        open this document first and pass its session to the method\n"
    "  --create           with --doc: create the document when it does not exist\n"
    "  --name <name>      with --create: the document's name\n"
    "  --mount <spec>     forwarded to engine-host (<scheme>=<dir>[:rw]); repeatable\n"
    "  --root <spec>      forwarded to engine-host (<name>=<dir>[:rw]): a directory a call's\n"
    "                     paths may name, as <name>://<path>; repeatable. --doc is the root\n"
    "                     doc:// and its out/ the writable out://\n"
    "  --roles <file>     forwarded to engine-host: the role configurations calls are checked\n"
    "                     against (content/roles/roles.json)\n"
    "  --actor, --role, --task <value>\n"
    "                     forwarded to engine-host: who a call that names nobody is\n"
    "\n"
    "  --connect <url>    start no host: send the method to one already running (engine-host\n"
    "                     --listen, engine-editor, engine-view --listen) at its loopback\n"
    "                     WebSocket, ws://127.0.0.1:<port>/. Needs --token-file. --host, --doc,\n"
    "                     --create, --name, --mount, --root and --roles configure a host "
    "engine-cli\n"
    "                     starts, and --console runs its script in one, so each is refused with "
    "it;\n"
    "                     --actor, --role and --task say who the connection is (client.hello)\n"
    "  --token-file <file>  a file holding {\"token\":...}: the line engine-host\n"
    "                     --issue-credential printed, saved; never the token on the command line\n"
    "  --connect-from <file>  {\"listen\":...,\"token\":...[,\"session\":...]} in a file: the\n"
    "                     address and the token from it, and the session passed to a method whose\n"
    "                     params name none (the host's first stdout line is one, and holds the\n"
    "                     operator's own token)\n"
    "\n"
    "  --compact          print the result on one line\n"
    "  --report <file>    also write the result to this file as one JSON document, with the\n"
    "                     method and a UTC timestamp around it: a file to send back\n"
    "\n"
    "  --console <file>   run a Luau script against one engine-host (engine-host --console):\n"
    "                     engine.doc.apply{...}, engine.call(method, params), print to stdout;\n"
    "                     '-' reads the script from stdin. The exit code is the host's: 0 the\n"
    "                     script ended, 1 it failed (chunk:line on stderr), 2 it could not start\n"
    "  --step-budget <n>, --memory-mb <n>\n"
    "                     with --console: the script's limits, forwarded to engine-host\n"
    "  -- <args>          with --console: the script's `...`\n"
    "\n"
    "examples:\n"
    "  engine-cli engine.methods\n"
    "  engine-cli gpu.adapters --report adapters.json\n"
    "  engine-cli --doc ./world --create session.info\n"
    "  engine-cli --doc ./world doc.apply "
    "'{\"commands\":[...],\"attribution\":{\"actor\":\"me\"}}'\n"
    "  engine-cli --doc ./world doc.undo\n"
    "  engine-cli --console edit.luau -- ./world\n"
    "  engine-cli --connect ws://127.0.0.1:52341/ --token-file me.json session.list\n"
    "\n"
    "exit codes: 0 the result was printed; 1 the host answered with an error, refused the\n"
    "token or went away before it answered; 2 a usage error, or no host could be started or\n"
    "reached\n";

// One request as JSON-RPC 2.0, on one line.
std::string request_text(u32 id, std::string_view method, JsonValue params) {
  JsonValue request = JsonValue::object();
  request.set("jsonrpc", JsonValue("2.0"));
  request.set("id", JsonValue(id));
  request.set("method", JsonValue(method));
  if (!params.is_null()) request.set("params", std::move(params));
  return write_json(request, JsonWriteOptions{.pretty = false});
}

// The result of an answer, or false with its error on stderr: one reading for a host engine-cli
// started and one it attached to, so the two print alike.
bool take_answer(const JsonValue& response, JsonValue& result) {
  if (const JsonValue* error = response.find("error"); error != nullptr) {
    // Attached, the answer is from whatever listens there: each field's kind is looked at first.
    const bool object = error->is_object();
    const JsonValue* code = object ? error->find("code") : nullptr;
    const JsonValue* message = object ? error->find("message") : nullptr;
    i64 number = 0;
    if (code == nullptr || !code->get_i64(number)) number = 0;
    std::fprintf(stderr, "error %lld: %s\n", static_cast<long long>(number),
                 message != nullptr && message->is_string()
                     ? std::string(message->as_string()).c_str()
                     : "");
    if (const JsonValue* data = object ? error->find("data") : nullptr;
        data != nullptr && !data->is_null()) {
      const std::string text = write_json(*data);
      std::fprintf(stderr, "%s\n", text.c_str());
    }
    return false;
  }
  const JsonValue* r = response.find("result");
  result = r != nullptr ? *r : JsonValue();
  return true;
}

struct Client {
  platform::Process host;
  u32 next_id = 1;

  // Returns false on transport failure or an error response (already printed to stderr).
  bool call(std::string_view method, JsonValue params, JsonValue& result) {
    std::string line = request_text(next_id++, method, std::move(params));
    line.push_back('\n');
    if (!host.write(line)) {
      std::fprintf(stderr, "engine-cli: cannot write to engine-host\n");
      return false;
    }
    std::string response_text;
    if (!host.read_line(response_text)) {
      std::fprintf(stderr, "engine-cli: engine-host closed the connection\n");
      return false;
    }
    JsonValue response;
    const JsonParseResult parsed = parse_json(response_text, response);
    if (!parsed.ok) {
      std::fprintf(stderr, "engine-cli: unreadable response: %s\n%s\n", parsed.message,
                   response_text.c_str());
      return false;
    }
    return take_answer(response, result);
  }
};

// "2026-09-19T07:54:11Z", or an empty string if the clock cannot be read. The report is a file
// somebody mails back weeks later, so it says when it was taken.
std::string utc_now() {
  const std::time_t now = std::time(nullptr);
  if (now == static_cast<std::time_t>(-1)) return {};
  std::tm parts{};
#if defined(_WIN32)
  if (gmtime_s(&parts, &now) != 0) return {};
#else
  if (gmtime_r(&now, &parts) == nullptr) return {};
#endif
  char text[32];
  if (std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &parts) == 0) return {};
  return text;
}

// One JSON document: what was asked, when, and the answer. Generic on purpose — any method's
// result can be sent back this way — and the one it exists for is `gpu.adapters`, whose result
// carries the whole requirements table and a verdict per device on the machine.
bool write_report(const std::string& path, std::string_view method, const JsonValue& result) {
  JsonValue envelope = JsonValue::object();
  envelope.set("tool", JsonValue("engine-cli"));
  envelope.set("method", JsonValue(method));
  const std::string when = utc_now();
  if (!when.empty()) envelope.set("generated_utc", JsonValue(when));
  envelope.set("result", result);
  std::string text = write_json(envelope, JsonWriteOptions{.pretty = true});
  text.push_back('\n');
  std::FILE* file = nullptr;
#if defined(_MSC_VER)
  if (fopen_s(&file, path.c_str(), "wb") != 0) file = nullptr;
#else
  file = std::fopen(path.c_str(), "wb");
#endif
  if (file == nullptr) {
    std::fprintf(stderr, "engine-cli: cannot write report to '%s'\n", path.c_str());
    return false;
  }
  const bool written = std::fwrite(text.data(), 1, text.size(), file) == text.size();
  const bool closed = std::fclose(file) == 0;
  if (!written || !closed) {
    std::fprintf(stderr, "engine-cli: report to '%s' was not fully written\n", path.c_str());
    return false;
  }
  return true;
}

// The result on stdout, then the report: written after the result has printed, so a failure to
// write it never costs the caller the answer it already has. The exit code of the call.
int print_result(std::string_view method, const JsonValue& result, bool compact,
                 const std::string& report_path) {
  std::string text = write_json(result, JsonWriteOptions{.pretty = !compact});
  text.push_back('\n');
  std::fwrite(text.data(), 1, text.size(), stdout);
  std::fflush(stdout);
  return report_path.empty() || write_report(report_path, method, result) ? 0 : 1;
}

// ---- --connect ---------------------------------------------------------------------------------

// A host somebody else runs, spoken to over its loopback WebSocket (apps.md, "engine-cli attached
// to a running host"): one connection for one call, read on this thread, and closed when the call
// is done. The host is not engine-cli's: it is never started, stopped or waited for here.
struct Attached {
  net::WebSocket ws;
  u32 next_id = 1;

  // The next answer to `id`. A message with no id is an event of the host's and is passed over; an
  // answer whose id is null is the host saying it could not read the request, which is this one.
  bool answer(u32 id, JsonValue& response) {
    net::Message m;
    while (ws.receive(m)) {
      const JsonParseResult parsed = parse_json(m.data, response);
      if (!parsed.ok || !response.is_object()) {
        std::fprintf(stderr, "engine-cli: unreadable response: %s\n",
                     parsed.ok ? "not an object" : parsed.message);
        return false;
      }
      const JsonValue* got = response.find("id");
      u64 got_id = 0;
      if (got != nullptr && (got->is_null() || (got->get_u64(got_id) && got_id == id))) return true;
    }
    return false;
  }

  // How the connection ended, in the host's words when it gave any.
  std::string ending() const {
    std::string text = std::to_string(ws.close_code());
    if (!ws.close_reason().empty()) text += ": " + ws.close_reason();
    return text;
  }

  bool call(std::string_view method, JsonValue params, JsonValue& result) {
    const u32 id = next_id++;
    // A send that fails is a connection the host has closed, and the close it sent, still to be
    // read, says why.
    (void)ws.send_text(request_text(id, method, std::move(params)));
    JsonValue response;
    if (!answer(id, response)) {
      if (!ws.open()) {
        std::fprintf(stderr,
                     "engine-cli: the running host closed the connection before it answered "
                     "%s (%s)\n",
                     std::string(method).c_str(), ending().c_str());
      }
      return false;
    }
    return take_answer(response, result);
  }
};

// One method sent to the running host at `port`. `identity` is what --actor, --role and --task
// gave, or null when none was given. Exit 0, 1 or 2 as the usage text says; 2 is the host not
// reached, which is what a host that cannot be started is.
int run_attached(u16 port, const std::string& token, JsonValue identity, std::string_view method,
                 JsonValue params, bool compact, const std::string& report_path) {
  Attached host;
  const std::pair<std::string, std::string> headers[] = {{attach::k_token_header, token}};
  std::string why;
  if (!net::websocket_connect(port, "/", headers, host.ws, why)) {
    std::fprintf(stderr, "engine-cli: cannot connect to a host at ws://127.0.0.1:%u/: %s\n",
                 static_cast<unsigned>(port), why.c_str());
    return 2;
  }
  // A refused token is a handshake that completes and a close that follows (net.md, "The server"),
  // so an empty question goes first and the call only to a host that has let this connection in.
  // Any answer is that, an error too: engine-view's listener has no engine.ping.
  {
    const u32 id = host.next_id++;
    (void)host.ws.send_text(request_text(id, "engine.ping", JsonValue()));
    JsonValue ignored;
    if (!host.answer(id, ignored)) {
      if (!host.ws.open()) {
        const bool refused = host.ws.close_code() == net::close_code::k_policy ||
                             host.ws.close_code() == net::close_code::k_try_again_later;
        std::fprintf(stderr,
                     "engine-cli: the host at ws://127.0.0.1:%u/ %s the connection (%s); "
                     "%s was not sent\n",
                     static_cast<unsigned>(port), refused ? "refused" : "closed",
                     host.ending().c_str(), std::string(method).c_str());
      }
      return 1;
    }
  }
  int exit_code = 1;
  bool known = true;
  if (!identity.is_null()) {
    JsonValue hello = JsonValue::object();
    hello.set("name", JsonValue("engine-cli"));
    hello.set("attribution", std::move(identity));
    JsonValue ignored;
    // Refused is the end of it: the call would otherwise run as somebody the caller did not name.
    known = host.call("client.hello", std::move(hello), ignored);
  }
  JsonValue result;
  if (known && host.call(method, std::move(params), result)) {
    exit_code = print_result(method, result, compact, report_path);
  }
  host.ws.close(net::close_code::k_normal, "engine-cli is done");
  return exit_code;
}

// --console: one engine-host running the script (engine-host --console; apps.md, "The console").
// Its stdout is forwarded a line at a time as the script prints, its stderr is inherited, and its
// exit code is this process's — so what an agent types is one line with a file, and what it reads
// back is the script's own output and the host's verdict. `-` hands this process's stdin over.
int run_console(const Vector<std::string_view>& host_argv, const std::string& script,
                const Vector<std::string>& script_args) {
  Vector<std::string_view> argv;
  for (const std::string_view a : host_argv) {
    if (a != "--stdio") argv.push_back(a);
  }
  argv.push_back("--console");
  const bool from_stdin = script == "-";
  if (!from_stdin) {
    argv.push_back("--script");
    argv.push_back(script);
  }
  if (!script_args.empty()) {
    argv.push_back("--");
    for (const std::string& a : script_args)
      argv.push_back(a);
  }
  platform::Process host;
  std::string error;
  if (!host.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error)) {
    std::fprintf(stderr, "engine-cli: cannot start engine-host at '%s': %s\n",
                 std::string(argv[0]).c_str(), error.c_str());
    return 2;
  }
  if (from_stdin) {
    const std::string source{std::istreambuf_iterator<char>(std::cin),
                             std::istreambuf_iterator<char>()};
    if (!host.write(source)) std::fputs("engine-cli: cannot write to engine-host\n", stderr);
  }
  host.close_stdin();
#if ENGINE_PLATFORM_WINDOWS
  // The script's lines are forwarded as the host wrote them, without a CR the C runtime would add.
  (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
  std::string line;
  while (host.read_line(line)) {
    line.push_back('\n');
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fflush(stdout);
  }
  return host.wait();
}

// `--bisect`: the divergence bisector on files, with no host (domain/sim/hash_log.h; apps.md, "The
// divergence bisector"). Exit 0 when the logs agree row for row, 1 when they differ, 2 when a file
// cannot be read, 4 when the files read but a comparison of them would say nothing
// (`sim::bisect_refusal`, `sim::capture_refusal`: an empty log, a log cut short, logs of different
// shapes, captures of different points). Not 3: an engine binary's 3 is "unavailable here" to the
// apps' end-to-end cases, and it is what the runtime's `abort()` exits with on Windows
// (platform.md), so a refusal on 3 could not be told from a failed assertion.
constexpr int k_exit_bisect_refused = 4;

int run_bisect(int argc, char** argv, int first) {
  const int count = argc - first;
  if (count != 2 && count != 4) {
    std::fputs("engine-cli: --bisect <a.hashlog> <b.hashlog> [<a.capture.json> <b.capture.json>]\n",
               stderr);
    return 2;
  }
  sim::HashLog a;
  sim::HashLog b;
  std::string error;
  if (!a.load(argv[first], &error) || !b.load(argv[first + 1], &error)) {
    std::fprintf(stderr, "engine-cli: %s\n", error.c_str());
    return 2;
  }
  const sim::Divergence d = sim::first_divergence(a, b);
  if (const std::string why = sim::bisect_refusal(a, b, d); !why.empty()) {
    std::fprintf(stderr, "engine-cli: --bisect refused: %s\n", why.c_str());
    return k_exit_bisect_refused;
  }
  JsonValue out = JsonValue::object();
  out.set("diverged", d.found);
  out.set("rows_compared", d.rows_compared);
  out.set("rows_a", d.rows_a);
  out.set("rows_b", d.rows_b);
  out.set("rows_differ", d.rows_differ);
  if (d.found) {
    out.set("tick", d.tick);
    out.set("phase", sim::phase_name(d.phase));
    JsonValue tables = JsonValue::array();
    for (const sim::TableDivergence& t : d.tables) {
      JsonValue row = JsonValue::object();
      row.set("table", t.table);
      if (t.only_in_a) row.set("only_in", "a");
      if (t.only_in_b) row.set("only_in", "b");
      tables.push_back(std::move(row));
    }
    out.set("tables", std::move(tables));
  }
  if (count == 4) {
    sim::Capture ca;
    sim::Capture cb;
    for (int side = 0; side < 2; ++side) {
      std::string text;
      JsonValue value;
      const char* path = argv[first + 2 + side];
      if (io::read_file(path, text) != io::Status::Ok || !parse_json(text, value).ok ||
          !sim::capture_from_json(value, side == 0 ? ca : cb, &error)) {
        std::fprintf(stderr, "engine-cli: %s is not a capture %s\n", path, error.c_str());
        return 2;
      }
    }
    if (const std::string why = sim::capture_refusal(ca, cb, d); !why.empty()) {
      std::fprintf(stderr, "engine-cli: --bisect refused: %s\n", why.c_str());
      return k_exit_bisect_refused;
    }
    u64 differing = 0;
    const sim::CaptureDiff diff = sim::diff_captures(ca, cb, 64, &differing);
    JsonValue entities = JsonValue::array();
    for (const sim::EntityDifference& e : diff.entities) {
      JsonValue row = JsonValue::object();
      row.set("id", e.id);
      if (e.only_in_a) row.set("only_in", "a");
      if (e.only_in_b) row.set("only_in", "b");
      JsonValue fields = JsonValue::array();
      for (const sim::FieldDifference& f : e.fields) {
        JsonValue field = JsonValue::object();
        field.set("field", f.path);
        field.set("a", f.a);
        field.set("b", f.b);
        fields.push_back(std::move(field));
      }
      row.set("fields", std::move(fields));
      entities.push_back(std::move(row));
    }
    JsonValue capture = JsonValue::object();
    capture.set("table", ca.table);
    capture.set("tick", ca.tick);
    capture.set("phase", sim::phase_name(ca.phase));
    capture.set("compared", diff.compared);
    capture.set("differing", differing);
    capture.set("entities", std::move(entities));
    out.set("capture", std::move(capture));
  }
  std::fputs(write_json(out).c_str(), stdout);
  std::fputc('\n', stdout);
  return d.found ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  engine::platform::require_cpu_baseline();  // ADR-0031, first statement
  if (argc >= 2 && std::string_view(argv[1]) == "--bisect") return run_bisect(argc, argv, 2);
  std::string host_path;
  std::string doc_dir;
  std::string doc_name;
  std::string report_path;
  bool create = false;
  bool compact = false;
  Vector<std::string> mounts;
  std::string method;
  std::string params_text;
  // Forwarded to engine-host as they are: the identity and roles in both forms, the console's
  // own flags in the console form.
  Vector<std::string> forwarded;
  std::string console_script;
  bool console = false;
  bool console_only_flag = false;
  Vector<std::string> script_args;
  bool attached = false;  // --connect or --connect-from
  std::string connect_url;
  std::string connect_from;
  std::string token_file;
  // The last flag given that configures a host engine-cli starts, which an attached one is not.
  std::string host_flag;

  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    auto value = [&](std::string& out) {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "engine-cli: %s needs a value\n", argv[i]);
        return false;
      }
      out = argv[++i];
      return true;
    };
    if (a == "--host" || a == "--doc" || a == "--create" || a == "--name" || a == "--mount" ||
        a == "--root" || a == "--roles") {
      host_flag = std::string(a);
    }
    if (a == "--help" || a == "-h") {
      std::fputs(k_usage, stdout);
      return 0;
    } else if (a == "--connect") {
      if (!value(connect_url)) return 2;
      attached = true;
    } else if (a == "--connect-from") {
      if (!value(connect_from)) return 2;
      attached = true;
    } else if (a == "--token-file") {
      if (!value(token_file)) return 2;
    } else if (a == "--token" || a.starts_with("--token=")) {
      // Named, before the method or after it, so that what follows it is never taken for an
      // argument and printed back.
      std::fputs(
          "engine-cli: there is no --token: a command line is readable by every process of its "
          "user. Save the token as {\"token\":\"...\"} and name the file with --token-file\n",
          stderr);
      return 2;
    } else if (a == "--host") {
      if (!value(host_path)) return 2;
    } else if (a == "--doc") {
      if (!value(doc_dir)) return 2;
    } else if (a == "--name") {
      if (!value(doc_name)) return 2;
    } else if (a == "--report") {
      if (!value(report_path)) return 2;
    } else if (a == "--mount") {
      std::string m;
      if (!value(m)) return 2;
      mounts.push_back(m);
    } else if (a == "--roles" || a == "--actor" || a == "--role" || a == "--task" ||
               a == "--root") {
      std::string v;
      if (!value(v)) return 2;
      forwarded.push_back(std::string(a));
      forwarded.push_back(v);
    } else if (a == "--step-budget" || a == "--memory-mb") {
      std::string v;
      if (!value(v)) return 2;
      forwarded.push_back(std::string(a));
      forwarded.push_back(v);
      console_only_flag = true;
    } else if (a == "--console") {
      if (!value(console_script)) return 2;
      console = true;
    } else if (a == "--") {
      for (++i; i < argc; ++i)
        script_args.push_back(argv[i]);
      console_only_flag = true;
    } else if (a == "--create") {
      create = true;
    } else if (a == "--compact") {
      compact = true;
    } else if (!a.empty() && a[0] == '-' && method.empty()) {
      // Up to its '=': no option here takes a value that way, and what was meant for --token-file
      // or a mistyped --token may be the token itself.
      const std::string name(a.substr(0, a.find('=')));
      std::fprintf(stderr, "engine-cli: unknown option '%s'\n%s", name.c_str(), k_usage);
      return 2;
    } else if (method.empty()) {
      method = std::string(a);
    } else if (params_text.empty()) {
      params_text = std::string(a);
    } else {
      std::fprintf(stderr, "engine-cli: unexpected argument '%s'\n%s", argv[i], k_usage);
      return 2;
    }
  }
  if (console_only_flag && !console) {
    std::fputs("engine-cli: --step-budget, --memory-mb and -- need --console\n", stderr);
    return 2;
  }
  if (console && (!method.empty() || !doc_dir.empty() || !report_path.empty())) {
    // The script opens its documents and prints what it wants kept; pass a path as an argument.
    std::fputs(
        "engine-cli: --console runs a script instead of one method: no method, --doc or "
        "--report beside it (pass a document's path to the script after --)\n",
        stderr);
    return 2;
  }
  // --connect: who and where, read and refused before anything is sent (apps.md, "engine-cli
  // attached to a running host"). The flags and the files are engine-mcp's, read by its code.
  u16 connect_port = 0;
  std::string connect_token;
  std::string connect_session;
  if (attached) {
    if (console) {
      std::fputs(
          "engine-cli: --console runs its script inside an engine-host it starts, and a running "
          "host has no method that takes a script: with --connect, send one method a call\n",
          stderr);
      return 2;
    }
    if (!host_flag.empty()) {
      std::fprintf(stderr,
                   "engine-cli: %s configures a host engine-cli starts; with --connect the host is "
                   "already running, with its own documents, roots and roles\n",
                   host_flag.c_str());
      return 2;
    }
    if (!connect_from.empty() && (!connect_url.empty() || !token_file.empty())) {
      std::fputs(
          "engine-cli: --connect-from gives the address and the token; do not also pass --connect "
          "or --token-file\n",
          stderr);
      return 2;
    }
    if (connect_from.empty() && token_file.empty()) {
      std::fputs(
          "engine-cli: --connect needs --token-file, a credential the host's operator issued\n",
          stderr);
      return 2;
    }
    std::string why;
    const bool read = connect_from.empty()
                          ? attach::read_token_file(token_file, connect_token, why)
                          : attach::read_announcement(connect_from, connect_url, connect_token,
                                                      connect_session, why);
    if (!read || !attach::loopback_port(connect_url, connect_port, why)) {
      std::fprintf(stderr, "engine-cli: %s\n", why.c_str());
      return 2;
    }
  } else if (!token_file.empty()) {
    std::fputs("engine-cli: --token-file goes with --connect\n", stderr);
    return 2;
  }
  if (method.empty() && !console) {
    std::fputs(k_usage, stderr);
    return 2;
  }
  // A role marked human is a person's, conferred only by a credential presented on a connection
  // (ADR-0072): engine-cli is the cheapest command an agent has, so it refuses one before any host
  // starts, rather than leave it to the host it would start. The roles file is read here only for
  // that flag; an unreadable one is the host's to report.
  {
    std::string roles_file, role;
    for (u32 i = 0; i + 1 < forwarded.size(); i += 2) {
      if (forwarded[i] == "--roles") roles_file = forwarded[i + 1];
      if (forwarded[i] == "--role") role = forwarded[i + 1];
    }
    std::string text;
    if (!roles_file.empty() && !role.empty()) {
      std::FILE* f = nullptr;
#if defined(_MSC_VER)
      if (fopen_s(&f, roles_file.c_str(), "rb") != 0) f = nullptr;
#else
      f = std::fopen(roles_file.c_str(), "rb");
#endif
      if (f != nullptr) {
        char buffer[4096];
        for (usize n; (n = std::fread(buffer, 1, sizeof(buffer), f)) > 0;)
          text.append(buffer, n);
        std::fclose(f);
      }
    }
    JsonValue roles_json;
    const JsonValue* roles = nullptr;
    if (!text.empty() && parse_json(text, roles_json).ok && roles_json.is_object())
      roles = roles_json.find("roles");
    for (u32 i = 0; roles != nullptr && roles->is_array() && i < roles->size(); ++i) {
      const JsonValue& r = (*roles)[i];
      const JsonValue* name = r.is_object() ? r.find("name") : nullptr;
      const JsonValue* human = r.is_object() ? r.find("human") : nullptr;
      if (name == nullptr || !name->is_string() || name->as_string() != role) continue;
      if (human == nullptr || !human->is_bool() || !human->as_bool()) continue;
      std::fprintf(stderr,
                   "engine-cli: role '%s' is marked human in %s, and no call engine-cli makes "
                   "is a person's: a person's role is conferred only by a credential the operator "
                   "issued for it (engine-host --issue-credential <file> --role %s), presented on "
                   "a connection to engine-host --listen --credentials <file>\n",
                   role.c_str(), roles_file.c_str(), role.c_str());
      return 2;
    }
  }

  JsonValue params;
  if (!params_text.empty()) {
    const JsonParseResult parsed = parse_json(params_text, params);
    if (!parsed.ok) {
      std::fprintf(stderr, "engine-cli: params are not valid JSON: %s (line %u, column %u)\n",
                   parsed.message, parsed.line, parsed.column);
      return 2;
    }
    if (!params.is_object()) {
      std::fprintf(stderr, "engine-cli: params must be a JSON object\n");
      return 2;
    }
  }

  if (attached) {
    // As --doc injects its session: the one the announcement named, where the params name none.
    if (!connect_session.empty()) {
      if (params.is_null()) params = JsonValue::object();
      if (!params.contains("session")) params.set("session", JsonValue(connect_session));
    }
    // --roles and --root are refused above, so what was to be forwarded is the identity.
    JsonValue identity;
    for (u32 i = 0; i + 1 < forwarded.size(); i += 2) {
      if (identity.is_null()) identity = JsonValue::object();
      identity.set(std::string_view(forwarded[i]).substr(2), JsonValue(forwarded[i + 1]));
    }
    return run_attached(connect_port, connect_token, std::move(identity), method, std::move(params),
                        compact, report_path);
  }

  if (host_path.empty()) {
    host_path = platform::executable_directory() + "/engine-host";
#if ENGINE_PLATFORM_WINDOWS
    host_path.append(".exe");
#endif
  }
  Vector<std::string_view> host_argv;
  host_argv.push_back(host_path);
  host_argv.push_back("--stdio");
  for (const std::string& m : mounts) {
    host_argv.push_back("--mount");
    host_argv.push_back(m);
  }
  for (const std::string& f : forwarded)
    host_argv.push_back(f);
  // The document is the operator's, typed on this command line: the host opens it at start and
  // takes it as its "doc" root (and its out/ as "out"), so engine-cli's own session.open below
  // names it as `doc://` like any client (protocol.md, "The host's file roots").
  if (!doc_dir.empty()) {
    host_argv.push_back("--doc");
    host_argv.push_back(doc_dir);
    if (create) host_argv.push_back("--create");
    if (create && !doc_name.empty()) {
      host_argv.push_back("--name");
      host_argv.push_back(doc_name);
    }
  }
  if (console) return run_console(host_argv, console_script, script_args);

  Client client;
  std::string error;
  if (!client.host.spawn(std::span<const std::string_view>(host_argv.data(), host_argv.size()),
                         &error)) {
    std::fprintf(stderr, "engine-cli: cannot start engine-host at '%s': %s\n", host_path.c_str(),
                 error.c_str());
    return 2;
  }

  int exit_code = 0;
  if (!doc_dir.empty()) {
    JsonValue open = JsonValue::object();
    open.set("path", JsonValue("doc://"));
    JsonValue info;
    if (!client.call("session.open", std::move(open), info)) {
      exit_code = 1;
    } else {
      if (params.is_null()) params = JsonValue::object();
      if (!params.contains("session")) params.set("session", *info.find("session"));
    }
  }
  if (exit_code == 0) {
    JsonValue result;
    if (!client.call(method, std::move(params), result)) {
      exit_code = 1;
    } else {
      exit_code = print_result(method, result, compact, report_path);
    }
  }
  client.host.close_stdin();
  const i32 host_exit = client.host.wait();
  if (host_exit != 0 && exit_code == 0) {
    std::fprintf(stderr, "engine-cli: engine-host exited with %d\n", host_exit);
    exit_code = 1;
  }
  return exit_code;
}
