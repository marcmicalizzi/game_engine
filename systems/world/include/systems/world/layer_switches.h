#pragma once

// A layer a game can switch (docs/subsystems/world.md, the section of that name; roadmap W412): the
// document's `engine.world.LayerSwitch` records, the state a running game leaves each in, and the
// change of it taken by the world. A village before a fire and after it is two layers of one
// document with a switch each; the document holds both, always, and the world holds the side that
// is shown.
//
// **Where each part lives.** Which layers can be switched is authored, a record like any other. The
// state is the world's, not the document's: one projection and one event a change in its store, so
// a save and `state_hash` have it with nothing added to either, and no command ever reaches the
// document. What follows it is whatever is made from entities: the driver asks this class whether
// a record may have one (`sim::MaterializeGate`).
//
// **A switch covers what its layer defines** (`doc::ResolvedObject::defining_layer`). A property
// the layer sets on another layer's object still composes, hidden or not.
//
// **It costs a world without one nothing.** The gate is set only while a layer is hidden, so a
// document with no switch, or with every switch shown, is walked as if this class did not exist.
//
// Between ticks, from the thread that steps the scheduler; `request` alone is for a system.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/time/time.h>
#include <domain/doc/document.h>
#include <domain/sim/door.h>
#include <domain/sim/materialize.h>
#include <foundation/store/event_log.h>
#include <systems/world/document_tiles.h>
#include <systems/world/tile_ring.h>
#include <systems/world/tile_store.h>

#include <schemas/world_layers.h>
#include <span>
#include <string>
#include <string_view>

namespace engine::world {

inline constexpr const char* k_layer_switch_type = "engine.world.LayerSwitch";

// The store tile the switches' states and events are filed under: beside `k_door_tile`, and like it
// one no world reaches.
inline constexpr store::TileId k_layer_switch_tile = 0x8000'0000'8000'0001ull;

// What the switches work on. The document and the driver are needed; both, and everything else
// named here, outlive the switches.
struct LayerSwitchesBinding {
  const doc::Document* document = nullptr;
  sim::Materializer* driver = nullptr;
  // A streamed world's document consumer and ring: records the world moved are settled before a
  // change (`DocumentTiles::settle`), and a record of a tile that is not live waits for its tile.
  // Both null for a world materialized whole.
  DocumentTiles* document_tiles = nullptr;
  const TileRing* ring = nullptr;
  // Where the state is kept, open. Without one every switch stands as authored and a change is
  // refused, since a save would lose it and say nothing.
  WorldStore* store = nullptr;
};

// One change asked for: the `LayerSwitch` record, and whether its layer is to be shown.
struct LayerChange {
  Id128 record;
  bool shown = true;
};

// What one call did.
struct LayerSwitchReport {
  u32 switched = 0;              // switches whose state changed
  sim::MaterializeReport world;  // what the driver let go and brought in for them
};

struct LayerSwitchesStats {
  u64 switched = 0;
  u64 refused = 0;   // calls refused, whole
  u64 replayed = 0;  // calls a replay's door handed over and this took
};

class LayerSwitches {
 public:
  LayerSwitches() = default;
  ~LayerSwitches();
  ENGINE_NON_COPYABLE(LayerSwitches);

  // Reads the document's switches and the store's states, and hides what is hidden. After the store
  // is open and **before the world's first pass**, a load's included, or a hidden side is made and
  // then let go. Walks the document's live records once. False, with a sentence, when a switch does
  // not read or asks for a `SwitchTiming` that is not built, two switches name one layer, or a
  // state in the store does not read; nothing is then bound and every layer is shown, both sides of
  // a place at once, so a host does not go on into the world. A switch whose layer the document does not have is kept, does
  // nothing, and is said once in the log.
  bool bind(const LayerSwitchesBinding& binding, std::string& error);
  // Takes the gate off the driver and forgets everything. Lets go of nothing and brings in nothing.
  void unbind();

  // Follows the document's own edits of its switches: one made, deleted or authored otherwise since
  // the last call. A host calls it before each pass that reads the document's edits. It costs the
  // edits (the change feed), or one walk when the feed cannot say. A layer whose state is another
  // one for it changes in the world as `apply` changes one. False when what the document now says
  // is refused as `bind` refuses it, or its write-back is refused; the switches are then as they
  // were, and the next call reads again.
  bool refresh(SimTick tick, GameTime time, LayerSwitchReport& report, std::string& error);

  // The switch a game calls by `name`, the first by id when two share it; null when there is none.
  // Good until the next `bind`, `unbind` or `refresh`.
  const Id128* find(std::string_view name) const noexcept;
  // Whether the switch's layer is shown now. True for a record that is no switch.
  bool shown(const Id128& record) const noexcept;
  u32 size() const noexcept { return switches_.size(); }

  // **Changes switches, all of `changes` or none**, between the tick `tick` and the next: both it
  // and `time` are the scheduler's. In this order: what cannot be done is refused with a sentence,
  // and a change to the state a switch already has is dropped (with none left, nothing at all is
  // done); the write-back is flushed, so that what the world did to a thing about to go is in the
  // document, and a refused flush refuses the call; the records the world moved are settled; the
  // events and the states go into the store in one transaction, which refuses the call when it
  // fails; and only then does the world change, what goes first (`sim::Materializer::regate`).
  // `origin` is the event's: `Deterministic` for what the simulation computed.
  bool apply(std::span<const LayerChange> changes, SimTick tick, GameTime time,
             store::EventOrigin origin, LayerSwitchReport& report, std::string& error);

  // **From outside the simulation** (a player's choice, a client's call): `apply`, and the whole
  // call as one `Between` entry of `door`, which a replay applies again at its tick
  // (`door_handler`). Refused while the door replays: the record says when it happened.
  bool apply_through(sim::Door& door, sim::DoorOrigin origin, std::span<const LayerChange> changes,
                     SimTick tick, GameTime time, LayerSwitchReport& report, std::string& error);
  static u32 door_kind() noexcept;
  // For `Door::on(door_kind(), ...)`. A call that is refused in a replay is logged as an error: the
  // replay is not the run from there on.
  sim::DoorHandler door_handler() noexcept;

  // **From a system** (a fire that spreads), inside a tick: kept until the host's
  // `apply_requested`, the last one asked of a switch standing. It is computed, so it goes through
  // no door. The system declares `writes_resources = sim::resource_mask("world.layer_switches")`.
  void request(const Id128& record, bool shown);
  // Applies what was asked for, together, with the origin `Deterministic`. After every step and
  // before the ring's update, so that nothing is waiting when a save is taken. The requests are
  // gone afterwards, refused or not.
  bool apply_requested(SimTick tick, GameTime time, LayerSwitchReport& report, std::string& error);

  const LayerSwitchesStats& stats() const noexcept { return stats_; }

 private:
  struct Switch {
    Id128 record;
    LayerSwitch authored;
  };

  static bool admits(void* context, const doc::Document& document, const Id128& id);
  static void replay(void* context, const sim::DoorEntry& entry, std::span<const u8> payload);

  bool read_states(Vector<LayerSwitchState>& out, std::string& error) const;
  // The switches among `ids`, in id order.
  bool read_switches(std::span<const Id128> ids, Vector<Switch>& out, std::string& error) const;
  const Switch* find_switch(const Id128& record) const noexcept;
  bool shown_now(const Switch& s) const noexcept;
  void hidden_layers(const Vector<Switch>& switches, Vector<std::string>& out) const;
  // What of `changes` is a change; false with a sentence when the call cannot be taken.
  bool plan(std::span<const LayerChange> changes, Vector<LayerChange>& wanted,
            std::string& error) const;
  bool flush_world(SimTick tick, GameTime time, std::string& error);
  store::Status write(std::span<const LayerChange> changes, SimTick tick, GameTime time,
                      store::EventOrigin origin);
  // Makes `hidden` what is hidden: the gate, and the records the layers that differ define.
  void hide(Vector<std::string>&& hidden, sim::MaterializeReport& report);

  LayerSwitchesBinding binding_;
  Vector<Switch> switches_;          // by record
  Vector<LayerSwitchState> states_;  // the store's, a switch the document no longer has included
  Vector<std::string> hidden_;       // the layers that are hidden: what the gate reads
  Vector<LayerChange> requested_;
  u64 revision_ = 0;  // the document revision the switches were read at
  LayerSwitchesStats stats_;
};

}  // namespace engine::world
