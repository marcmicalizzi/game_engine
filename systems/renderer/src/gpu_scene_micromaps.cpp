// The opacity micromaps' bake at load, and its parts read back from the derived-data root (roadmap
// R120, R207, R208, R211, R212; docs/subsystems/renderer.md, "Opacity micromaps" and
// "The bake is read back"; systems/renderer/micromap_cache.h says what a part is keyed by and why
// it names the device).

#include <core/log/log.h>
#include <core/profiling/startup_trace.h>
#include <core/time/time.h>
#include <domain/gfx/opacity_micromap.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/micromap_cache.h>
#include <systems/renderer/scene.h>

#include <algorithm>
#include <cstring>
#include <renderer_log.h>
#include <string>

namespace engine::renderer {

namespace {

tunables::Bool micromap_capture{
    "renderer.rt.micromap_capture", false,
    "A diagnostic for the tests: the opacity micromap's input as built (indices, triangle "
    "records, states) is copied into the load's micromap report, keyed or baked, so two loads "
    "can be compared triangle by triangle (renderer.md, The bake is read back; read at load)"};

// R385. Off, a load with no store lands on the cap it always has; read once, at load.
tunables::Bool micromap_share_budget{
    "renderer.rt.micromap_share_budget", false,
    "A load that stores no opacity micromaps holds renderer.rt.micromap_mib to its entries shared "
    "by their bytes, as a load with a store does, where it holds it to the bake's own entries: a "
    "scene over by its own and not by its shared ones keeps a finer level, and its shadows' edges "
    "are the stored load's (renderer.md, The bake is read back; read at load)"};

// The most a bake held to its shared entries may make of its own before it drops a level by
// itself: an entry's place among the bake's states is 32 bits.
constexpr u64 k_own_micromap_bytes = 0xffffffffu;

// The input the restore builds from, laid out as the restore's fill lays it, into the report: a
// keyed load's and, since R212, an unkeyed one's alike, since both build from an assembly.
void capture_assembly(MicromapCacheReport& r, std::span<const MicromapPackView> sources,
                      const MicromapAssembly& assembly) {
  r.captured_indices = assembly.indices;
  r.captured_triangles = assembly.triangles;
  r.captured_data.assign(static_cast<u32>(assembly.stats.data_bytes / sizeof(u32)), 0u);
  for (u32 e = 0; e < assembly.triangles.size(); ++e) {
    const MicromapPackView& src = sources[assembly.entry_source[e]];
    const gfx::MicromapTriangle& from = src.triangles[assembly.entry_index[e]];
    std::memcpy(r.captured_data.data() + assembly.triangles[e].data_offset / sizeof(u32),
                src.data.data() + from.data_offset / sizeof(u32),
                static_cast<usize>(gfx::micromap_entry_bytes(from.level)));
  }
}

// One part of the scene, as the scene lists it: a run of its masked clusters (`micromap_list_`'s
// items), their triangles and the key the run is stored under at the cap being tried.
struct ScenePart {
  u32 first_item = 0;
  u32 items = 0;
  u32 first_triangle = 0;
  u32 triangles = 0;
  u64 key = 0;
  u32 source = ~0u;  // where its triangles come from this round, and from where in it
  u32 first = 0;
  const u32* wanted = nullptr;
};

// The sink of the bake of the missing parts: it stores them as one pack, then builds the scene's
// micromap from the stored parts it read and the sections the bake hands it, before the bake frees
// them.
struct Assemble {
  const gfx::Device* device = nullptr;
  const gfx::MicromapBakeInput* scene = nullptr;
  Vector<ScenePart>* parts = nullptr;
  Vector<MicromapPackView>* sources = nullptr;
  Vector<MicromapPackPart> baked;  // the pack this load stores: the missing parts' records
  Vector<u32> baked_first;         // per record, its first triangle in the bake's sections
  std::string root;
  u64 generation = 0;
  u64 budget = 0;
  u32 cap = 0;
  // Out.
  bool stored = false;
  u64 stored_bytes = 0;
  std::string path;
  std::string store_error;
  bool over_budget = false;
  bool restored = false;
  MicromapCacheReport* capture = nullptr;  // `renderer.rt.micromap_capture`
  gfx::MicromapStats stats;
  std::string error;
  gfx::OpacityMicromapSet* out = nullptr;

  bool finish() {
    Vector<MicromapRun> runs;
    for (const ScenePart& p : *parts)
      runs.push_back(MicromapRun{p.source, p.first, p.triangles, p.wanted});
    MicromapAssembly assembly;
    if (!assemble_micromaps(std::span<const MicromapPackView>(sources->data(), sources->size()),
                            std::span<const MicromapRun>(runs.data(), runs.size()), assembly)) {
      error = "a part's run reaches past its source's indices";
      return false;
    }
    assembly.stats.level_cap = cap;
    if (micromap_over_budget(assembly.total_bytes, budget, cap)) {
      over_budget = true;
      return true;
    }
    stats = assembly.stats;
    if (capture != nullptr) {
      capture_assembly(
          *capture, std::span<const MicromapPackView>(sources->data(), sources->size()), assembly);
    }
    restored = restore_assembled_micromaps(
        *device, scene->cluster_count, scene->items, scene->triangle_counts,
        std::span<const MicromapPackView>(sources->data(), sources->size()), assembly, *out,
        &error);
    return restored;
  }

  static void take(void* context, const gfx::MicromapSections& sections) {
    auto& self = *static_cast<Assemble*>(context);
    // The bake's sections are this round's last source; each missing part's triangles are a run
    // of them, in the order the bake was given the parts.
    for (u32 b = 0; b < self.baked.size(); ++b) {
      MicromapPackPart& record = self.baked[b];
      const u32 first = self.baked_first[b];
      for (u32 t = 0; t < record.triangle_count && first + t < sections.wanted.size(); ++t)
        ++record.wanted[sections.wanted[first + t]];
    }
    // The pack holds the bake's entries shared by their exact bytes, as the scene's micromap does:
    // the bake shares an entry only between triangles of one material and the same UV words, and
    // many more come out the same states (on streamed-forest the bake's own entries were a 52.5 MB
    // pack, shared by their bytes 5.3 MB).
    MicromapPackView raw;
    raw.indices = sections.indices;
    raw.triangles = sections.triangles;
    raw.data = sections.data;
    Vector<MicromapRun> runs;
    for (u32 b = 0; b < self.baked.size(); ++b)
      runs.push_back(MicromapRun{0, self.baked_first[b], self.baked[b].triangle_count, nullptr});
    MicromapPackData packed;
    if (!compact_micromaps(std::span<const MicromapPackView>(&raw, 1),
                           std::span<const MicromapRun>(runs.data(), runs.size()), packed)) {
      self.error = "the bake's sections are shorter than its parts";
      return;
    }
    MicromapPackView bake = packed.view();
    bake.parts = std::span<const MicromapPackPart>(self.baked.data(), self.baked.size());
    if (!self.root.empty()) {
      self.path = micromap_pack_path(self.root, self.generation, bake.parts);
      self.stored = write_micromap_pack(self.path, self.generation, bake, &self.store_error);
      if (self.stored) {
        io::FileInfo info;
        if (io::stat_file(self.path, info) == io::Status::Ok) self.stored_bytes = info.size;
      }
    }
    const u32 source = static_cast<u32>(self.sources->size());
    self.sources->push_back(bake);
    for (ScenePart& p : *self.parts) {
      if (p.source != ~0u) continue;
      for (u32 b = 0; b < self.baked.size(); ++b) {
        if (self.baked[b].key != p.key) continue;
        p.source = source;
        p.first = self.baked_first[b];
        p.wanted = self.baked[b].wanted;
      }
    }
    (void)self.finish();
    self.sources->pop_back();
  }
};

// **The sink of a bake with no store** (R212; micromap_cache.h, `share_micromap_sections`): the
// bake's entries shared by their bytes, as a keyed load's assembly shares them, and the scene's
// micromap built from that before the bake frees its sections. Nothing is stored. With a `budget`
// (R385) it is held to the shared entries, by the store's own rule: over it, nothing is built and
// the caller bakes again a level below `cap`.
struct ShareBake {
  const gfx::Device* device = nullptr;
  const gfx::MicromapBakeInput* scene = nullptr;
  MicromapCacheReport* report = nullptr;
  bool capture = false;  // `renderer.rt.micromap_capture`
  u64 budget = 0;        // 0: the bake held its own, or there is none
  gfx::OpacityMicromapSet* out = nullptr;
  // Out.
  bool taken = false;
  bool restored = false;
  bool over_budget = false;
  u32 cap = 0;  // the cap the sections were baked at
  std::string error;

  static void take(void* context, const gfx::MicromapSections& sections) {
    auto& self = *static_cast<ShareBake*>(context);
    self.taken = true;
    MicromapShared shared;
    if (!share_micromap_sections(sections, shared)) {
      self.error = "the bake's indices name an entry its sections do not hold";
      return;
    }
    self.report->bake_entries = shared.bake_entries;
    self.report->share_hashed_bytes = shared.hashed_bytes;
    self.cap = shared.assembly.stats.level_cap;
    if (micromap_over_budget(shared.assembly.total_bytes, self.budget, self.cap)) {
      self.over_budget = true;
      return;
    }
    const std::span<const MicromapPackView> sources(&shared.source, 1);
    if (self.capture) capture_assembly(*self.report, sources, shared.assembly);
    self.restored = restore_assembled_micromaps(*self.device, self.scene->cluster_count,
                                                self.scene->items, self.scene->triangle_counts,
                                                sources, shared.assembly, *self.out, &self.error);
  }
};

// **Packs that pile up merged** (R211), once this load's micromap is built and what it read is
// freed: a load that stored a pack past `k_micromap_packs_max` merges the smallest, and removes
// none of them (micromap_cache.h says why). At the end of a load, before the scene's first frame,
// and on no other path. A merge that fails is a line in the log and nothing else.
void merge_store(const MicromapKeyState& state, const MicromapStore& store,
                 const Vector<std::string>& stored_paths, MicromapCacheReport& r) {
  u32 live = static_cast<u32>(stored_paths.size());
  for (u32 p = 0; p < store.packs.size(); ++p)
    if (store.superseded[p] == 0 && store.refused[p] == 0) ++live;
  if (stored_paths.empty() || live <= k_micromap_packs_max) return;
  const i64 start = time::monotonic_ns();
  // Listed again: this load's pack is in the folder now, and so may another process's be. What
  // the listing refuses was this load's to report already, or is the next one's.
  MicromapStore now;
  MicromapCacheReport listed;
  Vector<std::string> ignored;
  open_micromap_store(state.root, store.generation, now, listed, ignored);
  Vector<u32> take;
  plan_micromap_merge(now, take);
  if (take.empty()) return;
  MicromapMergeReport merged;
  if (merge_micromap_packs(state.root, now, std::span<const u32>(take.data(), take.size()),
                           merged)) {
    r.merged_packs = merged.packs;
    r.merged_bytes = merged.bytes;
  }
  if (!merged.error.empty()) {  // none merged, or the first pack passed over
    ENGINE_LOG_WARN(log_renderer, "opacity micromap packs not merged",
                    log::field("packs", take.size() - merged.packs),
                    log::field("reason", std::string_view{merged.error}));
  }
  r.merge_ms = static_cast<f64>(time::monotonic_ns() - start) / 1e6;
}

// **The scene's micromaps from the store** (R208): its parts found in the generation's packs are
// read, and of those packs nothing else (R211, but for a pack of the layout before, checked whole);
// the rest are baked in one dispatch and stored as a new pack, and one micromap is built from both.
// The budget is the bake's rule over the whole: while the assembled micromap is over it the cap is
// lowered a level and the parts are found or baked again at that cap. A cap the packs' headers or
// tables already show to be over is passed with nothing baked (`read_micromap_store`).
bool micromaps_from_store(const gfx::Device& device, gfx::ShaderLibrary& shaders,
                          const gfx::BindlessSet& bindless, const gfx::MicromapBakeInput& in,
                          const gfx::Shader& shader, MicromapKeyState& state,
                          gfx::OpacityMicromapSet& out, i64 start, std::string* error) {
  MicromapCacheReport& r = state.report;
  u8 device_id[28];
  Vector<u64> digests;
  std::string why;
  if (!gfx::micromap_device_identity(device, device_id) ||
      !gfx::micromap_item_digests(device, shaders, bindless, in, digests, &why)) {
    r.unkeyed = "the geometry digest failed: " + why;
    return false;
  }
  const u64 generation = micromap_generation(device_id, shader.hash);
  r.generation = generation;
  const std::string dir = micromap_generation_dir(state.root, generation);
  // The scene's parts: runs of items naming one part, in the list's order.
  Vector<ScenePart> parts;
  const u32 item_count = static_cast<u32>(in.items.size() / 2);
  Vector<u32> locals(item_count, 0u);
  Vector<u64> materials(item_count, u64{0});
  u32 triangle = 0;
  for (u32 i = 0; i < item_count; ++i) {
    const u32 part = state.parts[2 * i];
    locals[i] = state.parts[2 * i + 1];
    materials[i] = state.material_digests[in.items[2 * i + 1]];
    if (parts.empty() || state.parts[2 * (parts.back().first_item)] != part) {
      ScenePart p;
      p.first_item = i;
      p.first_triangle = triangle;
      parts.push_back(p);
    }
    ++parts.back().items;
    parts.back().triangles += in.triangle_counts[i];
    triangle += in.triangle_counts[i];
  }
  r.parts = static_cast<u32>(parts.size());
  MicromapStore store;
  Vector<std::string> damaged;
  open_micromap_store(state.root, generation, store, r, damaged);
  r.key_ms = static_cast<f64>(time::monotonic_ns() - start) / 1e6;
  // The generation is marked used before anything is stored in it (R208-L2): a folder with a pack
  // and no `used` file sorts last, and another generation's prune would take it.
  touch_micromap_generation(state.root, generation);
  Vector<std::string> stored_paths;  // every pack this load stored, in any round (R208-L3)
  bool stored = false;
  u32 cap = in.max_level;
  const u32 first_cap = cap;
  for (;;) {
    for (ScenePart& p : parts) {
      MicromapPartKeyInput key;
      key.generation = generation;
      key.level_cap = cap;
      key.target_texels = in.target_texels;
      key.locals = std::span<const u32>(locals.data() + p.first_item, p.items);
      key.triangle_counts = in.triangle_counts.subspan(p.first_item, p.items);
      key.materials = std::span<const u64>(materials.data() + p.first_item, p.items);
      key.digests = std::span<const u64>(digests.data() + p.first_item, p.items);
      p.key = micromap_part_key(key);
      p.source = ~0u;
      p.wanted = nullptr;
    }
    // Of every pack that holds a part of the scene, the scene's parts, checked; a pack that fails
    // is forgotten (its parts baked below) and removed at this load's store. What it read is this
    // round's and freed with it, so a load's peak is its larger round (R208-M1).
    Vector<MicromapWant> wants;
    wants.reserve(parts.size());
    for (const ScenePart& p : parts)
      wants.push_back(MicromapWant{p.key, p.triangles});
    MicromapStoreRead held;
    read_micromap_store(store, std::span<const MicromapWant>(wants.data(), wants.size()),
                        cap > 0 ? in.budget_bytes : 0, held, r, damaged);
    if (held.over_budget) {
      --cap;
      continue;
    }
    Vector<MicromapPackView> sources;
    for (const MicromapPackData& pack : held.packs)
      sources.push_back(pack.view());
    u32 read = 0;
    for (u32 i = 0; i < parts.size(); ++i) {
      if (held.source[i] == k_micromap_not_stored) continue;
      const MicromapPackData& pack = held.packs[held.source[i]];
      ScenePart& p = parts[i];
      p.source = held.source[i];
      p.first = pack.first_triangle[held.part[i]];
      p.wanted = pack.parts[held.part[i]].wanted;
      ++read;
    }
    // The missing parts, each key once, baked in one dispatch over their items.
    Assemble job;
    job.device = &device;
    job.scene = &in;
    job.parts = &parts;
    job.sources = &sources;
    job.root = state.root;
    job.generation = generation;
    job.budget = in.budget_bytes;
    job.cap = cap;
    job.out = &out;
    job.capture = micromap_capture.get() ? &r : nullptr;
    Vector<u32> items;
    Vector<u32> counts;
    u32 baked_triangles = 0;
    for (const ScenePart& p : parts) {
      if (p.source != ~0u) continue;
      bool again = false;
      for (const MicromapPackPart& b : job.baked)
        again = again || b.key == p.key;
      if (again) continue;
      MicromapPackPart record;
      record.key = p.key;
      record.triangle_count = p.triangles;
      job.baked.push_back(record);
      job.baked_first.push_back(baked_triangles);
      baked_triangles += p.triangles;
      for (u32 i = p.first_item; i < p.first_item + p.items; ++i) {
        items.push_back(in.items[2 * i]);
        items.push_back(in.items[2 * i + 1]);
        counts.push_back(in.triangle_counts[i]);
      }
    }
    if (job.baked.empty()) {
      if (!job.finish() && !job.over_budget) {
        if (error != nullptr) *error = "opacity micromaps from the store: " + job.error;
        return false;
      }
    } else {
      gfx::MicromapBakeInput bake = in;
      bake.items = std::span<const u32>(items.data(), items.size());
      bake.triangle_counts = std::span<const u32>(counts.data(), counts.size());
      bake.max_level = cap;
      bake.budget_bytes = 0;  // the budget is the whole scene's, held by the assembly
      bake.build = false;
      gfx::MicromapSink sink;
      sink.take = &Assemble::take;
      sink.context = &job;
      gfx::OpacityMicromapSet unused;
      if (!gfx::bake_opacity_micromaps(device, shaders, bindless, bake, sink, unused, error))
        return false;
      r.baked += static_cast<u32>(job.baked.size());
      if (job.stored) {
        stored = true;
        r.stored = true;
        r.stored_bytes += job.stored_bytes;
        r.path = job.path;
        stored_paths.push_back(job.path);
      } else if (!job.store_error.empty()) {
        ENGINE_LOG_WARN(log_renderer, "opacity micromaps not stored",
                        log::field("path", std::string_view{job.path}),
                        log::field("reason", std::string_view{job.store_error}));
      }
      if (!job.restored && !job.over_budget) {
        if (error != nullptr) *error = "opacity micromaps from the store: " + job.error;
        return false;
      }
    }
    if (job.over_budget) {
      --cap;
      r.baked = 0;
      continue;
    }
    r.read = read;
    out.stats = job.stats;
    out.stats.level_cap = cap;
    out.stats.levels_dropped = first_cap - cap;
    out.stats.storage_bytes = out.storage.size;
    r.levels_dropped = first_cap - cap;
    if (r.levels_dropped != 0) {
      ENGINE_LOG_WARN(log_renderer, "opacity micromap budget lowered the level cap",
                      log::field("from", first_cap), log::field("to", cap),
                      log::field("budget_bytes", in.budget_bytes));
    }
    break;
  }
  if (stored || !damaged.empty()) {
    // A pack this load stored over a damaged one of the same name, in any round, is the store's,
    // not the damage (R208-L3).
    Vector<std::string> remove;
    for (const std::string& path : damaged)
      if (std::find(stored_paths.begin(), stored_paths.end(), path) == stored_paths.end())
        remove.push_back(path);
    damaged = std::move(remove);
    MicromapPruneReport pruned;
    prune_micromap_store(state.root, generation,
                         std::span<const std::string>(damaged.data(), damaged.size()),
                         time::wall_unix_ms(), pruned);
    r.swept = pruned.swept;
    r.pruned_packs = pruned.packs;
    r.pruned_generations = pruned.generations;
  }
  merge_store(state, store, stored_paths, r);
  if (r.path.empty()) r.path = dir;
  return true;
}

}  // namespace

// **The opacity micromaps' bake** (gfx/opacity_micromap.h; renderer.md, "Opacity micromaps";
// R120): once, over the alpha-tested clusters `upload_materials` listed, blocking as every upload
// of a scene's creation is — or, since R207 and R208, its parts read back from
// `<ddc>/micromaps/<generation>/` where a load before this one on this device baked them, and only
// the rest baked. A load with no store (no root, below the floor, a key it cannot make, a store
// that failed) bakes the whole and, since R212, shares the bake's entries by their bytes before it
// builds them, as the store's assembly does. Then the rigid forms' static structures, built at
// create before the shaders existed, are built again naming the micromaps, before any frame
// references them.
bool GpuScene::bake_micromaps(gfx::ShaderLibrary& shaders, std::string* error) {
  if (micromaps_.address != 0 || micromap_list_.empty()) return true;
  ENGINE_STARTUP_STAGE("opacity micromaps");
  const i64 start = time::monotonic_ns();
  const gfx::Device& device = *device_;
  gfx::MicromapBakeInput in;
  in.clusters = clusters.address;
  in.triangles = triangles.address;
  in.attributes = attributes.address;
  in.materials = materials.address;
  in.items = std::span<const u32>(micromap_list_.data(), micromap_list_.size());
  in.triangle_counts = std::span<const u32>(micromap_triangles_.data(), micromap_triangles_.size());
  in.cluster_count = cluster_count_;
  u32 limit_2 = 0;
  u32 limit_4 = 0;
  gfx::opacity_micromap_limits(device, limit_2, limit_4);
  in.max_level = std::min(micromap_key_.level, limit_4);
  in.budget_bytes = micromap_key_.budget_bytes;
  in.target_texels = micromap_key_.texels;

  MicromapCacheReport& report = micromap_key_.report;
  report.unkeyed = micromap_key_.unkeyed;
  micromap_key_.store_min = resolved_.micromap_store_min;
  // R208: each masked cluster's part (the mesh whose clusters hold it) and its index there. The
  // list runs part by part in the parts' order, so one walk over the parts finds them.
  micromap_key_.parts.clear();
  if (data_ != nullptr) {
    u32 m = 0;
    for (usize i = 0; i < micromap_list_.size(); i += 2) {
      const u32 c = micromap_list_[static_cast<u32>(i)];
      while (m < data_->parts.size() &&
             c >= data_->parts[m].first_cluster + data_->parts[m].cluster_count)
        ++m;
      micromap_key_.parts.push_back(m);
      micromap_key_.parts.push_back(m < data_->parts.size() ? c - data_->parts[m].first_cluster
                                                            : c);
    }
  }
  if (micromap_key_.parts.size() != micromap_list_.size() && report.unkeyed.empty())
    report.unkeyed = "the scene's parts are not known here";
  u64 masked = 0;
  for (const u32 n : micromap_triangles_)
    masked += n;
  // The floor (R208): a scene this small bakes in less time than a read's fixed cost.
  if (report.unkeyed.empty() && !micromap_key_.root.empty() && masked < micromap_key_.store_min) {
    report.unkeyed = "fewer masked triangles (" + std::to_string(masked) +
                     ") than renderer.rt.micromap_store_min (" +
                     std::to_string(micromap_key_.store_min) + "): baked, not stored";
  }
  bool done = false;
  if (report.unkeyed.empty() && !micromap_key_.root.empty()) {
    const gfx::Shader* shader = shaders.get("opacity_micromap_bake");
    std::string failed;
    if (shader == nullptr) {
      report.unkeyed = "the bake shader did not load";
    } else if (!(done = micromaps_from_store(device, shaders, bindless_, in, *shader, micromap_key_,
                                             micromaps_, start, &failed)) &&
               !failed.empty()) {
      // A store that cannot be read or written is a cost, never a failed load: bake as before.
      report.unkeyed = failed;
      ENGINE_LOG_WARN(log_renderer, "opacity micromaps' store failed; baked instead",
                      log::field("reason", std::string_view{failed}));
    }
  }
  if (!done) {
    gfx::destroy_opacity_micromaps(device, micromaps_);
    const i64 bake_start = time::monotonic_ns();
    // R212: the bake's sections, not its build — its entries shared by their bytes and built as a
    // keyed load's are (`ShareBake`), so a load with no root holds what a keyed load holds. The
    // bake's budget is its own rule over its own entries, as before: the cap it lands on, and so
    // every triangle's states and the picture, are what this load drew before R212. With
    // `renderer.rt.micromap_share_budget` (R385) the budget is the shared entries', in rounds as
    // the store's are: baked at a cap, shared, and baked again a level down while over. A round
    // that fails there (its states at the top cap are more host-visible memory than the budget
    // would have let the bake ask for) falls back to the bake's own budget: a cost, never a failed
    // load.
    bool by_shared = micromap_share_budget.get() && in.budget_bytes != 0;
    ShareBake share;
    share.device = &device;
    share.scene = &in;
    share.report = &report;
    share.capture = micromap_capture.get();
    share.out = &micromaps_;
    gfx::MicromapBakeInput bake = in;
    bake.build = false;
    if (by_shared) {
      share.budget = in.budget_bytes;
      bake.budget_bytes = k_own_micromap_bytes;
    }
    gfx::MicromapSink sink;
    sink.take = &ShareBake::take;
    sink.context = &share;
    for (;;) {
      gfx::OpacityMicromapSet unbuilt;  // the bake leaves it empty when it does not build
      std::string failed;
      if (!gfx::bake_opacity_micromaps(device, shaders, bindless_, bake, sink, unbuilt, &failed)) {
        if (!by_shared) {
          if (error != nullptr) *error = failed;
          return false;
        }
        ENGINE_LOG_WARN(log_renderer, "opacity micromaps not held to their shared entries",
                        log::field("reason", std::string_view{failed}));
        by_shared = false;
        share.budget = 0;
        bake.budget_bytes = in.budget_bytes;
        bake.max_level = in.max_level;
        continue;
      }
      if (!share.over_budget) break;
      share.over_budget = false;
      bake.max_level = share.cap - 1;  // over is never said at cap 0
    }
    if (share.taken && !share.restored) {
      // A sharing that failed is a cost, never a failed load: the bake's own entries, built.
      ENGINE_LOG_WARN(log_renderer, "opacity micromaps' sharing failed; built as baked",
                      log::field("reason", std::string_view{share.error}));
      gfx::destroy_opacity_micromaps(device, micromaps_);
      report.bake_entries = 0;
      report.share_hashed_bytes = 0;
      // The capture held the shared assembly, which is not what this builds: none, not a wrong one.
      report.captured_indices.clear();
      report.captured_triangles.clear();
      report.captured_data.clear();
      if (!gfx::bake_opacity_micromaps(device, shaders, bindless_, in, micromaps_, error)) {
        return false;
      }
    } else if (share.restored) {
      // The whole of it: the bake, the sharing and the build.
      micromaps_.stats.bake_ms = static_cast<f64>(time::monotonic_ns() - bake_start) / 1e6;
      if (by_shared) {
        // The last round's bake knows only its own drop.
        gfx::MicromapStats& stats = micromaps_.stats;
        const u32 first_cap = std::min(in.max_level, u32{gfx::k_micromap_max_level});
        stats.levels_dropped = first_cap - stats.level_cap;
        if (stats.levels_dropped != 0) {
          ENGINE_LOG_WARN(log_renderer, "opacity micromap budget lowered the level cap",
                          log::field("from", first_cap), log::field("to", stats.level_cap),
                          log::field("budget_bytes", in.budget_bytes));
        }
      }
    }
    report.levels_dropped = micromaps_.stats.levels_dropped;
    // Every part baked, none stored.
    report.parts = 0;
    for (u32 i = 0; i < micromap_key_.parts.size(); i += 2)
      if (i == 0 || micromap_key_.parts[i] != micromap_key_.parts[i - 2]) ++report.parts;
    report.baked = std::max(report.parts, 1u);
    report.read = 0;
  }
  report.ms = static_cast<f64>(time::monotonic_ns() - start) / 1e6;
  if (done) micromaps_.stats.bake_ms = report.ms;
  micromap_list_ = Vector<u32>{};
  micromap_triangles_ = Vector<u32>{};
  micromap_key_.parts = Vector<u32>{};
  const gfx::MicromapStats& s = micromaps_.stats;
  u32 entries = 0;
  // Per level, `level:triangles wanting it`, `level:triangles/stored entries`, and
  // `level:unknown/micro-triangles` (R120 stage 3's histogram), as text for the log line.
  std::string wanted;
  std::string stored;
  std::string unknown;
  for (u32 l = 0; l <= gfx::k_micromap_max_level; ++l) {
    entries += s.entries_per_level[l];
    if (s.wanted_per_level[l] != 0)
      wanted += std::to_string(l) + ":" + std::to_string(s.wanted_per_level[l]) + " ";
    if (s.entries_per_level[l] != 0)
      stored += std::to_string(l) + ":" + std::to_string(s.entries_per_level[l]) + "/" +
                std::to_string(s.unique_per_level[l]) + " ";
    if (s.micro_per_level[l] != 0)
      unknown += std::to_string(l) + ":" + std::to_string(s.unknown_per_level[l]) + "/" +
                 std::to_string(s.micro_per_level[l]) + " ";
  }
  ENGINE_LOG_INFO(
      log_renderer, report.baked == 0 ? "opacity micromaps read" : "opacity micromaps baked",
      log::field("triangles", s.triangles), log::field("with_data", entries),
      log::field("unique_entries", s.unique_entries),
      log::field("dedup_mismatches", s.dedup_mismatches),
      log::field("fully_opaque", s.special_opaque),
      log::field("fully_transparent", s.special_transparent),
      log::field("fully_unknown", s.special_unknown), log::field("micro_unknown", s.micro_unknown),
      log::field("micro_unknown_filter", s.micro_unknown_filter),
      log::field("micro_known", s.micro_opaque + s.micro_transparent),
      log::field("level_cap", s.level_cap), log::field("levels_dropped", s.levels_dropped),
      log::field("wanted", std::string_view{wanted}),
      log::field("stored", std::string_view{stored}),
      log::field("unknown", std::string_view{unknown}), log::field("data_bytes", s.data_bytes),
      log::field("resident_bytes", micromap_bytes()), log::field("bake_ms", s.bake_ms),
      log::field("stage_ms", report.ms), log::field("key_ms", report.key_ms),
      log::field("generation", report.generation), log::field("parts", report.parts),
      log::field("parts_read", report.read), log::field("parts_baked", report.baked),
      log::field("packs_read", report.packs_read), log::field("read_bytes", report.read_bytes),
      log::field("whole_bytes", report.whole_bytes), log::field("held_bytes", report.held_bytes),
      log::field("caps_from_headers", report.caps_from_headers),
      log::field("caps_from_tables", report.caps_from_tables),
      log::field("superseded_packs", report.superseded_packs),
      log::field("merged_packs", report.merged_packs), log::field("merge_ms", report.merge_ms),
      log::field("written", report.stored), log::field("written_bytes", report.stored_bytes),
      log::field("pruned_packs", report.pruned_packs), log::field("swept", report.swept),
      log::field("bake_entries", report.bake_entries),
      log::field("share_hashed_bytes", report.share_hashed_bytes),
      log::field("unkeyed", std::string_view{report.unkeyed}));
  if (micromaps_.address != 0 && static_build_ && static_clusters_ > 0) {
    gfx::destroy_cluster_set(device, static_clas_);
    gfx::destroy_cluster_blas_set(device, static_blas_);
    if (!build_static_forms(error)) return false;
  }
  return true;
}

}  // namespace engine::renderer
