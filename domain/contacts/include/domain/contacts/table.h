#pragma once

// The document's contact table, compiled (docs/subsystems/contacts.md, "The table"): names to
// surface kinds, and (source, unordered pair of kinds, strength) to a row.

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <schemas/contacts.h>
#include <string>
#include <string_view>

namespace engine::doc {
class Document;
}

namespace engine::contacts {

inline constexpr u32 k_surface_kinds = 14;
inline constexpr u32 k_contact_sources = 2;
inline constexpr u32 k_no_row = 0xFFFF'FFFFu;
inline constexpr u32 k_no_sound = 0xFFFF'FFFFu;
// The loudest a row may ask for: a stage's play takes a gain of at most 16, which is 24.08 dB.
inline constexpr f32 k_max_level_db = 24.0f;

/// The place of a kind in the order from soft to hard, which the fallback reads
/// (contact-sound-grounding.md, "What the table takes from this"). `Unknown` is 0.
u32 hardness_rank(SurfaceKind kind) noexcept;
/// The softer of two kinds; the other one when either is `Unknown`.
SurfaceKind softer_of(SurfaceKind a, SurfaceKind b) noexcept;

// One row as a lookup reads it.
struct CompiledRow {
  f32 from_mps = 0.0f;
  f32 level_db = 0.0f;
  u32 sound = k_no_sound;  // into `CompiledTable::sound`
  u32 row = k_no_row;      // the row of the record, for a message and for an event
};

struct RowAnswer {
  const CompiledRow* row = nullptr;  // null for `None` and `Below`
  RowMatch match = RowMatch::None;
};

class CompiledTable {
 public:
  /// Compiles a record. False with `error` naming the field ("rows[3].from_mps: ..."), and the
  /// table left empty.
  bool compile(const ContactTable& record, std::string* error);

  /// No row: nothing a contact could find, and nothing allocated.
  bool empty() const noexcept { return rows_.empty(); }
  bool has(ContactSource source) const noexcept {
    return sources_[static_cast<u32>(source)] != 0u;
  }

  /// A name's kind: the name itself, then what is left of it at each `/` from the right
  /// (`rock/granite`, then `rock`), then `Unknown`.
  SurfaceKind surface(std::string_view name) const noexcept;

  /// The row for a contact. The pair's own rows first, then the softer kind's against any surface,
  /// then the harder's, then the row for any two. The first of those that has rows answers, with
  /// the last of its rows whose edge `strength` reaches.
  RowAnswer find(ContactSource source, SurfaceKind a, SurfaceKind b, f32 strength) const noexcept;

  // The names the rows call sounds by, each once, in the order the rows first say them.
  u32 sound_count() const noexcept { return sounds_.size(); }
  std::string_view sound(u32 index) const noexcept { return sounds_[index]; }
  /// The compiled row of the record's row `record_row`; null for `k_no_row`.
  const CompiledRow* row(u32 record_row) const noexcept;

  f32 impact_min_mps() const noexcept { return impact_min_mps_; }
  f64 impact_repeat_s() const noexcept { return impact_repeat_s_; }
  f64 step_repeat_s() const noexcept { return step_repeat_s_; }

 private:
  struct Range {
    u32 first = 0;
    u32 count = 0;
  };
  struct Name {
    std::string name;
    SurfaceKind kind = SurfaceKind::Unknown;
  };
  static u32 key(ContactSource source, SurfaceKind a, SurfaceKind b) noexcept;

  Vector<Name> names_;        // sorted by name
  Vector<CompiledRow> rows_;  // sorted by (key, from_mps)
  Vector<Range> ranges_;      // by key
  Vector<u32> by_record_;     // the record's row to its place in `rows_`
  Vector<std::string> sounds_;
  u32 sources_[k_contact_sources] = {};
  f32 impact_min_mps_ = 0.0f;
  f64 impact_repeat_s_ = 0.0;
  f64 step_repeat_s_ = 0.0;
};

/// Reads the document's one live `ContactTable` record. True with `out` empty when there is none;
/// false with `error` naming the record and the field for one that does not read or compile, and
/// for a second record, naming both.
bool read_table(const doc::Document& document, CompiledTable& out, std::string* error);

}  // namespace engine::contacts
