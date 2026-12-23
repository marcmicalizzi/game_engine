#include "attach.h"

#include <core/json/json.h>
#include <foundation/net/socket.h>

#include <filesystem>
#include <fstream>

namespace engine::attach {

namespace {

constexpr usize k_line_max = 4096;

// The file's first line. False with what went wrong with the reading, never with what was read.
bool first_line(const std::string& file, std::string& line, const char*& why) {
  std::ifstream in(std::filesystem::path(
      std::u8string_view(reinterpret_cast<const char8_t*>(file.data()), file.size())));
  if (!in) {
    why = "the file cannot be read";
    return false;
  }
  // A token or an announcement is a few hundred bytes. The bound is here so that a file named by
  // mistake, with no line end in it, is not read whole into memory first.
  char text[k_line_max + 1];
  in.getline(text, sizeof(text));
  if (in.fail()) {
    why = in.bad()           ? "the file cannot be read"
          : in.gcount() == 0 ? "the file is empty"
                             : "the first line is longer than 4096 bytes";
    return false;
  }
  // The count holds the line's end, except where the file ended first.
  line.assign(text, static_cast<usize>(in.gcount()) - (in.eof() ? 0u : 1u));
  return true;
}

// A non-empty string field. The file is external input: every field is checked for its kind before
// it is read, so a line that parses but is not the object expected (an array, a number where the
// address goes) is a refusal, never an assert.
bool text_field(const JsonValue& object, const char* name, std::string& out) {
  const JsonValue* v = object.is_object() ? object.find(name) : nullptr;
  if (v == nullptr || !v->is_string() || v->as_string().empty()) return false;
  out = std::string(v->as_string());
  return true;
}

bool header_safe(std::string_view token) {
  for (const char c : token) {
    if (c <= ' ' || c > '~') return false;
  }
  return true;
}

}  // namespace

bool read_token_file(const std::string& file, std::string& token, std::string& error) {
  std::string line;
  const char* why = "the first line is not one";
  JsonValue held;
  if (first_line(file, line, why) && parse_json(line, held).ok &&
      text_field(held, "token", token) && header_safe(token)) {
    return true;
  }
  token.clear();
  error = "--token-file " + file + ": " + why +
          "; expected one line {\"token\":\"...\"}, as engine-host --issue-credential prints it";
  return false;
}

bool read_announcement(const std::string& file, std::string& url, std::string& token,
                       std::string& session, std::string& error) {
  std::string line;
  const char* why = "the first line is not one";
  JsonValue announcement;
  if (first_line(file, line, why) && parse_json(line, announcement).ok &&
      text_field(announcement, "listen", url) && text_field(announcement, "token", token) &&
      header_safe(token)) {
    (void)text_field(announcement, "session", session);
    return true;
  }
  url.clear();
  token.clear();
  error = "--connect-from " + file + ": " + why +
          "; expected the host's first stdout line, "
          "{\"listen\":\"ws://127.0.0.1:<port>/\",\"token\":\"...\"}";
  return false;
}

bool loopback_port(std::string_view url, u16& port, std::string& error) {
  std::string_view address = url;
  std::string ignored;  // it quotes the text it refuses, which this must not
  if (address.starts_with("ws://")) {
    address.remove_prefix(5);
    while (!address.empty() && address.back() == '/')
      address.remove_suffix(1);
    if (net::parse_loopback_address(address, port, ignored) && port != 0) return true;
  }
  port = 0;
  error =
      "--connect: expected ws://127.0.0.1:<port>/ (or localhost) with a port from 1 to 65535 and "
      "nothing after it; a host listens on loopback only, and a token comes from a file, never "
      "from a URL";
  return false;
}

}  // namespace engine::attach
