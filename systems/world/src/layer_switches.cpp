// A layer a game can switch (layer_switches.h; world.md, "A layer a game can switch").
#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/log/log.h>
#include <core/schema/json_reflect.h>
#include <core/schema/materialize.h>
#include <foundation/store/database.h>
#include <systems/world/layer_switches.h>

#include <algorithm>
#include <utility>

namespace engine::world {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_world_layers, "world.layers");

u32 state_kind() noexcept {
  static const u32 kind =
      schema::stable_type_id(schema::type_of<LayerSwitchState>().qualified_name);
  return kind;
}

u32 event_kind() noexcept {
  static const u32 kind = schema::stable_type_id(schema::type_of<LayerSwitched>().qualified_name);
  return kind;
}

std::string hex_of(const Id128& id) {
  char text[Id128::k_hex_length + 1];
  id.to_hex(text);
  return std::string(text);
}

std::string quoted_name(const std::string& name) { return "'" + name + "'"; }

std::span<const u8> bytes_of(const std::string& text) noexcept {
  return std::span<const u8>(reinterpret_cast<const u8*>(text.data()), text.size());
}

template <class T>
bool decode(std::span<const u8> bytes, T& out) {
  JsonValue json;
  const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  if (!parse_json(text, json).ok) return false;
  schema::ReadContext ctx;
  return schema::from_json(out, json, ctx) && ctx.ok();
}

// The layer that defines `id`: the strongest whose record of it carries a type, which is the rule
// the document's own index keeps (`doc::ResolvedObject::defining_layer`), read without the property
// map `resolve` builds.
bool defining_layer(const doc::Document& document, const Id128& id, u32& out) {
  bool found = false;
  document.visit_records(id, [&](u32 layer, const doc::ObjectRecord& record) {
    if (record.type.empty()) return;
    out = layer;
    found = true;
  });
  return found;
}

bool holds(const Vector<std::string>& names, const std::string& name) noexcept {
  return std::find(names.begin(), names.end(), name) != names.end();
}

}  // namespace

// ---- the gate -----------------------------------------------------------------------------------

LayerSwitches::~LayerSwitches() { unbind(); }

bool LayerSwitches::admits(void* context, const doc::Document& document, const Id128& id) {
  const auto* self = static_cast<const LayerSwitches*>(context);
  u32 layer = 0;
  if (!defining_layer(document, id, layer)) return true;
  // By name, not by an index kept from the last read: a layer added or removed moves the indices,
  // and the hidden layers are few.
  return !holds(self->hidden_, document.layer(layer).name());
}

void LayerSwitches::hide(Vector<std::string>&& hidden, sim::MaterializeReport& report) {
  // The layers that are in one list and not in the other: shown now, or hidden now.
  Vector<std::string> changed;
  for (const std::string& layer : hidden) {
    if (!holds(hidden_, layer)) changed.push_back(layer);
  }
  for (const std::string& layer : hidden_) {
    if (!holds(hidden, layer)) changed.push_back(layer);
  }
  hidden_ = std::move(hidden);
  sim::Materializer& driver = *binding_.driver;
  driver.set_gate(hidden_.empty()
                      ? sim::MaterializeGate{}
                      : sim::MaterializeGate{this, "world.layer_switches", &LayerSwitches::admits});
  // Before the world's first pass there is nothing to change: that pass asks the gate itself.
  if (changed.empty() || driver.stats().full_passes == 0) return;
  const doc::Document& document = *binding_.document;
  Vector<Id128> ids;
  for (const std::string& name : changed) {
    const i32 index = document.find_layer(name);
    if (index < 0) continue;
    const u32 layer = static_cast<u32>(index);
    for (const Id128& id : document.layer(layer).records().keys()) {
      u32 defines = 0;
      if (defining_layer(document, id, defines) && defines == layer) ids.push_back(id);
    }
  }
  report = driver.regate(document, ids,
                         binding_.ring != nullptr ? sim::MaterializeScope::live()
                                                  : sim::MaterializeScope::whole());
}

// ---- reading ------------------------------------------------------------------------------------

bool LayerSwitches::read_states(Vector<LayerSwitchState>& out, std::string& error) const {
  out.clear();
  if (binding_.store == nullptr) return true;
  if (!binding_.store->is_open()) {
    error = "the world's store is not open, so the state of its layer switches cannot be read";
    return false;
  }
  struct Read {
    Vector<LayerSwitchState>* states = nullptr;
    bool bad = false;
  };
  Read read;
  read.states = &out;
  const store::Status status = binding_.store->log().projections_by_tile(
      k_layer_switch_tile,
      [](const store::ProjectionRecord& row, void* user) {
        auto* r = static_cast<Read*>(user);
        if (row.kind != state_kind()) return;
        LayerSwitchState state;
        if (!decode(row.blob, state)) {
          r->bad = true;
          return;
        }
        r->states->push_back(state);
      },
      &read);
  if (status != store::Status::Ok) {
    error = std::string("the state of the layer switches was not read from the store: ") +
            store::status_name(status);
    return false;
  }
  if (read.bad) {
    error = "the store holds a state of a layer switch that does not read";
    return false;
  }
  return true;
}

bool LayerSwitches::read_switches(std::span<const Id128> ids, Vector<Switch>& out,
                                  std::string& error) const {
  out.clear();
  const doc::Document& document = *binding_.document;
  for (const Id128& id : ids) {
    if (document.type_of(id) != std::string_view(k_layer_switch_type) || !document.exists(id))
      continue;
    doc::ResolvedObject resolved;
    if (!document.resolve(id, resolved)) continue;
    JsonValue json = JsonValue::object();
    for (auto [name, value] : resolved.properties)
      json.set(name, *value);
    Switch read;
    read.record = id;
    schema::ReadContext ctx;
    if (!schema::from_json(read.authored, json, ctx) || !ctx.ok()) {
      error = "the layer switch " + hex_of(id) + " does not read";
      if (!ctx.diagnostics.empty())
        error += ": " + ctx.diagnostics[0].path + ": " + ctx.diagnostics[0].message;
      return false;
    }
    // A policy that is not built is refused here, where a switch is read, and not where one is
    // changed: an author's edit reaches a layer by `refresh` as a game's call does by `apply`, and
    // a policy kept on one of the two roads is one nobody can rely on.
    switch (read.authored.timing) {
      case SwitchTiming::AtOnce: break;
      case SwitchTiming::OnceLeft:
        error = "the switch " + quoted_name(read.authored.name) +
                " asks for OnceLeft, a change only once the player has left, which is not built: "
                "AtOnce is";
        return false;
    }
    out.push_back(std::move(read));
  }
  std::sort(out.begin(), out.end(),
            [](const Switch& a, const Switch& b) { return a.record < b.record; });
  for (u32 i = 0; i < out.size(); ++i) {
    for (u32 j = i + 1; j < out.size(); ++j) {
      if (out[i].authored.layer != out[j].authored.layer) continue;
      error = "the switches " + quoted_name(out[i].authored.name) + " and " +
              quoted_name(out[j].authored.name) + " both name the layer " +
              quoted_name(out[i].authored.layer) + ", and a layer has one switch";
      return false;
    }
  }
  return true;
}

const LayerSwitches::Switch* LayerSwitches::find_switch(const Id128& record) const noexcept {
  for (const Switch& s : switches_) {
    if (s.record == record) return &s;
  }
  return nullptr;
}

bool LayerSwitches::shown_now(const Switch& s) const noexcept {
  for (const LayerSwitchState& state : states_) {
    if (state.record == s.record) return state.shown;
  }
  return s.authored.shown;
}

void LayerSwitches::hidden_layers(const Vector<Switch>& switches, Vector<std::string>& out) const {
  out.clear();
  for (const Switch& s : switches) {
    if (!shown_now(s)) out.push_back(s.authored.layer);
  }
}

bool LayerSwitches::bind(const LayerSwitchesBinding& binding, std::string& error) {
  unbind();
  if (binding.document == nullptr || binding.driver == nullptr) {
    error = "the layer switches need a document and the driver that materializes it";
    return false;
  }
  binding_ = binding;
  Vector<Switch> read;
  if (!read_states(states_, error) || !read_switches(binding.document->objects(), read, error)) {
    unbind();
    return false;
  }
  switches_ = std::move(read);
  revision_ = binding.document->revision();
  for (const Switch& s : switches_) {
    if (binding.document->find_layer(s.authored.layer) >= 0) continue;
    ENGINE_LOG_WARN(log_world_layers, "a layer switch names a layer the document does not have",
                    log::field("switch", s.authored.name), log::field("layer", s.authored.layer));
  }
  Vector<std::string> hidden;
  hidden_layers(switches_, hidden);
  sim::MaterializeReport unused;
  hide(std::move(hidden), unused);
  return true;
}

void LayerSwitches::unbind() {
  if (binding_.driver != nullptr) binding_.driver->set_gate(sim::MaterializeGate{});
  binding_ = LayerSwitchesBinding{};
  switches_.clear();
  states_.clear();
  hidden_.clear();
  requested_.clear();
  revision_ = 0;
}

bool LayerSwitches::refresh(SimTick tick, GameTime time, LayerSwitchReport& report,
                            std::string& error) {
  report = LayerSwitchReport{};
  if (binding_.document == nullptr) return true;
  const doc::Document& document = *binding_.document;
  const u64 revision = document.revision();
  if (revision == revision_) return true;
  // What the feed names, and the switches held: those are all a switch can now be. A feed that does
  // not reach back leaves the walk `bind` made.
  Vector<Id128> changed;
  Vector<Switch> read;
  if (document.changed_since(revision_, changed)) {
    bool any = false;
    Vector<Id128> ids;
    for (const Id128& id : changed) {
      const bool is_one = document.type_of(id) == std::string_view(k_layer_switch_type);
      any = any || is_one || find_switch(id) != nullptr;
      if (is_one) ids.push_back(id);
    }
    if (!any) {
      revision_ = revision;
      return true;
    }
    for (const Switch& s : switches_)
      ids.push_back(s.record);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    if (!read_switches(ids, read, error)) return false;
  } else if (!read_switches(document.objects(), read, error)) {
    return false;
  }
  Vector<std::string> hidden;
  hidden_layers(read, hidden);
  u32 differ = 0;
  for (const std::string& layer : hidden)
    differ += holds(hidden_, layer) ? 0u : 1u;
  for (const std::string& layer : hidden_)
    differ += holds(hidden, layer) ? 0u : 1u;
  if (differ != 0 && !flush_world(tick, time, error)) return false;
  switches_ = std::move(read);
  // Read before the flush, so the feed names what it wrote at the next call, which finds no switch
  // among it.
  revision_ = revision;
  hide(std::move(hidden), report.world);
  report.switched = differ;
  return true;
}

const Id128* LayerSwitches::find(std::string_view name) const noexcept {
  for (const Switch& s : switches_) {
    if (s.authored.name == name) return &s.record;
  }
  return nullptr;
}

bool LayerSwitches::shown(const Id128& record) const noexcept {
  const Switch* s = find_switch(record);
  return s == nullptr || shown_now(*s);
}

// ---- a change -----------------------------------------------------------------------------------

bool LayerSwitches::plan(std::span<const LayerChange> changes, Vector<LayerChange>& wanted,
                         std::string& error) const {
  if (binding_.document == nullptr) {
    error = "the layer switches are bound to no world";
    return false;
  }
  if (binding_.store == nullptr || !binding_.store->is_open()) {
    error = "the world has no store open to keep a switch's state in, and a save would lose it";
    return false;
  }
  const doc::Document& document = *binding_.document;
  for (usize i = 0; i < changes.size(); ++i) {
    const LayerChange& change = changes[i];
    const Switch* s = find_switch(change.record);
    if (s == nullptr || !document.exists(change.record)) {
      error = "the document has no layer switch " + hex_of(change.record);
      return false;
    }
    const std::string name = "the switch " + quoted_name(s->authored.name);
    for (usize j = 0; j < i; ++j) {
      if (!(changes[j].record == change.record)) continue;
      error = name + " is named twice in one call";
      return false;
    }
    if (document.find_layer(s->authored.layer) < 0) {
      error = name + " names the layer " + quoted_name(s->authored.layer) +
              ", which the document does not have";
      return false;
    }
    if (shown_now(*s) != change.shown) wanted.push_back(change);
  }
  return true;
}

bool LayerSwitches::flush_world(SimTick tick, GameTime time, std::string& error) {
  sim::Materializer& driver = *binding_.driver;
  const u64 refused = driver.stats().writeback_refused;
  driver.flush_writeback(tick, time);
  if (driver.stats().writeback_refused != refused) {
    error = "the document refused the world's write-back, which hiding a layer now would lose";
    return false;
  }
  if (binding_.document_tiles != nullptr && binding_.ring != nullptr)
    binding_.document_tiles->settle(*binding_.ring);
  return true;
}

store::Status LayerSwitches::write(std::span<const LayerChange> changes, SimTick tick,
                                   GameTime time, store::EventOrigin origin) {
  store::EventLog& log = binding_.store->log();
  store::Transaction transaction;
  store::Status status = binding_.store->database().begin(transaction, true);
  if (status != store::Status::Ok) return status;
  for (const LayerChange& change : changes) {
    LayerSwitched switched;
    switched.record = change.record;
    switched.shown = change.shown;
    const std::string payload = write_json(schema::to_json(switched));
    store::EventRecord event;
    event.tile = k_layer_switch_tile;
    event.sim_tick = tick.value;
    event.game_time_us = time.us;
    event.type = event_kind();
    event.payload_version = static_cast<u16>(schema::type_of<LayerSwitched>().version);
    event.origin = origin;
    event.subject = change.record;
    event.payload = bytes_of(payload);
    status = log.append(event);
    if (status != store::Status::Ok) return status;

    LayerSwitchState state;
    state.record = change.record;
    state.shown = change.shown;
    state.tick = tick.value;
    const std::string blob = write_json(schema::to_json(state));
    store::ProjectionRecord row;
    row.entity = change.record;
    row.tile = k_layer_switch_tile;
    row.kind = state_kind();
    row.blob = bytes_of(blob);
    status = log.upsert_projection(row);
    if (status != store::Status::Ok) return status;
  }
  return transaction.commit();
}

bool LayerSwitches::apply(std::span<const LayerChange> changes, SimTick tick, GameTime time,
                          store::EventOrigin origin, LayerSwitchReport& report,
                          std::string& error) {
  report = LayerSwitchReport{};
  Vector<LayerChange> wanted;
  if (!plan(changes, wanted, error)) {
    ++stats_.refused;
    return false;
  }
  if (wanted.empty()) return true;
  if (!flush_world(tick, time, error)) {
    ++stats_.refused;
    return false;
  }
  const store::Status status = write(wanted, tick, time, origin);
  if (status != store::Status::Ok) {
    ++stats_.refused;
    error = std::string("the store did not take the layer switch: ") + store::status_name(status);
    return false;
  }
  // Nothing refuses from here.
  for (const LayerChange& change : wanted) {
    LayerSwitchState* state = nullptr;
    for (LayerSwitchState& held : states_) {
      if (held.record == change.record) state = &held;
    }
    if (state == nullptr) {
      state = &states_.push_back(LayerSwitchState{});
      state->record = change.record;
    }
    state->shown = change.shown;
    state->tick = tick.value;
  }
  // The seam for when a change is seen (`SwitchTiming`), here and at the end of `refresh`: every
  // switch read is `AtOnce`, and a later policy holds its layers back from `hide`.
  Vector<std::string> hidden;
  hidden_layers(switches_, hidden);
  hide(std::move(hidden), report.world);
  report.switched = wanted.size();
  stats_.switched += wanted.size();
  ENGINE_LOG_DEBUG(log_world_layers, "layers switched", log::field("tick", tick.value),
                   log::field("switches", report.switched),
                   log::field("let_go", report.world.dematerialized),
                   log::field("created", report.world.created));
  return true;
}

// ---- from outside, and from a system ------------------------------------------------------------

u32 LayerSwitches::door_kind() noexcept {
  static const u32 kind = schema::stable_type_id(schema::type_of<LayerSwitchCall>().qualified_name);
  return kind;
}

bool LayerSwitches::apply_through(sim::Door& door, sim::DoorOrigin origin,
                                  std::span<const LayerChange> changes, SimTick tick, GameTime time,
                                  LayerSwitchReport& report, std::string& error) {
  if (door.replaying()) {
    report = LayerSwitchReport{};
    ++stats_.refused;
    error = "the world is replaying a record, which says itself when a layer is switched";
    return false;
  }
  // The two enumerations' numbers are the same by the door's own rule (`sim::DoorOrigin`).
  if (!apply(changes, tick, time, static_cast<store::EventOrigin>(origin), report, error))
    return false;
  if (report.switched == 0) return true;
  LayerSwitchCall call;
  for (const LayerChange& change : changes) {
    LayerSwitched switched;
    switched.record = change.record;
    switched.shown = change.shown;
    call.changes.push_back(switched);
  }
  const std::string payload = write_json(schema::to_json(call));
  if (door.record_between(origin, door_kind(), bytes_of(payload))) return true;
  // Only a door past 4 GiB of payloads: the world has changed and its record does not say so.
  error = "the layers were switched, and the door could not record it: the run cannot be replayed";
  ENGINE_LOG_ERROR(log_world_layers, "a layer switch was not recorded",
                   log::field("tick", tick.value));
  return false;
}

sim::DoorHandler LayerSwitches::door_handler() noexcept {
  return sim::DoorHandler{this, &LayerSwitches::replay};
}

void LayerSwitches::replay(void* context, const sim::DoorEntry& entry,
                           std::span<const u8> payload) {
  auto* self = static_cast<LayerSwitches*>(context);
  LayerSwitchCall call;
  LayerSwitchReport report;
  std::string error;
  bool ok = decode(payload, call);
  if (ok) {
    Vector<LayerChange> changes;
    for (const LayerSwitched& switched : call.changes)
      changes.push_back(LayerChange{switched.record, switched.shown});
    // The entry stands for a call made after `entry.tick - 1` ran, and is stamped as that call
    // was; the scheduler's own clock has already moved on.
    ok = self->apply(changes, SimTick{entry.tick - 1}, GameTime{entry.game_time_us},
                     static_cast<store::EventOrigin>(entry.origin), report, error);
  } else {
    ++self->stats_.refused;
    error = "the entry does not read";
  }
  if (ok) {
    ++self->stats_.replayed;
    return;
  }
  ENGINE_LOG_ERROR(log_world_layers, "a recorded layer switch was not applied",
                   log::field("tick", entry.tick), log::field("reason", error));
}

void LayerSwitches::request(const Id128& record, bool shown) {
  for (LayerChange& waiting : requested_) {
    if (!(waiting.record == record)) continue;
    waiting.shown = shown;
    return;
  }
  requested_.push_back(LayerChange{record, shown});
}

bool LayerSwitches::apply_requested(SimTick tick, GameTime time, LayerSwitchReport& report,
                                    std::string& error) {
  if (requested_.empty()) {
    report = LayerSwitchReport{};
    return true;
  }
  const Vector<LayerChange> changes = std::exchange(requested_, Vector<LayerChange>{});
  return apply(changes, tick, time, store::EventOrigin::Deterministic, report, error);
}

}  // namespace engine::world
