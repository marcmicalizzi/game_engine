#pragma once

// engine-mcp's prompts (docs/subsystems/apps.md, "Prompts"): the entry points an MCP client shows a
// person, one table of data. A prompt's text is sent to the client's model as the person's own
// message, so it is written in their voice and gives the model no leave it would not otherwise
// have: where a step would change something, the text says to ask first.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::mcp {

struct PromptArgument {
  const char* name;
  const char* description;
  bool required;
  // What the text says where the argument stands when it was not given; null for a required one.
  const char* absent;
};

// `text` holds `{{name}}` where an argument's value goes, and names a tool in backticks and
// nothing else in them: the backticks are how the bridge knows which tools a prompt needs.
struct PromptDef {
  const char* name;
  const char* title;
  const char* description;
  std::span<const PromptArgument> arguments;
  const char* text;
};

std::span<const PromptDef> prompt_table() noexcept;

// Appends every tool a prompt's text names, a repeated one each time.
void prompt_tools(std::string_view text, Vector<std::string_view>& out);

// The prompt as prompts/list gives it; `title` for the protocol versions that have the field.
JsonValue prompt_entry(const PromptDef& prompt, bool title);

// The prompt's text with its arguments put in, each as a quoted JSON string, so that nothing in a
// value can end its quotes or start a line of the text. `arguments` may be null. False with a
// reason that names the argument: a required one missing or blank, one the prompt does not take,
// one that is not a string.
bool fill_prompt(const PromptDef& prompt, const JsonValue* arguments, std::string& text,
                 std::string& why);

}  // namespace engine::mcp
