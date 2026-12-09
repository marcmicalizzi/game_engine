// engine-mcp (docs/plan/06-agent-tooling.md §6.3, docs/subsystems/apps.md "engine-mcp"): a Model
// Context Protocol server over stdio that spawns one engine-host — or, with --connect, attaches to
// a running one over its loopback WebSocket — and turns curated tools into engine protocol calls.
// stdout belongs to MCP alone; every diagnostic goes to stderr, which an MCP client keeps as the
// server's log. The bridge listens on nothing: attached, it is a client of the host's listener.
#include "bridge.h"

#include <core/json/json.h>
#include <core/log/host_level_spec.h>
#include <core/log/log.h>
#include <core/platform/cpu_baseline.h>
#include <core/platform/process.h>
#include <foundation/net/socket.h>

#include <charconv>
#include <cstdio>
#include <engine_build_stamp.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>

#if ENGINE_PLATFORM_WINDOWS
#include <fcntl.h>
#include <io.h>
#else
#include <csignal>
#endif

using namespace engine;

namespace {

const char* k_usage =
    "usage: engine-mcp [--host <path>] [--host-arg <arg>]... [--mount <scheme>=<dir>[:rw]]...\n"
    "                  [--workspace <dir>] [--actor <name>] [--role <name>] [--task <id>]\n"
    "                  [--roles <file.json>]\n"
    "                  [--call-timeout <seconds>] [--long-call-timeout <seconds>] [--log <spec>]\n"
    "       engine-mcp --connect ws://127.0.0.1:<port>/ --token-file <file> [--workspace <dir>]\n"
    "                  [--actor <name>] [--role <name>] [--task <id>] [--call-timeout ...] ...\n"
    "       engine-mcp --connect-from <file> ...\n"
    "\n"
    "A Model Context Protocol server on stdin/stdout (newline-delimited JSON-RPC 2.0) over one\n"
    "engine-host it starts and owns, or over a running host it attaches to. Register it with an\n"
    "MCP client; see docs/subsystems/apps.md.\n"
    "\n"
    "  --connect <url>      attach to a running host's loopback WebSocket (engine-editor, or\n"
    "                       engine-host --listen) instead of starting one: the same tools, on the\n"
    "                       document its owner has open; the host's journal and scene events "
    "reach\n"
    "                       the MCP client as notifications/resources/updated. Needs\n"
    "                       --token-file. --host, --host-arg, --mount and --roles configure a\n"
    "                       host the bridge starts, so they are refused with it: the host's own\n"
    "                       roles govern\n"
    "  --token-file <file>  a file holding {\"token\":...}: for an agent, the line engine-host\n"
    "                       --issue-credential printed, saved; never the token on the command\n"
    "                       line, where every process of the user can read it (ADR-0069)\n"
    "  --connect-from <file>  {\"listen\":...,\"token\":...[,\"session\":...]} in a file: "
    "--connect\n"
    "                       and the token from it (the host's first stdout line is one, and holds\n"
    "                       the operator's own token: an agent gets a credential instead)\n"
    "  --host <path>        engine-host executable (default: beside engine-mcp)\n"
    "  --host-arg <arg>     appended to engine-host's command line; repeatable\n"
    "  --mount <spec>       forwarded to engine-host; repeatable\n"
    "  --root <spec>        forwarded to engine-host (<name>=<dir>[:rw]): a directory an agent's\n"
    "                       paths may name, as <name>://<path>; repeatable. The workspace is\n"
    "                       always the root workspace://, read and write\n"
    "  --workspace <dir>    where captures, benchmark results and reports are written (default:\n"
    "                       ./mcp-workspace); tools return file:// URIs into it\n"
    "  --actor <name>       the attribution actor of a mutation that names none (default: mcp)\n"
    "  --role <name>        the attribution role of a mutation that names none (default: none);\n"
    "                       with --roles, also the role configuration every call runs in\n"
    "  --task <id>          the attribution task of a mutation that names none (default: none)\n"
    "  --roles <file>       role configurations for the host (content/roles/roles.json): tools\n"
    "                       the role may not call are not offered, and the host refuses its\n"
    "                       writes outside the role's layers, tiles and types\n"
    "  --call-timeout <s>   how long a quick call may go unanswered before the host is taken for\n"
    "                       hung, stopped and replaced on the next call (default: 120; 0: never)\n"
    "  --long-call-timeout <s>  the same for renders, content builds, headless runs and the\n"
    "                       validators (default: 3600; 0: never)\n"
    "  --log <spec>         log levels on stderr, e.g. \"info\" or \"info,mcp=debug\" (default:\n"
    "                       warnings and up)\n"
    "  --version            print the build stamp as one JSON line and exit\n";

std::string utf8(const std::filesystem::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// Seconds as given on the command line — a whole or a decimal number, 0 for no deadline — in
// milliseconds. At most thirty days: a deadline past that is a typo, and a clock's time point that
// far out is where the arithmetic starts to overflow.
bool read_seconds(std::string_view text, u64& milliseconds) {
  f64 seconds = -1.0;
  const std::from_chars_result r = std::from_chars(text.data(), text.data() + text.size(), seconds);
  if (r.ec != std::errc() || r.ptr != text.data() + text.size() || !(seconds >= 0.0) ||
      seconds > 30.0 * 24.0 * 3600.0) {
    return false;
  }
  milliseconds = static_cast<u64>(seconds * 1000.0 + 0.5);
  if (seconds > 0.0 && milliseconds == 0) milliseconds = 1;
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  engine::platform::require_cpu_baseline();  // ADR-0031, first statement
  mcp::BridgeOptions options;
  options.actor = "mcp";
  std::string workspace;
  std::string log_spec;
  std::string connect_url;
  std::string connect_from;
  bool token_given = false;
  // The flags that configure a host the bridge starts, which an attached bridge does not.
  std::string host_flag;
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    auto value = [&](std::string& out) {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "engine-mcp: %s needs a value\n", argv[i]);
        return false;
      }
      out = argv[++i];
      return true;
    };
    if (a == "--help" || a == "-h") {
      std::fputs(k_usage, stdout);
      return 0;
    } else if (a == "--version") {
      std::printf("{\"tool\":\"engine-mcp\",\"commit\":\"%s\",\"dirty\":%s}\n",
                  build_stamp::commit(), build_stamp::dirty() ? "true" : "false");
      return 0;
    } else if (a == "--connect") {
      if (!value(connect_url)) return 2;
    } else if (a == "--token-file") {
      std::string file;
      if (!value(file)) return 2;
      // {"token": ...} and nothing read from the command line: a process's arguments are open to
      // every process of its user, a file can be the operator's alone.
      std::ifstream in(std::filesystem::path(
          std::u8string_view(reinterpret_cast<const char8_t*>(file.data()), file.size())));
      std::string line;
      JsonValue held;
      const JsonValue* token = nullptr;
      if (in && std::getline(in, line) && parse_json(line, held).ok && held.is_object()) {
        token = held.find("token");
      }
      if (token == nullptr || !token->is_string() || token->as_string().empty()) {
        // The file's name and never its contents: they may be a secret, wrongly shaped.
        std::fprintf(stderr,
                     "engine-mcp: --token-file %s: expected one line {\"token\":\"...\"}, as "
                     "engine-host --issue-credential prints it\n",
                     file.c_str());
        return 2;
      }
      options.connect_token = std::string(token->as_string());
      token_given = true;
    } else if (a == "--connect-from") {
      if (!value(connect_from)) return 2;
    } else if (a == "--host") {
      host_flag = "--host";
      if (!value(options.host_path)) return 2;
    } else if (a == "--workspace") {
      if (!value(workspace)) return 2;
    } else if (a == "--actor") {
      if (!value(options.actor)) return 2;
    } else if (a == "--role") {
      if (!value(options.role)) return 2;
    } else if (a == "--task") {
      if (!value(options.task)) return 2;
    } else if (a == "--roles") {
      host_flag = "--roles";
      if (!value(options.roles)) return 2;
    } else if (a == "--call-timeout" || a == "--long-call-timeout") {
      std::string text;
      if (!value(text)) return 2;
      u64& target = a == "--call-timeout" ? options.call_timeout_ms : options.long_call_timeout_ms;
      if (!read_seconds(text, target)) {
        std::fprintf(stderr,
                     "engine-mcp: %.*s takes seconds, from 0 (no deadline) to 2592000; got '%s'\n",
                     static_cast<int>(a.size()), a.data(), text.c_str());
        return 2;
      }
    } else if (a == "--log") {
      if (!value(log_spec)) return 2;
    } else if (a == "--mount") {
      host_flag = "--mount";
      std::string m;
      if (!value(m)) return 2;
      options.mounts.push_back(m);
    } else if (a == "--root") {
      // The host's file roots (T174): one flag, engine-host's spelling, forwarded.
      host_flag = "--root";
      std::string r;
      if (!value(r)) return 2;
      options.roots.push_back(r);
    } else if (a == "--host-arg") {
      host_flag = "--host-arg";
      std::string h;
      if (!value(h)) return 2;
      options.host_args.push_back(h);
    } else {
      std::fprintf(stderr, "engine-mcp: unknown option '%s'\n%s", argv[i], k_usage);
      return 2;
    }
  }
  if (options.actor.empty()) {
    std::fprintf(stderr, "engine-mcp: --actor must not be empty\n");
    return 2;
  }
  // --connect-from: the host's announcement, the one JSON line it printed first.
  if (!connect_from.empty()) {
    if (!connect_url.empty() || token_given) {
      std::fprintf(stderr,
                   "engine-mcp: --connect-from gives the address and the token; do not "
                   "also pass --connect or --token-file\n");
      return 2;
    }
    std::ifstream in(std::filesystem::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(connect_from.data()), connect_from.size())));
    std::string line;
    JsonValue announcement;
    // The file is external input: every field is checked for its kind before it is read, so a line
    // that parses but is not the announcement (an array, a number where the address goes) is this
    // message and exit 2, never an assert.
    const auto text_field = [&announcement](const char* name) {
      const JsonValue* v = announcement.is_object() ? announcement.find(name) : nullptr;
      return v != nullptr && v->is_string() && !v->as_string().empty();
    };
    if (!in || !std::getline(in, line) || !parse_json(line, announcement).ok ||
        !text_field("listen") || !text_field("token")) {
      std::fprintf(stderr,
                   "engine-mcp: --connect-from %s: expected the host's first stdout line, "
                   "{\"listen\":\"ws://127.0.0.1:<port>/\",\"token\":\"...\"}\n",
                   connect_from.c_str());
      return 2;
    }
    connect_url = std::string(announcement.find("listen")->as_string());
    options.connect_token = std::string(announcement.find("token")->as_string());
    if (const JsonValue* s = announcement.find("session"); s != nullptr && s->is_string()) {
      options.connect_session = std::string(s->as_string());
    }
    token_given = true;
  }
  if (!connect_url.empty()) {
    if (!host_flag.empty()) {
      std::fprintf(stderr,
                   "engine-mcp: %s configures a host the bridge starts; with --connect the host is "
                   "already running, with its own roles and mounts\n",
                   host_flag.c_str());
      return 2;
    }
    if (!token_given || options.connect_token.empty()) {
      std::fprintf(stderr,
                   "engine-mcp: --connect needs --token-file, a credential the host's operator "
                   "issued\n");
      return 2;
    }
    // ws://127.0.0.1:<port>/ and nothing else: the listener binds loopback only, and so the bridge
    // connects to loopback only.
    std::string_view url = connect_url;
    std::string why;
    u16 port = 0;
    const bool shaped = url.starts_with("ws://") && url.size() > 5;
    if (shaped) {
      url.remove_prefix(5);
      while (!url.empty() && url.back() == '/')
        url.remove_suffix(1);
    }
    if (!shaped || !net::parse_loopback_address(url, port, why) || port == 0) {
      std::fprintf(stderr, "engine-mcp: --connect %s: %s\n", connect_url.c_str(),
                   why.empty() ? "expected ws://127.0.0.1:<port>/" : why.c_str());
      return 2;
    }
    options.connect_port = port;
  } else if (token_given) {
    std::fprintf(stderr, "engine-mcp: --token-file goes with --connect\n");
    return 2;
  }

#if ENGINE_PLATFORM_WINDOWS
  // Messages are bytes: no CRLF translation either way.
  (void)_setmode(_fileno(stdout), _O_BINARY);
  (void)_setmode(_fileno(stdin), _O_BINARY);
#else
  // A host that has died makes the next write to its stdin a broken pipe. That has to come back
  // as a failed write the bridge reports, not as the signal that would end the bridge with it.
  std::signal(SIGPIPE, SIG_IGN);
#endif

  // Diagnostics to stderr only: stdout is the MCP stream.
  log::StreamSink stderr_sink(stderr, log::StreamSink::Format::Text);
  stderr_sink.set_min_level(log::Level::Warn);
  log::add_sink(&stderr_sink);
  if (!log_spec.empty()) {
    std::string error;
    if (!log::apply_host_level_spec(log_spec, log::Level::Warn, &error)) {
      std::fprintf(stderr, "engine-mcp: %s\n", error.c_str());
      return 2;
    }
    stderr_sink.set_min_level(log::Level::Trace);
  }

  if (options.host_path.empty()) {
    options.host_path = platform::executable_directory() + "/engine-host";
#if ENGINE_PLATFORM_WINDOWS
    options.host_path.append(".exe");
#endif
  }
  {
    std::error_code ec;
    std::filesystem::path dir =
        workspace.empty()
            ? std::filesystem::current_path(ec) / "mcp-workspace"
            : std::filesystem::path(std::u8string_view(
                  reinterpret_cast<const char8_t*>(workspace.data()), workspace.size()));
    const std::filesystem::path absolute = std::filesystem::absolute(dir, ec);
    options.workspace = utf8(ec ? dir : absolute.lexically_normal());
    while (options.workspace.size() > 1 && options.workspace.back() == '/')
      options.workspace.pop_back();
  }
  // Absolute, so that a host started later from anywhere reads the same file.
  if (!options.roles.empty()) {
    std::error_code ec;
    const std::filesystem::path given(std::u8string_view(
        reinterpret_cast<const char8_t*>(options.roles.data()), options.roles.size()));
    const std::filesystem::path absolute = std::filesystem::absolute(given, ec);
    if (!ec) options.roles = utf8(absolute.lexically_normal());
  }

  mcp::Bridge bridge(std::move(options));
  // One writer at a time on stdout: the main loop's answers and, attached, the notifications the
  // socket's reader thread passes on.
  static std::mutex stdout_lock;
  static const auto emit = [](const JsonValue& message) {
    std::string out = write_json(message, JsonWriteOptions{.pretty = false});
    out.push_back('\n');
    const std::lock_guard<std::mutex> lock(stdout_lock);
    std::fwrite(out.data(), 1, out.size(), stdout);
    std::fflush(stdout);
  };
  bridge.set_notify([](const JsonValue& message) { emit(message); });
  std::string error;
  if (!bridge.start(error)) {
    std::fprintf(stderr, "engine-mcp: %s\n", error.c_str());
    log::remove_sink(&stderr_sink);
    return error.starts_with("cannot start engine-host") || error.starts_with("cannot connect") ||
                   (error.starts_with("role '") &&
                    error.find("' is marked human in ") != std::string::npos)
               ? 2
               : 1;
  }

  std::string line;
  while (std::getline(std::cin, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.find_first_not_of(" \t") == std::string::npos) continue;
    const JsonValue response = bridge.handle_text(line);
    if (response.is_null()) continue;
    emit(response);
  }
  // The client closed our input: the session is over. The host exits when its own input ends.
  bridge.shutdown();
  log::flush();
  log::remove_sink(&stderr_sink);
  return 0;
}
