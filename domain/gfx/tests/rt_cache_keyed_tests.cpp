// **The keyed cache passes against their rule on the CPU** (clas_records_cache_keyed.slang,
// rt_cache_keep.h; R190; docs/subsystems/gfx.md, "The keep rule past the cache"). Each case makes
// by hand what the emit pass leaves of a frame — the instances' runs of references, the resident
// ones addressed, the rest pending and listed as misses — in an order and over a cache of the
// case's choosing, runs the passes from the slot scan to the references', and reads what every
// reference ended at.
//
// **What a device needs for these**: the records passes' own needs, buffer addresses and 64-bit
// integers in compute, which every device the engine opens has. No ray tracing, no cluster
// structures: the addresses are numbers nothing here follows. A machine with no device says so
// (`open_device`), and nothing else here returns early.
#include "raster_path.h"

#include <domain/geometry/cluster.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/cluster_acceleration.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/rt_cache_keep.h>
#include <domain/gfx/rt_keep.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <random>
#include <shaders/clas_records.spv.h>
#include <shaders/clas_records_cache_keyed.spv.h>
#include <shaders/clas_records_cache_keyed_runs.spv.h>
#include <string>
#include <utility>
#include <vector>

using namespace engine;

namespace {

constexpr u64 k_own_addresses = 0x10000000ull;  // where the frame's own set's structures "are"
constexpr u64 k_own_stride = 256;
constexpr u64 k_slot_base[2] = {0x200000000ull, 0x300000000ull};
constexpr u32 k_slot_stride[2] = {4096, 1536};
constexpr u32 k_frame = 1000;
constexpr u32 k_caster_form = 2;
constexpr u32 k_key_mask = (1u << 22) - 1;  // a structure's key, in its record's cluster id

void barrier(gfx::CommandList cb) {
  VkMemoryBarrier2 b{};
  b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
  b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
  b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  VkDependencyInfo dependency{};
  dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dependency.memoryBarrierCount = 1;
  dependency.pMemoryBarriers = &b;
  vkCmdPipelineBarrier2(gfx::vk::native(cb), &dependency);
}

// What the passes are given of a scene and a camera: the instances and the structures each one
// references, as cache keys (`cluster * 4 + form`), and what can hold them.
struct Scene {
  struct Instance {
    gfx::InstanceDesc desc;
    bool cached = true;
    std::vector<u32> drawn, casters;
  };
  std::vector<Instance> instances;
  std::vector<Vec4> spheres;       // per mesh
  std::vector<u8> cluster_class;   // per cluster
  gfx::FrameEye eye;
  bool bounds = true;  // whether the frame has the spheres
  bool drawn_first = true;
  bool caster_instances = false;
  bool two_classes = false;
  gfx::RtCacheRoom room;  // the slots without slot 0, and what the frame's set has past its own

  u32 keys() const { return static_cast<u32>(cluster_class.size()) * gfx::k_cluster_cache_forms; }
  u32 class_of(u32 key) const { return cluster_class[key / gfx::k_cluster_cache_forms]; }
  u32 own() const {
    usize n = 0;
    for (const Instance& i : instances)
      n += i.cached ? 0 : i.drawn.size() + i.casters.size();
    return static_cast<u32>(n);
  }
  u32 references() const {
    usize n = 0;
    for (const Instance& i : instances)
      n += i.cached ? i.drawn.size() + i.casters.size() : 0;
    return static_cast<u32>(n);
  }

  // The rule's answer: what each key keeps.
  gfx::RtCacheKeepResult expected(std::vector<u8>& kept) const {
    std::vector<gfx::RtCacheReference> list;
    for (const Instance& i : instances) {
      if (!i.cached) continue;
      const gfx::RtKeepKey key = gfx::rt_keep_key(i.desc, eye, spheres[i.desc.mesh]);
      for (const u32 k : i.drawn)
        list.push_back({k, gfx::rt_cache_rank(key, false, drawn_first, bounds)});
      for (const u32 k : i.casters)
        list.push_back({k, gfx::rt_cache_rank(key, true, drawn_first, bounds)});
    }
    std::vector<u8> classes(keys());
    for (u32 k = 0; k < keys(); ++k)
      classes[k] = static_cast<u8>(class_of(k));
    kept.assign(keys(), u8{0});
    return gfx::rt_cache_keep(list, classes, room, kept);
  }
};

// A city of `n` instances over a few dozen meshes that share their structures, near to far, a fifth
// of them not cached and a fifth drawing nothing, so the cached ones' runs are not next to each
// other in the instance table; and one far mesh of 3,000 clusters, whose run covers whole blocks of
// the rank pass's references.
Scene city(u32 n, u32 seed, bool two_classes, bool caster_instances) {
  std::mt19937 rng(seed);
  const auto below = [&rng](u32 bound) { return static_cast<u32>(rng() % bound); };
  Scene s;
  s.two_classes = two_classes;
  s.caster_instances = caster_instances;
  s.eye.cell = {1, 0, -2};
  s.eye.local = Vec3(10.5f, 1.75f, 33.25f);
  constexpr u32 k_meshes = 40;
  std::vector<u32> first = {0};
  for (u32 m = 0; m < k_meshes; ++m)
    first.push_back(first.back() + (m == 0 ? 3000u : 6u + below(50)));
  for (u32 m = 0; m < k_meshes; ++m)
    s.spheres.push_back(Vec4(0.5f, 0.25f, -0.5f, 1.0f + 0.25f * static_cast<f32>(m % 7)));
  s.cluster_class.resize(first.back());
  for (u8& c : s.cluster_class)
    c = two_classes && below(3) == 0 ? u8{1} : u8{0};
  s.instances.resize(n);
  for (u32 i = 0; i < n; ++i) {
    Scene::Instance& instance = s.instances[i];
    const bool giant = i == n / 2;
    const u32 mesh = giant ? 0u : 1u + below(k_meshes - 1);
    const f32 scale = 1.0f + 0.25f * static_cast<f32>(below(4));
    gfx::InstanceDesc& d = instance.desc;
    d.rows[0] = Vec4(scale, 0.0f, 0.0f, static_cast<f32>(below(64)));
    d.rows[1] = Vec4(0.0f, scale, 0.0f, 1.25f);
    d.rows[2] = Vec4(0.0f, 0.0f, scale, static_cast<f32>(below(64)));
    d.cell = {giant ? 9 : static_cast<i32>(below(9)) - 3, 0, static_cast<i32>(below(9)) - 6};
    d.scale_max = scale;
    d.mesh = mesh;
    instance.cached = giant || below(5) != 0;
    if (!giant && below(5) == 0) continue;
    for (u32 c = first[mesh]; c < first[mesh + 1]; ++c) {
      const u32 key = c * gfx::k_cluster_cache_forms;
      const u32 roll = below(4);
      if (giant || roll < 2) {
        instance.drawn.push_back(key);
      } else if (roll == 2) {
        // In a structure of its own a caster is built as a drawn cluster is (R140).
        instance.casters.push_back(key + (caster_instances ? 0u : k_caster_form));
      }
    }
  }
  return s;
}

// What the cache holds when the frame starts: keys, each with the frames since it was drawn.
struct Resident {
  u32 key = 0;
  u32 age = 1;
};
using History = std::vector<Resident>;

struct ClassTables {
  gfx::BufferResource owners, stamps, free_list, misses, miss_records, miss_destinations,
      reference_keys, scratch, args, block;
};

template <typename T>
T* mapped(const gfx::BufferResource& b) {
  return static_cast<T*>(b.mapped);
}

// The tables of one scene, host visible so that a case fills and reads them, and the passes of the
// three modules over them.
struct Tables {
  const gfx::Device& device;
  const Scene& scene;
  std::string error;
  gfx::BufferResource instances, bounds, clusters, counts, blas, words, keep, cut, key_block, slots,
      records, own_addresses, keys, references;
  ClassTables classes[2];
  gfx::ClusterRecordParams params;
  std::vector<u32> dense_key;  // per reference: the key it is of, whatever its order
  u32 n = 0, own = 0, refs = 0, class_count = 1;

  Tables(const gfx::Device& d, const Scene& s) : device(d), scene(s) {
    n = static_cast<u32>(s.instances.size());
    own = s.own();
    refs = s.references();
    class_count = s.two_classes ? 2 : 1;
    REQUIRE(s.keys() < k_key_mask);
    REQUIRE(refs > 0);
    make(instances, u64{n} * sizeof(gfx::InstanceDesc));
    make(bounds, s.spheres.size() * sizeof(Vec4));
    make(clusters, s.cluster_class.size() * sizeof(geometry::ClusterDesc));
    make(counts, gfx::cluster_instance_count_words(n) * sizeof(u32));
    make(blas, u64{2} * n * gfx::k_cluster_blas_record_bytes);
    make(words, u64{gfx::k_cluster_record_count_words} * sizeof(u32));
    make(keep, sizeof(gfx::ClusterKeepTables));
    make(cut, 64 + gfx::k_rt_keep_histogram_bytes);
    make(key_block, sizeof(gfx::ClusterCacheKeyBlock));
    make(slots, u64{refs} * sizeof(u32));
    make(records, u64{own + s.room.room} * gfx::k_cluster_build_record_bytes);
    make(own_addresses, u64{own + s.room.room} * sizeof(u64));
    make(keys, u64{s.keys()} * sizeof(u32));
    make(references, u64{refs} * sizeof(u64));
    for (u32 c = 0; c < class_count; ++c) {
      ClassTables& t = classes[c];
      const u64 count = s.room.slots[c] + 1;
      make(t.owners, count * sizeof(u32));
      make(t.stamps, count * sizeof(u32));
      make(t.free_list, count * sizeof(u32));
      make(t.misses, u64{refs} * gfx::k_cluster_cache_miss_bytes);
      make(t.miss_records, count * gfx::k_cluster_build_record_bytes);
      make(t.miss_destinations, count * sizeof(u64));
      make(t.reference_keys, u64{refs} * sizeof(u32));
      make(t.scratch, u64{gfx::k_cluster_cache_scratch_words} * sizeof(u32));
      make(t.args, u64{gfx::k_cluster_cache_args_words} * sizeof(u32));
      make(t.block, sizeof(gfx::ClusterCacheTables));
    }
    params.instances = instances.address;
    params.clusters = clusters.address;
    params.instance_counts = counts.address;
    params.blas_records = blas.address;
    params.record_count = words.address;
    params.keep = keep.address;
    params.slots = slots.address;
    params.records = records.address;
    params.clas_addresses = own_addresses.address;
    params.cache = classes[0].block.address;
    params.instance_count = n;
    params.caster_offset = n;
    params.capacity = own + s.room.room;
    params.frame = k_frame;
    params.mode = gfx::cluster_records_mode(1, false, true, s.drawn_first, s.caster_instances);
  }
  ~Tables() {
    for (gfx::BufferResource* b : all())
      gfx::destroy_buffer(device, *b);
  }
  Tables(const Tables&) = delete;
  Tables& operator=(const Tables&) = delete;

  std::vector<gfx::BufferResource*> all() {
    std::vector<gfx::BufferResource*> list = {&instances, &bounds,        &clusters, &counts, &blas,
                                              &words,     &keep,          &cut,      &key_block,
                                              &slots,     &records,       &keys,     &references,
                                              &own_addresses};
    for (u32 c = 0; c < class_count; ++c) {
      ClassTables& t = classes[c];
      for (gfx::BufferResource* b :
           {&t.owners, &t.stamps, &t.free_list, &t.misses, &t.miss_records, &t.miss_destinations,
            &t.reference_keys, &t.scratch, &t.args, &t.block})
        list.push_back(b);
    }
    return list;
  }
  void make(gfx::BufferResource& b, u64 bytes) {
    constexpr gfx::BufferUsage k_usage =
        gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress |
        gfx::BufferUsage::Indirect;
    REQUIRE_MESSAGE(gfx::create_buffer(device, std::max<u64>(bytes, 16), k_usage, true, b, &error),
                    error);
    std::memset(b.mapped, 0xcd, static_cast<usize>(b.size));
  }

  // The frame as the emit pass leaves it. `order` shuffles everything the atomics order: an
  // instance's references inside its run, the misses in their lists, the pending references, and
  // which slot a resident structure stands in. `past` says the ranges cut the frame, so the blocks'
  // sums the search reads are the kept ones.
  void fill(const History& history, u32 order, bool past) {
    std::mt19937 rng(order);
    for (gfx::BufferResource* b : all())
      std::memset(b->mapped, 0xcd, static_cast<usize>(b->size));
    std::memset(clusters.mapped, 0, static_cast<usize>(clusters.size));
    std::memcpy(bounds.mapped, scene.spheres.data(), scene.spheres.size() * sizeof(Vec4));
    for (u64 a = 0; a < u64{own} + scene.room.room; ++a)
      mapped<u64>(own_addresses)[a] = k_own_addresses + a * k_own_stride;
    fill_instances(rng, past);
    gfx::ClusterKeepTables k;
    k.eye = scene.eye;
    k.mesh_bounds = scene.bounds ? bounds.address : 0;
    k.keys = counts.address + gfx::cluster_ranges_keys_offset(n);
    k.cut = cut.address;
    k.histograms = cut.address + 64;
    k.slot_count = n;
    std::memcpy(keep.mapped, &k, sizeof(k));
    fill_classes(history, rng);
    fill_references(rng);
  }

  void fill_instances(std::mt19937& rng, bool past) {
    const u32 groups = gfx::cluster_ranges_groups(n);
    u32* c = mapped<u32>(counts);
    u32* block_sums = c + 3 * n;
    u32* kept_sums = block_sums + 2 * groups;
    u32* sums = past ? kept_sums : block_sums;
    for (u32 g = 0; g < 2 * groups; ++g)
      sums[g] = 0;
    c[gfx::cluster_ranges_drop_args(n) / sizeof(u32) + 6] = past ? 1u : 0u;
    dense_key.assign(refs, 0u);
    u32 total[2] = {0, 0};
    for (u32 i = 0; i < n; ++i) {
      const Scene::Instance& instance = scene.instances[i];
      std::memcpy(static_cast<void*>(mapped<gfx::InstanceDesc>(instances) + i), &instance.desc,
                  sizeof(instance.desc));
      const u32 drawn = static_cast<u32>(instance.drawn.size());
      const u32 casters = static_cast<u32>(instance.casters.size());
      const u32 kind = instance.cached ? 1u : 0u;
      c[i] = drawn;
      c[n + i] = casters;
      c[2 * n + i] = total[kind];
      sums[2 * (i / gfx::k_cluster_ranges_block) + kind] += drawn + casters;
      const u64 base = instance.cached ? references.address : own_addresses.address;
      write_blas(i, scene.caster_instances ? drawn : drawn + casters, base + u64{total[kind]} * 8);
      write_blas(n + i, casters, base + u64{total[kind] + drawn} * 8);
      if (instance.cached) {
        std::vector<u32> run = instance.drawn;
        std::shuffle(run.begin(), run.end(), rng);
        std::copy(run.begin(), run.end(), dense_key.begin() + total[1]);
        run = instance.casters;
        std::shuffle(run.begin(), run.end(), rng);
        std::copy(run.begin(), run.end(), dense_key.begin() + total[1] + drawn);
      }
      total[kind] += drawn + casters;
    }
  }
  void write_blas(u32 record, u32 count, u64 address) {
    const u32 head[2] = {count, 8};
    u8* at = mapped<u8>(blas) + u64{record} * gfx::k_cluster_blas_record_bytes;
    std::memcpy(at, head, sizeof(head));
    std::memcpy(at + sizeof(head), &address, sizeof(address));
  }

  void fill_classes(const History& history, std::mt19937& rng) {
    std::fill_n(mapped<u32>(keys), scene.keys(), gfx::k_cluster_cache_empty);
    for (u32 c = 0; c < class_count; ++c) {
      ClassTables& t = classes[c];
      const u32 slot_count = scene.room.slots[c] + 1;
      std::fill_n(mapped<u32>(t.owners), slot_count, gfx::k_cluster_cache_empty);
      std::fill_n(mapped<u32>(t.scratch), gfx::k_cluster_cache_scratch_words, 0u);
      std::vector<u32> free_slots;
      for (u32 slot = 1; slot < slot_count; ++slot)
        free_slots.push_back(slot);
      std::shuffle(free_slots.begin(), free_slots.end(), rng);
      for (const Resident& r : history) {
        if (scene.class_of(r.key) != c || free_slots.empty()) continue;
        const u32 slot = free_slots.back();
        free_slots.pop_back();
        mapped<u32>(t.owners)[slot] = r.key;
        mapped<u32>(t.stamps)[slot] = k_frame - r.age;
        mapped<u32>(keys)[r.key] = slot;
      }
      gfx::ClusterCacheTables b;
      b.keys = keys.address;
      b.owners = t.owners.address;
      b.stamps = t.stamps.address;
      b.free_list = t.free_list.address;
      b.misses = t.misses.address;
      b.miss_records = t.miss_records.address;
      b.miss_destinations = t.miss_destinations.address;
      b.references = references.address;
      b.reference_keys = t.reference_keys.address;
      b.scratch = t.scratch.address;
      b.slot_base = k_slot_base[c];
      b.args = t.args.address;
      b.slot_stride = k_slot_stride[c];
      b.slot_count = slot_count;
      b.reference_capacity = refs;
      if (class_count == 2) b.other = classes[1 - c].block.address;
      b.class_index = c;
      std::memcpy(t.block.mapped, &b, sizeof(b));
    }
  }

  // Every reference as `emit_cached` handles it, in a shuffled order.
  void fill_references(std::mt19937& rng) {
    u32* w = mapped<u32>(words);
    std::fill_n(w, gfx::k_cluster_record_count_words, 0u);
    w[0] = w[1] = own;
    w[4] = w[5] = refs;
    std::vector<u32> order(refs);
    for (u32 i = 0; i < refs; ++i)
      order[i] = i;
    std::shuffle(order.begin(), order.end(), rng);
    u32 pending[2] = {0, 0};
    for (const u32 dense : order) {
      const u32 key = dense_key[dense];
      const u32 c = scene.class_of(key);
      ClassTables& t = classes[c];
      u32& value = mapped<u32>(keys)[key];
      if (value < gfx::k_cluster_cache_frame) {
        mapped<u32>(t.stamps)[value] = k_frame;
        mapped<u64>(references)[dense] = k_slot_base[c] + u64{value} * k_slot_stride[c];
        continue;
      }
      mapped<u64>(references)[dense] = key;
      mapped<u32>(t.reference_keys)[pending[c]++] = dense;
      if (value == gfx::k_cluster_cache_claim) continue;
      value = gfx::k_cluster_cache_claim;
      ++w[6];
      u32* scratch = mapped<u32>(t.scratch);
      ++scratch[gfx::k_cluster_cache_scratch_claimed];
      const bool caster = key % gfx::k_cluster_cache_forms == k_caster_form;
      const u32 at = caster ? refs - 1 - scratch[gfx::k_cluster_cache_scratch_casters]++
                            : scratch[gfx::k_cluster_cache_scratch_drawn]++;
      const u32 miss[4] = {key, key / gfx::k_cluster_cache_forms,
                           key | gfx::k_cluster_cache_geometry, 0u};
      std::memcpy(mapped<u32>(t.misses) + u64{at} * 4, miss, sizeof(miss));
    }
    for (u32 c = 0; c < class_count; ++c)
      mapped<u32>(classes[c].args)[gfx::k_cluster_cache_args_pending] = pending[c];
  }

  // What the passes write, to compare two runs or to start one again.
  std::vector<std::vector<u8>> snapshot() {
    std::vector<std::vector<u8>> bytes;
    for (gfx::BufferResource* b : all())
      bytes.emplace_back(mapped<u8>(*b), mapped<u8>(*b) + b->size);
    return bytes;
  }
  void restore(const std::vector<std::vector<u8>>& bytes) {
    usize at = 0;
    for (gfx::BufferResource* b : all()) {
      std::memcpy(b->mapped, bytes[at].data(), bytes[at].size());
      ++at;
    }
  }
};

// The passes of one module: the base's scan, eviction and references, its own assign pass, and,
// keyed, the open pass and the six.
struct Passes {
  gfx::ShaderModuleHandle shader = {};
  gfx::ComputePipeline scan, evict, assign, references, open, keyed[6];
  bool is_keyed = false;

  void create(const gfx::Device& device, const unsigned char* spirv, usize bytes, bool with_key) {
    std::string error;
    is_keyed = with_key;
    shader = gfx::create_shader_module(device, spirv, bytes, &error);
    REQUIRE_MESSAGE(shader.valid(), error);
    const auto make = [&](const char* name, gfx::ComputePipeline& out) {
      REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, shader, name, {},
                                                   sizeof(gfx::ClusterRecordParams), out, &error),
                      std::string(name) << ": " << error);
    };
    make("cache_scan_main", scan);
    make("cache_evict_main", evict);
    make(with_key ? "cache_assign_keyed_main" : "cache_assign_main", assign);
    make("cache_references_main", references);
    if (!with_key) return;
    make("cache_key_open_main", open);
    const char* names[6] = {"cache_key_prepare_main", "cache_key_ranges_main",
                            "cache_key_rank_main",    "cache_key_count_main",
                            "cache_key_cut_main",     "cache_key_apply_main"};
    for (u32 p = 0; p < 6; ++p)
      make(names[p], keyed[p]);
  }
  void destroy(const gfx::Device& device) {
    for (gfx::ComputePipeline* p : {&scan, &evict, &assign, &references})
      gfx::destroy_compute_pipeline(device, *p);
    if (is_keyed) {
      gfx::destroy_compute_pipeline(device, open);
      for (gfx::ComputePipeline& p : keyed)
        gfx::destroy_compute_pipeline(device, p);
    }
    gfx::destroy_shader_module(device, shader);
  }

  static void bind(gfx::CommandList cb, const gfx::ComputePipeline& pipeline,
                   const gfx::ClusterRecordParams& params) {
    barrier(cb);
    cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
    cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(params), &params);
  }

  // The base's order: the scans, the keyed passes, the evictions, the assign passes, first class
  // first, then the references. A stage a class, sized as the emit pass's args size it: the slot
  // walks by the slots and only with a miss, the assign pass of the first class by every miss.
  void run(Tables& t, bool with_scan, bool with_rest) const {
    std::string error;
    const u32* words = mapped<u32>(t.words);
    const u32 misses = words[6];
    const auto each_class = [&](gfx::CommandList cb, const gfx::ComputePipeline& pipeline,
                                const auto& threads) {
      for (u32 c = 0; c < t.class_count; ++c) {
        const u32 count = threads(c);
        if (count == 0) continue;
        gfx::ClusterRecordParams params = t.params;
        params.cache = t.classes[c].block.address;
        bind(cb, pipeline, params);
        cb.dispatch((count + 63) / 64, 1, 1);
      }
    };
    const auto slot_threads = [&](u32 c) { return misses == 0 ? 0u : t.scene.room.slots[c] + 1; };
    const auto miss_threads = [&](u32 c) {
      return c == 0 ? misses
                    : mapped<u32>(t.classes[c].scratch)[gfx::k_cluster_cache_scratch_claimed];
    };
    const auto pending_threads = [&](u32 c) {
      return mapped<u32>(t.classes[c].args)[gfx::k_cluster_cache_args_pending];
    };
    REQUIRE(gfx::submit_immediate(
        t.device,
        [&](gfx::CommandList cb) {
          if (with_scan) each_class(cb, scan, slot_threads);
          if (with_rest && is_keyed) {
            const gfx::ClusterRecordParams params =
                gfx::cluster_cache_key_params(t.params, t.key_block.address);
            bind(cb, open, params);
            cb.dispatch(1, 1, 1);
            for (u32 p = 0; p < 6; ++p) {
              bind(cb, keyed[p], params);
              cb.dispatch_indirect(
                  t.key_block.buffer,
                  gfx::cluster_cache_key_args(static_cast<gfx::ClusterCacheKeyPass>(p)));
            }
          }
          if (with_rest) {
            each_class(cb, evict, slot_threads);
            each_class(cb, assign, miss_threads);
            each_class(cb, references, pending_threads);
          }
          barrier(cb);
        },
        &error));
  }
};

// What every reference ended at: per key, 1 for a structure and 0 for the inactive one. Counts in
// `wrong` every reference whose address is not one of its own key's structure.
std::vector<u8> outcome(const Tables& t, u32& wrong) {
  constexpr u8 k_unseen = 0xff;
  std::vector<u8> kept(t.scene.keys(), k_unseen);
  const u32* words = mapped<u32>(t.words);
  const auto record_key = [](const gfx::BufferResource& records, u64 record) {
    u32 id = 0;
    std::memcpy(&id, mapped<u8>(records) + record * gfx::k_cluster_build_record_bytes, sizeof(id));
    return id & k_key_mask;
  };
  for (u32 dense = 0; dense < t.refs; ++dense) {
    const u32 key = t.dense_key[dense];
    const u32 c = t.scene.class_of(key);
    const u64 address = mapped<u64>(t.references)[dense];
    u8 has = 0;
    if (address != k_slot_base[c]) {
      has = 1;
      const u64 end = k_slot_base[c] + u64{t.scene.room.slots[c] + 1} * k_slot_stride[c];
      if (address > k_slot_base[c] && address < end) {
        const u64 slot = (address - k_slot_base[c]) / k_slot_stride[c];
        if (mapped<u32>(t.classes[c].owners)[slot] != key ||
            mapped<u32>(t.classes[c].stamps)[slot] != k_frame ||
            mapped<u32>(t.keys)[key] != slot)
          ++wrong;
      } else {
        const u64 record = (address - k_own_addresses) / k_own_stride;
        if (address < k_own_addresses || record < t.own || record >= words[0]) {
          ++wrong;
        } else if (record_key(t.records, record) != key) {
          ++wrong;
        }
      }
    }
    if (kept[key] != k_unseen && kept[key] != has) ++wrong;  // one structure, two answers
    kept[key] = has;
  }
  // The builds into the slots: each record is its slot's owner's.
  for (u32 c = 0; c < t.class_count; ++c) {
    const ClassTables& tables = t.classes[c];
    const u32 assigned = mapped<u32>(tables.scratch)[gfx::k_cluster_cache_scratch_assigned];
    for (u32 b = 0; b < assigned; ++b) {
      const u64 slot =
          (mapped<u64>(tables.miss_destinations)[b] - k_slot_base[c]) / k_slot_stride[c];
      if (slot == 0 || slot > t.scene.room.slots[c] ||
          mapped<u32>(tables.owners)[slot] != record_key(tables.miss_records, b))
        ++wrong;
    }
  }
  for (u8& k : kept)
    if (k == k_unseen) k = 0;
  return kept;
}

// Each distinct key the frame references, in key order, and some it does not.
std::vector<u32> referenced_keys(const Scene& s) {
  std::vector<u32> keys;
  for (const Scene::Instance& i : s.instances) {
    if (!i.cached) continue;
    keys.insert(keys.end(), i.drawn.begin(), i.drawn.end());
    keys.insert(keys.end(), i.casters.begin(), i.casters.end());
  }
  std::sort(keys.begin(), keys.end());
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
  return keys;
}

// Five caches a frame could start from: nothing, whatever filled it first, only casters, only what
// the rule would drop, and structures this frame does not draw, of every age.
std::vector<std::pair<const char*, History>> histories(const Scene& s, const std::vector<u8>& kept,
                                                       u32 seed) {
  std::mt19937 rng(seed);
  std::vector<u32> referenced = referenced_keys(s);
  std::shuffle(referenced.begin(), referenced.end(), rng);
  std::vector<std::pair<const char*, History>> out(5);
  out[0].first = "nothing resident";
  out[1].first = "full of what the frame draws";
  out[2].first = "only casters";
  out[3].first = "only what is dropped";
  out[4].first = "strangers and some of the frame's";
  for (const u32 key : referenced) {
    out[1].second.push_back({key, 1});
    if (key % gfx::k_cluster_cache_forms == k_caster_form) out[2].second.push_back({key, 2});
    if (kept[key] == 0) out[3].second.push_back({key, 1});
  }
  for (u32 key = 1; key < s.keys(); key += gfx::k_cluster_cache_forms) {  // a form nothing here has
    out[4].second.push_back({key, 1 + static_cast<u32>(rng() % 90)});
    if (key / gfx::k_cluster_cache_forms % 3 == 0 && key / 4 < referenced.size())
      out[4].second.push_back({referenced[key / 4], 5});
  }
  return out;
}

struct Modules {
  Passes base, search, runs;
  void create(const gfx::Device& device) {
    base.create(device, shaders::k_clas_records_spirv, shaders::k_clas_records_spirv_size, false);
    search.create(device, shaders::k_clas_records_cache_keyed_spirv,
                  shaders::k_clas_records_cache_keyed_spirv_size, true);
    runs.create(device, shaders::k_clas_records_cache_keyed_runs_spirv,
                shaders::k_clas_records_cache_keyed_runs_spirv_size, true);
  }
  void destroy(const gfx::Device& device) {
    base.destroy(device);
    search.destroy(device);
    runs.destroy(device);
  }
};

// `s` over every history in two orders through both keyed modules: each run's kept set, cut and
// words are the rule's. Returns how many runs there were.
u32 check_frames(const gfx::Device& device, const Modules& modules, const Scene& s,
                 const std::string& label) {
  std::vector<u8> kept;
  const gfx::RtCacheKeepResult rule = s.expected(kept);
  Tables t(device, s);
  u32 runs = 0;
  const auto starts = histories(s, kept, 3u);
  for (const Passes* passes : {&modules.search, &modules.runs}) {
    for (usize h = 0; h < starts.size(); ++h) {
      for (u32 order = 0; order < 2; ++order) {
        // Every other frame is one the ranges cut, so its sums are the kept ones.
        t.fill(starts[h].second, 100 + order, (h + order) % 2 != 0);
        passes->run(t, true, true);
        ++runs;
        CAPTURE(label);
        CAPTURE(starts[h].first);
        CAPTURE(order);
        CAPTURE(std::string(passes == &modules.runs ? "marks" : "search"));
        u32 wrong = 0;
        const std::vector<u8> got = outcome(t, wrong);
        CHECK(wrong == 0);
        u32 differing = 0;
        for (usize k = 0; k < got.size(); ++k)
          differing += got[k] != kept[k] ? 1u : 0u;
        CHECK(differing == 0);
        gfx::ClusterCacheKeyBlock block;
        std::memcpy(static_cast<void*>(&block), t.key_block.mapped, sizeof(block));
        CHECK(block.cut == rule.cut);
        CHECK(block.room == s.room.room);
        CHECK((block.args[0] != 0) == rule.is_short);
        if (rule.is_short) {
          CHECK(block.references == t.refs);
          for (u32 c = 0; c < 2; ++c) {
            CHECK(block.slots[c] == s.room.slots[c]);
            CHECK(block.wanted[c] == rule.wanted[c]);
            CHECK(block.kept[c] == rule.kept[c]);
          }
        }
        const u32* w = mapped<u32>(t.words);
        CHECK(w[0] == t.own + rule.placed);
        CHECK(w[1] == t.own + rule.overflow);
        CHECK(w[8] == rule.overflow);
        CHECK(w[11] == rule.unbuilt);
      }
    }
  }
  return runs;
}

// Slots and room for `share` of what the scene wants, two thirds of it slots.
void give(Scene& s, u32 numerator, u32 denominator) {
  std::vector<u8> kept;
  s.room = {{0, 0}, 0};
  const gfx::RtCacheKeepResult all = s.expected(kept);
  for (u32 c = 0; c < 2; ++c)
    s.room.slots[c] = all.wanted[c] * numerator / denominator * 2 / 3;
  s.room.room = (all.wanted[0] + all.wanted[1]) * numerator / denominator / 3;
}

}  // namespace

TEST_CASE("clas records: a short cache keeps what rt_cache_keep keeps, whatever it held") {
  // **The guarantee** (R190): the references of one frame, handed over in two orders and over five
  // caches — empty, full of what the frame draws, only its casters, only what the rule drops, and
  // strangers of every age — end at the same structures, `gfx::rt_cache_keep`'s, key for key, with
  // the cut and the four words that are the scene's (0, 1, 8 and 11). Every reference that has a
  // structure has its own key's, in a slot stamped this frame or in the frame's own set. 2,600
  // instances over 40 meshes that share their structures, one run past two whole blocks of
  // references; one slot class and two; the casters in their instance's structure and in structures
  // of their own; both layouts of the key; the spheres and without them; from almost nothing to
  // almost enough. Both ways from a reference to its rank.
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  Modules modules;
  modules.create(device);
  u32 runs = 0;
  u32 kept_some = 0;
  for (const bool two_classes : {false, true}) {
    for (const bool caster_instances : {false, true}) {
      Scene s = city(2600, 190u + (two_classes ? 1u : 0u), two_classes, caster_instances);
      for (const u32 tenths : {1u, 6u, 9u}) {
        give(s, tenths, 10);
        s.drawn_first = tenths != 6;
        s.bounds = tenths != 9 || !two_classes;
        std::vector<u8> kept;
        const gfx::RtCacheKeepResult rule = s.expected(kept);
        REQUIRE(rule.is_short);
        kept_some += rule.kept[0] + rule.kept[1] != 0 ? 1u : 0u;
        runs += check_frames(device, modules, s,
                             std::string(two_classes ? "two classes, " : "one class, ") +
                                 (caster_instances ? "caster records, " : "") +
                                 std::to_string(tenths) + " tenths");
      }
    }
  }
  CHECK(kept_some >= 10);  // or the cases compare nothing with nothing
  MESSAGE(runs << " short frames: the keyed passes keep rt_cache_keep's set in every one");
  modules.destroy(device);
  device.destroy();
}

TEST_CASE("clas records: a frame that is not short goes through the keyed assign pass unchanged") {
  // The passes after the open one dispatch nothing, and the keyed assign pass then writes
  // `cache_assign_main`'s tables byte for byte: every slot, key, stamp, record, destination,
  // reference and count. From one scan's tables, so that the free list's order, which is the
  // atomics', is one; over a cache with nothing to evict, for the same reason. A frame that fits
  // the slots, and one whose misses overflow into the frame's own set, which has exactly the room.
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  Modules modules;
  modules.create(device);
  for (const bool two_classes : {false, true}) {
    for (const bool overflow : {false, true}) {
      Scene s = city(1500, 42u, two_classes, false);
      std::vector<u8> kept;
      const gfx::RtCacheKeepResult all = s.expected(kept);
      u32 past = 0;
      for (u32 c = 0; c < 2; ++c) {
        const u32 spare = two_classes || c == 0 ? 9u : 0u;
        s.room.slots[c] = overflow ? all.wanted[c] / 2 : all.wanted[c] + spare;
        if (overflow) past += all.wanted[c] - s.room.slots[c];
      }
      s.room.room = overflow ? past : 7u;
      const gfx::RtCacheKeepResult rule = s.expected(kept);
      REQUIRE_FALSE(rule.is_short);
      CHECK((rule.placed != 0) == overflow);
      // A quarter of the structures the frame draws are resident, and nothing else is.
      History some;
      const std::vector<u32> referenced = referenced_keys(s);
      for (usize k = 0; k < referenced.size(); k += 4)
        some.push_back({referenced[k], 3});
      Tables t(device, s);
      t.fill(some, 11u, false);
      modules.base.run(t, true, false);
      const auto scanned = t.snapshot();
      modules.base.run(t, false, true);
      const auto base = t.snapshot();
      u32 wrong = 0;
      CHECK(outcome(t, wrong) == kept);
      CHECK(wrong == 0);
      for (const Passes* passes : {&modules.search, &modules.runs}) {
        t.restore(scanned);
        passes->run(t, false, true);
        const auto keyed = t.snapshot();
        const std::vector<gfx::BufferResource*> buffers = t.all();
        for (usize b = 0; b < buffers.size(); ++b) {
          if (buffers[b] == &t.key_block) continue;  // the open pass's own
          CAPTURE(b);
          CHECK(keyed[b] == base[b]);
        }
        gfx::ClusterCacheKeyBlock block;
        std::memcpy(static_cast<void*>(&block), t.key_block.mapped, sizeof(block));
        CHECK(block.cut == gfx::k_rt_cache_ranks);
        for (u32 p = 0; p < gfx::k_cluster_cache_key_passes; ++p)
          CHECK(block.args[3 * p] == 0);
      }
    }
  }
  modules.destroy(device);
  device.destroy();
}

TEST_CASE("clas records: an instance larger than the cache and the room, first by rank, keeps "
          "nothing") {
  // What the page says of the rule: the prefix stops at the nearest instance when it alone does not
  // fit, whatever is behind it and whatever was resident. The far mesh of 3,000 clusters is put at
  // the eye and the slots and the room are under it.
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  Modules modules;
  modules.create(device);
  Scene s = city(1200, 7u, false, false);
  Scene::Instance& giant = s.instances[600];
  REQUIRE(giant.drawn.size() == 3000);
  giant.desc.cell = s.eye.cell;
  giant.desc.rows[0].w = s.eye.local.x;
  giant.desc.rows[1].w = s.eye.local.y;
  giant.desc.rows[2].w = s.eye.local.z;
  s.room = {{1500, 0}, 1000};
  std::vector<u8> kept;
  const gfx::RtCacheKeepResult rule = s.expected(kept);
  REQUIRE(rule.is_short);
  CHECK(rule.kept[0] < 100);  // at most what is as near as the giant
  check_frames(device, modules, s, "a giant at the eye");
  modules.destroy(device);
  device.destroy();
}
