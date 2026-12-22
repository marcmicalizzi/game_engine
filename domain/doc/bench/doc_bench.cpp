// What the composed index buys (docs/subsystems/doc.md, docs/plan/03-data-model.md §3.2).
//
// The ".linear" benchmarks are the composition this module used to do: walk every layer for
// every question, and answer objects() and children() by resolving every id. They live here and
// in the tests, never in the API, so the comparison stays honest and the API has one way to ask.
//
// What the numbers say (docs/subsystems/doc.md): objects() and children() were quadratic and are
// not any more; resolve() and property() are a wash over a shallow stack, because a hash lookup
// into a large map costs about what the two FlatMap searches it replaces cost. Keep both halves
// in the table rather than reporting only the wins.
//
// The "doc.store.*" benchmarks at the end are what a commit costs on disk: a transaction, its
// journal line and the save, on two declared document shapes, with the files and bytes each save
// wrote as the items and bytes columns. The "doc.fs.*" ones are the file operations a save is
// made of, one at a time and at four sizes, which is how to tell whether this file system charges
// by the operation or by the byte.
#include <core/ids/id128.h>
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <core/schema/json_text.h>
#include <domain/doc/document.h>
#include <domain/doc/document_store.h>
#include <domain/doc/partition.h>
#include <foundation/bench/bench.h>
#include <foundation/io/vfs.h>

#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <bench_peak.h>
#include <cstdio>
#include <filesystem>
#include <schemas/provenance.h>
#include <string>

#if ENGINE_PLATFORM_WINDOWS
#include <share.h>  // _SH_DENYNO, for the stdio row
#endif
#if defined(__GLIBC__)
#include <malloc.h>  // mallinfo2, for the memory row
#endif

using namespace engine;
using namespace engine::doc;

namespace {

const char* const k_type = "engine.content.AssetProvenance";
constexpr u32 k_fanout = 8;     // children per parent
constexpr u32 k_probes = 1024;  // ids or parents visited per timed iteration

ObjectId id_of(u32 n) { return Id128::from_parts(1, n + 1); }

// A document of `count` objects in a two-layer stack: a base layer holding the tree, and a
// feature layer overriding one property of every fourth object, which is what makes composition
// more than a single lookup.
Document make_document(u32 count) {
  Document d;
  Layer base("base", LayerRole::Base);
  Layer feature("feature", LayerRole::Feature);
  for (u32 i = 0; i < count; ++i) {
    ObjectRecord r;
    r.id = id_of(i);
    r.type = k_type;
    r.parent = i < k_fanout ? ObjectId{} : id_of(i / k_fanout);
    r.properties.insert_or_assign("generator", JsonValue("base-gen"));
    r.properties.insert_or_assign(
        "position",
        JsonValue(JsonValue::Array{JsonValue(static_cast<f64>(i % 997) * 3.5), JsonValue(0.0),
                                   JsonValue(static_cast<f64>(i / 997) * 3.5)}));
    base.set(std::move(r));
    if (i % 4 != 0) continue;
    ObjectRecord o;
    o.id = id_of(i);
    o.properties.insert_or_assign("license", JsonValue("MIT"));
    feature.set(std::move(o));
  }
  d.add_layer(std::move(base));
  d.add_layer(std::move(feature));
  d.rebuild_index();
  return d;
}

// ---- the linear composition, kept out of the API ---------------------------------------------

bool linear_resolve(const Document& d, ObjectId id, ResolvedObject& out) {
  out = ResolvedObject{};
  out.id = id;
  bool defined = false;
  u32 defining = 0;
  for (u32 i = 0; i < d.layer_count(); ++i) {
    const ObjectRecord* r = d.layer(i).find(id);
    if (r != nullptr && !r->type.empty()) {
      defined = true;
      defining = i;
      out.type = r->type;
    }
  }
  if (!defined) return false;
  out.defining_layer = defining;
  for (u32 i = 0; i < d.layer_count(); ++i) {
    const ObjectRecord* r = d.layer(i).find(id);
    if (r == nullptr) continue;
    if (r->parent.has_value()) out.parent = *r->parent;
    if (r->deleted && i >= defining) out.deleted = true;
    for (auto [name, value] : r->properties)
      out.properties.insert_or_assign(std::string_view(name), &value);
  }
  return true;
}

const JsonValue* linear_property(const Document& d, ObjectId id, std::string_view name) {
  const JsonValue* found = nullptr;
  bool defined = false;
  for (u32 i = 0; i < d.layer_count(); ++i) {
    const ObjectRecord* r = d.layer(i).find(id);
    if (r == nullptr) continue;
    if (!r->type.empty()) defined = true;
    if (const JsonValue* v = r->properties.find_value(name)) found = v;
  }
  return defined ? found : nullptr;
}

Vector<ObjectId> linear_objects(const Document& d) {
  Vector<ObjectId> ids;
  for (u32 i = 0; i < d.layer_count(); ++i) {
    for (auto [id, record] : d.layer(i).records()) {
      if (!record.type.empty()) ids.push_back(id);
    }
  }
  std::sort(ids.begin(), ids.end());
  Vector<ObjectId> out;
  out.reserve(ids.size());
  for (u32 i = 0; i < ids.size(); ++i) {
    if (i > 0 && ids[i] == ids[i - 1]) continue;
    ResolvedObject r;
    if (linear_resolve(d, ids[i], r) && !r.deleted) out.push_back(ids[i]);
  }
  return out;
}

Vector<ObjectId> linear_children(const Document& d, ObjectId parent) {
  Vector<ObjectId> out;
  for (const ObjectId id : linear_objects(d)) {
    ResolvedObject r;
    if (linear_resolve(d, id, r) && r.parent == parent) out.push_back(id);
  }
  return out;
}

}  // namespace

// ---- resolve ---------------------------------------------------------------------------------

ENGINE_BENCH_ARGS(resolve_index, "doc.resolve.index", 1000, 100000) {
  const u32 count = static_cast<u32>(state.arg());
  const Document d = make_document(count);
  while (state.keep_running()) {
    u64 sum = 0;
    for (u32 i = 0; i < k_probes; ++i) {
      ResolvedObject r;
      if (d.resolve(id_of((i * 7919) % count), r)) sum += r.properties.size();
    }
    bench::keep(sum);
  }
  state.set_items(k_probes);
}

ENGINE_BENCH_ARGS(resolve_linear, "doc.resolve.linear", 1000, 100000) {
  const u32 count = static_cast<u32>(state.arg());
  const Document d = make_document(count);
  while (state.keep_running()) {
    u64 sum = 0;
    for (u32 i = 0; i < k_probes; ++i) {
      ResolvedObject r;
      if (linear_resolve(d, id_of((i * 7919) % count), r)) sum += r.properties.size();
    }
    bench::keep(sum);
  }
  state.set_items(k_probes);
}

// ---- one composed property -------------------------------------------------------------------
//
// resolve() composes a whole property map and allocates for it, which hides what the index does;
// property() is the same lookup without that, so this is where the layer walk shows up.

ENGINE_BENCH_ARGS(property_index, "doc.property.index", 1000, 100000) {
  const u32 count = static_cast<u32>(state.arg());
  const Document d = make_document(count);
  while (state.keep_running()) {
    u64 found = 0;
    for (u32 i = 0; i < k_probes; ++i)
      found += d.property(id_of((i * 7919) % count), "generator") != nullptr ? 1 : 0;
    bench::keep(found);
  }
  state.set_items(k_probes);
}

ENGINE_BENCH_ARGS(property_linear, "doc.property.linear", 1000, 100000) {
  const u32 count = static_cast<u32>(state.arg());
  const Document d = make_document(count);
  while (state.keep_running()) {
    u64 found = 0;
    for (u32 i = 0; i < k_probes; ++i)
      found += linear_property(d, id_of((i * 7919) % count), "generator") != nullptr ? 1 : 0;
    bench::keep(found);
  }
  state.set_items(k_probes);
}

// ---- objects ---------------------------------------------------------------------------------

ENGINE_BENCH_ARGS(objects_index, "doc.objects.index", 1000, 100000) {
  const u32 count = static_cast<u32>(state.arg());
  const Document d = make_document(count);
  while (state.keep_running())
    bench::keep(d.objects().size());
  state.set_items(count);
}

ENGINE_BENCH_ARGS(objects_linear, "doc.objects.linear", 1000, 100000) {
  const u32 count = static_cast<u32>(state.arg());
  const Document d = make_document(count);
  while (state.keep_running())
    bench::keep(linear_objects(d).size());
  state.set_items(count);
}

// ---- children --------------------------------------------------------------------------------

ENGINE_BENCH_ARGS(children_index, "doc.children.index", 1000, 100000) {
  const u32 count = static_cast<u32>(state.arg());
  const Document d = make_document(count);
  while (state.keep_running()) {
    u64 sum = 0;
    for (u32 i = 0; i < k_probes; ++i)
      sum += d.children(id_of((i * 7919) % count)).size();
    bench::keep(sum);
  }
  state.set_items(k_probes);
}

// One parent per iteration: the linear form walks the whole document for each one, so asking it
// for a thousand parents at 100k records takes minutes.
ENGINE_BENCH_ARGS(children_linear, "doc.children.linear", 1000, 100000) {
  const u32 count = static_cast<u32>(state.arg());
  const Document d = make_document(count);
  u32 probe = 0;
  while (state.keep_running()) {
    bench::keep(linear_children(d, id_of((probe++ * 7919) % count)).size());
  }
  state.set_items(1);
}

// ---- what maintaining the index costs ----------------------------------------------------------

// Setting a property on a record the edit layer already has: the precondition check, the value
// assignment, and the index maintenance, without the cost of growing the layer's FlatMap, which
// belongs to the container and would swamp the rest.
ENGINE_BENCH_ARGS(apply_set_property, "doc.apply.set_property", 1000, 100000) {
  const u32 count = static_cast<u32>(state.arg());
  Document d = make_document(count);
  d.set_edit_layer(1);
  u32 n = 0;
  for (u32 i = 0; i < k_probes; ++i)  // setup: every probed record exists in the edit layer
    d.apply(cmd_set(id_of((i * 7919) % count), "prompt_hash", JsonValue(u64{0})), nullptr, nullptr);
  while (state.keep_running()) {
    for (u32 i = 0; i < k_probes; ++i) {
      const ObjectId id = id_of((i * 7919) % count);
      d.apply(cmd_set(id, "prompt_hash", JsonValue(static_cast<u64>(n++))), nullptr, nullptr);
    }
  }
  state.set_items(k_probes);
}

// Moving a record of a partitioned layer, in the layer that defines it, to another of sixteen
// tiles: what a write-back of a resident's anchor costs the document, the tile index's move from
// one tile's list to another's included.
ENGINE_BENCH_ARGS(apply_move, "doc.apply.move", 1000, 100000) {
  const u32 count = static_cast<u32>(state.arg());
  Document d = make_document(count);
  LayerPartition partition;
  partition.property = "position";
  partition.tile_size = 64;
  d.set_layer_partition(0, partition);
  d.set_edit_layer(0);
  u32 n = 0;
  while (state.keep_running()) {
    for (u32 i = 0; i < k_probes; ++i) {
      const ObjectId id = id_of((i * 7919) % count);
      const f64 x = static_cast<f64>((n++ % 16) * 64 + 5);
      d.apply(cmd_set(id, "position",
                      JsonValue(JsonValue::Array{JsonValue(x), JsonValue(0.0), JsonValue(5.0)})),
              nullptr, nullptr);
    }
  }
  state.set_items(k_probes);
}

// ---- partitioning ------------------------------------------------------------------------------

ENGINE_BENCH_ARGS(build_index_tiles, "doc.partition.build_index", 1000, 100000) {
  const u32 count = static_cast<u32>(state.arg());
  Document d = make_document(count);
  LayerPartition partition;
  partition.property = "position";
  partition.tile_size = 64;
  d.set_layer_partition(0, partition);
  const Document& document = d;
  while (state.keep_running())
    bench::keep(build_layer_index(document.layer(0)).tiles.size());
  state.set_items(count);
}

// ---- the store: what a commit costs on disk ----------------------------------------------------
//
// Two document shapes, each built once per measurement in a scratch directory of its own:
//
//   store      eight layers and 10^4 records: `world`, partitioned into 8 x 8 tiles of 64 m and
//              holding 8,000 placements, and seven single-file feature layers of 286 overrides.
//   e12        E12's document (docs/experiments/e12-proposal-layers-and-leases.md): an empty
//              `base`, `world` tiled 10 m a side with six props in each of its 8 x 8 tiles, and
//              one proposal layer per agent over it — the argument — stored in world's form and
//              holding the ten overrides an agent has made in its block.
//
// A commit is what `Session::commit_commands` does for one `doc.apply`: a transaction of one
// SetProperty on the named layer, the journal line, the manifest's undo position, and the save.
// The items column is the files the commit wrote (the journal line counts as one) and the bytes
// column what they held, both averaged over the iterations.

namespace {

constexpr u32 k_grid = 8;  // tiles a side, in both shapes

struct StoreShape {
  f64 tile = 64.0;
  u32 world_records = 8000;
  u32 plain_layers = 7;      // single-file feature layers
  u32 plain_records = 286;   // overrides in each
  u32 proposals = 0;         // partitioned proposal layers over world
  u32 proposal_records = 0;  // overrides in each
};

// A tenth of the records under CTest's smoke run, which asks whether the rows run, not what they
// cost: building and saving 10^4 records five times is seconds in a debug build.
StoreShape declared_shape() {
  StoreShape s;
  if (bench::smoke_mode()) {
    s.world_records /= 10;
    s.plain_records /= 10;
  }
  return s;
}

StoreShape e12_shape(u32 agents) {
  StoreShape s;
  s.tile = 10.0;
  s.world_records = k_grid * k_grid * 6;
  s.plain_layers = 0;
  s.plain_records = 0;
  s.proposals = agents;
  s.proposal_records = 10;
  return s;
}

ObjectId store_id(u32 n) { return Id128::from_parts(7, n + 1); }

// A record of `world`, placed in tile n % 64 so consecutive ids spread over the grid.
ObjectRecord placement(u32 n, f64 tile) {
  const u32 t = n % (k_grid * k_grid);
  const f64 inside = static_cast<f64>((n / (k_grid * k_grid)) % 97) / 97.0 * (tile * 0.9);
  const f64 x = static_cast<f64>(t % k_grid) * tile + inside + tile * 0.05;
  const f64 z = static_cast<f64>(t / k_grid) * tile + inside + tile * 0.05;
  ObjectRecord r;
  r.id = store_id(n);
  r.type = k_type;
  r.parent = ObjectId{};
  r.properties.insert_or_assign("generator", JsonValue("prop-" + std::to_string(n)));
  r.properties.insert_or_assign(
      "position", JsonValue(JsonValue::Array{JsonValue(x), JsonValue(0.0), JsonValue(z)}));
  return r;
}

ObjectRecord override_of(u32 n, std::string_view value) {
  ObjectRecord r;
  r.id = store_id(n);
  r.properties.insert_or_assign("license", JsonValue(std::string(value)));
  return r;
}

// Builds the shape in memory and saves it whole, as a fresh document would be, so the measured
// commits start from a directory the store wrote itself.
struct StoreFixture {
  engine::test::TempDir tmp{"engine_doc_store_bench"};
  io::Vfs vfs;
  std::string dir = "docs://world";
  Document doc;
  DocumentManifest manifest;
  u32 world = 0;
  u32 first_plain = 0;
  u32 first_proposal = 0;
  StoreShape shape;

  explicit StoreFixture(const StoreShape& s) : shape(s) {
    (void)vfs.mount("docs", tmp.path(), /*writable=*/true);
    std::string error;
    ENGINE_VERIFY(DocumentStore::create(vfs, dir, "Bench", doc, manifest, &error),
                  "doc store bench: create failed");
    LayerPartition partition;
    partition.property = "position";
    partition.tile_size = s.tile;

    Layer world_layer("world", LayerRole::Feature);
    for (u32 i = 0; i < s.world_records; ++i)
      world_layer.set(placement(i, s.tile));
    world = doc.add_layer(std::move(world_layer));
    doc.set_layer_partition(world, partition);

    first_plain = doc.layer_count();
    for (u32 l = 0; l < s.plain_layers; ++l) {
      Layer layer("feature" + std::to_string(l), LayerRole::Feature);
      for (u32 k = 0; k < s.plain_records; ++k)
        layer.set(override_of((l * s.plain_records + k) * 3 % s.world_records, "MIT"));
      doc.add_layer(std::move(layer));
    }
    first_proposal = doc.layer_count();
    for (u32 p = 0; p < s.proposals; ++p) {
      Layer layer("proposal" + std::to_string(p), LayerRole::Proposal);
      // Ten overrides of props in the agent's own tile (p % 64). Half of them moved the prop, so
      // carry a position and are filed in a tile of the proposal's own; the other half set only
      // a property and are filed in its untiled.json.
      for (u32 k = 0; k < s.proposal_records; ++k) {
        const u32 n = (p + k * k_grid * k_grid) % s.world_records;
        ObjectRecord r = override_of(n, "draft");
        if (k % 2 == 0) {
          r.properties.insert_or_assign("position",
                                        *placement(n, s.tile).properties.find_value("position"));
        }
        layer.set(std::move(r));
      }
      const u32 index = doc.add_layer(std::move(layer));
      doc.set_layer_partition(index, partition);
    }
    doc.set_edit_layer(world);
    ENGINE_VERIFY(DocumentStore::save(vfs, dir, doc, manifest, &error),
                  "doc store bench: first save failed");
  }

  // One doc.apply: a SetProperty on `layer`'s record for `id`, journaled and saved. Adds the files
  // and bytes the commit wrote.
  void commit(u32 layer, ObjectId id, const char* property, u64 value, u64& files, u64& bytes) {
    doc.set_edit_layer(layer);
    Attribution who;
    who.actor = "bench";
    who.role = "bench";
    who.timestamp_unix_ms = 1;
    {
      Transaction tx = doc.begin(who);
      tx.apply(cmd_set(id, property, JsonValue(value)), /*strict=*/false);
      tx.commit();
    }
    std::string error;
    ENGINE_VERIFY(DocumentStore::append_journal(vfs, dir, doc, &error),
                  "doc store bench: journal append failed");
    manifest.undo_position = doc.journal().size();
    SaveReport report;
    ENGINE_VERIFY(DocumentStore::save(vfs, dir, doc, manifest, &error, &report),
                  "doc store bench: save failed");
    const std::string line =
        write_json(schema::to_json(doc.journal().back()), JsonWriteOptions{.pretty = false});
    files += report.files_written + 1u;
    bytes += report.bytes_written + line.size() + 1u;
  }
};

void report_io(bench::State& state, u64 files, u64 bytes, u64 count) {
  if (count == 0) return;
  state.set_items((files + count / 2) / count);
  state.set_bytes((bytes + count / 2) / count);
}

}  // namespace

// A commit to one record of the partitioned `world` layer: the edit that touches one tile.
ENGINE_BENCH(store_commit_tile, "doc.store.commit.tile") {
  StoreFixture f(declared_shape());
  u64 files = 0, bytes = 0, commits = 0;
  while (state.keep_running()) {
    const u32 n = static_cast<u32>((commits * 7919) % f.shape.world_records);
    f.commit(f.world, store_id(n), "generator", commits, files, bytes);
    ++commits;
  }
  report_io(state, files, bytes, commits);
}

// A commit to one record of a single-file feature layer: the edit that rewrites a whole layer file.
ENGINE_BENCH(store_commit_plain, "doc.store.commit.plain") {
  StoreFixture f(declared_shape());
  u64 files = 0, bytes = 0, commits = 0;
  while (state.keep_running()) {
    const u32 k = static_cast<u32>(commits % f.shape.plain_records);
    f.commit(f.first_plain, store_id(k * 3 % f.shape.world_records), "license", commits, files,
             bytes);
    ++commits;
  }
  report_io(state, files, bytes, commits);
}

// A save with nothing to save: what `doc.save` costs, and the floor under every commit.
ENGINE_BENCH(store_save_unchanged, "doc.store.save.unchanged") {
  StoreFixture f(declared_shape());
  u64 files = 0, bytes = 0, saves = 0;
  std::string error;
  while (state.keep_running()) {
    SaveReport report;
    ENGINE_VERIFY(DocumentStore::save(f.vfs, f.dir, f.doc, f.manifest, &error, &report),
                  "doc store bench: save failed");
    files += report.files_written;
    bytes += report.bytes_written;
    ++saves;
  }
  report_io(state, files, bytes, saves);
}

// E12's edit: one agent's commit to its own proposal layer, with 4 or 16 agents keeping one each.
ENGINE_BENCH_ARGS(store_commit_e12, "doc.store.commit.e12", 4, 16) {
  const u32 agents = static_cast<u32>(state.arg());
  StoreFixture f(e12_shape(agents));
  u64 files = 0, bytes = 0, commits = 0;
  while (state.keep_running()) {
    const u32 p = static_cast<u32>(commits % agents);
    const u32 k = static_cast<u32>((commits / agents) % f.shape.proposal_records);
    const u32 n = (p + k * k_grid * k_grid) % f.shape.world_records;
    f.commit(f.first_proposal + p, store_id(n), "license", commits, files, bytes);
    ++commits;
  }
  report_io(state, files, bytes, commits);
}

// ---- what a save costs after a small transaction (roadmap D42) ---------------------------------
//
// One partitioned layer of 10^5 records over 64 x 64 tiles (4,096, about 24 records each), saved
// whole once; then each iteration commits a transaction outside the timing and times the save
// alone. The transactions: one record's property; sixteen records of one tile; sixteen records in
// sixteen tiles; one record moved to the next tile and back on the next iteration. The items column
// is the files the save serialised (written or found already there) and the bytes column their
// text, `SaveReport::files_serialized`/`bytes_serialized`: the work a save does to learn what to
// write. Under CTest's smoke run the layer is 8 x 8 tiles of 16 records.

namespace {

struct LargeShape {
  u32 grid = 64;  // tiles a side
  u32 records = 100'000;
};

LargeShape large_shape() {
  LargeShape s;
  if (bench::smoke_mode()) {
    s.grid = 8;
    s.records = 1024;
  }
  return s;
}

constexpr f64 k_large_tile = 16.0;

// Record n's position: in tile n % (grid * grid), so consecutive ids spread over the grid, and
// `shift` tiles along x from there.
JsonValue large_position(u32 n, const LargeShape& s, u32 shift) {
  const u32 tiles = s.grid * s.grid;
  const u32 t = n % tiles;
  const f64 inside = static_cast<f64>((n / tiles) % 89) / 89.0 * (k_large_tile * 0.9);
  const f64 x = static_cast<f64>(t % s.grid + shift) * k_large_tile + inside + 0.5;
  const f64 z = static_cast<f64>(t / s.grid) * k_large_tile + inside + 0.5;
  return JsonValue(JsonValue::Array{JsonValue(x), JsonValue(0.0), JsonValue(z)});
}

struct LargeFixture {
  engine::test::TempDir tmp{"engine_doc_save_bench"};
  io::Vfs vfs;
  std::string dir = "docs://world";
  Document doc;
  DocumentManifest manifest;
  LargeShape shape;
  u32 world = 0;
  u64 revision = 0;

  LargeFixture() : shape(large_shape()) {
    (void)vfs.mount("docs", tmp.path(), /*writable=*/true);
    std::string error;
    ENGINE_VERIFY(DocumentStore::create(vfs, dir, "Bench", doc, manifest, &error),
                  "doc save bench: create failed");
    Layer layer("world", LayerRole::Feature);
    for (u32 n = 0; n < shape.records; ++n) {
      ObjectRecord r;
      r.id = store_id(n);
      r.type = k_type;
      r.parent = ObjectId{};
      r.properties.insert_or_assign("generator", JsonValue("prop-" + std::to_string(n)));
      r.properties.insert_or_assign("position", large_position(n, shape, 0));
      layer.set(std::move(r));
    }
    world = doc.add_layer(std::move(layer));
    LayerPartition partition;
    partition.property = "position";
    partition.tile_size = k_large_tile;
    doc.set_layer_partition(world, partition);
    doc.set_edit_layer(world);
    ENGINE_VERIFY(DocumentStore::save(vfs, dir, doc, manifest, &error),
                  "doc save bench: first save failed");
  }

  u32 tiles() const noexcept { return shape.grid * shape.grid; }

  // Commits one transaction of `commands`, untimed.
  void commit(const Vector<Command>& commands) {
    Attribution who;
    who.actor = "bench";
    who.role = "bench";
    who.timestamp_unix_ms = 1;
    Transaction tx = doc.begin(who);
    for (const Command& c : commands)
      tx.apply(c, /*strict=*/false);
    tx.commit();
  }

  // Times one save; adds what it serialised.
  void save(bench::State& state, u64& files, u64& bytes) {
    std::string error;
    SaveReport report;
    state.resume_timing();
    ENGINE_VERIFY(DocumentStore::save(vfs, dir, doc, manifest, &error, &report),
                  "doc save bench: save failed");
    state.pause_timing();
    files += report.files_serialized;
    bytes += report.bytes_serialized;
  }
};

// The commands of one iteration of `kind`: 0 one record, 1 sixteen in one tile, 2 sixteen in
// sixteen tiles, 3 one record moved a tile along x (and back the next time).
Vector<Command> large_commands(const LargeFixture& f, u32 kind, u64 i) {
  Vector<Command> out;
  const u32 tiles = f.tiles();
  const u32 per_tile = f.shape.records / tiles;
  const u32 t = static_cast<u32>((i * 1031) % tiles);
  const JsonValue value(static_cast<u64>(i));
  switch (kind) {
    case 0:
      out.push_back(
          cmd_set(store_id(static_cast<u32>((i * 7919) % f.shape.records)), "generator", value));
      break;
    case 1:
      for (u32 k = 0; k < 16; ++k)
        out.push_back(cmd_set(store_id(t + (k % per_tile) * tiles), "generator", value));
      break;
    case 2:
      for (u32 k = 0; k < 16; ++k)
        out.push_back(cmd_set(store_id((t + k * 67) % tiles), "generator", value));
      break;
    default: {
      // A record in the grid's first column, moved to the second and back: never off the grid.
      const u32 n = ((i / 2) % f.shape.grid) * f.shape.grid;
      out.push_back(cmd_set(store_id(n), "position",
                            large_position(n, f.shape, static_cast<u32>(i % 2 == 0 ? 1 : 0))));
      break;
    }
  }
  return out;
}

void run_large(bench::State& state, u32 kind) {
  LargeFixture f;
  u64 files = 0, bytes = 0, saves = 0;
  while (state.keep_running()) {
    state.pause_timing();
    const Vector<Command> commands = large_commands(f, kind, saves);
    f.commit(commands);
    f.save(state, files, bytes);
    state.resume_timing();
    ++saves;
  }
  report_io(state, files, bytes, saves);
}

}  // namespace

ENGINE_BENCH(save_one, "doc.store.save.one") { run_large(state, 0); }
ENGINE_BENCH(save_tile16, "doc.store.save.tile16") { run_large(state, 1); }
ENGINE_BENCH(save_tiles16, "doc.store.save.tiles16") { run_large(state, 2); }
ENGINE_BENCH(save_move, "doc.store.save.move") { run_large(state, 3); }

// ---- the file operations a save is made of -----------------------------------------------------
//
// One operation per iteration on a native path in a scratch directory, at 64 B, 4 KiB, 64 KiB and
// 1 MiB. A cost that barely moves from 64 B to 64 KiB is charged per operation; one that grows
// with the size is charged per byte.

namespace {

std::string payload(i64 size) { return std::string(static_cast<usize>(size), 'x'); }

}  // namespace

// What `Vfs::write` does: a sibling temporary file, written and closed, renamed over the target.
ENGINE_BENCH_ARGS(fs_write_atomic, "doc.fs.write_atomic", 64, 4096, 65536, 1048576) {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  const std::string path = tmp.file("file.json");
  const std::string data = payload(state.arg());
  (void)io::write_file(path, data);
  while (state.keep_running())
    bench::keep(io::write_file_atomic(path, data));
  state.set_items(1);
  state.set_bytes(data.size());
}

// What a save does, `io::overwrite_file`: the file opened for writing alone and without truncating
// it, written from the start, cut to the new length, closed — here at the length it already has.
ENGINE_BENCH_ARGS(fs_overwrite, "doc.fs.overwrite", 64, 4096, 65536, 1048576) {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  const std::string path = tmp.file("file.json");
  const std::string data = payload(state.arg());
  (void)io::write_file(path, data);
  while (state.keep_running())
    bench::keep(io::overwrite_file(path, data, data.size()));
  state.set_items(1);
  state.set_bytes(data.size());
}

// A save's file changes length with nearly every edit — a digit more, a name shorter. The same
// write as `doc.fs.overwrite`, a byte shorter and a byte longer by turns, told nothing of the old
// length so that it cuts or grows the file in place.
ENGINE_BENCH_ARGS(fs_overwrite_resize, "doc.fs.overwrite_resize", 4096, 16384, 65536) {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  const std::string path = tmp.file("file.json");
  const std::string data = payload(state.arg());
  (void)io::write_file(path, data);
  u64 n = 0;
  while (state.keep_running())
    bench::keep(
        io::overwrite_file(path, std::string_view(data).substr(0, data.size() - (n++ % 2))));
  state.set_items(1);
  state.set_bytes(data.size());
}

// The file removed and made again, which a save's log makes as safe as a write over it; what
// `io::overwrite_file` does from 8 KiB when it is told the old length and the length changes.
ENGINE_BENCH_ARGS(fs_recreate, "doc.fs.recreate", 4096, 16384, 65536) {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  const std::string path = tmp.file("file.json");
  const std::string data = payload(state.arg());
  (void)io::write_file(path, data);
  u64 n = 0;
  while (state.keep_running()) {
    bench::keep(io::remove_file(path));
    bench::keep(
        io::overwrite_file(path, std::string_view(data).substr(0, data.size() - (n++ % 2))));
  }
  state.set_items(1);
  state.set_bytes(data.size());
}

// The same through stdio's "r+b": opened for reading as well as writing, which is what the store
// first did and what cost 12 ms a write at 64 KiB and above on Windows (docs/subsystems/doc.md).
ENGINE_BENCH_ARGS(fs_overwrite_rw, "doc.fs.overwrite_rw", 64, 4096, 65536, 1048576) {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  const std::string path = tmp.file("file.json");
  const std::string data = payload(state.arg());
  (void)io::write_file(path, data);
  while (state.keep_running()) {
#if ENGINE_PLATFORM_WINDOWS
    std::FILE* f = _wfsopen(std::filesystem::path(path).c_str(), L"r+b", _SH_DENYNO);
#else
    std::FILE* f = std::fopen(path.c_str(), "r+b");
#endif
    if (f == nullptr) continue;
    bench::keep(std::fwrite(data.data(), 1, data.size(), f));
    bench::keep(std::fclose(f));
  }
  state.set_items(1);
  state.set_bytes(data.size());
}

// The same bytes written over the file after truncating it: opened with "wb", written, closed.
ENGINE_BENCH_ARGS(fs_write_direct, "doc.fs.write_direct", 64, 4096, 65536, 1048576) {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  const std::string path = tmp.file("file.json");
  const std::string data = payload(state.arg());
  while (state.keep_running())
    bench::keep(io::write_file(path, data));
  state.set_items(1);
  state.set_bytes(data.size());
}

// A rename over an existing file, alone: the second half of an atomic write.
ENGINE_BENCH(fs_rename, "doc.fs.rename") {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  const std::string a = tmp.file("a.json");
  const std::string b = tmp.file("b.json");
  (void)io::write_file(a, "{}");
  (void)io::write_file(b, "{}");
  u64 n = 0;
  while (state.keep_running()) {
    // Back and forth, recreating the one that moved, outside the timing.
    bench::keep(io::rename_path(a, b));
    state.pause_timing();
    (void)io::write_file(a, "{}");
    state.resume_timing();
    ++n;
  }
  bench::keep(n);
  state.set_items(1);
}

// What the journal does: one line appended to a file that is opened and closed around it.
ENGINE_BENCH_ARGS(fs_append, "doc.fs.append", 64, 4096) {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  const std::string path = tmp.file("journal.jsonl");
  const std::string data = payload(state.arg());
  u64 appended = 0;
  while (state.keep_running()) {
    bench::keep(io::append_file(path, data));
    // A journal of a hundred thousand lines is not what is being measured; start it again.
    if (++appended % 4096 == 0) {
      state.pause_timing();
      (void)io::remove_file(path);
      state.resume_timing();
    }
  }
  state.set_items(1);
  state.set_bytes(data.size());
}

ENGINE_BENCH_ARGS(fs_read, "doc.fs.read", 64, 4096, 65536, 1048576) {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  const std::string path = tmp.file("file.json");
  (void)io::write_file(path, payload(state.arg()));
  std::string out;
  while (state.keep_running()) {
    bench::keep(io::read_file(path, out));
    bench::keep(out.size());
  }
  state.set_items(1);
  state.set_bytes(static_cast<u64>(state.arg()));
}

// The questions a save asks without writing: does a file exist, what is in a directory of 64
// files, and does a directory exist — `io::make_directories` on one that is, which `Vfs::write`
// and `Vfs::append` call for every parent: 4.3 ms before it looked first, 0.07 ms after.
ENGINE_BENCH(fs_exists, "doc.fs.exists") {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  const std::string path = tmp.file("file.json");
  (void)io::write_file(path, "{}");
  while (state.keep_running())
    bench::keep(io::exists(path));
  state.set_items(1);
}

ENGINE_BENCH(fs_list, "doc.fs.list") {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  for (u32 i = 0; i < 64; ++i)
    (void)io::write_file(tmp.file(std::to_string(i) + "_0.json"), "{}");
  Vector<io::DirEntry> entries;
  while (state.keep_running()) {
    bench::keep(io::list_directory(tmp.path(), entries));
    bench::keep(entries.size());
  }
  state.set_items(1);
}

ENGINE_BENCH(fs_make_directories, "doc.fs.make_directories") {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  const std::string path = tmp.file("layers/world/tiles");
  (void)io::make_directories(path);
  while (state.keep_running())
    bench::keep(io::make_directories(path));
  state.set_items(1);
}

// The same for a directory that is not there yet, under one that is: the leaf is made, and removed
// again outside the timing. What the first write into a new layer's directory pays.
ENGINE_BENCH(fs_make_directories_new, "doc.fs.make_directories_new") {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  const std::string parent = tmp.file("layers/world");
  (void)io::make_directories(parent);
  const std::string path = parent + "/tiles";
  while (state.keep_running()) {
    bench::keep(io::make_directories(path));
    state.pause_timing();
    (void)io::remove_directory_recursive(path);
    state.resume_timing();
  }
  state.set_items(1);
}

// What every caller of the Vfs pays for a file beside a document: `Vfs::write` (its parent's
// directories, then an atomic replace) and `Vfs::append` (its parent's directories, then the
// append), through a mount, 256 bytes each.
ENGINE_BENCH(fs_vfs_write, "doc.fs.vfs_write") {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  io::Vfs vfs;
  (void)vfs.mount("docs", tmp.path(), /*writable=*/true);
  const std::string data = payload(256);
  (void)vfs.write("docs://world/leases.json", data);
  while (state.keep_running())
    bench::keep(vfs.write("docs://world/leases.json", data));
  state.set_items(1);
  state.set_bytes(data.size());
}

// ---- opening a large document (roadmap D40) ----------------------------------------------------
//
// A world the size and shape of engine_cli's 10^5-resident case (npc_replay_tests.cpp, 76 MB on
// disk): 100,000 residents and 30,500 places in one layer partitioned into 64 m tiles over a 512 m
// square, each record holding the properties the npc capability writes (the migration corpus's
// `saves/v4-residents` shows them). `doc.store.load.residents` opens it as a host does; the
// `doc.layer.*` rows take one layer file of the same records apart — the text's parse into a tree,
// the tree's reflection into a LayerFile, and the serialization a load used to make again to learn
// whether the next save must rewrite the file. `ENGINE_BENCH_DOC` names a directory to keep the
// document in between runs (built there when it holds none), so that the load row run alone
// (`--filter`) reports the load's own peaks (tests/support/bench_peak.h).

namespace {

constexpr u32 k_resident_records = 130'500;

std::string hex_id(ObjectId id) {
  char hex[Id128::k_hex_length + 1];
  id.to_hex(hex);
  return std::string(hex, Id128::k_hex_length);
}

ObjectId npc_id(bool place, u32 n) {
  return Id128::from_parts(place ? 0x6e70632d706c6163ull : 0x6e70632d72657369ull, n + 1);
}

ObjectRecord npc_record(u32 n) {
  u64 h = (static_cast<u64>(n) + 1) * 0x9E3779B97F4A7C15ull;
  const auto next = [&h] {
    h ^= h >> 29;
    h *= 0xBF58476D1CE4E5B9ull;
    return h ^ (h >> 32);
  };
  const auto coord = [&] {
    return static_cast<f64>(static_cast<i64>(next() % 2048) - 1024) * 0.25;
  };
  const bool place = n % 1000 < 234;  // about 30,500 places in 130,500 records
  ObjectRecord r;
  r.id = npc_id(place, n);
  r.parent = ObjectId{};
  r.properties.insert_or_assign(
      "position",
      JsonValue(JsonValue::Array{JsonValue(coord()), JsonValue(0.0), JsonValue(coord())}));
  if (place) {
    r.type = "engine.npc.Place";
    r.properties.insert_or_assign("capacity", JsonValue(u64{4}));
    r.properties.insert_or_assign("name", JsonValue("home " + std::to_string(n)));
    r.properties.insert_or_assign("role", JsonValue("Home"));
    return r;
  }
  r.type = "engine.npc.Resident";
  r.properties.insert_or_assign("clock_offset", JsonValue(u64{25195000000}));
  r.properties.insert_or_assign("home",
                                JsonValue(hex_id(npc_id(true, static_cast<u32>(next() % 30500)))));
  r.properties.insert_or_assign("job",
                                JsonValue(hex_id(npc_id(true, static_cast<u32>(next() % 30500)))));
  r.properties.insert_or_assign("leisure",
                                JsonValue(hex_id(npc_id(true, static_cast<u32>(next() % 30500)))));
  r.properties.insert_or_assign("next_event",
                                JsonValue(static_cast<u64>(next() % 86400) * 1000000));
  r.properties.insert_or_assign("routine", JsonValue((next() & 1) != 0 ? "DayWorker" : "Idle"));
  r.properties.insert_or_assign("service",
                                JsonValue(hex_id(npc_id(true, static_cast<u32>(next() % 30500)))));
  r.properties.insert_or_assign("state", JsonValue("Sleeping"));
  return r;
}

Layer resident_layer(u32 records) {
  Layer layer("residents", LayerRole::Base);
  for (u32 n = 0; n < records; ++n)
    layer.set(npc_record(n));
  return layer;
}

u32 resident_records(i64 arg) {
  return bench::smoke_mode() ? static_cast<u32>(arg) / 100 : static_cast<u32>(arg);
}

// The text of one layer file holding every record, as the store writes it.
std::string resident_layer_text(u32 records) { return resident_layer(records).to_json_text(); }

}  // namespace

namespace {

// The bytes the process's heap has in use, blocks' own overhead included, where the C library says
// (glibc); 0 elsewhere.
u64 process_heap_in_use() {
#if defined(__GLIBC__)
  return static_cast<u64>(mallinfo2().uordblks);
#else
  return 0;
#endif
}

// The residents' document under `root`, made when it is not there (`ENGINE_BENCH_DOC` keeps one
// between runs), and its size on disk.
u64 residents_document(const io::Vfs& vfs, const std::string& root, const std::string& dir,
                       u32 records) {
  std::string error;
  if (!DocumentStore::exists(vfs, dir)) {
    Document doc;
    DocumentManifest manifest;
    ENGINE_VERIFY(DocumentStore::create(vfs, dir, "Residents", doc, manifest, &error),
                  "doc load bench: create failed");
    const u32 layer = doc.add_layer(resident_layer(records));
    LayerPartition partition;
    partition.property = "position";
    partition.tile_size = 64;
    doc.set_layer_partition(layer, partition);
    doc.set_edit_layer(layer);
    ENGINE_VERIFY(DocumentStore::save(vfs, dir, doc, manifest, &error),
                  "doc load bench: save failed");
  }
  u64 bytes = 0;
  std::error_code ec;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root + "/residents", ec))
    if (entry.is_regular_file(ec)) bytes += entry.file_size(ec);
  return bytes;
}

}  // namespace

ENGINE_BENCH_ARGS(store_load_residents, "doc.store.load.residents", k_resident_records) {
  const u32 records = resident_records(state.arg());
  engine::test::TempDir tmp("engine_doc_load_bench");
  const std::string kept = engine::test::detail::environment("ENGINE_BENCH_DOC");
  const std::string root = !kept.empty() ? kept : tmp.path();
  io::Vfs vfs;
  (void)vfs.mount("docs", root, /*writable=*/true);
  const std::string dir = "docs://residents";
  std::string error;
  const u64 bytes = residents_document(vfs, root, dir, records);
  while (state.keep_running()) {
    Document doc;
    DocumentManifest manifest;
    ENGINE_VERIFY(DocumentStore::load(vfs, dir, doc, manifest, &error),
                  "doc load bench: load failed");
    bench::keep(doc.layer_count());
  }
  state.set_items(records);
  state.set_bytes(bytes);
  engine::test::report_peak("doc.store.load.residents", bytes);
}

// What the same document holds once it is open (roadmap D10; doc.md, "What a record costs in
// memory"): `Document::footprint` by owner, a line an owner on stderr with its bytes a record, and
// the two things it is checked against — the engine heap's own count of what the load left live
// (`mem::total_stats`: the engine owners' sum or less than 4 KiB over it, or the row stops), and on
// glibc the bytes the process's heap has in use, which adds what the allocator spends on each
// block. The timing is the footprint's own pass; items are the records and bytes the footprint's
// total.
ENGINE_BENCH_ARGS(memory_residents, "doc.memory.residents", k_resident_records) {
  const u32 records = resident_records(state.arg());
  engine::test::TempDir tmp("engine_doc_memory_bench");
  const std::string kept = engine::test::detail::environment("ENGINE_BENCH_DOC");
  const std::string root = !kept.empty() ? kept : tmp.path();
  io::Vfs vfs;
  (void)vfs.mount("docs", root, /*writable=*/true);
  const std::string dir = "docs://residents";
  std::string error;
  (void)residents_document(vfs, root, dir, records);
  const u64 heap_before = process_heap_in_use();
  const u64 engine_before = mem::total_stats().bytes_current;
  Document doc;
  DocumentManifest manifest;
  ENGINE_VERIFY(DocumentStore::load(vfs, dir, doc, manifest, &error),
                "doc memory bench: load failed");
  const u64 engine_held = mem::total_stats().bytes_current - engine_before;
  const u64 heap_held = process_heap_in_use() - heap_before;
  DocumentFootprint f;
  while (state.keep_running()) {
    f = doc.footprint();
    bench::keep(f.records);
  }
  const DocumentFootprint::Line engine = f.engine(), other = f.other();
  const f64 n = static_cast<f64>(f.records != 0 ? f.records : 1);
  for (u32 i = 0; i < DocumentFootprint::k_owner_count; ++i) {
    const DocumentFootprint::Line& line = f.lines[i];
    std::fprintf(stderr, "footprint: %-16s %12llu B %8.1f B/record, slack %10llu B, %9llu blocks\n",
                 DocumentFootprint::name(static_cast<DocumentFootprint::Owner>(i)),
                 static_cast<unsigned long long>(line.bytes), static_cast<f64>(line.bytes) / n,
                 static_cast<unsigned long long>(line.slack),
                 static_cast<unsigned long long>(line.allocations));
  }
  std::fprintf(
      stderr,
      "footprint: %llu records; engine heap %llu B (%.1f B/record, %llu blocks), counted "
      "by the allocator %llu B; C++ heap %llu B (%.1f B/record, %llu blocks); total %.1f "
      "B/record; process heap in use (glibc only, 0 elsewhere) %llu B (%.1f B/record)\n",
      static_cast<unsigned long long>(f.records), static_cast<unsigned long long>(engine.bytes),
      static_cast<f64>(engine.bytes) / n, static_cast<unsigned long long>(engine.allocations),
      static_cast<unsigned long long>(engine_held), static_cast<unsigned long long>(other.bytes),
      static_cast<f64>(other.bytes) / n, static_cast<unsigned long long>(other.allocations),
      static_cast<f64>(engine.bytes + other.bytes) / n, static_cast<unsigned long long>(heap_held),
      static_cast<f64>(heap_held) / n);
  // The manifest is the one thing the load left live that the document does not own.
  ENGINE_VERIFY(engine_held >= engine.bytes && engine_held - engine.bytes < 4096,
                "doc memory bench: the footprint is not what the allocator counted");
  // Two more figures the page quotes. What a record costs a document that did not open its tile:
  // the same document opened with no tile. And what a command costs the journal in memory: one
  // property set on each of a thousand residents, in one transaction.
  {
    LoadOptions none;
    none.layers.push_back(LayerTiles{"residents", {}});
    Document closed;
    DocumentManifest closed_manifest;
    LoadReport report;
    ENGINE_VERIFY(DocumentStore::load(vfs, dir, closed, closed_manifest, none, &error, &report),
                  "doc memory bench: load in part failed");
    const DocumentFootprint c = closed.footprint();
    const f64 left =
        static_cast<f64>(report.records_not_loaded != 0 ? report.records_not_loaded : 1);
    std::fprintf(stderr,
                 "footprint: no tile open: %u records not loaded, %.1f B each (unloaded %.1f, "
                 "stored %.1f)\n",
                 report.records_not_loaded,
                 static_cast<f64>(c.engine().bytes + c.other().bytes) / left,
                 static_cast<f64>(c.lines[DocumentFootprint::Unloaded].bytes) / left,
                 static_cast<f64>(c.lines[DocumentFootprint::Stored].bytes) / left);
  }
  {
    Attribution who;
    who.actor = "bench";
    who.role = "bench";
    who.timestamp_unix_ms = 1;
    Transaction tx = doc.begin(who);
    u32 commands = 0;
    for (u32 k = 0; k < records && commands < 1000; ++k) {
      if (k % 1000 < 234) continue;  // a place
      tx.apply(cmd_set(npc_id(false, k), "state", JsonValue("Working")), /*strict=*/false);
      ++commands;
    }
    tx.commit();
    const DocumentFootprint j = doc.footprint();
    const u64 journal = j.lines[DocumentFootprint::Journal].bytes +
                        j.lines[DocumentFootprint::JournalStrings].bytes;
    std::fprintf(stderr, "footprint: a journal of %u property sets holds %.1f B a command\n",
                 commands,
                 static_cast<f64>(journal) / static_cast<f64>(commands != 0 ? commands : 1));
  }
  state.set_items(f.records);
  state.set_bytes(engine.bytes + other.bytes);
}

// The same document opened with only the tiles a caller names (roadmap D9; doc.md, "A layer loaded
// in part"): the argument is how many of its 64 tiles, a square about the origin — 1, 4 or 16 —
// beside `doc.store.load.residents`, which reads all of them. Items are the records read and bytes
// the bytes read (`LoadReport`), which say what the load did whatever else the machine was doing;
// the index is read whole either way, and names every record of the layer. `tiles_more` is the
// tiles brought into a document opened with none (`DocumentStore::load_tiles`), the open left out
// of the timing.
ENGINE_BENCH_ARGS(store_load_tiles, "doc.store.load.tiles", 1, 4, 16) {
  const u32 records = resident_records(k_resident_records);
  engine::test::TempDir tmp("engine_doc_load_tiles_bench");
  const std::string kept = engine::test::detail::environment("ENGINE_BENCH_DOC");
  const std::string root = !kept.empty() ? kept : tmp.path();
  io::Vfs vfs;
  (void)vfs.mount("docs", root, /*writable=*/true);
  const std::string dir = "docs://residents";
  std::string error;
  (void)residents_document(vfs, root, dir, records);
  LoadOptions options;
  options.layers.push_back(LayerTiles{"residents", {}});
  const i32 side = state.arg() >= 16 ? 4 : state.arg() >= 4 ? 2 : 1;
  for (i32 x = -(side / 2); x < side - side / 2; ++x)
    for (i32 y = -(side / 2); y < side - side / 2; ++y)
      options.layers[0].tiles.push_back(TileCoord{x, y});
  LoadReport report;
  while (state.keep_running()) {
    Document doc;
    DocumentManifest manifest;
    ENGINE_VERIFY(DocumentStore::load(vfs, dir, doc, manifest, options, &error, &report),
                  "doc load bench: load in part failed");
    bench::keep(doc.layer_count());
  }
  ENGINE_VERIFY(report.tiles_read == static_cast<u32>(side * side),
                "doc load bench: the tiles asked for were not the tiles read");
  state.set_items(report.records_read);
  state.set_bytes(report.bytes_read);
  engine::test::report_peak("doc.store.load.tiles", report.bytes_read);
}

ENGINE_BENCH_ARGS(store_load_more, "doc.store.load.tiles_more", 1, 4, 16) {
  const u32 records = resident_records(k_resident_records);
  engine::test::TempDir tmp("engine_doc_load_more_bench");
  const std::string kept = engine::test::detail::environment("ENGINE_BENCH_DOC");
  const std::string root = !kept.empty() ? kept : tmp.path();
  io::Vfs vfs;
  (void)vfs.mount("docs", root, /*writable=*/true);
  const std::string dir = "docs://residents";
  std::string error;
  (void)residents_document(vfs, root, dir, records);
  LoadOptions none;
  none.layers.push_back(LayerTiles{"residents", {}});
  Vector<TileCoord> tiles;
  const i32 side = state.arg() >= 16 ? 4 : state.arg() >= 4 ? 2 : 1;
  for (i32 x = -(side / 2); x < side - side / 2; ++x)
    for (i32 y = -(side / 2); y < side - side / 2; ++y)
      tiles.push_back(TileCoord{x, y});
  LoadReport report;
  while (state.keep_running()) {
    state.pause_timing();
    Document doc;
    DocumentManifest manifest;
    ENGINE_VERIFY(DocumentStore::load(vfs, dir, doc, manifest, none, &error),
                  "doc load bench: load in part failed");
    state.resume_timing();
    ENGINE_VERIFY(DocumentStore::load_tiles(vfs, dir, doc, "residents", tiles, &error, &report),
                  "doc load bench: load_tiles failed");
    bench::keep(doc.layer_count());
    state.pause_timing();
    doc = Document{};  // the document's teardown is not the load's
    state.resume_timing();
  }
  state.set_items(report.records_read);
  state.set_bytes(report.bytes_read);
}

// The npc case's commit (roadmap D42): the same world saved whole, then one resident's `state`
// changed per iteration (outside the timing) and the save timed alone, which serialises the one
// tile of about 2,000 records — about 1.2 MB — the resident is filed in. Items and bytes are what
// the save serialised (`SaveReport::files_serialized`/`bytes_serialized`).
ENGINE_BENCH_ARGS(store_save_residents, "doc.store.save.residents", k_resident_records) {
  const u32 records = resident_records(state.arg());
  engine::test::TempDir tmp("engine_doc_save_residents_bench");
  io::Vfs vfs;
  (void)vfs.mount("docs", tmp.path(), /*writable=*/true);
  const std::string dir = "docs://residents";
  std::string error;
  Document doc;
  DocumentManifest manifest;
  ENGINE_VERIFY(DocumentStore::create(vfs, dir, "Residents", doc, manifest, &error),
                "doc save bench: create failed");
  const u32 layer = doc.add_layer(resident_layer(records));
  LayerPartition partition;
  partition.property = "position";
  partition.tile_size = 64;
  doc.set_layer_partition(layer, partition);
  doc.set_edit_layer(layer);
  ENGINE_VERIFY(DocumentStore::save(vfs, dir, doc, manifest, &error),
                "doc save bench: first save failed");
  u64 files = 0, bytes = 0, saves = 0;
  Attribution who;
  who.actor = "bench";
  who.role = "bench";
  who.timestamp_unix_ms = 1;
  while (state.keep_running()) {
    state.pause_timing();
    u32 n = static_cast<u32>((saves * 7919) % records);
    while (n % 1000 < 234)  // a place: the next record is a resident
      n = (n + 1) % records;
    {
      Transaction tx = doc.begin(who);
      tx.apply(
          cmd_set(npc_id(false, n), "state", JsonValue(saves % 2 == 0 ? "Working" : "Sleeping")),
          /*strict=*/false);
      tx.commit();
    }
    SaveReport report;
    state.resume_timing();
    ENGINE_VERIFY(DocumentStore::save(vfs, dir, doc, manifest, &error, &report),
                  "doc save bench: save failed");
    files += report.files_serialized;
    bytes += report.bytes_serialized;
    ++saves;
  }
  report_io(state, files, bytes, saves);
}

// The text's parse into a tree, alone; once, what the tree holds in the engine heap.
ENGINE_BENCH_ARGS(layer_parse, "doc.layer.parse", k_resident_records) {
  const std::string text = resident_layer_text(resident_records(state.arg()));
  {
    const u64 before = mem::total_stats().bytes_current;
    JsonValue tree;
    ENGINE_VERIFY(parse_json(text, tree).ok, "doc layer bench: parse failed");
    const u64 held = mem::total_stats().bytes_current - before;
    std::fprintf(stderr, "doc.layer.parse: a tree of %llu B of text holds %llu B (%.2f per byte)\n",
                 static_cast<unsigned long long>(text.size()),
                 static_cast<unsigned long long>(held),
                 static_cast<f64>(held) / static_cast<f64>(text.size()));
  }
  while (state.keep_running()) {
    JsonValue tree;
    bench::keep(parse_json(text, tree).ok);
  }
  state.set_items(1);
  state.set_bytes(text.size());
}

// The tree's reflection into the file's struct, alone.
ENGINE_BENCH_ARGS(layer_from_json, "doc.layer.from_json", k_resident_records) {
  const std::string text = resident_layer_text(resident_records(state.arg()));
  JsonValue tree;
  ENGINE_VERIFY(parse_json(text, tree).ok, "doc layer bench: parse failed");
  while (state.keep_running()) {
    LayerFile file;
    schema::ReadContext ctx;
    bench::keep(schema::from_json(file, tree, ctx));
    bench::keep(file.objects.size());
  }
  state.set_items(1);
  state.set_bytes(text.size());
}

// The text reflected into the file's struct with no tree (schema::read_json_text): what a load does
// now in place of the two rows above.
ENGINE_BENCH_ARGS(layer_read_text, "doc.layer.read_text", k_resident_records) {
  const std::string text = resident_layer_text(resident_records(state.arg()));
  while (state.keep_running()) {
    LayerFile file;
    schema::ReadContext ctx;
    JsonParseResult parsed;
    bench::keep(schema::read_json_text(file, text, ctx, parsed));
    bench::keep(file.objects.size());
  }
  state.set_items(1);
  state.set_bytes(text.size());
}

// The text compared with what a save would write, as it is written (schema::canonical_json_equals):
// what a load does now in place of the row below.
ENGINE_BENCH_ARGS(layer_canonical_equals, "doc.layer.canonical_equals", k_resident_records) {
  const std::string text = resident_layer_text(resident_records(state.arg()));
  JsonValue tree;
  ENGINE_VERIFY(parse_json(text, tree).ok, "doc layer bench: parse failed");
  LayerFile file;
  schema::ReadContext ctx;
  ENGINE_VERIFY(schema::from_json(file, tree, ctx), "doc layer bench: from_json failed");
  tree = JsonValue();
  ENGINE_VERIFY(schema::canonical_json_equals(file, text), "doc layer bench: not canonical");
  while (state.keep_running())
    bench::keep(schema::canonical_json_equals(file, text));
  state.set_items(1);
  state.set_bytes(text.size());
}

// What a load did a second time for every file: the file's struct serialized to its canonical text.
ENGINE_BENCH_ARGS(layer_serialize, "doc.layer.serialize", k_resident_records) {
  const std::string text = resident_layer_text(resident_records(state.arg()));
  JsonValue tree;
  ENGINE_VERIFY(parse_json(text, tree).ok, "doc layer bench: parse failed");
  LayerFile file;
  schema::ReadContext ctx;
  ENGINE_VERIFY(schema::from_json(file, tree, ctx), "doc layer bench: from_json failed");
  while (state.keep_running())
    bench::keep(write_json(schema::to_json(file)).size());
  state.set_items(1);
  state.set_bytes(text.size());
}

ENGINE_BENCH(fs_vfs_append, "doc.fs.vfs_append") {
  engine::test::TempDir tmp("engine_doc_fs_bench");
  io::Vfs vfs;
  (void)vfs.mount("docs", tmp.path(), /*writable=*/true);
  const std::string data = payload(256);
  u64 appended = 0;
  while (state.keep_running()) {
    bench::keep(vfs.append("docs://world/proposals/p.base.jsonl", data));
    if (++appended % 4096 == 0) {
      state.pause_timing();
      (void)vfs.remove("docs://world/proposals/p.base.jsonl");
      state.resume_timing();
    }
  }
  state.set_items(1);
  state.set_bytes(data.size());
}
