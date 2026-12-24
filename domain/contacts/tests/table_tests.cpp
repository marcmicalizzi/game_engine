// The contact table (docs/subsystems/contacts.md, "The table"): the pair's symmetry, the bands, the
// fallback's order, the refusals, and the record in a document.
#include <core/ids/id128.h>
#include <core/json/json.h>
#include <domain/contacts/table.h>
#include <domain/doc/document.h>

#include <doctest/doctest.h>

#include <initializer_list>
#include <limits>
#include <schemas/contacts.h>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::contacts;

namespace {

ContactRow impact(SurfaceKind a, SurfaceKind b, f32 from, const char* sound) {
  ContactRow row;
  row.source = ContactSource::Impact;
  row.a = a;
  row.b = b;
  row.from_mps = from;
  row.sound = sound;
  return row;
}

ContactTable with_times() {
  ContactTable record;
  record.impact_min_mps = 0.5f;
  record.impact_repeat_s = 0.25f;
  record.step_repeat_s = 0.25f;
  return record;
}

std::string refusal(const ContactTable& record) {
  CompiledTable table;
  std::string error;
  CHECK_FALSE(table.compile(record, &error));
  CHECK(table.empty());
  return error;
}

bool starts_with(const std::string& text, std::string_view head) {
  return std::string_view(text).substr(0, head.size()) == head;
}

std::string_view sound_of(const CompiledTable& table, const RowAnswer& answer) {
  return answer.row == nullptr || answer.row->sound == k_no_sound ? std::string_view()
                                                                  : table.sound(answer.row->sound);
}

Id128 record_id(u64 n) { return Id128::from_parts(0x5176, n); }

}  // namespace

TEST_CASE("contacts: a pair has no order") {
  ContactTable record = with_times();
  record.rows.push_back(impact(SurfaceKind::Wood, SurfaceKind::Stone, 0.0f, "wood on stone"));
  record.rows.push_back(impact(SurfaceKind::Sand, SurfaceKind::Unknown, 0.0f, "sand"));
  record.rows.push_back(impact(SurfaceKind::Unknown, SurfaceKind::Metal, 1.0f, "metal"));
  record.rows.push_back(impact(SurfaceKind::Unknown, SurfaceKind::Unknown, 2.0f, "any"));
  CompiledTable table;
  std::string error;
  REQUIRE_MESSAGE(table.compile(record, &error), error);
  for (u32 a = 0; a < k_surface_kinds; ++a) {
    for (u32 b = 0; b < k_surface_kinds; ++b) {
      for (const f32 strength : {0.0f, 1.0f, 3.0f}) {
        const SurfaceKind x = static_cast<SurfaceKind>(a);
        const SurfaceKind y = static_cast<SurfaceKind>(b);
        const RowAnswer one = table.find(ContactSource::Impact, x, y, strength);
        const RowAnswer other = table.find(ContactSource::Impact, y, x, strength);
        CHECK(one.row == other.row);
        CHECK(one.match == other.match);
      }
    }
  }
}

TEST_CASE("contacts: a strength takes the last band whose edge it reaches") {
  ContactTable record = with_times();
  // Out of order on purpose: the edges decide.
  record.rows.push_back(impact(SurfaceKind::Wood, SurfaceKind::Stone, 4.0f, "crash"));
  record.rows.push_back(impact(SurfaceKind::Stone, SurfaceKind::Wood, 1.0f, "tap"));
  record.rows.push_back(impact(SurfaceKind::Wood, SurfaceKind::Stone, 2.0f, "knock"));
  record.rows[2].level_db = 6.0f;
  CompiledTable table;
  std::string error;
  REQUIRE_MESSAGE(table.compile(record, &error), error);
  const auto at = [&](f32 strength) {
    return table.find(ContactSource::Impact, SurfaceKind::Wood, SurfaceKind::Stone, strength);
  };
  CHECK(at(0.99f).row == nullptr);
  CHECK(at(0.99f).match == RowMatch::Below);
  CHECK(sound_of(table, at(1.0f)) == "tap");
  CHECK(sound_of(table, at(1.99f)) == "tap");
  CHECK(sound_of(table, at(2.0f)) == "knock");
  CHECK(sound_of(table, at(4.0f)) == "crash");
  CHECK(sound_of(table, at(400.0f)) == "crash");
  REQUIRE(at(2.0f).row != nullptr);
  CHECK(at(2.0f).row->level_db == 6.0f);
  CHECK(at(2.0f).row->row == 2u);
  REQUIRE(table.row(2) != nullptr);
  CHECK(table.row(2) == at(2.0f).row);
  CHECK(table.row(3) == nullptr);
  CHECK(table.row(k_no_row) == nullptr);
}

TEST_CASE("contacts: a missing row falls to the softer kind - the harder - any - and then says so") {
  ContactTable record = with_times();
  record.rows.push_back(impact(SurfaceKind::Wood, SurfaceKind::Unknown, 0.0f, "wood"));
  record.rows.push_back(impact(SurfaceKind::Stone, SurfaceKind::Unknown, 0.0f, "stone"));
  CompiledTable table;
  std::string error;
  REQUIRE_MESSAGE(table.compile(record, &error), error);
  const auto find = [&](SurfaceKind a, SurfaceKind b) {
    return table.find(ContactSource::Impact, a, b, 1.0f);
  };
  // Wood is the softer of the two, and its own row answers.
  CHECK(sound_of(table, find(SurfaceKind::Stone, SurfaceKind::Wood)) == "wood");
  CHECK(find(SurfaceKind::Stone, SurfaceKind::Wood).match == RowMatch::Softer);
  // Grass has no row, so the harder kind's answers.
  CHECK(sound_of(table, find(SurfaceKind::Grass, SurfaceKind::Stone)) == "stone");
  CHECK(find(SurfaceKind::Grass, SurfaceKind::Stone).match == RowMatch::Harder);
  // A kind nobody named, against stone: that is the row's own words.
  CHECK(find(SurfaceKind::Unknown, SurfaceKind::Stone).match == RowMatch::Exact);
  // Nothing for either, and no row for any two.
  CHECK(find(SurfaceKind::Grass, SurfaceKind::Sand).match == RowMatch::None);
  CHECK(find(SurfaceKind::Unknown, SurfaceKind::Unknown).match == RowMatch::None);
  // Steps are another scale: no impact row answers one.
  CHECK(table.find(ContactSource::Step, SurfaceKind::Wood, SurfaceKind::Stone, 1.0f).match ==
        RowMatch::None);

  record.rows.push_back(impact(SurfaceKind::Unknown, SurfaceKind::Unknown, 0.0f, "any"));
  REQUIRE_MESSAGE(table.compile(record, &error), error);
  CHECK(sound_of(table, find(SurfaceKind::Grass, SurfaceKind::Sand)) == "any");
  CHECK(find(SurfaceKind::Grass, SurfaceKind::Sand).match == RowMatch::Any);
  CHECK(find(SurfaceKind::Unknown, SurfaceKind::Grass).match == RowMatch::Any);
}

TEST_CASE("contacts: the order from soft to hard holds each kind once") {
  bool seen[k_surface_kinds] = {};
  for (u32 k = 0; k < k_surface_kinds; ++k) {
    const u32 rank = hardness_rank(static_cast<SurfaceKind>(k));
    REQUIRE(rank < k_surface_kinds);
    CHECK_FALSE(seen[rank]);
    seen[rank] = true;
  }
  // The order the grounding page gives by modulus.
  const SurfaceKind by_modulus[] = {SurfaceKind::Soil,     SurfaceKind::Plastic,
                                    SurfaceKind::Wood,     SurfaceKind::Concrete,
                                    SurfaceKind::Stone,    SurfaceKind::Ceramic,
                                    SurfaceKind::Metal};
  for (u32 i = 1; i < 7u; ++i)
    CHECK(hardness_rank(by_modulus[i - 1]) < hardness_rank(by_modulus[i]));
  CHECK(softer_of(SurfaceKind::Metal, SurfaceKind::Snow) == SurfaceKind::Snow);
  CHECK(softer_of(SurfaceKind::Unknown, SurfaceKind::Metal) == SurfaceKind::Metal);
}

TEST_CASE("contacts: a name's kind is its own - then its leading part's") {
  ContactTable record;
  const auto name = [&](const char* text, SurfaceKind kind) {
    SurfaceName entry;
    entry.name = text;
    entry.kind = kind;
    record.surfaces.push_back(entry);
  };
  name("rock", SurfaceKind::Stone);
  name("palm", SurfaceKind::Wood);
  name("palm/leaf", SurfaceKind::Litter);
  CompiledTable table;
  std::string error;
  REQUIRE_MESSAGE(table.compile(record, &error), error);
  CHECK(table.empty());  // names and no rows: nothing a contact could find
  CHECK(table.surface("rock") == SurfaceKind::Stone);
  CHECK(table.surface("rock/granite") == SurfaceKind::Stone);
  CHECK(table.surface("rock/granite/wet") == SurfaceKind::Stone);
  CHECK(table.surface("palm/bark") == SurfaceKind::Wood);
  CHECK(table.surface("palm/leaf") == SurfaceKind::Litter);
  CHECK(table.surface("rocky") == SurfaceKind::Unknown);
  CHECK(table.surface("") == SurfaceKind::Unknown);
}

TEST_CASE("contacts: a table is refused by the field's name") {
  const f32 not_a_number = std::numeric_limits<f32>::quiet_NaN();
  ContactTable good = with_times();
  good.rows.push_back(impact(SurfaceKind::Wood, SurfaceKind::Stone, 1.0f, "tap"));

  ContactTable bad = good;
  bad.rows.push_back(impact(SurfaceKind::Wood, SurfaceKind::Stone, not_a_number, "x"));
  CHECK(starts_with(refusal(bad), "rows[1].from_mps:"));
  bad = good;
  bad.rows.push_back(impact(SurfaceKind::Wood, SurfaceKind::Stone, -1.0f, "x"));
  CHECK(starts_with(refusal(bad), "rows[1].from_mps:"));
  // The same pair the other way round, at the same edge.
  bad = good;
  bad.rows.push_back(impact(SurfaceKind::Stone, SurfaceKind::Wood, 1.0f, "x"));
  CHECK(starts_with(refusal(bad), "rows[1].from_mps:"));
  bad = good;
  bad.rows[0].level_db = 24.5f;
  CHECK(starts_with(refusal(bad), "rows[0].level_db:"));
  bad = good;
  bad.impact_min_mps.reset();
  CHECK(starts_with(refusal(bad), "impact_min_mps:"));
  bad = good;
  bad.impact_repeat_s = 0.0f;
  CHECK(starts_with(refusal(bad), "impact_repeat_s:"));
  bad = good;
  bad.rows[0].source = ContactSource::Step;
  bad.step_repeat_s.reset();
  CHECK(starts_with(refusal(bad), "step_repeat_s:"));
  bad = good;
  bad.surfaces.push_back(SurfaceName{});
  CHECK(starts_with(refusal(bad), "surfaces[0].name:"));
  SurfaceName rock;
  rock.name = "rock";
  rock.kind = SurfaceKind::Stone;
  bad = good;
  bad.surfaces.push_back(rock);
  bad.surfaces.push_back(rock);
  CHECK(starts_with(refusal(bad), "surfaces[1].name:"));

  // A table with steps alone needs no impact field.
  ContactTable steps;
  steps.step_repeat_s = 0.25f;
  steps.rows.push_back(impact(SurfaceKind::Unknown, SurfaceKind::Sand, 0.0f, "sand step"));
  steps.rows[0].source = ContactSource::Step;
  CompiledTable table;
  std::string error;
  CHECK_MESSAGE(table.compile(steps, &error), error);
  CHECK(table.has(ContactSource::Step));
  CHECK_FALSE(table.has(ContactSource::Impact));
}

TEST_CASE("contacts: a document's one table is read - and a second is refused") {
  const std::string type = schema::type_of<ContactTable>().qualified_name;
  doc::Document document;
  document.add_layer("base", doc::LayerRole::Base);
  CompiledTable table;
  std::string error;
  REQUIRE_MESSAGE(read_table(document, table, &error), error);
  CHECK(table.empty());

  JsonValue value;
  REQUIRE(parse_json(R"({"surfaces": [{"name": "rock", "kind": "Stone"}],
                         "rows": [{"source": "Impact", "a": "Wood", "b": "Stone", "from_mps": 1,
                                   "sound": "tap", "level_db": -3}],
                         "impact_min_mps": 0.5, "impact_repeat_s": 0.25})",
                     value)
              .ok);
  REQUIRE(document.apply(doc::cmd_create(record_id(1), type, Id128{}, std::move(value)), nullptr,
                         nullptr));
  REQUIRE_MESSAGE(read_table(document, table, &error), error);
  CHECK(table.surface("rock/granite") == SurfaceKind::Stone);
  CHECK(sound_of(table, table.find(ContactSource::Impact, SurfaceKind::Stone, SurfaceKind::Wood,
                                   1.5f)) == "tap");

  REQUIRE(document.apply(doc::cmd_create(record_id(2), type, Id128{}, JsonValue::object()),
                         nullptr, nullptr));
  CHECK_FALSE(read_table(document, table, &error));
  CHECK(table.empty());
  CHECK(error.find("both live") != std::string::npos);

  // One that does not compile names its record's field.
  REQUIRE(document.apply(doc::cmd_delete(record_id(2)), nullptr, nullptr));
  REQUIRE(document.apply(doc::cmd_set(record_id(1), "impact_min_mps", JsonValue(-1.0)), nullptr,
                         nullptr));
  CHECK_FALSE(read_table(document, table, &error));
  CHECK(error.find("impact_min_mps:") != std::string::npos);
}
