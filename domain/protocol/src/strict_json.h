#pragma once

// The strict read of the files that say who may do what (roadmap A63; docs/subsystems/json.md,
// "Parser"): the roles file, the credentials file, and the side files beside a document — the task
// ledger, the leases, the transactions and the proposals. Each is parsed with
// `JsonParseOptions::refuse_duplicate_keys`, so an object holding one key twice refuses the whole
// file at the second, naming the key, where the parser's ordinary rule keeps the last value. That
// rule would let a text merge or a tool's append change a role's writes, a credential's role, a
// lease or a ledger item without anyone seeing it, which is why the content classes' files read
// this way too (C61). Every file the engine writes holds each key once, so nothing it wrote is
// refused.

#include <core/json/json.h>

#include <string>
#include <string_view>

namespace engine::protocol::detail {

inline JsonParseResult parse_strict_json(std::string_view text, JsonValue& out) {
  JsonParseOptions options;
  options.refuse_duplicate_keys = true;
  return parse_json(text, out, options);
}

// A refusal in words: the key given twice and its line, or the parser's own message.
inline std::string strict_json_error(const JsonParseResult& result) {
  if (!result.duplicate_key.empty()) {
    return "the key '" + result.duplicate_key + "' is given twice in one object (line " +
           std::to_string(result.line) + ")";
  }
  return std::string(result.message);
}

}  // namespace engine::protocol::detail
