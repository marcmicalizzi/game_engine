#pragma once

// `doc.diff`'s bounded summary beside its commands, so that a reader learns that twelve props were
// added in one tile without reading twelve commands (plan 06 §6.4; roadmap A15;
// docs/subsystems/protocol.md, "What a diff says in words").
//
// A pure function of the diff and the two layers. It reads no session, no other layer and no
// composed value: a layer overrides, so what a layer does not hold is "not set in this layer" and
// never "none". Everything is put in order by the diff's own content (kind, type, tile, id,
// property), so the same two layers give the same bytes whatever order the edits were made in.

#include <core/containers/vector.h>
#include <domain/doc/document.h>

#include <schemas/protocol.h>
#include <string>
#include <string_view>

namespace engine::protocol {

// What an author wrote cannot pose as the summary's own words. A type or a property's key is
// written bare only when it is all ASCII letters, digits, `_` and `.`; anything else, and every
// name and value, goes through the JSON writer, so a string stands inside quotes with a quote or a
// line end in it escaped. The mark of a cut stands after the closing quote, where no author's text
// can be. `$type`, `$parent` and `$deleted` are bare for a record's own fields alone: a key so
// named is quoted. The strings of a `DiffSummary` are written so already, and `text` copies them.

// The bounds: groups and changes listed, and the bytes kept of each type, name, property and value,
// before the JSON writer's escapes (a cut one then says how long it was). What a list leaves out is
// counted beside it.
inline constexpr u32 k_diff_max_groups = 64;
inline constexpr u32 k_diff_max_changes = 32;
inline constexpr usize k_diff_text_bytes = 96;

// A `DiffChange`'s value on a side whose record does not hold it. No JSON value is written so.
inline constexpr std::string_view k_diff_not_set = "not set in this layer";

// `diffs` is `doc::diff_records(from, to)`, in any order. Fills `text` too.
DiffSummary summarize_diff(const Vector<doc::RecordDiff>& diffs, const doc::Layer& from,
                           const doc::Layer& to);

// The words of a summary's groups and changes, a line each and no line end after the last. It reads
// nothing else, `text` included, so the words cannot say what the data does not; and it copies the
// strings as `summarize_diff` wrote them, so it is for a summary that function made.
std::string diff_summary_text(const DiffSummary& summary);

}  // namespace engine::protocol
