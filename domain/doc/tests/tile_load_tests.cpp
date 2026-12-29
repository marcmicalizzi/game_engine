// A partitioned layer loaded in part (docs/subsystems/doc.md, "A layer loaded in part"; roadmap
// D9): a caller opens the tiles it names and brings more in later, and nothing it does can delete,
// rewrite or drop from the index a tile it did not open. Every case reads the files on disk: the
// promise is about bytes a document does not hold, so the document cannot be asked whether it kept
// it.
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/doc/blob_store.h>
#include <domain/doc/document_store.h>
#include <domain/doc/merge.h>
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
#include <utility>

using namespace engine;
using namespace engine::doc;

// Spelled from `engine::` because the generated schema namespace `engine::doc::test` makes a bare
// `test` ambiguous here.
using TempDir = engine::test::TempDir;

namespace {

namespace fs = std::filesystem;

const char* const k_placement = "engine.doc.test.Placement";
const char* const k_world = "world";
constexpr u32 k_placed = 36;  // four records in each of nine tiles
constexpr u32 k_untiled = 2;  // and two with no position

// Path under the document directory -> bytes.
using Files = std::map<std::string, std::string>;

ObjectId id_of(u32 n) { return Id128::from_parts(9, n + 1); }

std::string hex(ObjectId id) {
  char text[Id128::k_hex_length + 1];
  id.to_hex(text);
  return std::string(text, Id128::k_hex_length);
}

Attribution who() {
  Attribution a;
  a.actor = "tile-load-test";
  a.role = "test";
  a.task = "unit";
  a.timestamp_unix_ms = 1;
  return a;
}

LayerPartition tiles_of(f64 size) {
  LayerPartition p;
  p.property = "position";
  p.tile_size = size;
  return p;
}

JsonValue point(f64 x, f64 z) {
  JsonValue::Array a;
  a.push_back(JsonValue(x));
  a.push_back(JsonValue(0.0));
  a.push_back(JsonValue(z));
  return JsonValue(std::move(a));
}

// The tile record `n` of the world is built in: nine tiles, three by three, of 16 m.
TileCoord tile_of_n(u32 n) {
  return TileCoord{static_cast<i32>(n % 3), static_cast<i32>((n / 3) % 3)};
}

// A point inside `tile`, a little different for each `n`.
JsonValue point_in(TileCoord tile, u32 n) {
  return point(static_cast<f64>(tile.x) * 16.0 + 2.0 + static_cast<f64>(n % 7),
               static_cast<f64>(tile.y) * 16.0 + 3.0);
}

std::string tile_path(TileCoord tile) {
  return std::string("layers/world/tiles/") + tile_file_name(tile);
}

ObjectRecord placed(u32 n, std::optional<TileCoord> tile) {
  ObjectRecord r;
  r.id = id_of(n);
  r.type = k_placement;
  r.parent = ObjectId{};
  r.properties.insert_or_assign("name", JsonValue("p" + std::to_string(n)));
  if (tile.has_value()) r.properties.insert_or_assign("position", point_in(*tile, n));
  return r;
}

std::string read_bytes(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream s;
  s << in.rdbuf();
  return s.str();
}

// Every file under `root`, by its path under root with forward slashes.
Files files_on_disk(const std::string& root, bool with_journal = true) {
  Files out;
  const fs::path base(root);
  for (const auto& e : fs::recursive_directory_iterator(base)) {
    if (!e.is_regular_file()) continue;
    std::string rel = fs::relative(e.path(), base).generic_string();
    if (!with_journal && rel == "journal.jsonl") continue;
    out[rel] = read_bytes(e.path());
  }
  return out;
}

using Times = std::map<std::string, fs::file_time_type>;

Times times_on_disk(const std::string& root) {
  Times out;
  const fs::path base(root);
  for (const auto& e : fs::recursive_directory_iterator(base)) {
    if (e.is_regular_file())
      out[fs::relative(e.path(), base).generic_string()] = fs::last_write_time(e.path());
  }
  return out;
}

std::string first_difference(const Files& a, const Files& b) {
  for (const auto& [path, bytes] : a) {
    const auto it = b.find(path);
    if (it == b.end()) return path + " (only in the first)";
    if (it->second != bytes) return path + " (bytes differ)";
  }
  for (const auto& [path, bytes] : b) {
    if (a.find(path) == a.end()) return path + " (only in the second)";
  }
  return {};
}

// A document, its manifest and where it is kept.
struct Open {
  std::string dir;
  Document doc;
  DocumentManifest manifest;
};

// The world every case starts from, the same bytes every time: the default single-file `base`; a
// `world` layer of 36 placements in nine 16 m tiles and two records with no position; and a
// single-file `overrides` layer naming two of the world's records. Record 4, in tile (1, 1), is the
// child of record 8, in tile (2, 2); record 13, in (1, 1), of record 4.
void build_world(const io::Vfs& vfs, const std::string& dir) {
  Document doc;
  DocumentManifest manifest;
  std::string error;
  REQUIRE_MESSAGE(DocumentStore::create(vfs, dir, "World", doc, manifest, &error), error);
  Layer world(k_world, LayerRole::Feature);
  for (u32 n = 0; n < k_placed; ++n) {
    ObjectRecord r = placed(n, tile_of_n(n));
    if (n == 4) r.parent = id_of(8);
    if (n == 13) r.parent = id_of(4);
    world.set(std::move(r));
  }
  for (u32 n = k_placed; n < k_placed + k_untiled; ++n)
    world.set(placed(n, std::nullopt));
  const u32 w = doc.add_layer(std::move(world));
  doc.set_layer_partition(w, tiles_of(16));
  Layer overrides("overrides", LayerRole::Feature);
  for (const u32 n : {0u, 8u}) {
    ObjectRecord r;
    r.id = id_of(n);
    r.properties.insert_or_assign("name", JsonValue("renamed"));
    overrides.set(std::move(r));
  }
  doc.add_layer(std::move(overrides));
  doc.set_edit_layer(w);
  REQUIRE_MESSAGE(DocumentStore::save(vfs, dir, doc, manifest, &error), error);
}

LoadOptions only(std::initializer_list<TileCoord> tiles) {
  LoadOptions options;
  LayerTiles world;
  world.layer = k_world;
  for (const TileCoord t : tiles)
    world.tiles.push_back(t);
  options.layers.push_back(std::move(world));
  return options;
}

void load_part(const io::Vfs& vfs, Open& open, const LoadOptions& options,
               LoadReport* report = nullptr) {
  std::string error;
  REQUIRE_MESSAGE(
      DocumentStore::load(vfs, open.dir, open.doc, open.manifest, options, &error, report), error);
}

void load_whole(const io::Vfs& vfs, Open& open) {
  std::string error;
  REQUIRE_MESSAGE(DocumentStore::load(vfs, open.dir, open.doc, open.manifest, &error), error);
}

u32 world_layer(const Document& doc) { return static_cast<u32>(doc.find_layer(k_world)); }

void index_holds(const Document& doc) {
  Vector<Diagnostic> problems;
  const bool ok = doc.validate_index(&problems);
  CHECK_MESSAGE(
      ok, (problems.empty() ? std::string("?") : problems[0].path + ": " + problems[0].message));
}

// A session's commit, as domain/protocol does it: drop the redo tail, journal, move the undo
// position. The caller saves.
void commit(const io::Vfs& vfs, Open& open, Transaction& tx) {
  if (open.manifest.undo_position < open.doc.journal().size())
    open.doc.truncate_journal(open.manifest.undo_position);
  const u32 before = open.doc.journal().size();
  REQUIRE(tx.commit());
  if (open.doc.journal().size() == before) return;
  std::string error;
  REQUIRE(DocumentStore::append_journal(vfs, open.dir, open.doc, &error));
  open.manifest.undo_position = open.doc.journal().size();
}

// **The promise, read from the disk**: every tile `doc` did not open is, byte for byte, the file
// `original` holds, and the index on disk lists it with the ids the original index lists.
void unopened_untouched(const std::string& root, const Document& doc, const Files& original) {
  const Files now = files_on_disk(root);
  LayerIndex index_now, index_was;
  schema::ReadContext ctx;
  JsonValue tree;
  REQUIRE(parse_json(now.at("layers/world/index.json"), tree).ok);
  REQUIRE(schema::from_json(index_now, tree, ctx));
  REQUIRE(parse_json(original.at("layers/world/index.json"), tree).ok);
  REQUIRE(schema::from_json(index_was, tree, ctx));
  for (auto [tile, ids] : doc.unloaded(world_layer(doc)).tiles) {
    const std::string path = tile_path(tile);
    CAPTURE(path);
    REQUIRE(now.count(path) == 1);
    CHECK(now.at(path) == original.at(path));
    const TileRef* was = nullptr;
    const TileRef* is = nullptr;
    for (const TileRef& t : index_was.tiles)
      if (t.x == tile.x && t.y == tile.y) was = &t;
    for (const TileRef& t : index_now.tiles)
      if (t.x == tile.x && t.y == tile.y) is = &t;
    REQUIRE(was != nullptr);
    REQUIRE(is != nullptr);
    CHECK(*is == *was);
    CHECK(is->objects == ids);
  }
}

bool mentions(const Vector<Diagnostic>& diagnostics, std::string_view what) {
  for (const Diagnostic& d : diagnostics) {
    if (d.message.find(what) != std::string::npos) return true;
  }
  return false;
}

struct Rng {
  u64 state;
  u32 next(u32 bound) {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<u32>((state >> 33) % bound);
  }
};

}  // namespace

TEST_CASE("doc tiles: two tiles of nine opened; an id is held, not loaded or absent") {
  TempDir tmp("engine_doc_tiles_open");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  build_world(vfs, "docs://w");

  Open open{"docs://w", {}, {}};
  LoadReport report;
  load_part(vfs, open, only({TileCoord{0, 0}, TileCoord{1, 1}}), &report);
  const Document& doc = open.doc;
  const u32 w = world_layer(doc);
  index_holds(doc);

  // What was read: the manifest, base, the index, two tiles, untiled.json, overrides, the journal.
  CHECK(report.tiles_read == 2);
  CHECK(report.tiles_not_loaded == 7);
  CHECK(report.records_read == 8 + k_untiled + 2);  // two tiles, the untiled, the two overrides
  CHECK(report.records_not_loaded == 28);
  CHECK(report.files_read == 8);

  CHECK(doc.partly_loaded());
  CHECK(doc.unloaded(w).tiles.size() == 7);
  CHECK(doc.unloaded(w).ids.size() == 28);
  CHECK_FALSE(doc.unloaded(0).any());
  CHECK(doc.layer(w).size() == 8 + k_untiled);
  CHECK(doc.ids_in_tile(TileCoord{0, 0}).size() == 4);
  CHECK(doc.ids_in_tile(TileCoord{2, 2}).empty());
  CHECK(doc.untiled().size() == k_untiled);  // untiled records always load

  // The three answers, never two.
  for (u32 n = 0; n < k_placed + k_untiled; ++n) {
    CAPTURE(n);
    const TileCoord tile = tile_of_n(n);
    const bool opened = n >= k_placed || tile == TileCoord{0, 0} || tile == TileCoord{1, 1};
    CHECK(doc.presence(id_of(n)) == (opened ? Presence::Held : Presence::NotLoaded));
    CHECK(doc.exists(id_of(n)) == opened);
    u32 layer = 99;
    TileCoord where{99, 99};
    CHECK(doc.not_loaded(id_of(n), &layer, &where) == !opened);
    if (!opened) {
      CHECK(layer == w);
      CHECK(where == tile);
    }
  }
  CHECK(doc.presence(id_of(500)) == Presence::Absent);
  CHECK_FALSE(doc.not_loaded(id_of(500)));

  // A parent in a tile that was not opened: the child loads, names its parent, and the parent is
  // not loaded — not missing. Validation does not call it missing either.
  CHECK(doc.exists(id_of(4)));
  CHECK(doc.parent_of(id_of(4)) == id_of(8));
  CHECK(doc.presence(id_of(8)) == Presence::NotLoaded);
  CHECK_FALSE(doc.exists(id_of(8)));
  Vector<Diagnostic> problems;
  (void)doc.validate(problems);
  CHECK_FALSE(mentions(problems, "parent does not exist"));
  CHECK_FALSE(mentions(problems, "no layer defines"));

  // The parent's tile opened: the parent is there, and the child is one of its children.
  std::string error;
  const TileCoord parents_tile[] = {TileCoord{2, 2}};
  LoadReport more;
  REQUIRE_MESSAGE(
      DocumentStore::load_tiles(vfs, open.dir, open.doc, k_world, parents_tile, &error, &more),
      error);
  index_holds(doc);
  CHECK(more.tiles_read == 1);
  CHECK(more.records_read == 4);
  CHECK(more.files_read == 1);
  CHECK(more.tiles_not_loaded == 6);
  CHECK(doc.presence(id_of(8)) == Presence::Held);
  CHECK(doc.exists(id_of(8)));
  const Vector<ObjectId> children = doc.children(id_of(8));
  REQUIRE(children.size() == 1);
  CHECK(children[0] == id_of(4));
  // The override of record 8 composes now that its definition is here.
  REQUIRE(doc.property(id_of(8), "name") != nullptr);
  CHECK(doc.property(id_of(8), "name")->as_string() == "renamed");
}

TEST_CASE("doc tiles: an edit in one of two opened tiles writes that tile and nothing else") {
  TempDir tmp("engine_doc_tiles_edit");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  build_world(vfs, "docs://w");
  const Files original = files_on_disk(tmp.file("w"));
  const Times original_times = times_on_disk(tmp.file("w"));

  Open open{"docs://w", {}, {}};
  load_part(vfs, open, only({TileCoord{0, 0}, TileCoord{1, 1}}));
  std::string error;

  // One record of tile (0, 0).
  {
    Transaction tx = open.doc.begin(who());
    REQUIRE(tx.apply(cmd_set(id_of(9), "name", JsonValue("edited"))));
    commit(vfs, open, tx);
  }
  SaveReport report;
  REQUIRE_MESSAGE(DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error, &report),
                  error);
  REQUIRE(report.written.size() == 2);
  CHECK(report.written[0] == tile_path(TileCoord{0, 0}));
  CHECK(report.written[1] == "manifest.json");
  CHECK(report.files_removed == 0);
  CHECK(report.tiles_total == 9);
  index_holds(open.doc);
  {
    const Files now = files_on_disk(tmp.file("w"), /*with_journal=*/false);
    const Times times = times_on_disk(tmp.file("w"));
    u32 changed = 0;
    for (const auto& [path, bytes] : now) {
      if (path == tile_path(TileCoord{0, 0}) || path == "manifest.json") {
        CHECK(bytes != original.at(path));
        ++changed;
        continue;
      }
      CAPTURE(path);
      CHECK(bytes == original.at(path));                 // byte for byte as they were
      CHECK(times.at(path) == original_times.at(path));  // and not so much as rewritten
    }
    CHECK(changed == 2);
    CHECK(now.size() + 1 == original.size());  // nothing removed (the journal left out)
  }
  unopened_untouched(tmp.file("w"), open.doc, original);

  // Changes that reach the index: a move between the two opened tiles, a record made in a tile no
  // record stood in, a record taken off the grid, and one opened tile emptied, whose file goes.
  {
    Transaction tx = open.doc.begin(who());
    REQUIRE(tx.apply(cmd_set(id_of(0), "position", point_in(TileCoord{1, 1}, 0))));
    JsonValue::Object props;
    props.insert_or_assign("position", point_in(TileCoord{5, 5}, 0));
    REQUIRE(tx.apply(cmd_create(id_of(100), k_placement, {}, JsonValue(std::move(props)))));
    REQUIRE(tx.apply(cmd_clear(id_of(9), "position")));
    REQUIRE(tx.apply(cmd_delete(id_of(18))));
    REQUIRE(tx.apply(cmd_delete(id_of(27))));
    commit(vfs, open, tx);
  }
  REQUIRE_MESSAGE(DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error, &report),
                  error);
  CHECK(report.tiles_removed == 1);
  CHECK(report.removed[0] == tile_path(TileCoord{0, 0}));
  index_holds(open.doc);
  unopened_untouched(tmp.file("w"), open.doc, original);

  // An edit through the mutable accessor, after which the store looks at the layer whole: still
  // only the tiles it holds.
  open.doc.layer(world_layer(open.doc))
      .ensure(id_of(4))
      .properties.insert_or_assign("name", JsonValue("by hand"));
  REQUIRE_MESSAGE(DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error, &report),
                  error);
  REQUIRE(report.written.size() == 1);
  CHECK(report.written[0] == tile_path(TileCoord{1, 1}));
  index_holds(open.doc);
  unopened_untouched(tmp.file("w"), open.doc, original);

  // What a whole load reads is the same edits made to the whole document: the files are the ones
  // a document that held everything would have written.
  build_world(vfs, "docs://twin");
  Open twin{"docs://twin", {}, {}};
  load_whole(vfs, twin);
  {
    Transaction tx = twin.doc.begin(who());
    REQUIRE(tx.apply(cmd_set(id_of(9), "name", JsonValue("edited"))));
    commit(vfs, twin, tx);
  }
  {
    Transaction tx = twin.doc.begin(who());
    REQUIRE(tx.apply(cmd_set(id_of(0), "position", point_in(TileCoord{1, 1}, 0))));
    JsonValue::Object props;
    props.insert_or_assign("position", point_in(TileCoord{5, 5}, 0));
    REQUIRE(tx.apply(cmd_create(id_of(100), k_placement, {}, JsonValue(std::move(props)))));
    REQUIRE(tx.apply(cmd_clear(id_of(9), "position")));
    REQUIRE(tx.apply(cmd_delete(id_of(18))));
    REQUIRE(tx.apply(cmd_delete(id_of(27))));
    commit(vfs, twin, tx);
  }
  twin.doc.layer(world_layer(twin.doc))
      .ensure(id_of(4))
      .properties.insert_or_assign("name", JsonValue("by hand"));
  REQUIRE_MESSAGE(DocumentStore::save(vfs, twin.dir, twin.doc, twin.manifest, &error), error);
  const Files ours = files_on_disk(tmp.file("w"));
  const Files theirs = files_on_disk(tmp.file("twin"));
  CHECK_MESSAGE(ours == theirs, "first difference: " << first_difference(ours, theirs));
}

TEST_CASE(
    "doc tiles: every tile opened, in any order, is the whole load; the save writes nothing") {
  TempDir tmp("engine_doc_tiles_orders");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  build_world(vfs, "docs://w");
  const Files original = files_on_disk(tmp.file("w"));
  const Times original_times = times_on_disk(tmp.file("w"));

  Open whole{"docs://w", {}, {}};
  load_whole(vfs, whole);
  const Document& want = whole.doc;

  // The nine tiles in four orders, opened one at a time, two at a time, or with some at the load.
  const u32 orders[4][9] = {{0, 1, 2, 3, 4, 5, 6, 7, 8},
                            {8, 7, 6, 5, 4, 3, 2, 1, 0},
                            {4, 8, 0, 6, 2, 7, 1, 5, 3},
                            {5, 3, 7, 1, 8, 0, 4, 6, 2}};
  for (u32 o = 0; o < 4; ++o) {
    for (const u32 at_load : {0u, 3u}) {
      for (const u32 batch : {1u, 2u}) {
        CAPTURE(o);
        CAPTURE(at_load);
        CAPTURE(batch);
        Open open{"docs://w", {}, {}};
        LoadOptions options = only({});
        for (u32 k = 0; k < at_load; ++k)
          options.layers[0].tiles.push_back(tile_of_n(orders[o][k]));
        load_part(vfs, open, options);
        const Document& doc = open.doc;
        index_holds(doc);
        CHECK(doc.unloaded(world_layer(doc)).tiles.size() == 9 - at_load);
        const u32 journal = doc.journal().size();

        std::string error;
        for (u32 k = at_load; k < 9; k += batch) {
          Vector<TileCoord> tiles;
          for (u32 j = k; j < k + batch && j < 9; ++j)
            tiles.push_back(tile_of_n(orders[o][j]));
          const u64 revision = doc.revision();
          REQUIRE_MESSAGE(
              DocumentStore::load_tiles(vfs, open.dir, open.doc, k_world, tiles, &error), error);
          index_holds(doc);
          // Nothing is marked changed and nothing journaled; the feed hears of each record.
          CHECK_FALSE(doc.dirty());
          CHECK(doc.journal().size() == journal);
          Vector<ObjectId> heard;
          REQUIRE(doc.changed_since(revision, heard));
          CHECK(heard.size() == 4 * tiles.size());
          for (const TileCoord t : tiles)
            CHECK(doc.ids_in_tile(t) == want.ids_in_tile(t));
          // Asked for again, a tile is nothing to do.
          LoadReport again;
          REQUIRE(
              DocumentStore::load_tiles(vfs, open.dir, open.doc, k_world, tiles, &error, &again));
          CHECK(again.files_read == 0);
        }

        // The same document as a whole load.
        CHECK_FALSE(doc.partly_loaded());
        REQUIRE(doc.layer_count() == want.layer_count());
        for (u32 i = 0; i < doc.layer_count(); ++i) {
          CHECK(doc.layer(i) == want.layer(i));
          CHECK(doc.layer(i).partition() == want.layer(i).partition());
          CHECK_FALSE(doc.unloaded(i).any());
          CHECK_FALSE(doc.layer(i).partly_loaded());
        }
        CHECK(doc.objects() == want.objects());
        CHECK(doc.untiled() == want.untiled());
        CHECK(doc.occupied_tiles() == want.occupied_tiles());
        for (const ObjectId id : want.objects()) {
          CHECK(doc.children(id) == want.children(id));
          CHECK(doc.parent_of(id) == want.parent_of(id));
          std::string a, b;
          append_composed_record(doc, id, a);
          append_composed_record(want, id, b);
          CHECK(a == b);
        }
        CHECK(doc.edit_layer() == want.edit_layer());

        // And the next save writes nothing.
        SaveReport report;
        REQUIRE_MESSAGE(
            DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error, &report), error);
        CHECK(report.files_written == 0);
        CHECK(report.files_removed == 0);
        CHECK(files_on_disk(tmp.file("w")) == original);
        CHECK(times_on_disk(tmp.file("w")) == original_times);
      }
    }
  }

  // Naming every tile at the load is a whole load too.
  Open all{"docs://w", {}, {}};
  LoadOptions every = only({});
  for (u32 n = 0; n < 9; ++n)
    every.layers[0].tiles.push_back(tile_of_n(n));
  every.layers[0].tiles.push_back(TileCoord{40, 40});  // a tile with no record opens nothing
  load_part(vfs, all, every);
  CHECK_FALSE(all.doc.partly_loaded());
  CHECK(all.doc.layer(world_layer(all.doc)) == want.layer(world_layer(want)));
}

TEST_CASE("doc tiles: every write that names what is not loaded is refused, by name") {
  TempDir tmp("engine_doc_tiles_refuse");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  build_world(vfs, "docs://w");
  // A journal to undo: one patch naming record 9 of tile (0, 0) and record 2 of tile (2, 0).
  {
    Open whole{"docs://w", {}, {}};
    load_whole(vfs, whole);
    Transaction tx = whole.doc.begin(who());
    REQUIRE(tx.apply(cmd_set(id_of(9), "name", JsonValue("nine"))));
    REQUIRE(tx.apply(cmd_set(id_of(2), "name", JsonValue("two"))));
    commit(vfs, whole, tx);
    std::string error;
    REQUIRE(DocumentStore::save(vfs, whole.dir, whole.doc, whole.manifest, &error));
  }
  const Files original = files_on_disk(tmp.file("w"));

  Open open{"docs://w", {}, {}};
  load_part(vfs, open, only({TileCoord{0, 0}, TileCoord{1, 1}}));
  Document& doc = open.doc;
  const u32 w = world_layer(doc);
  const Layer before = std::as_const(doc).layer(w);
  const u64 revision = doc.revision();
  // Record 2 is in tile (2, 0), record 8 in (2, 2): neither opened.
  const std::string names_two = "record " + hex(id_of(2)) + " is in tile 2_0 of layer 'world'";
  const std::string names_eight = "record " + hex(id_of(8)) + " is in tile 2_2 of layer 'world'";

  const auto refused = [&](const Command& command, bool strict, std::string_view what) {
    Vector<Diagnostic> diagnostics;
    CHECK_FALSE(doc.apply(command, nullptr, &diagnostics, strict));
    CHECK_MESSAGE(mentions(diagnostics, what),
                  (diagnostics.empty() ? std::string("no diagnostic") : diagnostics[0].message));
    CHECK(mentions(diagnostics, "not loaded"));
  };

  // A record in an unopened tile: every command, strict or not.
  for (const bool strict : {true, false}) {
    CAPTURE(strict);
    refused(cmd_set(id_of(2), "name", JsonValue("x")), strict, names_two);
    refused(cmd_clear(id_of(2), "name"), strict, names_two);
    refused(cmd_delete(id_of(2)), strict, names_two);
    refused(cmd_set_parent(id_of(2), ObjectId{}), strict, names_two);
    refused(cmd_remove_record(id_of(2)), strict, names_two);
    refused(cmd_restore(id_of(2), std::nullopt), strict, names_two);
    refused(cmd_restore(id_of(2), placed(2, TileCoord{0, 0})), strict, names_two);
    // Never taken for a missing record, which a create would then define a second time.
    refused(cmd_create(id_of(2), k_placement), strict, names_two);
  }
  // A record moving into an unopened tile, by each command that can move one.
  const std::string into = "would stand in tile 2_2 of layer 'world'";
  for (const bool strict : {true, false}) {
    CAPTURE(strict);
    refused(cmd_set(id_of(9), "position", point_in(TileCoord{2, 2}, 9)), strict, into);
    refused(cmd_restore(id_of(9), placed(9, TileCoord{2, 2})), strict, into);
    JsonValue::Object props;
    props.insert_or_assign("position", point_in(TileCoord{2, 2}, 1));
    refused(cmd_create(id_of(200), k_placement, {}, JsonValue(std::move(props))), strict, into);
    // An untiled record given a position there.
    refused(cmd_set(id_of(k_placed), "position", point_in(TileCoord{2, 2}, 3)), strict, into);
  }
  // A parent that is not loaded is not a parent that does not exist.
  refused(cmd_set_parent(id_of(9), id_of(8)), true, "the parent: " + names_eight);
  refused(cmd_create(id_of(201), k_placement, id_of(8)), true, "the parent: " + names_eight);
  // Through another layer: an override of a record whose tile was not opened.
  doc.set_edit_layer(static_cast<u32>(doc.find_layer("overrides")));
  refused(cmd_set(id_of(2), "name", JsonValue("x")), true, names_two);
  refused(cmd_set(id_of(8), "name", JsonValue("x")), false, names_eight);
  doc.set_edit_layer(w);

  // Not one of them changed a record, the index or the feed.
  CHECK(std::as_const(doc).layer(w) == before);
  CHECK(doc.revision() == revision);
  CHECK_FALSE(doc.dirty());
  index_holds(doc);

  // Through a transaction: the refusal is the transaction's diagnostic, and it commits nothing.
  {
    Transaction tx = doc.begin(who());
    CHECK_FALSE(tx.apply(cmd_set(id_of(2), "name", JsonValue("x"))));
    CHECK(mentions(tx.diagnostics(), names_two));
    tx.rollback();
  }

  // Undo and redo of a patch naming a record that is not loaded: refused whole, with the same
  // sentence, the record it could have reached left as it was.
  REQUIRE(doc.journal().size() == 1);
  {
    const Patch patch = doc.journal()[0];
    Vector<Diagnostic> diagnostics;
    CHECK_FALSE(doc.undo(patch, &diagnostics));
    CHECK(mentions(diagnostics, names_two));
    CHECK(doc.property(id_of(9), "name")->as_string() == "nine");
    diagnostics.clear();
    CHECK_FALSE(doc.redo(patch, &diagnostics));
    CHECK(mentions(diagnostics, names_two));
    CHECK(std::as_const(doc).layer(w) == before);
    CHECK(doc.revision() == revision);
  }
  // A redo that would move a record into an unopened tile part way through: what it applied
  // before is put back.
  {
    Patch patch;
    patch.layer = k_world;
    patch.forward.push_back(cmd_set(id_of(9), "name", JsonValue("applied first")));
    patch.forward.push_back(cmd_set(id_of(9), "position", point_in(TileCoord{2, 2}, 9)));
    Vector<Diagnostic> diagnostics;
    CHECK_FALSE(doc.redo(patch, &diagnostics));
    CHECK(mentions(diagnostics, into));
    CHECK(std::as_const(doc).layer(w) == before);
    index_holds(doc);
  }

  // A merge: refused by name whichever side is the layer loaded in part, a copy of it included. A
  // record not loaded would read as one that side deleted, so a side that did delete it would
  // agree, and the deletion be lost with no conflict and no command for `apply` to refuse.
  {
    const Layer in_part = std::as_const(doc).layer(w);
    CHECK(in_part.partly_loaded());
    Open whole{"docs://w", {}, {}};
    load_whole(vfs, whole);
    const Layer& all_of_it = std::as_const(whole.doc).layer(w);
    CHECK_FALSE(all_of_it.partly_loaded());
    Layer deleted = all_of_it;
    deleted.remove(id_of(2));
    MergeResult merged;
    const auto merge_refused = [&](const Layer& base, const Layer& ours, const Layer& theirs) {
      std::string why;
      CHECK_FALSE(merge_layers(base, ours, theirs, merged, &why));
      CHECK_MESSAGE(why.find("layer 'world' is loaded in part") != std::string::npos, why);
    };
    merge_refused(all_of_it, in_part, deleted);
    merge_refused(all_of_it, deleted, in_part);
    merge_refused(in_part, all_of_it, deleted);
  }
  // A diff that names a record that is not loaded, replayed as a merge's or a rollback's is:
  // refused with the same sentence.
  {
    Layer to = std::as_const(doc).layer(w);
    to.set(placed(2, TileCoord{1, 1}));  // "creates" a record the layer has, not loaded
    to.ensure(id_of(13)).properties.insert_or_assign("name", JsonValue("theirs"));
    Transaction tx = doc.begin(who());
    bool all = true;
    for (const Command& c : diff_layers(std::as_const(doc).layer(w), to))
      all = tx.apply(c, /*strict=*/false) && all;
    CHECK_FALSE(all);
    CHECK(mentions(tx.diagnostics(), names_two));
    tx.rollback();
    CHECK(std::as_const(doc).layer(w) == before);
  }

  // The layer itself: not removed, not repartitioned, its blobs not collected.
  std::string error;
  CHECK_FALSE(doc.remove_layer(w));
  CHECK_FALSE(
      DocumentStore::repartition(vfs, open.dir, doc, open.manifest, w, tiles_of(32), &error));
  CHECK(error.find("layer 'world' is loaded in part") != std::string::npos);
  CHECK_FALSE(
      DocumentStore::repartition(vfs, open.dir, doc, open.manifest, w, LayerPartition{}, &error));
  CHECK(std::as_const(doc).layer(w).partition() == tiles_of(16));
  {
    BlobCollectReport collected;
    CHECK_FALSE(
        BlobStore::collect(vfs, open.dir, doc, {}, BlobCollectOptions{}, collected, &error));
    CHECK(error.find("loaded in part") != std::string::npos);
  }

  // Nothing above reached the disk, and a save now writes nothing.
  SaveReport report;
  REQUIRE_MESSAGE(DocumentStore::save(vfs, open.dir, doc, open.manifest, &error, &report), error);
  CHECK(report.files_written == 0);
  CHECK(files_on_disk(tmp.file("w")) == original);

  // Opened, the tile's records take the same commands.
  const TileCoord tile[] = {TileCoord{2, 0}, TileCoord{2, 2}};
  REQUIRE_MESSAGE(DocumentStore::load_tiles(vfs, open.dir, doc, k_world, tile, &error), error);
  CHECK(doc.apply(cmd_set(id_of(2), "name", JsonValue("x")), nullptr, nullptr));
  CHECK(doc.apply(cmd_set(id_of(9), "position", point_in(TileCoord{2, 2}, 9)), nullptr, nullptr));
  CHECK(doc.apply(cmd_set_parent(id_of(9), id_of(8)), nullptr, nullptr));
  CHECK(doc.undo(doc.journal()[0]));
  CHECK(doc.property(id_of(9), "name")->as_string() == "p9");
  index_holds(doc);
}

TEST_CASE("doc tiles: a reparent whose chain leaves what is loaded is refused: it may be a cycle") {
  TempDir tmp("engine_doc_tiles_reparent");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  build_world(vfs, "docs://w");
  std::string error;
  // On disk record 8, in tile (2, 2), is the child of record 9, in (0, 0); record 4, in (1, 1), is
  // already the child of 8. So 9 made the child of 4 closes 9 -> 4 -> 8 -> 9.
  {
    Open whole{"docs://w", {}, {}};
    load_whole(vfs, whole);
    Transaction tx = whole.doc.begin(who());
    REQUIRE(tx.apply(cmd_set_parent(id_of(8), id_of(9))));
    commit(vfs, whole, tx);
    REQUIRE_MESSAGE(DocumentStore::save(vfs, whole.dir, whole.doc, whole.manifest, &error), error);
  }
  Open open{"docs://w", {}, {}};
  load_part(vfs, open, only({TileCoord{0, 0}, TileCoord{1, 1}}));
  const std::string names_eight = "an ancestor of the parent: record " + hex(id_of(8)) +
                                  " is in tile 2_2 of layer 'world', which is not loaded";
  Vector<Diagnostic> diagnostics;
  CHECK_FALSE(open.doc.apply(cmd_set_parent(id_of(9), id_of(4)), nullptr, &diagnostics));
  CHECK(mentions(diagnostics, names_eight));
  // Two steps up the chain is as far as one: record 13 is the child of 4.
  diagnostics.clear();
  CHECK_FALSE(open.doc.apply(cmd_set_parent(id_of(9), id_of(13)), nullptr, &diagnostics));
  CHECK(mentions(diagnostics, names_eight));
  CHECK_FALSE(open.doc.dirty());
  CHECK(open.doc.parent_of(id_of(9)).is_null());
  index_holds(open.doc);
  // A chain held to its root is as it was.
  CHECK(open.doc.apply(cmd_set_parent(id_of(18), id_of(9)), nullptr, nullptr));

  // With the tile open the document can say what it is.
  const TileCoord far[] = {TileCoord{2, 2}};
  REQUIRE_MESSAGE(DocumentStore::load_tiles(vfs, open.dir, open.doc, k_world, far, &error), error);
  diagnostics.clear();
  CHECK_FALSE(open.doc.apply(cmd_set_parent(id_of(9), id_of(4)), nullptr, &diagnostics));
  CHECK(mentions(diagnostics, "parent would create a cycle"));
}

TEST_CASE("doc tiles: a save that could cost an unopened tile is refused and writes nothing") {
  TempDir tmp("engine_doc_tiles_save_refused");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  build_world(vfs, "docs://w");
  const Files original = files_on_disk(tmp.file("w"));
  std::string error;

  const auto fresh = [&](Open& open) {
    open = Open{"docs://w", {}, {}};
    load_part(vfs, open, only({TileCoord{0, 0}, TileCoord{1, 1}}));
  };
  const auto refused = [&](Open& open, std::string_view what, const std::string& dir) {
    error.clear();
    CHECK_FALSE(DocumentStore::save(vfs, dir, open.doc, open.manifest, &error));
    CHECK_MESSAGE(error.find(what) != std::string::npos, error);
    CHECK(files_on_disk(tmp.file("w")) == original);
  };
  Open open;

  // To another directory: the copy would be a document without the records left on disk.
  fresh(open);
  refused(open, "layer 'world' is loaded in part (7 of its tiles not loaded)", "docs://copy");
  CHECK_FALSE(fs::exists(tmp.file("copy/manifest.json")));

  // After mark_all_dirty: the store would list the tiles directory and remove what the document
  // does not hold. This is the path that deleted them before it was refused.
  fresh(open);
  open.doc.mark_all_dirty();
  refused(open, "load it again", open.dir);

  // The partition changed under the layer.
  fresh(open);
  open.doc.set_layer_partition(world_layer(open.doc), tiles_of(32));
  refused(open, "its partition changed", open.dir);
  fresh(open);
  open.doc.set_layer_partition(world_layer(open.doc), LayerPartition{});
  refused(open, "its partition changed", open.dir);

  // Through the mutable accessor, where no command is there to refuse: a record put in an
  // unopened tile, a record bearing the id of one that is not loaded, the layer emptied (which
  // names nothing unloaded and is saved: the unopened tiles stay), and the layer replaced by one
  // of another name.
  fresh(open);
  open.doc.layer(world_layer(open.doc)).set(placed(300, TileCoord{2, 2}));
  refused(open, "stands in tile 2_2 of layer 'world', which is not loaded", open.dir);
  fresh(open);
  open.doc.layer(world_layer(open.doc)).set(placed(8, TileCoord{0, 0}));
  refused(open, "record " + hex(id_of(8)) + " is in tile 2_2 of layer 'world'", open.dir);
  fresh(open);
  open.doc.layer(world_layer(open.doc)) = Layer("elsewhere", LayerRole::Feature);
  refused(open, "this tile of it was not loaded", open.dir);
  fresh(open);
  {
    Layer& world = open.doc.layer(world_layer(open.doc));
    const LayerPartition partition = world.partition();
    world = Layer(k_world, LayerRole::Feature);
    world.set_partition(partition);
    REQUIRE_MESSAGE(DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error), error);
    unopened_untouched(tmp.file("w"), open.doc, original);
    const Files now = files_on_disk(tmp.file("w"));
    CHECK(now.count(tile_path(TileCoord{0, 0})) == 0);  // the opened tiles went, as asked
    CHECK(now.count(tile_path(TileCoord{1, 1})) == 0);
    u32 tiles = 0;
    for (const auto& [path, bytes] : now)
      tiles += path.find("/tiles/") != std::string::npos ? 1 : 0;
    CHECK(tiles == 7);
    Open whole{"docs://w", {}, {}};
    load_whole(vfs, whole);
    CHECK(whole.doc.layer(world_layer(whole.doc)).size() == 28);
  }
}

TEST_CASE("doc tiles: a save stopped at any step of a partly opened layer loses no unopened tile") {
  TempDir tmp("engine_doc_tiles_crash");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  std::string error;

  // The change: every kind of file a save of the layer can touch — a tile rewritten, a tile
  // emptied and removed, a tile made, untiled.json, the index.
  const auto change = [&](Open& open) {
    Transaction tx = open.doc.begin(who());
    REQUIRE(tx.apply(cmd_set(id_of(4), "name", JsonValue("edited"))));
    for (const u32 n : {0u, 9u, 18u, 27u})  // all of tile (0, 0), into (1, 1)
      REQUIRE(tx.apply(cmd_set(id_of(n), "position", point_in(TileCoord{1, 1}, n))));
    JsonValue::Object props;
    props.insert_or_assign("position", point_in(TileCoord{7, -3}, 0));
    REQUIRE(tx.apply(cmd_create(id_of(100), k_placement, {}, JsonValue(std::move(props)))));
    REQUIRE(tx.apply(cmd_clear(id_of(13), "position")));
    commit(vfs, open, tx);
  };
  const LoadOptions two = only({TileCoord{0, 0}, TileCoord{1, 1}});

  // The state after, as a document that held everything leaves it; and how many file operations
  // the partly opened save makes.
  build_world(vfs, "docs://after");
  {
    Open whole{"docs://after", {}, {}};
    load_whole(vfs, whole);
    change(whole);
    REQUIRE(DocumentStore::save(vfs, whole.dir, whole.doc, whole.manifest, &error));
  }
  const Files after = files_on_disk(tmp.file("after"), /*with_journal=*/false);
  u32 operations = 0;
  {
    build_world(vfs, "docs://probe");
    Open open{"docs://probe", {}, {}};
    load_part(vfs, open, two);
    change(open);
    SaveReport report;
    REQUIRE(DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error, &report));
    CHECK(report.files_written >= 4);
    CHECK(report.files_removed == 1);
    operations = 2 + report.files_written + report.files_removed;
    const Files probe = files_on_disk(tmp.file("probe"), /*with_journal=*/false);
    CHECK_MESSAGE(probe == after, "first difference: " << first_difference(probe, after));
  }

  for (u32 stop = 0; stop < operations; ++stop) {
    for (const bool tear : {false, true}) {
      CAPTURE(stop);
      CAPTURE(tear);
      const std::string name = "run" + std::to_string(stop) + "_" + std::to_string(tear);
      const std::string dir = "docs://" + name;
      build_world(vfs, dir);
      const Files before = files_on_disk(tmp.file(name), /*with_journal=*/false);
      Open open{dir, {}, {}};
      load_part(vfs, open, two);
      change(open);

      SaveOptions dies;
      dies.stop_after = static_cast<i32>(stop);
      dies.tear = tear;
      CHECK_FALSE(DocumentStore::save(vfs, dir, open.doc, open.manifest, &error, nullptr, dies));

      // Whatever the stopped save left: every tile it did not open is on disk as it was.
      const Files left = files_on_disk(tmp.file(name));
      for (auto [tile, ids] : open.doc.unloaded(world_layer(open.doc)).tiles) {
        REQUIRE(left.count(tile_path(tile)) == 1);
        CHECK(left.at(tile_path(tile)) == before.at(tile_path(tile)));
      }
      // The document that was being saved no longer knows the directory, so it is not saved
      // again — a second save would have to look at every file — and that changes nothing.
      CHECK_FALSE(DocumentStore::save(vfs, dir, open.doc, open.manifest, &error));
      CHECK(error.find("load it again") != std::string::npos);
      CHECK(files_on_disk(tmp.file(name)) == left);

      // A load reads one whole state — whole, or in part — and changes nothing on disk.
      const Files& expected = stop == 0 ? before : after;
      for (const bool in_part : {false, true}) {
        CAPTURE(in_part);
        Open loaded{dir, {}, {}};
        if (in_part) {
          load_part(vfs, loaded, only({TileCoord{1, 1}, TileCoord{2, 2}}));
          index_holds(loaded.doc);
          // The rest brought in through the same pending log.
          Vector<TileCoord> rest;
          for (auto [tile, ids] : loaded.doc.unloaded(world_layer(loaded.doc)).tiles)
            rest.push_back(tile);
          REQUIRE_MESSAGE(DocumentStore::load_tiles(vfs, dir, loaded.doc, k_world, rest, &error),
                          error);
          CHECK_FALSE(loaded.doc.partly_loaded());
          index_holds(loaded.doc);
        } else {
          load_whole(vfs, loaded);
        }
        CHECK(files_on_disk(tmp.file(name)) == left);
        const Layer& world = std::as_const(loaded.doc).layer(world_layer(loaded.doc));
        CHECK(world.size() == (stop == 0 ? k_placed + k_untiled : k_placed + k_untiled + 1));
        for (u32 n = 0; n < k_placed + k_untiled; ++n)
          CHECK(world.find(id_of(n)) != nullptr);  // not one record lost

        if (!in_part) continue;
        // The next save finishes what the stopped one began, and the directory is that state's,
        // byte for byte, with no log left behind.
        REQUIRE_MESSAGE(DocumentStore::save(vfs, dir, loaded.doc, loaded.manifest, &error), error);
        const Files now = files_on_disk(tmp.file(name), /*with_journal=*/false);
        CHECK_MESSAGE(now == expected, "first difference: " << first_difference(now, expected));
      }
    }
  }
}

TEST_CASE("doc tiles: a hostile store, and whether it is found at the open or at the tile") {
  TempDir tmp("engine_doc_tiles_hostile");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  std::string error;
  const LoadOptions two = only({TileCoord{0, 0}, TileCoord{1, 1}});
  const TileCoord far[] = {TileCoord{2, 2}};
  u32 made = 0;
  const auto world = [&]() {
    const std::string name = "h" + std::to_string(made++);
    build_world(vfs, "docs://" + name);
    return name;
  };
  const auto fails_at_open = [&](const std::string& name, std::string_view what) {
    Open open{"docs://" + name, {}, {}};
    error.clear();
    CHECK_FALSE(DocumentStore::load(vfs, open.dir, open.doc, open.manifest, two, &error));
    CHECK_MESSAGE(error.find(what) != std::string::npos, error);
  };
  // Opens in part, then fails to bring tile (2, 2) in, leaving the document and the disk alone;
  // an edit of an opened tile then saves without touching the damaged one.
  const auto fails_at_the_tile = [&](const std::string& name, std::string_view what) {
    const Files on_disk = files_on_disk(tmp.file(name));
    Open open{"docs://" + name, {}, {}};
    load_part(vfs, open, two);
    const Layer before = std::as_const(open.doc).layer(world_layer(open.doc));
    const u64 revision = open.doc.revision();
    error.clear();
    CHECK_FALSE(DocumentStore::load_tiles(vfs, open.dir, open.doc, k_world, far, &error));
    CHECK_MESSAGE(error.find(what) != std::string::npos, error);
    CHECK(std::as_const(open.doc).layer(world_layer(open.doc)) == before);
    CHECK(open.doc.revision() == revision);
    CHECK(open.doc.presence(id_of(8)) == Presence::NotLoaded);
    CHECK(open.doc.unloaded(world_layer(open.doc)).tiles.size() == 7);
    index_holds(open.doc);
    Transaction tx = open.doc.begin(who());
    REQUIRE(tx.apply(cmd_set(id_of(9), "name", JsonValue("edited"))));
    commit(vfs, open, tx);
    REQUIRE_MESSAGE(DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error), error);
    unopened_untouched(tmp.file(name), open.doc, on_disk);
  };
  const auto rewrite = [&](const std::string& name, const std::string& path,
                           const std::string& from, const std::string& to) {
    const std::string full = tmp.file(name + "/" + path);
    std::string text = read_bytes(full);
    const usize at = text.find(from);
    REQUIRE(at != std::string::npos);
    text.replace(at, from.size(), to);
    std::ofstream(full, std::ios::binary | std::ios::trunc) << text;
  };

  SUBCASE("the index lists a tile whose file is missing: at the open, opened or not") {
    std::string name = world();
    fs::remove(tmp.file(name + "/" + tile_path(TileCoord{2, 2})));
    fails_at_open(name, "2_2.json: the index lists this tile and its file is not there");
    name = world();
    fs::remove(tmp.file(name + "/" + tile_path(TileCoord{1, 1})));
    fails_at_open(name, "1_1.json");
  }
  SUBCASE("a tile's file that goes missing after the open: at the tile") {
    const std::string name = world();
    Open open{"docs://" + name, {}, {}};
    load_part(vfs, open, two);
    fs::remove(tmp.file(name + "/" + tile_path(TileCoord{2, 2})));
    CHECK_FALSE(DocumentStore::load_tiles(vfs, open.dir, open.doc, k_world, far, &error));
    CHECK(error.find("2_2.json") != std::string::npos);
    CHECK(open.doc.presence(id_of(8)) == Presence::NotLoaded);
    index_holds(open.doc);
    // And a save of something else keeps the tile's entry in the index.
    Transaction tx = open.doc.begin(who());
    REQUIRE(tx.apply(cmd_set(id_of(0), "position", point_in(TileCoord{1, 1}, 0))));
    commit(vfs, open, tx);
    REQUIRE_MESSAGE(DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error), error);
    CHECK(read_bytes(tmp.file(name + "/layers/world/index.json")).find("2_2.json") !=
          std::string::npos);
  }
  SUBCASE("a tile file the index does not list: at the open") {
    const std::string name = world();
    fs::copy_file(tmp.file(name + "/" + tile_path(TileCoord{2, 2})),
                  tmp.file(name + "/" + tile_path(TileCoord{9, 9})));
    fails_at_open(name, "a tile file the index does not list");
  }
  SUBCASE("an unopened tile listed under a name that is not its own, or its ids out of order") {
    // The name on disk is the coordinate's, and one that could lead elsewhere is never a path.
    for (const char* const listed : {"../../../2_2.json", "2_2.JSON", "02_2.json"}) {
      CAPTURE(listed);
      const std::string name = world();
      rewrite(name, "layers/world/index.json", "\"2_2.json\"", "\"" + std::string(listed) + "\"");
      fails_at_open(name, "tile 2_2.json is listed as '" + std::string(listed) + "'");
    }
    // Record 8 is the first of tile (2, 2); given an id past its last's, it is out of order.
    const std::string name = world();
    rewrite(name, "layers/world/index.json", "\"" + hex(id_of(8)) + "\"",
            "\"" + hex(id_of(500)) + "\"");
    fails_at_open(name, "records are not in id order at " + hex(id_of(17)));
  }
  SUBCASE("a tile listed with no records, brought in: the next save drops its entry and its file") {
    // A whole load of such an index has the save after it rewrite the layer; brought in by
    // `load_tiles` there is no record to note, and the entry must not outlive the save.
    const std::string name = world();
    const TileCoord empty{9, 9};
    const std::string index_path = tmp.file(name + "/layers/world/index.json");
    const std::string sound = read_bytes(index_path);
    LayerIndex index;
    schema::ReadContext ctx;
    JsonValue tree;
    REQUIRE(parse_json(sound, tree).ok);
    REQUIRE(schema::from_json(index, tree, ctx));
    TileRef ref;
    ref.x = empty.x;
    ref.y = empty.y;
    ref.file = tile_file_name(empty);
    index.tiles.push_back(std::move(ref));
    index.max_x = empty.x;
    index.max_y = empty.y;
    std::ofstream(index_path, std::ios::binary | std::ios::trunc)
        << write_json(schema::to_json(index)) << "\n";
    std::ofstream(tmp.file(name + "/" + tile_path(empty)), std::ios::binary | std::ios::trunc)
        << Layer(k_world, LayerRole::Feature).to_json_text();

    Open open{"docs://" + name, {}, {}};
    load_part(vfs, open, two);
    const TileCoord tile[] = {empty};
    REQUIRE_MESSAGE(DocumentStore::load_tiles(vfs, open.dir, open.doc, k_world, tile, &error),
                    error);
    Transaction tx = open.doc.begin(who());
    REQUIRE(tx.apply(cmd_set(id_of(9), "name", JsonValue("edited"))));
    commit(vfs, open, tx);
    REQUIRE_MESSAGE(DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error), error);
    CHECK_FALSE(fs::exists(tmp.file(name + "/" + tile_path(empty))));
    CHECK(read_bytes(index_path) == sound);
    CHECK(open.doc.unloaded(world_layer(open.doc)).tiles.size() == 7);
    index_holds(open.doc);
  }
  SUBCASE("the index files one record in two tiles, one of them unopened: at the open") {
    // Record 8, of unopened (2, 2), listed in opened (0, 0) as well, in the index and its file.
    std::string name = world();
    rewrite(name, "layers/world/index.json", "\"" + hex(id_of(9)) + "\"",
            "\"" + hex(id_of(8)) + "\"");
    rewrite(name, tile_path(TileCoord{0, 0}), "\"" + hex(id_of(9)) + "\"",
            "\"" + hex(id_of(8)) + "\"");
    fails_at_open(name, "record " + hex(id_of(8)) + " is listed in two tiles, 0_0 and 2_2");
    // Both unopened: record 8 listed in (2, 0) as well as (2, 2). The files are not read.
    name = world();
    rewrite(name, "layers/world/index.json", "\"" + hex(id_of(11)) + "\"",
            "\"" + hex(id_of(8)) + "\"");
    fails_at_open(name, "is listed in two tiles");
  }
  SUBCASE("an unopened tile's file holds a record another tile files: at the tile") {
    // The index is sound; the file of (2, 2) holds record 9, which the index (rightly) files in
    // opened (0, 0), in place of its own record 8.
    std::string name = world();
    rewrite(name, tile_path(TileCoord{2, 2}), "\"" + hex(id_of(8)) + "\"",
            "\"" + hex(id_of(9)) + "\"");
    fails_at_the_tile(name, "record " + hex(id_of(9)) + " is not the one the index lists there");
    // Or one more record than the index lists.
    name = world();
    {
      Layer extra(k_world, LayerRole::Feature);
      for (const u32 n : {8u, 9u, 17u, 26u, 35u}) {
        ObjectRecord r = placed(n, TileCoord{2, 2});
        extra.set(std::move(r));
      }
      std::ofstream(tmp.file(name + "/" + tile_path(TileCoord{2, 2})),
                    std::ios::binary | std::ios::trunc)
          << extra.to_json_text();
    }
    fails_at_the_tile(name, "holds 5 records, the index lists 4");
  }
  SUBCASE("an unopened tile's record does not stand in the tile: at the tile") {
    const std::string name = world();
    Layer moved(k_world, LayerRole::Feature);
    for (const u32 n : {8u, 17u, 26u, 35u})
      moved.set(placed(n, n == 17 ? TileCoord{0, 2} : TileCoord{2, 2}));
    std::ofstream(tmp.file(name + "/" + tile_path(TileCoord{2, 2})),
                  std::ios::binary | std::ios::trunc)
        << moved.to_json_text();
    fails_at_the_tile(name, "record " + hex(id_of(17)) + " does not fall in this tile");
  }
  SUBCASE("a parent cycle closed by an unopened tile: at the tile") {
    // Record 8, in (2, 2), is record 4's parent; made record 13's child, it closes 8 -> 13 -> 4.
    const std::string name = world();
    Layer cyclic(k_world, LayerRole::Feature);
    for (const u32 n : {8u, 17u, 26u, 35u}) {
      ObjectRecord r = placed(n, TileCoord{2, 2});
      if (n == 8) r.parent = id_of(13);
      cyclic.set(std::move(r));
    }
    std::ofstream(tmp.file(name + "/" + tile_path(TileCoord{2, 2})),
                  std::ios::binary | std::ios::trunc)
        << cyclic.to_json_text();
    fails_at_the_tile(name, "the layers' parents form a cycle");
  }
  SUBCASE("options naming a layer the document lacks, a single-file one, or one twice") {
    const std::string name = world();
    Open open{"docs://" + name, {}, {}};
    LoadOptions options;
    options.layers.push_back(LayerTiles{"nowhere", {}});
    CHECK_FALSE(DocumentStore::load(vfs, open.dir, open.doc, open.manifest, options, &error));
    CHECK(error.find("'nowhere', which the document does not have") != std::string::npos);
    options.layers[0].layer = "overrides";
    CHECK_FALSE(DocumentStore::load(vfs, open.dir, open.doc, open.manifest, options, &error));
    CHECK(error.find("a single-file layer loads whole") != std::string::npos);
    options = only({});
    options.layers.push_back(options.layers[0]);
    CHECK_FALSE(DocumentStore::load(vfs, open.dir, open.doc, open.manifest, options, &error));
    CHECK(error.find("twice") != std::string::npos);
  }
}

TEST_CASE("doc tiles: a tile not in the canonical form is rewritten, and only it") {
  TempDir tmp("engine_doc_tiles_canonical");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  build_world(vfs, "docs://w");
  const Files original = files_on_disk(tmp.file("w"));
  // Two tiles reformatted by hand: one opened at the load, one brought in later.
  for (const TileCoord tile : {TileCoord{0, 0}, TileCoord{2, 2}}) {
    std::ofstream out(tmp.file("w/" + tile_path(tile)), std::ios::binary | std::ios::app);
    out << "\n\n";
  }
  const Files edited = files_on_disk(tmp.file("w"));

  Open open{"docs://w", {}, {}};
  load_part(vfs, open, only({TileCoord{0, 0}}));
  std::string error;
  SaveReport report;
  REQUIRE_MESSAGE(DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error, &report),
                  error);
  REQUIRE(report.written.size() == 1);
  CHECK(report.written[0] == tile_path(TileCoord{0, 0}));
  unopened_untouched(tmp.file("w"), open.doc, edited);

  const TileCoord far[] = {TileCoord{2, 2}, TileCoord{1, 0}};
  REQUIRE_MESSAGE(DocumentStore::load_tiles(vfs, open.dir, open.doc, k_world, far, &error), error);
  REQUIRE_MESSAGE(DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error, &report),
                  error);
  REQUIRE(report.written.size() == 1);
  CHECK(report.written[0] == tile_path(TileCoord{2, 2}));
  CHECK(files_on_disk(tmp.file("w")) == original);
}

TEST_CASE("doc tiles: an override renamed once the tile that defines its object is opened") {
  // Former names (doc.md, "A renamed type or field"): an override is renamed by its composed type,
  // which for an object in an unopened tile is known only when the tile arrives.
  TempDir tmp("engine_doc_tiles_former");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  std::string error;
  {
    Document doc;
    DocumentManifest manifest;
    REQUIRE(DocumentStore::create(vfs, "docs://w", "W", doc, manifest, &error));
    Layer world(k_world, LayerRole::Feature);
    for (u32 n = 0; n < 4; ++n) {
      ObjectRecord r;
      r.id = id_of(n);
      r.type = "engine.doc.test.Marker";
      r.parent = ObjectId{};
      r.properties.insert_or_assign("label", JsonValue("m"));
      r.properties.insert_or_assign("position", point_in(tile_of_n(n), n));
      world.set(std::move(r));
    }
    const u32 w = doc.add_layer(std::move(world));
    doc.set_layer_partition(w, tiles_of(16));
    Layer overrides("overrides", LayerRole::Feature);
    ObjectRecord o;
    o.id = id_of(2);
    o.properties.insert_or_assign("title", JsonValue("as it was called"));  // `label`, formerly
    overrides.set(std::move(o));
    doc.add_layer(std::move(overrides));
    REQUIRE(DocumentStore::save(vfs, "docs://w", doc, manifest, &error));
  }
  Open whole{"docs://w", {}, {}};
  load_whole(vfs, whole);
  REQUIRE(whole.doc.property(id_of(2), "label") != nullptr);
  CHECK(whole.doc.kept_names().empty());

  Open open{"docs://w", {}, {}};
  load_part(vfs, open, only({TileCoord{0, 0}}));
  // Nothing held defines record 2, so its override keeps its name, and the load says so.
  REQUIRE(open.doc.kept_names().size() == 1);
  CHECK(open.doc.kept_names()[0].property == "title");
  const TileCoord tile[] = {tile_of_n(2)};
  REQUIRE_MESSAGE(DocumentStore::load_tiles(vfs, open.dir, open.doc, k_world, tile, &error), error);
  CHECK(open.doc.kept_names().empty());
  REQUIRE(open.doc.property(id_of(2), "label") != nullptr);
  CHECK(open.doc.property(id_of(2), "label")->as_string() == "as it was called");
  const u32 o = static_cast<u32>(open.doc.find_layer("overrides"));
  CHECK(std::as_const(open.doc).layer(o) == std::as_const(whole.doc).layer(o));
  // The renamed override is noted for the save, as the whole load notes it: both write the
  // current name, to the same bytes.
  CHECK(open.doc.changes(o).ids.contains(id_of(2)));
  REQUIRE(DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error));
  const std::string saved = read_bytes(tmp.file("w/layers/overrides.json"));
  CHECK(saved.find("\"label\"") != std::string::npos);
  CHECK(saved.find("\"title\"") == std::string::npos);
  CHECK(saved == std::as_const(whole.doc).layer(o).to_json_text());
}

TEST_CASE("doc tiles: a layer tiled by a former name opens in part where a record settles it") {
  // `Post` renamed `place` to `spot`; `Stall` still has `place` (former_names.schema). A layer
  // tiled by `place` with no record read could be either's: a post made in it would be filed as
  // untiled for want of a `place`, and the next load, which follows the rename, would refuse it.
  TempDir tmp("engine_doc_tiles_former_grid");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  std::string error;
  LayerPartition by_place = tiles_of(16);
  by_place.property = "place";
  // Three records of `type`, one a tile, as a build before the rename wrote them.
  const auto build = [&](const std::string& dir, const char* type) {
    Document doc;
    DocumentManifest manifest;
    REQUIRE(DocumentStore::create(vfs, dir, "W", doc, manifest, &error));
    Layer world(k_world, LayerRole::Feature);
    for (u32 n = 0; n < 3; ++n) {
      ObjectRecord r;
      r.id = id_of(n);
      r.type = type;
      r.parent = ObjectId{};
      r.properties.insert_or_assign("name", JsonValue("r" + std::to_string(n)));
      r.properties.insert_or_assign("place", point_in(tile_of_n(n), n));
      world.set(std::move(r));
    }
    const u32 w = doc.add_layer(std::move(world));
    doc.set_layer_partition(w, by_place);
    REQUIRE_MESSAGE(DocumentStore::save(vfs, dir, doc, manifest, &error), error);
  };
  const auto refused = [&](const std::string& dir, const LoadOptions& options,
                           std::string_view what) {
    Open open{dir, {}, {}};
    error.clear();
    CHECK_FALSE(DocumentStore::load(vfs, dir, open.doc, open.manifest, options, &error));
    CHECK_MESSAGE(error.find(what) != std::string::npos, error);
  };

  build("docs://posts", "engine.doc.test.Post");
  const Files posts = files_on_disk(tmp.file("posts"));
  refused("docs://posts", only({}), "no record opened says whether this layer's was renamed");
  refused("docs://posts", only({TileCoord{0, 0}}), "tiled by 'place', a field's former name");
  CHECK(files_on_disk(tmp.file("posts")) == posts);
  // Opened whole and saved once, it is tiled by the current name and opens in part.
  {
    Open whole{"docs://posts", {}, {}};
    load_whole(vfs, whole);
    REQUIRE_MESSAGE(DocumentStore::save(vfs, whole.dir, whole.doc, whole.manifest, &error), error);
    Open open{"docs://posts", {}, {}};
    load_part(vfs, open, only({}));
    const Document& doc = open.doc;
    CHECK(doc.layer(world_layer(doc)).partition().property == "spot");
    CHECK(doc.unloaded(world_layer(doc)).tiles.size() == 3);
  }

  // Stalls: one opened tile settles it, and the rest come in after.
  build("docs://stalls", "engine.doc.test.Stall");
  refused("docs://stalls", only({}), "no record opened says whether this layer's was renamed");
  Open open{"docs://stalls", {}, {}};
  load_part(vfs, open, only({TileCoord{0, 0}}));
  const TileCoord rest[] = {TileCoord{1, 0}, TileCoord{2, 0}};
  REQUIRE_MESSAGE(DocumentStore::load_tiles(vfs, open.dir, open.doc, k_world, rest, &error), error);
  CHECK_FALSE(open.doc.partly_loaded());
  SaveReport report;
  REQUIRE_MESSAGE(DocumentStore::save(vfs, open.dir, open.doc, open.manifest, &error, &report),
                  error);
  CHECK(report.files_written == 0);
}

TEST_CASE("doc tiles: a seeded run beside a document that holds everything, file for file") {
  // Two copies of one world: one opened with no tile and brought in as the run goes, one whole.
  // Every transaction is tried on the first; one it takes is made on the second too, and one it
  // refuses for what is not loaded is not. After every save the two directories hold the same
  // bytes — so the partly opened document wrote what a whole one would have, and left every tile
  // it had not opened exactly as it was — and the index holds after every step.
  TempDir tmp("engine_doc_tiles_seeded");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  build_world(vfs, "docs://part");
  build_world(vfs, "docs://whole");
  const Files original = files_on_disk(tmp.file("part"));
  Open part{"docs://part", {}, {}};
  Open whole{"docs://whole", {}, {}};
  load_part(vfs, part, only({tile_of_n(4)}));
  load_whole(vfs, whole);
  std::string error;
  Rng rng{20261221};
  u32 refusals = 0, taken = 0, saves = 0, opened = 0;
  u32 next_id = 400;

  const auto random_tile = [&]() {
    return TileCoord{static_cast<i32>(rng.next(4)), static_cast<i32>(rng.next(3))};  // x 3: new
  };
  for (u32 step = 0; step < 400; ++step) {
    CAPTURE(step);
    const u32 kind = rng.next(20);
    if (kind == 0 && part.doc.partly_loaded()) {
      const TileCoord tile[] = {random_tile()};
      opened += part.doc.unloaded(world_layer(part.doc)).tiles.contains(tile[0]) ? 1 : 0;
      REQUIRE_MESSAGE(DocumentStore::load_tiles(vfs, part.dir, part.doc, k_world, tile, &error),
                      error);
    } else if (kind <= 2) {
      for (Open* open : {&part, &whole}) {
        if (open->manifest.undo_position == 0) continue;
        const Patch patch = open->doc.journal()[open->manifest.undo_position - 1];
        REQUIRE(open->doc.undo(patch));  // every record it names was loaded when it was made
        --open->manifest.undo_position;
      }
    } else if (kind == 3) {
      for (Open* open : {&part, &whole}) {
        if (open->manifest.undo_position >= open->doc.journal().size()) continue;
        const Patch patch = open->doc.journal()[open->manifest.undo_position];
        REQUIRE(open->doc.redo(patch));
        ++open->manifest.undo_position;
      }
    } else if (kind <= 6) {
      for (Open* open : {&part, &whole})
        REQUIRE_MESSAGE(DocumentStore::save(vfs, open->dir, open->doc, open->manifest, &error),
                        error);
      ++saves;
      const Files a = files_on_disk(tmp.file("part"), /*with_journal=*/false);
      const Files b = files_on_disk(tmp.file("whole"), /*with_journal=*/false);
      REQUIRE_MESSAGE(a == b, "first difference: " << first_difference(a, b));
      unopened_untouched(tmp.file("part"), part.doc, original);
    } else {
      // One or two commands, strict, as a client's.
      Vector<Command> commands;
      const u32 count = 1 + rng.next(2);
      for (u32 c = 0; c < count; ++c) {
        const ObjectId id = id_of(rng.next(k_placed + k_untiled + 4));
        switch (rng.next(6)) {
          case 0:
            commands.push_back(cmd_set(id, "name", JsonValue("s" + std::to_string(step))));
            break;
          case 1:
          case 2: commands.push_back(cmd_set(id, "position", point_in(random_tile(), step))); break;
          case 3: commands.push_back(cmd_clear(id, "position")); break;
          case 4: commands.push_back(cmd_delete(id)); break;
          default: {
            JsonValue::Object props;
            if (rng.next(4) != 0) props.insert_or_assign("position", point_in(random_tile(), step));
            commands.push_back(cmd_create(id_of(next_id++), k_placement,
                                          rng.next(3) == 0 ? id : ObjectId{},
                                          JsonValue(std::move(props))));
            break;
          }
        }
      }
      Transaction tx = part.doc.begin(who());
      bool ok = true;
      for (const Command& c : commands)
        ok = tx.apply(c) && ok;
      if (!ok) {
        const bool for_unloaded = mentions(tx.diagnostics(), "not loaded");
        tx.rollback();
        if (for_unloaded) {
          ++refusals;
        } else {
          // Refused for a reason the whole document has too (no such object, say).
          Transaction same = whole.doc.begin(who());
          bool whole_ok = true;
          for (const Command& c : commands)
            whole_ok = same.apply(c) && whole_ok;
          CHECK_FALSE(whole_ok);
          same.rollback();
        }
      } else {
        commit(vfs, part, tx);
        Transaction same = whole.doc.begin(who());
        for (const Command& c : commands)
          REQUIRE(same.apply(c));
        commit(vfs, whole, same);
        ++taken;
      }
    }
    index_holds(part.doc);
  }
  // The run met what it was written to meet.
  CHECK(refusals > 20);
  CHECK(taken > 40);
  CHECK(saves > 20);
  CHECK(opened >= 3);

  // Everything left brought in: the two documents are the same, and so are the directories.
  Vector<TileCoord> rest;
  for (auto [tile, ids] : part.doc.unloaded(world_layer(part.doc)).tiles)
    rest.push_back(tile);
  REQUIRE_MESSAGE(DocumentStore::load_tiles(vfs, part.dir, part.doc, k_world, rest, &error), error);
  index_holds(part.doc);
  for (u32 i = 0; i < part.doc.layer_count(); ++i)
    CHECK(std::as_const(part.doc).layer(i) == std::as_const(whole.doc).layer(i));
  CHECK(part.doc.objects() == whole.doc.objects());
  for (Open* open : {&part, &whole})
    REQUIRE(DocumentStore::save(vfs, open->dir, open->doc, open->manifest, &error));
  const Files a = files_on_disk(tmp.file("part"));
  const Files b = files_on_disk(tmp.file("whole"));
  CHECK_MESSAGE(a == b, "first difference: " << first_difference(a, b));
}
