#include "stored_state.h"

#include <core/base/macros.h>
#include <core/containers/flat_set.h>
#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/profiling/profile.h>
#include <core/schema/json_reflect.h>
#include <core/schema/json_text.h>
#include <domain/doc/document_store.h>
#include <domain/doc/partition.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>

namespace engine::doc {

namespace {

void set_error(std::string* error, std::string_view path, std::string_view what) {
  if (error == nullptr) return;
  error->assign(path);
  error->append(": ");
  error->append(what);
}

void set_error(std::string* error, std::string_view path, const schema::ReadContext& ctx) {
  if (error == nullptr) return;
  error->assign(path);
  error->append(": ");
  bool first = true;
  for (const auto& d : ctx.diagnostics) {
    if (!first) error->append("; ");
    first = false;
    if (!d.path.empty()) {
      error->append(d.path);
      error->append(": ");
    }
    error->append(d.message);
  }
}

// The canonical bytes of each kind of file. A save compares these against what it last wrote or
// read, and load compares what it read against them, so there is exactly one spelling of each. A
// layer's file and a tile are `Layer::to_json_text`; the index and the manifest are written
// straight to text too, `write_json(schema::to_json(...))` without the tree (roadmap D42: a move's
// index names every record of the layer).
template <class T>
std::string line_text(const T& value) {
  std::string text;
  (void)schema::write_json_text(schema::type_of<T>(), &value, text);
  text.push_back('\n');
  return text;
}

std::string index_text(const LayerIndex& index) { return line_text(index); }

std::string manifest_text(const DocumentManifest& manifest) { return line_text(manifest); }

// Straight from the text, with no tree of it (roadmap D40; core/schema/json_text.h): the tree
// path's verdicts word for word.
template <class T>
bool parse_schema_text(std::string_view text, const std::string& path, T& out, std::string* error) {
  schema::ReadContext ctx;
  JsonParseResult parsed;
  if (schema::read_json_text(out, text, ctx, parsed)) return true;
  if (!parsed.ok)
    set_error(error, path, parsed.message);
  else
    set_error(error, path, ctx);
  return false;
}

// **Whether a file read is the bytes a save would write** (doc.md, "Reading a file without a
// tree"): its record types stamped as a save stamps them and its role the layer's, then compared
// with the text in hand as it is written — no second serialization into a string, no hash. What a
// load once asked by serializing every layer again after reading it (`canonical_on_disk`).
bool canonical_file(LayerFile& file, LayerRole role, std::string_view text) {
  file.role = role;
  stamp_record_types(file);
  return schema::canonical_json_equals(file, text);
}

// `Layer::from_json_text` for the store, which also learns whether the text is canonical: the
// records in strictly increasing id order (a layer writes them so), and the bytes a save of the
// layer it makes would write. False with the reasons in `ctx`, as `from_json_text` gives them.
bool read_layer_text(std::string_view text, LayerFile& file, schema::ReadContext& ctx,
                     bool& canonical) {
  JsonParseResult parsed;
  if (!schema::read_json_text(file, text, ctx, parsed)) {
    if (!parsed.ok) ctx.error(std::string("invalid JSON: ") + parsed.message);
    return false;
  }
  std::string why;
  if (!check_record_types(file, why) || !rename_defining_records(file, why)) {
    ctx.error(why);
    return false;
  }
  canonical = true;
  for (u32 k = 1; k < file.objects.size() && canonical; ++k)
    canonical = file.objects[k - 1].id < file.objects[k].id;
  canonical = canonical && canonical_file(file, file.role, text);
  return true;
}

std::string hex_of(ObjectId id) {
  char hex[Id128::k_hex_length + 1];
  id.to_hex(hex);
  return std::string(hex, Id128::k_hex_length);
}

std::string join(std::string_view dir, std::string_view file) {
  return DocumentStore::path_of(dir, file);
}

// The paths of one layer's files under the document directory, in both forms.
struct LayerFiles {
  std::string single;   // layers/<layer>.json
  std::string dir;      // layers/<layer>
  std::string tiles;    // layers/<layer>/tiles
  std::string index;    // layers/<layer>/index.json
  std::string untiled;  // layers/<layer>/untiled.json

  std::string tile(std::string_view file) const { return join(tiles, file); }
};

LayerFiles files_of(std::string_view layer_name) {
  LayerFiles f;
  f.single = join(DocumentStore::k_layers_dir, DocumentStore::layer_file_name(layer_name));
  f.dir = join(DocumentStore::k_layers_dir, DocumentStore::layer_dir_name(layer_name));
  f.tiles = join(f.dir, DocumentStore::k_tiles_dir);
  f.index = join(f.dir, DocumentStore::k_index_file);
  f.untiled = join(f.dir, DocumentStore::k_untiled_file);
  return f;
}

// --- the index, kept rather than rebuilt ----------------------------------------------------

TileCoord coord_of(const TileRef& t) { return TileCoord{t.x, t.y}; }

// The tile's entry in `index`, or where it would go.
u32 tile_slot(const LayerIndex& index, TileCoord tile) {
  const auto at = std::lower_bound(index.tiles.begin(), index.tiles.end(), tile,
                                   [](const TileRef& t, TileCoord c) { return coord_of(t) < c; });
  return static_cast<u32>(at - index.tiles.begin());
}

const TileRef* find_tile(const LayerIndex& index, TileCoord tile) {
  const u32 slot = tile_slot(index, tile);
  return slot < index.tiles.size() && coord_of(index.tiles[slot]) == tile ? &index.tiles[slot]
                                                                          : nullptr;
}

void insert_sorted(Vector<ObjectId>& ids, ObjectId id) {
  const auto at = std::lower_bound(ids.begin(), ids.end(), id);
  const u32 pos = static_cast<u32>(at - ids.begin());
  if (pos < ids.size() && ids[pos] == id) return;
  ids.emplace(pos, id);
}

void erase_sorted(Vector<ObjectId>& ids, ObjectId id) {
  const auto at = std::lower_bound(ids.begin(), ids.end(), id);
  const u32 pos = static_cast<u32>(at - ids.begin());
  if (pos < ids.size() && ids[pos] == id) ids.erase_at(pos);
}

// Moves `id` in `index` from where it was filed to where it belongs now; either may be absent (a
// record that arrived, or left the layer). An emptied tile loses its entry, a new one gains one.
void refile(LayerIndex& index, ObjectId id, const std::optional<Place>& from,
            const std::optional<Place>& to) {
  if (from.has_value()) {
    if (from->tiled) {
      const u32 slot = tile_slot(index, from->tile);
      if (slot < index.tiles.size() && coord_of(index.tiles[slot]) == from->tile) {
        erase_sorted(index.tiles[slot].objects, id);
        if (index.tiles[slot].objects.empty()) index.tiles.erase_at(slot);
      }
    } else {
      erase_sorted(index.untiled, id);
    }
  }
  if (to.has_value()) {
    if (to->tiled) {
      const u32 slot = tile_slot(index, to->tile);
      if (slot >= index.tiles.size() || !(coord_of(index.tiles[slot]) == to->tile)) {
        TileRef ref;
        ref.x = to->tile.x;
        ref.y = to->tile.y;
        ref.file = tile_file_name(to->tile);
        index.tiles.emplace(slot, std::move(ref));
      }
      insert_sorted(index.tiles[slot].objects, id);
    } else {
      insert_sorted(index.untiled, id);
    }
  }
}

// The bounds build_layer_index gives: over the occupied tiles, all zero when there are none.
void recompute_bounds(LayerIndex& index) {
  index.min_x = index.min_y = index.max_x = index.max_y = 0;
  bool first = true;
  for (const TileRef& t : index.tiles) {
    index.min_x = first ? t.x : std::min(index.min_x, t.x);
    index.min_y = first ? t.y : std::min(index.min_y, t.y);
    index.max_x = first ? t.x : std::max(index.max_x, t.x);
    index.max_y = first ? t.y : std::max(index.max_y, t.y);
    first = false;
  }
}

// "<x>_<y>": a tile as a message names it.
std::string tile_name(TileCoord tile) {
  return std::to_string(tile.x) + "_" + std::to_string(tile.y);
}

// **A tile that was not opened keeps its entry** (doc.md, "A layer loaded in part"): `index` was
// built from the records the layer holds, and each tile the load left on disk is put back exactly
// as the index on disk lists it — its ids, in its place — with the bounds over all of them. A tile
// `index` already has an entry for is left as built: a held record stands in a tile that was not
// opened, which a save refuses before it gets here and checks again before it writes.
void carry_unopened(LayerIndex& index, const UnloadedTiles& unloaded) {
  if (!unloaded.any()) return;
  for (auto [tile, ids] : unloaded.tiles) {
    const u32 slot = tile_slot(index, tile);
    if (slot < index.tiles.size() && coord_of(index.tiles[slot]) == tile) continue;
    TileRef ref;
    ref.x = tile.x;
    ref.y = tile.y;
    ref.file = tile_file_name(tile);
    ref.objects = ids;
    index.tiles.emplace(slot, std::move(ref));
  }
  recompute_bounds(index);
}

// The index a layer's files are to hold: `build_layer_index` of the records held, and the tiles
// that were not opened.
LayerIndex index_to_hold(const Layer& layer, const UnloadedTiles& unloaded) {
  LayerIndex index = build_layer_index(layer);
  carry_unopened(index, unloaded);
  return index;
}

// **Where the kept index files an id is asked of the index itself** (roadmap D10; doc.md, "What a
// record costs in memory"). A map from every id to its place stood beside the index until then —
// 28 bytes a record and its buckets, 44 a record of the residents' document — to answer one
// question a save asks of the ids a commit named: where was this record filed? The index's lists
// are sorted, so the answer is a binary search of the tile the record stands in now, which is
// where it was filed unless the commit moved or made it; only then is every list searched, and a
// save with enough of those to cost more than a pass over the index makes the map once, for
// itself (`plan_partitioned_changes`).

bool lists(const Vector<ObjectId>& ids, ObjectId id) {
  return std::binary_search(ids.begin(), ids.end(), id);
}

// True when `index` files `id` at `place`.
bool filed_at(const LayerIndex& index, ObjectId id, const Place& place) {
  if (!place.tiled) return lists(index.untiled, id);
  const TileRef* ref = find_tile(index, place.tile);
  return ref != nullptr && lists(ref->objects, id);
}

// Where `index` files `id`, searching every list: each is sorted, and an id is in one at most.
std::optional<Place> find_filed(const LayerIndex& index, ObjectId id) {
  for (const TileRef& t : index.tiles) {
    if (lists(t.objects, id)) return Place{true, coord_of(t)};
  }
  if (lists(index.untiled, id)) return Place{false, TileCoord{}};
  return std::nullopt;
}

u32 filed_count(const LayerIndex& index) {
  u32 count = index.untiled.size();
  for (const TileRef& t : index.tiles)
    count += t.objects.size();
  return count;
}

// Every id of `index` to its place: what `find_filed` answers, for a save that asks it often.
void fill_places(const LayerIndex& index, HashMap<ObjectId, Place>& places) {
  places.clear();
  places.reserve(filed_count(index));
  for (const TileRef& t : index.tiles) {
    for (const ObjectId id : t.objects)
      places.insert_or_assign(id, Place{true, coord_of(t)});
  }
  for (const ObjectId id : index.untiled)
    places.insert_or_assign(id, Place{false, TileCoord{}});
}

// Gives back what a reader's growth left in an index's lists: the store keeps the index as long
// as the document is open, sixteen bytes an id.
void compact_index(LayerIndex& index) {
  index.tiles.shrink_to_fit();
  for (TileRef& t : index.tiles)
    t.objects.shrink_to_fit();
  index.untiled.shrink_to_fit();
}

// --- planning a save ------------------------------------------------------------------------

// A file's length before a write, when the store does not know it.
constexpr u64 k_unknown_size = io::k_unknown_file_size;

struct PlannedWrite {
  std::string path;  // under the document directory
  std::string text;
  bool tile = false;
  u64 was_size = k_unknown_size;  // what the file held before, as far as the store knows
  StoredFile stored;              // `text`'s length and hash, taken once (record() keeps it)
};

struct PlannedRemoval {
  std::string path;
  bool tile = false;
};

// One save: every file that has to change, decided before anything is touched.
class SavePlan {
 public:
  SavePlan(std::string root, StoredState& next, bool probe_all)
      : root_(std::move(root)), next_(next), probe_all_(probe_all) {}

  // Queues `text` for `path` unless the file already holds exactly these bytes.
  void consider(std::string path, std::string text, bool tile) {
    ++serialized_files_;
    serialized_bytes_ += text.size();
    const StoredFile now = StoredFile::of(text);
    const StoredFile* f = next_.files.find_value(path);
    if (f != nullptr && *f == now) return;
    const u64 was = f != nullptr ? f->size : k_unknown_size;
    writes_.push_back(PlannedWrite{std::move(path), std::move(text), tile, was, now});
  }
  // Queues the removal of a file the store knows is there.
  void remove_known(const std::string& path, bool tile) {
    if (next_.files.contains(path)) removals_.push_back(PlannedRemoval{path, tile});
  }
  // Queues the removal of a file that may be there although the store does not know it: what a
  // save asks the disk when it knows nothing of a layer's files.
  void remove_if_present(const std::string& path, bool tile) {
    if (next_.files.contains(path) || io::exists(native(path)))
      removals_.push_back(PlannedRemoval{path, tile});
  }
  // Queues the removal of a file a directory listing just found.
  void remove_listed(std::string path, bool tile) {
    removals_.push_back(PlannedRemoval{std::move(path), tile});
  }
  // A directory the form has even when it holds nothing (a partitioned layer's tiles/).
  void directory(std::string path) { directories_.push_back(std::move(path)); }

  std::string native(std::string_view path) const { return join(root_, path); }
  const std::string& root() const noexcept { return root_; }
  bool probe_all() const noexcept { return probe_all_; }
  StoredState& next() noexcept { return next_; }
  const Vector<PlannedWrite>& writes() const noexcept { return writes_; }
  const Vector<PlannedRemoval>& removals() const noexcept { return removals_; }
  const Vector<std::string>& directories() const noexcept { return directories_; }
  u32 serialized_files() const noexcept { return serialized_files_; }
  u64 serialized_bytes() const noexcept { return serialized_bytes_; }

 private:
  std::string root_;
  StoredState& next_;
  bool probe_all_ = false;
  u32 serialized_files_ = 0;
  u64 serialized_bytes_ = 0;
  Vector<PlannedWrite> writes_;
  Vector<PlannedRemoval> removals_;
  Vector<std::string> directories_;
};

// Every file of a partitioned layer the store knows of.
void remove_partition_known(SavePlan& plan, const LayerFiles& lf, const StoredLayer& was) {
  for (const TileRef& t : was.index.tiles)
    plan.remove_known(lf.tile(t.file), true);
  plan.remove_known(lf.untiled, false);
  plan.remove_known(lf.index, false);
}

// Every file of a partitioned layer that is on disk, for a layer the store knows nothing of. Only
// when there is an index, as it always was: tiles without one are not a partitioned layer.
void remove_partition_present(SavePlan& plan, const LayerFiles& lf) {
  if (!io::exists(plan.native(lf.index))) return;
  Vector<io::DirEntry> entries;
  if (io::list_directory(plan.native(lf.tiles), entries) == io::Status::Ok) {
    for (const io::DirEntry& e : entries) {
      if (!e.is_directory) plan.remove_listed(lf.tile(e.name), true);
    }
  }
  plan.remove_if_present(lf.untiled, false);
  plan.remove_if_present(lf.index, false);
}

// A single-file layer: its file, compared whole, and the other form's files if it had them.
void plan_single(SavePlan& plan, const Layer& layer, const LayerFiles& lf, const StoredLayer* was,
                 StoredLayer& next) {
  plan.consider(lf.single, layer.to_json_text(), false);
  if (was == nullptr) {
    remove_partition_present(plan, lf);
  } else if (was->partitioned) {
    remove_partition_known(plan, lf, *was);
  }
  next.partitioned = false;
  next.index = LayerIndex{};
}

// A partitioned layer looked at whole: every file it should have, each compared with what is there,
// and every file it had that it should not.
void plan_partitioned_whole(SavePlan& plan, const Layer& layer, const LayerFiles& lf,
                            const StoredLayer* was, StoredLayer& next,
                            const UnloadedTiles& unloaded) {
  LayerIndex index = build_layer_index(layer);
  plan.directory(lf.tiles);
  for (const TileRef& t : index.tiles)
    plan.consider(lf.tile(t.file), layer.to_json_text(t.objects), true);
  if (!index.untiled.empty()) plan.consider(lf.untiled, layer.to_json_text(index.untiled), false);
  // The tiles that were not opened: no file of theirs is looked at, and the index names each as
  // it did. From here on `index` holds them, so nothing below takes one for a tile the layer no
  // longer has.
  carry_unopened(index, unloaded);
  plan.consider(lf.index, index_text(index), false);

  if (was == nullptr) {
    // Nothing known of this layer's files: ask the disk, as every save used to. Listing the tiles
    // rather than trusting an old index is what keeps "the same content writes the same set of
    // files" true whatever was left there.
    Vector<io::DirEntry> entries;
    if (io::list_directory(plan.native(lf.tiles), entries) == io::Status::Ok) {
      for (const io::DirEntry& e : entries) {
        TileCoord tile;
        if (e.is_directory) continue;
        if (parse_tile_file_name(e.name, tile) && find_tile(index, tile) != nullptr) continue;
        plan.remove_listed(lf.tile(e.name), true);
      }
    }
    if (index.untiled.empty()) plan.remove_if_present(lf.untiled, false);
    plan.remove_if_present(lf.single, false);
  } else if (was->partitioned) {
    for (const TileRef& t : was->index.tiles) {
      if (find_tile(index, coord_of(t)) == nullptr) plan.remove_known(lf.tile(t.file), true);
    }
    if (index.untiled.empty()) plan.remove_known(lf.untiled, false);
  } else {
    plan.remove_known(lf.single, false);
  }
  next.partitioned = true;
  next.index = std::move(index);
  compact_index(next.index);
}

// A partitioned layer after commands: the records they named, the tiles each was filed in and
// belongs in now, and the index only when a record changed tiles. `known` is updated in place.
void plan_partitioned_changes(SavePlan& plan, const Layer& layer, const LayerFiles& lf,
                              StoredLayer& known, const HashSet<ObjectId>& ids,
                              const UnloadedTiles& unloaded) {
  const LayerPartition& partition = layer.partition();
  FlatSet<TileCoord> affected;
  bool untiled_affected = false;
  bool moved = false;
  // Where each id is filed and where it belongs, before the index moves: a record that stayed
  // where it was is found by one search of that list. The rest — moved, made or removed — are
  // searched for through the whole index, or, when there are enough of them that a pass over every
  // id of the index is the cheaper, looked up in a map made here and dropped with the plan.
  struct Filing {
    std::optional<Place> was;
    std::optional<Place> now;
    bool known = false;
  };
  Vector<Filing> filings;
  filings.reserve(ids.size());
  u64 unknown = 0;
  for (const ObjectId id : ids.keys()) {
    Filing f;
    if (const ObjectRecord* r = layer.find(id)) {
      Place p;
      p.tiled = tile_of(*r, partition, p.tile);
      if (!p.tiled) p.tile = TileCoord{};
      f.now = p;
      if (filed_at(known.index, id, p)) {
        f.was = p;
        f.known = true;
      }
    }
    unknown += f.known ? 0u : 1u;
    filings.push_back(f);
  }
  if (unknown != 0) {
    HashMap<ObjectId, Place> places;
    const bool mapped = unknown * (known.index.tiles.size() + u64{1}) > filed_count(known.index);
    if (mapped) fill_places(known.index, places);
    u32 k = 0;
    for (const ObjectId id : ids.keys()) {
      Filing& f = filings[k++];
      if (f.known) continue;
      if (!mapped) {
        f.was = find_filed(known.index, id);
      } else if (const Place* p = places.find_value(id)) {
        f.was = *p;
      }
    }
  }
  u32 at = 0;
  for (const ObjectId id : ids.keys()) {
    const std::optional<Place>& was = filings[at].was;
    const std::optional<Place>& now = filings[at].now;
    ++at;
    for (const std::optional<Place>* place : {&was, &now}) {
      if (!place->has_value()) continue;
      if ((*place)->tiled) {
        affected.insert((*place)->tile);
      } else {
        untiled_affected = true;
      }
    }
    if (was == now) continue;
    moved = true;
    refile(known.index, id, was, now);
  }
  if (moved) recompute_bounds(known.index);
  ENGINE_ASSERT(known.index == index_to_hold(layer, unloaded),
                "doc store: the kept index drifted from the layer's own");
  (void)unloaded;  // read by the assert alone

  for (const TileCoord tile : affected) {
    const std::string path = lf.tile(tile_file_name(tile));
    if (const TileRef* ref = find_tile(known.index, tile)) {
      plan.consider(path, layer.to_json_text(ref->objects), true);
    } else {
      plan.remove_known(path, true);  // its last record left
    }
  }
  if (untiled_affected) {
    if (known.index.untiled.empty()) {
      plan.remove_known(lf.untiled, false);
    } else {
      plan.consider(lf.untiled, layer.to_json_text(known.index.untiled), false);
    }
  }
  if (moved) plan.consider(lf.index, index_text(known.index), false);
}

// --- a layer loaded in part -----------------------------------------------------------------
//
// **No save deletes, rewrites or drops from the index a tile that was not opened** (doc.md, "A
// layer loaded in part"). Two checks hold it, on either side of the plan. `partial_save_refused`
// runs before anything is planned or changed and refuses, by name, every save that could not keep
// the promise. `unopened_at_risk` runs on the finished plan, before the log is written, and knows
// nothing of how the plan was made: it reads what the plan would write and remove and the index the
// store would hold afterwards, and fails the save if any unopened tile's file is among the first or
// its entry is not, id for id, what the load read. The first is the rule; the second is why a
// mistake in the planning above cannot cost a tile.

// True, with the reason, when `doc` cannot be saved here without risk to a tile it did not open.
// `known`: what the store knows of this directory, null when it knows nothing.
bool partial_save_refused(const Document& doc, std::string_view dir, const StoredState* known,
                          std::string* error) {
  // A layer the document no longer has, some of whose tiles the store never read: its files are
  // not this save's to remove. (`Document::remove_layer` refuses such a layer; a layer replaced
  // under another name through the mutable accessor comes here.)
  if (known != nullptr) {
    for (u32 k = 0; k < known->layers.size(); ++k) {
      const std::string& name = known->layers.key_at(k);
      const StoredLayer& was = known->layers.value_at(k);
      if (!was.partitioned || doc.find_layer(name) >= 0) continue;
      const LayerFiles lf = files_of(name);
      for (const TileRef& t : was.index.tiles) {
        if (known->files.contains(lf.tile(t.file))) continue;
        set_error(error, join(dir, lf.tile(t.file)),
                  "layer '" + name + "' is gone from the document, and this tile of it was not " +
                      "loaded: a layer is removed with every tile open");
        return true;
      }
    }
  }
  if (!doc.partly_loaded()) return false;
  for (u32 i = 0; i < doc.layer_count(); ++i) {
    const UnloadedTiles& unloaded = doc.unloaded(i);
    if (!unloaded.any()) continue;
    const Layer& layer = doc.layer(i);
    const std::string part = "layer '" + layer.name() + "' is loaded in part (" +
                             std::to_string(unloaded.tiles.size()) + " of its tiles not loaded)";
    const StoredLayer* was = known != nullptr ? known->layers.find_value(layer.name()) : nullptr;
    if (was == nullptr) {
      set_error(error, dir,
                part + ", and the store does not know this directory as the one it was loaded " +
                    "from (another directory, a save that failed, or mark_all_dirty): a " +
                    "document loaded in part is saved only where it was loaded; load it again");
      return true;
    }
    if (!was->partitioned || !layer.partitioned() || !(was->index.partition == layer.partition())) {
      set_error(
          error, dir,
          part + ", and its partition changed: a layer is repartitioned with every tile " + "open");
      return true;
    }
    const auto refused = [&](ObjectId id, const ObjectRecord* record) {
      if (const TileCoord* tile = unloaded.ids.find_value(id)) {
        set_error(error, dir,
                  "the save names what is not loaded: " +
                      Document::not_loaded_message(id, layer.name(), *tile));
        return true;
      }
      TileCoord tile;
      if (record != nullptr && tile_of(*record, layer.partition(), tile) &&
          unloaded.tiles.contains(tile)) {
        set_error(error, dir,
                  "record " + hex_of(id) + " stands in tile " + tile_name(tile) + " of layer '" +
                      layer.name() + "', which is not loaded: open the tile before a record " +
                      "moves into it");
        return true;
      }
      return false;
    };
    const LayerChanges& changes = doc.changes(i);
    if (changes.whole) {
      for (auto [id, record] : layer.records()) {
        if (refused(id, &record)) return true;
      }
    } else {
      for (const ObjectId id : changes.ids.keys()) {
        if (refused(id, layer.find(id))) return true;
      }
    }
  }
  return false;
}

// --- where a file resolves ------------------------------------------------------------------

// Native paths are UTF-8 (foundation/io), not the narrow code page a std::string means on Windows.
std::filesystem::path native_path(std::string_view s) {
  return std::filesystem::path(
      std::u8string_view(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

// **A file of the document is under its directory where it resolves, not only by its name**
// (T190 for the reads, T191 for the writes). The lexical rules (`stays_under_document`, the save
// log's `inside`) judge a path's text, so `layers/sub/base.json` passes them even when
// `layers/sub` is a symbolic link or a junction to anywhere on the machine, and both a read and a
// write followed it on Windows and on Linux alike. So a file the store reads or writes is held
// here: its directory, resolved (`weakly_canonical`: symbolic links on both platforms and
// junctions on Windows followed in the part that exists, the rest taken as named), must be the
// document's resolved directory or below it, once per directory; and the file itself, when it is
// a link, must resolve below it too. A link that stays inside the document is followed as before.
// A hard link cannot be told from a file by any path and is not judged. A write asks before it
// makes a directory, so `make_directories` never builds one through a link either.
class UnderRoot {
 public:
  explicit UnderRoot(std::string native_root) : native_root_(std::move(native_root)) {}

  // True when the native `file` leaves the root through a link. False when the root itself
  // cannot be resolved (nothing to judge against: the read or write reports what is wrong).
  bool leaves(const std::string& file) const {
    namespace fs = std::filesystem;
    if (!resolve_root()) return false;
    if (leaves_directory(std::string(io::parent_path(file)))) return true;
    std::error_code ec;
    const fs::path path = native_path(file);
    if (!fs::is_symlink(fs::symlink_status(path, ec)) || ec) return false;
    const fs::path real = fs::canonical(path, ec);
    return ec || !within(real, /*or_equal=*/false);  // a dangling link names nothing inside
  }

  // True when the native directory `dir`, as far as it exists, resolves outside the root.
  bool leaves_directory(const std::string& dir) const {
    if (!resolve_root()) return false;
    if (const bool* cached = dirs_.find_value(dir)) return !*cached;
    std::error_code ec;
    const std::filesystem::path real = std::filesystem::weakly_canonical(native_path(dir), ec);
    const bool inside = ec ? true : within(real, /*or_equal=*/true);  // unreadable: the I/O says
    dirs_.insert_or_assign(dir, inside);
    return !inside;
  }

 private:
  bool resolve_root() const {
    if (!root_resolved_) {
      root_resolved_ = true;
      std::error_code ec;
      root_ = std::filesystem::weakly_canonical(native_path(native_root_), ec);
      if (ec) root_.clear();
    }
    return !root_.empty();
  }

  // `real` is the resolved root or below it, by whole components.
  bool within(const std::filesystem::path& real, bool or_equal) const {
    auto r = root_.begin();
    auto f = real.begin();
    for (; r != root_.end(); ++r, ++f) {
      if (r->empty()) continue;  // a root's trailing separator
      if (f == real.end() || *f != *r) return false;
    }
    return or_equal || f != real.end();
  }

  std::string native_root_;
  mutable bool root_resolved_ = false;
  mutable std::filesystem::path root_;       // the document's directory, resolved; empty when not
  mutable HashMap<std::string, bool> dirs_;  // a native directory: whether it resolves inside
};

constexpr std::string_view k_leaves_by_link =
    "leaves the document's directory through a link (a symbolic link or a junction), which a "
    "document may not do";

// --- writing a file -------------------------------------------------------------------------
//
// The file system on this project's Windows machine charges by the operation and its kind, not by
// the byte (docs/subsystems/io.md, "Writing a file"): a write over a file at its own length costs
// 0.5 ms, a file removed and made again 1.2 ms, a rename over a file 3 ms, a file's length changed
// in place 4.8 ms from 16 KiB. So a save writes each file once with `io::overwrite_file` — in
// place, or made again when a file of 8 KiB or more changes length, which it knows from what it
// last wrote — and makes the save as a whole all or nothing with one log written first (below),
// instead of making each file atomic with a rename of its own.

// Half the bytes, as a process killed in the middle of the write would leave: the crash tests'
// torn write (SaveOptions::tear).
void tear(const std::string& native, std::string_view data) {
  (void)io::overwrite_file(native, data.substr(0, data.size() / 2));
}

bool ensure_directory(const std::string& native) {
  if (io::exists(native)) return true;
  return io::make_directories(native) == io::Status::Ok;
}

// --- the save log ---------------------------------------------------------------------------
//
// A save that changes anything first writes one file, `save.pending` in the document directory,
// holding every file it is about to write, whole, every file it is about to remove, and a last line
// with a hash of everything above it. Then it writes the files in place and removes the others, and
// last removes the log. A process that dies while writing the log leaves one whose last line is
// missing or wrong and has touched no file of the document: the previous state stands. One that
// dies after leaves a whole log, which says exactly what the directory is to hold: `load` reads the
// document through it, and the next save carries it out before anything else. Either way what is
// read is one state or the other, never a mixture of the two.

constexpr std::string_view k_log_header = "engine.doc.save 1\n";

// One file operation, of a plan or of a log: bytes to write over a file, or its removal.
struct FileOp {
  std::string_view path;  // under the document directory
  std::string_view text;
  bool remove = false;
  bool tile = false;
  u64 was_size = k_unknown_size;
};

std::string hex64(u64 v) {
  std::string out(16, '0');
  for (usize i = 16; i > 0; --i) {
    out[i - 1] = "0123456789abcdef"[v & 15u];
    v >>= 4;
  }
  return out;
}

std::string log_text(std::span<const FileOp> ops) {
  usize size = k_log_header.size() + 32;
  for (const FileOp& op : ops)
    size += op.path.size() + op.text.size() + 32;
  std::string out;
  out.reserve(size);
  out.append(k_log_header);
  for (const FileOp& op : ops) {
    if (op.remove) {
      out.append("remove ").append(op.path).push_back('\n');
      continue;
    }
    out.append("write ").append(op.path).push_back(' ');
    out.append(std::to_string(op.text.size())).push_back('\n');
    out.append(op.text).push_back('\n');
  }
  const u64 hash = hash_bytes(out.data(), out.size());
  out.append("end ").append(hex64(hash)).push_back('\n');
  return out;
}

// A path the log may name: relative, and staying inside the document directory.
bool inside(std::string_view path) {
  if (path.empty() || path.front() == '/' || path.find('\\') != std::string_view::npos ||
      path.find(':') != std::string_view::npos)
    return false;
  usize start = 0;
  while (start <= path.size()) {
    const usize slash = path.find('/', start);
    const std::string_view part = path.substr(
        start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
    if (part.empty() || part == "." || part == "..") return false;
    if (slash == std::string_view::npos) break;
    start = slash + 1;
  }
  return true;
}

// The operations of a whole log, as views into `text`. False for anything else — a log a process
// died writing, or one nothing of this store wrote — which means no file was touched by its save.
bool parse_log(std::string_view text, Vector<FileOp>& out) {
  out.clear();
  if (!text.starts_with(k_log_header)) return false;
  usize pos = k_log_header.size();
  for (;;) {
    const usize nl = text.find('\n', pos);
    if (nl == std::string_view::npos) return false;
    const std::string_view line = text.substr(pos, nl - pos);
    if (line.starts_with("end ")) {
      return nl + 1 == text.size() && line.substr(4) == hex64(hash_bytes(text.data(), pos));
    }
    FileOp op;
    if (line.starts_with("remove ")) {
      op.remove = true;
      op.path = line.substr(7);
      pos = nl + 1;
    } else if (line.starts_with("write ")) {
      const std::string_view rest = line.substr(6);
      const usize space = rest.rfind(' ');
      if (space == std::string_view::npos || space + 1 == rest.size()) return false;
      u64 size = 0;
      for (const char c : rest.substr(space + 1)) {
        if (c < '0' || c > '9' || size > (u64{1} << 40)) return false;
        size = size * 10 + static_cast<u64>(c - '0');
      }
      if (text.size() - (nl + 1) < size + 1 || text[nl + 1 + size] != '\n') return false;
      op.path = rest.substr(0, space);
      op.text = text.substr(nl + 1, size);
      pos = nl + 1 + size + 1;
    } else {
      return false;
    }
    if (!inside(op.path)) return false;
    out.push_back(op);
  }
}

// The operations of a plan, in the order they are carried out: the layers' files, the removals,
// and the manifest last, which is the order a reader of a directory without a log would want.
Vector<FileOp> ops_of(const SavePlan& plan) {
  Vector<FileOp> ops;
  ops.reserve(plan.writes().size() + plan.removals().size());
  const PlannedWrite* manifest = nullptr;
  for (const PlannedWrite& w : plan.writes()) {
    if (w.path == DocumentStore::k_manifest_file) {
      manifest = &w;
      continue;
    }
    ops.push_back(FileOp{w.path, w.text, false, w.tile, w.was_size});
  }
  for (const PlannedRemoval& r : plan.removals())
    ops.push_back(FileOp{r.path, {}, true, r.tile});
  if (manifest != nullptr)
    ops.push_back(FileOp{manifest->path, manifest->text, false, false, manifest->was_size});
  return ops;
}

// Where a crash test makes a save die (SaveOptions): after `stop_after` operations, the log being
// the first and its removal the last.
class Mortality {
 public:
  explicit Mortality(const SaveOptions& options)
      : stop_after_(options.stop_after), tear_(options.tear) {}
  // True when the save dies instead of carrying out the next operation.
  bool dies() noexcept {
    if (stop_after_ < 0) return false;
    if (done_ == stop_after_) return true;
    ++done_;
    return false;
  }
  bool torn() const noexcept { return tear_; }

 private:
  i32 stop_after_ = -1;
  i32 done_ = 0;
  bool tear_ = false;
};

// Carries out file operations in order; false, naming the file, at the first that fails, or where
// `death` says the process died.
bool apply_ops(const std::string& root, std::string_view dir, std::span<const FileOp> ops,
               Mortality* death, std::string* error) {
  for (const FileOp& op : ops) {
    const std::string native = join(root, op.path);
    if (death != nullptr && death->dies()) {
      if (death->torn() && !op.remove) tear(native, op.text);
      set_error(error, join(dir, op.path), "the save was stopped here (SaveOptions)");
      return false;
    }
    const io::Status s =
        op.remove ? io::remove_file(native) : io::overwrite_file(native, op.text, op.was_size);
    if (s != io::Status::Ok && !(op.remove && s == io::Status::NotFound)) {
      set_error(error, join(dir, op.path), io::status_name(s));
      return false;
    }
  }
  return true;
}

// **A save writes under the document where each file resolves** (T191, `UnderRoot`): asked of
// every file before the log names it, so a save that would write through a link — a layer the
// load never read, whose directory a document someone else made holds as a link — writes nothing
// at all, the log included. True, naming the file, when one leaves.
bool writes_leave(const UnderRoot& under, const std::string& root, std::string_view dir,
                  std::span<const FileOp> ops, std::string* error) {
  for (const FileOp& op : ops) {
    if (under.leaves(join(root, op.path))) {
      set_error(error, join(dir, op.path), k_leaves_by_link);
      return true;
    }
  }
  return false;
}

// Finishes what a save that did not finish began: carries out a whole log and removes it, or
// removes a torn one, whose save touched nothing. Only a process that is about to write the
// document does this; `load` reads through a log and never acts on it.
bool finish_pending(const std::string& root, std::string_view dir, std::string* error) {
  const std::string log_path = join(root, DocumentStore::k_save_log);
  // The log is a file of the document like any other (T190, roadmap F35): one that leaves through
  // a link is refused before it is read, or its operations would be carried out on this document
  // from a file outside it, and the link is left where it is.
  const UnderRoot under(root);
  if (under.leaves(log_path)) {
    set_error(error, join(dir, DocumentStore::k_save_log), k_leaves_by_link);
    return false;
  }
  std::string text;
  const io::Status s = io::read_file(log_path, text);
  if (s == io::Status::NotFound) return true;
  if (s != io::Status::Ok) {
    set_error(error, join(dir, DocumentStore::k_save_log), io::status_name(s));
    return false;
  }
  Vector<FileOp> ops;
  if (parse_log(text, ops) &&
      (writes_leave(under, root, dir, ops, error) || !apply_ops(root, dir, ops, nullptr, error)))
    return false;
  if (const io::Status r = io::remove_file(log_path);
      r != io::Status::Ok && r != io::Status::NotFound) {
    set_error(error, join(dir, DocumentStore::k_save_log), io::status_name(r));
    return false;
  }
  return true;
}

// The check on the finished plan (above, "a layer loaded in part"). True, naming the tile's file,
// when carrying the plan out would write or remove the file of a tile that was not opened, or
// leave the store's index without that tile's entry as the load read it.
bool unopened_at_risk(const Document& doc, const SavePlan& plan, const StoredState& next,
                      std::string_view dir, std::string* error) {
  if (!doc.partly_loaded()) return false;
  HashSet<std::string> touched;
  for (const PlannedWrite& w : plan.writes())
    touched.insert(w.path);
  for (const PlannedRemoval& r : plan.removals())
    touched.insert(r.path);
  for (u32 i = 0; i < doc.layer_count(); ++i) {
    const UnloadedTiles& unloaded = doc.unloaded(i);
    if (!unloaded.any()) continue;
    const std::string& name = doc.layer(i).name();
    const LayerFiles lf = files_of(name);
    const StoredLayer* stored = next.layers.find_value(name);
    for (auto [tile, ids] : unloaded.tiles) {
      const std::string file = tile_file_name(tile);
      const std::string path = lf.tile(file);
      const TileRef* ref =
          stored != nullptr && stored->partitioned ? find_tile(stored->index, tile) : nullptr;
      if (touched.contains(path)) {
        set_error(error, join(dir, path),
                  "the save would write or remove this tile of layer '" + name +
                      "', which was not loaded; nothing was written");
        return true;
      }
      if (ref == nullptr || ref->file != file || !(ref->objects == ids)) {
        set_error(error, join(dir, path),
                  "the save would drop or change the index's entry for this tile of layer '" +
                      name + "', which was not loaded; nothing was written");
        return true;
      }
    }
  }
  return false;
}

// --- carrying a plan out --------------------------------------------------------------------

bool carry_out(const SavePlan& plan, std::string_view dir, const SaveOptions& options,
               std::string* error, SaveReport& report) {
  const UnderRoot under(plan.root());
  for (const std::string& d : plan.directories()) {
    if (under.leaves_directory(plan.native(d))) {  // asked before it is made (T191)
      set_error(error, join(dir, d), k_leaves_by_link);
      return false;
    }
    if (!ensure_directory(plan.native(d))) {
      set_error(error, join(dir, d), "could not make the directory");
      return false;
    }
  }
  const Vector<FileOp> ops = ops_of(plan);
  if (ops.empty()) return true;

  Mortality death(options);
  const std::string log_path = plan.native(DocumentStore::k_save_log);
  if (writes_leave(under, plan.root(), dir, ops, error)) return false;
  if (under.leaves(log_path)) {
    set_error(error, join(dir, DocumentStore::k_save_log), k_leaves_by_link);
    return false;
  }
  const std::string log = log_text(ops);
  if (death.dies()) {
    if (death.torn()) tear(log_path, log);
    set_error(error, join(dir, DocumentStore::k_save_log),
              "the save was stopped here (SaveOptions)");
    return false;
  }
  if (const io::Status s = io::overwrite_file(log_path, log); s != io::Status::Ok) {
    (void)io::remove_file(log_path);  // a log that is not whole names no save; tidy it anyway
    set_error(error, join(dir, DocumentStore::k_save_log), io::status_name(s));
    return false;
  }
  if (!apply_ops(plan.root(), dir, ops, &death, error)) return false;
  if (death.dies()) {
    set_error(error, join(dir, DocumentStore::k_save_log),
              "the save was stopped here (SaveOptions)");
    return false;
  }
  if (const io::Status s = io::remove_file(log_path); s != io::Status::Ok) {
    set_error(error, join(dir, DocumentStore::k_save_log), io::status_name(s));
    return false;
  }

  for (const FileOp& op : ops) {
    if (op.remove) {
      ++report.files_removed;
      if (op.tile) ++report.tiles_removed;
      report.removed.push_back(std::string(op.path));
    } else {
      ++report.files_written;
      report.bytes_written += op.text.size();
      if (op.tile) ++report.tiles_written;
      report.written.push_back(std::string(op.path));
    }
  }
  return true;
}

// What the store now knows: the files it wrote, and not the ones it removed.
void record(const SavePlan& plan, StoredState& next) {
  for (const PlannedWrite& w : plan.writes())
    next.files.insert_or_assign(w.path, w.stored);
  for (const PlannedRemoval& r : plan.removals())
    next.files.erase(r.path);
}

// --- loading --------------------------------------------------------------------------------

// The document's files as `load` reads them: the disk, seen through the log of a save that did not
// finish when there is a whole one — what that save would have left — without writing anything, so
// that a reader never changes a directory another process may be saving into.
class DiskView {
 public:
  DiskView(const io::Vfs& vfs, std::string_view dir) : vfs_(vfs), dir_(dir) {}
  DiskView(const DiskView&) = delete;
  DiskView& operator=(const DiskView&) = delete;

  // Looks for a log. A whole one is read through from now on; a torn one is ignored, since its save
  // touched nothing. True when there is a log of either kind: the first save removes it.
  bool open_log() {
    if (vfs_.read(full(DocumentStore::k_save_log), log_) != io::Status::Ok) return false;
    Vector<FileOp> ops;
    if (!parse_log(log_, ops)) return true;
    for (const FileOp& op : ops)
      overlay_.insert_or_assign(std::string(op.path), op);
    return true;
  }

  std::string full(std::string_view path) const { return join(dir_, path); }

  io::Status read(const std::string& path, std::string& out) const {
    if (const FileOp* op = overlay_.find_value(path)) {
      if (op->remove) return io::Status::NotFound;
      out.assign(op->text);
      return io::Status::Ok;
    }
    return vfs_.read(full(path), out);
  }

  bool exists(const std::string& path) const {
    if (const FileOp* op = overlay_.find_value(path)) return !op->remove;
    return vfs_.exists(full(path));
  }

  // Every file `load` reads from the disk is held under the document where it resolves (T190,
  // `UnderRoot`). True when the file leaves; false for one the save log's text supplies.
  bool leaves_by_link(const std::string& path) const {
    if (overlay_.find_value(path) != nullptr) return false;
    std::string native;
    if (vfs_.resolve(full(path), native) != io::Status::Ok) return false;
    if (!under_) {
      std::string native_root;
      if (vfs_.resolve(dir_, native_root) != io::Status::Ok) return false;
      under_.emplace(std::move(native_root));
    }
    return under_->leaves(native);
  }

  io::Status list(const std::string& path, Vector<io::DirEntry>& out) const {
    io::Status s = vfs_.list(full(path), out);
    if (overlay_.empty()) return s;
    if (s == io::Status::NotFound) {
      out.clear();
    } else if (s != io::Status::Ok) {
      return s;
    }
    bool changed = false;
    for (u32 i = 0; i < overlay_.size(); ++i) {
      const std::string& p = overlay_.key_at(i);
      if (io::parent_path(p) != path) continue;
      const std::string_view name = io::file_name(p);
      u32 at = 0;
      while (at < out.size() && out[at].name != name)
        ++at;
      if (overlay_.value_at(i).remove) {
        if (at < out.size()) out.erase_at(at);
      } else if (at == out.size()) {
        io::DirEntry e;
        e.name = std::string(name);
        out.push_back(std::move(e));
      }
      changed = true;
    }
    if (!changed) return s;
    std::sort(out.begin(), out.end(),
              [](const io::DirEntry& a, const io::DirEntry& b) { return a.name < b.name; });
    return io::Status::Ok;
  }

 private:
  const io::Vfs& vfs_;
  std::string dir_;
  std::string log_;
  HashMap<std::string, FileOp> overlay_;  // views into log_
  mutable std::optional<UnderRoot> under_;
};

// Defined with the journal's other helpers, below.
bool parse_journal(std::string_view text, const std::string& path, Vector<Patch>& out,
                   Vector<u64>* ends, std::string* error);

// **Where a manifest may name a layer's file: under the document, by the rule alone** (T187).
// `session.open` loads any directory a client names, so a manifest is someone else's bytes, and a
// `file` of `../../x.json` read outside the document, and told the client, by "not found" against a
// parse error and the native path, whether a file existed anywhere on the machine. This is the rule
// `doc.place_asset` and `doc.put_blob` hold a client's path to (`stays_under_document`,
// domain/protocol's document_path.h, which this module cannot include; the same behaviour under the
// same name): relative, no drive or stream (`:`), no `..` component, no empty name, no control
// character, `\` a separator on every platform. A path it refuses is never handed to the file
// system, so the refusal names the layer and says nothing of the disk.
bool stays_under_document(std::string_view path) noexcept {
  if (path.empty() || path[0] == '/' || path[0] == '\\') return false;
  usize start = 0;
  for (usize i = 0; i <= path.size(); ++i) {
    const char c = i < path.size() ? path[i] : '/';
    if (static_cast<unsigned char>(c) < 0x20 || c == ':') return false;
    if (c != '/' && c != '\\') continue;
    const std::string_view name = path.substr(start, i - start);
    if (name.empty() || name == "..") return false;
    start = i + 1;
  }
  return true;
}

// **A `$parent` cycle is refused at load** (T187): the composed index, `children`, the
// materializer's parents-first walk and flecs' `ChildOf` all assume a forest, and only
// `Document::validate` (not run at load) said otherwise. Each live object is settled once, so a
// chain of n objects costs O(n); true, with an object on the cycle in `at`, when there is one.
template <class Ids, class ParentOf>
bool find_parent_cycle(const Ids& ids, ParentOf&& parent_of, ObjectId& at) {
  HashMap<ObjectId, u8> state;  // 1 on the walk being made, 2 settled
  Vector<ObjectId> walk;
  for (const ObjectId id : ids) {
    walk.clear();
    for (ObjectId cursor = id; !cursor.is_null(); cursor = parent_of(cursor)) {
      const u8* seen = state.find_value(cursor);
      if (seen != nullptr) {
        if (*seen == 1) {
          at = cursor;
          return true;
        }
        break;
      }
      state.insert_or_assign(cursor, u8{1});
      walk.push_back(cursor);
    }
    for (const ObjectId settled : walk)
      state.insert_or_assign(settled, u8{2});
  }
  return false;
}

bool find_parent_cycle(const Document& doc, ObjectId& at) {
  return find_parent_cycle(doc.objects(), [&](ObjectId id) { return doc.parent_of(id); }, at);
}

// Reads one file of the document and remembers what it held.
bool read_file(const DiskView& disk, const std::string& path, std::string& out, StoredState& known,
               LoadReport& report, std::string* error) {
  if (disk.leaves_by_link(path)) {
    set_error(error, disk.full(path), k_leaves_by_link);
    return false;
  }
  if (const io::Status s = disk.read(path, out); s != io::Status::Ok) {
    set_error(error, disk.full(path), io::status_name(s));
    return false;
  }
  known.files.insert_or_assign(path, StoredFile::of(out));
  ++report.files_read;
  report.bytes_read += out.size();
  return true;
}

// A record as a load gathers it, and the file it came from.
struct Gathered {
  ObjectRecord record;
  u32 source = 0;  // the tile's place in the index; the tile count for untiled.json
};

// Reads the file of tile `t` of a layer's index and holds it to the index: its layer, its count,
// each record the one the index lists there, in id order. The records go to `gathered` under
// `source`; whether each stands in the tile is the caller's to check once every file is read (a
// partition whose property was renamed follows the rename only if the layer's records do).
// `canonical` is cleared when the file is not the bytes a save would write.
bool read_tile(const DiskView& disk, const LayerFiles& lf, std::string_view layer_name,
               LayerRole role, const std::string& index_path, const TileRef& t, u32 source,
               StoredState& known, LoadReport& report, bool& canonical, Vector<Gathered>& gathered,
               std::string& text, std::string* error) {
  const std::string path = disk.full(lf.tile(t.file));
  LayerFile file;
  if (!read_file(disk, lf.tile(t.file), text, known, report, error) ||
      !parse_schema_text(text, path, file, error))
    return false;
  // Renamed before its tile is checked: a record's tile is read from its type's position field.
  if (std::string why; !check_record_types(file, why) || !rename_defining_records(file, why)) {
    set_error(error, path, why);
    return false;
  }
  if (file.name != layer_name) {
    set_error(error, path,
              "tile names layer '" + file.name + "', the manifest says '" +
                  std::string(layer_name) + "'");
    return false;
  }
  if (file.objects.size() != t.objects.size()) {
    set_error(error, path,
              "holds " + std::to_string(file.objects.size()) + " records, the index lists " +
                  std::to_string(t.objects.size()));
    return false;
  }
  canonical = canonical && canonical_file(file, role, text);
  for (u32 k = 0; k < file.objects.size(); ++k) {
    ObjectRecord& r = file.objects[k];
    if (!(r.id == t.objects[k])) {
      set_error(error, path, "record " + hex_of(r.id) + " is not the one the index lists there");
      return false;
    }
    if (k > 0 && !(t.objects[k - 1] < r.id)) {
      set_error(error, index_path, "records are not in id order at " + hex_of(r.id));
      return false;
    }
    r.properties.shrink_to_fit();  // as Layer::from_file
    gathered.push_back(Gathered{std::move(r), source});
  }
  ++report.tiles_read;
  report.records_read += t.objects.size();
  return true;
}

// Whether `records` settle that the layer's partition names a field by its current name: no type of
// this build was ever given another name for it, or a definition here still holds it (the test
// `follow_partition_rename` calls kept). False when nothing here says, as when no tile was opened.
bool partition_name_settled(const LayerPartition& partition,
                            std::span<const ObjectRecord* const> records) {
  const schema::Registry& registry = schema::Registry::global();
  const std::string& property = partition.property;
  if (property.empty() || !registry.is_former_field_name(property)) return true;
  for (const ObjectRecord* record : records) {
    if (record->type.empty()) continue;  // an override says nothing of its type
    const schema::TypeInfo* info = registry.find(record->type);
    const bool known = info != nullptr && info->kind == schema::Kind::Struct;
    if (known ? info->find_field(property) != nullptr
              : record->properties.find_value(property) != nullptr)
      return true;
  }
  return false;
}

// `canonical`: whether every file of the layer is the bytes a save would write for it (D40).
// `wanted`: the tiles to open, null for every tile. A tile of the index that is not wanted is left
// on disk and listed in `unloaded` with its ids (doc.md, "A layer loaded in part").
bool load_partitioned(const DiskView& disk, const LayerRef& ref, Layer& out, StoredState& known,
                      bool& canonical, const Vector<TileCoord>* wanted, UnloadedTiles& unloaded,
                      LoadReport& report, std::string* error) {
  const LayerFiles lf = files_of(ref.name);
  const std::string index_path = disk.full(lf.index);
  const std::string untiled_path = disk.full(lf.untiled);
  std::string text;
  LayerIndex index;
  if (!read_file(disk, lf.index, text, known, report, error) ||
      !parse_schema_text(text, index_path, index, error))
    return false;
  // And the index is the one this load rebuilds from the layer once its records are in, below.
  canonical = schema::canonical_json_equals(index, text, "\n");
  if (index.name != ref.name) {
    set_error(error, index_path,
              "index names layer '" + index.name + "', the manifest says '" + ref.name + "'");
    return false;
  }
  if (!(index.partition.tile_size > 0)) {
    set_error(error, index_path, "partition tile_size must be greater than zero");
    return false;
  }
  if (ref.partition.has_value() && !(*ref.partition == index.partition)) {
    set_error(error, index_path, "the index's partition differs from the manifest's");
    return false;
  }

  out = Layer(ref.name, ref.role);
  out.set_partition(index.partition);
  // Every record of every tile, then the untiled ones, gathered and put into the layer once, in id
  // order. Set one at a time in tile order, each record landed in the middle of the layer's sorted
  // map and moved everything after it: quadratic, 45 s for the 130,500 records of the npc
  // capability's 10^5-resident world (docs/experiments/e38-scheduled-npcs.md). A record in two
  // files is found as two equal ids side by side once sorted, and reported at the later file.
  Vector<Gathered> gathered;
  const auto commit = [&]() -> bool {
    Vector<u32> order;
    order.reserve(gathered.size());
    for (u32 k = 0; k < gathered.size(); ++k)
      order.push_back(k);
    std::sort(order.begin(), order.end(), [&](u32 a, u32 b) {
      const ObjectId& x = gathered[a].record.id;
      const ObjectId& y = gathered[b].record.id;
      return x < y || (x == y && gathered[a].source < gathered[b].source);
    });
    for (u32 k = 1; k < order.size(); ++k) {
      const Gathered& g = gathered[order[k]];
      if (!(gathered[order[k - 1]].record.id == g.record.id)) continue;
      const bool untiled = g.source >= index.tiles.size();
      set_error(error, untiled ? untiled_path : disk.full(lf.tile(index.tiles[g.source].file)),
                "record " + hex_of(g.record.id) +
                    (untiled ? " is already in a tile" : " is already in another tile"));
      return false;
    }
    out.reserve(gathered.size());
    for (const u32 k : order)
      out.set(std::move(gathered[k].record));
    return true;
  };
  FlatSet<std::string_view> listed;
  for (u32 i = 0; i < index.tiles.size(); ++i) {
    const TileRef& t = index.tiles[i];
    const TileCoord tile{t.x, t.y};
    if (i > 0 && !(TileCoord{index.tiles[i - 1].x, index.tiles[i - 1].y} < tile)) {
      set_error(error, index_path, "tiles are not in (x, y) order at " + tile_file_name(tile));
      return false;
    }
    if (t.file != tile_file_name(tile)) {
      set_error(error, index_path,
                "tile " + tile_file_name(tile) + " is listed as '" + t.file + "'");
      return false;
    }
    listed.insert(std::string_view(t.file));

    if (wanted != nullptr && !std::binary_search(wanted->begin(), wanted->end(), tile)) {
      // Left on disk. What the index alone says of it is checked now; what its file holds, when
      // the tile is read (`DocumentStore::load_tiles`).
      for (u32 k = 0; k < t.objects.size(); ++k) {
        if (k > 0 && !(t.objects[k - 1] < t.objects[k])) {
          set_error(error, index_path, "records are not in id order at " + hex_of(t.objects[k]));
          return false;
        }
        if (const TileCoord* other = unloaded.ids.find_value(t.objects[k])) {
          set_error(error, index_path,
                    "record " + hex_of(t.objects[k]) + " is listed in two tiles, " +
                        tile_name(*other) + " and " + tile_name(tile));
          return false;
        }
        unloaded.ids.insert_or_assign(t.objects[k], tile);
      }
      unloaded.tiles.insert_or_assign(tile, t.objects);
      ++report.tiles_not_loaded;
      report.records_not_loaded += t.objects.size();
      continue;
    }
    if (!read_tile(disk, lf, ref.name, ref.role, index_path, t, i, known, report, canonical,
                   gathered, text, error))
      return false;
  }

  Vector<io::DirEntry> entries;
  if (disk.list(lf.tiles, entries) == io::Status::Ok) {
    for (const io::DirEntry& e : entries) {
      if (e.is_directory || listed.contains(std::string_view(e.name))) continue;
      set_error(error, disk.full(lf.tile(e.name)), "a tile file the index does not list");
      return false;
    }
  }
  if (unloaded.any()) {
    // A tile left on disk is not read, so a file the index lists and the directory lacks would be
    // found only when the tile is opened: asked of the listing just made instead, at no file's
    // cost, in the index's order whatever order the directory gave.
    FlatSet<std::string_view> present;
    for (const io::DirEntry& e : entries) {
      if (!e.is_directory) present.insert(std::string_view(e.name));
    }
    for (const TileRef& t : index.tiles) {
      if (!unloaded.tiles.contains(coord_of(t)) || present.contains(std::string_view(t.file)))
        continue;
      set_error(error, disk.full(lf.tile(t.file)),
                "the index lists this tile and its file is not there");
      return false;
    }
  }

  StoredLayer& stored = known.layers[ref.name];
  stored.partitioned = true;
  if (index.untiled.empty()) {
    if (disk.exists(lf.untiled)) {
      set_error(error, untiled_path, "present although the index lists no untiled records");
      return false;
    }
  } else {
    LayerFile untiled;
    if (!read_file(disk, lf.untiled, text, known, report, error) ||
        !parse_schema_text(text, untiled_path, untiled, error))
      return false;
    if (std::string why;
        !check_record_types(untiled, why) || !rename_defining_records(untiled, why)) {
      set_error(error, untiled_path, why);
      return false;
    }
    if (untiled.objects.size() != index.untiled.size()) {
      set_error(error, untiled_path,
                "holds " + std::to_string(untiled.objects.size()) + " records, the index lists " +
                    std::to_string(index.untiled.size()));
      return false;
    }
    canonical = canonical && canonical_file(untiled, ref.role, text);
    for (u32 k = 0; k < untiled.objects.size(); ++k) {
      ObjectRecord& r = untiled.objects[k];
      if (!(r.id == index.untiled[k])) {
        set_error(error, untiled_path,
                  "record " + hex_of(r.id) + " is not the one the index lists");
        return false;
      }
      r.properties.shrink_to_fit();  // as Layer::from_file
      gathered.push_back(Gathered{std::move(r), index.tiles.size()});
    }
    report.records_read += untiled.objects.size();
  }
  // An id the index files twice, once in a tile that was not opened: found here, from the index
  // alone. (Twice among the files read is found below, as it always was.)
  if (unloaded.any()) {
    for (const Gathered& g : gathered) {
      const TileCoord* other = unloaded.ids.find_value(g.record.id);
      if (other == nullptr) continue;
      const bool untiled = g.source >= index.tiles.size();
      set_error(
          error, index_path,
          "record " + hex_of(g.record.id) +
              (untiled ? " is listed as untiled and in tile " + tile_name(*other)
                       : " is listed in two tiles, " + tile_name(coord_of(index.tiles[g.source])) +
                             " and " + tile_name(*other)));
      return false;
    }
  }

  // **A partition whose property was renamed** (`@alias`; doc.md, "A renamed type or field"): the
  // layer is tiled by the field's current name when its definitions, renamed as their files were
  // read, say so, and refused by name when they disagree. Overrides are renamed once the stack is
  // whole, so until then one may still carry the former name (`tile_of_read`).
  std::string former;
  {
    Vector<const ObjectRecord*> records;
    records.reserve(gathered.size());
    for (const Gathered& g : gathered)
      records.push_back(&g.record);
    std::string why;
    if (!follow_partition_rename(index.partition, records, former, why)) {
      set_error(error, index_path, why);
      return false;
    }
    if (!former.empty() && unloaded.any()) {
      // The index and every unopened tile's records still name the former field: following the
      // rename here would write an index the tiles left on disk do not agree with.
      set_error(error, index_path,
                "the layer is tiled by '" + former +
                    "', a field's former name: open the layer whole and save it, which writes " +
                    "the current name, before opening it in part");
      return false;
    }
    if (unloaded.any() && !partition_name_settled(index.partition, records)) {
      // Nothing opened says whether this layer's types renamed the field. Were it opened, a record
      // made in the field's new name would be filed as untiled under the old one, and the next load
      // of the layer, which follows the rename, would refuse it there: no load would accept it.
      set_error(error, index_path,
                "the layer is tiled by '" + index.partition.property +
                    "', a former name of some type's field, and no record opened says whether this "
                    "layer's was renamed: open the layer whole, or with a tile whose records do");
      return false;
    }
    if (!former.empty()) out.set_partition(index.partition);
  }
  // A partition followed through a rename leaves the index on disk naming the former field, which
  // the next save rewrites (D40's canonical form; `index` is renamed in place above, so the check
  // after the commit below would not see it).
  if (!former.empty()) canonical = false;
  // Every record stands where its file says.
  for (const Gathered& g : gathered) {
    TileCoord actual;
    const bool tiled = tile_of_read(g.record, index.partition, former, actual);
    if (g.source < index.tiles.size()) {
      const TileRef& t = index.tiles[g.source];
      if (!tiled || !(actual == TileCoord{t.x, t.y})) {
        set_error(error, disk.full(lf.tile(t.file)),
                  "record " + hex_of(g.record.id) + " does not fall in this tile");
        return false;
      }
    } else if (tiled) {
      set_error(error, untiled_path,
                "record " + hex_of(g.record.id) + " has a position and belongs in " +
                    tile_file_name(actual));
      return false;
    }
  }
  if (!commit()) return false;
  canonical = canonical && index_to_hold(out, unloaded) == index;
  stored.index = std::move(index);
  compact_index(stored.index);
  return true;
}

}  // namespace

std::string DocumentStore::path_of(std::string_view dir, std::string_view file) {
  std::string p(dir);
  if (!p.empty() && p.back() != '/' && p.back() != '\\') p.push_back('/');
  p.append(file);
  return p;
}

std::string DocumentStore::layer_dir_name(std::string_view layer_name) {
  std::string name;
  name.reserve(layer_name.size());
  for (const char c : layer_name) {
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '.' || c == '-';
    name.push_back(ok ? c : '_');
  }
  if (name.empty()) name = "layer";
  return name;
}

std::string DocumentStore::layer_file_name(std::string_view layer_name) {
  std::string name = layer_dir_name(layer_name);
  name.append(".json");
  return name;
}

bool DocumentStore::exists(const io::Vfs& vfs, std::string_view dir) {
  // A save log alone is a document too: the very first save of one that died after writing it.
  return vfs.exists(path_of(dir, k_manifest_file)) || vfs.exists(path_of(dir, k_save_log));
}

bool DocumentStore::create(const io::Vfs& vfs, std::string_view dir, std::string_view name,
                           Document& out, DocumentManifest& manifest, std::string* error) {
  if (exists(vfs, dir)) {
    set_error(error, dir, "a document already exists here");
    return false;
  }
  out = Document{};
  out.add_layer(std::string(k_default_layer), LayerRole::Base);
  out.set_edit_layer(0);
  manifest = DocumentManifest{};
  manifest.name = std::string(name);
  manifest.undo_position = 0;
  if (!write_journal(vfs, dir, {}, error)) return false;
  if (!save(vfs, dir, out, manifest, error)) return false;
  out.stored_->journal_known = true;  // empty, as write_journal left it
  return true;
}

bool DocumentStore::save(const io::Vfs& vfs, std::string_view dir, Document& doc,
                         DocumentManifest& manifest, std::string* error, SaveReport* report,
                         const SaveOptions& options) {
  ENGINE_PROFILE_ZONE_NAMED("doc.store.save");
  SaveReport discarded;
  SaveReport& stats = report != nullptr ? *report : discarded;
  stats = SaveReport{};

  std::string root;
  if (const io::Status s = vfs.resolve(dir, root, /*for_write=*/true); s != io::Status::Ok) {
    set_error(error, dir, io::status_name(s));
    return false;
  }
  // What the store knows of this directory: everything, when this document was loaded from it or
  // saved to it last and nothing has said otherwise; nothing, and every file is written, when it
  // is new, was saved somewhere else, or was marked all dirty.
  const bool known = doc.stored_ != nullptr && doc.stored_->root == root;
  // A layer loaded in part: every save that could cost a tile it did not open is refused here, by
  // name, before a pending log is carried out, the manifest refreshed or anything planned.
  if (partial_save_refused(doc, dir, known ? doc.stored_.get() : nullptr, error)) return false;
  // A save that did not finish is finished before this one starts: the one `load` read through,
  // or, when nothing is known, one that may be there.
  if (!known || doc.stored_->log_pending) {
    if (!finish_pending(root, dir, error)) return false;
    if (known) doc.stored_->log_pending = false;
  }
  std::unique_ptr<StoredState> fresh;
  if (!known) {
    fresh = std::make_unique<StoredState>();
    fresh->root = root;
  }
  StoredState& next = known ? *doc.stored_ : *fresh;
  SavePlan plan(root, next, !known);

  const Document& document = doc;  // the const accessor: reading a layer is not an edit
  if (!known && !ensure_directory(join(root, k_layers_dir))) {
    set_error(error, join(dir, k_layers_dir), "could not make the directory");
    return false;
  }

  const Vector<LayerRef> previous = manifest.layers;
  manifest.layers.clear();
  for (u32 i = 0; i < document.layer_count(); ++i) {
    const Layer& layer = document.layer(i);
    const LayerChanges& changes = document.changes(i);
    const LayerFiles lf = files_of(layer.name());
    LayerRef ref;
    ref.name = layer.name();
    ref.role = layer.role();

    StoredLayer* was = next.layers.find_value(layer.name());
    const bool same_form = was != nullptr && was->partitioned == layer.partitioned() &&
                           (!layer.partitioned() || was->index.partition == layer.partition());
    if (layer.partitioned()) {
      ref.file = layer_dir_name(layer.name()) + "/" + std::string(k_index_file);
      ref.partition = layer.partition();
      if (!same_form || changes.whole) {
        StoredLayer rebuilt;
        plan_partitioned_whole(plan, layer, lf, was, rebuilt, document.unloaded(i));
        next.layers.insert_or_assign(layer.name(), std::move(rebuilt));
      } else if (!changes.ids.empty()) {
        plan_partitioned_changes(plan, layer, lf, *was, changes.ids, document.unloaded(i));
      }
      stats.tiles_total += next.layers.find_value(layer.name())->index.tiles.size();
    } else {
      ref.file = layer_file_name(layer.name());
      if (!same_form || changes.any()) {
        StoredLayer single;
        plan_single(plan, layer, lf, was, single);
        next.layers.insert_or_assign(layer.name(), std::move(single));
      }
    }
    manifest.layers.push_back(std::move(ref));
  }

  // Files of layers the document no longer has: the ones the store knows, or, when it knows
  // nothing, whatever the manifest it was handed named.
  Vector<std::string> gone;
  for (const std::string& name : next.layers.keys()) {
    if (document.find_layer(name) < 0) gone.push_back(name);
  }
  for (const std::string& name : gone) {
    const StoredLayer& was = *next.layers.find_value(name);
    const LayerFiles lf = files_of(name);
    if (was.partitioned) {
      remove_partition_known(plan, lf, was);
    } else {
      plan.remove_known(lf.single, false);
    }
    next.layers.erase(name);
  }
  if (!known) {
    for (const LayerRef& ref : previous) {
      if (document.find_layer(ref.name) >= 0) continue;
      const LayerFiles lf = files_of(ref.name);
      remove_partition_present(plan, lf);
      plan.remove_if_present(lf.single, false);
    }
  }

  manifest.edit_layer =
      document.layer_count() > 0 ? document.layer(document.edit_layer()).name() : "";
  plan.consider(std::string(k_manifest_file), manifest_text(manifest), false);
  stats.files_serialized = plan.serialized_files();
  stats.bytes_serialized = plan.serialized_bytes();

  // The plan as made, read once more for the tiles that were not opened (above, "a layer loaded in
  // part"). Planning changed what the store knows in place, so a plan refused here leaves it
  // knowing nothing, as a save that failed does.
  if (unopened_at_risk(document, plan, next, dir, error)) {
    doc.stored_.reset();
    return false;
  }
  if (!carry_out(plan, dir, options, error, stats)) {
    // The disk holds the old state and perhaps a log of this one: the next save knows nothing,
    // finishes the log if it is whole, and looks at everything.
    doc.stored_.reset();
    return false;
  }
  record(plan, next);
  if (!known) doc.stored_ = std::move(fresh);
  doc.clear_dirty();
  return true;
}

bool DocumentStore::repartition(const io::Vfs& vfs, std::string_view dir, Document& doc,
                                DocumentManifest& manifest, u32 layer_index,
                                const LayerPartition& partition, std::string* error,
                                SaveReport* report) {
  if (layer_index >= doc.layer_count()) {
    set_error(error, dir, "no layer " + std::to_string(layer_index));
    return false;
  }
  if (const UnloadedTiles& unloaded = doc.unloaded(layer_index); unloaded.any()) {
    // Every record is filed again under the new form, which the tiles left on disk cannot be
    // without being read. Refused before the document is touched.
    set_error(error, dir,
              "layer '" + std::as_const(doc).layer(layer_index).name() + "' is loaded in part (" +
                  std::to_string(unloaded.tiles.size()) +
                  " of its tiles not loaded): a layer is repartitioned with every tile open");
    return false;
  }
  // Anything without a positive tile size is "one file", spelled one way.
  doc.set_layer_partition(layer_index, partition.tile_size > 0 ? partition : LayerPartition{});
  return save(vfs, dir, doc, manifest, error, report);
}

bool DocumentStore::load(const io::Vfs& vfs, std::string_view dir, Document& out,
                         DocumentManifest& manifest, std::string* error) {
  return load(vfs, dir, out, manifest, LoadOptions{}, error, nullptr);
}

bool DocumentStore::load(const io::Vfs& vfs, std::string_view dir, Document& out,
                         DocumentManifest& manifest, const LoadOptions& options, std::string* error,
                         LoadReport* report) {
  ENGINE_PROFILE_ZONE_NAMED("doc.store.load");
  LoadReport discarded;
  LoadReport& stats = report != nullptr ? *report : discarded;
  stats = LoadReport{};
  auto known = std::make_unique<StoredState>();
  (void)vfs.resolve(dir, known->root);
  DiskView disk(vfs, dir);
  // A whole save log means a save stopped after it had begun changing files: what is read is what
  // it would have left, and the first save of this document finishes it on disk (or removes a torn
  // one, whose save touched nothing). The log is held under the document like every file `load`
  // reads (T190, roadmap F35): read through a link out of it, a file anywhere would say what every
  // other file of the document holds. Asked before the log is open, so it is the disk that answers.
  if (disk.leaves_by_link(std::string(k_save_log))) {
    set_error(error, path_of(dir, k_save_log), k_leaves_by_link);
    return false;
  }
  known->log_pending = disk.open_log();
  const std::string manifest_path = path_of(dir, k_manifest_file);
  std::string text;
  if (!read_file(disk, std::string(k_manifest_file), text, *known, stats, error) ||
      !parse_schema_text(text, manifest_path, manifest, error))
    return false;

  // The tiles asked for, per layer (`LoadOptions`): each list sorted, and each name held to the
  // manifest, so a misspelt layer is a refusal and not a whole load of it.
  Vector<Vector<TileCoord>> wanted;
  wanted.resize(options.layers.size());
  for (u32 k = 0; k < options.layers.size(); ++k) {
    const LayerTiles& asked = options.layers[k];
    for (u32 j = 0; j < k; ++j) {
      if (options.layers[j].layer != asked.layer) continue;
      set_error(error, dir, "the load's options name layer '" + asked.layer + "' twice");
      return false;
    }
    const LayerRef* ref = nullptr;
    for (const LayerRef& r : manifest.layers) {
      if (r.name == asked.layer) ref = &r;
    }
    if (ref == nullptr) {
      set_error(
          error, manifest_path,
          "the load's options name layer '" + asked.layer + "', which the document does not have");
      return false;
    }
    if (!ref->partition.has_value() || !(ref->partition->tile_size > 0)) {
      set_error(error, manifest_path,
                "the load's options name tiles of layer '" + asked.layer +
                    "', which has no partition: a single-file layer loads whole");
      return false;
    }
    wanted[k] = asked.tiles;
    std::sort(wanted[k].begin(), wanted[k].end());
  }

  Document doc;
  Vector<UnloadedTiles> unloaded;
  // Per layer, whether its files are the bytes a save would write for it, learnt as they are read.
  Vector<u8> canonical;
  for (const LayerRef& ref : manifest.layers) {
    Layer layer(ref.name, ref.role);
    bool layer_canonical = false;
    UnloadedTiles layer_unloaded;
    if (ref.partition.has_value() && ref.partition->tile_size > 0) {
      const Vector<TileCoord>* tiles = nullptr;
      for (u32 k = 0; k < options.layers.size(); ++k) {
        if (options.layers[k].layer == ref.name) tiles = &wanted[k];
      }
      if (!load_partitioned(disk, ref, layer, *known, layer_canonical, tiles, layer_unloaded, stats,
                            error))
        return false;
    } else {
      if (!stays_under_document(ref.file)) {
        set_error(error, manifest_path,
                  "layer '" + ref.name +
                      "' names a file outside the document's layers directory, which a document "
                      "may not name");
        return false;
      }
      std::string file(ref.file);
      for (char& c : file)
        if (c == '\\') c = '/';
      const std::string rel = join(k_layers_dir, file);
      std::string layer_text;
      if (!read_file(disk, rel, layer_text, *known, stats, error)) return false;
      schema::ReadContext layer_ctx;
      LayerFile read;
      if (!read_layer_text(layer_text, read, layer_ctx, layer_canonical)) {
        set_error(error, join(dir, rel), layer_ctx);
        return false;
      }
      // A save writes the layer where its name puts it, which a manifest may not have named.
      layer_canonical = layer_canonical && rel == files_of(read.name).single;
      stats.records_read += read.objects.size();
      layer = Layer::from_file(std::move(read));
      StoredLayer& stored = known->layers[ref.name];
      stored.partitioned = false;
    }
    doc.add_layer(std::move(layer));
    canonical.push_back(layer_canonical ? 1 : 0);
    unloaded.push_back(std::move(layer_unloaded));
  }
  // What was left on disk, told to the document once its stack is whole: from here every query
  // answers "not loaded" for those ids, and every write that names one is refused.
  for (u32 i = 0; i < unloaded.size(); ++i) {
    if (unloaded[i].any()) doc.set_unloaded(i, std::move(unloaded[i]));
  }
  if (doc.layer_count() == 0) {
    set_error(error, manifest_path, "document has no layers");
    return false;
  }
  if (ObjectId at; find_parent_cycle(doc, at)) {
    set_error(error, manifest_path,
              "the layers' parents form a cycle through object " + hex_of(at) +
                  "; a document's parents are a forest");
    return false;
  }
  const i32 edit = doc.find_layer(manifest.edit_layer);
  doc.set_edit_layer(edit >= 0 ? static_cast<u32>(edit) : doc.layer_count() - 1);

  // **Former names** (doc.md, "A renamed type or field"): definitions were renamed as their files
  // were read; an override's type is the composed one, so its properties are renamed now that the
  // whole stack is here. A layer that changed is not what its files say, so the canonical check
  // below has the next save write it in the new names. An override no layer defines keeps its
  // names, and the document says which (`Document::kept_names`).
  {
    u32 renamed = 0;
    std::string why;
    if (!doc.rename_override_records(renamed, doc.kept_names_, why)) {
      set_error(error, dir, why);
      return false;
    }
  }

  // The journal, and where each of its lines ends: what lets the next append cut a dropped redo
  // tail, or a line an append died in, off in place.
  Vector<Patch> journal;
  {
    const std::string journal_path = path_of(dir, k_journal_file);
    // The journal is appended in place after a load (`append_journal`), which follows a link: one
    // that leaves the document is refused here, before either read or append (T191).
    if (disk.leaves_by_link(std::string(k_journal_file))) {
      set_error(error, journal_path, k_leaves_by_link);
      return false;
    }
    std::string journal_text;
    const io::Status s = vfs.read(journal_path, journal_text);
    if (s != io::Status::Ok && s != io::Status::NotFound) {
      set_error(error, journal_path, io::status_name(s));
      return false;
    }
    if (!parse_journal(journal_text, journal_path, journal, &known->journal_ends, error))
      return false;
    if (s == io::Status::Ok) {
      ++stats.files_read;
      stats.bytes_read += journal_text.size();
    }
    known->journal_known = true;
    known->journal_size = journal_text.size();
  }
  if (manifest.undo_position > journal.size()) manifest.undo_position = journal.size();
  doc.set_journal(std::move(journal));

  // What is in memory is what is on disk — except a layer whose files are not in the canonical
  // form, which the next save writes as it would have written them itself. That was learnt as each
  // file was read, by comparing the text with what a save would write from it (D40); a layer one of
  // whose overrides was renamed above is not what its files say either.
  for (u32 i = 0; i < doc.layer_count(); ++i) {
    if (!doc.changes(i).ids.empty()) canonical[i] = 0;
  }
  doc.clear_dirty();
  for (u32 i = 0; i < doc.layer_count(); ++i) {
    if (canonical[i] == 0) doc.changes_[i].whole = true;
  }
  doc.stored_ = std::move(known);
  out = std::move(doc);
  return true;
}

bool DocumentStore::load_tiles(const io::Vfs& vfs, std::string_view dir, Document& doc,
                               std::string_view layer_name, std::span<const TileCoord> tiles,
                               std::string* error, LoadReport* report) {
  ENGINE_PROFILE_ZONE_NAMED("doc.store.load_tiles");
  LoadReport discarded;
  LoadReport& stats = report != nullptr ? *report : discarded;
  stats = LoadReport{};
  const Document& read = doc;  // the const accessors: reading a layer is not an edit
  const i32 found = read.find_layer(layer_name);
  if (found < 0) {
    set_error(error, dir, "the document has no layer '" + std::string(layer_name) + "'");
    return false;
  }
  const u32 li = static_cast<u32>(found);
  const Layer& layer = read.layer(li);
  const auto count_left = [&]() {
    for (auto [tile, ids] : read.unloaded(li).tiles) {
      ++stats.tiles_not_loaded;
      stats.records_not_loaded += ids.size();
    }
  };
  // The tiles asked for that are still on disk, in (x, y) order, each once. One already open, or
  // one the index does not list, is nothing to do.
  Vector<TileCoord> open;
  for (const TileCoord tile : tiles) {
    if (read.unloaded(li).tiles.contains(tile)) open.push_back(tile);
  }
  std::sort(open.begin(), open.end());
  open.erase(std::unique(open.begin(), open.end()), open.end());
  if (open.empty()) {
    count_left();
    return true;
  }

  std::string root;
  (void)vfs.resolve(dir, root);
  StoredState* known =
      doc.stored_ != nullptr && doc.stored_->root == root ? doc.stored_.get() : nullptr;
  const StoredLayer* stored = known != nullptr ? known->layers.find_value(layer.name()) : nullptr;
  if (stored == nullptr || !stored->partitioned ||
      !(stored->index.partition == layer.partition())) {
    set_error(error, dir,
              "layer '" + layer.name() +
                  "' is loaded in part, and the store does not know this directory as the one " +
                  "it was loaded from, or the layer's partition changed: load the document again");
    return false;
  }

  DiskView disk(vfs, dir);
  // The save log the load read the document through, when there was one: the tiles are read
  // through it too, or they would be another state's.
  if (known->log_pending) {
    if (disk.leaves_by_link(std::string(k_save_log))) {
      set_error(error, path_of(dir, k_save_log), k_leaves_by_link);
      return false;
    }
    (void)disk.open_log();
  }
  const LayerFiles lf = files_of(layer.name());
  const std::string index_path = disk.full(lf.index);

  // Every file read and checked before a record arrives: all or nothing.
  StoredState scratch;  // the files read, kept by the store only once every check has passed
  Vector<Gathered> gathered;
  Vector<u8> tile_canonical;
  bool listed_empty = false;  // a tile the index lists with no records, which no save writes
  std::string text;
  for (u32 k = 0; k < open.size(); ++k) {
    const TileRef* ref = find_tile(stored->index, open[k]);
    const Vector<ObjectId>* listed = read.unloaded(li).tiles.find_value(open[k]);
    if (ref == nullptr || !(ref->objects == *listed)) {
      set_error(error, index_path,
                "the store's index no longer lists tile " + tile_name(open[k]) +
                    " as the load read it: load the document again");
      return false;
    }
    bool canonical = true;
    if (!read_tile(disk, lf, layer.name(), layer.role(), index_path, *ref, k, scratch, stats,
                   canonical, gathered, text, error))
      return false;
    tile_canonical.push_back(canonical ? 1 : 0);
    listed_empty = listed_empty || ref->objects.empty();
  }
  {
    // The partition is the one the layer was opened under; records that would have it follow a
    // renamed field say so here, where a whole load would have followed.
    LayerPartition partition = layer.partition();
    Vector<const ObjectRecord*> records;
    records.reserve(gathered.size());
    for (const Gathered& g : gathered)
      records.push_back(&g.record);
    std::string former;
    std::string why;
    if (!follow_partition_rename(partition, records, former, why)) {
      set_error(error, index_path, why);
      return false;
    }
    if (!former.empty()) {
      set_error(error, index_path,
                "the layer is tiled by '" + former +
                    "', a field's former name: open the layer whole and save it, which writes " +
                    "the current name, before opening it in part");
      return false;
    }
  }
  std::sort(gathered.begin(), gathered.end(),
            [](const Gathered& a, const Gathered& b) { return a.record.id < b.record.id; });
  for (u32 k = 0; k < gathered.size(); ++k) {
    const Gathered& g = gathered[k];
    const std::string path = disk.full(lf.tile(tile_file_name(open[g.source])));
    TileCoord actual;
    if (!tile_of(g.record, layer.partition(), actual) || !(actual == open[g.source])) {
      set_error(error, path, "record " + hex_of(g.record.id) + " does not fall in this tile");
      return false;
    }
    if (k > 0 && gathered[k - 1].record.id == g.record.id) {
      set_error(error, path, "record " + hex_of(g.record.id) + " is already in another tile");
      return false;
    }
    if (layer.find(g.record.id) != nullptr) {
      set_error(
          error, path,
          "record " + hex_of(g.record.id) + " is already held by layer '" + layer.name() + "'");
      return false;
    }
  }
  Vector<ObjectRecord> records;
  records.reserve(gathered.size());
  Vector<u32> sources;
  sources.reserve(gathered.size());
  for (Gathered& g : gathered) {
    sources.push_back(g.source);
    records.push_back(std::move(g.record));
  }
  const auto arriving = [&](ObjectId id) -> ObjectRecord* {
    const auto at =
        std::lower_bound(records.begin(), records.end(), id,
                         [](const ObjectRecord& r, const ObjectId& want) { return r.id < want; });
    return at != records.end() && at->id == id ? &*at : nullptr;
  };

  // **A `$parent` cycle is refused here as a load refuses it**, before a record arrives: a cycle
  // that closes now passes through a record that arrives now, so the walks start from those, each
  // id's parent the one the stack composes once they are in. (Stricter than a whole load in one
  // corner: that one walks from live objects, this one from every arriving record.)
  {
    Vector<ObjectId> starts;
    starts.reserve(records.size());
    for (const ObjectRecord& r : records)
      starts.push_back(r.id);
    const auto parent_after = [&](ObjectId id) -> ObjectId {
      const ObjectRecord* fresh = arriving(id);
      if (fresh == nullptr) return read.parent_of(id);
      ObjectId parent;
      for (u32 l = 0; l < read.layer_count(); ++l) {
        const ObjectRecord* r = l == li ? fresh : read.layer(l).find(id);
        if (r != nullptr && r->parent.has_value()) parent = *r->parent;
      }
      return parent;
    };
    if (ObjectId at; find_parent_cycle(starts, parent_after, at)) {
      set_error(error, index_path,
                "the layers' parents form a cycle through object " + hex_of(at) +
                    "; a document's parents are a forest");
      return false;
    }
  }

  // **Former names** (doc.md, "A renamed type or field"): an override is renamed by its composed
  // type, which for an object whose definition was in an unopened tile is only known now. Each
  // such override — in this layer's arriving records and in the other layers' held ones — is
  // renamed as a whole load would have renamed it, on a copy until every check has passed.
  struct Renamed {
    u32 layer = 0;
    ObjectRecord record;
  };
  Vector<Renamed> renamed_held;
  Vector<ObjectId> renamed_arriving;
  Vector<ObjectId> defined_now;
  Vector<Document::KeptName> kept_new;
  if (schema::Registry::global().has_field_aliases()) {
    for (ObjectRecord& fresh : records) {
      std::string_view type;
      for (u32 l = 0; l < read.layer_count(); ++l) {
        const ObjectRecord* r = l == li ? &fresh : read.layer(l).find(fresh.id);
        if (r != nullptr && !r->type.empty()) type = r->type;
      }
      if (!type.empty()) defined_now.push_back(fresh.id);
      for (u32 l = 0; l < read.layer_count(); ++l) {
        const ObjectRecord* r = l == li ? &fresh : read.layer(l).find(fresh.id);
        if (r == nullptr || !r->type.empty()) continue;
        std::string why;
        u32 n = 0;
        if (l == li) {
          if (!read.rename_override(l, fresh, type, n, kept_new, why)) {
            set_error(error, dir, why);
            return false;
          }
          if (n != 0) renamed_arriving.push_back(fresh.id);
          continue;
        }
        if (type.empty()) continue;  // still defined nowhere: reported at load, kept as it was
        Renamed copy{l, *r};
        Vector<Document::KeptName> none;
        if (!read.rename_override(l, copy.record, type, n, none, why)) {
          set_error(error, dir, why);
          return false;
        }
        if (n != 0) renamed_held.push_back(std::move(copy));
      }
    }
  }

  // Everything checked: the records arrive.
  Vector<ObjectId> not_canonical;
  for (u32 k = 0; k < records.size(); ++k) {
    if (tile_canonical[sources[k]] == 0) not_canonical.push_back(records[k].id);
  }
  for (u32 k = 0; k < scratch.files.size(); ++k)
    known->files.insert_or_assign(scratch.files.key_at(k), scratch.files.value_at(k));
  doc.adopt_tiles(li, open, std::move(records));
  for (Renamed& r : renamed_held) {
    const ObjectId id = r.record.id;
    *doc.layers_[r.layer].find(id) = std::move(r.record);
    doc.changes_[r.layer].ids.insert(id);  // a save looks at it, and writes the new name
  }
  for (const ObjectId id : renamed_arriving)
    doc.changes_[li].ids.insert(id);
  // A tile that is not the bytes a save would write is rewritten by the next one, as a whole load
  // has the save after it rewrite such a layer: its records are noted, and only they.
  for (const ObjectId id : not_canonical)
    doc.changes_[li].ids.insert(id);
  // An empty tile has no record to note, and the index the store keeps lists it still: the next
  // save looks at the layer whole, as it does after a whole load of such an index, and drops the
  // entry and its file.
  if (listed_empty) doc.changes_[li].whole = true;
  if (!defined_now.empty() || !kept_new.empty()) {
    // What the load kept under former names because nothing defined the object: no longer so for
    // an object defined now. In the order a whole load lists them: layer, record, property.
    std::sort(defined_now.begin(), defined_now.end());
    Vector<Document::KeptName> kept;
    for (Document::KeptName& name : doc.kept_names_) {
      if (!std::binary_search(defined_now.begin(), defined_now.end(), name.id))
        kept.push_back(std::move(name));
    }
    for (Document::KeptName& name : kept_new)
      kept.push_back(std::move(name));
    std::stable_sort(kept.begin(), kept.end(),
                     [&](const Document::KeptName& a, const Document::KeptName& b) {
                       const i32 la = read.find_layer(a.layer), lb = read.find_layer(b.layer);
                       if (la != lb) return la < lb;
                       if (!(a.id == b.id)) return a.id < b.id;
                       return a.property < b.property;
                     });
    doc.kept_names_ = std::move(kept);
  }
  count_left();
  return true;
}

// --- the journal and the files beside the document ------------------------------------------

namespace {

std::string journal_line(const Patch& patch) {
  std::string line = write_json(schema::to_json(patch), JsonWriteOptions{.pretty = false});
  line.push_back('\n');
  return line;
}

// Appends, making the directory when the append finds it missing rather than asking first, as
// `Vfs::append` does. Asking is one stat now that `io::make_directories` looks before it creates
// (0.07 ms; it was 4.3 ms), so this saves little, but nearly every append is into a directory
// that is there, and the journal is appended on every commit.
io::Status append_native(const std::string& native, std::string_view text) {
  io::Status s = io::append_file(native, text);
  if (s == io::Status::NotFound) {
    const std::string_view parent = io::parent_path(native);
    if (!parent.empty() && io::make_directories(parent) == io::Status::Ok)
      s = io::append_file(native, text);
  }
  return s;
}

// Replaces a file whole and atomically, the same way about its directory.
io::Status replace_native(const std::string& native, std::string_view text) {
  io::Status s = io::write_file_atomic(native, text);
  if (s == io::Status::NotFound) {
    const std::string_view parent = io::parent_path(native);
    if (!parent.empty() && io::make_directories(parent) == io::Status::Ok)
      s = io::write_file_atomic(native, text);
  }
  return s;
}

// The journal's patches, and where the line of each ends. A last line with no newline is an append
// a process died in the middle of — the store writes a line and its newline in one write — so it
// is left out, whatever it holds: its commit's save never ran, and the manifest's undo position
// does not count it.
bool parse_journal(std::string_view text, const std::string& path, Vector<Patch>& out,
                   Vector<u64>* ends, std::string* error) {
  out.clear();
  if (ends != nullptr) ends->clear();
  usize pos = 0;
  u32 line_number = 0;
  while (pos < text.size()) {
    const usize nl = text.find('\n', pos);
    if (nl == std::string_view::npos) break;  // torn
    std::string_view line = text.substr(pos, nl - pos);
    pos = nl + 1;
    ++line_number;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty()) continue;
    JsonValue value;
    if (const JsonParseResult r = parse_json(line, value); !r.ok) {
      set_error(error, path, std::string("line ") + std::to_string(line_number) + ": " + r.message);
      return false;
    }
    Patch patch;
    schema::ReadContext ctx;
    if (!schema::from_json(patch, value, ctx)) {
      set_error(error, path, ctx);
      return false;
    }
    out.push_back(std::move(patch));
    if (ends != nullptr) ends->push_back(pos);
  }
  return true;
}

}  // namespace

bool DocumentStore::append_journal(const io::Vfs& vfs, std::string_view dir, const Patch& patch,
                                   std::string* error) {
  const std::string path = path_of(dir, k_journal_file);
  std::string native;
  io::Status s = vfs.resolve(path, native, /*for_write=*/true);
  if (s == io::Status::Ok) s = append_native(native, journal_line(patch));
  if (s != io::Status::Ok) {
    set_error(error, path, io::status_name(s));
    return false;
  }
  return true;
}

bool DocumentStore::append_journal(const io::Vfs& vfs, std::string_view dir, Document& doc,
                                   std::string* error) {
  if (doc.journal().empty()) return true;
  const std::string path = path_of(dir, k_journal_file);
  std::string root;
  if (const io::Status s = vfs.resolve(dir, root, /*for_write=*/true); s != io::Status::Ok) {
    set_error(error, path, io::status_name(s));
    return false;
  }
  const std::string native = join(root, k_journal_file);
  StoredState* known =
      doc.stored_ != nullptr && doc.stored_->root == root ? doc.stored_.get() : nullptr;
  const u32 kept = doc.journal().size() - 1;  // the patches the file should already hold
  if (known != nullptr && known->journal_known && known->journal_ends.size() >= kept) {
    // The file holds those patches and perhaps more: a redo tail this commit dropped, or a line an
    // append died in. Cut it after them, in place, then append the new line.
    const u64 cut = kept == 0 ? 0 : known->journal_ends[kept - 1];
    if (cut != known->journal_size) {
      std::error_code ec;
      std::filesystem::resize_file(
          std::filesystem::path(
              std::u8string_view(reinterpret_cast<const char8_t*>(native.data()), native.size())),
          cut, ec);
      if (ec) {
        set_error(error, path, ec.message());
        return false;
      }
      known->journal_ends.resize(kept);
      known->journal_size = cut;
    }
    const std::string line = journal_line(doc.journal().back());
    if (const io::Status s = append_native(native, line); s != io::Status::Ok) {
      known->journal_known = false;  // it may hold half the line now: write it whole next time
      set_error(error, path, io::status_name(s));
      return false;
    }
    known->journal_size = cut + line.size();
    known->journal_ends.push_back(known->journal_size);
    return true;
  }
  // Nothing known of the file: write it whole, as the document has it.
  std::string text;
  Vector<u64> ends;
  for (const Patch& patch : doc.journal()) {
    write_json(schema::to_json(patch), text, JsonWriteOptions{.pretty = false});
    text.push_back('\n');
    ends.push_back(text.size());
  }
  if (const io::Status s = replace_native(native, text); s != io::Status::Ok) {
    set_error(error, path, io::status_name(s));
    return false;
  }
  if (known != nullptr) {
    known->journal_known = true;
    known->journal_ends = std::move(ends);
    known->journal_size = text.size();
  }
  return true;
}

bool DocumentStore::write_journal(const io::Vfs& vfs, std::string_view dir,
                                  std::span<const Patch> patches, std::string* error) {
  std::string text;
  for (const Patch& patch : patches) {
    write_json(schema::to_json(patch), text, JsonWriteOptions{.pretty = false});
    text.push_back('\n');
  }
  const std::string path = path_of(dir, k_journal_file);
  std::string native;
  io::Status s = vfs.resolve(path, native, /*for_write=*/true);
  if (s == io::Status::Ok) s = replace_native(native, text);
  if (s != io::Status::Ok) {
    set_error(error, path, io::status_name(s));
    return false;
  }
  return true;
}

bool DocumentStore::load_journal(const io::Vfs& vfs, std::string_view dir, Vector<Patch>& out,
                                 std::string* error) {
  out.clear();
  const std::string path = path_of(dir, k_journal_file);
  std::string text;
  const io::Status s = vfs.read(path, text);
  if (s == io::Status::NotFound) return true;  // no journal yet
  if (s != io::Status::Ok) {
    set_error(error, path, io::status_name(s));
    return false;
  }
  return parse_journal(text, path, out, nullptr, error);
}

bool DocumentStore::write_side_file(const io::Vfs& vfs, std::string_view path,
                                    std::string_view text, std::string* error) {
  std::string native;
  io::Status s = vfs.resolve(path, native, /*for_write=*/true);
  if (s == io::Status::Ok) {
    std::string existing;
    if (io::read_file(native, existing) == io::Status::Ok && existing == text) return true;
    s = replace_native(native, text);
  }
  if (s != io::Status::Ok) {
    set_error(error, path, io::status_name(s));
    return false;
  }
  return true;
}

bool DocumentStore::append_side_file(const io::Vfs& vfs, std::string_view path,
                                     std::string_view text, std::string* error) {
  std::string native;
  io::Status s = vfs.resolve(path, native, /*for_write=*/true);
  if (s == io::Status::Ok) s = append_native(native, text);
  if (s != io::Status::Ok) {
    set_error(error, path, io::status_name(s));
    return false;
  }
  return true;
}

}  // namespace engine::doc
