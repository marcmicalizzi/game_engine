#pragma once

// Where a running host is and what a client presents to it, read from an operator's command line
// (docs/subsystems/apps.md, "Attached to a running host: --connect"): the loopback address of
// `--connect <url>`, the token of `--token-file <file>`, and both from `--connect-from <file>`.
// engine-mcp and engine-cli compile this one file, so the two take the same flags and refuse the
// same things. The connection itself is foundation/net's `websocket_connect`, which knows nothing
// of tokens; what each client says on it is the client's own.
//
// **No message made here quotes what it read**: a file that is not what it should be is named and
// its contents are not quoted, and neither is a URL that is refused, since a token pasted into one,
// or written in the announcement's wrong field, would be printed with it (ADR-0069, decision 8). A
// file's name is printed, since that is what says which file is meant.

#include <core/base/types.h>

#include <string>
#include <string_view>

namespace engine::attach {

// The header a program presents its token in, the only way it may (ADR-0069, decision 2).
inline constexpr const char* k_token_header = "X-Engine-Token";

// `--token-file`: the "token" of the JSON object on the file's first line, as
// `engine-host --issue-credential` prints it. False, with a sentence that starts with the flag,
// when the file cannot be read, is empty, has a first line over 4 KiB, is not that object, or holds
// a token no header can carry (a control character or a blank in it, which would end the header and
// start another).
bool read_token_file(const std::string& file, std::string& token, std::string& error);

// `--connect-from`: {"listen":...,"token":...[,"session":...]} on the file's first line, the line a
// listening host prints first. `session` is empty when the line names none. False as above.
bool read_announcement(const std::string& file, std::string& url, std::string& token,
                       std::string& session, std::string& error);

// `--connect`: `ws://127.0.0.1:<port>/` (or localhost) and nothing else, because the listeners bind
// loopback only. False, with a sentence that starts with the flag, for any other URL.
bool loopback_port(std::string_view url, u16& port, std::string& error);

}  // namespace engine::attach
