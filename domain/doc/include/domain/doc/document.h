#pragma once

// The authoring document (docs/plan/03-data-model.md §3.2–3.3, ADR-0002).
//
// A Document is an ordered stack of Layers, weakest first. Each layer holds sparse
// ObjectRecords: a record with a type defines an object; a record without one overrides
// properties, the parent, or deletion of an object defined in a weaker layer. Composition is
// "strongest layer wins per (object, property)"; there are no other composition operators.
//
// All mutation goes through Commands applied to the document's edit layer. Every applied
// command yields an inverse (a RestoreRecord of the edit layer's previous record), so
// transactions can roll back and patches can be undone. Layers serialize to canonical JSON
// through the generated LayerFile schema, so files diff cleanly in git.
//
// Composition is answered from an index, not by scanning: a Document keeps every id's resolved
// position in the layer stack, the live children of every parent, and the live ids of every tile
// of the partitioned layers' grids, maintained by apply, undo, redo, add_layer, and remove_layer.
// Never scan the layers for an id; ask the document.
//
// v0 scope: single-process, in-memory. A layer is one file, or a set of tile files when it
// carries a partition (domain/doc/partition.h). Leases and the journal's git integration
// arrive later.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/flat_map.h>
#include <core/containers/hash_map.h>
#include <core/containers/hash_set.h>
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/json/json_value.h>
#include <core/schema/json_reflect.h>

#include <compare>
#include <memory>
#include <optional>
#include <schemas/doc.h>
#include <span>
#include <string>
#include <string_view>

namespace engine::doc {

using ObjectId = Id128;
using schema::Diagnostic;

// A cell of a partitioned layer's grid (domain/doc/partition.h): floor(position / tile_size) on the
// horizontal plane. Ordered by x then y, which is the order the layer index and the file listing
// use. Declared here rather than beside the grid's math because the document's tile index is keyed
// by it.
struct TileCoord {
  i32 x = 0;
  i32 y = 0;

  friend bool operator==(TileCoord, TileCoord) noexcept = default;
  friend std::strong_ordering operator<=>(TileCoord, TileCoord) noexcept = default;
};

class DocumentStore;
// What DocumentStore last wrote to, or read from, the directory it keeps a document in: the store's
// own, defined beside it (src/stored_state.h) and never read by anything else.
struct StoredState;

class Layer {
 public:
  Layer(std::string name, LayerRole role) : name_(std::move(name)), role_(role) {}

  const std::string& name() const noexcept { return name_; }
  LayerRole role() const noexcept { return role_; }

  const ObjectRecord* find(ObjectId id) const noexcept { return records_.find_value(id); }
  ObjectRecord* find(ObjectId id) noexcept { return records_.find_value(id); }
  // Returns the record for `id`, creating an empty override record if absent.
  ObjectRecord& ensure(ObjectId id);
  void set(ObjectRecord record);
  // Adds many records in one pass over the layer: `records` in strictly increasing id order, one
  // whose id the layer already holds replacing that record. What a tile's records arrive by
  // (DocumentStore::load_tiles): set one at a time, each would land in the middle of the sorted map
  // and move everything after it.
  void insert_sorted(Vector<ObjectRecord>&& records);
  bool remove(ObjectId id) noexcept { return records_.erase(id) != 0; }
  // Room for `records` records, taken exactly: what a reader that knows the count calls before it
  // sets them in id order, so the layer's map is one block of that size and not the last step of a
  // growth by halves with what that leaves over (doc.md, "What a record costs in memory"). A
  // record a file was read into is held the same way: its property map at the size it has, the
  // capacity the reader's growth left given back as the record arrives (`from_file`, the store's
  // tiles). The values inside are left as read: an array's spare element is given back only by
  // moving the array, which cost a load more than it saved (the page has the figures).
  void reserve(u32 records) { records_.reserve(records); }
  const FlatMap<ObjectId, ObjectRecord>& records() const noexcept { return records_; }
  u32 size() const noexcept { return records_.size(); }

  // Storage form (domain/doc/partition.h): a set of tile files when tile_size is greater than
  // zero, one file otherwise. It says how the layer is written, not what it holds, so it takes
  // no part in equality: two layers with the same records are equal however they are stored.
  const LayerPartition& partition() const noexcept { return partition_; }
  bool partitioned() const noexcept { return partition_.tile_size > 0; }
  void set_partition(LayerPartition partition) { partition_ = std::move(partition); }

  // True while a document holds this layer with some of its tiles not opened (`UnloadedTiles`), and
  // of every copy taken then: a record missing here is not a record that does not exist, so
  // `merge_layers` refuses such a layer. No part of equality, as the partition is not.
  bool partly_loaded() const noexcept { return partly_loaded_; }

  // Canonical file form: records in id order. A tile file is this, restricted to the records
  // of one tile, so a partitioned layer's files carry the same header as a single-file one.
  LayerFile to_file() const;
  LayerFile to_file(std::span<const ObjectId> ids) const;
  static Layer from_file(LayerFile&& file);
  // The canonical text of `to_file()` and `to_file(ids)` — `write_json(schema::to_json(...))` byte
  // for byte — written straight from the records, with no LayerFile of copies and no tree (roadmap
  // D42: what a save serialises for a tile it must look at). `ids` in increasing order, as an
  // index files them; one the layer does not hold is skipped, as `to_file` skips it.
  std::string to_json_text() const;
  std::string to_json_text(std::span<const ObjectId> ids) const;
  static bool from_json_text(std::string_view text, Layer& out, schema::ReadContext& ctx);

  friend bool operator==(const Layer& a, const Layer& b) {
    return a.name_ == b.name_ && a.role_ == b.role_ && a.records_ == b.records_;
  }

 private:
  friend class Document;  // which sets partly_loaded_ as tiles are left on disk and arrive

  std::string name_;
  LayerRole role_;
  bool partly_loaded_ = false;
  LayerPartition partition_;
  FlatMap<ObjectId, ObjectRecord> records_;
};

// The composed view of one object. Views into layer storage; valid until the next mutation.
struct ResolvedObject {
  ObjectId id;
  std::string_view type;
  ObjectId parent;  // null id = root
  FlatMap<std::string_view, const JsonValue*> properties;
  u32 defining_layer = 0;
  bool deleted = false;
};

class Transaction;
struct DocumentSizeTable;

// What changed in one layer since the store last saved it (DocumentStore::save): the ids whose
// record in this layer was added, changed or removed, or `whole` when the store has to look at
// every record — the layer arrived, changed its storage form, or was handed out through the
// mutable accessor, after which nothing can say what changed. An id stays listed when a later
// command put its record back as it was (a rolled-back transaction, an undo); the store finds the
// bytes unchanged and writes nothing for it.
struct LayerChanges {
  HashSet<ObjectId> ids;
  bool whole = false;

  bool any() const noexcept { return whole || !ids.empty(); }
};

// **The three answers a document gives for an id** (doc.md, "A layer loaded in part"): a document
// opened with only some tiles of a partitioned layer knows every record of the others by id, from
// the layer's index, without holding it. So an id is `Held` (some layer holds a record for it and
// no layer lists it in a tile that was not opened), `NotLoaded` (a layer's index files it in a tile
// that was not opened: the record exists on disk, and nothing here may be read as "it does not"),
// or `Absent` (no layer holds or lists it). Never two answers: a caller that would treat "not here"
// as "does not exist" asks this first.
enum class Presence : u8 { Absent, NotLoaded, Held };

// What one layer does not hold because its tiles were not opened: each such tile with the ids the
// layer's index files in it, in id order, and where each of those ids is. Empty for a layer loaded
// whole, which is every layer unless `DocumentStore::load` was given `LoadOptions` naming tiles.
struct UnloadedTiles {
  FlatMap<TileCoord, Vector<ObjectId>> tiles;
  HashMap<ObjectId, TileCoord> ids;

  bool any() const noexcept { return !tiles.empty(); }
};

// **What a document holds in memory, by owner** (doc.md, "What a record costs in memory"): the
// bytes each part of it has asked an allocator for, by exact container arithmetic — a capacity
// times an element's size, summed — never an estimate. `bytes` counts whole capacities; `slack` is
// the part of it past the sizes in use; `allocations` the blocks. An owner is either the engine
// heap's
// (`mem::allocate`: every engine container and JSON value, so the sum of those lines is what
// `mem::total_stats` counts for the document, and the footprint test holds the two equal) or the
// C++ heap's (`std::string`'s buffers past its inline ones, and the store's one `new`), which the
// engine's counter does not see. Neither includes what the allocator itself adds to a block.
struct DocumentFootprint {
  enum Owner : u32 {
    Stack,           // the layer stack's own arrays: layers, changes, unloaded, kept names
    Records,         // every layer's sorted map: an id and an ObjectRecord a record
    PropertyMaps,    // every record's property map: a key string and a JsonValue a property
    PropertyValues,  // what the values hold beyond themselves: strings, arrays, objects
    Index,           // the composed index: an id and an IndexEntry an id, and its buckets
    Children,        // the parent-to-children multimap
    Live,            // the sorted live list and its pending ids
    Tiles,           // the tile index's lists, and the untiled list and its pending ids
    Feed,            // the change feed
    Changes,         // per layer, the ids changed since the last save
    Unloaded,        // per layer, the ids of the tiles that were not opened
    Journal,         // the patches: commands, their values and records
    Stored,          // what the store knows of the disk: each layer's index and each id's place
    // The C++ heap's.
    TypeStrings,     // records' type names past the inline buffer
    KeyStrings,      // property names past the inline buffer
    JournalStrings,  // the journal's strings
    StoredStrings,   // the stored state itself and its paths
    StackStrings,    // layer names, partition properties, kept names
    k_owner_count,
  };
  struct Line {
    u64 bytes = 0;
    u64 slack = 0;
    u64 allocations = 0;
  };
  Line lines[k_owner_count];
  // Records every layer holds, summed over the layers; ids the composed index holds.
  u64 records = 0;
  u64 ids = 0;

  static const char* name(Owner owner) noexcept;
  static bool engine_heap(Owner owner) noexcept { return owner < TypeStrings; }
  // The sums over the engine heap's owners, and over the C++ heap's.
  Line engine() const noexcept;
  Line other() const noexcept;
};

class Document {
 public:
  Document();
  ~Document();
  ENGINE_NON_COPYABLE(Document);
  Document(Document&&) noexcept;
  Document& operator=(Document&&) noexcept;

  // --- layers -----------------------------------------------------------------------------

  // Appends a layer; later layers are stronger. Returns its index. The edit layer stays where
  // it was: a fresh document edits its first layer, and a caller that wants to edit the new
  // one says so with set_edit_layer.
  u32 add_layer(std::string name, LayerRole role);
  u32 add_layer(Layer&& layer);
  // Takes a layer off the stack with everything it holds. The edit layer follows it down when
  // it was above, and a document never loses its last layer, so removing it fails; so does
  // removing a layer loaded in part (`unloaded`), whose unopened tiles nothing here holds. Layer
  // indices below the removed one are unchanged; every index above it drops by one, which is
  // why this rebuilds the composed index instead of patching it.
  bool remove_layer(u32 index);
  u32 layer_count() const noexcept { return layers_.size(); }
  // The mutable accessor hands out storage the composed index describes, so it marks the index
  // for a rebuild on the next query, and the layer as changed throughout for the next save.
  // Prefer apply() for edits and the const accessor for reads.
  Layer& layer(u32 index) noexcept {
    index_dirty_ = true;
    changes_[index].whole = true;
    return layers_[index];
  }
  const Layer& layer(u32 index) const noexcept { return layers_[index]; }
  // Index of the named layer, or -1.
  i32 find_layer(std::string_view name) const noexcept;
  // Storage form of a layer (domain/doc/partition.h). Setting it changes no record, so the
  // composition is untouched and the change feed hears nothing; the tile index files the objects
  // the layer defines under the new grid (or under none); the layer is marked changed throughout,
  // and the next save (DocumentStore::repartition is one) writes the new form and removes the old
  // one's files. A layer loaded in part keeps its grid: the save after a change of it is refused,
  // since the tiles that were not opened cannot be filed again without being read.
  void set_layer_partition(u32 index, LayerPartition partition);

  void set_edit_layer(u32 index) noexcept;
  u32 edit_layer() const noexcept { return edit_layer_; }

  // --- composed queries -------------------------------------------------------------------
  //
  // Every one of these is answered from the composed index: a hash lookup, plus a visit to the
  // layers that actually hold a record for the id. None of them walks the layer stack.

  // Defined in some layer, whether or not deleted.
  bool is_defined(ObjectId id) const noexcept;
  // Defined and not deleted.
  bool exists(ObjectId id) const noexcept;
  bool resolve(ObjectId id, ResolvedObject& out) const;
  // Composed property value, or nullptr when the object or property is absent.
  const JsonValue* property(ObjectId id, std::string_view name) const noexcept;
  // Live objects, sorted by id.
  Vector<ObjectId> objects() const;
  // Live children of `parent` (null id = roots), sorted by id.
  Vector<ObjectId> children(ObjectId parent) const;
  // Live objects, without building the list.
  u32 object_count() const noexcept;

  // --- the tile index ---------------------------------------------------------------------------
  //
  // An object's tile is its **defining** record's (the strongest record that carries a type), under
  // that record's layer's partition, by `doc::tile_of` — the function the layer's file layout uses,
  // so tile (x, y) is what `layers/<layer>/tiles/<x>_<y>.json` of the defining layers holds. An
  // override in another layer does not move the object between tiles, even one that sets its
  // position: its record is filed in that layer's own files, by that layer's own rule. An object
  // whose defining layer has no partition, or whose defining record has no usable position, is in
  // no tile. Tiles of layers on different grids share one coordinate space here, as they did when a
  // reader classified records by `tile_of` itself.

  // Live objects in `tile` of their defining layer's grid, sorted by id.
  Vector<ObjectId> ids_in_tile(TileCoord tile) const;
  // Live objects in no tile, sorted by id.
  Vector<ObjectId> untiled() const;
  // The tile `id`'s defining record is in, whether or not the object is deleted — where its record
  // is filed, which a reader holding an object that has since been deleted still asks about. False
  // for an id no layer defines, and for one in no tile.
  bool object_tile(ObjectId id, TileCoord& out) const noexcept;
  // Tiles that hold at least one live object.
  u32 occupied_tiles() const noexcept;

  // --- a layer loaded in part (doc.md, "A layer loaded in part") ------------------------------
  //
  // `DocumentStore::load` with `LoadOptions` opens the tiles it is given and leaves the rest on
  // disk, known by id; `DocumentStore::load_tiles` brings more in. Every query above answers from
  // the records held: an id in an unopened tile does not exist to `exists`, `resolve` or
  // `objects`, and `presence` is what tells it from one that is absent. Every write that names
  // such an id, or that would file a record in an unopened tile, is refused by name (`apply`).

  // Held, not loaded, or absent: see `Presence`.
  Presence presence(ObjectId id) const noexcept;
  // True when some layer's index files `id` in a tile that was not opened; the weakest such layer
  // and the tile, when asked for.
  bool not_loaded(ObjectId id, u32* layer = nullptr, TileCoord* tile = nullptr) const noexcept;
  // What layer `index` does not hold. Empty for a layer loaded whole.
  const UnloadedTiles& unloaded(u32 index) const noexcept { return unloaded_[index]; }
  // True when any layer has a tile that was not opened.
  bool partly_loaded() const noexcept { return partial_layers_ != 0; }
  // The sentence every refusal of a write to `id` carries, naming the record, the tile and the
  // layer: one message whether a command, an undo, a redo or a merge's replay named it.
  static std::string not_loaded_message(ObjectId id, std::string_view layer, TileCoord tile);

  // The two composed fields of a record that are not properties, without composing the properties
  // `resolve` builds a map of. The defining record's type (empty when no layer defines the id) and
  // the composed parent (the null id for a root, or for an id no layer holds).
  std::string_view type_of(ObjectId id) const noexcept;
  ObjectId parent_of(ObjectId id) const noexcept;

  // Visits every layer's record for `id`, weakest first, as `fn(u32 layer, const ObjectRecord&)`:
  // what `resolve` composes, for a reader that wants a few properties of many records and should
  // not pay for a property map per record. Only the layers the index says hold the id are visited.
  // The strongest layer that sets a property is the last one `fn` sees setting it.
  template <class Fn>
  void visit_records(ObjectId id, Fn&& fn) const {
    ensure_index();
    const IndexEntry* entry = index_.find_value(id);
    if (entry != nullptr) for_each_record(id, *entry, fn);
  }

  // --- change feed ----------------------------------------------------------------------------
  //
  // Every mutation stamps the ids whose composition it changed with the document's next revision
  // and appends them to a feed. A reader that mirrors the document — the runtime world's
  // materializer (domain/sim/materialize.h) — keeps the revision it last saw and asks what changed
  // since, so a record nothing touched costs it nothing: no visit, no comparison, no hook.
  //
  // The feed is bounded. Past twice the index's size (and at least 4,096 entries) it drops its
  // older half, and a rebuild of the index (after the mutable `layer()` accessor, or a
  // `remove_layer`) restamps every id and empties it, because after either the document cannot say
  // what changed. A reader whose revision fell off the end is told so by `changed_since` returning
  // false, and resynchronizes by comparing `revision_of` over the live set — correct, and only as
  // expensive as the full pass it replaces.

  // The document's current revision: the stamp of its latest change. 0 for a document that never
  // changed.
  u64 revision() const noexcept { return revision_; }
  // The revision at which `id`'s composition last changed; 0 when no layer holds it.
  u64 revision_of(ObjectId id) const noexcept;
  // The ids whose composition changed after revision `since`, each once, in id order — live,
  // deleted or gone alike, since the reader has to hear about all three. False, with `out`
  // untouched, when the feed no longer reaches back to `since`.
  bool changed_since(u64 since, Vector<ObjectId>& out) const;
  // The oldest revision `changed_since` can still answer from.
  u64 feed_floor() const noexcept {
    ensure_index();
    return feed_floor_;
  }

  // --- composed index -----------------------------------------------------------------------

  // Recomputes the index from the layers. Queries do this by themselves after the mutable
  // layer accessor has been used; call it directly only to pay the cost at a chosen moment.
  void rebuild_index() const;
  // Compares the maintained index against a linear recomputation and reports every
  // disagreement as a diagnostic under "$index". The invariant every mutation must keep, and
  // what the randomized command test checks after each step.
  bool validate_index(Vector<Diagnostic>* out = nullptr) const;

  // --- memory ---------------------------------------------------------------------------------

  // What this document holds, by owner: see `DocumentFootprint`. A pass over every record and
  // every value, so a measurement's call and never a frame's. Changes nothing: it reads the index
  // as it stands and does not rebuild one the mutable accessor left stale.
  DocumentFootprint footprint() const;

  // --- change tracking ------------------------------------------------------------------------
  //
  // Per layer, what changed since the last save, so that DocumentStore::save visits the layers a
  // commit touched and, in a partitioned one, the tiles those records were and are in — and
  // leaves every other layer's files alone without so much as asking the file system about them.

  // What changed in layer `index` since the last clear_dirty().
  const LayerChanges& changes(u32 index) const noexcept { return changes_[index]; }
  // True when any layer changed.
  bool dirty() const noexcept;
  // What a successful save does: every layer is as the store last wrote it.
  void clear_dirty() noexcept;
  // Marks every layer changed throughout and forgets what the store knows of the disk, so the
  // next save writes every file whole and removes whatever the document no longer has: what a
  // caller does when files changed behind the store's back.
  void mark_all_dirty();

  // --- mutation ---------------------------------------------------------------------------

  // Applies one command to the edit layer. On success fills `inverse` (if given) with the
  // command that restores the previous state. On a precondition failure nothing changes and a
  // diagnostic is appended (if given). `strict = false` skips existence and cycle checks, for
  // applying diffs to layers whose base is not loaded.
  //
  // **In a document loaded in part**, strict or not: a command naming an id that is not loaded
  // (`presence`) is refused with `not_loaded_message`, never applied as if the record were
  // missing; and a command that would leave the edit layer's record in a tile that was not opened
  // is refused too, naming the tile, with the record as it was. A strict command whose parent is
  // not loaded is refused by the same sentence, and so is a strict SetParent any ancestor of whose
  // new parent is not loaded: the part of the chain left on disk may close a cycle.
  bool apply(const Command& command, Command* inverse, Vector<Diagnostic>* diagnostics,
             bool strict = true);

  Transaction begin(Attribution attribution);
  const Vector<Patch>& journal() const noexcept { return journal_; }
  // Journal maintenance for stores: replace it after loading, or drop the redo tail (patches
  // from `count` on) before a new commit.
  void set_journal(Vector<Patch>&& patches) noexcept { journal_ = std::move(patches); }
  void truncate_journal(u32 count) {
    if (count < journal_.size()) journal_.resize(count);
  }
  // Applies a patch's inverse commands in reverse order (or its forward commands in order).
  // A patch naming a record that is not loaded, or moving one into a tile that was not opened, is
  // refused whole — nothing of it applied — with `not_loaded_message` in `diagnostics`.
  bool undo(const Patch& patch, Vector<Diagnostic>* diagnostics = nullptr);
  bool redo(const Patch& patch, Vector<Diagnostic>* diagnostics = nullptr);

  // --- validation -------------------------------------------------------------------------

  // Checks every record against the schema registry (types, fields, values), parents, cycles,
  // and definition uniqueness. Returns true when nothing was appended.
  bool validate(Vector<Diagnostic>& out) const;

  // --- former names (doc.md, "A renamed type or field") --------------------------------------

  // A property an override record keeps under a name some type's field used to have, because no
  // layer defines its object and so nothing says which type it is a property of.
  struct KeptName {
    std::string layer;
    ObjectId id;
    std::string property;
  };
  // Renames every override record's properties from its composed type's former field names to the
  // current ones (`@alias`, schemas/README.md), asking the index for the type. Definitions are not
  // its business: they carry their type, and `rename_defining_records` renames them as their files
  // are read. What `DocumentStore::load` calls once the stack is whole. `renamed` counts the names
  // changed, and each renamed record is noted as changed for the next save. False, with `why`
  // naming the layer, the record and both names, when a record carries one field under two names.
  bool rename_override_records(u32& renamed, Vector<KeptName>& kept, std::string& why);
  // What the load that made this document kept as written (above): empty unless it was loaded by
  // `DocumentStore::load` and found such an override.
  const Vector<KeptName>& kept_names() const noexcept { return kept_names_; }

 private:
  friend class Transaction;
  friend class DocumentStore;
  // tests/size_table.cpp's way to the private hot type below, and nothing else's.
  friend struct DocumentSizeTable;

  // What `apply` makes of a command naming a type or a property by a former name (`@alias`; doc.md,
  // "A command that names a former name"): `renamed`, with `out` the command in the current names
  // and `why` the refusal a client's command gets; `refused` when it holds one field under two
  // names; `current` when it names nothing former.
  enum class CommandNames : u8 { current, renamed, refused };
  CommandNames rename_command(const Command& cmd, Command& out, std::string& why) const;

  // One id's composed position across the stack. `layer_mask` names the layers holding a record
  // for the id so a query visits only those; bit 63 stands for "layer 63 and every layer above
  // it", so a stack deeper than 63 costs a scan of the tail and nothing else breaks. 48 bytes, kept
  // per id the document holds and pinned in the size table: the count of layers holding the id
  // that stood here was only ever compared with zero, which the mask says (D10).
  struct IndexEntry {
    ObjectId parent;         // composed parent; the null id is the root
    u64 layer_mask = 0;      // zero when no layer holds a record for the id
    u64 revision = 0;        // the change feed's stamp for this id's latest change
    TileCoord tile;          // the defining record's tile; meaningful when `tiled`
    u32 defining_layer = 0;  // strongest layer whose record carries a type
    bool defined = false;
    bool deleted = false;
    bool tiled = false;  // the defining record falls in a tile of its layer's partition

    bool held() const noexcept { return layer_mask != 0; }
    bool live() const noexcept { return defined && !deleted; }
    bool in_tile() const noexcept { return live() && tiled; }
    bool untiled() const noexcept { return live() && !tiled; }
  };

  void commit(Patch&& patch) { journal_.push_back(std::move(patch)); }
  // `apply`, saying in `refused` whether a failure was a refusal for what is not loaded.
  bool apply_command(const Command& command, Command* inverse, Vector<Diagnostic>* diagnostics,
                     bool strict, bool* refused);
  // undo and redo: `commands` on the layer named, in order or reversed, all or nothing against a
  // refusal for what is not loaded.
  bool replay(std::string_view layer, std::span<const Command> commands, bool reversed,
              Vector<Diagnostic>* diagnostics);
  // The store's (DocumentStore::load, load_tiles). `set_unloaded`: layer `index` was opened without
  // these tiles. `adopt_tiles`: the tiles' records arrive, in id order; the composed index and the
  // change feed hear of each, the save's change tracking and the journal of none.
  void set_unloaded(u32 index, UnloadedTiles&& unloaded);
  void adopt_tiles(u32 index, std::span<const TileCoord> tiles, Vector<ObjectRecord>&& records);
  // One override record's properties renamed by its composed type's former field names, or listed
  // in `kept` when no layer defines it: rename_override_records' step for one record.
  bool rename_override(u32 layer, ObjectRecord& record, std::string_view type, u32& renamed,
                       Vector<KeptName>& kept, std::string& why) const;
  bool would_cycle(ObjectId id, ObjectId new_parent) const;
  void prune(Layer& layer, ObjectId id) noexcept;

  IndexEntry compose(ObjectId id) const;
  void ensure_index() const {
    if (index_dirty_) rebuild_index();
  }
  // Recomputes one id's entry and moves it in the live set and the children map. Every mutation
  // path calls this for the id it touched, and for nothing else: a record only ever changes the
  // composition of its own object.
  void touch(ObjectId id);
  // touch(), and the id noted as changed in the edit layer: what every command does.
  void edited(ObjectId id) {
    touch(id);
    changes_[edit_layer_].ids.insert(id);
  }
  // Room in the index for the ids of `arriving` it does not hold yet, taken exactly and once,
  // before a layer or a tile's records are touched in: the entries are then one block of the size
  // they need, not the last step of a growth by halves (doc.md, "What a record costs in memory").
  void reserve_index(std::span<const ObjectId> arriving) const;
  void link_child(ObjectId parent, ObjectId id) const;
  void unlink_child(ObjectId parent, ObjectId id) const;
  // Folds the ids whose liveness changed into the sorted live list, in one merge pass.
  void flush_live() const;
  // The tile index's side of touch(): moves `id` between the tiles' lists and the untiled set when
  // its tile or its liveness changed from `was` to `now`.
  void refile_tile(ObjectId id, const IndexEntry& was, const IndexEntry& now) const;
  // The defining record's tile under its layer's partition, into `entry`: compose()'s last step,
  // and what a new partition re-runs for the objects its layer defines.
  void compose_tile(ObjectId id, IndexEntry& entry) const;
  // Folds the ids whose untiled membership changed into the sorted untiled list, as flush_live.
  void flush_untiled() const;
  static u64 tile_key(TileCoord tile) noexcept {
    return (static_cast<u64>(static_cast<u32>(tile.x)) << 32) | static_cast<u32>(tile.y);
  }
  // Visits every layer holding a record for `id`, weakest first.
  template <class Fn>
  void for_each_record(ObjectId id, const IndexEntry& entry, Fn&& fn) const {
    const u32 count = layers_.size();
    const u32 masked = count < 63 ? count : 63;
    for (u32 i = 0; i < masked; ++i) {
      if ((entry.layer_mask & (u64{1} << i)) == 0) continue;
      if (const ObjectRecord* r = layers_[i].find(id)) fn(i, *r);
    }
    if (count > 63 && (entry.layer_mask & (u64{1} << 63)) != 0) {
      for (u32 i = 63; i < count; ++i) {
        if (const ObjectRecord* r = layers_[i].find(id)) fn(i, *r);
      }
    }
  }
  // Stamps `id` with the next revision and appends it to the feed, trimming the feed's older half
  // when it has grown past its bound.
  u64 stamp(ObjectId id) const;

  Vector<Layer> layers_;
  Vector<Patch> journal_;
  u32 edit_layer_ = 0;

  // The composed index. Mutable because it is a cache of what the layers already say: queries
  // are const and rebuild or flush it as needed.
  mutable HashMap<ObjectId, IndexEntry> index_;
  mutable HashMap<ObjectId, Vector<ObjectId>> children_;
  mutable Vector<ObjectId> live_;          // sorted by id
  mutable Vector<ObjectId> live_pending_;  // ids whose liveness changed since the last flush
  // The tile index: per occupied tile (tile_key), its live objects sorted by id, like a parent's
  // children; and the live objects in no tile, kept as the live list is — a sorted list and the ids
  // whose membership changed since the last flush — because in a document with no partitioned
  // layer that is every object, and an insertion into the middle of it per command would make
  // building a document quadratic.
  mutable HashMap<u64, Vector<ObjectId>> tiles_;
  mutable Vector<ObjectId> untiled_;          // sorted by id
  mutable Vector<ObjectId> untiled_pending_;  // ids whose untiled membership changed
  mutable bool index_dirty_ = false;

  // One per layer, in the stack's order: what changed since the last save.
  Vector<LayerChanges> changes_;
  // One per layer, in the stack's order: the tiles that were not opened. `partial_layers_` counts
  // the layers with any, so a document loaded whole pays one comparison a command.
  Vector<UnloadedTiles> unloaded_;
  u32 partial_layers_ = 0;
  // What the load kept under former names (`kept_names`).
  Vector<KeptName> kept_names_;
  // What the store knows of the disk; null until a save or a load fills it.
  std::unique_ptr<StoredState> stored_;

  // The change feed. Mutable for the index's reason: a rebuild a const query triggers restamps.
  // An entry is the id alone: every stamp is the revision before it plus one and appends one id,
  // a trim moves the floor to the last revision it dropped and a rebuild to the revision it
  // stamps, so `feed_[i]` changed at revision `feed_floor_ + 1 + i` and no entry need say so
  // (`validate_index` holds the feed's length to `revision_ - feed_floor_`).
  mutable Vector<ObjectId> feed_;  // revision order
  mutable u64 revision_ = 0;
  mutable u64 feed_floor_ = 0;  // changed_since(since) answers only for since >= this
};

// Groups commands so they commit or roll back together. Rolls back on destruction if neither
// commit() nor rollback() was called.
class Transaction {
 public:
  Transaction(Document& doc, Attribution attribution);
  ~Transaction();
  ENGINE_NON_COPYABLE(Transaction);

  // Applies to the edit layer and records the inverse. Returns false and records a diagnostic
  // on failure; the transaction can still be committed with what succeeded, or rolled back.
  // `strict = false` skips the existence and cycle checks, for the same reason Document::apply
  // takes the flag: replaying a diff or a merge whose base the composed document does not hold.
  bool apply(const Command& command, bool strict = true);
  bool ok() const noexcept { return diagnostics_.empty(); }
  const Vector<Diagnostic>& diagnostics() const noexcept { return diagnostics_; }
  const Patch& patch() const noexcept { return patch_; }
  // The client transaction this commit lands (`Patch::transaction`); domain/protocol's to set.
  void set_transaction(u64 transaction) noexcept { patch_.transaction = transaction; }

  bool commit();
  void rollback();

 private:
  Document* doc_;
  Patch patch_;
  Vector<Diagnostic> diagnostics_;
  bool finished_ = false;
};

// --- record type versions (doc.md, "A layer says which versions it holds") --------------------

// Fills `file.types` with the types its defining records are of, at this build's versions, in name
// order and once each: a function of the file's records and this build, so a tile's bytes stay a
// function of the records it holds. Types the schema registry does not have are left out — nothing
// here can say what version they are. An override-only record names no type and adds none: the
// layer that defines its object names it, and until that object's tile is read and checked no
// command can name it. `Layer::to_file` calls it.
void stamp_record_types(LayerFile& file);
// False, with `why`, when `file` names a record type this build has at an older version than the
// file was written at: its fields may not be the ones this build would read them as (a `worldpos`
// read as a float32 was the case that made this). A type this build does not have, an older
// version, and a file with no table (written before LayerFile version 2) all read as before.
bool check_record_types(const LayerFile& file, std::string& why);

// --- former names (doc.md, "A renamed type or field") ----------------------------------------

// Renames the file's defining records from former names to current ones (`@alias`,
// schemas/README.md): a `type` that is a former name of a registered type becomes its name, and the
// record's properties — and every struct value inside them — that bear a former field name of that
// type take the field's name. Applied as each file is read (`Layer::from_json_text`, every tile and
// untiled file `DocumentStore::load` reads), before anything reads a record's tile, since the tile
// is read from the type's position field. Overrides carry no type and are `Document`'s to rename
// once the stack is whole. False, with `why` naming the layer, the record and both names, when a
// record carries one field under two names.
bool rename_defining_records(LayerFile& file, std::string& why);

// --- structural diff ------------------------------------------------------------------------

// One property's change between two layers: the value it takes in `to`, or its removal.
struct PropertyChange {
  std::string name;
  // The value in `to`; meaningless when `removed`.
  JsonValue value;
  bool removed = false;
};

// What changed about one object's record between two layers, field by field and property by
// property: the machine-readable form of a diff. `diff_layers` renders it as commands and
// `merge_layers` (merge.h) reasons about it.
struct RecordDiff {
  ObjectId id;
  // The record is absent in `from`, or absent in `to`. Never both, and never with any of the
  // fields below: read the whole record from the layer that has it.
  bool added = false;
  bool removed = false;
  bool type_changed = false;
  bool parent_changed = false;
  bool deleted_changed = false;
  // What `to` holds, for the fields marked changed above.
  std::string type;
  std::optional<ObjectId> parent;
  bool deleted = false;
  // Changed properties, in name order; `removed` ones are absent from `to`.
  Vector<PropertyChange> properties;
};

// Structural diff of two layers: one entry per object whose record differs, in id order.
Vector<RecordDiff> diff_records(const Layer& from, const Layer& to);

// Commands that turn layer `from` into layer `to`, record by record, in deterministic order.
// Applying them (strict = false) to a copy of `from` yields a layer equal to `to`. This is
// `diff_records` rendered as commands: a whole-record restore or removal where no command can
// express the change (an added or removed record, a changed type or deletion flag, a parent
// override that `to` drops), fine-grained commands otherwise.
Vector<Command> diff_layers(const Layer& from, const Layer& to);

// Command constructors.
Command cmd_create(ObjectId id, std::string type, ObjectId parent = {},
                   JsonValue initial_properties = {});
Command cmd_delete(ObjectId id);
Command cmd_set(ObjectId id, std::string name, JsonValue value);
Command cmd_clear(ObjectId id, std::string name);
Command cmd_set_parent(ObjectId id, ObjectId parent);
Command cmd_remove_record(ObjectId id);
Command cmd_restore(ObjectId id, std::optional<ObjectRecord> record);

// "<layer>/<id hex>" or "<layer>/<id hex>/<property>" for diagnostics.
std::string describe_path(std::string_view layer, ObjectId id, std::string_view property = {});

// --- the canonical form of a composed record (doc.md, "The canonical form of a composed record")

// Appends one line to `out` that holds everything the composition says about `id` and nothing
// else: a JSON array, written canonically and ended by a newline, of the id's hex and then
// `"gone"` (no layer defines it), `"deleted"` and the defining type (a tombstone wins), or
// `"live"`, the type, the composed parent's hex (zeros for a root) and the composed properties as
// one object, its keys sorted by the canonical writer. A function of the composition alone: which
// layer holds a value, the storage form, the journal and the change feed take no part, so two
// documents that compose the same record — in two processes, or one before an undo and after the
// redo — write the same bytes, and a hash of the line is a hash of what a reader of the document
// sees.
void append_composed_record(const Document& doc, ObjectId id, std::string& out);

}  // namespace engine::doc
