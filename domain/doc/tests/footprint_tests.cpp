// What a document holds in memory (docs/subsystems/doc.md, "What a record costs in memory";
// roadmap D10). `Document::footprint` is arithmetic over capacities, so the first case holds it to
// the allocator's own count of what a document's destruction gives back, and the second pins what
// one more record costs each owner whose cost is a count and not a standard-library layout. The
// last holds a save that asks the kept index where a record was filed — there is no map beside it
// any more — to the bytes a whole save of the same document writes.
#include <core/memory/memory.h>
#include <domain/doc/document_store.h>
#include <domain/doc/partition.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <schemas/doc_test_types.h>
#include <sstream>
#include <string>

using namespace engine;
using namespace engine::doc;

using TempDir = engine::test::TempDir;

namespace {

namespace fs = std::filesystem;
using F = DocumentFootprint;

const char* const k_placement = "engine.doc.test.Placement";
const char* const k_world = "world";
constexpr f64 k_tile = 16.0;
constexpr u32 k_tiles_side = 2;  // four tiles

ObjectId id_of(u32 n) { return Id128::from_parts(10, n + 1); }

Attribution who() {
  Attribution a;
  a.actor = "footprint-test";
  a.role = "test";
  a.task = "unit";
  a.timestamp_unix_ms = 1;
  return a;
}

LayerPartition tiles() {
  LayerPartition p;
  p.property = "position";
  p.tile_size = k_tile;
  return p;
}

JsonValue point(u32 tile, u32 n) {
  JsonValue::Array a;
  a.push_back(
      JsonValue(static_cast<f64>(tile % k_tiles_side) * k_tile + 1.0 + static_cast<f64>(n % 13)));
  a.push_back(JsonValue(0.0));
  a.push_back(JsonValue(static_cast<f64>(tile / k_tiles_side) * k_tile + 2.0));
  return JsonValue(std::move(a));
}

// Record `n`: a name of exactly eight bytes and a position in one of the four tiles.
ObjectRecord placed(u32 n, u32 tile) {
  ObjectRecord r;
  r.id = id_of(n);
  r.type = k_placement;
  r.parent = ObjectId{};
  std::string name = std::to_string(10000000u + n);
  REQUIRE(name.size() == 8);
  r.properties.insert_or_assign("name", JsonValue(name));
  r.properties.insert_or_assign("position", point(tile, n));
  return r;
}

Layer world_layer(u32 records) {
  Layer layer(k_world, LayerRole::Base);
  for (u32 n = 0; n < records; ++n)
    layer.set(placed(n, n % (k_tiles_side * k_tiles_side)));
  return layer;
}

struct Stored {
  TempDir tmp{"engine_doc_footprint"};
  io::Vfs vfs;
  std::string dir = "docs://world";

  Stored() { (void)vfs.mount("docs", tmp.path(), /*writable=*/true); }
  std::string root() const { return tmp.path() + "/world"; }
};

// A document of `records` placements in four tiles, saved under `at`.
void save_world(Stored& at, u32 records) {
  std::string error;
  Document doc;
  DocumentManifest manifest;
  REQUIRE_MESSAGE(DocumentStore::create(at.vfs, at.dir, "World", doc, manifest, &error), error);
  const u32 layer = doc.add_layer(world_layer(records));
  doc.set_layer_partition(layer, tiles());
  doc.set_edit_layer(layer);
  REQUIRE_MESSAGE(DocumentStore::save(at.vfs, at.dir, doc, manifest, &error), error);
}

u64 engine_heap() { return mem::total_stats().bytes_current; }

// The footprint's engine lines against what destroying the document gives the engine heap back.
void check_against_allocator(std::optional<Document>& doc) {
  const F f = doc->footprint();
  const u64 before = engine_heap();
  doc.reset();
  const u64 freed = before - engine_heap();
  CHECK(f.engine().bytes == freed);
}

u64 used(const F& f, F::Owner owner) { return f.lines[owner].bytes - f.lines[owner].slack; }

// The buckets a hash table of `n` keys keeps: the smallest power of two under an 80% load, from 16.
u64 buckets_for(u64 n) {
  u64 b = 16;
  while (n * 5 > b * 4)
    b *= 2;
  return b;
}

std::map<std::string, std::string> files_on_disk(const std::string& root) {
  std::map<std::string, std::string> out;
  const fs::path base(root);
  for (const auto& e : fs::recursive_directory_iterator(base)) {
    if (!e.is_regular_file()) continue;
    std::ifstream in(e.path(), std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    out[fs::relative(e.path(), base).generic_string()] = s.str();
  }
  return out;
}

}  // namespace

TEST_CASE("doc footprint: the engine heap's lines are what the allocator counts") {
  std::string error;
  SUBCASE("a document built by commands, with a journal, overrides and nested values") {
    std::optional<Document> doc(std::in_place);
    doc->add_layer("base", LayerRole::Base);
    const u32 over = doc->add_layer("over", LayerRole::Feature);
    {
      Transaction tx = doc->begin(who());
      for (u32 n = 0; n < 300; ++n) {
        JsonValue::Object initial;
        initial.insert_or_assign(
            "name", JsonValue("a name longer than sixteen bytes " + std::to_string(n)));
        initial.insert_or_assign("position", point(n % 4, n));
        REQUIRE(tx.apply(cmd_create(id_of(n), k_placement, n > 0 ? id_of(n / 2) : ObjectId{},
                                    JsonValue(std::move(initial)))));
      }
      REQUIRE(tx.commit());
    }
    doc->set_edit_layer(over);
    {
      Transaction tx = doc->begin(who());
      for (u32 n = 0; n < 300; n += 3) {
        JsonValue nested = JsonValue::object();
        nested.set("a property name past the inline buffer", JsonValue::array());
        nested["a property name past the inline buffer"].push_back(JsonValue("x"));
        REQUIRE(tx.apply(cmd_set(id_of(n), "name", std::move(nested))));
      }
      REQUIRE(tx.apply(cmd_delete(id_of(299))));
      REQUIRE(tx.commit());
    }
    doc->set_layer_partition(0, tiles());
    (void)doc->objects();  // the pending lists folded in
    (void)doc->untiled();
    Vector<Diagnostic> diagnostics;
    CHECK(doc->validate_index(&diagnostics));
    const F f = doc->footprint();
    CHECK(f.records == 401);  // 300 definitions, 100 overrides and a tombstone
    CHECK(f.ids == 300);
    CHECK(f.lines[F::Journal].bytes > 0);
    CHECK(f.lines[F::Changes].bytes > 0);
    CHECK(f.lines[F::KeyStrings].bytes > 0);
    check_against_allocator(doc);
  }
  SUBCASE("a document loaded whole from disk, then edited and saved") {
    Stored at;
    save_world(at, 500);
    std::optional<Document> doc(std::in_place);
    DocumentManifest manifest;
    REQUIRE_MESSAGE(DocumentStore::load(at.vfs, at.dir, *doc, manifest, &error), error);
    {
      Transaction tx = doc->begin(who());
      REQUIRE(tx.apply(cmd_set(id_of(7), "position", point(3, 1))));
      REQUIRE(tx.apply(cmd_create(id_of(900), k_placement)));
      REQUIRE(tx.commit());
    }
    REQUIRE_MESSAGE(DocumentStore::save(at.vfs, at.dir, *doc, manifest, &error), error);
    CHECK(doc->footprint().lines[F::Stored].bytes > 0);
    check_against_allocator(doc);
  }
  SUBCASE("a document loaded in part, and after more tiles arrive") {
    Stored at;
    save_world(at, 500);
    LoadOptions options;
    options.layers.push_back(LayerTiles{k_world, {}});
    options.layers[0].tiles.push_back(TileCoord{0, 0});
    {
      std::optional<Document> doc(std::in_place);
      DocumentManifest manifest;
      REQUIRE_MESSAGE(DocumentStore::load(at.vfs, at.dir, *doc, manifest, options, &error), error);
      const F f = doc->footprint();
      CHECK(f.records == 125);
      CHECK(f.lines[F::Unloaded].bytes > 0);
      check_against_allocator(doc);
    }
    std::optional<Document> doc(std::in_place);
    DocumentManifest manifest;
    REQUIRE_MESSAGE(DocumentStore::load(at.vfs, at.dir, *doc, manifest, options, &error), error);
    const TileCoord more[] = {TileCoord{1, 0}, TileCoord{0, 1}};
    REQUIRE_MESSAGE(DocumentStore::load_tiles(at.vfs, at.dir, *doc, k_world, more, &error), error);
    CHECK(doc->footprint().records == 375);
    check_against_allocator(doc);
  }
}

// **What one more record costs, pinned** (doc.md, "What a record costs in memory"). Two documents
// of the same four tiles, one of twice the records, each loaded whole from disk: what a record adds
// to each owner is the difference over the records. Exact wherever the cost is a count of ids and
// engine types; the record's own struct and its property keys are `std::string`s, whose size the
// standard library's debug settings change, so those two are held to `sizeof`.
TEST_CASE("doc footprint: what a record costs each owner of a loaded document") {
  constexpr u32 k_small = 2000, k_large = 4000;
  std::string error;
  F f[2];
  const u32 counts[2] = {k_small, k_large};
  for (u32 i = 0; i < 2; ++i) {
    Stored at;
    save_world(at, counts[i]);
    Document doc;
    DocumentManifest manifest;
    REQUIRE_MESSAGE(DocumentStore::load(at.vfs, at.dir, doc, manifest, &error), error);
    (void)doc.objects();
    f[i] = doc.footprint();
    REQUIRE(f[i].records == counts[i]);
    REQUIRE(f[i].ids == counts[i]);

    // A load leaves no capacity it does not use where it knows the count: the layer's map, every
    // record's property map (two properties in a map of two, where the reader's growth left four),
    // the live list (its pending ids given back). The position's array keeps the fourth element
    // the reader grew it to: 24 bytes a record, and the page says why it stays.
    CHECK(f[i].lines[F::Records].slack == 0);
    CHECK(f[i].lines[F::PropertyMaps].slack == 0);
    CHECK(f[i].lines[F::PropertyValues].slack == u64{counts[i]} * sizeof(JsonValue));
    CHECK(f[i].lines[F::Live].slack == 0);
    // The composed index: 64 bytes an id — the id and a 48-byte entry — and its buckets.
    CHECK(f[i].lines[F::Index].bytes == u64{counts[i]} * 64 + buckets_for(counts[i]) * 8);
    CHECK(f[i].lines[F::Live].bytes == u64{counts[i]} * 16);
    // One stamp a record, an id each.
    CHECK(used(f[i], F::Feed) == u64{counts[i]} * 16);
    CHECK(f[i].lines[F::Changes].bytes == 0);
    CHECK(f[i].lines[F::Unloaded].bytes == 0);
    CHECK(f[i].lines[F::Journal].bytes == 0);
  }
  const auto per_record = [&](F::Owner owner) {
    const u64 more = used(f[1], owner) - used(f[0], owner);
    CHECK(more % (k_large - k_small) == 0);
    return more / (k_large - k_small);
  };
  CHECK(per_record(F::Records) == 16 + sizeof(ObjectRecord));
  CHECK(per_record(F::PropertyMaps) == 2 * (sizeof(std::string) + sizeof(JsonValue)));
  CHECK(per_record(F::PropertyValues) == 8 + 3 * sizeof(JsonValue));  // the name, the position
  CHECK(per_record(F::Children) == 16);  // every record a root: one list
  CHECK(per_record(F::Live) == 16);
  CHECK(per_record(F::Tiles) == 16);
  CHECK(per_record(F::Feed) == 16);
  CHECK(per_record(F::Stored) == 16);  // the kept index's list, and no map beside it
  // The index side of a record, all of it: 64 in the composed index and five lists of ids. It was
  // 72 + 16 + 16 + 16 (pending) + 16 + 24 + 16 + 28 (the place map) = 204, with the buckets of a
  // second table.
  CHECK(64 + per_record(F::Children) + per_record(F::Live) + per_record(F::Tiles) +
            per_record(F::Feed) + per_record(F::Stored) ==
        144);
  // A record's blocks: its property map, its name, its position. (Its type's string is a fourth
  // where the standard library's inline buffer is shorter than the name.)
  CHECK(f[1].lines[F::PropertyMaps].allocations - f[0].lines[F::PropertyMaps].allocations ==
        k_large - k_small);
  CHECK(f[1].lines[F::PropertyValues].allocations - f[0].lines[F::PropertyValues].allocations ==
        2 * (k_large - k_small));
}

// **A save finds where a record was filed without a map of every record** (document_store.cpp,
// "Where the kept index files an id"). Three commits, each saved incrementally and each held to
// the files a whole save of the same document writes to a fresh directory: records edited where
// they stand (found in the tile they are in), a few moved, made and removed (searched for through
// the index), and enough made and removed at once that the save makes its map for itself.
TEST_CASE("doc footprint: a save without the place map writes what a whole save writes") {
  constexpr u32 k_records = 400;
  std::string error;
  Stored at;
  save_world(at, k_records);
  Document doc;
  DocumentManifest manifest;
  REQUIRE_MESSAGE(DocumentStore::load(at.vfs, at.dir, doc, manifest, &error), error);

  // The const accessor throughout: the mutable one marks the layer changed as a whole, and every
  // save after the first would take the whole path this case is here to compare against.
  const Document& held = doc;
  const u32 world = static_cast<u32>(held.find_layer(k_world));
  const auto same_as_whole_save = [&] {
    REQUIRE_FALSE(held.changes(world).whole);  // or the save below is not the incremental one
    REQUIRE_MESSAGE(DocumentStore::save(at.vfs, at.dir, doc, manifest, &error), error);
    Vector<Diagnostic> diagnostics;
    CHECK(doc.validate_index(&diagnostics));
    Stored fresh;
    Document copy;
    DocumentManifest copy_manifest;
    REQUIRE_MESSAGE(
        DocumentStore::create(fresh.vfs, fresh.dir, "World", copy, copy_manifest, &error), error);
    Layer layer(k_world, LayerRole::Base);
    for (const ObjectRecord& r : held.layer(world).records().values())
      layer.set(r);
    const u32 index = copy.add_layer(std::move(layer));
    copy.set_layer_partition(index, tiles());
    copy.set_edit_layer(index);
    REQUIRE_MESSAGE(DocumentStore::save(fresh.vfs, fresh.dir, copy, copy_manifest, &error), error);
    auto incremental = files_on_disk(at.root());
    auto whole = files_on_disk(fresh.root());
    incremental.erase("journal.jsonl");
    whole.erase("journal.jsonl");
    CHECK(incremental.size() == whole.size());
    for (const auto& [path, bytes] : whole) {
      INFO(path);
      const auto it = incremental.find(path);
      REQUIRE(it != incremental.end());
      CHECK(it->second == bytes);
    }
    // And the document read back is the document.
    Document read;
    DocumentManifest read_manifest;
    REQUIRE_MESSAGE(DocumentStore::load(at.vfs, at.dir, read, read_manifest, &error), error);
    CHECK(read.layer(static_cast<u32>(read.find_layer(k_world))) == held.layer(world));
  };
  REQUIRE(held.layer(held.edit_layer()).name() == k_world);

  SUBCASE("edited where they stand") {
    Transaction tx = doc.begin(who());
    for (u32 n = 0; n < k_records; n += 5)
      REQUIRE(tx.apply(cmd_set(id_of(n), "name", JsonValue("renamed"))));
    REQUIRE(tx.commit());
    same_as_whole_save();
  }
  SUBCASE("a few moved, made, removed and left without a position") {
    Transaction tx = doc.begin(who());
    REQUIRE(tx.apply(cmd_set(id_of(1), "position", point(2, 1))));  // tile 1 to tile 2
    REQUIRE(tx.apply(cmd_clear(id_of(2), "position")));             // to untiled.json
    REQUIRE(tx.apply(cmd_delete(id_of(3))));
    JsonValue::Object initial;
    initial.insert_or_assign("position", point(0, 5));
    REQUIRE(
        tx.apply(cmd_create(id_of(5000), k_placement, ObjectId{}, JsonValue(std::move(initial)))));
    REQUIRE(tx.apply(cmd_create(id_of(5001), k_placement)));  // no position: untiled
    REQUIRE(tx.commit());
    same_as_whole_save();
    // And back: the untiled file and the made records go again.
    Transaction back = doc.begin(who());
    REQUIRE(back.apply(cmd_set(id_of(2), "position", point(2, 2))));
    REQUIRE(back.apply(cmd_delete(id_of(5000))));
    REQUIRE(back.apply(cmd_delete(id_of(5001))));
    REQUIRE(back.commit());
    same_as_whole_save();
  }
  SUBCASE("many made, moved and removed at once") {
    Transaction tx = doc.begin(who());
    for (u32 n = 0; n < 300; ++n) {
      JsonValue::Object initial;
      initial.insert_or_assign("position", point(n % 4, n));
      REQUIRE(tx.apply(
          cmd_create(id_of(6000 + n), k_placement, ObjectId{}, JsonValue(std::move(initial)))));
    }
    for (u32 n = 0; n < k_records; n += 2)
      REQUIRE(tx.apply(cmd_set(id_of(n), "position", point((n + 1) % 4, n))));
    for (u32 n = 1; n < k_records; n += 8)
      REQUIRE(tx.apply(cmd_delete(id_of(n))));
    REQUIRE(tx.commit());
    same_as_whole_save();
    // Every record of one tile gone: its file and its entry go with them.
    Transaction empty = doc.begin(who());
    for (const ObjectId id : doc.ids_in_tile(TileCoord{1, 1}))
      REQUIRE(empty.apply(cmd_delete(id)));
    REQUIRE(empty.commit());
    CHECK(doc.ids_in_tile(TileCoord{1, 1}).empty());
    same_as_whole_save();
  }
}
