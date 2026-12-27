#include "stored_state.h"

#include <core/base/assert.h>
#include <core/containers/flat_set.h>
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <core/schema/json_text.h>
#include <core/schema/type_info.h>
#include <core/time/time.h>
#include <domain/doc/document.h>
#include <domain/doc/partition.h>

#include <algorithm>
#include <memory>
#include <utility>

namespace engine::doc {

// --- helpers ------------------------------------------------------------------------------------

void append_composed_record(const Document& doc, ObjectId id, std::string& out) {
  const auto hex_of = [](ObjectId of) {
    char hex[Id128::k_hex_length + 1];
    of.to_hex(hex);
    return JsonValue(std::string_view(hex, Id128::k_hex_length));
  };
  JsonValue line = JsonValue::array();
  line.push_back(hex_of(id));
  ResolvedObject r;
  if (!doc.resolve(id, r)) {
    line.push_back(JsonValue("gone"));
  } else if (r.deleted) {
    line.push_back(JsonValue("deleted"));
    line.push_back(JsonValue(r.type));
  } else {
    line.push_back(JsonValue("live"));
    line.push_back(JsonValue(r.type));
    line.push_back(hex_of(r.parent));
    JsonValue properties = JsonValue::object();
    for (auto [name, value] : r.properties)
      properties.set(name, *value);
    line.push_back(std::move(properties));
  }
  out += write_json(line, JsonWriteOptions{.pretty = false});  // one line: the compact form
  out += '\n';
}

std::string describe_path(std::string_view layer, ObjectId id, std::string_view property) {
  char hex[33];
  id.to_hex(hex);
  std::string out(layer);
  out.push_back('/');
  out.append(hex, 32);
  if (!property.empty()) {
    out.push_back('/');
    out.append(property.data(), property.size());
  }
  return out;
}

namespace {

void diag(Vector<Diagnostic>* out, std::string path, std::string message) {
  if (out != nullptr) out->push_back(Diagnostic{std::move(path), std::move(message)});
}

bool is_override_only(const ObjectRecord& r) noexcept {
  return r.type.empty() && !r.parent.has_value() && !r.deleted && r.properties.empty();
}

}  // namespace

Command cmd_create(ObjectId id, std::string type, ObjectId parent, JsonValue initial_properties) {
  Command c;
  c.kind = CommandKind::CreateObject;
  c.id = id;
  c.type = std::move(type);
  c.parent = parent;
  c.value = std::move(initial_properties);
  return c;
}

Command cmd_delete(ObjectId id) {
  Command c;
  c.kind = CommandKind::DeleteObject;
  c.id = id;
  return c;
}

Command cmd_set(ObjectId id, std::string name, JsonValue value) {
  Command c;
  c.kind = CommandKind::SetProperty;
  c.id = id;
  c.name = std::move(name);
  c.value = std::move(value);
  return c;
}

Command cmd_clear(ObjectId id, std::string name) {
  Command c;
  c.kind = CommandKind::ClearProperty;
  c.id = id;
  c.name = std::move(name);
  return c;
}

Command cmd_set_parent(ObjectId id, ObjectId parent) {
  Command c;
  c.kind = CommandKind::SetParent;
  c.id = id;
  c.parent = parent;
  return c;
}

Command cmd_remove_record(ObjectId id) {
  Command c;
  c.kind = CommandKind::RemoveRecord;
  c.id = id;
  return c;
}

Command cmd_restore(ObjectId id, std::optional<ObjectRecord> record) {
  Command c;
  c.kind = CommandKind::RestoreRecord;
  c.id = id;
  c.record = std::move(record);
  return c;
}

// --- Layer --------------------------------------------------------------------------------------

ObjectRecord& Layer::ensure(ObjectId id) {
  auto [it, inserted] = records_.try_emplace(id);
  if (inserted) it->second.id = id;
  return it->second;
}

void Layer::set(ObjectRecord record) {
  const ObjectId id = record.id;
  records_.insert_or_assign(id, std::move(record));
}

void Layer::insert_sorted(Vector<ObjectRecord>&& records) {
  if (records.empty()) return;
  FlatMap<ObjectId, ObjectRecord> merged;
  merged.reserve(records_.size() + records.size());
  u32 i = 0, j = 0;
  const u32 n = records_.size(), m = records.size();
  while (i < n || j < m) {
    if (j < m && (i >= n || !(records_.key_at(i) < records[j].id))) {
      if (i < n && records_.key_at(i) == records[j].id) ++i;  // replaced
      const ObjectId id = records[j].id;
      merged.append_sorted(id, std::move(records[j]));
      ++j;
      continue;
    }
    const ObjectId id = records_.key_at(i);
    merged.append_sorted(id, std::move(records_.value_at(i)));
    ++i;
  }
  records_ = std::move(merged);
  records.clear();
}

LayerFile Layer::to_file() const {
  LayerFile file;
  file.name = name_;
  file.role = role_;
  file.objects.reserve(records_.size());
  for (auto [id, record] : records_)
    file.objects.push_back(record);
  stamp_record_types(file);
  return file;
}

LayerFile Layer::to_file(std::span<const ObjectId> ids) const {
  LayerFile file;
  file.name = name_;
  file.role = role_;
  file.objects.reserve(static_cast<u32>(ids.size()));
  for (const ObjectId id : ids) {
    if (const ObjectRecord* r = records_.find_value(id)) file.objects.push_back(*r);
  }
  stamp_record_types(file);
  return file;
}

namespace {

// The type-version table `stamp_record_types` gives, built one record at a time, so that a file's
// text can be written from records it never copies (Layer::to_json_text).
class TypeStamp {
 public:
  explicit TypeStamp(Vector<RecordTypeVersion>& types) : types_(types) { types_.clear(); }

  void add(const ObjectRecord& record) {
    const std::string_view type = record.type;
    if (type.empty() || type == last_) return;
    last_ = type;  // records of one type come in runs; skip the lookup for a repeat
    for (const RecordTypeVersion& v : types_)
      if (v.name == type) return;
    const schema::TypeInfo* info = registry_.find(type);
    if (info == nullptr || info->kind != schema::Kind::Struct) return;
    RecordTypeVersion v;
    v.name = std::string(type);
    v.version = info->version;
    types_.push_back(std::move(v));
  }

  void finish() {
    std::sort(
        types_.begin(), types_.end(),
        [](const RecordTypeVersion& a, const RecordTypeVersion& b) { return a.name < b.name; });
  }

 private:
  Vector<RecordTypeVersion>& types_;
  const schema::Registry& registry_ = schema::Registry::global();
  std::string_view last_;
};

// `"objects": []` as the writer spells an empty record array in the canonical (pretty) form.
constexpr std::string_view k_no_objects = "\"objects\": []";

// `write_json(schema::to_json(file))` for the LayerFile of `name`, `role` and the records `each`
// visits in id order, without that file (no record copied) and without the tree (roadmap D42).
// The header — the name, the role and the type table — is the writer's own text for a file with
// no records; each record is the writer's text for the record alone, moved two levels in. That is
// the same text because the canonical form is the writer's two-space indentation and every line
// break in it is structural (a string's own line breaks are escapes): the record array's elements
// sit at depth 2, so each of a record's lines gains four spaces. The byte-for-byte cases
// (save_tests.cpp, the corpus) hold it to the tree path.
template <class Each>
std::string layer_json_text(const std::string& name, LayerRole role, const Each& each) {
  LayerFile shell;
  shell.name = name;
  shell.role = role;
  {
    TypeStamp stamp(shell.types);
    each([&](const ObjectRecord& r) { stamp.add(r); });
    stamp.finish();
  }
  std::string head;
  (void)schema::write_json_text(schema::type_of<LayerFile>(), &shell, head);
  // The last match: what follows `objects` (the role, the type table's registry names) holds no
  // quote, where the layer's name before it may.
  const usize at = head.rfind(k_no_objects);
  ENGINE_VERIFY(at != std::string::npos, "doc: a layer file's header has no record array");
  std::string out;
  out.reserve(head.size() + 64);
  out.append(head, 0, at + k_no_objects.size() - 1);  // up to and with the '['
  std::string record;
  bool first = true;
  each([&](const ObjectRecord& r) {
    if (!first) out.push_back(',');
    first = false;
    out.append("\n    ");
    record.clear();
    (void)schema::write_json_text(schema::type_of<ObjectRecord>(), &r, record);
    usize from = 0;
    for (;;) {
      const usize nl = record.find('\n', from);
      if (nl == std::string::npos) {
        out.append(record, from, std::string::npos);
        break;
      }
      out.append(record, from, nl + 1 - from);
      out.append("    ");
      from = nl + 1;
    }
  });
  if (first) return head;  // no records: the writer's own `[]`
  out.append("\n  ]");
  out.append(head, at + k_no_objects.size(), std::string::npos);
  return out;
}

}  // namespace

void stamp_record_types(LayerFile& file) {
  TypeStamp stamp(file.types);
  for (const ObjectRecord& record : file.objects)
    stamp.add(record);
  stamp.finish();
}

bool check_record_types(const LayerFile& file, std::string& why) {
  const schema::Registry& registry = schema::Registry::global();
  for (const RecordTypeVersion& v : file.types) {
    // A type the file names by a former name is the renamed type, at the version it was written at.
    const schema::TypeInfo* info = registry.resolve(v.name);
    if (info == nullptr || info->kind != schema::Kind::Struct || v.version <= info->version)
      continue;
    why = "layer '" + file.name + "' holds " + v.name + " records at version " +
          std::to_string(v.version) + ", newer than this build's " + std::to_string(info->version) +
          ": it was written by a newer engine, and its fields may not be the ones this build reads";
    return false;
  }
  return true;
}

namespace {

// Renames one record's properties (and every struct value inside them) from former names to its
// type's current ones. False with `why` naming the layer, the record and both names when the record
// carries a field under two of them.
bool rename_record_properties(const schema::TypeInfo& info, std::string_view layer,
                              ObjectRecord& record, u32& renamed, std::string& why) {
  schema::ReadContext ctx;
  if (schema::rename_former_fields(info, record.properties, ctx, renamed)) return true;
  const schema::Diagnostic& d = ctx.diagnostics.front();
  const std::string_view first = std::string_view(d.path).substr(0, d.path.find('.'));
  why = describe_path(layer, record.id, first) +
        (d.path.size() > first.size() ? d.path.substr(first.size()) : std::string()) + ": " +
        d.message + " (" + info.qualified_name + " renamed it)";
  return false;
}

}  // namespace

bool rename_defining_records(LayerFile& file, std::string& why) {
  const schema::Registry& registry = schema::Registry::global();
  if (!registry.has_former_names()) return true;  // no type of this build was ever renamed
  const bool fields = registry.has_field_aliases();
  for (ObjectRecord& record : file.objects) {
    if (record.type.empty()) continue;
    const schema::TypeInfo* info = registry.find(record.type);
    if (info == nullptr) {
      info = registry.find_former(record.type);
      if (info == nullptr) continue;  // a type this build does not have: kept as data
      record.type = info->qualified_name;
    }
    if (!fields || info->kind != schema::Kind::Struct) continue;
    u32 renamed = 0;
    if (!rename_record_properties(*info, file.name, record, renamed, why)) return false;
  }
  return true;
}

bool Document::rename_override(u32 layer, ObjectRecord& record, std::string_view type, u32& renamed,
                               Vector<KeptName>& kept, std::string& why) const {
  const schema::Registry& registry = schema::Registry::global();
  if (type.empty()) {
    // No layer defines it, so nothing says which type's former names its properties are in:
    // kept as written, and reported where a property bears a name some type used to have.
    for (u32 p = 0; p < record.properties.size(); ++p) {
      const std::string& name = record.properties.key_at(p);
      if (registry.is_former_field_name(name))
        kept.push_back({layers_[layer].name(), record.id, name});
    }
    return true;
  }
  const schema::TypeInfo* info = registry.find(type);
  if (info == nullptr || info->kind != schema::Kind::Struct) return true;
  return rename_record_properties(*info, layers_[layer].name(), record, renamed, why);
}

bool Document::rename_override_records(u32& renamed, Vector<KeptName>& kept, std::string& why) {
  const schema::Registry& registry = schema::Registry::global();
  if (!registry.has_field_aliases()) return true;
  for (u32 l = 0; l < layers_.size(); ++l) {
    Layer& layer = layers_[l];  // not the mutable accessor: no record changes its composition
    const FlatMap<ObjectId, ObjectRecord>& records = std::as_const(layer).records();
    for (u32 i = 0; i < records.size(); ++i) {
      if (!records.value_at(i).type.empty()) continue;  // renamed as its file was read
      ObjectRecord& record = *layer.find(records.key_at(i));
      // Its type is the composed one: the index's answer, never a search of the other layers.
      u32 n = 0;
      if (!rename_override(l, record, type_of(record.id), n, kept, why)) return false;
      if (n == 0) continue;
      renamed += n;
      changes_[l].ids.insert(record.id);  // a save looks at it, and writes the new name
    }
  }
  return true;
}

Layer Layer::from_file(LayerFile&& file) {
  Layer layer(std::move(file.name), file.role);
  // A file's records are in id order when the store wrote it, so each is an append into a map of
  // exactly their count; one out of order still lands where it belongs.
  layer.records_.reserve(file.objects.size());
  for (ObjectRecord& r : file.objects) {
    // The reader grew the map a step at a time; the record keeps what it holds (document.h,
    // `Layer::reserve`). A map already at its size is not touched.
    r.properties.shrink_to_fit();
    const ObjectId id = r.id;
    layer.records_.insert_or_assign(id, std::move(r));
  }
  return layer;
}

std::string Layer::to_json_text() const {
  return layer_json_text(name_, role_, [this](const auto& visit) {
    for (u32 i = 0; i < records_.size(); ++i)
      visit(records_.value_at(i));
  });
}

std::string Layer::to_json_text(std::span<const ObjectId> ids) const {
  return layer_json_text(name_, role_, [this, ids](const auto& visit) {
    for (const ObjectId id : ids) {
      if (const ObjectRecord* r = records_.find_value(id)) visit(*r);
    }
  });
}

bool Layer::from_json_text(std::string_view text, Layer& out, schema::ReadContext& ctx) {
  // Straight from the text, with no tree of it: the tree path's verdicts word for word (D40).
  LayerFile file;
  JsonParseResult r;
  if (!schema::read_json_text(file, text, ctx, r)) {
    if (!r.ok) ctx.error(std::string("invalid JSON: ") + r.message);
    return false;
  }
  std::string why;
  if (!check_record_types(file, why) || !rename_defining_records(file, why)) {
    ctx.error(why);
    return false;
  }
  out = from_file(std::move(file));
  return true;
}

// --- Document: layers ---------------------------------------------------------------------------

// Out of line because StoredState is complete only here and in the store.
Document::Document() = default;
Document::~Document() = default;
Document::Document(Document&&) noexcept = default;
Document& Document::operator=(Document&&) noexcept = default;

u32 Document::add_layer(std::string name, LayerRole role) {
  return add_layer(Layer(std::move(name), role));
}

u32 Document::add_layer(Layer&& layer) {
  layers_.push_back(std::move(layer));
  // A layer that arrives has never been saved as this layer, even when one of its name was: the
  // store looks at every record of it.
  LayerChanges arrived;
  arrived.whole = true;
  changes_.push_back(std::move(arrived));
  unloaded_.push_back(UnloadedTiles{});
  const u32 index = layers_.size() - 1;
  // A layer arriving with records changes the composition of exactly those ids, and it arrives
  // strongest, so nothing below it moves.
  if (layers_[index].size() != 0) {
    ensure_index();
    reserve_index(layers_[index].records().keys());
    for (const ObjectId id : layers_[index].records().keys())
      touch(id);
  }
  return index;
}

bool Document::remove_layer(u32 index) {
  if (index >= layers_.size() || layers_.size() == 1) return false;
  // A layer loaded in part is not this document's to remove: the tiles that were not opened are
  // records nothing here holds, and the save that followed would have to delete files it never
  // read.
  if (unloaded_[index].any()) return false;
  // Its files are the store's to remove: it knows them from the last save, and the layer's name
  // is no longer in the stack.
  layers_.erase_at(index);
  changes_.erase_at(index);
  unloaded_.erase_at(index);
  if (edit_layer_ >= layers_.size()) {
    edit_layer_ = layers_.size() - 1;
  } else if (edit_layer_ > index) {
    --edit_layer_;
  }
  rebuild_index();
  return true;
}

i32 Document::find_layer(std::string_view name) const noexcept {
  for (u32 i = 0; i < layers_.size(); ++i) {
    if (layers_[i].name() == name) return static_cast<i32>(i);
  }
  return -1;
}

void Document::set_layer_partition(u32 index, LayerPartition partition) {
  ENGINE_ASSERT(index < layers_.size(), "Document::set_layer_partition: index out of range");
  layers_[index].set_partition(std::move(partition));
  changes_[index].whole = true;
  if (index_dirty_) return;  // the next query rebuilds, under the new grid
  // No record changed, so no composition did and nothing is stamped; but every object this layer
  // defines is filed under the new grid now, and an object is defined by one of its records, so
  // this layer's records are the only ones to look at.
  for (const ObjectId id : layers_[index].records().keys()) {
    IndexEntry* entry = index_.find_value(id);
    if (entry == nullptr || !entry->defined || entry->defining_layer != index) continue;
    const IndexEntry was = *entry;
    compose_tile(id, *entry);
    refile_tile(id, was, *entry);
  }
}

void Document::set_edit_layer(u32 index) noexcept {
  ENGINE_ASSERT(index < layers_.size(), "Document::set_edit_layer: index out of range");
  edit_layer_ = index;
}

// --- Document: the composed index -----------------------------------------------------------

Document::IndexEntry Document::compose(ObjectId id) const {
  IndexEntry entry;
  const u32 count = layers_.size();
  for (u32 i = 0; i < count; ++i) {
    const ObjectRecord* r = layers_[i].find(id);
    if (r == nullptr) continue;
    entry.layer_mask |= u64{1} << (i < 63 ? i : 63);
    if (!r->type.empty()) {
      entry.defined = true;
      entry.defining_layer = i;  // the strongest definition wins
    }
    if (r->parent.has_value()) entry.parent = *r->parent;
  }
  if (entry.defined) {
    for (u32 i = entry.defining_layer; i < count; ++i) {
      const ObjectRecord* r = layers_[i].find(id);
      if (r != nullptr && r->deleted) {
        entry.deleted = true;
        break;
      }
    }
  }
  compose_tile(id, entry);
  return entry;
}

void Document::compose_tile(ObjectId id, IndexEntry& entry) const {
  entry.tiled = false;
  entry.tile = TileCoord{};
  if (!entry.defined) return;
  const Layer& layer = layers_[entry.defining_layer];
  if (!layer.partitioned()) return;
  // The defining record alone, under its own layer's grid: the rule `layers/<layer>/tiles/` files
  // it by, so a tile of the index is exactly what the defining layers' tile files hold.
  const ObjectRecord* defining = layer.find(id);
  if (defining == nullptr) return;
  TileCoord tile;
  if (!doc::tile_of(*defining, layer.partition(), tile)) return;
  entry.tiled = true;
  entry.tile = tile;
}

void Document::link_child(ObjectId parent, ObjectId id) const {
  Vector<ObjectId>& list = children_[parent];
  const auto at = std::lower_bound(list.begin(), list.end(), id);
  const u32 pos = static_cast<u32>(at - list.begin());
  if (pos < list.size() && list[pos] == id) return;
  list.emplace(pos, id);
}

void Document::unlink_child(ObjectId parent, ObjectId id) const {
  Vector<ObjectId>* list = children_.find_value(parent);
  if (list == nullptr) return;
  const auto at = std::lower_bound(list->begin(), list->end(), id);
  const u32 pos = static_cast<u32>(at - list->begin());
  if (pos >= list->size() || !((*list)[pos] == id)) return;
  list->erase_at(pos);
  if (list->empty()) children_.erase(parent);
}

namespace {

// A pending list after its merge: emptied, and its block given back when it had grown past what a
// burst of edits leaves — after a load it held every id of the document, sixteen bytes a record
// kept for nothing (doc.md, "What a record costs in memory"). A small one keeps its block, so a
// command and a query in turn do not allocate each time.
constexpr u32 k_pending_kept = 1024;
void release_pending(Vector<ObjectId>& pending) {
  if (pending.capacity() > k_pending_kept) {
    pending = Vector<ObjectId>{};
  } else {
    pending.clear();
  }
}

}  // namespace

void Document::flush_live() const {
  if (live_pending_.empty()) return;
  std::sort(live_pending_.begin(), live_pending_.end());
  Vector<ObjectId> merged;
  merged.reserve(live_.size() + live_pending_.size());
  u32 i = 0, j = 0;
  const u32 n = live_.size(), m = live_pending_.size();
  while (i < n || j < m) {
    if (j < m && (i >= n || !(live_[i] < live_pending_[j]))) {
      const ObjectId id = live_pending_[j];
      while (j < m && live_pending_[j] == id)
        ++j;
      if (i < n && live_[i] == id) ++i;
      const IndexEntry* entry = index_.find_value(id);
      if (entry != nullptr && entry->live()) merged.push_back(id);
      continue;
    }
    merged.push_back(live_[i]);
    ++i;
  }
  live_ = std::move(merged);
  release_pending(live_pending_);
}

void Document::flush_untiled() const {
  if (untiled_pending_.empty()) return;
  // flush_live's merge, with "in no tile" for "live": an id is in the list after the merge exactly
  // when its entry says so now, whatever it said at each change in between.
  std::sort(untiled_pending_.begin(), untiled_pending_.end());
  Vector<ObjectId> merged;
  merged.reserve(untiled_.size() + untiled_pending_.size());
  u32 i = 0, j = 0;
  const u32 n = untiled_.size(), m = untiled_pending_.size();
  while (i < n || j < m) {
    if (j < m && (i >= n || !(untiled_[i] < untiled_pending_[j]))) {
      const ObjectId id = untiled_pending_[j];
      while (j < m && untiled_pending_[j] == id)
        ++j;
      if (i < n && untiled_[i] == id) ++i;
      const IndexEntry* entry = index_.find_value(id);
      if (entry != nullptr && entry->untiled()) merged.push_back(id);
      continue;
    }
    merged.push_back(untiled_[i]);
    ++i;
  }
  untiled_ = std::move(merged);
  release_pending(untiled_pending_);
}

void Document::refile_tile(ObjectId id, const IndexEntry& was, const IndexEntry& now) const {
  const bool same_tile = was.in_tile() && now.in_tile() && was.tile == now.tile;
  if (was.in_tile() && !same_tile) {
    const u64 key = tile_key(was.tile);
    if (Vector<ObjectId>* list = tiles_.find_value(key)) {
      const auto at = std::lower_bound(list->begin(), list->end(), id);
      const u32 pos = static_cast<u32>(at - list->begin());
      if (pos < list->size() && (*list)[pos] == id) list->erase_at(pos);
      if (list->empty()) tiles_.erase(key);
    }
  }
  if (now.in_tile() && !same_tile) {
    Vector<ObjectId>& list = tiles_[tile_key(now.tile)];
    const auto at = std::lower_bound(list.begin(), list.end(), id);
    const u32 pos = static_cast<u32>(at - list.begin());
    if (pos >= list.size() || !(list[pos] == id)) list.emplace(pos, id);
  }
  if (was.untiled() != now.untiled()) untiled_pending_.push_back(id);
}

void Document::rebuild_index() const {
  index_.clear();
  children_.clear();
  live_.clear();
  live_pending_.clear();
  tiles_.clear();
  untiled_.clear();
  untiled_pending_.clear();
  index_dirty_ = false;

  FlatSet<ObjectId> ids;
  for (const Layer& layer : layers_) {
    for (const ObjectId id : layer.records().keys())
      ids.insert(id);
  }
  index_.reserve(ids.size());
  live_.reserve(ids.size());
  // After a rebuild the document cannot say what changed — the mutable accessor could have edited
  // anything, and a removed layer shifted every index above it — so every id is stamped with one
  // fresh revision and the feed starts again above it. A reader behind the new floor resynchronizes
  // (changed_since returns false) and finds every id newer than what it holds: correct, and no more
  // than the full pass it would otherwise have had to make.
  const u64 restamp = ++revision_;
  feed_.clear();
  feed_floor_ = restamp;
  for (const ObjectId id : ids) {  // FlatSet iterates in key order, so every list comes out sorted
    IndexEntry entry = compose(id);
    entry.revision = restamp;
    index_.insert(id, entry);
    if (!entry.live()) continue;
    live_.push_back(id);
    children_[entry.parent].push_back(id);
    if (entry.tiled) {
      tiles_[tile_key(entry.tile)].push_back(id);
    } else {
      untiled_.push_back(id);
    }
  }
}

void Document::reserve_index(std::span<const ObjectId> arriving) const {
  u32 fresh = 0;
  for (const ObjectId id : arriving)
    fresh += index_.contains(id) ? 0u : 1u;
  if (fresh != 0) index_.reserve(index_.size() + fresh);
}

u64 Document::stamp(ObjectId id) const {
  const u64 revision = ++revision_;
  feed_.push_back(id);
  // Bounded at twice the index (and never below 4,096, so a small document is not trimming every
  // few edits): the older half goes, and the floor moves to the last revision it held. An entry is
  // an id, 16 bytes — its revision is its place (document.h) — so the bound is about 32 bytes per
  // record the document holds.
  const u32 bound = index_.size() * 2u > 4096u ? index_.size() * 2u : 4096u;
  if (feed_.size() > bound) {
    const u32 half = feed_.size() / 2u;
    feed_floor_ += half;  // the revision of feed_[half - 1]
    feed_.erase(feed_.begin(), feed_.begin() + half);
  }
  ENGINE_ASSERT(feed_.size() == revision_ - feed_floor_, "doc: the feed lost its place");
  return revision;
}

void Document::touch(ObjectId id) {
  ensure_index();
  IndexEntry fresh = compose(id);
  fresh.revision = stamp(id);
  const IndexEntry* existing = index_.find_value(id);
  const IndexEntry was = existing != nullptr ? *existing : IndexEntry{};
  const bool was_live = was.live();
  const ObjectId was_parent = was.parent;
  const bool now_live = fresh.live();
  // The same record that moved the object in the stack is the only thing that can move it between
  // tiles: its defining record's position, its defining layer, or its liveness.
  refile_tile(id, was, fresh);

  if (!fresh.held()) {
    index_.erase(id);
  } else if (existing != nullptr) {
    index_.insert_or_assign(id, fresh);
  } else {
    index_.insert(id, fresh);
  }
  if (was_live != now_live) live_pending_.push_back(id);
  if (was_live && (!now_live || !(was_parent == fresh.parent))) unlink_child(was_parent, id);
  if (now_live && (!was_live || !(was_parent == fresh.parent))) link_child(fresh.parent, id);
}

bool Document::dirty() const noexcept {
  for (const LayerChanges& c : changes_) {
    if (c.any()) return true;
  }
  return false;
}

void Document::clear_dirty() noexcept {
  for (LayerChanges& c : changes_) {
    c.ids.clear();
    c.whole = false;
  }
}

void Document::mark_all_dirty() {
  for (LayerChanges& c : changes_)
    c.whole = true;
  stored_.reset();
}

bool Document::validate_index(Vector<Diagnostic>* out) const {
  ensure_index();
  flush_live();
  flush_untiled();
  auto report = [&](ObjectId id, std::string message) {
    diag(out, describe_path("$index", id), std::move(message));
  };

  // A linear recomputation of everything the index claims, from the layers alone.
  FlatSet<ObjectId> ids;
  for (const Layer& layer : layers_) {
    for (const ObjectId id : layer.records().keys())
      ids.insert(id);
  }
  Vector<ObjectId> want_live;
  FlatMap<ObjectId, Vector<ObjectId>> want_children;
  FlatMap<TileCoord, Vector<ObjectId>> want_tiles;
  Vector<ObjectId> want_untiled;
  u32 mismatches = 0;
  for (const ObjectId id : ids) {
    const IndexEntry want = compose(id);
    if (want.live()) {
      want_live.push_back(id);
      want_children[want.parent].push_back(id);
      if (want.tiled) {
        want_tiles[want.tile].push_back(id);
      } else {
        want_untiled.push_back(id);
      }
    }
    const IndexEntry* have = index_.find_value(id);
    if (have == nullptr) {
      ++mismatches;
      report(id, "the index has no entry for a record the layers hold");
      continue;
    }
    if (have->defined != want.defined || have->deleted != want.deleted ||
        have->defining_layer != want.defining_layer || have->layer_mask != want.layer_mask ||
        !(have->parent == want.parent)) {
      ++mismatches;
      report(id, "the index entry disagrees with the layers");
    }
    if (have->tiled != want.tiled || (want.tiled && !(have->tile == want.tile))) {
      ++mismatches;
      report(id, "the index files the object under another tile than its defining record's");
    }
  }
  for (const ObjectId id : index_.keys()) {
    if (!ids.contains(id)) {
      ++mismatches;
      report(id, "the index has an entry no layer holds a record for");
    }
  }
  if (live_ != want_live) {
    ++mismatches;
    diag(out, "$index", "the live object list disagrees with the layers");
  }
  for (auto [parent, want] : want_children) {
    const Vector<ObjectId>* have = children_.find_value(parent);
    if (have == nullptr || *have != want) {
      ++mismatches;
      report(parent, "the children list disagrees with the layers");
    }
  }
  for (const ObjectId parent : children_.keys()) {
    if (!want_children.contains(parent)) {
      ++mismatches;
      report(parent, "the children list names a parent with no live children");
    }
  }
  auto tile_path = [](TileCoord tile) {
    return "$index/tile/" + std::to_string(tile.x) + "_" + std::to_string(tile.y);
  };
  for (auto [tile, want] : want_tiles) {
    const Vector<ObjectId>* have = tiles_.find_value(tile_key(tile));
    if (have == nullptr || *have != want) {
      ++mismatches;
      diag(out, tile_path(tile), "the tile's list disagrees with the layers");
    }
  }
  for (u32 i = 0; i < tiles_.size(); ++i) {
    const u64 key = tiles_.key_at(i);
    const TileCoord tile{static_cast<i32>(static_cast<u32>(key >> 32)),
                         static_cast<i32>(static_cast<u32>(key))};
    if (!want_tiles.contains(tile)) {
      ++mismatches;
      diag(out, tile_path(tile), "the tile index names a tile no live object is in");
    }
  }
  if (untiled_ != want_untiled) {
    ++mismatches;
    diag(out, "$index", "the untiled list disagrees with the layers");
  }
  // A layer loaded in part: what is not loaded is not held, and nothing held stands in a tile
  // that was not opened; the two views of the unopened tiles agree.
  u32 partial = 0;
  for (u32 l = 0; l < layers_.size(); ++l) {
    const UnloadedTiles& u = unloaded_[l];
    if (!u.any()) {
      if (!u.ids.empty()) {
        ++mismatches;
        diag(out, "$index", "a layer with every tile open lists ids as not loaded");
      }
      continue;
    }
    ++partial;
    u32 listed = 0;
    for (auto [tile, tile_ids] : u.tiles) {
      listed += tile_ids.size();
      for (const ObjectId id : tile_ids) {
        const TileCoord* where = u.ids.find_value(id);
        if (where == nullptr || !(*where == tile)) {
          ++mismatches;
          report(id, "an unopened tile lists an id the not-loaded ids file elsewhere");
        }
        if (layers_[l].find(id) != nullptr) {
          ++mismatches;
          report(id, "the layer holds a record its index files in a tile that was not opened");
        }
      }
    }
    if (listed != u.ids.size()) {
      ++mismatches;
      diag(out, "$index", "the not-loaded ids disagree with the unopened tiles' lists");
    }
    for (auto [id, record] : layers_[l].records()) {
      TileCoord tile;
      if (doc::tile_of(record, layers_[l].partition(), tile) && u.tiles.contains(tile)) {
        ++mismatches;
        report(id, "a record the layer holds stands in a tile that was not opened");
      }
    }
  }
  if (partial != partial_layers_) {
    ++mismatches;
    diag(out, "$index", "the count of layers loaded in part disagrees with the layers");
  }
  // The feed keeps no revision an entry: an entry's place is its revision.
  if (feed_.size() != revision_ - feed_floor_) {
    ++mismatches;
    diag(out, "$index", "the change feed's length is not the revisions since its floor");
  }
  return mismatches == 0;
}

// --- Document: composition ----------------------------------------------------------------------

bool Document::is_defined(ObjectId id) const noexcept {
  ensure_index();
  const IndexEntry* entry = index_.find_value(id);
  return entry != nullptr && entry->defined;
}

bool Document::resolve(ObjectId id, ResolvedObject& out) const {
  ensure_index();
  const IndexEntry* entry = index_.find_value(id);
  if (entry == nullptr || !entry->defined) {
    out = ResolvedObject{};
    out.id = id;
    return false;
  }
  out = ResolvedObject{};
  out.id = id;
  out.parent = entry->parent;
  out.defining_layer = entry->defining_layer;
  out.deleted = entry->deleted;
  out.type = layers_[entry->defining_layer].find(id)->type;
  for_each_record(id, *entry, [&](u32, const ObjectRecord& r) {
    for (auto [name, value] : r.properties)
      out.properties.insert_or_assign(std::string_view(name), &value);
  });
  return true;
}

bool Document::exists(ObjectId id) const noexcept {
  ensure_index();
  const IndexEntry* entry = index_.find_value(id);
  return entry != nullptr && entry->live();
}

const JsonValue* Document::property(ObjectId id, std::string_view name) const noexcept {
  ensure_index();
  const IndexEntry* entry = index_.find_value(id);
  if (entry == nullptr || !entry->defined) return nullptr;
  const JsonValue* found = nullptr;
  for_each_record(id, *entry, [&](u32, const ObjectRecord& r) {
    if (const JsonValue* v = r.properties.find_value(name)) found = v;
  });
  return found;
}

Vector<ObjectId> Document::objects() const {
  ensure_index();
  flush_live();
  return live_;
}

u32 Document::object_count() const noexcept {
  ensure_index();
  flush_live();
  return live_.size();
}

Vector<ObjectId> Document::children(ObjectId parent) const {
  ensure_index();
  const Vector<ObjectId>* list = children_.find_value(parent);
  return list != nullptr ? *list : Vector<ObjectId>{};
}

Vector<ObjectId> Document::ids_in_tile(TileCoord tile) const {
  ensure_index();
  const Vector<ObjectId>* list = tiles_.find_value(tile_key(tile));
  return list != nullptr ? *list : Vector<ObjectId>{};
}

Vector<ObjectId> Document::untiled() const {
  ensure_index();
  flush_untiled();
  return untiled_;
}

bool Document::object_tile(ObjectId id, TileCoord& out) const noexcept {
  ensure_index();
  const IndexEntry* entry = index_.find_value(id);
  if (entry == nullptr || !entry->defined || !entry->tiled) return false;
  out = entry->tile;
  return true;
}

u32 Document::occupied_tiles() const noexcept {
  ensure_index();
  return tiles_.size();
}

std::string_view Document::type_of(ObjectId id) const noexcept {
  ensure_index();
  const IndexEntry* entry = index_.find_value(id);
  if (entry == nullptr || !entry->defined) return {};
  const ObjectRecord* r = layers_[entry->defining_layer].find(id);
  return r != nullptr ? std::string_view(r->type) : std::string_view{};
}

ObjectId Document::parent_of(ObjectId id) const noexcept {
  ensure_index();
  const IndexEntry* entry = index_.find_value(id);
  return entry != nullptr ? entry->parent : ObjectId{};
}

// --- Document: a layer loaded in part -----------------------------------------------------------

bool Document::not_loaded(ObjectId id, u32* layer, TileCoord* tile) const noexcept {
  if (partial_layers_ == 0) return false;
  for (u32 l = 0; l < unloaded_.size(); ++l) {
    const TileCoord* where = unloaded_[l].ids.find_value(id);
    if (where == nullptr) continue;
    if (layer != nullptr) *layer = l;
    if (tile != nullptr) *tile = *where;
    return true;
  }
  return false;
}

Presence Document::presence(ObjectId id) const noexcept {
  if (not_loaded(id)) return Presence::NotLoaded;
  ensure_index();
  return index_.contains(id) ? Presence::Held : Presence::Absent;
}

std::string Document::not_loaded_message(ObjectId id, std::string_view layer, TileCoord tile) {
  char hex[Id128::k_hex_length + 1];
  id.to_hex(hex);
  std::string out = "record ";
  out.append(hex, Id128::k_hex_length);
  out.append(" is in tile ");
  out.append(std::to_string(tile.x)).append("_").append(std::to_string(tile.y));
  out.append(" of layer '").append(layer);
  out.append("', which is not loaded: open the tile before anything names the record");
  return out;
}

void Document::set_unloaded(u32 index, UnloadedTiles&& unloaded) {
  if (unloaded_[index].any()) --partial_layers_;
  unloaded_[index] = std::move(unloaded);
  if (unloaded_[index].any()) ++partial_layers_;
  layers_[index].partly_loaded_ = unloaded_[index].any();
}

void Document::adopt_tiles(u32 index, std::span<const TileCoord> tiles,
                           Vector<ObjectRecord>&& records) {
  UnloadedTiles& u = unloaded_[index];
  const bool was_partial = u.any();
  for (const TileCoord tile : tiles) {
    const Vector<ObjectId>* ids = u.tiles.find_value(tile);
    if (ids == nullptr) continue;
    for (const ObjectId id : *ids)
      u.ids.erase(id);
    u.tiles.erase(tile);
  }
  if (was_partial && !u.any()) --partial_layers_;
  layers_[index].partly_loaded_ = u.any();
  Vector<ObjectId> arrived;
  arrived.reserve(records.size());
  for (const ObjectRecord& r : records)
    arrived.push_back(r.id);
  layers_[index].insert_sorted(std::move(records));
  if (!index_dirty_) reserve_index(arrived);
  // Each id's composition changed — it is held now — so the index and the feed hear of it, as
  // they do of a layer that arrives with records. Nothing is noted for the next save: the records
  // are what the files hold.
  ensure_index();
  for (const ObjectId id : arrived)
    touch(id);
}

// --- Document: the change feed
// --------------------------------------------------------------------

u64 Document::revision_of(ObjectId id) const noexcept {
  ensure_index();
  const IndexEntry* entry = index_.find_value(id);
  return entry != nullptr ? entry->revision : 0;
}

bool Document::changed_since(u64 since, Vector<ObjectId>& out) const {
  ensure_index();
  if (since < feed_floor_) return false;
  // The feed is in revision order, one revision an entry from the floor's next on, so the changes
  // after `since` are the suffix that starts `since - feed_floor_` entries in.
  const u64 skip = since - feed_floor_;
  const u32 before = out.size();
  for (u64 k = skip; k < feed_.size(); ++k)
    out.push_back(feed_[static_cast<u32>(k)]);
  // Each id once, in id order: a record edited forty times since the reader last looked is one
  // record to look at, and id order is what makes what the reader does with them reproducible.
  std::sort(out.begin() + before, out.end());
  out.erase(std::unique(out.begin() + before, out.end()), out.end());
  return true;
}

bool Document::would_cycle(ObjectId id, ObjectId new_parent) const {
  ensure_index();
  ObjectId cursor = new_parent;
  u32 hops = 0;
  const u32 limit = index_.size() + 1;
  while (!cursor.is_null()) {
    if (cursor == id) return true;
    const IndexEntry* entry = index_.find_value(cursor);
    if (entry == nullptr || !entry->defined) return false;
    cursor = entry->parent;
    if (++hops > limit) return true;  // an existing cycle counts as a cycle
  }
  return false;
}

void Document::prune(Layer& layer, ObjectId id) noexcept {
  const ObjectRecord* r = layer.find(id);
  if (r != nullptr && is_override_only(*r)) layer.remove(id);
}

// --- Document: a command naming a former name ---------------------------------------------------

Document::CommandNames Document::rename_command(const Command& cmd, Command& out,
                                                std::string& why) const {
  const schema::Registry& registry = schema::Registry::global();
  const auto struct_of = [&](std::string_view type) -> const schema::TypeInfo* {
    const schema::TypeInfo* info = registry.resolve(type);
    return info != nullptr && info->kind == schema::Kind::Struct ? info : nullptr;
  };
  CommandNames result = CommandNames::current;
  // The first former name found is the one the refusal names.
  const auto note = [&](std::string message) {
    if (result == CommandNames::current) why = std::move(message);
    if (result != CommandNames::refused) result = CommandNames::renamed;
  };
  const auto refuse = [&](const schema::ReadContext& ctx) {
    why = ctx.diagnostics.empty()
              ? std::string("a field is named twice")
              : ctx.diagnostics.front().path + ": " + ctx.diagnostics.front().message;
    result = CommandNames::refused;
  };
  // An object of `info` held as `members`: a member under a former name is named outright, one
  // inside a struct value by the value's renamed form.
  const auto rename_members = [&](const schema::TypeInfo& info, JsonValue::Object& members,
                                  const JsonValue* whole) {
    for (u32 i = 0; i < members.size(); ++i) {
      const std::string& key = members.key_at(i);
      if (info.find_field(key) != nullptr) continue;
      if (const schema::FieldInfo* f = info.find_field_alias(key)) {
        note("'" + key + "' is a former name of " + info.qualified_name + "'s '" + f->name +
             "': write '" + f->name + "'");
      }
    }
    schema::ReadContext ctx;
    u32 n = 0;
    if (!schema::rename_former_fields(info, members, ctx, n)) {
      refuse(ctx);
    } else if (n > 0) {
      note(whole != nullptr ? "a value names a field by a former name: write " +
                                  write_json(*whole, JsonWriteOptions{false})
                            : std::string("the record names a field by a former name"));
    }
  };

  out = cmd;
  switch (cmd.kind) {
    case CommandKind::CreateObject: {
      if (registry.find(cmd.type) == nullptr) {
        if (const schema::TypeInfo* info = registry.find_former(cmd.type)) {
          out.type = info->qualified_name;
          note("'" + cmd.type + "' is a former name of '" + out.type + "': write '" + out.type +
               "'");
        }
      }
      const schema::TypeInfo* info = struct_of(out.type);
      if (info != nullptr && out.value.is_object())
        rename_members(*info, out.value.as_object(), &out.value);
      break;
    }
    case CommandKind::SetProperty:
    case CommandKind::ClearProperty: {
      const schema::TypeInfo* info = struct_of(type_of(cmd.id));
      if (info == nullptr) break;
      if (info->find_field(cmd.name) == nullptr) {
        if (const schema::FieldInfo* f = info->find_field_alias(cmd.name)) {
          out.name = f->name;
          note("'" + cmd.name + "' is a former name of " + info->qualified_name + "'s '" + f->name +
               "': write '" + f->name + "'");
        }
      }
      const schema::FieldInfo* field = info->find_field(out.name);
      if (cmd.kind != CommandKind::SetProperty || field == nullptr) break;
      schema::ReadContext ctx;
      u32 n = 0;
      if (!schema::rename_former_fields(field->type, out.value, ctx, n)) {
        refuse(ctx);
      } else if (n > 0) {
        note("the value of '" + out.name + "' names a field by a former name: write " +
             write_json(out.value, JsonWriteOptions{false}));
      }
      break;
    }
    case CommandKind::RestoreRecord: {
      if (!out.record.has_value()) break;
      ObjectRecord& record = *out.record;
      if (!record.type.empty() && registry.find(record.type) == nullptr) {
        if (const schema::TypeInfo* info = registry.find_former(record.type)) {
          note("'" + record.type + "' is a former name of '" + info->qualified_name + "': write '" +
               info->qualified_name + "'");
          record.type = info->qualified_name;
        }
      }
      const schema::TypeInfo* info =
          struct_of(record.type.empty() ? type_of(cmd.id) : std::string_view(record.type));
      if (info != nullptr) rename_members(*info, record.properties, nullptr);
      break;
    }
    default: break;
  }
  return result;
}

// --- Document: mutation -------------------------------------------------------------------------

bool Document::apply(const Command& cmd, Command* inverse, Vector<Diagnostic>* diagnostics,
                     bool strict) {
  return apply_command(cmd, inverse, diagnostics, strict, nullptr);
}

bool Document::apply_command(const Command& cmd, Command* inverse, Vector<Diagnostic>* diagnostics,
                             bool strict, bool* refused) {
  ENGINE_VERIFY(edit_layer_ < layers_.size(), "Document::apply: no layers");
  Layer& layer = layers_[edit_layer_];
  const std::string& layer_name = layer.name();

  auto fail = [&](const char* message) {
    diag(diagnostics, describe_path(layer_name, cmd.id, cmd.name), message);
    return false;
  };
  // **A layer loaded in part** (doc.md, "A layer loaded in part"). `partial` is the edit layer's
  // unopened tiles, null in a document loaded whole, which then pays the one comparison.
  const UnloadedTiles* partial =
      partial_layers_ != 0 && unloaded_[edit_layer_].any() ? &unloaded_[edit_layer_] : nullptr;
  std::optional<ObjectRecord> before;  // the record as it was, when no inverse keeps it
  auto snapshot_inverse = [&]() {
    if (inverse == nullptr) {
      if (partial != nullptr) {
        if (const ObjectRecord* r = layer.find(cmd.id)) before = *r;
      }
      return;
    }
    *inverse = Command{};
    inverse->kind = CommandKind::RestoreRecord;
    inverse->id = cmd.id;
    if (const ObjectRecord* r = layer.find(cmd.id)) inverse->record = *r;
  };
  auto refuse_not_loaded = [&](ObjectId id, const char* what) {
    u32 where = 0;
    TileCoord tile;
    if (!not_loaded(id, &where, &tile)) return false;
    diag(diagnostics, describe_path(layer_name, cmd.id, cmd.name),
         std::string(what) + not_loaded_message(id, layers_[where].name(), tile));
    if (refused != nullptr) *refused = true;
    return true;
  };
  // What every case that changed the edit layer's record ends with: the record noted as edited —
  // unless it now stands in a tile that was not opened, where the tile's file would have to be
  // written without having been read. Then the record is put back as it was, before the index or
  // the feed heard of the change, and the command is refused by name.
  auto done = [&]() {
    if (partial != nullptr) {
      const ObjectRecord* r = layer.find(cmd.id);
      TileCoord tile;
      if (r != nullptr && doc::tile_of(*r, layer.partition(), tile) &&
          partial->tiles.contains(tile)) {
        const std::optional<ObjectRecord>& was = inverse != nullptr ? inverse->record : before;
        if (was.has_value()) {
          layer.set(ObjectRecord(*was));
        } else {
          layer.remove(cmd.id);
        }
        diag(diagnostics, describe_path(layer_name, cmd.id, cmd.name),
             "the record would stand in tile " + std::to_string(tile.x) + "_" +
                 std::to_string(tile.y) + " of layer '" + layer_name +
                 "', which is not loaded: open the tile before a record moves into it");
        if (refused != nullptr) *refused = true;
        return false;
      }
    }
    edited(cmd.id);
    return true;
  };

  if (cmd.id.is_null()) return fail("command needs an object id");
  // Strict or not — a client's command, an undo, a redo, a merge's or a rollback's replayed diff —
  // a command naming a record that is not loaded is refused, never applied as if it were missing.
  if (partial_layers_ != 0 && refuse_not_loaded(cmd.id, "")) return false;

  // **Former names** (`@alias`; doc.md, "A command that names a former name"): a client's command
  // (strict) naming a type or a property by a name it had before a rename is refused, the message
  // naming what to write instead; the engine's own (not strict: undo and redo of a journal written
  // before the rename, a rollback's diff) is renamed and applied, so the document never holds a
  // field under a name the next load would refuse beside its current one.
  if (schema::Registry::global().has_former_names()) {
    Command renamed;
    std::string why;
    const CommandNames names = rename_command(cmd, renamed, why);
    if (names != CommandNames::current) {
      // One field under two names is refused either way: nothing says which value was meant.
      if (strict || names == CommandNames::refused) {
        diag(diagnostics, describe_path(layer_name, cmd.id, cmd.name), std::move(why));
        return false;
      }
      return apply_command(renamed, inverse, diagnostics, strict, refused);
    }
  }

  // Every case that changes the edit layer ends with edited(cmd.id): a command edits one record,
  // so exactly one object's place in the composed index moved, and one record of one layer is
  // what the next save has to look at.
  switch (cmd.kind) {
    case CommandKind::CreateObject: {
      if (cmd.type.empty()) return fail("CreateObject requires a type");
      if (strict && is_defined(cmd.id)) return fail("object already exists");
      const ObjectId parent = cmd.parent.value_or(ObjectId{});
      if (strict && !parent.is_null() && !exists(parent)) {
        if (refuse_not_loaded(parent, "the parent: ")) return false;
        return fail("parent does not exist");
      }
      if (!cmd.value.is_null() && !cmd.value.is_object())
        return fail("initial properties must be an object");
      snapshot_inverse();
      ObjectRecord& r = layer.ensure(cmd.id);
      r.type = cmd.type;
      r.parent = parent;
      r.deleted = false;
      if (cmd.value.is_object()) {
        for (auto [name, value] : cmd.value.as_object())
          r.properties.insert_or_assign(name, value);
      }
      return done();
    }
    case CommandKind::DeleteObject: {
      if (strict && !exists(cmd.id)) return fail("object does not exist");
      snapshot_inverse();
      ObjectRecord* r = layer.find(cmd.id);
      if (r != nullptr && !r->type.empty()) {
        layer.remove(cmd.id);  // the edit layer defines it: drop the definition
      } else {
        layer.ensure(cmd.id).deleted = true;  // defined below: tombstone
      }
      return done();
    }
    case CommandKind::SetProperty: {
      if (cmd.name.empty()) return fail("SetProperty requires a property name");
      if (strict && !exists(cmd.id)) return fail("object does not exist");
      snapshot_inverse();
      layer.ensure(cmd.id).properties.insert_or_assign(cmd.name, cmd.value);
      return done();
    }
    case CommandKind::ClearProperty: {
      if (cmd.name.empty()) return fail("ClearProperty requires a property name");
      snapshot_inverse();
      if (ObjectRecord* r = layer.find(cmd.id)) {
        r->properties.erase(cmd.name);
        prune(layer, cmd.id);
      }
      return done();
    }
    case CommandKind::SetParent: {
      const ObjectId parent = cmd.parent.value_or(ObjectId{});
      if (strict) {
        if (!exists(cmd.id)) return fail("object does not exist");
        if (!parent.is_null() && !exists(parent)) {
          if (refuse_not_loaded(parent, "the parent: ")) return false;
          return fail("parent does not exist");
        }
        if (would_cycle(cmd.id, parent)) return fail("parent would create a cycle");
        // In a document loaded in part that walk ends at an ancestor that is not loaded, whose own
        // parent only its tile says: it may be this record, and the save would then hold a cycle
        // no load accepts. So a chain that leaves what is held is refused by name.
        if (partial_layers_ != 0) {
          for (ObjectId up = parent; !up.is_null(); up = parent_of(up)) {
            const char* what = up == parent ? "the parent: " : "an ancestor of the parent: ";
            if (refuse_not_loaded(up, what)) return false;
            if (!is_defined(up)) break;  // where would_cycle's walk ended
          }
        }
      }
      snapshot_inverse();
      layer.ensure(cmd.id).parent = parent;
      return done();
    }
    case CommandKind::RemoveRecord: {
      snapshot_inverse();
      layer.remove(cmd.id);
      return done();
    }
    case CommandKind::RestoreRecord: {
      snapshot_inverse();
      if (cmd.record.has_value()) {
        ObjectRecord r = *cmd.record;
        r.id = cmd.id;
        layer.set(std::move(r));
      } else {
        layer.remove(cmd.id);
      }
      return done();
    }
  }
  return fail("unknown command kind");
}

Transaction Document::begin(Attribution attribution) {
  return Transaction(*this, std::move(attribution));
}

bool Document::replay(std::string_view layer, std::span<const Command> commands, bool reversed,
                      Vector<Diagnostic>* diagnostics) {
  const i32 idx = find_layer(layer);
  if (idx < 0) return false;
  // **All or nothing against what is not loaded.** A patch naming a record in a tile that was not
  // opened is refused before any of it is applied; one that would move a record into such a tile is
  // found as its command is applied, and what was applied before it is put back.
  const bool partial = partial_layers_ != 0;
  if (partial) {
    for (const Command& c : commands) {
      u32 where = 0;
      TileCoord tile;
      if (!not_loaded(c.id, &where, &tile)) continue;
      diag(diagnostics, describe_path(layer, c.id, c.name),
           not_loaded_message(c.id, layers_[where].name(), tile));
      return false;
    }
  }
  const u32 previous = edit_layer_;
  edit_layer_ = static_cast<u32>(idx);
  bool ok = true;
  Vector<Command> applied;  // the inverses, kept only where a refusal can follow
  for (u32 k = 0; k < commands.size(); ++k) {
    const Command& c = commands[reversed ? commands.size() - 1 - k : k];
    Command inverse;
    bool refused = false;
    if (apply_command(c, partial ? &inverse : nullptr, diagnostics, false, &refused)) {
      if (partial) applied.push_back(std::move(inverse));
      continue;
    }
    ok = false;
    if (!refused) continue;
    for (u32 i = applied.size(); i > 0; --i)
      (void)apply_command(applied[i - 1], nullptr, nullptr, false, nullptr);
    break;
  }
  edit_layer_ = previous;
  return ok;
}

bool Document::undo(const Patch& patch, Vector<Diagnostic>* diagnostics) {
  return replay(patch.layer, patch.inverse, /*reversed=*/true, diagnostics);
}

bool Document::redo(const Patch& patch, Vector<Diagnostic>* diagnostics) {
  return replay(patch.layer, patch.forward, /*reversed=*/false, diagnostics);
}

// --- Document: validation -----------------------------------------------------------------------

bool Document::validate(Vector<Diagnostic>& out) const {
  const u32 before = out.size();
  const schema::Registry& registry = schema::Registry::global();

  // Definition uniqueness and type existence, per record.
  FlatMap<ObjectId, u32> definitions;
  for (const Layer& layer : layers_) {
    for (auto [id, record] : layer.records()) {
      if (record.type.empty()) continue;
      definitions[id] += 1;
      const schema::TypeInfo* info = registry.find(record.type);
      if (info == nullptr || info->kind != schema::Kind::Struct) {
        out.push_back(
            {describe_path(layer.name(), id), "unknown object type '" + record.type + "'"});
      }
    }
  }
  for (auto [id, count] : definitions) {
    if (count > 1)
      out.push_back({describe_path("*", id), "object is defined in more than one layer"});
  }

  // Overrides for objects nobody defines.
  for (const Layer& layer : layers_) {
    for (auto [id, record] : layer.records()) {
      // An override of an object in a tile that was not opened is not one "no layer defines".
      if (record.type.empty() && !definitions.contains(id) && !not_loaded(id)) {
        out.push_back(
            {describe_path(layer.name(), id), "override record for an object no layer defines"});
      }
    }
  }

  // Composed checks per defined object.
  for (auto [id, count] : definitions) {
    ResolvedObject r;
    if (!resolve(id, r)) continue;
    const schema::TypeInfo* info = registry.find(r.type);

    if (!r.parent.is_null()) {
      if (not_loaded(r.parent)) {
        // In a tile that was not opened: neither missing nor checked for a cycle from here.
      } else if (!exists(r.parent)) {
        out.push_back(
            {describe_path(layers_[r.defining_layer].name(), id), "parent does not exist"});
      } else if (would_cycle(id, r.parent)) {
        out.push_back(
            {describe_path(layers_[r.defining_layer].name(), id), "parent chain forms a cycle"});
      }
    }

    if (info == nullptr || info->kind != schema::Kind::Struct) continue;  // already reported
    // Validate each layer's property values against the type, so the diagnostic names the layer.
    // A struct the buffer cannot hold, or one aligned past it, is built in a heap block with room
    // for its alignment and placed at it (roadmap F35): `new[]` promises only the default new
    // alignment, so the block's start is not enough for a type aligned past that. The alignment is
    // schemac's, never a file's, so it is asserted rather than validated.
    constexpr usize k_inline_align = 64;
    alignas(k_inline_align) std::byte storage[1024];
    std::unique_ptr<std::byte[]> heap;
    std::byte* object = storage;
    if (info->size > sizeof(storage) || info->align > k_inline_align) {
      ENGINE_ASSERT(info->align != 0 && (info->align & (info->align - 1)) == 0,
                    "a schema type's alignment is a power of two");
      usize space = usize{info->size} + usize{info->align};
      heap = std::make_unique<std::byte[]>(space);
      void* at = heap.get();
      object = static_cast<std::byte*>(std::align(info->align, info->size, at, space));
      ENGINE_ASSERT(object != nullptr, "a block of size plus alignment holds the type");
    }
    info->ops->construct(object);
    for (const Layer& layer : layers_) {
      const ObjectRecord* rec = layer.find(id);
      if (rec == nullptr) continue;
      for (auto [name, value] : rec->properties) {
        const schema::FieldInfo* field = info->find_field(name);
        if (field == nullptr) {
          out.push_back({describe_path(layer.name(), id, name),
                         "unknown property for type '" + std::string(r.type) + "'"});
          continue;
        }
        if ((field->flags & schema::FieldFlag::transient) != 0) {
          out.push_back({describe_path(layer.name(), id, name),
                         "property is transient and cannot be authored"});
          continue;
        }
        schema::ReadContext ctx;
        if (!schema::from_json(field->type, object + field->offset, value, ctx)) {
          for (const Diagnostic& d : ctx.diagnostics) {
            out.push_back(
                {describe_path(layer.name(), id, name) + (d.path.empty() ? "" : "." + d.path),
                 d.message});
          }
        }
      }
    }
    info->ops->destroy(object);
  }
  return out.size() == before;
}

// --- Transaction --------------------------------------------------------------------------------

Transaction::Transaction(Document& doc, Attribution attribution) : doc_(&doc) {
  if (attribution.timestamp_unix_ms == 0) attribution.timestamp_unix_ms = time::wall_unix_ms();
  patch_.attribution = std::move(attribution);
  // The const accessor. The mutable one marks the composed index for a rebuild, which turned every
  // transaction into an O(n) recomposition of the whole document on its first query and, with the
  // change feed, into a reset that sent every reader back to a full resynchronization.
  const Document& read = doc;
  patch_.layer = read.layer(read.edit_layer()).name();
}

Transaction::~Transaction() {
  if (!finished_) rollback();
}

bool Transaction::apply(const Command& command, bool strict) {
  ENGINE_ASSERT(!finished_, "Transaction::apply after commit or rollback");
  Command inverse;
  if (!doc_->apply(command, &inverse, &diagnostics_, strict)) return false;
  patch_.forward.push_back(command);
  patch_.inverse.push_back(std::move(inverse));
  return true;
}

bool Transaction::commit() {
  if (finished_) return false;
  finished_ = true;
  if (patch_.forward.empty()) return true;  // nothing to record
  doc_->commit(Patch(patch_));
  return true;
}

void Transaction::rollback() {
  if (finished_) return;
  finished_ = true;
  const u32 previous = doc_->edit_layer();
  const i32 idx = doc_->find_layer(patch_.layer);
  if (idx >= 0) doc_->set_edit_layer(static_cast<u32>(idx));
  for (u32 i = patch_.inverse.size(); i > 0; --i)
    doc_->apply(patch_.inverse[i - 1], nullptr, nullptr, false);
  doc_->set_edit_layer(previous);
  patch_.forward.clear();
  patch_.inverse.clear();
}

// --- diff ---------------------------------------------------------------------------------------

Vector<RecordDiff> diff_records(const Layer& from, const Layer& to) {
  Vector<RecordDiff> out;
  const auto& a = from.records();
  const auto& b = to.records();
  u32 i = 0, j = 0;
  while (i < a.size() || j < b.size()) {
    if (j >= b.size() || (i < a.size() && a.key_at(i) < b.key_at(j))) {
      RecordDiff d;
      d.id = a.key_at(i);
      d.removed = true;
      out.push_back(std::move(d));
      ++i;
      continue;
    }
    if (i >= a.size() || b.key_at(j) < a.key_at(i)) {
      RecordDiff d;
      d.id = b.key_at(j);
      d.added = true;
      out.push_back(std::move(d));
      ++j;
      continue;
    }
    const ObjectId id = a.key_at(i);
    const ObjectRecord& ra = a.value_at(i);
    const ObjectRecord& rb = b.value_at(j);
    ++i;
    ++j;
    if (ra == rb) continue;
    RecordDiff d;
    d.id = id;
    if (ra.type != rb.type) {
      d.type_changed = true;
      d.type = rb.type;
    }
    if (ra.parent != rb.parent) {
      d.parent_changed = true;
      d.parent = rb.parent;
    }
    if (ra.deleted != rb.deleted) {
      d.deleted_changed = true;
      d.deleted = rb.deleted;
    }
    // Properties in name order, walking the two sorted maps together.
    const auto& pa = ra.properties;
    const auto& pb = rb.properties;
    u32 x = 0, y = 0;
    while (x < pa.size() || y < pb.size()) {
      if (y >= pb.size() || (x < pa.size() && pa.key_at(x) < pb.key_at(y))) {
        PropertyChange p;
        p.name = pa.key_at(x);
        p.removed = true;
        d.properties.push_back(std::move(p));
        ++x;
        continue;
      }
      if (x >= pa.size() || pb.key_at(y) < pa.key_at(x)) {
        PropertyChange p;
        p.name = pb.key_at(y);
        p.value = pb.value_at(y);
        d.properties.push_back(std::move(p));
        ++y;
        continue;
      }
      if (!(pa.value_at(x) == pb.value_at(y))) {
        PropertyChange p;
        p.name = pb.key_at(y);
        p.value = pb.value_at(y);
        d.properties.push_back(std::move(p));
      }
      ++x;
      ++y;
    }
    out.push_back(std::move(d));
  }
  return out;
}

Vector<Command> diff_layers(const Layer& from, const Layer& to) {
  Vector<Command> out;
  for (const RecordDiff& d : diff_records(from, to)) {
    if (d.removed) {
      out.push_back(cmd_remove_record(d.id));
      continue;
    }
    // No command expresses a changed type or deletion flag, or a parent override that `to`
    // drops, so those (and an added record) restore the record whole.
    if (d.added || d.type_changed || d.deleted_changed ||
        (d.parent_changed && !d.parent.has_value())) {
      out.push_back(cmd_restore(d.id, *to.find(d.id)));
      continue;
    }
    if (d.parent_changed) out.push_back(cmd_set_parent(d.id, *d.parent));
    // Property changes in key order: removals first, then sets.
    for (const PropertyChange& p : d.properties) {
      if (p.removed) out.push_back(cmd_clear(d.id, p.name));
    }
    for (const PropertyChange& p : d.properties) {
      if (!p.removed) out.push_back(cmd_set(d.id, p.name, p.value));
    }
  }
  return out;
}

}  // namespace engine::doc
