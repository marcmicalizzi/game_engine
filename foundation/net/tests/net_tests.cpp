// foundation/net (docs/subsystems/net.md): the loopback-only address rule, the HTTP subset, the
// WebSocket frame codec against RFC 6455's own examples, and a real server and client on loopback
// — echo, fragmentation with a ping in the middle, a refused upgrade's close code, an unmasked
// client frame refused, two connections at once, and the static-path guard — and which close codes
// each end sends and takes (roadmap A71).
#include <foundation/net/http.h>
#include <foundation/net/server.h>
#include <foundation/net/socket.h>
#include <foundation/net/websocket.h>

#include <doctest/doctest.h>

#include <atomic>
#include <charconv>
#include <chrono>
#include <initializer_list>
#include <string>
#include <system_error>
#include <thread>

using namespace engine;
using namespace engine::net;

namespace {

// An echo handler: "refuse" in the query refuses the upgrade with 1008, "close=<code>" refuses it
// with that code, a GET answers its path.
class EchoHandler final : public ServerHandler {
 public:
  void http(const HttpRequest& request, HttpResponse& response) override {
    response.content_type = "text/plain";
    response.body = "path " + request.path;
  }
  bool accept(u64, const HttpRequest& request, u16& close, std::string& reason) override {
    std::string value;
    if (request.query_param("refuse", value)) {
      close = close_code::k_policy;
      reason = "refused: " + value;
      return false;
    }
    if (request.query_param("close", value)) {
      u16 code = 0;
      const std::from_chars_result parsed =
          std::from_chars(value.data(), value.data() + value.size(), code);
      if (parsed.ec == std::errc() && parsed.ptr == value.data() + value.size()) {
        close = code;
        reason = "closed with " + value;
        return false;
      }
    }
    return true;
  }
  std::string message(u64, std::string_view text) override {
    messages.fetch_add(1);
    return "echo:" + std::to_string(text.size()) + ":" + std::string(text.substr(0, 16));
  }
  std::atomic<u32> messages{0};
};

}  // namespace

TEST_CASE("net: a listener address must be loopback, and says why when it is not") {
  u16 port = 1;
  std::string error;
  CHECK(parse_loopback_address("127.0.0.1:0", port, error));
  CHECK(port == 0);
  CHECK(parse_loopback_address("localhost:52341", port, error));
  CHECK(port == 52341);
  for (const char* bad : {"0.0.0.0:8080", "192.168.1.10:80", "example.com:80", "[::]:80"}) {
    error.clear();
    CHECK_FALSE(parse_loopback_address(bad, port, error));
    CHECK(error.find("loopback only") != std::string::npos);
  }
  CHECK_FALSE(parse_loopback_address("127.0.0.1:65536", port, error));
  CHECK_FALSE(parse_loopback_address("127.0.0.1:http", port, error));
  CHECK_FALSE(parse_loopback_address("127.0.0.1", port, error));
}

TEST_CASE("net: an HTTP request head parses, and malformed ones do not") {
  HttpRequest r;
  REQUIRE(parse_http_request(
      "GET /shell/a%20b.js?token=x%2By+z&n=1 HTTP/1.1\r\nHost: 127.0.0.1:1\r\nX-Thing:  v  \r\n",
      r));
  CHECK(r.method == "GET");
  CHECK(r.path == "/shell/a b.js");
  CHECK(r.query == "token=x%2By+z&n=1");
  REQUIRE(r.header("x-thing") != nullptr);
  CHECK(*r.header("x-thing") == "v");
  std::string token;
  REQUIRE(r.query_param("token", token));
  CHECK(token == "x+y z");
  CHECK_FALSE(r.query_param("absent", token));
  CHECK_FALSE(parse_http_request("GET http://elsewhere/ HTTP/1.1\r\n", r));  // not origin-form
  CHECK_FALSE(parse_http_request("GET / HTTP/1.1\r\nno colon here\r\n", r));
  CHECK_FALSE(parse_http_request("GET /%zz HTTP/1.1\r\n", r));
  CHECK_FALSE(parse_http_request("GET /%00 HTTP/1.1\r\n", r));
  CHECK_FALSE(parse_http_request("GET / HTTP/1.1\r\nA: b\r\n folded\r\n", r));
}

// The 303 that sends a page on once its ticket is spent said "HTTP/1.1 303 Unknown".
TEST_CASE("net: a status line names its status") {
  CHECK(http_status_text(303) == "See Other");
  HttpResponse sent_on;
  sent_on.status = 303;
  sent_on.headers.push_back({"Location", "/"});
  CHECK(format_http_response(sent_on).starts_with("HTTP/1.1 303 See Other\r\n"));
  CHECK(http_status_text(200) == "OK");
  CHECK(http_status_text(799) == "Unknown");
}

TEST_CASE("net: a static path never leaves its directory") {
  CHECK(safe_relative_path("index.html"));
  CHECK(safe_relative_path("js/main.js"));
  for (const char* bad :
       {"", "/etc/passwd", "../x", "a/../../x", "a/./b", "a//b", "a\\b", "C:/x", "a/b/", ".."}) {
    CHECK_MESSAGE(!safe_relative_path(bad), bad);
  }
  CHECK(content_type_for("a/b.JS") == "text/javascript; charset=utf-8");
  CHECK(content_type_for("x.png") == "image/png");
  CHECK(content_type_for("x.exe") == "application/octet-stream");
}

TEST_CASE("net: frames as RFC 6455 section 5.7 spells them") {
  // A single-frame unmasked text message "Hello".
  std::string out;
  encode_frame(Opcode::Text, "Hello", true, nullptr, out);
  CHECK(out == std::string("\x81\x05Hello", 7));
  // The same, masked with 37 fa 21 3d.
  const u8 mask[4] = {0x37, 0xfa, 0x21, 0x3d};
  out.clear();
  encode_frame(Opcode::Text, "Hello", true, mask, out);
  CHECK(out == std::string("\x81\x85\x37\xfa\x21\x3d\x7f\x9f\x4d\x51\x58", 11));
  Frame f;
  usize used = 0;
  u16 code = 0;
  std::string why;
  REQUIRE(decode_frame(out, 1 << 20, f, used, code, why) == FrameParse::Complete);
  CHECK(used == 11);
  CHECK(f.masked);
  CHECK(f.payload == "Hello");
  // 256 bytes takes the 16-bit length, 65536 the 64-bit one; a truncated buffer needs more.
  out.clear();
  encode_frame(Opcode::Binary, std::string(256, 'x'), true, nullptr, out);
  CHECK(out.substr(0, 4) == std::string("\x82\x7e\x01\x00", 4));
  out.clear();
  encode_frame(Opcode::Binary, std::string(65536, 'x'), true, nullptr, out);
  CHECK(out.substr(0, 10) == std::string("\x82\x7f\x00\x00\x00\x00\x00\x01\x00\x00", 10));
  CHECK(decode_frame(std::string_view(out).substr(0, 100), u64{1} << 20, f, used, code, why) ==
        FrameParse::NeedMore);
  CHECK(decode_frame(out, 1000, f, used, code, why) == FrameParse::Error);
  CHECK(code == close_code::k_too_big);
  // A reserved bit (what permessage-deflate would set) and a long ping are errors.
  CHECK(decode_frame(std::string("\xc1\x00", 2), 100, f, used, code, why) == FrameParse::Error);
  CHECK(code == close_code::k_protocol_error);
  std::string long_ping;
  encode_frame(Opcode::Ping, std::string(126, 'p'), true, nullptr, long_ping);
  CHECK(decode_frame(long_ping, 1000, f, used, code, why) == FrameParse::Error);
}

TEST_CASE("net: UTF-8 is checked as RFC 6455 requires of text") {
  CHECK(valid_utf8("plain"));
  CHECK(valid_utf8("\xc3\xa9t\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80"));
  CHECK_FALSE(valid_utf8("\xc0\xaf"));          // overlong '/'
  CHECK_FALSE(valid_utf8("\xed\xa0\x80"));      // a surrogate
  CHECK_FALSE(valid_utf8("\xf4\x90\x80\x80"));  // above U+10FFFF
  CHECK_FALSE(valid_utf8("\xe2\x82"));          // truncated
}

TEST_CASE("net: a server and a client on loopback") {
  EchoHandler handler;
  Server server;
  std::string error;
  REQUIRE_MESSAGE(server.start(0, handler, error), error);
  REQUIRE(server.port() != 0);

  SUBCASE("echo, then a fragmented 200 KB message with a ping between every two frames") {
    WebSocket ws;
    REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, ws, error), error);
    REQUIRE(ws.send_text("hello"));
    Message m;
    REQUIRE(ws.receive(m, 10000));
    CHECK(m.data == "echo:5:hello");
    std::string big(200 * 1024, 'a');
    big.replace(0, 7, "{\"big\":");
    REQUIRE(ws.send_fragmented(Opcode::Text, big, 4096, true));
    REQUIRE(ws.receive(m, 10000));
    CHECK(m.data == "echo:204800:{\"big\":aaaaaaaaa");
    ws.close(close_code::k_normal, "done");
    CHECK(ws.close_code() == close_code::k_normal);
  }

  SUBCASE("a refused upgrade completes the handshake and closes with the handler's code") {
    WebSocket ws;
    REQUIRE_MESSAGE(websocket_connect(server.port(), "/?refuse=no%20token", {}, ws, error), error);
    Message m;
    CHECK_FALSE(ws.receive(m, 10000));
    CHECK(ws.close_code() == close_code::k_policy);
    CHECK(ws.close_reason() == "refused: no token");
  }

  SUBCASE("a client frame without a mask is a protocol error") {
    WebSocket ws;
    REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, ws, error), error);
    std::string raw;
    encode_frame(Opcode::Text, "unmasked", true, nullptr, raw);
    REQUIRE(ws.socket().send_all(raw));
    Message m;
    CHECK_FALSE(ws.receive(m, 10000));
    CHECK(ws.close_code() == close_code::k_protocol_error);
  }

  SUBCASE("two connections are served at once") {
    WebSocket a;
    WebSocket b;
    REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, a, error), error);
    REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, b, error), error);
    // b is answered while a stays open and idle: one connection never waits on another.
    REQUIRE(b.send_text("second"));
    Message m;
    REQUIRE(b.receive(m, 10000));
    CHECK(m.data == "echo:6:second");
    REQUIRE(a.send_text("first"));
    REQUIRE(a.receive(m, 10000));
    CHECK(m.data == "echo:5:first");
    CHECK(server.connections() >= 2);
  }

  SUBCASE("a plain GET is the handler's, and a bad upgrade is a 400") {
    Socket s;
    REQUIRE_MESSAGE(connect_loopback(server.port(), s, error), error);
    REQUIRE(s.send_all(std::string_view("GET /x%20y HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")));
    std::string reply;
    u8 chunk[1024];
    while (s.wait_readable(10000) > 0) {
      const i64 n = s.receive(std::span<u8>(chunk, sizeof(chunk)));
      if (n <= 0) break;
      reply.append(reinterpret_cast<const char*>(chunk), static_cast<usize>(n));
    }
    CHECK(reply.starts_with("HTTP/1.1 200 OK\r\n"));
    CHECK(reply.ends_with("path /x y"));
    u32 status = 0;
    WebSocket ws;
    const std::pair<std::string, std::string> wrong[] = {{"X-Unused", "1"}};
    CHECK(websocket_connect(server.port(), "/", wrong, ws, error, &status));  // extra headers ok
  }

  SUBCASE("a message to every connection, then every connection dropped and the port kept") {
    // What engine-editor does to its page: `editor.relayout` to every connection between the
    // replies, and `--test-drop-socket-at` shutting them all while it goes on listening.
    WebSocket a;
    WebSocket b;
    REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, a, error), error);
    REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, b, error), error);
    Message m;
    REQUIRE(a.send_text("a"));  // a round trip each: both connections are in their loops
    REQUIRE(a.receive(m, 10000));
    REQUIRE(b.send_text("b"));
    REQUIRE(b.receive(m, 10000));
    const std::string note = R"({"jsonrpc":"2.0","method":"editor.relayout"})";
    CHECK(server.send_text_all(note) == 2);
    REQUIRE(a.receive(m, 10000));
    CHECK(m.data == note);
    REQUIRE(b.receive(m, 10000));
    CHECK(m.data == note);
    CHECK(server.drop_connections() == 2);
    CHECK_FALSE(a.receive(m, 10000));
    CHECK_FALSE(b.receive(m, 10000));
    WebSocket c;
    REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, c, error), error);
    REQUIRE(c.send_text("again"));
    REQUIRE(c.receive(m, 10000));
    CHECK(m.data == "echo:5:again");
  }

  server.stop();
  CHECK(server.connections() == 0);
}

// net.md, "Which close codes" (roadmap A71): two sets, held code by code at their edges and whole
// by count. The receiving set is the wider, and contains the sending one.
TEST_CASE("net: which close codes this end sends and which it takes from a peer") {
  struct Row {
    u16 code;
    bool send;
    bool receive;
  };
  const Row rows[] = {
      {0, false, false},    {999, false, false},  {1000, true, true},    {1003, true, true},
      {1004, false, true},  {1005, false, false}, {1006, false, false},  {1007, true, true},
      {1011, true, true},   {1012, true, true},   {1013, true, true},    {1014, true, true},
      {1015, false, false}, {1016, false, true},  {2999, false, true},   {3000, true, true},
      {4999, true, true},   {5000, false, false}, {65535, false, false},
  };
  for (const Row& row : rows) {
    INFO("code " << row.code);
    CHECK(sendable_close_code(row.code) == row.send);
    CHECK(receivable_close_code(row.code) == row.receive);
  }
  u32 sendable = 0;
  u32 receivable = 0;
  for (u32 c = 0; c <= 0xffffu; ++c) {
    const u16 code = static_cast<u16>(c);
    sendable += sendable_close_code(code) ? 1u : 0u;
    receivable += receivable_close_code(code) ? 1u : 0u;
    if (sendable_close_code(code)) CHECK(receivable_close_code(code));
  }
  CHECK(sendable == 4u + 8u + 2000u);  // 1000-1003, 1007-1014, 3000-4999
  CHECK(receivable == 4000u - 3u);     // 1000-4999 but 1005, 1006, 1015
}

// The three codes the registry added after RFC 6455, each way over a real connection: the server's
// close (a handler's refusal) reaches the engine's client as itself, and the client's close reaches
// the server, whose echo carries it back. Before A71 both ends took them for protocol errors, so
// every one of these ended 1002.
TEST_CASE("net: the registered close codes 1012 to 1014 pass each way") {
  EchoHandler handler;
  Server server;
  std::string error;
  REQUIRE_MESSAGE(server.start(0, handler, error), error);
  for (const u16 code :
       {close_code::k_service_restart, close_code::k_try_again_later, close_code::k_bad_gateway}) {
    INFO("code " << code);
    {
      WebSocket ws;
      REQUIRE_MESSAGE(
          websocket_connect(server.port(), "/?close=" + std::to_string(code), {}, ws, error),
          error);
      Message m;
      CHECK_FALSE(ws.receive(m, 10000));
      CHECK(ws.close_code() == code);
      CHECK(ws.close_reason() == "closed with " + std::to_string(code));
    }
    {
      WebSocket ws;
      REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, ws, error), error);
      REQUIRE(ws.send_close(code, "leaving"));
      Message m;
      CHECK_FALSE(ws.receive(m, 10000));
      CHECK(ws.close_code() == code);  // the server's echo
    }
  }
  server.stop();
}

// What a peer may not send is refused, and only that: a close frame written raw (the engine's own
// `close` will not send these) with a forbidden code is answered 1002, and one with a code the
// registry has not assigned yet is echoed as itself.
TEST_CASE("net: a peer's close code is refused only where RFC 6455 forbids it") {
  EchoHandler handler;
  Server server;
  std::string error;
  REQUIRE_MESSAGE(server.start(0, handler, error), error);
  struct Row {
    u16 sent;
    u16 seen;
  };
  const Row rows[] = {
      {999, close_code::k_protocol_error},
      {1004, 1004},
      {1005, close_code::k_protocol_error},
      {1006, close_code::k_protocol_error},
      {1015, close_code::k_protocol_error},
      {1016, 1016},
      {2999, 2999},
      {5000, close_code::k_protocol_error},
  };
  static constexpr u8 k_mask[4] = {0x0a, 0x1b, 0x2c, 0x3d};
  for (const Row& row : rows) {
    INFO("code " << row.sent);
    WebSocket ws;
    REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, ws, error), error);
    std::string payload;
    payload.push_back(static_cast<char>(row.sent >> 8));
    payload.push_back(static_cast<char>(row.sent & 0xffu));
    payload.append("raw");
    std::string raw;
    encode_frame(Opcode::Close, payload, true, k_mask, raw);
    REQUIRE(ws.socket().send_all(raw));
    Message m;
    CHECK_FALSE(ws.receive(m, 10000));
    CHECK(ws.close_code() == row.seen);
    if (row.seen == close_code::k_protocol_error)
      CHECK(ws.close_reason() == "the peer sent a close code nobody may send");
  }
  server.stop();
}

// The row's own sighting (A70's revert check, 2026-12-02): a full server closes the next
// connection 1013, and the engine's client must report 1013 — try again later — not 1002.
TEST_CASE("net: a full server's 1013 reaches the engine's client as 1013") {
  EchoHandler handler;
  Server server;
  std::string error;
  REQUIRE_MESSAGE(server.start(0, handler, error), error);
  Vector<WebSocket> held;
  held.reserve(Server::k_max_connections);
  for (u32 i = 0; i < Server::k_max_connections; ++i) {
    WebSocket& ws = held.emplace_back();
    REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, ws, error), error);
    // A round trip each, so every one has taken its place before the next arrives.
    REQUIRE(ws.send_text("in"));
    Message reply;
    REQUIRE(ws.receive(reply, 10000));
  }
  WebSocket extra;
  REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, extra, error), error);
  Message none;
  CHECK_FALSE(extra.receive(none, 10000));
  CHECK(extra.close_code() == close_code::k_try_again_later);
  CHECK(extra.close_reason() == "too many connections");
  for (WebSocket& ws : held)
    ws.close(close_code::k_normal, "done");
  server.stop();
}

// net.md, "Two bounds": sockets that never send a byte hold no place a client needs.
// Before, the cap counted them, so twice its number of silent sockets kept every client out with a
// 503 for the head timeout; now the newest needing a place shuts the oldest silent one down.
// The head's timeout is one deadline for the whole head (net.md, "One deadline for the head"): a
// client that sends a byte every half timeout never lets a per-wait timeout run out, and before the
// mend held the read for as long as 16 KiB of single bytes takes.
TEST_CASE("net: a head sent a byte at a time is cut at the head timeout") {
  Listener listener;
  std::string error;
  REQUIRE_MESSAGE(listener.open_loopback(0, error), error);
  Socket client;
  REQUIRE_MESSAGE(connect_loopback(listener.port(), client, error), error);
  Socket served;
  REQUIRE_MESSAGE(listener.accept(10000, served, error), error);
  constexpr i32 k_timeout_ms = 400;
  std::atomic<bool> done{false};
  std::thread trickle([&] {
    const std::string head = "GET /a-long-path-sent-slowly HTTP/1.1\r\nHost: 127.0.0.1\r\n";
    for (usize i = 0; i < head.size() && !done.load(); ++i) {
      if (!client.send_all(std::string_view(head).substr(i, 1))) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(k_timeout_ms / 2));
    }
  });
  HttpRequest request;
  std::string leftover;
  const auto started = std::chrono::steady_clock::now();
  const HttpRead read = read_http_request(served, k_timeout_ms, request, leftover);
  const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - started)
                        .count();
  done.store(true);
  trickle.join();
  CHECK((read == HttpRead::TimedOut));
  // The deadline plus one wait's slack for a loaded machine; the trickle alone runs some fifty
  // bytes at 200 ms, ten seconds and more, so a per-wait timeout cannot pass this.
  CHECK(took < 4 * k_timeout_ms);
}

TEST_CASE("net: silent sockets do not keep a client off the server") {
  EchoHandler handler;
  Server server;
  std::string error;
  REQUIRE_MESSAGE(server.start(0, handler, error), error);
  Vector<Socket> silent;
  for (u32 i = 0; i < Server::k_max_connections + Server::k_max_pending; ++i) {
    Socket s;
    REQUIRE_MESSAGE(connect_loopback(server.port(), s, error), error);
    silent.push_back(std::move(s));
  }
  WebSocket ws;
  REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, ws, error), error);
  REQUIRE(ws.send_text("through"));
  Message m;
  REQUIRE(ws.receive(m, 10000));
  CHECK(m.data == "echo:7:through");
  // The silent ones were shut as newer ones came: no more than the pending bound is left open
  // beside the client (a thread each, so the bound is on threads too), once the shut ones' threads
  // have seen their reads fail.
  for (u32 look = 0; look < 100 && server.connections() > Server::k_max_pending + 1; ++look)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(server.connections() <= Server::k_max_pending + 1);
  ws.close(close_code::k_normal, "done");
  server.stop();
}

namespace {

// A peer that speaks the upgrade and its frames on a raw socket, so it can do what `WebSocket`
// never does: leave the server's close unanswered and go on sending.
struct RawPeer {
  Socket socket;
  bool ended = false;  // the server shut the connection: a read saw its end, or a send failed
};

// The upgrade on a raw socket, read until the server's close frame has begun after its 101: the
// server's thread for this connection has then passed its handler and is lingering in its close.
bool refused_raw_upgrade(u16 port, RawPeer& peer, std::string& error) {
  if (!connect_loopback(port, peer.socket, error)) return false;
  const std::string request =
      "GET /?refuse=trickle HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
      "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
      "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
      "Sec-WebSocket-Version: 13\r\n\r\n";
  if (!peer.socket.send_all(request)) {
    error = "could not send the upgrade";
    return false;
  }
  std::string got;
  u8 chunk[1024];
  for (u32 reads = 0; reads < 64; ++reads) {
    const usize head = got.find("\r\n\r\n");
    if (head != std::string::npos && got.size() > head + 4) {
      if (static_cast<u8>(got[head + 4]) == 0x88u) return true;  // FIN | close
      error = "the server's first frame was not a close";
      return false;
    }
    if (peer.socket.wait_readable(10000) <= 0) break;
    const i64 n = peer.socket.receive(std::span<u8>(chunk, sizeof(chunk)));
    if (n <= 0) break;
    got.append(reinterpret_cast<const char*>(chunk), static_cast<usize>(n));
  }
  error = "no close after the upgrade: '" + got.substr(0, 64) + "'";
  return false;
}

// One masked ping on each peer the server has not shut yet, and a look (no wait) for the end of
// each; the number of peers ended so far.
u32 ping_round(Vector<RawPeer>& peers) {
  static constexpr u8 k_mask[4] = {0x11, 0x22, 0x33, 0x44};
  std::string ping;
  encode_frame(Opcode::Ping, "still here", true, k_mask, ping);
  u32 ended = 0;
  for (RawPeer& p : peers) {
    if (!p.ended && !p.socket.send_all(ping)) p.ended = true;
    u8 chunk[256];
    while (!p.ended && p.socket.wait_readable(0) > 0) {
      if (p.socket.receive(std::span<u8>(chunk, sizeof(chunk))) <= 0) p.ended = true;
    }
    ended += p.ended ? 1u : 0u;
  }
  return ended;
}

}  // namespace

// net.md, "A refused connection gives its place back" (roadmap A70 (1), from the outside review of
// 2026-11-29). A connection's place among the accepted ones was taken before the handler was asked
// and kept through the close of a refusal, and that close lingered afresh for every frame the peer
// sent: 32 peers with a bad token and a ping now and then held every place, and every later client
// was refused 1013. The two halves of the mend are held apart. Here the refusals' closes linger
// 30 s (Server::set_refusal_linger_ms), far past the case, so only the place given back before the
// close decides whether the 33rd connection is served.
TEST_CASE("net: refused peers hold no place while their close lingers") {
  EchoHandler handler;
  Server server;
  server.set_refusal_linger_ms(30000);
  std::string error;
  REQUIRE_MESSAGE(server.start(0, handler, error), error);
  Vector<RawPeer> peers;
  peers.reserve(Server::k_max_connections);
  for (u32 i = 0; i < Server::k_max_connections; ++i) {
    RawPeer& p = peers.emplace_back();
    REQUIRE_MESSAGE(refused_raw_upgrade(server.port(), p, error), error);
  }
  // The 33rd connection, with its handshake good: accepted and echoed, never refused as full.
  WebSocket ws;
  const bool connected = websocket_connect(server.port(), "/", {}, ws, error);
  CHECK_MESSAGE(connected, error);
  Message m;
  const bool echoed = connected && ws.send_text("through") && ws.receive(m, 10000);
  CHECK_MESSAGE(echoed, "closed " << ws.close_code() << ": " << ws.close_reason());
  if (echoed) CHECK(m.data == "echo:7:through");
  if (connected && echoed) ws.close(close_code::k_normal, "done");
  // The peers go first, so every lingering close sees its peer's end rather than its deadline.
  peers.clear();
  server.stop();
  CHECK(server.connections() == 0);
}

// The other half: the close's linger is one deadline, however often the peer sends. The 32 refused
// peers ping every 50 ms, well inside the 1 s linger, and never answer the close; the server must
// shut every one of them (a newer arrival may shut some sooner, as pending ones) within a count of
// rounds (200, ten seconds) that only a failure reaches.
TEST_CASE("net: refused peers that keep pinging are cut at the close's one deadline") {
  EchoHandler handler;
  Server server;
  std::string error;
  REQUIRE_MESSAGE(server.start(0, handler, error), error);
  Vector<RawPeer> peers;
  peers.reserve(Server::k_max_connections);
  for (u32 i = 0; i < Server::k_max_connections; ++i) {
    RawPeer& p = peers.emplace_back();
    REQUIRE_MESSAGE(refused_raw_upgrade(server.port(), p, error), error);
  }
  constexpr u32 k_rounds = 200;
  u32 ended = 0;
  u32 rounds = 0;
  for (; rounds < k_rounds; ++rounds) {
    ended = ping_round(peers);
    if (ended == peers.size()) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  CHECK(ended == Server::k_max_connections);
  MESSAGE(ended << " of " << peers.size() << " peers shut within " << rounds << " rounds of 50 ms");
  peers.clear();
  server.stop();
  CHECK(server.connections() == 0);
}

namespace {

// Answers "ok" and remembers which connection asked, so a test can push to it.
class PushHandler final : public ServerHandler {
 public:
  void http(const HttpRequest&, HttpResponse& response) override { response.body = "no"; }
  bool accept(u64, const HttpRequest&, u16&, std::string&) override { return true; }
  std::string message(u64 connection, std::string_view) override {
    last.store(connection);
    return "ok";
  }
  void closed(u64) override { closed_count.fetch_add(1); }
  std::atomic<u64> last{0};
  std::atomic<u32> closed_count{0};
};

}  // namespace

TEST_CASE("net: a server pushes to a connection, bounded, and never waits on a peer") {
  PushHandler handler;
  Server server;
  std::string error;
  REQUIRE_MESSAGE(server.start(0, handler, error), error);
  const auto hello = [&](WebSocket& ws) {
    REQUIRE_MESSAGE(websocket_connect(server.port(), "/", {}, ws, error), error);
    REQUIRE(ws.send_text("hi"));
    Message m;
    REQUIRE(ws.receive(m, 10000));
    CHECK(m.data == "ok");
    return handler.last.load();
  };

  // A connection that reads: what is posted to it arrives, in order.
  WebSocket reader;
  const u64 id = hello(reader);
  CHECK(server.post(id, "first", 4) == Post::Queued);
  CHECK(server.post(id, "second", 4) == Post::Queued);
  Message m;
  REQUIRE(reader.receive(m, 10000));
  CHECK(m.data == "first");
  REQUIRE(reader.receive(m, 10000));
  CHECK(m.data == "second");
  CHECK(server.post(id + 1000, "nobody", 4) == Post::Gone);

  // A connection that never reads: its writer blocks once the socket's buffers are full, the
  // outbox fills to the bound, and a post is then refused at once rather than queued or waited on.
  WebSocket stalled;
  const u64 sid = hello(stalled);
  const std::string chunk(256 * 1024, 'x');
  // Posted until the outbox has stayed full for a fifth of a second: the writer is then blocked in
  // its send, not merely behind.
  u32 queued = 0;
  u32 full_in_a_row = 0;
  while (queued < 4000 && full_in_a_row < 10) {
    if (server.post(sid, chunk, 2) == Post::Queued) {
      ++queued;
      full_in_a_row = 0;
    } else {
      ++full_in_a_row;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }
  CHECK(full_in_a_row == 10);
  MESSAGE("a stalled connection took " << queued
                                       << " posts of 256 KB before its outbox of 2 stayed full");
  // The other connection is served all the while.
  REQUIRE(reader.send_text("again"));
  REQUIRE(reader.receive(m, 10000));
  CHECK(m.data == "ok");
  reader.close(close_code::k_normal, "done");

  // Stopping with the stalled writer blocked in its send returns: the send is woken (shutdown, and
  // on Windows the cancel), the writer joined, and every connection's end reported to the handler.
  server.stop();
  CHECK(server.connections() == 0);
  CHECK(handler.closed_count.load() == 2);
}
