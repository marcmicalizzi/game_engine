#pragma once

// Luau sources nested to an exact number of the levels Luau's parser counts (compile_check.h), for
// the cases that stand on `k_max_script_nesting` (compile_check_tests.cpp) and the one that
// measures what a level costs the stack (nesting_stack_tests.cpp).
//
// Each source's depth is all on its second line. Its first makes `a` a local whose value the
// compiler does not know: with a constant it would fold a chain away before compiling it, and the
// deepest source would not be as deep in the compiler as in the parser.

#include <core/base/types.h>

#include <string>
#include <string_view>

namespace engine::scripting::test {

inline constexpr std::string_view k_unknown_a = "local a = (function() return 1 end)()\n";

inline std::string repeat(std::string_view text, i32 count) {
  std::string out;
  for (i32 i = 0; i < count; ++i)
    out += text;
  return out;
}

// `local v = <open...>a<close...>`: the block the statement stands in is a level and the expression
// another, so `count` of a wrapper that costs one level each reach `count + 2`.
inline std::string wrapped(std::string_view open, std::string_view close, i32 count) {
  return std::string(k_unknown_a) + "local v = " + repeat(open, count) + "a" +
         repeat(close, count) + "\n";
}

inline std::string parentheses(i32 levels) { return wrapped("(", ")", levels - 2); }
inline std::string tables(i32 levels) { return wrapped("{", "}", levels - 2); }
inline std::string calls(i32 levels) { return wrapped("a(", ")", levels - 2); }

// A function in a function is two levels, its block and the expression in it; an odd one is made up
// with a parenthesis.
inline std::string functions(i32 levels) {
  const i32 count = (levels - 2) / 2;
  const std::string_view core = (levels % 2) == 0 ? "a" : "(a)";
  return std::string(k_unknown_a) + "local v = " + repeat("function() return ", count) +
         std::string(core) + repeat(" end", count) + "\n";
}

inline std::string blocks(i32 levels) {
  return std::string(k_unknown_a) + repeat("if a then ", levels - 2) + "local v = a" +
         repeat(" end", levels - 2) + "\n";
}

// The chains: nothing is inside anything, and each link is a level all the same.
inline std::string ladder(i32 levels) {
  return std::string(k_unknown_a) + "if a then" + repeat(" elseif a then", levels - 2) + " end\n";
}
inline std::string sum(i32 levels) { return wrapped("", " + a", levels - 2); }
inline std::string concatenation(i32 levels) { return wrapped("", " .. a", levels - 2); }
inline std::string call_chain(i32 levels) { return wrapped("", "()", levels - 2); }

struct NestedShape {
  const char* label;
  std::string (*source)(i32 levels);
  // Whether the deepest one the parser takes is sure to compile. Tables, calls and operators hold a
  // register or more a level, and Luau has 255 for a function whatever the nesting allowed: at 256
  // levels these are refused for that, by the compiler, from its own deepest frame.
  bool compiles;
};

inline constexpr NestedShape k_nested_shapes[] = {
    {"parentheses", &parentheses, true},
    {"tables", &tables, false},
    {"calls", &calls, false},
    {"functions", &functions, true},
    {"blocks", &blocks, true},
    {"elseif ladder", &ladder, true},
    {"operator chain", &sum, false},
};

}  // namespace engine::scripting::test
