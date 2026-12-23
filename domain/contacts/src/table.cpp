#include <core/ids/id128.h>
#include <core/json/json_value.h>
#include <core/schema/json_reflect.h>
#include <domain/contacts/table.h>
#include <domain/doc/document.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <optional>
#include <utility>

namespace engine::contacts {

namespace {

// From soft to hard. By modulus: soil, plastic, wood, concrete, stone, ceramic, metal. The kinds
// before gravel yield or are listed as soft; their order among themselves is only fixed
// (docs/experiments/contact-sound-grounding.md). Its own array and not the enumerators' values, so
// a kind appended to the schema can take its place in the middle.
constexpr SurfaceKind k_soft_to_hard[] = {
    SurfaceKind::Unknown,  SurfaceKind::Snow,  SurfaceKind::Cloth,   SurfaceKind::Litter,
    SurfaceKind::Grass,    SurfaceKind::Sand,  SurfaceKind::Soil,    SurfaceKind::Gravel,
    SurfaceKind::Plastic,  SurfaceKind::Wood,  SurfaceKind::Concrete, SurfaceKind::Stone,
    SurfaceKind::Ceramic,  SurfaceKind::Metal,
};
static_assert(std::size(k_soft_to_hard) == k_surface_kinds,
              "contacts: every surface kind has one place in the order from soft to hard");
// A kind appended to the schema moves this, `k_surface_kinds` and the order above together.
static_assert(static_cast<u32>(SurfaceKind::Metal) + 1u == k_surface_kinds,
              "contacts: k_surface_kinds counts the schema's enumerators");

bool fail(std::string* error, std::string message) {
  if (error != nullptr) *error = std::move(message);
  return false;
}

std::string at_row(u32 row, const char* field) {
  return "rows[" + std::to_string(row) + "]." + field;
}

bool is_kind(SurfaceKind kind) noexcept { return static_cast<u32>(kind) < k_surface_kinds; }

// A field a table with rows of one source needs: there, finite and above zero.
bool needed(const std::optional<f32>& field, const char* name, const char* rows, bool zero_allowed,
            std::string* error) {
  if (!field.has_value())
    return fail(error, std::string(name) + ": needed, because the table has " + rows + " rows");
  const f32 value = *field;
  const bool in_range = std::isfinite(value) && (value > 0.0f || (zero_allowed && value == 0.0f));
  if (!in_range)
    return fail(error, std::string(name) + ": must be finite and " +
                           (zero_allowed ? "0 or more" : "above 0"));
  return true;
}

std::string hex(const Id128& id) {
  char text[Id128::k_hex_length + 1];  // to_hex writes a terminator
  id.to_hex(text);
  return std::string(text, Id128::k_hex_length);
}

}  // namespace

u32 hardness_rank(SurfaceKind kind) noexcept {
  for (u32 i = 0; i < k_surface_kinds; ++i) {
    if (k_soft_to_hard[i] == kind) return i;
  }
  return 0;
}

SurfaceKind softer_of(SurfaceKind a, SurfaceKind b) noexcept {
  if (a == SurfaceKind::Unknown) return b;
  if (b == SurfaceKind::Unknown) return a;
  return hardness_rank(b) < hardness_rank(a) ? b : a;
}

u32 CompiledTable::key(ContactSource source, SurfaceKind a, SurfaceKind b) noexcept {
  const u32 x = static_cast<u32>(a);
  const u32 y = static_cast<u32>(b);
  const u32 low = x < y ? x : y;
  const u32 high = x < y ? y : x;
  return (static_cast<u32>(source) * k_surface_kinds + low) * k_surface_kinds + high;
}

bool CompiledTable::compile(const ContactTable& record, std::string* error) {
  *this = CompiledTable{};
  CompiledTable built;

  for (u32 i = 0; i < record.surfaces.size(); ++i) {
    const SurfaceName& entry = record.surfaces[i];
    const std::string where = "surfaces[" + std::to_string(i) + "]";
    if (entry.name.empty()) return fail(error, where + ".name: must not be empty");
    if (!is_kind(entry.kind)) return fail(error, where + ".kind: not a surface kind");
    for (u32 j = 0; j < i; ++j) {
      if (record.surfaces[j].name == entry.name)
        return fail(error, where + ".name: \"" + entry.name + "\" is surfaces[" +
                               std::to_string(j) + "] already");
    }
    Name& name = built.names_.emplace_back();
    name.name = entry.name;
    name.kind = entry.kind;
  }
  std::sort(built.names_.begin(), built.names_.end(),
            [](const Name& l, const Name& r) { return l.name < r.name; });

  struct Keyed {
    CompiledRow row;
    u32 key = 0;
  };
  Vector<Keyed> keyed;
  for (u32 i = 0; i < record.rows.size(); ++i) {
    const ContactRow& row = record.rows[i];
    if (static_cast<u32>(row.source) >= k_contact_sources)
      return fail(error, at_row(i, "source") + ": not a contact source");
    if (!is_kind(row.a)) return fail(error, at_row(i, "a") + ": not a surface kind");
    if (!is_kind(row.b)) return fail(error, at_row(i, "b") + ": not a surface kind");
    if (!std::isfinite(row.from_mps) || row.from_mps < 0.0f)
      return fail(error, at_row(i, "from_mps") + ": must be finite and 0 or more");
    if (!std::isfinite(row.level_db) || row.level_db > k_max_level_db)
      return fail(error, at_row(i, "level_db") + ": must be finite and at most 24");
    Keyed entry;
    entry.key = key(row.source, row.a, row.b);
    entry.row.from_mps = row.from_mps;
    entry.row.level_db = row.level_db;
    entry.row.row = i;
    if (!row.sound.empty()) {
      u32 found = 0;
      while (found < built.sounds_.size() && built.sounds_[found] != row.sound)
        ++found;
      if (found == built.sounds_.size()) built.sounds_.push_back(row.sound);
      entry.row.sound = found;
    }
    ++built.sources_[static_cast<u32>(row.source)];
    keyed.push_back(entry);
  }
  std::sort(keyed.begin(), keyed.end(), [](const Keyed& l, const Keyed& r) {
    if (l.key != r.key) return l.key < r.key;
    if (l.row.from_mps != r.row.from_mps) return l.row.from_mps < r.row.from_mps;
    return l.row.row < r.row.row;
  });
  for (u32 i = 1; i < keyed.size(); ++i) {
    if (keyed[i].key == keyed[i - 1].key && keyed[i].row.from_mps == keyed[i - 1].row.from_mps)
      return fail(error, at_row(keyed[i].row.row, "from_mps") + ": the pair starts there in rows[" +
                             std::to_string(keyed[i - 1].row.row) +
                             "] already (a pair has no order)");
  }

  if (built.has(ContactSource::Impact)) {
    if (!needed(record.impact_min_mps, "impact_min_mps", "Impact", true, error)) return false;
    if (!needed(record.impact_repeat_s, "impact_repeat_s", "Impact", false, error)) return false;
    built.impact_min_mps_ = *record.impact_min_mps;
    built.impact_repeat_s_ = static_cast<f64>(*record.impact_repeat_s);
  }
  if (built.has(ContactSource::Step)) {
    if (!needed(record.step_repeat_s, "step_repeat_s", "Step", false, error)) return false;
    built.step_repeat_s_ = static_cast<f64>(*record.step_repeat_s);
  }

  if (!keyed.empty()) {
    built.ranges_.resize(k_contact_sources * k_surface_kinds * k_surface_kinds);
    built.by_record_.resize(keyed.size());
    built.rows_.reserve(keyed.size());
    for (u32 i = 0; i < keyed.size(); ++i) {
      Range& range = built.ranges_[keyed[i].key];
      if (range.count == 0) range.first = i;
      ++range.count;
      built.by_record_[keyed[i].row.row] = i;
      built.rows_.push_back(keyed[i].row);
    }
  }
  *this = std::move(built);
  return true;
}

SurfaceKind CompiledTable::surface(std::string_view name) const noexcept {
  while (!name.empty()) {
    const auto* found =
        std::lower_bound(names_.data(), names_.data() + names_.size(), name,
                         [](const Name& entry, std::string_view wanted) {
                           return std::string_view(entry.name) < wanted;
                         });
    if (found != names_.data() + names_.size() && found->name == name) return found->kind;
    const usize cut = name.rfind('/');
    if (cut == std::string_view::npos) break;
    name = name.substr(0, cut);
  }
  return SurfaceKind::Unknown;
}

RowAnswer CompiledTable::find(ContactSource source, SurfaceKind a, SurfaceKind b,
                              f32 strength) const noexcept {
  RowAnswer answer;
  if (rows_.empty()) return answer;
  const SurfaceKind any = SurfaceKind::Unknown;
  const SurfaceKind soft = softer_of(a, b);
  const SurfaceKind hard = soft == a ? b : a;
  struct Try {
    SurfaceKind x;
    SurfaceKind y;
    RowMatch match;
  };
  // With one kind unknown the pair's own row is already "that kind against any surface", and
  // `hard` is then `Unknown`: its try is the row for any two, which the last one names rightly.
  const Try tries[] = {{a, b, RowMatch::Exact},
                       {soft, any, RowMatch::Softer},
                       {hard, any, hard == any ? RowMatch::Any : RowMatch::Harder},
                       {any, any, RowMatch::Any}};
  for (const Try& t : tries) {
    const Range range = ranges_[key(source, t.x, t.y)];
    if (range.count == 0) continue;
    answer.match = RowMatch::Below;
    for (u32 i = 0; i < range.count; ++i) {
      const CompiledRow& row = rows_[range.first + i];
      if (row.from_mps > strength) break;
      answer.row = &row;
      answer.match = t.match;
    }
    return answer;
  }
  return answer;
}

const CompiledRow* CompiledTable::row(u32 record_row) const noexcept {
  return record_row < by_record_.size() ? &rows_[by_record_[record_row]] : nullptr;
}

bool read_table(const doc::Document& document, CompiledTable& out, std::string* error) {
  out = CompiledTable{};
  const std::string_view type = schema::type_of<ContactTable>().qualified_name;
  Id128 first;
  for (const Id128& id : document.objects()) {
    doc::ResolvedObject object;
    if (!document.resolve(id, object) || object.deleted || object.type != type) continue;
    if (!first.is_null()) {
      out = CompiledTable{};
      return fail(error, "a document holds one " + std::string(type) + ": " + hex(first) + " and " +
                             hex(id) + " are both live");
    }
    first = id;
    JsonValue properties = JsonValue::object();
    for (const auto& kv : object.properties) {
      if (kv.second != nullptr) properties.set(kv.first, *kv.second);
    }
    schema::ReadContext context;
    ContactTable record;
    std::string why;
    if (!schema::from_json(record, properties, context) || !context.ok()) {
      why = context.diagnostics.empty()
                ? std::string("unreadable")
                : context.diagnostics[0].path + ": " + context.diagnostics[0].message;
      return fail(error, std::string(type) + " " + hex(id) + ": " + why);
    }
    if (!out.compile(record, &why))
      return fail(error, std::string(type) + " " + hex(id) + ": " + why);
  }
  return true;
}

}  // namespace engine::contacts
