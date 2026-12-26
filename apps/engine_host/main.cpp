// engine-host (docs/plan/02-architecture.md §2.2, ADR-0001): the engine as a headless server.
// JSON-RPC over stdio, one request per line in and one response per line out. The editor, the
// MCP bridge, and engine-cli are clients of this. Beyond the document methods it now serves
// `render.*` over `systems/renderer` (render_methods.cpp) — offscreen, with no window anywhere
// in the process, which is what the Phase 1 exit criterion asks for: agents capture and
// benchmark, and an agent has no display — and the rest of plan 06 §6.9's day-one operations,
// content.build, session.events, engine.budgets, session.run_headless and engine.run_tests
// (ops_methods.cpp). With `--console` it runs a Luau script against the same dispatcher instead of
// serving stdin (console.cpp). It answers `engine.ping` itself, below, because liveness is a
// question about this process rather than about any library it links.
#include "console.h"
#include "host_state.h"
#include "listen.h"
#include "ops_methods.h"
#include "profile_methods.h"
#include "render_methods.h"
#include "script_methods.h"

#include <core/json/json.h>
#include <core/log/host_level_spec.h>
#include <core/log/log.h>
#include <core/platform/cpu_baseline.h>
#include <core/platform/process.h>
#include <core/schema/json_reflect.h>
#include <core/time/time.h>
#include <domain/geometry/cluster_file.h>
#include <domain/protocol/clients.h>
#include <domain/protocol/paths.h>
#include <domain/protocol/rpc.h>
#include <domain/protocol/session.h>
#include <foundation/io/roots.h>
#include <foundation/io/vfs.h>
#include <foundation/net/socket.h>
#include <foundation/tunables/tunables.h>

#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>

// `audio.devices` when this build has the audio capability (ADR-0027); CMakeLists.txt defines the
// switch only when it does, and a minimal build is the proof that the host needs nothing from it.
#if defined(ENGINE_HOST_AUDIO)
#include <domain/audio/protocol.h>
#endif

#if ENGINE_PLATFORM_WINDOWS
#include <fcntl.h>
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif

using namespace engine;

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_host, "host");

const char* k_usage =
    "usage: engine-host [--stdio] [--request <json>] [--mount <scheme>=<dir>[:rw]]...\n"
    "                   [--log <spec>] [--log-json <path>] [--tunables <file>]\n"
    "                   [--roles <file.json>] [--actor <name>] [--role <name>] [--task <id>]\n"
    "                   [--doc <dir> [--create]] [--listen 127.0.0.1:<port>] [--shell <dir>]\n"
    "                   [--root <name>=<dir>[:rw]]...\n"
    "\n"
    "  --stdio          serve JSON-RPC 2.0: one request per line on stdin, one response per\n"
    "                   line on stdout (default)\n"
    "  --request <json> answer one request and exit\n"
    "  --mount          expose a directory as <scheme>://; ':rw' makes it writable\n"
    "  --log <spec>     log levels, e.g. \"info,host=debug\" (stderr shows warnings and up)\n"
    "  --log-json       append every log record as JSON lines to this file\n"
    "  --tunables       load tunable values from a JSON object file\n"
    "  --roles          role configurations (plan 06 section 6.5): what each role may change;\n"
    "                   without it nothing is restricted (content/roles/roles.json)\n"
    "  --actor, --role, --task\n"
    "                   who a call that names no actor, role or task is: its attribution, and\n"
    "                   with --roles the role it is checked as (--role must be in the file)\n"
    "  --doc <dir>      open a session on this document at start, as session.open would; with\n"
    "                   --create, create it when the directory holds none (named --name, else\n"
    "                   after its directory)\n"
    "  --listen <addr>  also serve the protocol over a WebSocket on 127.0.0.1:<port> (or\n"
    "                   localhost:<port>; port 0 picks a free one). Loopback only: any other\n"
    "                   address is refused. Prints one line first, {\"listen\":\"ws://...\",\n"
    "                   \"token\":\"...\",\"shell\":\"http://...\"}; a connection without the "
    "token\n"
    "                   is closed with 1008. The same listener serves the browser shell on GET /\n"
    "                   (docs/subsystems/engine_shell.md). The host serves until its standard\n"
    "                   input closes, as without --listen\n"
    "  --shell <dir>    the shell's static files (default: <bin>/../shell)\n"
    "  --credentials <file.json>  the credentials --listen accepts beside its own token:\n"
    "                   each binds a connection to its actor, role and task (ADR-0069)\n"
    "  --issue-credential <file.json> --name <n> --actor <a> [--role <r>] [--task <t>]\n"
    "                   append a credential to the file, print its token once, and exit\n"
    "  --root <name>=<dir>[:rw]\n"
    "                   a directory a client may name paths under, as <name>://<path>; ':rw'\n"
    "                   lets a client make the host write there. Repeatable. Without any, a\n"
    "                   client reaches --doc (doc://, read) and its out/ (out://, read and\n"
    "                   write) and nothing else; every --mount is a root too\n"
    "                   (docs/subsystems/protocol.md, \"The host's file roots\")\n"
    "\n"
    "       engine-host --console [--script <file.luau>] [--step-budget <n>] [--memory-mb <n>]\n"
    "                   [the options above] [-- <script args>...]\n"
    "\n"
    "  --console        run one Luau script against this host instead of serving JSON-RPC:\n"
    "                   engine.call(method, params) and engine.doc.apply{...} go through the\n"
    "                   dispatcher as requests would (roles, attribution, journal); print is\n"
    "                   stdout. Exit 0 when it ends, 1 on an uncaught error (chunk:line on\n"
    "                   stderr) or a limit, 2 when it cannot start (docs/subsystems/apps.md)\n"
    "  --script <file>  the script; without it, stdin until EOF\n"
    "  --step-budget    Luau safepoints for the whole run (default 100000000; 0: none)\n"
    "  --memory-mb      the script's heap (default 512)\n"
    "  -- <args>        the script's `...`\n"
    "\n"
    "Test hook, not for use (docs/subsystems/apps.md, \"Deadlines\"):\n"
    "  --debug-hang <method>  never answer <method>, and read nothing after it: the host a\n"
    "                         client's deadline exists for, made on purpose\n";

bool next_value(int argc, char** argv, int& i, std::string_view flag, std::string& out) {
  if (i + 1 >= argc) {
    std::fprintf(stderr, "engine-host: %.*s needs a value\n", static_cast<int>(flag.size()),
                 flag.data());
    return false;
  }
  out = argv[++i];
  return true;
}

bool next_u64(int argc, char** argv, int& i, std::string_view flag, u64& out) {
  std::string text;
  if (!next_value(argc, argv, i, flag, text)) return false;
  u64 value = 0;
  bool digits = !text.empty();
  for (const char c : text) {
    if (c < '0' || c > '9' || value > (~u64{0} - 9) / 10) {
      digits = false;
      break;
    }
    value = value * 10 + static_cast<u64>(c - '0');
  }
  if (!digits) {
    std::fprintf(stderr, "engine-host: %.*s expects a whole number, not '%s'\n",
                 static_cast<int>(flag.size()), flag.data(), text.c_str());
    return false;
  }
  out = value;
  return true;
}

// ---- engine.ping -------------------------------------------------------------------------------
//
// Liveness, and nothing else: the process id and how long it has been up. It reads a clock and
// touches no state — no session, no device, no lock — so it can be asked at any time and can never
// itself be the reason a host stops answering.
bool engine_ping(protocol::Context& ctx, protocol::PingResult& out, protocol::RpcError&) {
#if ENGINE_PLATFORM_WINDOWS
  out.pid = static_cast<u32>(::_getpid());
#else
  out.pid = static_cast<u32>(::getpid());
#endif
  const auto* state = static_cast<const host::HostState*>(ctx.app);
  if (state != nullptr) {
    out.uptime_seconds = static_cast<f64>(time::monotonic_ns() - state->started_ns) / 1.0e9;
  }
  return true;
}

// ---- --debug-hang ------------------------------------------------------------------------------
//
// A test hook: the one way to make a host that is alive and never answers on purpose, which is
// what a client's deadline exists for (engine-mcp's `--call-timeout`; apps.md, "Deadlines"). The
// request is recognized before it is dispatched, so the method's handler never runs and the hook
// works for any method, including one this host does not serve. It is listed in `--help` under a
// heading of its own rather than hidden: a flag the binary takes but never mentions is behaviour
// nobody can find, and the heading says what it is for.
bool names_method(std::string_view line, std::string_view method) {
  JsonValue request;
  if (!parse_json(line, request).ok || !request.is_object()) return false;
  const JsonValue* name = request.find("method");
  std::string_view text;
  return name != nullptr && name->get_string(text) && text == method;
}

[[noreturn]] void hang_forever(std::string_view method) {
  ENGINE_LOG_WARN(log_host, "--debug-hang: this request is never answered",
                  log::field("method", method));
  log::flush();
  // Blocked in the kernel, not spinning: nothing ever notifies, and a spurious wake-up waits again.
  // The process ends when a client kills it, which is what the hook is for.
  std::mutex mutex;
  std::condition_variable never;
  std::unique_lock<std::mutex> lock(mutex);
  for (;;)
    never.wait(lock);
}

}  // namespace

int main(int argc, char** argv) {
  engine::platform::require_cpu_baseline();  // ADR-0031, first statement
  const i64 started_ns = time::monotonic_ns();
  std::string request;
  std::string log_spec;
  std::string log_json;
  std::string tunables_file;
  std::string hang_method;
  std::string roles_file;
  std::string credentials_file;  // --credentials (ADR-0069)
  std::string issue_file;        // --issue-credential
  std::string issue_name;
  std::string listen_address;
  std::string doc_dir;
  std::string doc_name;
  std::string shell_dir;
  bool create_doc = false;
  protocol::Policy policy;
  Vector<std::string> mounts;
  Vector<std::string> root_specs;
  bool console = false;
  bool console_only_flag = false;  // a flag that means something only with --console
  host::ConsoleOptions console_options;
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    std::string value;
    if (a == "--stdio") {
      continue;
    } else if (a == "--console") {
      console = true;
    } else if (a == "--script") {
      if (!next_value(argc, argv, i, a, console_options.script)) return 2;
      console_only_flag = true;
    } else if (a == "--step-budget") {
      if (!next_u64(argc, argv, i, a, console_options.step_budget)) return 2;
      console_only_flag = true;
    } else if (a == "--memory-mb") {
      if (!next_u64(argc, argv, i, a, console_options.memory_mb)) return 2;
      if (console_options.memory_mb == 0 || console_options.memory_mb > (u64{1} << 20)) {
        std::fprintf(stderr, "engine-host: --memory-mb must be 1 to 1048576\n");
        return 2;
      }
      console_only_flag = true;
    } else if (a == "--") {
      for (++i; i < argc; ++i)
        console_options.args.push_back(argv[i]);
      console_only_flag = true;
    } else if (a == "--help" || a == "-h") {
      std::fputs(k_usage, stdout);
      return 0;
    } else if (a == "--request") {
      if (!next_value(argc, argv, i, a, request)) return 2;
    } else if (a == "--mount") {
      if (!next_value(argc, argv, i, a, value)) return 2;
      mounts.push_back(value);
    } else if (a == "--log") {
      if (!next_value(argc, argv, i, a, log_spec)) return 2;
    } else if (a == "--log-json") {
      if (!next_value(argc, argv, i, a, log_json)) return 2;
    } else if (a == "--tunables") {
      if (!next_value(argc, argv, i, a, tunables_file)) return 2;
    } else if (a == "--debug-hang") {
      if (!next_value(argc, argv, i, a, hang_method)) return 2;
    } else if (a == "--roles") {
      if (!next_value(argc, argv, i, a, roles_file)) return 2;
    } else if (a == "--actor") {
      if (!next_value(argc, argv, i, a, policy.identity.actor)) return 2;
    } else if (a == "--role") {
      if (!next_value(argc, argv, i, a, policy.identity.role)) return 2;
    } else if (a == "--task") {
      if (!next_value(argc, argv, i, a, policy.identity.task)) return 2;
    } else if (a == "--listen") {
      if (!next_value(argc, argv, i, a, listen_address)) return 2;
    } else if (a == "--doc") {
      if (!next_value(argc, argv, i, a, doc_dir)) return 2;
    } else if (a == "--create") {
      create_doc = true;
    } else if (a == "--name") {
      // One flag, two readers: the credential's name under --issue-credential (ADR-0069), which
      // serves nothing, and otherwise the name --create gives the document.
      if (!next_value(argc, argv, i, a, doc_name)) return 2;
      issue_name = doc_name;
    } else if (a == "--shell") {
      if (!next_value(argc, argv, i, a, shell_dir)) return 2;
    } else if (a == "--credentials") {
      if (!next_value(argc, argv, i, a, credentials_file)) return 2;
    } else if (a == "--issue-credential") {
      if (!next_value(argc, argv, i, a, issue_file)) return 2;
    } else if (a == "--root") {
      // The host's file roots (T174; host_roots.h): one flag, one block.
      if (!next_value(argc, argv, i, a, value)) return 2;
      root_specs.push_back(value);
    } else {
      std::fprintf(stderr, "engine-host: unknown option '%s'\n%s", argv[i], k_usage);
      return 2;
    }
  }
  if (console_only_flag && !console) {
    std::fputs("engine-host: --script, --step-budget, --memory-mb and -- need --console\n", stderr);
    return 2;
  }
  if (console && !request.empty()) {
    std::fputs("engine-host: --console and --request are two ways to run; choose one\n", stderr);
    return 2;
  }
  // The listener's address is checked before anything starts: a non-loopback address is refused
  // outright with the reason (foundation/net/socket.h), never bound and never quietly narrowed.
  u16 listen_port = 0;
  if (!listen_address.empty()) {
    std::string why;
    if (!net::parse_loopback_address(listen_address, listen_port, why)) {
      std::fprintf(stderr, "engine-host: --listen %s: %s\n", listen_address.c_str(), why.c_str());
      return 2;
    }
    if (console) {
      std::fputs("engine-host: --console and --listen are two ways to run; choose one\n", stderr);
      return 2;
    }
  }
  if (create_doc && doc_dir.empty()) {
    std::fputs("engine-host: --create needs --doc\n", stderr);
    return 2;
  }

#if ENGINE_PLATFORM_WINDOWS
  // Responses are bytes; no CRLF translation on the protocol stream.
  (void)_setmode(_fileno(stdout), _O_BINARY);
#endif

  // Logging: everything into the ring for log.tail, warnings and up to stderr, optionally
  // every record to a JSON-lines file. stdout belongs to the protocol.
  log::RingSink ring(2048);
  log::add_sink(&ring);
  log::StreamSink stderr_sink(stderr, log::StreamSink::Format::Text);
  stderr_sink.set_min_level(log::Level::Warn);
  log::add_sink(&stderr_sink);
  std::FILE* json_file = nullptr;
  if (!log_json.empty()) {
#if ENGINE_COMPILER_MSVC
    (void)fopen_s(&json_file, log_json.c_str(), "ab");
#else
    json_file = std::fopen(log_json.c_str(), "ab");
#endif
    if (json_file == nullptr) {
      std::fprintf(stderr, "engine-host: cannot open log file '%s'\n", log_json.c_str());
      return 2;
    }
  }
  log::StreamSink json_sink(json_file != nullptr ? json_file : stderr,
                            log::StreamSink::Format::JsonLines, /*close_on_destroy=*/false);
  if (json_file != nullptr) log::add_sink(&json_sink);
  log::install_assert_hook();
  if (!log_spec.empty()) {
    std::string error;
    if (!log::apply_host_level_spec(log_spec, log::Level::Warn, &error)) {
      std::fprintf(stderr, "engine-host: %s\n", error.c_str());
      return 2;
    }
  }

  io::Vfs vfs;
  for (const std::string& m : mounts) {
    const usize eq = m.find('=');
    if (eq == std::string::npos) {
      std::fprintf(stderr, "engine-host: --mount expects <scheme>=<dir>[:rw]\n");
      return 2;
    }
    std::string_view dir = std::string_view(m).substr(eq + 1);
    bool writable = false;
    if (dir.ends_with(":rw")) {
      writable = true;
      dir.remove_suffix(3);
    }
    const io::Status s = vfs.mount(std::string_view(m).substr(0, eq), dir, writable);
    if (s != io::Status::Ok) {
      std::fprintf(stderr, "engine-host: cannot mount '%s': %s\n", m.c_str(), io::status_name(s));
      return 2;
    }
  }

  if (!tunables_file.empty()) {
    Vector<std::string> problems;
    if (!tunables::load_file(tunables_file.c_str(), &problems)) {
      for (const std::string& p : problems) {
        ENGINE_LOG_WARN(log_host, "tunables file problem", log::field("problem", p));
      }
    }
  }

  // Roles and the default identity (plan 06 §6.5, domain/protocol/policy.h). A roles file that does
  // not read, or a --role it does not have, is a usage error: a host told to restrict calls that
  // quietly restricted nothing would be worse than one that refused to start.
  if (!roles_file.empty()) {
    std::string text;
    if (const io::Status s = io::read_file(roles_file, text); s != io::Status::Ok) {
      std::fprintf(stderr, "engine-host: cannot read roles file '%s': %s\n", roles_file.c_str(),
                   io::status_name(s));
      return 2;
    }
    std::string error;
    if (!policy.load_roles(roles_file, text, error)) {
      std::fprintf(stderr, "engine-host: %s\n", error.c_str());
      return 2;
    }
    if (!policy.identity.role.empty() && policy.find_role(policy.identity.role) == nullptr) {
      std::fprintf(stderr, "engine-host: --role '%s' is not a role of %s\n",
                   policy.identity.role.c_str(), roles_file.c_str());
      return 2;
    }
  }

  // --issue-credential (ADR-0069): the operator's act, never a protocol method. A token is made,
  // its digest appended to the file under --name with --actor, --role and --task, and the token
  // printed once on stdout; nothing is served.
  if (!issue_file.empty()) {
    if (issue_name.empty() || policy.identity.actor.empty()) {
      std::fprintf(stderr, "engine-host: --issue-credential needs --name and --actor\n");
      return 2;
    }
    protocol::Credentials existing;
    std::string text;
    const io::Status read = io::read_file(issue_file, text);
    if (read != io::Status::Ok && read != io::Status::NotFound) {
      std::fprintf(stderr, "engine-host: cannot read '%s': %s\n", issue_file.c_str(),
                   io::status_name(read));
      return 2;
    }
    std::string error;
    if (read == io::Status::Ok && !existing.load(issue_file, text, &policy, error)) {
      std::fprintf(stderr, "engine-host: %s\n", error.c_str());
      return 2;
    }
    protocol::CredentialsFile file = existing.file();
    for (const protocol::Credential& c : file.credentials) {
      if (c.name == issue_name) {
        std::fprintf(stderr, "engine-host: %s already has a credential named '%s'\n",
                     issue_file.c_str(), issue_name.c_str());
        return 2;
      }
    }
    protocol::Credential issued;
    std::string token;
    if (!protocol::make_token(token)) {
      std::fprintf(stderr, "engine-host: the system's secure random source did not answer\n");
      return 2;
    }
    issued.name = issue_name;
    issued.actor = policy.identity.actor;
    issued.role = policy.identity.role;
    issued.task = policy.identity.task;
    issued.token_sha256 = protocol::token_digest(token);
    issued.issued_unix_ms = time::wall_unix_ms();
    file.credentials.push_back(std::move(issued));
    if (const io::Status s = io::write_file(issue_file, write_json(schema::to_json(file)));
        s != io::Status::Ok) {
      std::fprintf(stderr, "engine-host: cannot write '%s': %s\n", issue_file.c_str(),
                   io::status_name(s));
      return 2;
    }
    JsonValue line = JsonValue::object();
    line.set("credential", issue_name);
    line.set("token", token);
    const std::string out = write_json(line, JsonWriteOptions{.pretty = false});
    std::fwrite(out.data(), 1, out.size(), stdout);
    std::fputc('\n', stdout);
    if (policy.identity.role.empty()) {
      std::fprintf(stderr,
                   "engine-host: '%s' names no role, so a connection presenting it may only read "
                   "(ADR-0069); issue it with --role to let it write\n",
                   issue_name.c_str());
    }
    return 0;
  }
  // A role marked human is a person's, and a start line is something any process types (ADR-0072):
  // no host runs in one, in any mode. Issuing a credential for it, above, is how the operator
  // confers it, on the connection that presents the credential.
  if (policy.is_human_role(policy.identity.role)) {
    std::fprintf(stderr,
                 "engine-host: role '%s' is marked human in %s, and no host runs in a person's "
                 "role: a person's role is conferred only by a credential the operator issued "
                 "for it (engine-host --issue-credential <file> --role %s), presented on a "
                 "connection to engine-host --listen --credentials <file>\n",
                 policy.identity.role.c_str(), roles_file.c_str(), policy.identity.role.c_str());
    return 2;
  }
  protocol::Credentials credentials;
  if (!credentials_file.empty()) {
    std::string text;
    if (const io::Status s = io::read_file(credentials_file, text); s != io::Status::Ok) {
      std::fprintf(stderr, "engine-host: cannot read credentials file '%s': %s\n",
                   credentials_file.c_str(), io::status_name(s));
      return 2;
    }
    std::string error;
    if (!credentials.load(credentials_file, text, &policy, error)) {
      std::fprintf(stderr, "engine-host: %s\n", error.c_str());
      return 2;
    }
    if (listen_address.empty()) {
      std::fprintf(stderr, "engine-host: --credentials is for --listen: stdio is the operator's\n");
      return 2;
    }
    // A role this host cannot enforce is never a label (ADR-0069): said once, here, so the operator
    // learns it at start rather than at an agent's first refused write.
    if (const u32 readers = credentials.read_only_count(&policy); readers > 0) {
      std::fprintf(stderr,
                   "engine-host: %u of the %u credentials in '%s' may only read here: they name no "
                   "role%s\n",
                   readers, static_cast<u32>(credentials.file().credentials.size()),
                   credentials_file.c_str(),
                   policy.roles_loaded() ? "" : ", or this host has no --roles to enforce theirs");
    }
  }
  // The host's file roots (domain/protocol/paths.h, ADR-0071): where a client's paths may reach.
  // The operator's --doc and its out/, every --mount and every --root; the shell's directory is
  // served and never written. A document --create makes is made here, by the operator's flag,
  // before the roots are read.
  if (!listen_address.empty() && shell_dir.empty())
    shell_dir = platform::executable_directory() + "/../shell";
  if (create_doc) {
    if (const io::Status s = io::make_directories(doc_dir); s != io::Status::Ok) {
      std::fprintf(stderr, "engine-host: --doc %s: %s\n", doc_dir.c_str(), io::status_name(s));
      return 2;
    }
  }
  io::Roots roots;
  {
    protocol::HostRootsConfig config;
    config.doc_dir = doc_dir;
    config.root_specs = root_specs;
    config.mounts = &vfs;
    config.shell_dir = shell_dir;
    // The host's derived-data folder, the repository's `ddc/` as AGENTS.md finds it; a host with
    // none puts a session's derived data in its document's `out/ddc`.
    config.ddc_dir = geometry::find_ddc_root(platform::executable_directory());
    std::string error;
    if (!protocol::configure_host_roots(roots, config, error)) {
      std::fprintf(stderr, "engine-host: %s\n", error.c_str());
      return 2;
    }
    // The roots' directories, once, for the operator alone: never into the log's ring, which
    // log.tail hands every client (paths.h).
    std::fputs(protocol::describe_host_roots(roots, "engine-host").c_str(), stderr);
  }

  protocol::SessionManager sessions(vfs);
  // Before the host's own document opens: a path a record gains is admitted as it lands
  // (record_paths.h), against the same roots a client's path is.
  sessions.set_roots(&roots);
  // The host's own methods' state reaches their handlers through Context::app (host_state.h): the
  // renderer's device and scenes, and the sessions' runtime worlds. It must outlive the
  // dispatcher. Nothing is created until a call asks for it, so a host that only edits documents
  // never opens a device and never builds a world.
  host::HostState state;
  state.started_ns = started_ns;
  protocol::Dispatcher dispatcher(protocol::Context{&sessions, &ring, nullptr, &state, &policy});
  dispatcher.context().roots = &roots;
  protocol::add_builtin_methods(dispatcher);
  dispatcher.add(protocol::read_only(protocol::method_no_params<protocol::PingResult, &engine_ping>(
      "engine.ping",
      "Liveness: the host's process id and how long it has been up. Touches no state, so it is "
      "answered at once whenever the host is reading requests at all.")));
  host::add_render_methods(dispatcher);
  // content.build, session.events, engine.budgets, session.run_headless, engine.run_tests
  // (ops_methods.h): the rest of plan 06 §6.9's day-one list.
  host::add_ops_methods(dispatcher);
  host::add_profile_methods(dispatcher);
  // script.types and script.check where the scripting capability is built, nothing where it is not.
  host::add_script_methods(dispatcher);
#if defined(ENGINE_HOST_AUDIO)
  audio::register_methods(dispatcher);
#endif
  ENGINE_LOG_INFO(log_host, "engine-host ready",
                  log::field("methods", static_cast<u64>(dispatcher.methods().size())),
                  log::field("mounts", static_cast<u64>(vfs.mounts().size())));

  if (!hang_method.empty()) {
    ENGINE_LOG_WARN(log_host, "--debug-hang is set: a test hook, never for use",
                    log::field("method", hang_method));
  }

  // --doc: a session opened at start on the operator's own document, held by stdio (0) as a
  // client's `session.open` would be, protected as every open document is, and named in --listen's
  // announcement so the shell can be pointed at it. It is opened directly rather than through
  // `session.open`: the operator named it, and `--create` makes a document where no client may.
  std::string doc_session;
  if (!doc_dir.empty()) {
    protocol::SessionOpenParams open;
    open.path = roots.find("doc")->canonical;
    open.create = create_doc;
    open.name = doc_name;
    protocol::RpcError open_error;
    std::string shown;
    (void)roots.portable(open.path, shown);
    const protocol::DocumentGuard guard = protocol::document_guard(roots);
    protocol::Session* opened = sessions.open(open, 0, open_error, {}, shown, &guard);
    if (opened == nullptr) {
      std::fprintf(stderr, "engine-host: --doc %s: %s\n", doc_dir.c_str(),
                   open_error.message.c_str());
      return 2;
    }
    doc_session = opened->id();
  }

  // --listen (protocol::Listener; listen.h is the captures it serves; docs/subsystems/apps.md):
  // the same dispatcher over a loopback WebSocket, beside the stdio loop. Every dispatch, from
  // either side, holds `dispatch_lock`, which is what keeps the host's state single-threaded with a
  // socket in the process; a handler whose work reads none of it lets it go for that work
  // (`protocol::without_dispatch_lock`), so the context names the lock for each request.
  std::mutex dispatch_lock;
  host::HostCaptures captures(state);
  protocol::Listener listen(dispatcher, dispatch_lock, &captures);
  if (credentials.loaded()) listen.set_credentials(&credentials);
  const auto dispatch_held = [&](std::string_view text) {
    std::lock_guard<std::mutex> lock(dispatch_lock);
    protocol::Context& ctx = dispatcher.context();
    ctx.dispatch_lock = &dispatch_lock;
    std::string reply = dispatcher.dispatch_text(text);
    ctx.dispatch_lock = nullptr;
    return reply;
  };
  if (!listen_address.empty()) {
    std::string error;
    if (!listen.start(listen_port, shell_dir, doc_session, error)) {
      std::fprintf(stderr, "engine-host: --listen %s: %s\n", listen_address.c_str(), error.c_str());
      return 2;
    }
    // The first line on stdout, before anything is served, so a client can be started from it.
    const std::string line = listen.announcement();
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
    // The shell's directory is on stderr with the roots, not here: the ring is every client's.
    ENGINE_LOG_INFO(log_host, "listening on loopback", log::field("port", u64{listen.port()}));
  }

  int exit_code = 0;
  if (console) {
    // stdout is the script's `print` now, not the protocol's; the dispatcher is the same one.
    exit_code = host::run_console(dispatcher, console_options);
  } else if (!request.empty()) {
    if (!hang_method.empty() && names_method(request, hang_method)) hang_forever(hang_method);
    const std::string out = dispatch_held(request);
    if (!out.empty()) {
      std::fwrite(out.data(), 1, out.size(), stdout);
      std::fputc('\n', stdout);
    }
  } else {
    std::string line;
    while (std::getline(std::cin, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty()) continue;
      if (!hang_method.empty() && names_method(line, hang_method)) hang_forever(hang_method);
      const std::string out = dispatch_held(line);
      if (!out.empty()) {
        std::fwrite(out.data(), 1, out.size(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
      }
    }
  }
  // Standard input closed: the listener stops before anything it dispatches into goes away.
  listen.stop();
  std::fflush(stdout);
  ENGINE_LOG_INFO(log_host, "engine-host exiting", log::field("sessions", sessions.count()),
                  log::field("scenes", state.render.count()),
                  log::field("worlds", state.ops.count()));
  log::flush();
  log::remove_sink(&json_sink);
  log::remove_sink(&stderr_sink);
  log::remove_sink(&ring);
  if (json_file != nullptr) std::fclose(json_file);
  return exit_code;
}
