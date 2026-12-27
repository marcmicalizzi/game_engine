#pragma once

// The materialization driver (docs/plan/03-data-model.md §3.4, docs/plan/05-simulation.md §5.4 and
// §5.5, ADR-0028): a document's records through the scheduler's materialization hooks, and the
// world's changes back.
//
// **What it is for.** The runtime world is a materialization of the document at a simulation LOD
// (03 §3.4). The hooks table in `scheduler.h` is the contract a capability implements; this is the
// caller of it that reads a document. It walks the live records through `doc::Document`'s composed
// index (never the layers), finds each record type's row in the mapping table schemac compiled
// (`schema::MaterializeRegistry`), and hands `SimScheduler::materialize` one `EntityRecord` per
// record whose `source` carries the mapping and the record's property values. The entity store's
// hook (`domain/ecs/materialize.h`) is the one that creates the entity and writes the fields; this
// module stays free of flecs, as ADR-0028 decision 7 needs it to.
//
// **The order rule.** Within one call, parents before children, and otherwise by id: records are
// materialized in (depth, id) order, where depth is the number of ancestors in the composed parent
// chain. Never by hash-table iteration and never by layer order, so two runs over the same document
// create the same entities in the same order, and a hook that creates something per record (a pool
// slot, a relationship) sees the same sequence on every machine. Dematerialization is the mirror:
// deepest first, then by id.
//
// **Incremental after the first call.** The driver keeps, per record it materialized, the document
// revision it reflects. A later call asks the document's change feed what changed since
// (`doc::Document::changed_since`), so an unchanged record costs nothing — it is not visited, not
// compared, and no hook is called for it. A changed record is materialized again (the hooks find
// the entity by its `Id128` and update it); a deleted one, or one that stopped being mapped, is
// dematerialized. When the feed cannot answer (the document rebuilt its index, or the reader fell
// further behind than the feed's bound) the call is a full pass that compares revisions instead.
//
// **Identity.** A record and its entity are one identity across saves: the entity is keyed by the
// record's `Id128` (ADR-0028 seam 3), and this module stores nothing else — no runtime handle
// outlives the call that produced it; `MaterializeTarget::resolve` turns an id back into one when a
// hook needs it.
//
// **Write-back.** The reverse path, for the rows the mapping marks `@writeback`: at
// `TickPhase::Persist`, every `writeback_every` ticks (half as often each time while the document
// goes on refusing, docs/subsystems/sim.md, "Write-back"), the target reports which writable fields
// changed since they were last materialized or written, and they become one transaction of
// `SetProperty` commands attributed to `system`, handed to a sink that commits them — the host
// commits them to its session (journal, save) and logs them in the store. A property somebody
// edited since the world last read or wrote it is left as edited, for the next pass to read. What a
// capability knows of a record no entity stands for joins the same transaction (`WriteBackSource`).
// Nothing else writes the document from the world.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/hash_map.h>
#include <core/containers/hash_set.h>
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/json/json_value.h>
#include <core/schema/materialize.h>
#include <core/time/time.h>
#include <domain/doc/document.h>
#include <domain/doc/partition.h>
#include <domain/sim/scheduler.h>

#include <span>
#include <string>

namespace engine::sim {

// What a record came from when the authoring document is its source: `EntityRecord::source` for a
// record this driver hands the hooks. A record from the store (`reconcile_tile`) has none.
struct RecordSource {
  const schema::MaterializeInfo* mapping = nullptr;
  // One value per `mapping->fields` row, in the table's order: the record's composed property, or
  // the record type's schema default where no layer sets it. Never null. Valid for the call.
  std::span<const JsonValue* const> values;
  // The composed parent; the null id for a root. What the hook makes of it is the mapping's
  // `parent` (a `ChildOf` relationship, or nothing).
  Id128 parent;
  // The document revision this materialization reflects.
  u64 revision = 0;
};

// Which records one call covers. A layer with a partition files each record under one tile
// (domain/doc/partition.h); `Tile` is the records of one tile of the partitioned layers that define
// them, `Untiled` everything else — records of unpartitioned layers and records with no position —
// and `Whole` both. A tile or untiled pass takes its records from the document's tile index
// (`doc::Document::ids_in_tile`, `untiled`) and what the driver holds there from its own filing of
// them, so it costs the records in its scope and not the document.
//
// `Live` is a streamed world's between-calls pass (docs/subsystems/world.md, "Edits between
// calls"): the untiled records and the records of every tile the driver holds live (`tile_live`),
// so an edit or a deletion of a record in a live tile reaches the world on the next call rather
// than when its tile next comes in. After its first call it follows the document's change feed, as
// a whole-document pass does, so it costs the records that changed and not the live tiles; one the
// feed cannot answer is a full pass over the untiled records and every live tile. To the let-go and
// `held` it is the whole scope, since a streamed world holds nothing outside it.
struct MaterializeScope {
  enum class Kind : u8 { Whole, Tile, Untiled, Live };
  Kind kind = Kind::Whole;
  doc::TileCoord tile;

  static MaterializeScope whole() noexcept { return {}; }
  static MaterializeScope of_tile(doc::TileCoord t) noexcept { return {Kind::Tile, t}; }
  static MaterializeScope untiled() noexcept { return {Kind::Untiled, {}}; }
  static MaterializeScope live() noexcept { return {Kind::Live, {}}; }
};

// Why a live record in scope has no entity.
enum class SkipReason : u8 {
  NoMapping,         // its type has no `materialize` declaration: document-only by design
  UnknownType,       // its type is not in this build's schema registry
  Tier,              // the mapping does not materialize at the tier the call asked for
  MissingComponent,  // a component the mapping names is not registered in this world
  NoEntityStore,     // the world has no target that makes entities (a build without the ECS)
  NoHook,            // every hook ran and none gave it a runtime existence
  SwitchedOff,       // the gate refuses it for now (`MaterializeGate`)
};
const char* skip_reason_name(SkipReason reason) noexcept;

// One changed writable field: the record, its mapping row, and the property's new value in the
// record's own units. What a target reports and a write-back commits.
struct WriteBackChange {
  Id128 record;
  const schema::MaterializeInfo* mapping = nullptr;
  u32 row = 0;  // index into mapping->fields
  // Set by a `WriteBackSource` alone: the document's own value of this row stands, so nothing is
  // written to it, the target's change neither, and `value` is not read.
  bool leave = false;
  JsonValue value;
};

// Why a row goes back to the target (`MaterializeTarget::put_back`).
enum class PutBack : u8 {
  Refused,  // the document refused the flush: say it again at the next one
  Edited,   // the document's own value stands: say no more of it until it is asked for or read
  Ask,      // a row given back as `Edited`, whose record has been changed or read since: say it
};

// What the world the driver materializes into can take and give back, as function pointers so
// this module does not depend on the entity store (ADR-0028 decision 7). `domain/ecs` provides one
// (`ecs::RecordMaterializer::target()`); a test provides a fake.
struct MaterializeTarget {
  void* context = nullptr;
  const char* name = nullptr;  // "ecs"; null means the world has no entity store at all
  // Whether the world has this component registered. A mapping naming one it lacks is skipped
  // whole, with the component's name in the report, rather than half made.
  bool (*has_component)(void* context, const schema::TypeInfo& component) = nullptr;
  // The live runtime handle for a persistent id, valid for the call; null when nothing holds it.
  EntityHandle (*resolve)(void* context, const Id128& id) = nullptr;
  // Appends every writable field whose value changed since it was last materialized or collected,
  // sorted by (record id, row), and takes those values as the new baseline.
  void (*collect_writeback)(void* context, Vector<WriteBackChange>& out) = nullptr;
  // Of a row the last `collect_writeback` reported, whether the document's `value` is still the
  // baseline that report replaced: what the world last read from the document or wrote to it. False
  // means somebody edited the property since. A target without this and `put_back` has every change
  // it reports written, whatever the document holds (docs/subsystems/sim.md, "Write-back").
  bool (*knew)(void* context, const Id128& record, u32 row, const JsonValue& value) = nullptr;
  // Of such a row, that the document did not take it: the baseline is again what it was before the
  // report. After `Refused` the next `collect_writeback` compares the row whether or not anything
  // wrote it; after `Edited` none reports it, whatever the world does to it, until the record is
  // materialized or let go or `Ask` says the document has changed, which is what makes a flush over
  // an edit nobody reads cost no value and no question. A row that was not reported (for `Ask`, not
  // given back as `Edited`) is ignored.
  void (*put_back)(void* context, const Id128& record, u32 row, PutBack why) = nullptr;
};

// One write-back flush: the transaction the document receives, and the per-record changes behind
// it for whoever logs them.
struct WriteBackBatch {
  SimTick tick;
  GameTime time;
  doc::Attribution attribution;
  Vector<doc::Command> commands;    // one SetProperty per change, in (record id, row) order
  Vector<WriteBackChange> changes;  // the same order
};

// Where a flush goes. The host commits it to the session — journal, save, and an event in the
// store's log when the document has one — and a test applies it to a `doc::Document`. Returns
// false when the document refused it; the batch is then counted as refused, and what it said is
// collected afresh by the next flush that is made (`MaterializeTarget::put_back`,
// `WriteBackSource::settled`).
struct WriteBackSink {
  void* context = nullptr;
  bool (*commit)(void* context, const WriteBackBatch& batch) = nullptr;
};

// **Records the document has not caught up with** (docs/subsystems/sim.md, the section of that
// name). A record is filed under the tile its document puts it in, and the document learns where a
// record is at the record's next write-back; but a capability whose records move by a rule of their
// own knows sooner. A resident's routine walks it home from a tile nobody simulates while its
// record still says work, and brought in by its record's tile alone it would wait there until that
// tile came in. A source says where such records are now, and the driver files and brings them in
// by it:
//
// - a pass of a tile also takes the live records the source places in that tile, and files every
//   record it meets that the source places in a live tile under that tile, so what a sequence of
//   passes leaves held, and where, depends on the live tiles and not on the order they came in;
// - `materialize_arrivals` brings in the records the source reports as having arrived in a live
//   tile since the last call — between ticks, as every call of the driver is.
//
// "Live" is the driver's own word: a tile it has passed and not let go of (`tile_live`). The
// source hears both ends (`tile_in`, `tile_out`), because what it reports depends on them. A driver
// with no source behaves exactly as it did before sources existed.
struct TileSource {
  void* context = nullptr;
  const char* name = nullptr;
  // Where record `id` is now by the source's rule: true with its tile for a record the source
  // places, false for one it does not (which is where the document files it).
  bool (*where)(void* context, const doc::Document& document, const Id128& id,
                doc::TileCoord& out) = nullptr;
  // A pass of `tile` begins, and the tile is live from now: appends the live records the source
  // places in it, whether or not the document files them there.
  void (*tile_in)(void* context, const doc::Document& document, doc::TileCoord tile,
                  Vector<Id128>& out) = nullptr;
  // The tile is let go (`dematerialize` of its scope, or `dematerialize_all`), before what is
  // filed under it is: not live from now.
  void (*tile_out)(void* context, doc::TileCoord tile) = nullptr;
  // Appends the records the source placed in a live tile since the last call.
  void (*arrivals)(void* context, Vector<Id128>& out) = nullptr;
};

// **What the world knows of a record it does not hold** (docs/subsystems/sim.md, "Write-back"). The
// target reports the writable fields of the components it holds; a capability that keeps something
// true of a record with no entity — a resident sent somewhere by an event while its tile is not
// simulated — has no component to change, and says it here instead, at the same flush, into the
// same transaction, through the same `@writeback` rows of the record's mapping.
//
// `collect` appends the changes the document has yet to hear of. It names rows of the record's own
// mapping that carry `@writeback`, of records the target does not hold: a held record's changes are
// its components'. Order does not matter (the driver sorts), and a record that has left the
// document since is dropped rather than refusing the batch.
//
// `settled` ends the flush `collect` answered: `committed` true when the document has taken what
// was said (or there was nothing to commit), false when the sink refused the transaction. **A
// source forgets a change there and not in `collect`**, since nothing else in the world holds it:
// after a refusal it says the same again at the next flush that is made, and while the document
// goes on refusing one is made half as often each time (`writeback_every` below). It may then
// name a held record too; a row the target reports as well is written once, as the source has it. A
// source with no `settled` forgets in `collect`, and loses what is refused.
//
// `look` begins the flush, before the target or any source is asked: the document as the
// transaction will find it, which may have been edited since the world last read it. A source that
// finds there a value newer than what it has to say answers the row with `leave` in its `collect`,
// and the document keeps its own, also over a change of the target's to that row (roadmap S141).
// Nothing is materialized by it: the world reads the edit at its next pass, like any other.
struct WriteBackSource {
  void* context = nullptr;
  const char* name = nullptr;
  void (*collect)(void* context, Vector<WriteBackChange>& out) = nullptr;
  void (*settled)(void* context, bool committed) = nullptr;
  void (*look)(void* context, const doc::Document& document) = nullptr;
};

// **Which records the world may hold at all, for now** (docs/subsystems/sim.md, "A gate"). A record
// the document has and the world is not to show — a thing of a layer a game has switched off
// (docs/subsystems/world.md, "A layer a game can switch"; roadmap W412) — is live in the document
// and has no entity. The driver is the only caller that turns records into entities, so the
// question is asked here: `admits` says whether record `id` may have one now, as a function of the
// document and of the owner's own state. A refused record is skipped as `SwitchedOff`, and one the
// driver holds when a pass meets it is let go.
//
// It is asked of every record a pass looks at, and of every record let go that the document still
// has, whoever lets it go — a pass, or a caller's tile, ids or everything — since a refused one
// goes as `LeaveReason::Removed`. So `context` has to be alive at any let-go, not at a pass alone,
// until the gate is taken off. No pass goes looking for a changed answer: an owner whose answer
// changes says which records it changed for (`Materializer::regate`, which asks it of those). It
// must not call the driver.
struct MaterializeGate {
  void* context = nullptr;
  const char* name = nullptr;  // what a skip's detail says
  bool (*admits)(void* context, const doc::Document& document, const Id128& id) = nullptr;
};

struct MaterializeConfig {
  // The tier records are materialized at: LOD2 by default, as [05
  // §5.5](../../../docs/plan/05-simulation.md#55-reconciliation-when-a-tile-activates) step 4 has
  // it, promoted from there by observer distance. A host with no observer (a headless run) asks for
  // LOD0.
  u8 tier = 2;
  // How often, in ticks, the write-back system commits what changed; 0 commits only on an explicit
  // `flush_writeback()`. A document that refuses is asked again after 2 of these, then 4, up to 64,
  // and at every one again after a flush that is not refused.
  u32 writeback_every = 1;
  // How many skipped records a report lists by id; the counts are always complete.
  u32 max_listed_skips = 64;
};

// One record type a call met.
struct MaterializedType {
  std::string type;
  bool mapped = false;
  u32 records = 0;       // live records of the type the call looked at
  u32 materialized = 0;  // of those, the ones that have an entity after the call
  u32 skipped = 0;
  SkipReason reason = SkipReason::NoMapping;  // the first reason a record of the type was skipped
  std::string detail;                         // e.g. the component the world does not have
};

struct SkippedRecord {
  Id128 id;
  std::string type;
  SkipReason reason = SkipReason::NoMapping;
};

// What one call did.
struct MaterializeReport {
  bool full = false;  // compared every live record in scope, rather than following the feed
  u64 revision = 0;   // the document revision the world now reflects
  u32 visited = 0;    // live records in scope the call looked at
  u32 created = 0;
  u32 updated = 0;
  u32 unchanged = 0;  // looked at by a full pass and left alone: same revision as held
  u32 dematerialized = 0;
  u32 relinked = 0;  // held records materialized again because their parent now is
  u32 skipped = 0;
  // Records filed under a live tile a source places them in rather than the one the document files
  // them under: created there, or held and refiled there.
  u32 placed = 0;
  u32 live = 0;                    // entities the driver holds after the call
  u32 orphans = 0;                 // held records whose document parent has no entity
  Vector<MaterializedType> types;  // by type name
  Vector<SkippedRecord> skips;     // the first `max_listed_skips`, in walk order
  f64 ms = 0;
};

// A held record whose document tile is no longer the tile it is filed under: the world moved it
// and a write-back told the document (`Materializer::take_moved`).
struct TileMove {
  Id128 id;
  doc::TileCoord from;  // the tile it is filed under
  doc::TileCoord to;    // the tile the document now puts it in
  bool from_tiled = false;
  bool to_tiled = false;
};

// Cumulative over the driver's life. `hook_calls` is the number that proves an unchanged record
// costs nothing: it moves only when a record is handed to the hooks.
struct MaterializeStats {
  u64 hook_calls = 0;
  u64 created = 0;
  u64 updated = 0;
  u64 dematerialized = 0;
  u64 full_passes = 0;
  u64 incremental_passes = 0;
  u64 writeback_flushes = 0;
  u64 writeback_fields = 0;
  u64 writeback_refused = 0;
};

class Materializer {
 public:
  explicit Materializer(SimScheduler& scheduler, const MaterializeConfig& config = {});
  ~Materializer();
  ENGINE_NON_COPYABLE(Materializer);

  void set_target(const MaterializeTarget& target) noexcept {
    target_ = target;
    left_.clear();  // rows the target before it keeps quiet
  }
  void set_writeback_sink(const WriteBackSink& sink) noexcept { sink_ = sink; }
  const MaterializeConfig& config() const noexcept { return config_; }
  void set_writeback_every(u32 ticks) noexcept { config_.writeback_every = ticks; }

  // Registers the write-back as a system in the scheduler's table, at `TickPhase::Persist` — the
  // declared phase (03 §3.5's persistence flush) — so it runs after every other phase of the tick
  // has written what it writes. Call once, before the first `step()`.
  void install_writeback();

  // Materializes `scope` of `document` into the world: creates what is new, updates what changed,
  // dematerializes what went. The first call, and any call the change feed cannot answer, is a full
  // pass; later whole-document calls follow the feed. The document must outlive the driver's use
  // of it (write-back reads it); it is the one it was last called with. The hooks hear of a record
  // it lets go as `Removed`, unless it is where the world itself put it (`LeaveReason`); one the
  // gate refuses is `Removed` whoever lets go of it.
  MaterializeReport materialize(const doc::Document& document,
                                const MaterializeScope& scope = MaterializeScope::whole());

  // Dematerializes everything the driver holds, deepest first. Returns how many. This and the two
  // below tell the hooks `Unloaded` of every record the document still has, and `Removed` of one
  // that was deleted before any pass had seen it go.
  u32 dematerialize_all();

  // Dematerializes what the driver holds **filed under `scope`** — the records a tile pass of that
  // tile materialized, deepest first — and leaves everything else as it is: the mirror of
  // `materialize(document, MaterializeScope::of_tile(t))`, which a tile that goes inactive needs
  // (docs/subsystems/world.md). A child held under another tile whose parent this drops becomes an
  // orphan, and is relinked when the parent comes back, as a deletion would leave it. The whole
  // scope is `dematerialize_all()`. Returns how many.
  u32 dematerialize(const MaterializeScope& scope);
  // The ids held under `scope`, sorted: what a tile's snapshot writes before the tile goes.
  void held(const MaterializeScope& scope, Vector<Id128>& out) const;

  // **Records the world moved between tiles** (docs/subsystems/sim.md, "Records that move"). A tile
  // pass files a record under the tile it is in when it is materialized; when a system then moves
  // it and a write-back commits the move, the document files it under another tile while this
  // driver still has it under the first. Which of the two is right is the world's to say — whether
  // the new tile is live is the tile ring's knowledge, not the driver's — so the driver only
  // reports it: every held record a write-back wrote since the last call whose document tile is not
  // the one it is filed under, sorted by id, and forgets them. The world then files each under its
  // new tile (`refile`) or lets it go (`dematerialize(ids)`), which is what keeps the runtime world
  // a function of the document and the live tiles rather than of the way it got there (03 §3.4) —
  // and so a world loaded from a save the same world as the run that never stopped.
  void take_moved(Vector<TileMove>& out);
  // Files a held record under the tile the document now puts it in (`tiled` false: in none).
  // False when the driver does not hold it.
  bool refile(const Id128& id, bool tiled, doc::TileCoord tile);
  // Dematerializes these held records, deepest first; an id the driver does not hold is ignored.
  // Returns how many went.
  u32 dematerialize(std::span<const Id128> ids);

  // **Records the document has not caught up with** (`TileSource` above). Registers a source; the
  // first registered that places a record decides where it is. A registration point added to this
  // driver for the npc capability's schedule index (docs/subsystems/sim.md): the only caller that
  // brings records in by tile is this driver, so the only place a capability can say "this record
  // is in that tile now" without editing the ring or the scheduler is here.
  void add_tile_source(const TileSource& source);
  // Registers a source of write-back changes for records the target does not hold
  // (`WriteBackSource` above). A driver with none flushes exactly what its target reports.
  void add_writeback_source(const WriteBackSource& source);
  // Whether this driver has passed `tile` and not let go of it since.
  bool tile_live(doc::TileCoord tile) const noexcept;
  // Brings in the records the sources report as having arrived in a live tile since the last call,
  // filed under that tile, parents before children and then by id. A record the driver already
  // holds, or whose tile is no longer live, is left alone. Between ticks: the world's document
  // consumer calls it when it settles (docs/subsystems/world.md, "Records that move").
  MaterializeReport materialize_arrivals(const doc::Document& document);

  // **A gate** (`MaterializeGate` above). One; an empty one takes it off. Setting it asks nothing:
  // what the driver already holds is asked again by `regate`, or by the next full pass that meets
  // it. A driver with no gate runs exactly the branches it ran before gates existed.
  void set_gate(const MaterializeGate& gate) noexcept { gate_ = gate; }
  bool gated() const noexcept { return gate_.admits != nullptr; }
  // Asks the gate again about `ids`, the records its owner's answer changed for: a held one it now
  // refuses is let go, as `Removed`, and one it now admits is brought in where `scope` covers it
  // (`Live` for a streamed world, so that a record of a tile nobody simulates waits for that tile's
  // pass; `Whole` otherwise). What goes goes first, deepest first, and only then does anything
  // come, parents before children, so two records that stand in for each other are never both in
  // the world. A held record it still admits is left as it is, edited since or not: the feed is a
  // pass's. An id the document no longer has is ignored. Between ticks.
  MaterializeReport regate(const doc::Document& document, std::span<const Id128> ids,
                           const MaterializeScope& scope = MaterializeScope::whole());

  // One write-back flush: collects the changed writable fields and commits them through the sink
  // as one transaction. The Persist system calls it at the cadence; a host calls it when a run ends
  // so the document says where the world stopped. Returns the fields written.
  u32 flush_writeback(SimTick tick, GameTime time);

  u32 live() const noexcept { return held_.size(); }
  bool holds(const Id128& id) const noexcept { return held_.contains(id); }
  // The document revision the world reflects.
  u64 revision() const noexcept { return revision_; }
  const MaterializeStats& stats() const noexcept { return stats_; }
  // The ids the last call handed the hooks, in the order it handed them: what the order rule is
  // tested against.
  std::span<const Id128> last_order() const noexcept { return {order_.data(), order_.size()}; }
  // FNV-1a over `last_order()`'s bytes: two runs over one document agree on it, and a test pins it.
  u64 last_order_hash() const noexcept;

 private:
  // What the driver keeps per record it materialized. No runtime handle: that would outlive the
  // call that produced it (ADR-0028 seam 3), so a hook that needs one is handed `resolve(id)`.
  struct Held {
    u64 revision = 0;  // the document revision the entity reflects
    u64 seen_pass = 0;
    const schema::MaterializeInfo* mapping = nullptr;
    Id128 parent;
    u32 depth = 0;
    u32 slot = 0;  // its place in the list of what is filed where it is (`filed_`)
    doc::TileCoord tile;
    bool tiled = false;
    bool parent_linked = false;
  };
  // A row left to an edit, and the document's revision of its record when that was decided.
  struct Left {
    Id128 record;
    u64 revision = 0;
    u32 row = 0;
  };
  enum class Verdict : u8 { Skipped, Candidate };
  struct Candidate {
    Id128 id;
    u32 depth = 0;
    const schema::MaterializeInfo* mapping = nullptr;
    doc::TileCoord tile;  // where it is filed: `filing_of`
    bool tiled = false;
    bool placed = false;  // a source placed it in a live tile the document does not file it under
  };
  struct MappingState {
    const schema::MaterializeInfo* info = nullptr;
    Vector<JsonValue> defaults;  // the record type's default per row
    u64 checked_pass = 0;        // the pass `usable`/`clear`/`missing` were computed in
    bool usable = false;
    bool clear = false;  // usable, and no gate is set: nothing more to ask of a record of the type
    std::string missing;
  };

  static void writeback_tick(SystemContext& context, Batch batch);

  MappingState& mapping_state(const schema::MaterializeInfo& info);
  // True when a record of the mapping needs no more looking at: the world can hold it and no gate
  // is set. False otherwise, `state.usable` telling the two apart.
  bool check_mapping(MappingState& state, SkipReason& reason);
  // Whether the gate refuses the record now. The one place the gate is asked.
  bool switched_off(const doc::Document& document, const Id128& id) const {
    return gate_.admits != nullptr && !gate_.admits(gate_.context, document, id);
  }
  // Classifies one live record of the call's scope — the caller found it there, from the document's
  // tile index or its live list — as skipped (counted with its reason) or a candidate for the
  // hooks, filed where `filing_of` says.
  Verdict classify(const doc::Document& document, const Id128& id, MaterializeReport& report,
                   Candidate& out);
  // Where a record is filed: the live tile a source places it in, or else the document's tile for
  // it (its defining record's, from the tile index), or none.
  void filing_of(const doc::Document& document, const Id128& id, Candidate& out);
  u32 depth_of(const doc::Document& document, const Id128& id);
  void count_type(MaterializeReport& report, std::string_view type, bool mapped, bool materialized,
                  const SkipReason* reason, std::string_view detail);
  void skip(MaterializeReport& report, const Id128& id, std::string_view type, bool mapped,
            SkipReason reason, std::string_view detail);
  // Hands one record to the hooks. False when no hook gave it a runtime existence. A relink is
  // counted on its own, not as a creation or an update.
  bool materialize_one(const doc::Document& document, const Candidate& candidate,
                       MaterializeReport& report, bool relink);
  // `by_pass`: a pass over the document, or `regate`, found them gone, rather than a caller letting
  // go of them.
  void dematerialize_ids(Vector<Id128>& ids, MaterializeReport& report, bool by_pass);
  // What the hooks are told of one of them. Read while `held_` still has it.
  LeaveReason leave_reason(const Id128& id, bool by_pass) const;
  void relink_orphans(const doc::Document& document, MaterializeReport& report);
  // Takes out of `changes_`, while they are the target's alone, those to a property somebody edited
  // since the world last read or wrote it, and has the target put them back: the edit stands.
  void leave_edits();
  bool edited_since(const WriteBackChange& change);
  // Has the target say again the rows left to an edit whose record the document has changed since,
  // and forgets those the world has read or let go. The rest are as they were: no question.
  void ask_again();
  bool in_scope(const MaterializeScope& scope, bool tiled, doc::TileCoord tile) const noexcept;
  // What is filed under one tile, or under none (`tiled` false); null when nothing is and `create`
  // is false.
  Vector<Id128>* filing(bool tiled, doc::TileCoord tile, bool create);
  // The ids filed under a tile or the untiled scope (not the whole one), appended to `out`.
  void filed_in(const MaterializeScope& scope, Vector<Id128>& out);
  // A held record into, and out of, the list of where it is filed. Every change of `Held::tile` or
  // `tiled`, and every insertion into and erasure from `held_`, goes through these two.
  void file(const Id128& id, Held& held);
  void unfile(const Held& held);

  SimScheduler* scheduler_ = nullptr;
  MaterializeConfig config_;
  MaterializeTarget target_;
  WriteBackSink sink_;
  MaterializeGate gate_;
  const doc::Document* document_ = nullptr;
  u64 revision_ = 0;
  bool synced_ =
      false;  // a whole-document pass has run, so the feed can be followed from revision_
  // The same for the live scope: a live pass has run, so the next follows the feed from here.
  u64 live_revision_ = 0;
  bool live_synced_ = false;
  u64 pass_ = 0;

  HashMap<Id128, Held> held_;
  // The held records by where they are filed — per tile (keyed as the tile's x and y in one word)
  // and the untiled ones — in no particular order: what a tile's pass looks through for the records
  // that left it, and what a tile's let-go and `held(scope)` take, so that none of the three walks
  // everything held to find one tile's records.
  HashMap<u64, Vector<Id128>> filed_;
  Vector<Id128> filed_untiled_;
  // Records the document has not caught up with: the sources, the tiles passed and not let go of
  // (keyed as `filed_` is), and a pass's scratch for what the sources place in its tile.
  Vector<TileSource> sources_;
  Vector<WriteBackSource> writeback_sources_;
  Vector<Left> left_;
  HashSet<u64> live_tiles_;
  Vector<Id128> claims_;
  Vector<MappingState> mappings_;
  HashMap<const schema::MaterializeInfo*, u32> mapping_index_;
  HashMap<Id128, u32> depth_cache_;  // per call
  Vector<Id128> order_;
  Vector<Candidate> candidates_;
  Vector<const JsonValue*> values_;
  Vector<Id128> scratch_ids_;
  Vector<Id128> chain_;
  Vector<Id128> gone_;
  Vector<EntityHandle> handles_;
  Vector<Id128> orphans_;
  Vector<WriteBackChange> changes_;
  // Held records a write-back wrote since the last `take_moved`: bounded by what is held.
  HashMap<Id128, u8> written_;
  // From a refused write-back until the next flush that is not refused: whether the log has heard
  // of it, and when the write-back system asks again (`retry_wait_` in due flushes).
  bool refusing_ = false;
  u32 retry_wait_ = 1;
  u64 retry_tick_ = 0;
  MaterializeStats stats_;
};

// The driver as the free function the plan's sentence names: `sim::materialize(document, world,
// scope)`, where the world is the `Materializer` that holds what was materialized before.
MaterializeReport materialize(const doc::Document& document, Materializer& world,
                              const MaterializeScope& scope = MaterializeScope::whole());

}  // namespace engine::sim
