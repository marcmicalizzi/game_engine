// `doc.diff`'s summary (docs/subsystems/protocol.md, "What a diff says in words"; plan 06 §6.4;
// roadmap A15) as the pure function it is: groups by kind, type and tile, the values that changed,
// both bounded with a count of what was left out, one order whatever order the edits were made in,
// and the words made from the value. The method that carries it is in protocol_tests.cpp and the
// tool in apps/mcp_bridge/tests/mcp_tests.cpp.
#include "../src/diff_summary.h"

#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/doc/document.h>

#include <doctest/doctest.h>

#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

using namespace engine;
using namespace engine::protocol;

namespace {

const char* k_prop = "engine.protocol.test.Prop";
const char* k_note = "engine.protocol.test.Note";

Id128 oid(u64 n) { return Id128::from_parts(0x20, n); }

// oid(n) as the summary writes it, for n below 10.
std::string id_text(u32 n) { return "0000000000000020000000000000000" + std::to_string(n); }

doc::ObjectRecord record(u64 n, const char* type,
                         std::initializer_list<std::pair<const char*, JsonValue>> values = {}) {
  doc::ObjectRecord r;
  r.id = oid(n);
  r.type = type;
  for (const auto& [name, value] : values)
    r.properties.insert_or_assign(std::string(name), value);
  return r;
}

JsonValue position(f64 x, f64 z) {
  JsonValue p = JsonValue::array();
  p.push_back(JsonValue(x));
  p.push_back(JsonValue(0.0));
  p.push_back(JsonValue(z));
  return p;
}

doc::ObjectRecord placed(u64 n, f64 x, f64 z) {
  return record(n, k_prop, {{"position", position(x, z)}});
}

doc::Layer layer(const char* name) { return doc::Layer(name, doc::LayerRole::Base); }

// A layer on a 64 m grid, by each type's own `position` field.
doc::Layer grid_layer(const char* name) {
  doc::Layer l = layer(name);
  doc::LayerPartition partition;
  partition.tile_size = 64;
  l.set_partition(partition);
  return l;
}

DiffSummary summarize(const doc::Layer& from, const doc::Layer& to) {
  return summarize_diff(doc::diff_records(from, to), from, to);
}

std::string bytes(const DiffSummary& summary) { return write_json(schema::to_json(summary)); }

}  // namespace

TEST_CASE("diff summary: equal layers say that nothing changed") {
  doc::Layer a = grid_layer("a");
  a.set(placed(1, 10, 10));
  doc::Layer b = grid_layer("b");
  b.set(placed(1, 10, 10));
  const DiffSummary s = summarize(a, b);
  CHECK(s.groups.empty());
  CHECK(s.groups_left_out == 0);
  CHECK(s.changes.empty());
  CHECK(s.changes_left_out == 0);
  CHECK(s.text == "nothing changed: the two layers hold the same records");
}

TEST_CASE("diff summary: twelve records added in one tile are one group of twelve") {
  const doc::Layer a = grid_layer("a");
  doc::Layer b = grid_layer("b");
  // x 193 to 204 and z 449 on a 64 m grid: tile (3, 7).
  for (u32 n = 1; n <= 12; ++n)
    b.set(placed(n, 192.0 + n, 449.0));
  const DiffSummary s = summarize(a, b);
  REQUIRE(s.groups.size() == 1);
  CHECK(s.groups[0].kind == "added");
  CHECK(s.groups[0].type == k_prop);
  CHECK(s.groups[0].tiled);
  CHECK(s.groups[0].tile_x == 3);
  CHECK(s.groups[0].tile_y == 7);
  CHECK(s.groups[0].count == 12);
  CHECK(s.changes.empty());
  CHECK(s.text == "12 engine.protocol.test.Prop added in tile (3, 7)");
}

TEST_CASE("diff summary: groups go by kind, type, then tile, with the untiled last") {
  doc::Layer a = grid_layer("a");
  a.set(placed(9, 1, 1));  // removed: the kind listed after every added one, whatever its tile
  doc::Layer b = grid_layer("b");
  // Ids against the order asked for: the last tile first, the type that sorts first last.
  b.set(record(1, k_prop));  // no position
  b.set(placed(2, 200, 450));
  b.set(placed(3, 201, 450));
  b.set(placed(4, 200, 1));
  b.set(placed(5, -1, 130));
  b.set(record(6, k_note));  // a type with no position
  const DiffSummary s = summarize(a, b);
  CHECK(s.text ==
        "1 engine.protocol.test.Note added\n"
        "1 engine.protocol.test.Prop added in tile (-1, 2)\n"
        "1 engine.protocol.test.Prop added in tile (3, 0)\n"
        "2 engine.protocol.test.Prop added in tile (3, 7)\n"
        "1 engine.protocol.test.Prop added\n"
        "1 engine.protocol.test.Prop removed in tile (0, 0)");
}

TEST_CASE("diff summary: a layer with no partition has no tiles") {
  const doc::Layer a = layer("a");
  doc::Layer b = layer("b");
  b.set(placed(1, 10, 10));
  b.set(placed(2, 1000, 1000));
  const DiffSummary s = summarize(a, b);
  REQUIRE(s.groups.size() == 1);
  CHECK_FALSE(s.groups[0].tiled);
  CHECK(s.groups[0].count == 2);
  CHECK(s.text == "2 engine.protocol.test.Prop added");
}

TEST_CASE("diff summary: a removal, a re-parenting and a type change are three kinds") {
  doc::Layer a = layer("a");
  a.set(record(1, k_prop));
  a.set(record(2, k_prop));
  a.set(record(3, k_prop));
  doc::Layer b = layer("b");
  doc::ObjectRecord moved = record(2, k_prop);
  moved.parent = oid(3);
  b.set(moved);
  b.set(record(3, k_note));
  const DiffSummary s = summarize(a, b);
  REQUIRE(s.groups.size() == 3);
  CHECK(s.text ==
        "1 engine.protocol.test.Prop removed\n"
        "1 engine.protocol.test.Prop retyped\n"
        "1 engine.protocol.test.Prop reparented\n"
        "engine.protocol.test.Prop " +
            id_text(3) +
            ": $type was \"engine.protocol.test.Prop\", now \"engine.protocol.test.Note\"\n"
            "engine.protocol.test.Prop " +
            id_text(2) + ": $parent was not set in this layer, now \"" + id_text(3) + "\"");
}

TEST_CASE("diff summary: a tombstone is a deletion, and taking it off is not") {
  const doc::Layer none = layer("none");
  doc::Layer hidden = layer("hidden");
  doc::ObjectRecord tombstone = record(1, "");
  tombstone.deleted = true;
  hidden.set(tombstone);
  // Held by `to` alone: the record is added, and what it does is delete the object.
  CHECK(summarize(none, hidden).text ==
        "1 untyped record added\n"
        "1 untyped record deleted\n"
        "untyped record " +
            id_text(1) + ": $deleted was not set in this layer, now true");
  doc::Layer shown = layer("shown");
  shown.set(record(1, ""));
  CHECK(summarize(hidden, shown).text == "1 untyped record undeleted\nuntyped record " +
                                             id_text(1) + ": $deleted was true, now false");
  // And held by `from` alone, it goes with its record: the same two kinds the other way.
  CHECK(summarize(hidden, none).text ==
        "1 untyped record removed\n"
        "1 untyped record undeleted\n"
        "untyped record " +
            id_text(1) + ": $deleted was true, now not set in this layer");
}

TEST_CASE("diff summary: a changed property names both values, and a long one says it was cut") {
  // One byte and 200 two-byte characters: 401 bytes, and byte 96 is inside the 48th of the 200.
  std::string longest = "x";
  std::string kept = "x";
  for (u32 i = 0; i < 200; ++i)
    longest += "\xC3\xA9";
  for (u32 i = 0; i < 47; ++i)
    kept += "\xC3\xA9";
  // Sixty zeros: 121 bytes of JSON, of which 96 end at the 48th zero.
  JsonValue zeros = JsonValue::array();
  std::string kept_zeros = "[";
  for (u32 i = 0; i < 60; ++i)
    zeros.push_back(JsonValue(u32{0}));
  for (u32 i = 0; i < 47; ++i)
    kept_zeros += "0,";
  kept_zeros += "0";
  doc::Layer a = layer("a");
  a.set(record(1, k_prop,
               {{"name", JsonValue("well")},
                {"color", JsonValue(u32{1})},
                {"motto", JsonValue("short")}}));
  doc::Layer b = layer("b");
  b.set(record(1, k_prop,
               {{"name", JsonValue("well")},
                {"color", JsonValue(u32{2})},
                {"motto", JsonValue(longest)},
                {"path", zeros}}));
  const DiffSummary s = summarize(a, b);
  REQUIRE(s.changes.size() == 3);
  CHECK(s.changes[0].id == oid(1));
  CHECK(s.changes[0].type == k_prop);
  CHECK(s.changes[0].name == "\"well\"");
  CHECK(s.changes[0].property == "color");
  CHECK(s.changes[0].from == "1");
  CHECK(s.changes[0].to == "2");
  CHECK(s.changes[1].property == "motto");
  CHECK(s.changes[1].from == "\"short\"");
  // The quote closes before the mark, so no value can hold the mark where a cut puts it.
  CHECK(s.changes[1].to == "\"" + kept + "\"... (cut: 401 bytes in all)");
  CHECK(s.changes[2].to == "\"" + kept_zeros + "\"... (cut: 121 bytes of JSON in all)");
  const std::string line =
      "engine.protocol.test.Prop " + id_text(1) + " \"well\": color was 1, now 2\n";
  CHECK(s.text.find("1 engine.protocol.test.Prop changed\n" + line) == 0);
}

TEST_CASE("diff summary: what a layer does not hold is not set in this layer") {
  // An override, as a layer above the one that defines the object holds it: `color` may well have
  // a value underneath, which the summary did not read and does not claim to know.
  doc::Layer a = layer("a");
  a.set(record(1, "",
               {{"note", JsonValue("not set in this layer")}, {"scale", JsonValue(u32{2})}}));
  doc::Layer b = layer("b");
  b.set(record(1, "", {{"color", JsonValue(u32{5})}, {"note", JsonValue("x")}}));
  const DiffSummary s = summarize(a, b);
  REQUIRE(s.changes.size() == 3);
  const std::string not_set(k_diff_not_set);
  CHECK(s.changes[0].from == not_set);
  CHECK(s.changes[0].to == "5");
  // A string that spells the words is JSON, and so has its quotes.
  CHECK(s.changes[1].from == "\"not set in this layer\"");
  CHECK(s.changes[2].to == not_set);
  const std::string who = "untyped record " + id_text(1);
  CHECK(s.text == "1 untyped record changed\n" + who +
                      ": color was not set in this layer, now 5\n" + who +
                      ": note was \"not set in this layer\", now \"x\"\n" + who +
                      ": scale was 2, now not set in this layer");
}

TEST_CASE("diff summary: an override that names no type or parent is changed and not retyped") {
  doc::Layer defining = layer("base");
  doc::ObjectRecord whole =
      record(1, k_prop, {{"color", JsonValue(u32{1})}, {"scale", JsonValue(u32{2})}});
  whole.parent = oid(2);
  defining.set(whole);
  doc::Layer above = layer("quest");
  above.set(record(1, "", {{"color", JsonValue(u32{5})}}));
  const DiffSummary s = summarize(defining, above);
  // The type, the parent and the scale it leaves out are counted; what it sets is listed.
  CHECK(s.changes_left_out == 3);
  CHECK(s.text == "1 engine.protocol.test.Prop changed\nengine.protocol.test.Prop " + id_text(1) +
                      ": color was 1, now 5\n3 more changes left out");
}

TEST_CASE("diff summary: what an author wrote stands in quotes and cannot pose as the summary") {
  // A quote, a line end, the joint a reader puts between lines, a group line and the mark of a cut,
  // as a type, a name, a key and a value at once.
  const std::string posing =
      "x\"\n; 40 engine.scene.MeshPlacement removed... (cut: 9 bytes in all)";
  const std::string q =
      R"q("x\"\n; 40 engine.scene.MeshPlacement removed... (cut: 9 bytes in all)")q";
  doc::Layer a = layer("a");
  a.set(record(1, posing.c_str(), {{"name", JsonValue(posing)}}));
  doc::Layer b = layer("b");
  // A key named as the record's own field is, and a value whose 96th byte is a quote to escape.
  b.set(record(1, posing.c_str(),
               {{"name", JsonValue(posing)},
                {posing.c_str(), JsonValue(posing)},
                {"$type", JsonValue("engine.Other")},
                {"z", JsonValue(std::string(95, 'a') + "\"" + std::string(104, 'b'))}}));
  const std::string who = "\n" + q + " " + id_text(1) + " " + q + ": ";
  const std::string unset = " was not set in this layer, now ";
  CHECK(summarize(a, b).text == "1 " + q + " changed" + who + "\"$type\"" + unset +
                                    "\"engine.Other\"" + who + q + unset + q + who + "z" + unset +
                                    "\"" + std::string(95, 'a') +
                                    "\\\"\"... (cut: 200 bytes in all)");
}

TEST_CASE("diff summary: a hundred groups list 64 and count 36, and forty changes 32 and 8") {
  {
    const doc::Layer a = grid_layer("a");
    doc::Layer b = grid_layer("b");
    for (u32 n = 0; n < 100; ++n)
      b.set(placed(n + 1, n * 64.0 + 1.0, 1.0));  // tile (n, 0)
    const DiffSummary s = summarize(a, b);
    REQUIRE(s.groups.size() == 64);
    CHECK(s.groups[0].tile_x == 0);
    CHECK(s.groups[63].tile_x == 63);
    CHECK(s.groups_left_out == 36);
    CHECK(s.text.ends_with(
        "\n1 engine.protocol.test.Prop added in tile (63, 0)\n36 more groups left out"));
  }
  {
    doc::Layer a = layer("a");
    doc::Layer b = layer("b");
    for (u32 n = 1; n <= 40; ++n) {
      a.set(record(n, k_prop, {{"color", JsonValue(u32{0})}}));
      b.set(record(n, k_prop, {{"color", JsonValue(n)}}));
    }
    const DiffSummary s = summarize(a, b);
    REQUIRE(s.groups.size() == 1);
    CHECK(s.groups[0].count == 40);  // the group counts what the list leaves out
    REQUIRE(s.changes.size() == 32);
    CHECK(s.changes[31].id == oid(32));
    CHECK(s.changes[31].to == "32");
    CHECK(s.changes_left_out == 8);
    CHECK(s.text.ends_with("color was 0, now 32\n8 more changes left out"));
  }
}

TEST_CASE("diff summary: the same edits in another order give the same bytes") {
  doc::Layer a = grid_layer("a");
  for (u32 n = 1; n <= 20; ++n)
    a.set(placed(n, n * 40.0, 1.0));
  // Record n loses its record, moves, is recoloured or is retyped, by n's remainder; 21 to 30 are
  // new. Applied from either end.
  const auto edit = [](doc::Layer& l, u32 n) {
    if (n > 20) {
      l.set(record(n, n % 2 == 0 ? k_prop : k_note));
    } else if (n % 4 == 0) {
      l.remove(oid(n));
    } else if (n % 4 == 1) {
      l.set(placed(n, n * 40.0, 500.0));
    } else if (n % 4 == 2) {
      doc::ObjectRecord r = placed(n, n * 40.0, 1.0);
      r.properties.insert_or_assign(std::string("color"), JsonValue(n));
      l.set(r);
    } else {
      l.set(record(n, k_note));
    }
  };
  doc::Layer up = a;
  for (u32 n = 1; n <= 30; ++n)
    edit(up, n);
  doc::Layer down = a;
  for (u32 n = 30; n >= 1; --n)
    edit(down, n);
  // The premise, which is the layers' own: they keep records by id, so the two are one layer.
  REQUIRE(up == down);
  const std::string expected = bytes(summarize(a, up));
  CHECK(bytes(summarize(a, down)) == expected);

  // The check that holds the summary's own order: the records of the diff from last to first.
  Vector<doc::RecordDiff> backwards = doc::diff_records(a, up);
  REQUIRE(backwards.size() == 30);
  for (u32 i = 0; i < 15; ++i)
    std::swap(backwards[i], backwards[29 - i]);
  CHECK(bytes(summarize_diff(backwards, a, up)) == expected);
}
