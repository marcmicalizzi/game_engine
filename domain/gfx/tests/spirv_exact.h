#pragma once

// A compiled module's float arithmetic, counted: how much there is, how much carries NoContraction,
// and whether a decorated operation takes from, or gives to, one that does not
// (docs/subsystems/gfx.md, "Exact arithmetic"; R237). Read from the SPIR-V's words, with no device
// and no disassembler.

#include <core/base/types.h>

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace engine::spirv_exact {

struct ArithmeticCount {
  bool ok = false;        // the module parsed, and it has the entry point asked for
  u32 functions = 0;      // functions read; past one, a value's way through a call is not followed
  u32 arithmetic = 0;     // float operations that round: add to divide, remainders, products, dots
  u32 exact = 0;          // ... decorated NoContraction
  u32 inexact_feeds = 0;  // ... undecorated (or a Fma) whose result an exact one takes
  u32 inexact_takes = 0;  // ... undecorated (or a Fma) that take an exact one's result
  bool float_controls2 = false;  // the module declares SPV_KHR_float_controls2
};

namespace detail {

inline constexpr u32 k_magic = 0x07230203u;
inline constexpr u32 k_header_words = 5;
inline constexpr u32 k_max_bound = 4u * 1024u * 1024u;  // reflect_spirv's own limit

inline constexpr u32 k_op_extension = 10;
inline constexpr u32 k_op_ext_inst_import = 11;
inline constexpr u32 k_op_ext_inst = 12;
inline constexpr u32 k_op_entry_point = 15;
inline constexpr u32 k_op_function = 54;
inline constexpr u32 k_op_function_end = 56;
inline constexpr u32 k_op_function_call = 57;
inline constexpr u32 k_op_decorate = 71;
inline constexpr u32 k_op_vector_shuffle = 79;
inline constexpr u32 k_op_composite_construct = 80;
inline constexpr u32 k_op_composite_extract = 81;
inline constexpr u32 k_op_copy_object = 83;
inline constexpr u32 k_op_select = 169;
inline constexpr u32 k_op_phi = 245;

inline constexpr u32 k_decoration_no_contraction = 42;
inline constexpr u32 k_glsl_fma = 50;

// FAdd, FSub, FMul, FDiv; FRem, FMod, VectorTimesScalar and the matrix products to Dot. FNegate is
// left out: it does not round.
inline bool rounds(u32 op) {
  return op == 129 || op == 131 || op == 133 || op == 136 || (op >= 140 && op <= 148);
}

// Moves a value without computing one, so what feeds it feeds its reader.
inline bool passes_on(u32 op) {
  return op == k_op_vector_shuffle || op == k_op_composite_construct ||
         op == k_op_composite_extract || op == k_op_copy_object || op == k_op_select ||
         op == k_op_phi;
}

// One past the last operand of the instruction at `at` that is a value's id: an extract's and a
// shuffle's trailing words are indices.
inline u32 values_end(std::span<const u32> words, u32 at) {
  const u32 op = words[at] & 0xffffu;
  const u32 end = at + (words[at] >> 16);
  u32 values = end;
  if (op == k_op_composite_extract) values = at + 4;
  if (op == k_op_vector_shuffle) values = at + 5;
  return values < end ? values : end;
}

inline std::string literal(std::span<const u32> words, u32 from, u32 to) {
  std::string out;
  for (u32 w = from; w < to; ++w) {
    for (u32 byte = 0; byte < 4; ++byte) {
      const char c = static_cast<char>((words[w] >> (8 * byte)) & 0xffu);
      if (c == '\0') return out;
      out.push_back(c);
    }
  }
  return out;
}

}  // namespace detail

// The names of a module's entry points, read up to its first function. False for words that are not
// a module.
inline bool entry_names(std::span<const u32> words, std::vector<std::string>& out) {
  using namespace detail;
  out.clear();
  const u32 size = static_cast<u32>(words.size());
  if (size < k_header_words || words[0] != k_magic) return false;
  for (u32 at = k_header_words; at < size;) {
    const u32 length = words[at] >> 16;
    const u32 op = words[at] & 0xffffu;
    if (length == 0 || length > size - at) return false;
    if (op == k_op_function) return true;
    if (op == k_op_entry_point && length >= 4) out.push_back(literal(words, at + 3, at + length));
    at += length;
  }
  return true;
}

// The arithmetic of one entry point and every function it calls, or of the whole module with no
// name. `ok` is false for a module that does not parse and for an entry point it does not have, so
// a caller that requires it never passes on a count of nothing.
//
// Both ways from an exact operation, a value is followed through copies, selects, phis and
// composites to the first instruction that computes. It is not followed through a load, a
// conversion, an extended instruction other than Fma (a `max` returns one of its operands, whatever
// made them) or a function call: a caller that rests on the two counts asks for `functions` 1.
inline ArithmeticCount count_arithmetic(std::span<const u32> words, std::string_view entry = {}) {
  using namespace detail;
  ArithmeticCount out;
  const u32 size = static_cast<u32>(words.size());
  if (size < k_header_words || words[0] != k_magic) return out;
  const u32 bound = words[3];
  if (bound == 0 || bound > k_max_bound) return out;

  struct Function {
    u32 id;
    u32 begin;
    u32 end;
  };
  std::vector<Function> functions;
  std::vector<u32> definition(bound, 0);  // id -> its instruction, for the kinds followed; 0 none
  std::vector<u8> decorated(bound, 0);
  u32 glsl = 0;
  u32 entry_id = 0;
  bool entry_found = entry.empty();
  for (u32 at = k_header_words; at < size;) {
    const u32 length = words[at] >> 16;
    const u32 op = words[at] & 0xffffu;
    if (length == 0 || length > size - at) return out;
    if (op == k_op_extension) {
      if (literal(words, at + 1, at + length) == "SPV_KHR_float_controls2") {
        out.float_controls2 = true;
      }
    } else if (op == k_op_ext_inst_import && length >= 3) {
      if (literal(words, at + 2, at + length) == "GLSL.std.450") glsl = words[at + 1];
    } else if (op == k_op_entry_point && length >= 4) {
      if (!entry_found && literal(words, at + 3, at + length) == entry) {
        entry_found = true;
        entry_id = words[at + 2];
      }
    } else if (op == k_op_decorate && length >= 3) {
      if (words[at + 2] == k_decoration_no_contraction && words[at + 1] < bound) {
        decorated[words[at + 1]] = 1;
      }
    } else if (op == k_op_function && length >= 3) {
      functions.push_back({words[at + 2], at, size});
    } else if (op == k_op_function_end && !functions.empty()) {
      functions.back().end = at;
    }
    if ((rounds(op) || passes_on(op) || op == k_op_ext_inst) && length >= 3 &&
        words[at + 2] < bound) {
      definition[words[at + 2]] = at;
    }
    at += length;
  }
  if (!entry_found) return out;

  // The functions the entry reaches, or all of them.
  std::vector<u8> reached(functions.size(), entry.empty() ? u8{1} : u8{0});
  std::vector<u32> pending;
  if (!entry.empty()) pending.push_back(entry_id);
  while (!pending.empty()) {
    const u32 id = pending.back();
    pending.pop_back();
    for (usize f = 0; f < functions.size(); ++f) {
      if (functions[f].id != id || reached[f] != 0) continue;
      reached[f] = 1;
      for (u32 at = functions[f].begin; at < functions[f].end; at += words[at] >> 16) {
        if ((words[at] & 0xffffu) == k_op_function_call && (words[at] >> 16) >= 4) {
          pending.push_back(words[at + 3]);
        }
      }
    }
  }

  const auto is_fma = [&words, glsl](u32 at) {
    return (words[at] & 0xffffu) == k_op_ext_inst && (words[at] >> 16) >= 8 && glsl != 0 &&
           words[at + 3] == glsl && words[at + 4] == k_glsl_fma;
  };

  std::vector<u32> visited(bound, 0);  // the exact operation that last looked at this id
  std::vector<u8> fed(bound, 0);       // counted once, however many exact operations take it
  std::vector<u8> carries(bound, 0);   // ids that hold an exact operation's result, copies too
  std::vector<u32> follow;
  for (usize f = 0; f < functions.size(); ++f) {
    if (reached[f] == 0) continue;
    ++out.functions;
    for (u32 at = functions[f].begin; at < functions[f].end; at += words[at] >> 16) {
      const u32 length = words[at] >> 16;
      if (!rounds(words[at] & 0xffffu) || length < 5) continue;
      ++out.arithmetic;
      const u32 result = words[at + 2];
      if (result >= bound || decorated[result] == 0) continue;
      ++out.exact;
      carries[result] = 1;
      follow.assign({words[at + 3], words[at + 4]});
      while (!follow.empty()) {
        const u32 id = follow.back();
        follow.pop_back();
        if (id >= bound || visited[id] == result || definition[id] == 0) continue;
        visited[id] = result;
        const u32 from = definition[id];
        const bool fused = is_fma(from);
        if (rounds(words[from] & 0xffffu) || fused) {
          if ((fused || decorated[id] == 0) && fed[id] == 0) {
            fed[id] = 1;
            ++out.inexact_feeds;
          }
        } else if (passes_on(words[from] & 0xffffu)) {
          const u32 end = values_end(words, from);
          for (u32 w = from + 3; w < end; ++w)
            follow.push_back(words[w]);
        }
      }
    }
  }

  // Forward: an exact result's copies, to a fixed point (a loop's phi may name a later id), and
  // then whoever computes with one and is not exact.
  const auto takes_exact = [&words, &carries, bound](u32 from, u32 end) {
    for (u32 w = from; w < end; ++w) {
      if (words[w] < bound && carries[words[w]] != 0) return true;
    }
    return false;
  };
  for (bool changed = true; changed;) {
    changed = false;
    for (usize f = 0; f < functions.size(); ++f) {
      if (reached[f] == 0) continue;
      for (u32 at = functions[f].begin; at < functions[f].end; at += words[at] >> 16) {
        if (!passes_on(words[at] & 0xffffu) || (words[at] >> 16) < 4) continue;
        const u32 result = words[at + 2];
        if (result >= bound || carries[result] != 0) continue;
        if (!takes_exact(at + 3, values_end(words, at))) continue;
        carries[result] = 1;
        changed = true;
      }
    }
  }
  for (usize f = 0; f < functions.size(); ++f) {
    if (reached[f] == 0) continue;
    for (u32 at = functions[f].begin; at < functions[f].end; at += words[at] >> 16) {
      const u32 length = words[at] >> 16;
      if (is_fma(at)) {
        if (takes_exact(at + 5, at + 8)) ++out.inexact_takes;
      } else if (rounds(words[at] & 0xffffu) && length >= 5) {
        const u32 result = words[at + 2];
        if (result < bound && decorated[result] == 0 && takes_exact(at + 3, at + 5)) {
          ++out.inexact_takes;
        }
      }
    }
  }
  out.ok = true;
  return out;
}

}  // namespace engine::spirv_exact
