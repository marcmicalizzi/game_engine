// engine-mcp's HostClient and Bridge attached to a running host (`--connect`), driven in process
// against a test's own loopback server (docs/subsystems/net.md, "Closing from another thread";
// docs/subsystems/apps.md, "Deadlines").
#include "../bridge.h"

#include <core/json/json.h>
#include <foundation/net/server.h>
#include <foundation/net/websocket.h>

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace engine;

namespace {

// As much of a host as the bridge's attach asks of one: every request answered with an empty
// result, so `engine.ping`, `client.hello` and `session.subscribe` all succeed. `run_tests`, set
// before the server starts, is the result of `engine.run_tests` instead.
struct AnswerAll final : net::ServerHandler {
  std::atomic<u32> closed_count{0};
  JsonValue run_tests = JsonValue::object();
  void http(const net::HttpRequest&, net::HttpResponse& response) override {
    response = net::http_error(404);
  }
  bool accept(u64, const net::HttpRequest&, u16&, std::string&) override { return true; }
  std::string message(u64, std::string_view text) override {
    JsonValue request;
    if (!parse_json(text, request).ok || request.find("id") == nullptr) return {};
    JsonValue response = JsonValue::object();
    response.set("jsonrpc", JsonValue("2.0"));
    response.set("id", *request.find("id"));
    const bool tests = mcp::text_of(request, "method") == "engine.run_tests";
    response.set("result", tests ? run_tests : JsonValue::object());
    return write_json(response, JsonWriteOptions{.pretty = false});
  }
  void closed(u64) override { closed_count.fetch_add(1); }
};

}  // namespace

// Roadmap A70 (3), from the outside review of 2026-11-29: `stop` closed the socket with
// `WebSocket::close` on the caller's thread while the reader thread was inside `receive` on the
// same socket, and `close` reads the socket and writes the buffer, the code and the reason the
// reader writes too. Now the close only sends (`send_close`), the reader takes the host's echo,
// and the join comes before the code is read. What the code then says is the reader's own account,
// the host's echo: 1000 with no reason, because an echo carries the code alone. The old form always
// ended with the closing thread's own reason written over it ("engine-mcp is done"), or with 1006
// when it had taken the echo from under the reader. The race itself is the thread sanitizer's to
// see (`linux-clang-tsan` with a filter of mcp_bridge), a run not yet made (net.md, "Closing from
// another thread", says what rests on reading meanwhile); this holds the protocol of the close,
// every round of twenty, each its own connection.
TEST_CASE("mcp: an attached bridge's close only sends, and its reader takes the host's echo") {
  AnswerAll host;
  net::Server server;
  std::string error;
  REQUIRE_MESSAGE(server.start(0, host, error), error);
  constexpr u32 k_rounds = 20;
  for (u32 round = 0; round < k_rounds; ++round) {
    mcp::HostClient client;
    mcp::BridgeOptions options;
    options.actor = "mcp-test";
    options.connect_port = server.port();
    options.connect_token = "test-token";
    REQUIRE_MESSAGE(client.start(options, error), error);
    REQUIRE(client.attached());
    client.stop();
    INFO("round " << round << ": " << client.last_close_code() << " '" << client.last_close_reason()
                  << "'");
    CHECK(client.last_close_code() == net::close_code::k_normal);
    CHECK(client.last_close_reason().empty());
    CHECK_FALSE(client.running());
  }
  server.stop();
  CHECK(host.closed_count.load() == k_rounds);
  CHECK(server.connections() == 0);
}

// ---- a call's own time (roadmap A6; docs/subsystems/apps.md, "A shorter time for one call") -----

// Every value against every deadline an operator can set: what comes out is at least a millisecond
// (0 would wait for ever) and never longer than the operator's.
TEST_CASE("mcp: a timeout_s read or spent never passes the operator's deadline") {
  constexpr u64 k_deadlines[] = {0, 1, 500, 120'000, 3'600'000, mcp::k_longest_call_timeout_ms};
  constexpr f64 k_values[] = {1e-300, 1e-9,  0.0004, 0.001,     0.4996,    0.5,  1.0,
                              119.9,  120.0, 121.0,  2592000.0, 2592000.1, 1e19, 1e300};
  for (const u64 deadline : k_deadlines) {
    const u64 most = deadline != 0 ? deadline : mcp::k_longest_call_timeout_ms;
    for (const f64 value : k_values) {
      CAPTURE(deadline);
      CAPTURE(value);
      mcp::AskedTimeout asked;
      REQUIRE(mcp::read_timeout_s(JsonValue(value), deadline, asked));
      CHECK(asked.ms >= 1);
      CHECK(asked.ms <= most);
      CHECK(asked.lowered == (value * 1000.0 > static_cast<f64>(most)));
      // Spent, at the start, part of the way and at the end, by a call of any class.
      const mcp::CallBudget::Clock::time_point start = mcp::CallBudget::Clock::now();
      const mcp::CallBudget budget = mcp::CallBudget::starting(asked.ms, start);
      for (const u64 configured : k_deadlines) {
        for (const u64 spent : {u64{0}, asked.ms / 2, asked.ms - 1}) {
          u64 left = 0;
          REQUIRE(budget.next_deadline_ms(
              configured, start + std::chrono::milliseconds(static_cast<i64>(spent)), left));
          CHECK(left >= 1);
          CHECK(left <= asked.ms - spent);
          CHECK((configured == 0 || left <= configured));
        }
        u64 left = 0;
        CHECK_FALSE(budget.next_deadline_ms(configured, budget.due, left));
        CHECK_FALSE(budget.next_deadline_ms(configured, budget.due + std::chrono::hours(1), left));
      }
    }
  }
  // With no timeout_s every deadline is the operator's, none included.
  for (const u64 configured : k_deadlines) {
    u64 left = 7;
    REQUIRE(mcp::CallBudget().next_deadline_ms(configured, mcp::CallBudget::Clock::now(), left));
    CHECK(left == configured);
  }
  // What is no time above 0.
  mcp::AskedTimeout asked;
  for (const JsonValue& bad : {JsonValue(0), JsonValue(-1), JsonValue(-0.0), JsonValue("5"),
                               JsonValue(true), JsonValue(), JsonValue::array()}) {
    CHECK_FALSE(mcp::read_timeout_s(bad, 1000, asked));
  }

  // A tool's ceiling is the longest deadline among its methods, and none where one has none.
  mcp::BridgeOptions options;
  options.call_timeout_ms = 5000;
  options.long_call_timeout_ms = 9000;
  CHECK(mcp::tool_ceiling_ms(options, "session.list") == 5000);
  CHECK(mcp::tool_ceiling_ms(options, "render.load render.capture") == 9000);
  CHECK(mcp::tool_ceiling_ms(options, "session.list render.capture") == 9000);
  CHECK(mcp::tool_ceiling_ms(options, "") == 5000);
  options.long_call_timeout_ms = 0;
  CHECK(mcp::tool_ceiling_ms(options, "render.capture session.list") == 0);
  CHECK(mcp::tool_ceiling_ms(options, "session.list") == 5000);
}

namespace {

// A host with three methods, behind two tools: `host_info` (engine.info, then engine.ping) and
// `budgets`. It keeps every request it is sent, takes `k_info_ms` over each engine.info, and can be
// told to leave engine.ping unanswered and to take its time over a new connection's client.hello.
struct SlowHost final : net::ServerHandler {
  static constexpr i64 k_info_ms = 500;
  std::mutex mutex;
  std::vector<std::string> requests;
  bool silent_ping = false;
  i64 hello_ms = 0;

  void http(const net::HttpRequest&, net::HttpResponse& response) override {
    response = net::http_error(404);
  }
  bool accept(u64, const net::HttpRequest&, u16&, std::string&) override { return true; }
  std::string message(u64, std::string_view text) override {
    JsonValue request;
    if (!parse_json(text, request).ok || request.find("id") == nullptr) return {};
    const std::string method = mcp::text_of(request, "method");
    bool silent = false;
    i64 pause_ms = method == "engine.info" ? k_info_ms : 0;
    {
      const std::lock_guard<std::mutex> lock(mutex);
      requests.emplace_back(text);
      silent = silent_ping && method == "engine.ping";
      if (method == "client.hello") pause_ms = hello_ms;
    }
    if (silent) return {};
    if (pause_ms != 0) std::this_thread::sleep_for(std::chrono::milliseconds(pause_ms));
    JsonValue result = JsonValue::object();
    if (method == "engine.methods") {
      JsonValue methods = JsonValue::array();
      for (const char* name : {"engine.info", "engine.ping", "engine.budgets"}) {
        JsonValue m = JsonValue::object();
        m.set("name", JsonValue(name));
        methods.push_back(std::move(m));
      }
      result.set("methods", std::move(methods));
    }
    JsonValue response = JsonValue::object();
    response.set("jsonrpc", JsonValue("2.0"));
    response.set("id", *request.find("id"));
    response.set("result", std::move(result));
    return write_json(response, JsonWriteOptions{.pretty = false});
  }

  void leave_ping_unanswered(bool on) {
    const std::lock_guard<std::mutex> lock(mutex);
    silent_ping = on;
  }
  void take_over_hello(i64 milliseconds) {
    const std::lock_guard<std::mutex> lock(mutex);
    hello_ms = milliseconds;
  }
  // The last request for `method`, as it was sent; empty when there was none.
  std::string last(std::string_view method) {
    const std::lock_guard<std::mutex> lock(mutex);
    const std::string named = "\"method\":\"" + std::string(method) + "\"";
    for (usize i = requests.size(); i > 0; --i) {
      if (requests[i - 1].find(named) != std::string::npos) return requests[i - 1];
    }
    return {};
  }
};

JsonValue call_tool(mcp::Bridge& bridge, const std::string& name, const std::string& arguments) {
  const JsonValue response = bridge.handle_text(
      "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"" + name +
      "\",\"arguments\":" + arguments + "}}");
  const JsonValue* result = response.find("result");
  REQUIRE_MESSAGE(result != nullptr, write_json(response));
  return *result;
}

}  // namespace

// `host_info` makes two calls. The first takes half a second of the call's six and the second is
// never answered: what the second waited for is what the first left, by the bridge's own account,
// so no clock is read here and a loaded machine only makes it less, down to a second call that is
// not sent, which waited 0 and is the same proof. The bound is 6 less the half second, with a tenth
// for a sleep that ends early; a budget given anew to each call would say 6. What is left to a
// stall is engine.info's own answer: an in-process round trip with 5.5 s to spare.
TEST_CASE("mcp: a tool of several calls spends one timeout_s over all of them") {
  SlowHost host;
  net::Server server;
  std::string error;
  REQUIRE_MESSAGE(server.start(0, host, error), error);
  mcp::BridgeOptions options;
  options.actor = "mcp-test";
  options.connect_port = server.port();
  options.connect_token = "test-token";
  options.call_timeout_ms = 60'000;
  options.long_call_timeout_ms = 60'000;
  {
    mcp::Bridge bridge(options);
    REQUIRE_MESSAGE(bridge.start(error), error);
    const u32 generation = bridge.host().generation();

    host.leave_ping_unanswered(true);
    const JsonValue late = call_tool(bridge, "host_info", R"({"timeout_s":6})");
    CHECK(mcp::bool_of(late, "isError"));
    const JsonValue* data = late.find("structuredContent");
    REQUIRE(data != nullptr);
    const JsonValue* failed = data->find("error");
    REQUIRE(failed != nullptr);
    CHECK(mcp::text_of(*failed, "method") == "engine.ping");
    CHECK(mcp::bool_of(*failed, "timed_out"));
    CHECK(mcp::real_of(*failed, "timeout_s") == 6.0);
    const bool sent_late = failed->find("seconds") != nullptr;
    const f64 waited = mcp::real_of(*failed, "seconds");
    CHECK(waited <= 5.6);
    // The host is not the bridge's: it was left running, on the connection it had.
    const std::string hint = mcp::text_of(*failed, "hint");
    if (sent_late) {
      CHECK(hint.find("still working on it") != std::string::npos);
    } else {
      MESSAGE(
          "engine.info used the call's whole timeout_s: engine.ping was not sent, and the hint "
          "was not read");
    }
    CHECK(bridge.host().running());

    // The next call has no timeout_s and none of the last one's: it is answered as ever.
    host.leave_ping_unanswered(false);
    const JsonValue plain = call_tool(bridge, "host_info", "{}");
    CHECK_FALSE(mcp::bool_of(plain, "isError"));
    CHECK(bridge.host().generation() == generation);

    // The host is sent the tool's own arguments and never the bridge's.
    const JsonValue budgets = call_tool(bridge, "budgets", R"({"timeout_s":1e9})");
    CHECK_FALSE(mcp::bool_of(budgets, "isError"));
    const std::string sent = host.last("engine.budgets");
    CHECK(sent.find("\"params\":{}") != std::string::npos);
    CHECK(sent.find("timeout") == std::string::npos);
    const JsonValue* applied = budgets.find("structuredContent");
    REQUIRE(applied != nullptr);
    CHECK(mcp::real_of(*applied, "timeout_s_applied") == 60.0);

    // A connection made again inside a call is not taken from the call's time: the host takes 3.5 s
    // over the new connection's client.hello, and a call given 3 s is still answered. Load makes
    // the first longer, which is no matter; the call has its 3 s for one in-process round trip.
    host.take_over_hello(3500);
    bridge.host().stop();
    const JsonValue again = call_tool(bridge, "budgets", R"({"timeout_s":3})");
    CHECK_FALSE(mcp::bool_of(again, "isError"));
    CHECK(bridge.host().generation() == generation + 1);
  }
  server.stop();
}

// Roadmap C85: a host at version 1 of `RunTestsResult` answers `ok` over a tissue body it did not
// check whole and sends no `outcome`, so the tool must not read that `ok` as a pass.
TEST_CASE("mcp: run_tests is not OK from a host that reports no outcome") {
  const mcp::ToolDef* tool = nullptr;
  for (const mcp::ToolDef& one : mcp::tool_table())
    if (std::string_view(one.name) == "run_tests") tool = &one;
  REQUIRE(tool != nullptr);
  struct Answer {
    const char* result;
    const char* starts;
    bool reported;
  };
  for (const Answer& answer :
       {Answer{R"({"ok":true,"checks":[],"passed":3,"failed":0,"errors":0,"warnings":0,)"
               R"("skipped":1})",
               "OUTCOME NOT REPORTED: 3 passed, 0 failed", false},
        Answer{R"({"ok":false,"checks":[],"passed":2,"failed":1,"errors":1,"warnings":0,)"
               R"("skipped":1})",
               "FAILED: 2 passed, 1 failed", false},
        // A host that contradicts itself: its `ok` is not a pass beside another outcome.
        Answer{R"({"ok":true,"outcome":"not_checked","checks":[],"passed":3,"failed":0,)"
               R"("errors":0,"warnings":0,"skipped":1})",
               "OUTCOME NOT UNDERSTOOD (not_checked): 3 passed, 0 failed", true},
        Answer{R"({"ok":true,"outcome":"pass","checks":[],"passed":3,"failed":0,"errors":0,)"
               R"("warnings":0,"skipped":1})",
               "OK: 3 passed, 0 failed", true}}) {
    AnswerAll host;
    REQUIRE(parse_json(answer.result, host.run_tests).ok);
    net::Server server;
    std::string error;
    REQUIRE_MESSAGE(server.start(0, host, error), error);
    mcp::BridgeOptions options;
    options.actor = "mcp-test";
    options.connect_port = server.port();
    options.connect_token = "test-token";
    mcp::ToolOutcome out;
    {
      // Not started: the call connects, and the tool needs no schema of the host.
      mcp::Bridge bridge(options);
      tool->run(bridge, JsonValue::object(), out);
    }
    server.stop();
    INFO(out.summary);
    REQUIRE_FALSE(out.error);
    CHECK(out.summary.starts_with(answer.starts));
    CHECK((out.summary.find("reported no outcome") == std::string::npos) == answer.reported);
  }
}
