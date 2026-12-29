// Document::footprint: what a document holds in memory, by owner (docs/subsystems/doc.md, "What a
// record costs in memory"). Exact container arithmetic — the block each container asked its
// allocator for is a function of its capacity and its elements' sizes — so the engine heap's lines
// sum to what `mem::total_stats` counts for the document, which tests/footprint_tests.cpp holds.

#include "stored_state.h"

#include <domain/doc/document.h>

#include <string>

namespace engine::doc {

namespace {

using Line = DocumentFootprint::Line;

constexpr u64 align_up(u64 value, u64 alignment) noexcept {
  return (value + alignment - 1) & ~(alignment - 1);
}

void add_block(Line& line, u64 capacity, u64 size, u64 element) {
  if (capacity == 0) return;
  line.bytes += capacity * element;
  line.slack += (capacity - size) * element;
  line.allocations += 1;
}

template <class T, class S, class A>
void add_vector(Line& line, const Vector<T, S, A>& v) {
  add_block(line, v.capacity(), v.size(), sizeof(T));
}

// One block: the keys, then the values at their own alignment (FlatMap and the hash tables' dense
// block alike).
template <class K, class V>
void add_keyed_block(Line& line, u64 capacity, u64 size) {
  if (capacity == 0) return;
  const u64 whole = align_up(capacity * sizeof(K), alignof(V)) + capacity * sizeof(V);
  const u64 used = align_up(size * sizeof(K), alignof(V)) + size * sizeof(V);
  line.bytes += whole;
  line.slack += whole - used;
  line.allocations += 1;
}

template <class K, class V, class C, class S, class A>
void add_flat_map(Line& line, const FlatMap<K, V, C, S, A>& m) {
  add_keyed_block<K, V>(line, m.capacity(), m.size());
}

// The dense block and the bucket array; the buckets past the ones a full table of this size would
// need count as slack.
void add_buckets(Line& line, u64 buckets, u64 size) {
  if (buckets == 0) return;
  constexpr u64 k_bucket = 8;  // containers::detail::HashBucket<u32>
  line.bytes += buckets * k_bucket;
  const u64 needed = (size * 5 + 3) / 4;
  line.slack += buckets > needed ? (buckets - needed) * k_bucket : 0;
  line.allocations += 1;
}

template <class K, class V, class H, class E, class S, class A>
void add_hash_map(Line& line, const HashMap<K, V, H, E, S, A>& m) {
  add_keyed_block<K, V>(line, m.capacity(), m.size());
  add_buckets(line, m.bucket_count(), m.size());
}

template <class K, class H, class E, class S, class A>
void add_hash_set(Line& line, const HashSet<K, H, E, S, A>& s) {
  add_block(line, s.capacity(), s.size(), sizeof(K));
  add_buckets(line, s.bucket_count(), s.size());
}

// A string's buffer when it is not the inline one.
void add_string(Line& line, const std::string& s) {
  static const std::string::size_type k_inline = std::string().capacity();
  if (s.capacity() <= k_inline) return;
  line.bytes += s.capacity() + 1;
  line.slack += s.capacity() - s.size();
  line.allocations += 1;
}

// What a value holds beyond its own 24 bytes; an object's keys go to `keys`. A string's block is
// its capacity, which is its length when a reader made it and up to half as much again when it is
// a copy (a `Vector`'s copy grows as it appends).
void add_value(Line& values, Line& keys, const JsonValue& v) {
  switch (v.kind()) {
    case JsonValue::Kind::String: add_block(values, v.capacity(), v.as_string().size(), 1); break;
    case JsonValue::Kind::Array:
      add_vector(values, v.as_array());
      for (const JsonValue& e : v.as_array())
        add_value(values, keys, e);
      break;
    case JsonValue::Kind::Object:
      add_flat_map(values, v.as_object());
      for (const auto [k, e] : v.as_object()) {
        add_string(keys, k);
        add_value(values, keys, e);
      }
      break;
    default: break;
  }
}

// A record's own heap: its property map, its values, its strings.
void add_record(Line& maps, Line& values, Line& types, Line& keys, const ObjectRecord& r) {
  add_string(types, r.type);
  add_flat_map(maps, r.properties);
  for (const auto [k, v] : r.properties) {
    add_string(keys, k);
    add_value(values, keys, v);
  }
}

void add_commands(Line& heap, Line& strings, const Vector<Command>& commands) {
  add_vector(heap, commands);
  for (const Command& c : commands) {
    add_string(strings, c.type);
    add_string(strings, c.name);
    add_value(heap, strings, c.value);
    if (c.record.has_value()) add_record(heap, heap, strings, strings, *c.record);
  }
}

}  // namespace

const char* DocumentFootprint::name(Owner owner) noexcept {
  switch (owner) {
    case Stack: return "stack";
    case Records: return "records";
    case PropertyMaps: return "property_maps";
    case PropertyValues: return "property_values";
    case Index: return "index";
    case Children: return "children";
    case Live: return "live";
    case Tiles: return "tiles";
    case Feed: return "feed";
    case Changes: return "changes";
    case Unloaded: return "unloaded";
    case Journal: return "journal";
    case Stored: return "stored";
    case TypeStrings: return "type_strings";
    case KeyStrings: return "key_strings";
    case JournalStrings: return "journal_strings";
    case StoredStrings: return "stored_strings";
    case StackStrings: return "stack_strings";
    default: return "";
  }
}

DocumentFootprint::Line DocumentFootprint::engine() const noexcept {
  Line sum;
  for (u32 i = 0; i < k_owner_count; ++i) {
    if (!engine_heap(static_cast<Owner>(i))) continue;
    sum.bytes += lines[i].bytes;
    sum.slack += lines[i].slack;
    sum.allocations += lines[i].allocations;
  }
  return sum;
}

DocumentFootprint::Line DocumentFootprint::other() const noexcept {
  Line sum;
  for (u32 i = 0; i < k_owner_count; ++i) {
    if (engine_heap(static_cast<Owner>(i))) continue;
    sum.bytes += lines[i].bytes;
    sum.slack += lines[i].slack;
    sum.allocations += lines[i].allocations;
  }
  return sum;
}

DocumentFootprint Document::footprint() const {
  using F = DocumentFootprint;
  F out;
  Line* l = out.lines;

  add_vector(l[F::Stack], layers_);
  add_vector(l[F::Stack], changes_);
  add_vector(l[F::Stack], unloaded_);
  add_vector(l[F::Stack], kept_names_);
  for (const KeptName& k : kept_names_) {
    add_string(l[F::StackStrings], k.layer);
    add_string(l[F::StackStrings], k.property);
  }

  for (const Layer& layer : layers_) {
    add_string(l[F::StackStrings], layer.name());
    add_string(l[F::StackStrings], layer.partition().property);
    add_flat_map(l[F::Records], layer.records());
    out.records += layer.size();
    for (const ObjectRecord& r : layer.records().values())
      add_record(l[F::PropertyMaps], l[F::PropertyValues], l[F::TypeStrings], l[F::KeyStrings], r);
  }

  out.ids = index_.size();
  add_hash_map(l[F::Index], index_);
  add_hash_map(l[F::Children], children_);
  for (const auto [parent, list] : children_)
    add_vector(l[F::Children], list);
  add_vector(l[F::Live], live_);
  add_vector(l[F::Live], live_pending_);
  add_hash_map(l[F::Tiles], tiles_);
  for (const auto [tile, list] : tiles_)
    add_vector(l[F::Tiles], list);
  add_vector(l[F::Tiles], untiled_);
  add_vector(l[F::Tiles], untiled_pending_);
  add_vector(l[F::Feed], feed_);

  for (const LayerChanges& c : changes_)
    add_hash_set(l[F::Changes], c.ids);
  for (const UnloadedTiles& u : unloaded_) {
    add_flat_map(l[F::Unloaded], u.tiles);
    for (const Vector<ObjectId>& ids : u.tiles.values())
      add_vector(l[F::Unloaded], ids);
    add_hash_map(l[F::Unloaded], u.ids);
  }

  add_vector(l[F::Journal], journal_);
  for (const Patch& p : journal_) {
    add_string(l[F::JournalStrings], p.attribution.actor);
    add_string(l[F::JournalStrings], p.attribution.role);
    add_string(l[F::JournalStrings], p.attribution.task);
    add_string(l[F::JournalStrings], p.attribution.rationale);
    add_string(l[F::JournalStrings], p.layer);
    add_commands(l[F::Journal], l[F::JournalStrings], p.forward);
    add_commands(l[F::Journal], l[F::JournalStrings], p.inverse);
  }

  if (stored_ != nullptr) {
    const StoredState& s = *stored_;
    l[F::StoredStrings].bytes += sizeof(StoredState);
    l[F::StoredStrings].allocations += 1;
    add_string(l[F::StoredStrings], s.root);
    add_hash_map(l[F::Stored], s.files);
    for (const auto [path, file] : s.files)
      add_string(l[F::StoredStrings], path);
    add_hash_map(l[F::Stored], s.layers);
    for (const auto [name, layer] : s.layers) {
      add_string(l[F::StoredStrings], name);
      add_string(l[F::StoredStrings], layer.index.name);
      add_string(l[F::StoredStrings], layer.index.partition.property);
      add_vector(l[F::Stored], layer.index.tiles);
      for (const TileRef& t : layer.index.tiles) {
        add_string(l[F::StoredStrings], t.file);
        add_vector(l[F::Stored], t.objects);
      }
      add_vector(l[F::Stored], layer.index.untiled);
    }
    add_vector(l[F::Stored], s.journal_ends);
  }
  return out;
}

}  // namespace engine::doc
