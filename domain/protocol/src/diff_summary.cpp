#include "diff_summary.h"

#include <core/json/json.h>
#include <domain/doc/partition.h>

#include <algorithm>

namespace engine::protocol {

namespace {

// In the order the summary lists them.
enum class ChangeKind : u8 { added, removed, deleted, undeleted, retyped, reparented, changed };

std::string_view kind_name(ChangeKind kind) noexcept {
  switch (kind) {
    case ChangeKind::added: return "added";
    case ChangeKind::removed: return "removed";
    case ChangeKind::deleted: return "deleted";
    case ChangeKind::undeleted: return "undeleted";
    case ChangeKind::retyped: return "retyped";
    case ChangeKind::reparented: return "reparented";
    case ChangeKind::changed: return "changed";
  }
  return "changed";
}

// One record under one kind of change. The views and pointers are into the diff and the layers.
struct Entry {
  ChangeKind kind = ChangeKind::added;
  bool tiled = false;
  doc::TileCoord tile;  // zero when not `tiled`
  std::string_view type;
  const doc::RecordDiff* diff = nullptr;
  const doc::ObjectRecord* from = nullptr;  // null when that layer has no record
  const doc::ObjectRecord* to = nullptr;
};

// A type both records name and do not agree on. One that a record leaves out is what an override
// does, and says nothing of the object's type: it is listed as a change to the record.
bool retyped(const Entry& e) noexcept {
  return e.diff->type_changed && !e.from->type.empty() && !e.to->type.empty();
}

// A parent that `to` sets. One it leaves out is, in the same way, a change to the record.
bool reparented(const Entry& e) noexcept {
  return e.diff->parent_changed && e.diff->parent.has_value();
}

bool same_group(const Entry& a, const Entry& b) noexcept {
  return a.kind == b.kind && a.type == b.type && a.tiled == b.tiled && a.tile == b.tile;
}

// Kind, type (by bytes), tile (x then y, records in none last), id: total, since a record is under
// one kind once.
bool listed_before(const Entry& a, const Entry& b) noexcept {
  if (a.kind != b.kind) return a.kind < b.kind;
  if (const int order = a.type.compare(b.type); order != 0) return order < 0;
  if (a.tiled != b.tiled) return a.tiled;
  if (a.tile != b.tile) return a.tile < b.tile;
  return a.diff->id < b.diff->id;
}

// `text` as a JSON string. Past k_diff_text_bytes, a JSON string of its first bytes, never ending
// inside a UTF-8 character, and then the mark, outside the quotes. The text is cut before it is
// escaped, so a cut cannot leave half an escape at the closing quote.
std::string quoted(std::string_view text, std::string_view unit = "bytes") {
  const JsonWriteOptions compact{.pretty = false};
  if (text.size() <= k_diff_text_bytes) return write_json(JsonValue(text), compact);
  usize end = k_diff_text_bytes;
  while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u)
    --end;
  return write_json(JsonValue(text.substr(0, end)), compact) + "... (cut: " +
         std::to_string(text.size()) + " " + std::string(unit) + " in all)";
}

// A word that can stand among the summary's own: it holds no space, no quote and none of the
// punctuation the summary or a reader of it joins words with. No "$", which is for own fields.
bool plain(std::string_view name) noexcept {
  for (const char c : name) {
    const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    const bool digit = c >= '0' && c <= '9';
    if (!letter && !digit && c != '_' && c != '.') return false;
  }
  return !name.empty();
}

// A type or a property's key as the summary writes it.
std::string word(std::string_view name) {
  return plain(name) && name.size() <= k_diff_text_bytes ? std::string(name) : quoted(name);
}

// Empty for a record that names no type in either layer.
std::string type_word(const Entry& e) { return e.type.empty() ? std::string() : word(e.type); }

std::string value_text(const JsonValue& value) {
  std::string_view string;
  if (value.get_string(string)) return quoted(string);
  std::string json = write_json(value, JsonWriteOptions{.pretty = false});
  return json.size() <= k_diff_text_bytes ? json : quoted(json, "bytes of JSON");
}

std::string property_text(const doc::ObjectRecord* record, std::string_view name) {
  const JsonValue* value = record != nullptr ? record->properties.find_value(name) : nullptr;
  return value != nullptr ? value_text(*value) : std::string(k_diff_not_set);
}

std::string deleted_text(const doc::ObjectRecord* record) {
  if (record == nullptr) return std::string(k_diff_not_set);
  return record->deleted ? "true" : "false";
}

std::string type_text(const doc::ObjectRecord* record) {
  if (record == nullptr || record->type.empty()) return std::string(k_diff_not_set);
  return quoted(record->type);
}

std::string parent_text(const doc::ObjectRecord* record) {
  if (record == nullptr || !record->parent.has_value()) return std::string(k_diff_not_set);
  char hex[Id128::k_hex_length + 1];
  record->parent->to_hex(hex);
  return quoted(std::string_view(hex, Id128::k_hex_length));
}

std::string record_name(const Entry& e) {
  for (const doc::ObjectRecord* record : {e.to, e.from}) {
    if (record == nullptr) continue;
    const JsonValue* value = record->properties.find_value(std::string_view("name"));
    std::string_view name;
    if (value != nullptr && value->get_string(name)) return quoted(name);
  }
  return {};
}

// The next change to fill in, or null, counted, once the list is full: a value past the bound is
// never written out.
DiffChange* next_change(const Entry& e, DiffSummary& out) {
  if (out.changes.size() >= k_diff_max_changes) {
    ++out.changes_left_out;
    return nullptr;
  }
  DiffChange& change = out.changes.emplace_back();
  change.id = e.diff->id;
  change.type = type_word(e);
  change.name = record_name(e);
  return &change;
}

// One of the record's own fields, by the name only this function writes bare.
void list_field(const Entry& e, std::string_view field,
                std::string (*text)(const doc::ObjectRecord*), DiffSummary& out) {
  if (DiffChange* change = next_change(e, out); change != nullptr) {
    change->property = std::string(field);
    change->from = text(e.from);
    change->to = text(e.to);
  }
}

void list_changes(const Entry& e, DiffSummary& out) {
  const bool drops_parent = e.diff->parent_changed && !reparented(e);
  // The record that is an override where the other defines the object. What it leaves out (the type
  // always) is what makes it one, so that is counted and not listed: a layer of overrides would
  // fill the list with it and leave no room for what they set.
  const doc::ObjectRecord* override_side = nullptr;
  if (e.diff->type_changed && !retyped(e)) override_side = e.to->type.empty() ? e.to : e.from;
  switch (e.kind) {
    case ChangeKind::added:
    case ChangeKind::removed: break;
    case ChangeKind::deleted:
    case ChangeKind::undeleted: list_field(e, "$deleted", &deleted_text, out); break;
    case ChangeKind::retyped: list_field(e, "$type", &type_text, out); break;
    case ChangeKind::reparented: list_field(e, "$parent", &parent_text, out); break;
    case ChangeKind::changed:
      if (override_side != nullptr) {
        out.changes_left_out += drops_parent ? 2u : 1u;
      } else if (drops_parent) {
        list_field(e, "$parent", &parent_text, out);
      }
      // In name order, as the diff holds them.
      for (const doc::PropertyChange& p : e.diff->properties) {
        if (override_side != nullptr && override_side->properties.find_value(p.name) == nullptr) {
          ++out.changes_left_out;
          continue;
        }
        DiffChange* change = next_change(e, out);
        if (change == nullptr) continue;
        change->property = word(p.name);
        change->from = property_text(e.from, p.name);
        change->to = p.removed ? std::string(k_diff_not_set) : value_text(p.value);
      }
      break;
  }
}

void left_out_line(std::string& text, u32 count, std::string_view what) {
  if (count == 0) return;
  text += std::to_string(count) + " more " + std::string(what) + (count == 1 ? "" : "s") +
          " left out\n";
}

}  // namespace

DiffSummary summarize_diff(const Vector<doc::RecordDiff>& diffs, const doc::Layer& from,
                           const doc::Layer& to) {
  Vector<Entry> entries;
  entries.reserve(diffs.size());
  for (const doc::RecordDiff& d : diffs) {
    Entry e;
    e.diff = &d;
    e.from = d.added ? nullptr : from.find(d.id);
    e.to = d.removed ? nullptr : to.find(d.id);
    // Where the record is: in the layer the diff leads to, unless it is gone from there.
    const doc::ObjectRecord* placed = e.to != nullptr ? e.to : e.from;
    if (placed == nullptr) continue;
    const doc::Layer& holder = e.to != nullptr ? to : from;
    e.tiled = doc::tile_of(*placed, holder.partition(), e.tile);
    if (!e.tiled) e.tile = {};
    // The type the record had, so that a retyped one is counted as what it was.
    if (e.from != nullptr) e.type = e.from->type;
    if (e.type.empty() && e.to != nullptr) e.type = e.to->type;

    const auto file_under = [&entries, &e](ChangeKind kind) {
      e.kind = kind;
      entries.push_back(e);
    };
    if (d.added) file_under(ChangeKind::added);
    if (d.removed) file_under(ChangeKind::removed);
    // Read from the records and not from the diff's flag, which an added or a removed record does
    // not set: a tombstone that one layer alone holds arrives or goes with its record.
    const bool was_deleted = e.from != nullptr && e.from->deleted;
    const bool is_deleted = e.to != nullptr && e.to->deleted;
    if (was_deleted != is_deleted)
      file_under(is_deleted ? ChangeKind::deleted : ChangeKind::undeleted);
    const bool is_retyped = retyped(e);
    const bool is_reparented = reparented(e);
    if (is_retyped) file_under(ChangeKind::retyped);
    if (is_reparented) file_under(ChangeKind::reparented);
    if (!d.properties.empty() || d.type_changed != is_retyped ||
        d.parent_changed != is_reparented)
      file_under(ChangeKind::changed);
  }
  std::sort(entries.begin(), entries.end(), listed_before);

  DiffSummary out;
  for (u32 begin = 0; begin < entries.size();) {
    const Entry& first = entries[begin];
    u32 end = begin + 1;
    while (end < entries.size() && same_group(first, entries[end]))
      ++end;
    if (out.groups.size() < k_diff_max_groups) {
      DiffGroup& group = out.groups.emplace_back();
      group.kind = std::string(kind_name(first.kind));
      group.type = type_word(first);
      group.tiled = first.tiled;
      group.tile_x = first.tile.x;
      group.tile_y = first.tile.y;
      group.count = end - begin;
    } else {
      ++out.groups_left_out;
    }
    begin = end;
  }
  for (const Entry& e : entries)
    list_changes(e, out);
  out.text = diff_summary_text(out);
  return out;
}

std::string diff_summary_text(const DiffSummary& summary) {
  if (summary.groups.empty()) return "nothing changed: the two layers hold the same records";
  std::string text;
  for (const DiffGroup& g : summary.groups) {
    text += std::to_string(g.count) + " ";
    if (!g.type.empty()) {
      text += g.type;
    } else {
      text += g.count == 1 ? "untyped record" : "untyped records";
    }
    text += " " + g.kind;
    if (g.tiled)
      text += " in tile (" + std::to_string(g.tile_x) + ", " + std::to_string(g.tile_y) + ")";
    text += "\n";
  }
  left_out_line(text, summary.groups_left_out, "group");
  for (const DiffChange& c : summary.changes) {
    char hex[Id128::k_hex_length + 1];
    c.id.to_hex(hex);
    text += c.type.empty() ? std::string("untyped record") : c.type;
    text += " ";
    text += hex;
    if (!c.name.empty()) text += " " + c.name;
    text += ": " + c.property + " was " + c.from + ", now " + c.to + "\n";
  }
  left_out_line(text, summary.changes_left_out, "change");
  text.pop_back();
  return text;
}

}  // namespace engine::protocol
