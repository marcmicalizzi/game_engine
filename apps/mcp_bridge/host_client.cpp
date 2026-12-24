// The one engine-host behind the bridge: spawned like engine-cli spawns it, spoken to one
// JSON-RPC line at a time, reaped when its pipes close, and killed when it stops answering.
//
// **Why a reader thread** (docs/subsystems/apps.md, "Deadlines"). A call has to wait for its
// answer with a deadline, so the read of the host's stdout needs a timeout, and a blocking read of
// a pipe has none. The two ways to get one are a read that can be waited on — `poll` on the
// descriptor on POSIX, overlapped I/O on Windows — and a thread that does the blocking read while
// the caller waits on a condition variable with a deadline. Overlapped I/O is not available on the
// pipes `platform::Process` makes: an anonymous pipe (`CreatePipe`) does not support it, and the
// only pipe that does is a *named* one, which is an object in the machine's pipe namespace that
// another local process could open between its creation and ours — a listener in all but name,
// which this bridge must not have (it is stdio on both sides and nothing else). A thread keeps the
// pipe anonymous and gives both platforms one code path: it blocks in the kernel's read (no busy
// loop, no sleep between polls), hands each whole line over under a mutex, and wakes the caller
// through the condition variable, whose `wait_until` is the deadline. One thread per host
// generation, started with the host and joined when the host is reaped.
//
// On a deadline the host is killed, which closes its end of the pipe and so ends the thread's read.
// On Windows the read is also cancelled (`CancelSynchronousIo`), because a process the host started
// inherits that end — `CreateProcess` passes every inheritable handle, and the machine-state
// sampler starts nvidia-smi around a benchmark — and a kill that happened while one ran would
// otherwise leave the join waiting for it. The cancel can miss a thread that was between two reads
// at that instant; the join then waits for the pipe to close, which is when the host's last child
// exits, and nvidia-smi exits on its own.
//
// **Attached** (`--connect`): the same reader thread reads the host's WebSocket instead of a pipe
// (foundation/net's client half), hands each answer over the same way, and passes each
// notification — an event the host pushed — to the event sink at once, so an event never waits
// for a call. The connection is the bridge's but the host is not: a deadline that runs out is
// reported and the connection kept, and stopping closes the connection and nothing else.
#include "bridge.h"

#include <core/json/json.h>
#include <core/log/log.h>
#include <core/platform/thread.h>
#include <foundation/net/websocket.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

#if ENGINE_PLATFORM_WINDOWS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace engine::mcp {

namespace {
ENGINE_LOG_CATEGORY_DEFINE(log_host_client, "mcp.host");
}  // namespace

// ---- deadlines ---------------------------------------------------------------------------------

bool is_long_call(std::string_view method) noexcept {
  // The methods whose time grows with the content or with what was asked for. Everything else is
  // bookkeeping over a document or the host's own state, and a host that takes minutes over it is
  // a host that has stopped. render.unload and render.scenes are in the short class: they release
  // or list what is there, and the release waits only for the frames already submitted.
  // doc.checkpoint and doc.rollback_to copy a whole document into its repository and back out, as
  // save and load copy a world.
  constexpr std::string_view k_long[] = {
      "render.load",       "render.capture",    "render.benchmark",     "render.evaluate",
      "render.compare",    "content.build",     "session.run_headless", "engine.run_tests",
      "session.save_game", "session.load_game", "doc.checkpoint",       "doc.rollback_to"};
  for (const std::string_view m : k_long) {
    if (method == m) return true;
  }
  return false;
}

u64 call_deadline_ms(const BridgeOptions& options, std::string_view method) noexcept {
  return is_long_call(method) ? options.long_call_timeout_ms : options.call_timeout_ms;
}

std::string seconds_text(u64 milliseconds) {
  if (milliseconds % 1000 == 0) return std::to_string(milliseconds / 1000);
  char text[32];
  std::snprintf(text, sizeof(text), "%.3f", static_cast<f64>(milliseconds) / 1000.0);
  std::string s = text;
  while (s.back() == '0')
    s.pop_back();
  return s;
}

namespace {

// The sooner of a deadline, where 0 is none, and a time asked for. Never 0, which would read as
// no deadline at all.
u64 sooner_ms(u64 deadline_ms, u64 asked_ms) noexcept {
  const u64 asked = std::max(asked_ms, u64{1});
  return deadline_ms == 0 ? asked : std::min(deadline_ms, asked);
}

}  // namespace

u64 tool_ceiling_ms(const BridgeOptions& options, std::string_view methods) noexcept {
  u64 ceiling = 0;
  while (!methods.empty()) {
    const usize space = methods.find(' ');
    const std::string_view method = methods.substr(0, space);
    if (!method.empty()) {
      const u64 deadline = call_deadline_ms(options, method);
      if (deadline == 0) return 0;
      ceiling = std::max(ceiling, deadline);
    }
    if (space == std::string_view::npos) break;
    methods.remove_prefix(space + 1);
  }
  // A tool that names no method makes no protocol call; a quick one's deadline stands for it.
  return ceiling != 0 ? ceiling : options.call_timeout_ms;
}

bool read_timeout_s(const JsonValue& value, u64 ceiling_ms, AskedTimeout& out) noexcept {
  f64 seconds = 0.0;
  // Written so that a value that compares with nothing is refused too.
  if (!value.get_f64(seconds) || !(seconds > 0.0)) return false;
  const u64 most = sooner_ms(ceiling_ms, k_longest_call_timeout_ms);
  // Compared before it is converted: a number past an integer's range, or an infinity, is lowered
  // here and never cast. `most` is at most 2,592,000,000, which a double holds exactly.
  const f64 milliseconds = seconds * 1000.0;
  out.lowered = milliseconds > static_cast<f64>(most);
  out.ms = out.lowered ? most : std::max(static_cast<u64>(milliseconds + 0.5), u64{1});
  return true;
}

CallBudget CallBudget::starting(u64 ms, Clock::time_point now) noexcept {
  CallBudget budget;
  budget.total_ms = ms;
  budget.due = now + std::chrono::milliseconds(static_cast<i64>(ms));
  return budget;
}

bool CallBudget::next_deadline_ms(u64 configured_ms, Clock::time_point now,
                                  u64& deadline_ms) const noexcept {
  if (total_ms == 0) {
    deadline_ms = configured_ms;
    return true;
  }
  // Rounded up, so that a budget is not reported a millisecond short of what was asked for.
  const i64 left = std::chrono::ceil<std::chrono::milliseconds>(due - now).count();
  if (left <= 0) return false;
  deadline_ms = sooner_ms(configured_ms, static_cast<u64>(left));
  return true;
}

// ---- the reader --------------------------------------------------------------------------------

// Written by the reader thread, taken by the caller; `mutex` guards everything but `thread`. The
// Process's read side (its stdout handle and its line buffer) belongs to the thread alone while it
// runs, and the write side and the process handle to the caller, so the two never touch the same
// state; the Process is destroyed only after the thread has been joined.
struct HostClient::Socket {
  net::WebSocket ws;
};

struct HostClient::Reader {
  std::mutex mutex;
  std::condition_variable ready;
  Vector<std::string> lines;  // oldest first, from `head`
  u32 head = 0;
  bool end = false;
  std::thread thread;

  // Attached: one message per answer, and notifications to the sink as they come.
  void run_socket(net::WebSocket& ws, EventSink sink, void* user) {
    (void)platform::set_current_thread_name("mcp-host-socket");
    for (;;) {
      net::Message m;
      const bool got = ws.receive(m);
      if (got) {
        JsonValue message;
        if (parse_json(m.data, message).ok && message.is_object() &&
            message.find("id") == nullptr && message.find("method") != nullptr) {
          if (sink != nullptr) sink(user, message);
          continue;
        }
      }
      {
        const std::lock_guard<std::mutex> lock(mutex);
        if (got) {
          lines.push_back(std::move(m.data));
        } else {
          end = true;
        }
      }
      ready.notify_all();
      if (!got) return;
    }
  }

  void run(platform::Process& process) {
    (void)platform::set_current_thread_name("mcp-host-reader");
    std::string line;
    for (;;) {
      const bool got = process.read_line(line);
      {
        const std::lock_guard<std::mutex> lock(mutex);
        if (got) {
          lines.push_back(std::move(line));
        } else {
          end = true;
        }
      }
      ready.notify_all();
      if (!got) return;
      line.clear();
    }
  }
};

HostClient::HostClient() = default;

HostClient::~HostClient() { stop(); }

bool HostClient::connect(const BridgeOptions& options, std::string& error) {
  auto socket = std::make_unique<Socket>();
  // The token as a header, not in the URL: the URL is what logs and errors print.
  const std::pair<std::string, std::string> headers[] = {{"X-Engine-Token", options.connect_token}};
  std::string why;
  u32 refused = 0;
  if (!net::websocket_connect(options.connect_port, "/", headers, socket->ws, why, &refused)) {
    error = "cannot connect to the host at ws://127.0.0.1:" + std::to_string(options.connect_port) +
            "/: " + why;
    return false;
  }
  call_timeout_ms_ = options.call_timeout_ms;
  socket_ = std::move(socket);
  attached_ = true;
  reader_ = std::make_unique<Reader>();
  Reader* reader = reader_.get();
  net::WebSocket* ws = &socket_->ws;
  const EventSink sink = sink_;
  void* user = sink_user_;
  reader_->thread = std::thread([reader, ws, sink, user] { reader->run_socket(*ws, sink, user); });
  ++generation_;
  // A refused token is a handshake that completes and a close that follows: the first call finds
  // it, so the start does one now and says so rather than reporting a working connection.
  // These three calls keep the operator's deadlines, also when a tool call with a `timeout_s` is
  // what connects again: a connection cut short here would be one without the bridge's identity.
  JsonValue pong;
  Error failure;
  if (call("engine.ping", JsonValue(), pong, failure, call_deadline_ms(options, "engine.ping")) !=
      Status::ok) {
    error = "the host at ws://127.0.0.1:" + std::to_string(options.connect_port) +
            "/ refused the bridge: " + failure.message;
    stop();
    return false;
  }
  // Who this client is (protocol.md, "Several clients, one host"): the bridge's actor, role and
  // task become its connection's, so the host's `client.list` names it and a call that names none
  // runs as the agent rather than as the host. Said again on every connection, since an identity
  // is the connection's. A host that predates it answers -32601 and the calls carry their own.
  JsonValue hello = JsonValue::object();
  hello.set("name", "engine-mcp");
  JsonValue who = JsonValue::object();
  who.set("actor", options.actor);
  who.set("role", options.role);
  who.set("task", options.task);
  hello.set("attribution", std::move(who));
  JsonValue identified;
  if (call("client.hello", hello, identified, failure, call_deadline_ms(options, "client.hello")) !=
      Status::ok) {
    ENGINE_LOG_WARN(log_host_client, "the host did not take the bridge's identity",
                    log::field("reason", failure.message));
  }
  // The events the bridge passes on (journal and scene, for every session): subscribed on every
  // connection, since a subscription is the connection's.
  JsonValue params = JsonValue::object();
  JsonValue kinds = JsonValue::array();
  kinds.push_back(JsonValue("journal"));
  kinds.push_back(JsonValue("scene"));
  params.set("kinds", std::move(kinds));
  JsonValue subscribed;
  if (call("session.subscribe", params, subscribed, failure,
           call_deadline_ms(options, "session.subscribe")) != Status::ok) {
    ENGINE_LOG_WARN(log_host_client, "the host would not push its events; none will be passed on",
                    log::field("reason", failure.message));
  }
  ENGINE_LOG_INFO(log_host_client, "attached to a running host",
                  log::field("port", u64{options.connect_port}),
                  log::field("generation", generation_));
  return true;
}

bool HostClient::send_line(std::string_view line) {
  if (socket_ != nullptr) return socket_->ws.send_text(line);
  std::string text(line);
  text.push_back('\n');
  return process_->write(text);
}

bool HostClient::start(const BridgeOptions& options, std::string& error) {
  stop();
  if (options.connect_port != 0) return connect(options, error);
  Vector<std::string_view> argv;
  argv.push_back(options.host_path);
  argv.push_back("--stdio");
  for (const std::string& m : options.mounts) {
    argv.push_back("--mount");
    argv.push_back(m);
  }
  // The host is this agent's alone, so it is told who the agent is: what a call that names no
  // actor, role or task is attributed to, and with a roles file the role it is checked as.
  argv.push_back("--actor");
  argv.push_back(options.actor);
  if (!options.role.empty()) {
    argv.push_back("--role");
    argv.push_back(options.role);
  }
  if (!options.task.empty()) {
    argv.push_back("--task");
    argv.push_back(options.task);
  }
  if (!options.roles.empty()) {
    argv.push_back("--roles");
    argv.push_back(options.roles);
  }
  // The workspace is the host's writable root "workspace" (protocol.md, "The host's file roots"),
  // so the captures, benchmarks, compares, evaluations and builds the bridge names there land where
  // they always have; every other path an agent names is admitted against the roots its operator
  // forwarded (--root) and nothing else.
  const std::string workspace_root =
      options.workspace.empty() ? std::string() : "workspace=" + options.workspace + ":rw";
  if (!workspace_root.empty()) {
    argv.push_back("--root");
    argv.push_back(workspace_root);
  }
  for (const std::string& r : options.roots) {
    argv.push_back("--root");
    argv.push_back(r);
  }
  for (const std::string& a : options.host_args)
    argv.push_back(a);
  auto process = std::make_unique<platform::Process>();
  std::string why;
  if (!process->spawn(std::span<const std::string_view>(argv.data(), argv.size()), &why)) {
    error = "cannot start engine-host at '" + options.host_path + "': " + why;
    return false;
  }
  process_ = std::move(process);
  call_timeout_ms_ = options.call_timeout_ms;
  reader_ = std::make_unique<Reader>();
  Reader* reader = reader_.get();
  platform::Process* host = process_.get();
  reader_->thread = std::thread([reader, host] { reader->run(*host); });
  ++generation_;
  ENGINE_LOG_INFO(log_host_client, "engine-host started", log::field("path", options.host_path),
                  log::field("generation", generation_));
  return true;
}

HostClient::Next HostClient::next_line(std::string& line,
                                       const std::chrono::steady_clock::time_point* due) {
  std::unique_lock<std::mutex> lock(reader_->mutex);
  const auto has = [this] { return reader_->head < reader_->lines.size() || reader_->end; };
  if (due == nullptr) {
    reader_->ready.wait(lock, has);
  } else if (!reader_->ready.wait_until(lock, *due, has)) {
    return Next::timeout;
  }
  if (reader_->head < reader_->lines.size()) {
    line = std::move(reader_->lines[reader_->head++]);
    if (reader_->head == reader_->lines.size()) {
      reader_->lines.clear();
      reader_->head = 0;
    }
    return Next::line;
  }
  return Next::end;
}

void HostClient::join_reader() noexcept {
  if (reader_ == nullptr) return;
  if (socket_ != nullptr) {
    // The socket's reader returns once the socket is shut down, on both systems.
    socket_->ws.socket().shutdown_both();
    if (reader_->thread.joinable()) reader_->thread.join();
    reader_.reset();
    return;
  }
  if (reader_->thread.joinable()) {
#if ENGINE_PLATFORM_WINDOWS
    // See the top of the file: a child of the host may still hold the pipe's write end.
    (void)::CancelSynchronousIo(static_cast<HANDLE>(reader_->thread.native_handle()));
#endif
    reader_->thread.join();
  }
  reader_.reset();
}

void HostClient::stop() {
  if (socket_ != nullptr) {
    // The host is somebody else's: the bridge closes its connection and leaves the host running.
    // **The close only sends** (net.md, "Closing from another thread"; roadmap A70 (3)): the reader
    // is inside `receive` on its own thread, and `WebSocket::close` reads the socket and writes the
    // reader's buffer and close code, so this thread sends the frame, the reader takes the host's
    // echo and ends, and the join comes before the code is read. A host that does not answer
    // within the linger is shut (the one thing another thread may do to the socket) and joined.
    (void)socket_->ws.send_close(net::close_code::k_normal, "engine-mcp is done");
    {
      std::unique_lock<std::mutex> lock(reader_->mutex);
      (void)reader_->ready.wait_for(lock, std::chrono::milliseconds(k_close_linger_ms),
                                    [this] { return reader_->end; });
    }
    join_reader();
    last_close_code_ = socket_->ws.close_code();
    last_close_reason_ = socket_->ws.close_reason();
    socket_.reset();
    ENGINE_LOG_INFO(log_host_client, "detached from the running host",
                    log::field("code", u64{last_close_code_}));
    return;
  }
  if (process_ == nullptr) return;
  process_->close_stdin();
  // A host exits when its input ends, and its output ends with it. One still there after the
  // short deadline is hung, and waiting for it would hang the bridge's own exit with it.
  const auto due = std::chrono::steady_clock::now() +
                   std::chrono::milliseconds(static_cast<i64>(call_timeout_ms_));
  bool ended = false;
  for (std::string ignored;;) {
    const Next next = next_line(ignored, call_timeout_ms_ != 0 ? &due : nullptr);
    if (next == Next::line) continue;
    ended = next == Next::end;
    break;
  }
  if (!ended) {
    ENGINE_LOG_WARN(log_host_client, "engine-host did not exit when its input ended; stopping it",
                    log::field("seconds", seconds_text(call_timeout_ms_)));
    process_->kill();
  }
  const i32 code = process_->wait();
  join_reader();
  ENGINE_LOG_INFO(log_host_client, "engine-host stopped", log::field("exit_code", code));
  process_.reset();
}

void HostClient::reap(Error& error, std::string_view what) {
  if (socket_ != nullptr) {
    // Joined first: a failed send finds the reader still inside `receive`, which writes the code.
    join_reader();
    const u16 code = socket_->ws.close_code();
    const std::string reason = socket_->ws.close_reason();
    last_close_code_ = code;
    last_close_reason_ = reason;
    socket_.reset();
    error.code = -1;
    error.deadline_ms = 0;
    error.message = "the connection to the running host closed (" + std::to_string(code) +
                    (reason.empty() ? std::string() : " " + reason) + "); " + std::string(what) +
                    ". The next call connects again";
    error.data = JsonValue();
    ENGINE_LOG_WARN(log_host_client, "the running host's connection closed",
                    log::field("code", u64{code}), log::field("while", what));
    return;
  }
  // The host's end of a pipe is closed, which a process does by exiting: waiting cannot block for
  // long. The exit code is the only account of the death the bridge will get.
  process_->close_stdin();
  const i32 code = process_->wait();
  join_reader();
  process_.reset();
  error.code = code;
  error.deadline_ms = 0;
  error.message = "engine-host exited";
  if (code == -1) {
    error.message += " (killed by a signal, or its exit code is unknown)";
  } else {
    error.message += " with code " + std::to_string(code);
  }
  error.message += "; ";
  error.message += what;
  error.data = JsonValue();
  ENGINE_LOG_WARN(log_host_client, "engine-host exited", log::field("exit_code", code),
                  log::field("while", what));
}

void HostClient::abandon(Error& error, std::string_view method, u64 deadline_ms) {
  // Alive and silent past the deadline. Killed rather than asked to stop: a host that is not
  // answering is not reading its input either, so closing it would change nothing.
  process_->kill();
  process_->close_stdin();
  const i32 code = process_->wait();  // the kill is asynchronous; this is when the handles go
  join_reader();
  process_.reset();
  error.code = code;
  error.deadline_ms = deadline_ms;
  error.message = "engine-host did not answer " + std::string(method) + " within " +
                  seconds_text(deadline_ms) + " s, so the bridge stopped it";
  error.data = JsonValue();
  ENGINE_LOG_WARN(log_host_client, "engine-host did not answer in time; stopped it",
                  log::field("method", method), log::field("seconds", seconds_text(deadline_ms)));
}

HostClient::Status HostClient::call(std::string_view method, const JsonValue& params,
                                    JsonValue& result, Error& error, u64 deadline_ms) {
  if (!running()) {
    error.code = -1;
    error.message = "engine-host is not running";
    return Status::gone;
  }
  const u64 id = next_id_++;
  JsonValue request = JsonValue::object();
  request.set("jsonrpc", JsonValue("2.0"));
  request.set("id", JsonValue(id));
  request.set("method", JsonValue(method));
  if (!params.is_null()) request.set("params", params);
  const std::string line = write_json(request, JsonWriteOptions{.pretty = false});
  // The deadline starts when the request is sent and covers the whole answer. The write itself has
  // none: a host that answered the previous call is back in its read of the next line, and reads a
  // whole line before it dispatches it, so a hang is always in the dispatch — after the write.
  const auto due =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<i64>(deadline_ms));
  if (!send_line(line)) {
    reap(error, std::string("it would not take the request for ") + std::string(method));
    return Status::gone;
  }
  // The host answers in order and writes nothing else to stdout, so the next line with this id is
  // the answer. A line that is not one is skipped with a warning rather than taken for it.
  for (;;) {
    std::string text;
    const Next next = next_line(text, deadline_ms != 0 ? &due : nullptr);
    if (next == Next::timeout) {
      if (socket_ != nullptr) {
        // Not the bridge's host to stop: say so, and keep the connection. The answer, if it ever
        // comes, has an id no call is waiting for and is dropped below.
        error.code = -1;
        error.deadline_ms = deadline_ms;
        error.left_running = true;
        error.message = "the running host did not answer " + std::string(method) + " within " +
                        seconds_text(deadline_ms) + " s; it is not the bridge's to stop, so it " +
                        "was left running";
        error.data = JsonValue();
        return Status::timed_out;
      }
      abandon(error, method, deadline_ms);
      return Status::timed_out;
    }
    if (next == Next::end) {
      reap(error, std::string("it closed its output before answering ") + std::string(method));
      return Status::gone;
    }
    JsonValue response;
    if (!parse_json(text, response).ok || !response.is_object()) {
      ENGINE_LOG_WARN(log_host_client, "engine-host wrote a line that is not a response",
                      log::field("line", text.substr(0, 200)));
      continue;
    }
    const JsonValue* got = response.find("id");
    u64 got_id = 0;
    if (got == nullptr || !got->get_u64(got_id) || got_id != id) {
      ENGINE_LOG_WARN(log_host_client, "engine-host answered another request",
                      log::field("line", text.substr(0, 200)));
      continue;
    }
    if (const JsonValue* e = response.find("error"); e != nullptr && e->is_object()) {
      i64 code = 0;
      const JsonValue* c = e->find("code");
      if (c == nullptr || !c->get_i64(code)) code = 0;
      error.code = static_cast<i32>(code);
      error.message = text_of(*e, "message");
      const JsonValue* data = e->find("data");
      error.data = data != nullptr ? *data : JsonValue();
      return Status::error;
    }
    const JsonValue* r = response.find("result");
    result = r != nullptr ? *r : JsonValue();
    return Status::ok;
  }
}

}  // namespace engine::mcp
