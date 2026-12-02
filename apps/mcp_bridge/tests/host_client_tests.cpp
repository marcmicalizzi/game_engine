// engine-mcp's HostClient attached to a running host (`--connect`), driven in process against a
// test's own loopback server (docs/subsystems/net.md, "Closing from another thread").
#include "../bridge.h"

#include <core/json/json.h>
#include <foundation/net/server.h>
#include <foundation/net/websocket.h>

#include <doctest/doctest.h>

#include <atomic>
#include <string>

using namespace engine;

namespace {

// As much of a host as the bridge's attach asks of one: every request answered with an empty
// result, so `engine.ping`, `client.hello` and `session.subscribe` all succeed.
struct AnswerAll final : net::ServerHandler {
  std::atomic<u32> closed_count{0};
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
    response.set("result", JsonValue::object());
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
