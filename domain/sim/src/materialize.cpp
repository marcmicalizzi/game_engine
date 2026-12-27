#include <core/base/assert.h>
#include <core/log/log.h>
#include <core/memory/memory.h>
#include <core/schema/json_reflect.h>
#include <core/time/time.h>
#include <domain/sim/materialize.h>

#include <algorithm>
#include <cstddef>
#include <string>

namespace engine::sim {

ENGINE_LOG_CATEGORY_DECLARE(log_sim);

namespace {

// A parent chain longer than this is a cycle, which `doc::Document::validate` reports and a strict
// command refuses to make; a document loaded non-strictly could still hold one, and the depth walk
// must end whatever it is handed.
constexpr u32 k_max_depth = 1u << 16;

// The longest the write-back system waits to ask a refusing document again, in due flushes.
constexpr u32 k_max_retry_wait = 64;

bool covers(u8 mask, u8 tier) noexcept {
  if (static_cast<u32>(tier) >= 8u) return false;
  return ((static_cast<u32>(mask) >> tier) & 1u) != 0u;
}

// The per-entity seed plan 05 §5.10 asks for — a function of the id alone — so a hook that seeds a
// random stream per entity gets the same stream in every run and on every machine.
u64 seed_of(const Id128& id) noexcept {
  u64 x = id.hi ^ (id.lo * 0x9E3779B97F4A7C15ull);
  x ^= x >> 33;
  x *= 0xFF51AFD7ED558CCDull;
  x ^= x >> 33;
  return x;
}

// The tile the record's own file is in: the defining record, under the defining layer's partition,
// by `doc::tile_of` — the same function the layer's file layout uses, so "the records of tile
// (x, y)" means the records `layers/<layer>/tiles/<x>_<y>.json` holds. The document's tile index
// keeps it for every record (`doc::Document::object_tile`), so this is a hash lookup; it used to be
// a visit of the record's layers and a read of its position, for every live record of the document
// on every tile pass.
bool record_tile(const doc::Document& document, const Id128& id, doc::TileCoord& out) {
  return document.object_tile(id, out);
}

u64 tile_key(doc::TileCoord tile) noexcept {
  return (static_cast<u64>(static_cast<u32>(tile.x)) << 32) | static_cast<u32>(tile.y);
}

}  // namespace

const char* skip_reason_name(SkipReason reason) noexcept {
  switch (reason) {
    case SkipReason::NoMapping: return "no mapping";
    case SkipReason::UnknownType: return "unknown type";
    case SkipReason::Tier: return "tier";
    case SkipReason::MissingComponent: return "missing component";
    case SkipReason::NoEntityStore: return "no entity store";
    case SkipReason::NoHook: return "no hook";
    case SkipReason::SwitchedOff: return "switched off";
  }
  return "?";
}

Materializer::Materializer(SimScheduler& scheduler, const MaterializeConfig& config)
    : scheduler_(&scheduler), config_(config) {}

Materializer::~Materializer() = default;

// ---- write-back as a system in the scheduler's table ------------------------------------------

void Materializer::install_writeback() {
  SystemDesc desc;
  desc.name = "sim.write_back";
  desc.phase = TickPhase::Persist;
  // The one writer of the document from the world, declared as such: nothing else in the table may
  // be scheduled beside it against the same document.
  desc.writes_resources = resource_mask("sim.document");
  desc.determinism = Determinism::Hashed;
  desc.context = this;
  desc.tick = &Materializer::writeback_tick;
  scheduler_->add_system(desc);
}

void Materializer::writeback_tick(SystemContext& context, Batch) {
  auto* self = static_cast<Materializer*>(context.context);
  const u32 every = self->config_.writeback_every;
  if (every == 0 || context.tick.value % every != 0) return;
  // A document that goes on refusing is asked half as often each time. Nothing is lost by it: a
  // flush that is not made collects nothing, so the target and the sources keep what they have.
  if (self->refusing_ && context.tick.value < self->retry_tick_) return;
  self->flush_writeback(context.tick, context.time);
  if (!self->refusing_) return;
  self->retry_wait_ = std::min(self->retry_wait_ * 2u, k_max_retry_wait);
  self->retry_tick_ = context.tick.value + u64{every} * self->retry_wait_;
}

u32 Materializer::flush_writeback(SimTick tick, GameTime time) {
  if (target_.collect_writeback == nullptr || document_ == nullptr) return 0;
  changes_.clear();
  // The document may have been edited since the world last read it: a source that has to know reads
  // it here, in the state the transaction below is applied to.
  for (const WriteBackSource& source : writeback_sources_) {
    if (source.look != nullptr) source.look(source.context, *document_);
  }
  ask_again();
  target_.collect_writeback(target_.context, changes_);
  leave_edits();
  const u32 from_target = changes_.size();
  for (const WriteBackSource& source : writeback_sources_) {
    if (source.collect != nullptr) source.collect(source.context, changes_);
  }
  if (changes_.size() != from_target) {
    // A record the document has let go of since would have the whole transaction refused, and every
    // other record's changes with it.
    u32 kept = from_target;
    for (u32 i = from_target; i < changes_.size(); ++i) {
      if (!document_->exists(changes_[i].record)) continue;
      if (kept != i) changes_[kept] = std::move(changes_[i]);
      ++kept;
    }
    while (changes_.size() > kept)
      changes_.pop_back();
    // One order for the batch whoever reported a change: by record, then by row, as the target's
    // own are and as everything below that walks a record's changes together expects.
    std::stable_sort(changes_.begin(), changes_.end(),
                     [](const WriteBackChange& a, const WriteBackChange& b) {
                       if (!(a.record == b.record)) return a.record < b.record;
                       return a.row < b.row;
                     });
    // A row the target and a source both report, once: the sort is stable, so the source's is the
    // later of the two. A source does so after a refusal, and for a record edited since the world
    // read it.
    kept = 0;
    for (u32 i = 0; i < changes_.size(); ++i) {
      if (kept != 0 && changes_[kept - 1].record == changes_[i].record &&
          changes_[kept - 1].row == changes_[i].row) {
        --kept;
      }
      if (kept != i) changes_[kept] = std::move(changes_[i]);
      ++kept;
    }
    while (changes_.size() > kept)
      changes_.pop_back();
    // Then the rows a source leaves to the document, which by now stand for the target's as well.
    kept = 0;
    for (u32 i = 0; i < changes_.size(); ++i) {
      if (changes_[i].leave) continue;
      if (kept != i) changes_[kept] = std::move(changes_[i]);
      ++kept;
    }
    while (changes_.size() > kept)
      changes_.pop_back();
  }
  const auto settle_sources = [this](bool committed) {
    for (const WriteBackSource& source : writeback_sources_) {
      if (source.settled != nullptr) source.settled(source.context, committed);
    }
  };
  // A flush that is not refused ends a run of refusals, also one with nothing to write: no change
  // is waiting any more, so the next one is not to wait either.
  const auto end_refusals = [this] {
    refusing_ = false;
    retry_wait_ = 1;
    retry_tick_ = 0;
  };
  if (changes_.empty()) {
    settle_sources(true);
    end_refusals();
    return 0;
  }

  WriteBackBatch batch;
  batch.tick = tick;
  batch.time = time;
  // Attributed to the system, as every other edit is attributed to whoever made it (03 §3.3): the
  // journal and `session.events` then say "the simulation wrote this", which is the whole
  // difference between a write-back and an agent's edit of the same property.
  batch.attribution.actor = "system";
  batch.attribution.role = "system";
  batch.attribution.task = "sim.write_back";
  u32 records = 0;
  for (u32 i = 0; i < changes_.size(); ++i) {
    if (i == 0 || !(changes_[i].record == changes_[i - 1].record)) ++records;
  }
  batch.attribution.rationale = "tick " + std::to_string(tick.value) + ": " +
                                std::to_string(changes_.size()) + " writable field(s) of " +
                                std::to_string(records) + " record(s) changed in the runtime world";
  batch.commands.reserve(changes_.size());
  for (const WriteBackChange& change : changes_) {
    batch.commands.push_back(
        doc::cmd_set(change.record, change.mapping->fields[change.row].property, change.value));
  }

  // A record the driver holds in sync before the commit is still in sync after it — the commit is
  // this world's own state going back — so its held revision moves with the document and the next
  // pass leaves it alone. One that was already behind (edited by someone else since it was
  // materialized) stays behind, so the next pass still materializes that edit.
  scratch_ids_.clear();
  for (u32 i = 0; i < changes_.size(); ++i) {
    if (i != 0 && changes_[i].record == changes_[i - 1].record) continue;
    const Held* held = held_.find_value(changes_[i].record);
    if (held != nullptr && held->revision == document_->revision_of(changes_[i].record))
      scratch_ids_.push_back(changes_[i].record);
  }

  batch.changes = std::move(changes_);
  const bool ok = sink_.commit != nullptr && sink_.commit(sink_.context, batch);
  const u32 fields = batch.changes.size();
  changes_ = std::move(batch.changes);
  settle_sources(ok);
  if (!ok) {
    ++stats_.writeback_refused;
    // Once for a run of refusals; `writeback_refused` counts them all.
    if (!refusing_) {
      ENGINE_LOG_WARN(log_sim, "write-back refused", log::field("tick", tick.value),
                      log::field("fields", fields));
    }
    refusing_ = true;
    // The document holds what it held, so that is what the target compares with again.
    if (target_.put_back != nullptr) {
      for (const WriteBackChange& change : changes_)
        target_.put_back(target_.context, change.record, change.row, PutBack::Refused);
    }
    return 0;
  }
  end_refusals();
  for (const Id128& id : scratch_ids_) {
    if (Held* held = held_.find_value(id)) held->revision = document_->revision_of(id);
  }
  // Nor is a commit of the world's own to another row of a record a reason to ask again about the
  // one left to an edit: every entry was the document's current one before it.
  for (Left& left : left_)
    left.revision = document_->revision_of(left.record);
  // Every record this wrote may now be in another tile of the document's; `take_moved` says which.
  for (u32 i = 0; i < changes_.size(); ++i) {
    if (i != 0 && changes_[i].record == changes_[i - 1].record) continue;
    if (held_.contains(changes_[i].record)) written_.insert(changes_[i].record, 1);
  }
  ++stats_.writeback_flushes;
  stats_.writeback_fields += fields;
  return fields;
}

void Materializer::leave_edits() {
  if (target_.knew == nullptr || target_.put_back == nullptr) return;
  // The changes are in record order, so a record is looked up once. One the driver holds at the
  // document's own revision was edited by nobody, and nothing more is asked about it.
  Id128 record;
  bool behind = false;
  u32 kept = 0;
  for (u32 i = 0; i < changes_.size(); ++i) {
    if (i == 0 || !(changes_[i].record == record)) {
      record = changes_[i].record;
      const Held* held = held_.find_value(record);
      behind = held != nullptr && held->revision != document_->revision_of(record);
    }
    if (behind && edited_since(changes_[i])) {
      const u32 row = changes_[i].row;
      target_.put_back(target_.context, record, row, PutBack::Edited);
      left_.push_back(Left{record, document_->revision_of(record), row});
      continue;
    }
    if (kept != i) changes_[kept] = std::move(changes_[i]);
    ++kept;
  }
  while (changes_.size() > kept)
    changes_.pop_back();
}

void Materializer::ask_again() {
  // Whether a row was edited is a question about the value the world last knew and the document's.
  // Neither has moved while the record is behind at the revision it was left at, so the answer has
  // not either. The world's own value is no part of it.
  u32 kept = 0;
  for (u32 i = 0; i < left_.size(); ++i) {
    const Left left = left_[i];
    const Held* held = held_.find_value(left.record);
    const u64 revision = document_->revision_of(left.record);
    if (held != nullptr && held->revision != revision && left.revision == revision) {
      left_[kept] = left;
      ++kept;
    } else {
      target_.put_back(target_.context, left.record, left.row, PutBack::Ask);
    }
  }
  while (left_.size() > kept)
    left_.pop_back();
}

bool Materializer::edited_since(const WriteBackChange& change) {
  // A deletion is an edit of every property; one command to a record that is gone would have the
  // whole transaction refused.
  if (!document_->exists(change.record)) return true;
  // By value and not by the record's revision, which an edit of any property moves: one of its name
  // is not to hold back where the world has it.
  const JsonValue* value =
      document_->property(change.record, change.mapping->fields[change.row].property);
  if (value == nullptr) value = &mapping_state(*change.mapping).defaults[change.row];
  return !target_.knew(target_.context, change.record, change.row, *value);
}

// ---- the mapping table --------------------------------------------------------------------------

Materializer::MappingState& Materializer::mapping_state(const schema::MaterializeInfo& info) {
  if (const u32* at = mapping_index_.find_value(&info)) return mappings_[*at];
  MappingState state;
  state.info = &info;
  // The record type's default for every row's property, rendered once. A record that does not set a
  // property gets exactly what a default-constructed record of its type holds, which is what the
  // document's own validation reads it as.
  const schema::TypeInfo& record = *info.record;
  void* scratch = mem::allocate(record.size, record.align);
  record.ops->construct(scratch);
  for (const schema::MaterializeField& row : info.fields) {
    JsonValue value;
    if (const schema::FieldInfo* field = record.find_field(row.property))
      (void)schema::to_json(field->type, static_cast<const std::byte*>(scratch) + field->offset,
                            value);
    state.defaults.push_back(std::move(value));
  }
  record.ops->destroy(scratch);
  mem::deallocate(scratch, record.size, record.align);
  mappings_.push_back(std::move(state));
  mapping_index_.insert(&info, mappings_.size() - 1u);
  return mappings_.back();
}

bool Materializer::check_mapping(MappingState& state, SkipReason& reason) {
  // Once per pass per mapping: a world may gain a capability's components between two calls.
  if (state.checked_pass != pass_) {
    state.checked_pass = pass_;
    state.usable = true;
    state.missing.clear();
    if (target_.name == nullptr) {
      state.usable = false;
      state.missing = "this world has no entity store";
    } else if (target_.has_component != nullptr) {
      for (const schema::TypeInfo* component : state.info->components) {
        if (target_.has_component(target_.context, *component)) continue;
        state.usable = false;
        state.missing = component->qualified_name;
        break;
      }
    }
    // Whether a gate is set is folded in here, once a mapping a pass, so that the walk of a world
    // with none takes the one branch per record it always took (`classify`).
    state.clear = state.usable && gate_.admits == nullptr;
  }
  if (!state.usable) {
    reason = target_.name == nullptr ? SkipReason::NoEntityStore : SkipReason::MissingComponent;
  }
  return state.clear;
}

// ---- the report ---------------------------------------------------------------------------------

static MaterializedType& type_row(Vector<MaterializedType>& types, std::string_view type,
                                  bool mapped) {
  for (MaterializedType& row : types) {
    if (row.type == type) return row;
  }
  MaterializedType row;
  row.type = std::string(type);
  row.mapped = mapped;
  types.push_back(std::move(row));
  return types.back();
}

void Materializer::count_type(MaterializeReport& report, std::string_view type, bool mapped,
                              bool materialized, const SkipReason* reason,
                              std::string_view detail) {
  MaterializedType& row = type_row(report.types, type, mapped);
  ++row.records;
  if (materialized) ++row.materialized;
  if (reason != nullptr) {
    if (row.skipped == 0) {
      row.reason = *reason;
      row.detail = std::string(detail);
    }
    ++row.skipped;
  }
}

void Materializer::skip(MaterializeReport& report, const Id128& id, std::string_view type,
                        bool mapped, SkipReason reason, std::string_view detail) {
  ++report.skipped;
  count_type(report, type, mapped, false, &reason, detail);
  if (report.skips.size() < config_.max_listed_skips) {
    SkippedRecord listed;
    listed.id = id;
    listed.type = std::string(type);
    listed.reason = reason;
    report.skips.push_back(std::move(listed));
  }
}

// ---- the walk -----------------------------------------------------------------------------------

u32 Materializer::depth_of(const doc::Document& document, const Id128& id) {
  if (const u32* cached = depth_cache_.find_value(id)) return *cached;
  // Up the chain to a root or to an ancestor already measured, then down again filling the cache,
  // so a pass measures each record once however deep the hierarchy is.
  chain_.clear();
  Id128 cursor = id;
  u32 base = 0;
  for (;;) {
    chain_.push_back(cursor);
    const Id128 parent = document.parent_of(cursor);
    if (parent.is_null() || !document.exists(parent) || chain_.size() > k_max_depth) break;
    if (const u32* cached = depth_cache_.find_value(parent)) {
      base = *cached + 1u;
      break;
    }
    cursor = parent;
  }
  const u32 n = chain_.size();
  for (u32 i = n; i > 0; --i)
    depth_cache_.insert_or_assign(chain_[i - 1u], base + (n - i));
  return base + (n - 1u);
}

bool Materializer::in_scope(const MaterializeScope& scope, bool tiled,
                            doc::TileCoord tile) const noexcept {
  switch (scope.kind) {
    case MaterializeScope::Kind::Whole: return true;
    case MaterializeScope::Kind::Tile: return tiled && tile == scope.tile;
    case MaterializeScope::Kind::Untiled: return !tiled;
    case MaterializeScope::Kind::Live: return !tiled || live_tiles_.contains(tile_key(tile));
  }
  return false;
}

Vector<Id128>* Materializer::filing(bool tiled, doc::TileCoord tile, bool create) {
  if (!tiled) return &filed_untiled_;
  if (create) return &filed_[tile_key(tile)];
  return filed_.find_value(tile_key(tile));
}

void Materializer::filed_in(const MaterializeScope& scope, Vector<Id128>& out) {
  const Vector<Id128>* list = scope.kind == MaterializeScope::Kind::Untiled
                                  ? &filed_untiled_
                                  : filed_.find_value(tile_key(scope.tile));
  if (list == nullptr) return;
  for (const Id128& id : *list)
    out.push_back(id);
}

void Materializer::file(const Id128& id, Held& held) {
  Vector<Id128>& list = *filing(held.tiled, held.tile, true);
  held.slot = list.size();
  list.push_back(id);
}

void Materializer::unfile(const Held& held) {
  Vector<Id128>* list = filing(held.tiled, held.tile, false);
  if (list == nullptr || held.slot >= list->size()) return;
  // Swap-remove: the list has no order to keep (a pass sorts what it takes from it), and the record
  // that takes the slot is told where it now is.
  const u32 last = list->size() - 1u;
  if (held.slot != last) {
    const Id128 moved = (*list)[last];
    (*list)[held.slot] = moved;
    if (Held* other = held_.find_value(moved)) other->slot = held.slot;
  }
  list->pop_back();
  if (list->empty() && held.tiled) filed_.erase(tile_key(held.tile));
}

void Materializer::filing_of(const doc::Document& document, const Id128& id, Candidate& out) {
  out.placed = false;
  // With no live tile no source can place anything, and a world that is not streamed never asks.
  if (!sources_.empty() && !live_tiles_.empty()) {
    for (const TileSource& source : sources_) {
      doc::TileCoord at;
      if (source.where == nullptr || !source.where(source.context, document, id, at)) continue;
      if (!live_tiles_.contains(tile_key(at))) break;  // placed, but where nothing is simulated
      out.tiled = true;
      out.tile = at;
      doc::TileCoord filed;
      out.placed = !record_tile(document, id, filed) || !(filed == at);
      return;
    }
  }
  out.tiled = record_tile(document, id, out.tile);
}

Materializer::Verdict Materializer::classify(const doc::Document& document, const Id128& id,
                                             MaterializeReport& report, Candidate& out) {
  out = Candidate{};
  out.id = id;
  filing_of(document, id, out);
  ++report.visited;

  const std::string_view type = document.type_of(id);
  const schema::MaterializeInfo* mapping = schema::MaterializeRegistry::global().find(type);
  if (mapping == nullptr) {
    // Document-only, by design or because this build never heard of the type; the report says
    // which, since the second is usually a capability switched off.
    const bool known = schema::Registry::global().find(type) != nullptr;
    skip(report, id, type, false, known ? SkipReason::NoMapping : SkipReason::UnknownType,
         known ? "" : "the type is not in this build's schema registry");
    return Verdict::Skipped;
  }
  if (!covers(mapping->tiers, config_.tier)) {
    skip(report, id, type, true, SkipReason::Tier,
         "the mapping does not materialize at tier " + std::to_string(config_.tier));
    return Verdict::Skipped;
  }
  MappingState& state = mapping_state(*mapping);
  SkipReason reason = SkipReason::NoHook;
  if (!check_mapping(state, reason)) {
    if (!state.usable) {
      skip(report, id, type, true, reason, state.missing);
      return Verdict::Skipped;
    }
    if (switched_off(document, id)) {
      skip(report, id, type, true, SkipReason::SwitchedOff,
           gate_.name != nullptr ? gate_.name : "");
      return Verdict::Skipped;
    }
  }
  out.mapping = mapping;
  out.depth = depth_of(document, id);
  return Verdict::Candidate;
}

bool Materializer::materialize_one(const doc::Document& document, const Candidate& candidate,
                                   MaterializeReport& report, bool relink) {
  const schema::MaterializeInfo& info = *candidate.mapping;
  MappingState& state = mapping_state(info);

  // The composed value of every row's property: the strongest layer that sets it, found in one
  // visit of the layers that hold the record (weakest first, so a later layer overwrites), and the
  // type's default for a property no layer sets.
  const u32 rows = static_cast<u32>(info.fields.size());
  values_.assign(rows, nullptr);
  document.visit_records(candidate.id, [&](u32, const doc::ObjectRecord& record) {
    for (u32 i = 0; i < rows; ++i) {
      if (const JsonValue* value =
              record.properties.find_value(std::string_view(info.fields[i].property)))
        values_[i] = value;
    }
  });
  for (u32 i = 0; i < rows; ++i) {
    if (values_[i] == nullptr) values_[i] = &state.defaults[i];
  }

  RecordSource source;
  source.mapping = &info;
  source.values = std::span<const JsonValue* const>(values_.data(), values_.size());
  source.parent = info.parent == schema::MaterializeParent::ChildOf
                      ? document.parent_of(candidate.id)
                      : Id128{};
  source.revision = document.revision_of(candidate.id);

  EntityRecord record;
  record.entity = candidate.id;
  record.seed = seed_of(candidate.id);
  record.kind = schema::stable_type_id(info.record->qualified_name);
  record.tier = config_.tier;
  record.source = &source;

  ++stats_.hook_calls;
  order_.push_back(candidate.id);
  const EntityHandle handle = scheduler_->materialize(record, config_.tier);
  if (handle.is_null()) {
    skip(report, candidate.id, info.record->qualified_name, true, SkipReason::NoHook,
         "every hook ran and none gave the record a runtime existence");
    return false;
  }

  // Linked when the parent is one this driver holds; otherwise an orphan, re-materialized when the
  // parent arrives — a parent in another tile, or one whose type materializes at other tiers.
  const bool linked = source.parent.is_null() || held_.contains(source.parent);
  Held held;
  held.revision = source.revision;
  held.mapping = &info;
  held.parent = source.parent;
  held.depth = candidate.depth;
  held.tile = candidate.tile;
  held.tiled = candidate.tiled;
  held.parent_linked = linked;
  held.seen_pass = pass_;
  Held* existing = held_.find_value(candidate.id);
  const bool existed = existing != nullptr;
  if (existing == nullptr) {
    held_.insert(candidate.id, held);
    file(candidate.id, *held_.find_value(candidate.id));
  } else if (existing->tiled == held.tiled && (!held.tiled || existing->tile == held.tile)) {
    held.slot = existing->slot;
    *existing = held;
  } else {
    unfile(*existing);
    *existing = held;
    file(candidate.id, *existing);
  }
  if (!linked) orphans_.push_back(candidate.id);
  // A relink is neither a creation nor an edit of the record, and the pass has already counted
  // the record if it looked at it; the report counts relinks on their own.
  if (relink) return true;
  if (existed) {
    ++report.updated;
    ++stats_.updated;
  } else {
    ++report.created;
    ++stats_.created;
  }
  if (candidate.placed) ++report.placed;
  count_type(report, info.record->qualified_name, true, true, nullptr, {});
  return true;
}

LeaveReason Materializer::leave_reason(const Id128& id, bool by_pass) const {
  if (document_ == nullptr) return LeaveReason::Unloaded;
  if (!document_->exists(id)) return LeaveReason::Removed;
  // One its gate refuses is not where it was, as far as the world goes: whatever rested on it falls.
  if (switched_off(*document_, id)) return LeaveReason::Removed;
  // A caller's let-go of a record the document has: it is where it was, and nobody simulates it.
  if (!by_pass) return LeaveReason::Unloaded;
  // A pass lets go of a live record for what the document says of it now. At the revision the
  // entity reflects nobody edited it — this world's own write-back put it in a tile that is not
  // live, or a source placed it elsewhere — and past it an edit moved it or unmapped it.
  const Held* held = held_.find_value(id);
  return held != nullptr && held->revision == document_->revision_of(id) ? LeaveReason::Unloaded
                                                                         : LeaveReason::Removed;
}

void Materializer::dematerialize_ids(Vector<Id128>& ids, MaterializeReport& report, bool by_pass) {
  if (ids.empty()) return;
  // Deepest first, then by id: the mirror of the creation order, so a child lets go before its
  // parent does and the order is the same on every run.
  std::sort(ids.begin(), ids.end(), [this](const Id128& a, const Id128& b) {
    const Held* ha = held_.find_value(a);
    const Held* hb = held_.find_value(b);
    const u32 da = ha != nullptr ? ha->depth : 0;
    const u32 db = hb != nullptr ? hb->depth : 0;
    if (da != db) return da > db;
    return a < b;
  });
  // Every handle before any hook, one per id (null for an id with no entity, which the scheduler
  // skips), and then one entity at a time: two next to each other may go for different reasons, and
  // the order above is not broken to group them.
  handles_.clear();
  for (const Id128& id : ids) {
    if (target_.resolve == nullptr) break;
    handles_.push_back(target_.resolve(target_.context, id));
  }
  for (u32 i = 0; i < handles_.size(); ++i) {
    scheduler_->dematerialize(std::span<const EntityHandle>(&handles_[i], 1),
                              leave_reason(ids[i], by_pass));
  }
  for (const Id128& id : ids) {
    const Held* gone = held_.find_value(id);
    if (gone == nullptr) continue;
    unfile(*gone);
    held_.erase(id);
    ++report.dematerialized;
    ++stats_.dematerialized;
    // Children that stay lose their parent's entity, and become orphans until it comes back.
    if (document_ == nullptr) continue;
    for (const Id128& child : document_->children(id)) {
      Held* held = held_.find_value(child);
      if (held == nullptr || !(held->parent == id) || !held->parent_linked) continue;
      held->parent_linked = false;
      orphans_.push_back(child);
    }
  }
}

void Materializer::relink_orphans(const doc::Document& document, MaterializeReport& report) {
  if (orphans_.empty()) return;
  std::sort(orphans_.begin(), orphans_.end());
  orphans_.erase(std::unique(orphans_.begin(), orphans_.end()), orphans_.end());
  // Parents first, so a chain of orphans relinks top-down in one pass.
  std::stable_sort(orphans_.begin(), orphans_.end(), [this](const Id128& a, const Id128& b) {
    const Held* ha = held_.find_value(a);
    const Held* hb = held_.find_value(b);
    return (ha != nullptr ? ha->depth : 0) < (hb != nullptr ? hb->depth : 0);
  });
  u32 kept = 0;
  for (u32 i = 0; i < orphans_.size(); ++i) {
    const Id128 id = orphans_[i];
    const Held* held = held_.find_value(id);
    if (held == nullptr || held->parent_linked) continue;  // gone, or relinked by a later edit
    if (!held_.contains(held->parent) || !document.exists(id)) {
      orphans_[kept++] = id;
      continue;
    }
    Candidate candidate;
    candidate.id = id;
    candidate.depth = held->depth;
    candidate.mapping = held->mapping;
    candidate.tile = held->tile;
    candidate.tiled = held->tiled;
    if (materialize_one(document, candidate, report, true)) ++report.relinked;
  }
  orphans_.resize(kept);
}

MaterializeReport Materializer::materialize(const doc::Document& document,
                                            const MaterializeScope& scope) {
  const i64 start_ns = time::monotonic_ns();
  MaterializeReport report;
  ++pass_;
  if (document_ != &document) {
    synced_ = false;  // another document: nothing held can be trusted
    live_synced_ = false;
  }
  document_ = &document;
  const bool live = scope.kind == MaterializeScope::Kind::Live;
  // Only when something is in it: `clear()` zeroes the whole bucket array, which after a first pass
  // over 10^5 records is a megabyte — and was the entire cost of a pass that found nothing
  // changed (`ecs.materialize.nochange`, 32 µs at 10^5 before this line had its guard).
  if (!depth_cache_.empty()) depth_cache_.clear();
  order_.clear();
  candidates_.clear();
  gone_.clear();

  // Incremental only for the whole document, and only when the feed still reaches back to what this
  // world reflects. Anything else compares revisions over the live set, which is correct whatever
  // happened in between and costs what a first pass costs.
  bool incremental = false;
  if (scope.kind == MaterializeScope::Kind::Whole && synced_) {
    scratch_ids_.clear();
    incremental = document.changed_since(revision_, scratch_ids_);
  } else if (live && live_synced_) {
    scratch_ids_.clear();
    incremental = document.changed_since(live_revision_, scratch_ids_);
  }
  report.full = !incremental;

  if (incremental) {
    ++stats_.incremental_passes;
    for (const Id128& id : scratch_ids_) {
      Held* held = held_.find_value(id);
      if (!document.exists(id)) {
        if (held != nullptr) gone_.push_back(id);
        continue;
      }
      if (live) {
        // Where it is now decides whether the pass is its: an edit that moved it out of every
        // live tile lets it go (its state is the document's), and one in a tile nobody simulates
        // is not looked at, as that tile's own pass will be the one to bring it in.
        Candidate where;
        filing_of(document, id, where);
        if (!in_scope(scope, where.tiled, where.tile)) {
          if (held != nullptr) gone_.push_back(id);
          continue;
        }
      }
      Candidate candidate;
      const Verdict verdict = classify(document, id, report, candidate);
      held = held_.find_value(id);
      if (verdict != Verdict::Candidate) {
        if (held != nullptr) gone_.push_back(id);
        continue;
      }
      if (held != nullptr && held->revision == document.revision_of(id)) {
        // In the feed because this world wrote it back, and already in sync with it.
        ++report.unchanged;
        count_type(report, document.type_of(id), true, true, nullptr, {});
        continue;
      }
      candidates_.push_back(candidate);
    }
  } else {
    ++stats_.full_passes;
    // The records in scope: every live one for the whole document, and for a tile or the untiled
    // records what the document's tile index files there — never a classification of the document
    // to find them, which cost a tile pass the document rather than the tile (E38).
    Vector<Id128> live_ids = scope.kind == MaterializeScope::Kind::Whole ? document.objects()
                             : scope.kind == MaterializeScope::Kind::Tile
                                 ? document.ids_in_tile(scope.tile)
                                 : document.untiled();
    if (live) {
      // The untiled records, every live tile's, and what the sources place in each live tile now
      // (the sources hear the tile begin again: it is still live, and they answer from that).
      Vector<u64> keys;
      for (const u64 key : live_tiles_.keys())
        keys.push_back(key);
      std::sort(keys.begin(), keys.end());
      for (const u64 key : keys) {
        const doc::TileCoord tile{static_cast<i32>(static_cast<u32>(key >> 32)),
                                  static_cast<i32>(static_cast<u32>(key))};
        for (const Id128& id : document.ids_in_tile(tile))
          live_ids.push_back(id);
        claims_.clear();
        for (const TileSource& source : sources_) {
          if (source.tile_in != nullptr) source.tile_in(source.context, document, tile, claims_);
        }
        for (const Id128& id : claims_) {
          if (document.exists(id)) live_ids.push_back(id);
        }
      }
      std::sort(live_ids.begin(), live_ids.end());
      live_ids.erase(std::unique(live_ids.begin(), live_ids.end()), live_ids.end());
    }
    if (scope.kind == MaterializeScope::Kind::Tile) {
      // The tile is live from here, and the records the sources place in it now are in its scope
      // as well as its own (TileSource): the union, in id order, of both.
      live_tiles_.insert(tile_key(scope.tile));
      if (!sources_.empty()) {
        claims_.clear();
        for (const TileSource& source : sources_) {
          if (source.tile_in != nullptr)
            source.tile_in(source.context, document, scope.tile, claims_);
        }
        if (!claims_.empty()) {
          std::sort(claims_.begin(), claims_.end());
          Vector<Id128> merged;
          merged.reserve(live_ids.size() + claims_.size());
          u32 i = 0, j = 0;
          while (i < live_ids.size() || j < claims_.size()) {
            if (j >= claims_.size() || (i < live_ids.size() && live_ids[i] < claims_[j])) {
              merged.push_back(live_ids[i++]);
              continue;
            }
            const Id128 claim = claims_[j];
            while (j < claims_.size() && claims_[j] == claim)
              ++j;
            if (i < live_ids.size() && live_ids[i] == claim) ++i;
            if (document.exists(claim)) merged.push_back(claim);
          }
          live_ids = std::move(merged);
        }
      }
    }
    for (const Id128& id : live_ids) {
      Candidate candidate;
      const Verdict verdict = classify(document, id, report, candidate);
      Held* held = held_.find_value(id);
      if (held == nullptr) {
        if (verdict == Verdict::Candidate) candidates_.push_back(candidate);
        continue;
      }
      held->seen_pass = pass_;
      if (verdict != Verdict::Candidate) {
        gone_.push_back(id);
        continue;
      }
      if (held->revision == document.revision_of(id) && held->mapping == candidate.mapping) {
        // In sync; but a record a source places in a live tile is filed there, whichever tile's
        // pass met it first, so where it is filed does not depend on the order tiles came in.
        if (candidate.placed && (!held->tiled || !(held->tile == candidate.tile))) {
          refile(id, true, candidate.tile);
          ++report.placed;
        }
        ++report.unchanged;
        count_type(report, document.type_of(id), true, true, nullptr, {});
        continue;
      }
      candidates_.push_back(candidate);
    }
    // Held under this scope and not seen by the pass: deleted, removed with a layer, or — for a
    // tile or the untiled records — filed elsewhere by the document now. For a tile that is what
    // the driver files under it, not everything it holds. One a source places in another live tile
    // is filed there instead of let go. The live scope is everything held: a streamed world holds
    // nothing outside its untiled records and its live tiles.
    if (scope.kind == MaterializeScope::Kind::Whole || live) {
      for (u32 i = 0; i < held_.size(); ++i) {
        if (held_.value_at(i).seen_pass != pass_) gone_.push_back(held_.key_at(i));
      }
    } else {
      scratch_ids_.clear();
      filed_in(scope, scratch_ids_);
      for (const Id128& id : scratch_ids_) {
        const Held* held = held_.find_value(id);
        if (held == nullptr || held->seen_pass == pass_) continue;
        if (document.exists(id)) {
          Candidate elsewhere;
          filing_of(document, id, elsewhere);
          if (elsewhere.placed && !in_scope(scope, elsewhere.tiled, elsewhere.tile)) {
            refile(id, true, elsewhere.tile);
            ++report.placed;
            continue;
          }
        }
        gone_.push_back(id);
      }
    }
  }

  // Parents before children, then by id: the order rule, and the reason nothing below depends on
  // the feed's order or the hash map's.
  std::sort(candidates_.begin(), candidates_.end(), [](const Candidate& a, const Candidate& b) {
    if (a.depth != b.depth) return a.depth < b.depth;
    return a.id < b.id;
  });
  for (const Candidate& candidate : candidates_)
    materialize_one(document, candidate, report, false);
  dematerialize_ids(gone_, report, true);
  relink_orphans(document, report);

  if (scope.kind == MaterializeScope::Kind::Whole) {
    revision_ = document.revision();
    synced_ = true;
  } else if (live) {
    live_revision_ = document.revision();
    live_synced_ = true;
  }
  report.revision = document.revision();
  report.live = held_.size();
  report.orphans = orphans_.size();
  report.ms = static_cast<f64>(time::monotonic_ns() - start_ns) / 1.0e6;
  ENGINE_LOG_DEBUG(log_sim, "materialized", log::field("full", report.full),
                   log::field("visited", report.visited), log::field("created", report.created),
                   log::field("updated", report.updated),
                   log::field("dematerialized", report.dematerialized),
                   log::field("skipped", report.skipped), log::field("live", report.live));
  return report;
}

u32 Materializer::dematerialize_all() {
  MaterializeReport report;
  // Every tile goes with it; the sources hear it first, in tile order, so nothing they do for a
  // record let go below counts on a tile that is going.
  if (!live_tiles_.empty()) {
    Vector<u64> keys;
    for (const u64 key : live_tiles_.keys())
      keys.push_back(key);
    std::sort(keys.begin(), keys.end());
    live_tiles_.clear();
    for (const u64 key : keys) {
      const doc::TileCoord tile{static_cast<i32>(static_cast<u32>(key >> 32)),
                                static_cast<i32>(static_cast<u32>(key))};
      for (const TileSource& source : sources_) {
        if (source.tile_out != nullptr) source.tile_out(source.context, tile);
      }
    }
  }
  gone_.clear();
  for (const Id128& id : held_.keys())
    gone_.push_back(id);
  dematerialize_ids(gone_, report, false);
  orphans_.clear();
  filed_.clear();
  filed_untiled_.clear();
  synced_ = false;
  live_synced_ = false;
  return report.dematerialized;
}

u32 Materializer::dematerialize(const MaterializeScope& scope) {
  if (scope.kind == MaterializeScope::Kind::Whole || scope.kind == MaterializeScope::Kind::Live)
    return dematerialize_all();
  MaterializeReport report;
  if (scope.kind == MaterializeScope::Kind::Tile) {
    // Not live from here, and the sources hear it before its records go, so what they do for a
    // record let go below does not count on this tile.
    live_tiles_.erase(tile_key(scope.tile));
    for (const TileSource& source : sources_) {
      if (source.tile_out != nullptr) source.tile_out(source.context, scope.tile);
    }
  }
  gone_.clear();
  filed_in(scope, gone_);
  dematerialize_ids(gone_, report, false);
  // Anything left in the orphan list that is gone now is skipped by the next relink.
  return report.dematerialized;
}

void Materializer::held(const MaterializeScope& scope, Vector<Id128>& out) const {
  out.clear();
  if (scope.kind == MaterializeScope::Kind::Whole || scope.kind == MaterializeScope::Kind::Live) {
    for (const Id128& id : held_.keys())
      out.push_back(id);
  } else {
    const Vector<Id128>* list = scope.kind == MaterializeScope::Kind::Untiled
                                    ? &filed_untiled_
                                    : filed_.find_value(tile_key(scope.tile));
    if (list != nullptr) {
      for (const Id128& id : *list)
        out.push_back(id);
    }
  }
  std::sort(out.begin(), out.end());
}

void Materializer::take_moved(Vector<TileMove>& out) {
  out.clear();
  if (written_.size() == 0) return;
  scratch_ids_.clear();
  for (u32 i = 0; i < written_.size(); ++i)
    scratch_ids_.push_back(written_.key_at(i));
  written_.clear();
  if (document_ == nullptr) return;
  std::sort(scratch_ids_.begin(), scratch_ids_.end());
  for (const Id128& id : scratch_ids_) {
    const Held* held = held_.find_value(id);
    if (held == nullptr) continue;
    TileMove move;
    move.id = id;
    move.from = held->tile;
    move.from_tiled = held->tiled;
    move.to_tiled = record_tile(*document_, id, move.to);
    if (move.to_tiled == held->tiled && (!move.to_tiled || move.to == held->tile)) continue;
    out.push_back(move);
  }
}

bool Materializer::refile(const Id128& id, bool tiled, doc::TileCoord tile) {
  Held* held = held_.find_value(id);
  if (held == nullptr) return false;
  unfile(*held);
  held->tiled = tiled;
  held->tile = tiled ? tile : doc::TileCoord{};
  file(id, *held);
  return true;
}

u32 Materializer::dematerialize(std::span<const Id128> ids) {
  MaterializeReport report;
  gone_.clear();
  for (const Id128& id : ids) {
    if (held_.contains(id)) gone_.push_back(id);
  }
  dematerialize_ids(gone_, report, false);
  return report.dematerialized;
}

void Materializer::add_tile_source(const TileSource& source) { sources_.push_back(source); }

void Materializer::add_writeback_source(const WriteBackSource& source) {
  writeback_sources_.push_back(source);
}

bool Materializer::tile_live(doc::TileCoord tile) const noexcept {
  return live_tiles_.contains(tile_key(tile));
}

MaterializeReport Materializer::materialize_arrivals(const doc::Document& document) {
  const i64 start_ns = time::monotonic_ns();
  MaterializeReport report;
  report.full = false;
  if (sources_.empty()) return report;
  scratch_ids_.clear();
  for (const TileSource& source : sources_) {
    if (source.arrivals != nullptr) source.arrivals(source.context, scratch_ids_);
  }
  if (scratch_ids_.empty()) return report;
  ++pass_;
  if (document_ != &document) {
    synced_ = false;
    live_synced_ = false;
  }
  document_ = &document;
  if (!depth_cache_.empty()) depth_cache_.clear();
  order_.clear();
  candidates_.clear();
  // Each arrival once, in id order, and only one that is live, not held, and placed by its source
  // in a tile that is still live: between the report and this call its tile may have gone, and a
  // record already held is the business of the tile it is filed under.
  std::sort(scratch_ids_.begin(), scratch_ids_.end());
  scratch_ids_.erase(std::unique(scratch_ids_.begin(), scratch_ids_.end()), scratch_ids_.end());
  for (const Id128& id : scratch_ids_) {
    if (held_.contains(id) || !document.exists(id)) continue;
    Candidate placed;
    placed.id = id;
    filing_of(document, id, placed);
    if (!placed.tiled || !live_tiles_.contains(tile_key(placed.tile))) continue;
    Candidate candidate;
    if (classify(document, id, report, candidate) == Verdict::Candidate)
      candidates_.push_back(candidate);
  }
  std::sort(candidates_.begin(), candidates_.end(), [](const Candidate& a, const Candidate& b) {
    if (a.depth != b.depth) return a.depth < b.depth;
    return a.id < b.id;
  });
  for (const Candidate& candidate : candidates_)
    materialize_one(document, candidate, report, false);
  relink_orphans(document, report);
  report.revision = document.revision();
  report.live = held_.size();
  report.orphans = orphans_.size();
  report.ms = static_cast<f64>(time::monotonic_ns() - start_ns) / 1.0e6;
  return report;
}

MaterializeReport Materializer::regate(const doc::Document& document, std::span<const Id128> ids,
                                       const MaterializeScope& scope) {
  const i64 start_ns = time::monotonic_ns();
  MaterializeReport report;
  report.full = false;
  if (ids.empty()) return report;
  ++pass_;
  if (document_ != &document) {
    synced_ = false;
    live_synced_ = false;
  }
  document_ = &document;
  if (!depth_cache_.empty()) depth_cache_.clear();
  order_.clear();
  candidates_.clear();
  gone_.clear();
  scratch_ids_.clear();
  for (const Id128& id : ids)
    scratch_ids_.push_back(id);
  std::sort(scratch_ids_.begin(), scratch_ids_.end());
  scratch_ids_.erase(std::unique(scratch_ids_.begin(), scratch_ids_.end()), scratch_ids_.end());
  for (const Id128& id : scratch_ids_) {
    // One the document no longer has is a deletion, which the feed tells the next pass.
    if (!document.exists(id)) continue;
    if (held_.contains(id)) {
      if (switched_off(document, id)) gone_.push_back(id);
      continue;
    }
    Candidate where;
    filing_of(document, id, where);
    if (!in_scope(scope, where.tiled, where.tile)) continue;
    Candidate candidate;
    if (classify(document, id, report, candidate) == Verdict::Candidate)
      candidates_.push_back(candidate);
  }
  std::sort(candidates_.begin(), candidates_.end(), [](const Candidate& a, const Candidate& b) {
    if (a.depth != b.depth) return a.depth < b.depth;
    return a.id < b.id;
  });
  // The other way round from a pass: what is switched off leaves before what replaces it comes, so
  // the two sides of one place are never in the world together.
  dematerialize_ids(gone_, report, true);
  for (const Candidate& candidate : candidates_)
    materialize_one(document, candidate, report, false);
  relink_orphans(document, report);
  // `revision_` and `live_revision_` stand: the feed was not read, so the next pass still hears of
  // every edit since the last one, and finds a record this call brought in already in sync.
  report.revision = document.revision();
  report.live = held_.size();
  report.orphans = orphans_.size();
  report.ms = static_cast<f64>(time::monotonic_ns() - start_ns) / 1.0e6;
  return report;
}

u64 Materializer::last_order_hash() const noexcept {
  u64 hash = 1469598103934665603ull;
  for (const Id128& id : order_) {
    const u64 halves[2] = {id.hi, id.lo};
    for (const u64 half : halves) {
      for (u32 byte = 0; byte < 8; ++byte) {
        hash ^= (half >> (byte * 8u)) & 0xFFu;
        hash *= 1099511628211ull;
      }
    }
  }
  return hash;
}

MaterializeReport materialize(const doc::Document& document, Materializer& world,
                              const MaterializeScope& scope) {
  return world.materialize(document, scope);
}

}  // namespace engine::sim
