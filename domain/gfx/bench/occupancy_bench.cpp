// What a thread's live state costs, measured in a bottle (roadmap R286;
// docs/experiments/occupancy-reference-loads.md). Three kinds of work a frame is made of —
// arithmetic, dependent reads through a buffer larger than the caches, and ray queries against a
// real top-level structure — each in a form with little state alive across its costly step and a
// form with much, the instructions the same (shaders/occupancy_common.slang says how). Per variant
// the bench times every dispatch with `gfx::GpuTimer` and, at the end of the run, prints one line
// with the GPU milliseconds and, under ENGINE_PIPELINE_STATISTICS=1, the driver's register count
// for that pipeline, which is what sets how many warps an SM holds.
//
//   engine_gfx_bench --filter=gfx.occupancy.rays/1 --min-time=2000
//
// The variants of each registration: 0 few and 1 many at the load's own live values (76 for the
// arithmetic, 88 for the reads, 60 for the rays: each many form near 168 registers), 2 few and 3
// many at 150; the arithmetic alone has 4 to 6, its many form at 12, 25 and 54 values (the sweep
// of its warps between 48 and 12, for the watts against the issue rate). The CTest smoke run is
// small (a few thousand threads, a 4 MB buffer, a four-instance structure); the gigabyte buffer and
// the long steps are the measured run's alone. A device with no Vulkan driver skips the whole bench
// with a line, and one without ray queries skips the ray loads.
//
// R290 adds four registrations, each under the control that moves occupancy without changing the
// code (occupancy_common.slang, OCCUPANCY_CAPPED: the same entry compiled with a groupshared array
// that leaves room for 48 or for 12 warps an SM): `gfx.occupancy.icache` (the hot path too large
// for the instruction cache, four steps of its footprint, variant 10 * (step + 1) + 0 at 48 warps
// and
// + 1 at 12; its line in the report numbers the form 2 * step + 0 or 1), and `gfx.occupancy.near`
// (dependent reads the L2 holds), `gfx.occupancy.diverge` (four materials and 0 to 3 rays a pixel)
// and `gfx.occupancy.coherent` (sun rays against a structure larger than the L2), each variant 0 at
// 48 warps and 1 at 12. Under ENGINE_PIPELINE_STATISTICS=1 the line also carries the driver's
// binary size and shared memory.
//
// R430 adds `gfx.occupancy.corners` (shaders/occupancy_corners.slang): the bounce cache's own read,
// `gi_read_face`, over a table laid out as the cache is and larger than the L2, at the resolve's 12
// warps. Its variant is 10 * levels + form: /10, /14 and /18 read one level with its corners in
// turn, four and eight together, /30, /34 and /38 three levels the same way. The line's `live` is
// the form. The smoke run also holds that every form returns form 0's words, bit for bit; the
// measured run's words stay on the card and are not compared.
#include <core/base/assert.h>
#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/gfx/acceleration.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/device.h>
#include <domain/gfx/frame.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <foundation/bench/bench.h>

#include <test_paths.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <shaders/occupancy_corners.spv.h>
#include <shaders/occupancy_icache_k1024.spv.h>
#include <shaders/occupancy_icache_k256.spv.h>
#include <shaders/occupancy_icache_k64.spv.h>
#include <shaders/occupancy_loads.spv.h>
#include <shaders/occupancy_rays.spv.h>
#include <string>
#if ENGINE_GFX_BENCH_ICACHE_4096
#include <shaders/occupancy_icache_k4096.spv.h>
#endif

using namespace engine;

namespace {

// Mirrors LoadPush in shaders/occupancy_common.slang.
struct LoadPush {
  u64 out = 0;
  u64 data = 0;
  u32 mask = 0;
  u32 steps = 0;
  u32 scene = 0;
  u32 salt = 0;
  f32 extent = 0.0f;
  u32 threads = 0;
  u32 near_mask = 0;
  u32 scene_large = 0;
  f32 extent_large = 0.0f;
  u32 pad = 0;
};
static_assert(sizeof(LoadPush) == 56);

enum Kind : u32 {
  k_arith = 0,
  k_reads = 1,
  k_rays = 2,
  k_icache = 3,
  k_near = 4,
  k_diverge = 5,
  k_coherent = 6,
  k_corners = 7,
  k_kinds = 8
};
constexpr const char* k_kind_names[k_kinds] = {"arith", "reads",   "rays",     "icache",
                                               "near",  "diverge", "coherent", "corners"};

// The SPIR-V modules. The instruction kind has one a step (its hot path is the module).
enum Module : u32 {
  m_loads,
  m_rays,
  m_icache_64,
  m_icache_256,
  m_icache_1024,
  m_icache_4096,
  m_corners,
  k_modules
};
struct Spirv {
  const unsigned char* bytes;
  usize size;
  const char* name;
};
const Spirv k_spirv[k_modules] = {
    {shaders::k_occupancy_loads_spirv, shaders::k_occupancy_loads_spirv_size, "occupancy_loads"},
    {shaders::k_occupancy_rays_spirv, shaders::k_occupancy_rays_spirv_size, "occupancy_rays"},
    {shaders::k_occupancy_icache_k64_spirv, shaders::k_occupancy_icache_k64_spirv_size,
     "occupancy_icache_k64"},
    {shaders::k_occupancy_icache_k256_spirv, shaders::k_occupancy_icache_k256_spirv_size,
     "occupancy_icache_k256"},
    {shaders::k_occupancy_icache_k1024_spirv, shaders::k_occupancy_icache_k1024_spirv_size,
     "occupancy_icache_k1024"},
#if ENGINE_GFX_BENCH_ICACHE_4096
    {shaders::k_occupancy_icache_k4096_spirv, shaders::k_occupancy_icache_k4096_spirv_size,
     "occupancy_icache_k4096"},
#else
    {nullptr, 0, "occupancy_icache_k4096"},  // built with ENGINE_GFX_BENCH_ICACHE_4096=ON
#endif
    {shaders::k_occupancy_corners_spirv, shaders::k_occupancy_corners_spirv_size,
     "occupancy_corners"}};
constexpr bool k_module_rays[k_modules] = {false, true, false, false, false, false, false};

// One variant: its entry point and module; `live`, the K of R286's loads
// (shaders/occupancy_*.slang), the instruction kind's copies or the corners kind's form (its
// pipelines' `gfx::k_spec_gi_corners`: 0, 4 or 8); whether the form keeps its K values alive across
// the step; and the warps an SM the control leaves room for (0: no control, R286's forms).
struct Variant {
  const char* entry;
  Module module;
  u32 live;
  bool alive;
  u32 cap;
};
// Forms 4 to 6 are the arithmetic's sweep alone (occupancy_loads.slang); R286's other loads have 0
// to 3; the instruction kind has eight, its four steps at 48 and at 12 warps; R290's other kinds
// two; the corners kind six, its three forms at one level and at three.
constexpr u32 k_forms = 8;
constexpr Variant k_variants[k_kinds][k_forms] = {
    {{"arith_few", m_loads, 76, false, 0},
     {"arith_many", m_loads, 76, true, 0},
     {"arith_few_most", m_loads, 150, false, 0},
     {"arith_most", m_loads, 150, true, 0},
     {"arith_sweep_a", m_loads, 12, true, 0},
     {"arith_sweep_b", m_loads, 25, true, 0},
     {"arith_sweep_c", m_loads, 54, true, 0}},
    {{"reads_few", m_loads, 88, false, 0},
     {"reads_many", m_loads, 88, true, 0},
     {"reads_few_most", m_loads, 150, false, 0},
     {"reads_most", m_loads, 150, true, 0}},
    {{"rays_few", m_rays, 60, false, 0},
     {"rays_many", m_rays, 60, true, 0},
     {"rays_few_most", m_rays, 150, false, 0},
     {"rays_most", m_rays, 150, true, 0}},
    {{"icache_w48", m_icache_64, 64, false, 48},
     {"icache_w12", m_icache_64, 64, false, 12},
     {"icache_w48", m_icache_256, 256, false, 48},
     {"icache_w12", m_icache_256, 256, false, 12},
     {"icache_w48", m_icache_1024, 1024, false, 48},
     {"icache_w12", m_icache_1024, 1024, false, 12},
     {"icache_w48", m_icache_4096, 4096, false, 48},
     {"icache_w12", m_icache_4096, 4096, false, 12}},
    {{"near_w48", m_loads, 0, false, 48}, {"near_w12", m_loads, 0, false, 12}},
    {{"diverge_w48", m_rays, 0, false, 48}, {"diverge_w12", m_rays, 0, false, 12}},
    {{"coherent_w48", m_rays, 0, false, 48}, {"coherent_w12", m_rays, 0, false, 12}},
    {{"corners_one", m_corners, 0, false, 12},
     {"corners_one", m_corners, 4, false, 12},
     {"corners_one", m_corners, 8, false, 12},
     {"corners_three", m_corners, 0, false, 12},
     {"corners_three", m_corners, 4, false, 12},
     {"corners_three", m_corners, 8, false, 12}}};
// The forms of the corners kind at one number of levels.
constexpr u32 k_corner_forms = 3;
// The copies a thread walks at every step of the instruction kind in the measured run: `steps`
// rounds of K copies, so the work is the same and only the hot path's footprint moves. A step of
// 16,384 copies was built and dropped (2026-12-11): the driver took 43 minutes and 42 GB to create
// one of its pipelines (docs/experiments/occupancy-reference-loads.md).
constexpr u32 k_icache_copies = 16384;
// The largest step a run creates unless ENGINE_OCCUPANCY_LARGE=1 asks for the rest (run_load).
constexpr u32 k_icache_default_copies = 256;

// How big a run is: the smoke run's sizes keep CTest short and under 256 MB of the device.
struct Sizes {
  u32 threads;
  u32 data_log2;       // the reads' buffer holds 2^data_log2 words
  u32 near_log2;       // the cached reads' working set, 2^near_log2 words of that buffer
  u32 steps[k_kinds];  // the instruction kind's measured rounds are k_icache_copies / K (run)
  u32 tile_quads;      // one bottom-level tile is tile_quads^2 quads
  u32 instances_side;  // the top level is side^2 instances of it
  u32 large_quads;     // the large structure: side^2 distinct tiles of large_quads^2 quads each
  u32 large_side;
  // Dispatches a submit: back to back inside one timed zone, so the card is not idle between them
  // while the host waits (the watts are read over the run); a dispatch's time is the zone's share.
  u32 per_submit;
  u32 corners_log2;      // the corners' table holds 2^corners_log2 cells, 36 bytes each
  f32 corners_extent_m;  // the side of the ground whose cells fill about three tenths of it
};

Sizes run_sizes() {
  if (bench::smoke_mode())
    return Sizes{1u << 13, 20, 16, {64, 16, 1, 1, 16, 1, 1, 2}, 16, 2, 16, 2, 1, 16, 16.0f};
  // 2^21 threads are eight full waves of 48 warps on the 170 SMs of an RTX 5090; a gigabyte of
  // words is ten times its L2, 16 MiB a sixth of it. The steps put each load at several
  // milliseconds there. The large structure is 64 distinct tiles of 64,800 triangles (u16 indices
  // cap a tile's vertices at 65,536), 4.1 M triangles in one bottom level. The corners' table is
  // 1.1 GiB; what counts is the part a read can touch, about 270 MiB of it at one level, nearly
  // three times the L2. Its twelve rounds are 25 M level reads at one level, about what a walked
  // frame's resolve makes at 3840 x 2160 (3.2 to 3.6 a pixel, gi-cache-read.md).
  return Sizes{1u << 21, 28, 22, {24576, 64, 96, 1, 1024, 64, 32, 12},
               64,       7,  180, 8, 4, 25, 360.0f};
}

constexpr f32 k_tile_size = 16.0f;
constexpr f32 k_tile_spacing = 12.0f;  // tiles overlap, as a forest's instances do

struct Load {
  bool tried = false;
  bool ok = false;
  gfx::ComputePipeline pipeline;
  f64 registers = -1.0;
  f64 local_bytes = -1.0;
  f64 binary_bytes = -1.0;
  f64 shared_bytes = -1.0;
  Vector<f64> gpu_ms;
  // The first and last dispatch on the system clock (Unix ms), so the card's own samples taken
  // beside the run (nvidia-smi, Nsight) can be cut into the variants' windows.
  i64 first_unix_ms = 0;
  i64 last_unix_ms = 0;
};

i64 unix_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

class Fixture {
 public:
  static Fixture& get() {
    static Fixture fixture;
    return fixture;
  }

  ~Fixture() {
    report();
    destroy();
  }
  ENGINE_NON_COPYABLE(Fixture);

  bool ready() const noexcept { return ready_; }
  // A device opened and something after it failed: a fault of the bench, not a machine without a
  // driver, so it fails the run rather than skipping it.
  bool opened() const noexcept { return opened_; }
  const std::string& why() const noexcept { return why_; }
  u32 threads() const noexcept { return sizes_.threads; }

  // The smoke run's check that a load wrote its output (occupancy_common.slang: one word a thread,
  // the end of a hash chain, which is zero once in 2^32). It asks nothing of the driver's register
  // choices or of a time, so no driver and no load on the card can turn it red; a load whose
  // dispatch, address or store went missing leaves the zeros this writes.
  void clear_output() noexcept {
    if (out_.mapped != nullptr) std::memset(out_.mapped, 0, u64{sizes_.threads} * sizeof(u32));
  }
  u32 output_written() const noexcept {
    if (out_.mapped == nullptr) return 0;
    const u32* words = static_cast<const u32*>(out_.mapped);
    u32 written = 0;
    for (u32 i = 0; i < sizes_.threads; ++i)
      written += words[i] != 0 ? 1u : 0u;
    return written;
  }
  bool has_rays() const noexcept {
    return scene_ != gfx::BindlessSet::k_invalid_slot &&
           large_scene_ != gfx::BindlessSet::k_invalid_slot;
  }

  // The smoke run's check that a form of the corners' read returns form 0's words (R430): both run
  // with one salt, so their threads read the same places, and each word is a hash of the bits of
  // every sum the read returned. Not one word may differ. Bit 0 of a word says that every read of
  // its thread found its light: nine in ten must, or a table that was never filled would have the
  // forms agree about nothing. Form 0 is run against itself, which holds that the words repeat.
  bool corners_agree(u32 form) {
    const u32* words = static_cast<const u32*>(out_.mapped);
    if (words == nullptr) {
      why_ = "the output is not host-visible";
      return false;
    }
    Vector<u32> in_turn;
    in_turn.reserve(sizes_.threads);
    fixed_salt_ = 0x43000430u;
    bool ok = run(k_corners, form / k_corner_forms * k_corner_forms);
    for (u32 i = 0; ok && i < sizes_.threads; ++i)
      in_turn.push_back(words[i]);
    clear_output();
    ok = ok && run(k_corners, form);
    fixed_salt_ = 0;
    if (!ok) return false;
    u32 differ = 0;
    u32 lit = 0;
    for (u32 i = 0; i < sizes_.threads; ++i) {
      differ += words[i] != in_turn[i] ? 1u : 0u;
      lit += words[i] & 1u;
    }
    std::printf("occupancy corners/%u together=%u: %u of %u words differ from in turn, %u lit\n",
                form, k_variants[k_corners][form].live, differ, sizes_.threads, lit);
    if (differ == 0 && u64{lit} * 10 >= u64{sizes_.threads} * 9) return true;
    why_ = differ != 0 ? "a form's words are not form 0's" : "the reads found no light";
    return false;
  }

  // One dispatch of `kind`'s form, timed, waited for.
  bool run(Kind kind, u32 form) {
    Load& load = loads_[kind][form];
    if (kind == k_corners && !corners_filled_ && !fill_corners()) return false;
    if (!load.tried) make(kind, form);
    if (!load.ok) return false;
    const Variant& variant = k_variants[kind][form];
    LoadPush push;
    push.out = out_.address;
    push.data = data_.address;
    push.mask = static_cast<u32>((u64{1} << sizes_.data_log2) - 1);
    push.steps = kind == k_icache && !bench::smoke_mode() ? k_icache_copies / variant.live
                                                          : sizes_.steps[kind];
    push.scene = has_rays() ? scene_ : 0;
    push.salt = fixed_salt_ != 0 ? fixed_salt_ : salt_++;
    push.extent = extent_;
    if (kind == k_corners) {
      push.data = corners_.address;
      push.mask = (1u << sizes_.corners_log2) - 1;
      push.extent = sizes_.corners_extent_m;
    }
    push.threads = sizes_.threads;
    push.near_mask = static_cast<u32>((u64{1} << sizes_.near_log2) - 1);
    push.scene_large = has_rays() ? large_scene_ : 0;
    push.extent_large = large_extent_;
    gfx::CommandList cb = frames_.begin_frame();
    const u32 slot = frames_.slot();
    timer_.begin_frame(cb, slot);
    if (slot_owner_[slot] != nullptr) {
      const f64 ms = timer_.ms("load");
      if (ms > 0.0) slot_owner_[slot]->gpu_ms.push_back(ms / sizes_.per_submit);
    }
    slot_owner_[slot] = &load;
    // Each dispatch a pass of its own, writing what the one before wrote, so the graph puts a
    // barrier between them and each runs to its tail as a frame's pass does; the zone holds all.
    gfx::RenderGraph graph(device_);
    const gfx::RgBuffer rg_out = graph.import_buffer("occupancy out", out_);
    const gfx::RgBuffer rg_data = graph.import_buffer("occupancy data", data_);
    const bool rays = kind == k_rays || kind == k_diverge;
    const bool large = kind == k_coherent;
    const bool reads = kind == k_reads || kind == k_near || kind == k_diverge;
    const gfx::RgBuffer rg_scene =
        rays ? graph.import_buffer("occupancy tlas", tlas_.buffer) : gfx::RgBuffer{};
    const gfx::RgBuffer rg_large =
        large ? graph.import_buffer("occupancy large tlas", large_tlas_.buffer) : gfx::RgBuffer{};
    const bool corners = kind == k_corners;
    const gfx::RgBuffer rg_corners =
        corners ? graph.import_buffer("occupancy corners", corners_) : gfx::RgBuffer{};
    const u32 last = sizes_.per_submit - 1;
    for (u32 i = 0; i <= last; ++i) {
      graph.add_pass(
          "occupancy load", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.write(rg_out, gfx::Access::ComputeWrite);
            if (reads) b.read(rg_data, gfx::Access::ComputeRead);
            if (rays) b.read(rg_scene, gfx::Access::RayQueryRead);
            if (large) b.read(rg_large, gfx::Access::RayQueryRead);
            if (corners) b.read(rg_corners, gfx::Access::ComputeRead);
          },
          [&, i](gfx::CommandList pass, gfx::RenderGraph&) {
            if (i == 0) timer_.begin(pass, "load");
            bindless_.bind(pass, gfx::BindPoint::Compute);
            pass.bind_pipeline(gfx::BindPoint::Compute, load.pipeline.pipeline);
            // The corners' reads find their places from the salt alone, so each dispatch has its
            // own: with one a submit, all after the first would read what it left in the L2.
            LoadPush own = push;
            if (corners) own.salt += i << 24;
            pass.push_constants(load.pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(own),
                                &own);
            pass.dispatch((sizes_.threads + 127) / 128, 1, 1);
            if (i == last) timer_.end(pass);
          });
    }
    if (!graph.compile(&why_)) return false;
    graph.execute(cb);
    timer_.end_frame(cb);
    if (load.first_unix_ms == 0) load.first_unix_ms = unix_ms();
    const bool done = frames_.wait(frames_.end_frame());
    load.last_unix_ms = unix_ms();
    return done;
  }

 private:
  Fixture() { ready_ = create(); }

  bool create() {
    sizes_ = run_sizes();
    gfx::DeviceOptions options;
    // The tiers the device cases run on (ENGINE_GFX_TEST_DEVICE, domain/gfx/tests/raster_path.h):
    // under `titanxp` the device reports what that card lacks, so the ray loads skip as they would
    // there.
    if (test::detail::environment("ENGINE_GFX_TEST_DEVICE") == "titanxp") {
      for (const char* row :
           {"VK_EXT_mesh_shader", "VK_KHR_ray_query", "VK_NV_cluster_acceleration_structure",
            "VK_EXT_memory_decompression", "VK_KHR_fragment_shading_rate"}) {
        options.overrides.absent.push_back(row);
      }
    }
    if (!device_.create(options, &why_)) return false;
    opened_ = true;
    if (!frames_.create(device_, 2, &why_)) return false;
    if (!timer_.create(device_, 2, 4, &why_)) return false;
    if (!bindless_.create(device_, gfx::BindlessConfig{}, &why_)) return false;
    for (u32 m = 0; m < k_modules; ++m) {
      if (!k_module_rays[m] && !make_module(static_cast<Module>(m))) return false;
    }
    constexpr gfx::BufferUsage k_address =
        gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
    // The smoke run reads the output back to see that every load wrote it (run_load), so there it
    // is host-visible; the measured run keeps it in device memory.
    if (!gfx::create_buffer(device_, u64{sizes_.threads} * sizeof(u32), k_address,
                            bench::smoke_mode(), out_, &why_)) {
      return false;
    }
    if (!gfx::create_buffer(device_, (u64{1} << sizes_.data_log2) * sizeof(u32), k_address, false,
                            data_, &why_)) {
      return false;
    }
    if (!fill_data()) return false;
    if (device_.features().ray_query && bindless_.has_acceleration_structures()) {
      if (!build_scene() || !build_large_scene()) return false;
      for (u32 m = 0; m < k_modules; ++m) {
        if (k_module_rays[m] && !make_module(static_cast<Module>(m))) return false;
      }
    }
    return true;
  }

  bool make_module(Module m) {
    if (k_spirv[m].bytes == nullptr) return true;  // a step this build left out (run_load says so)
    modules_[m] = gfx::create_shader_module(device_, k_spirv[m].bytes, k_spirv[m].size, &why_);
    if (!modules_[m].valid()) return false;
    gfx::name_shader_module(device_, modules_[m], k_spirv[m].name);
    return true;
  }

  bool fill_data() {
    gfx::ComputePipeline fill;
    const gfx::DescriptorSetLayoutHandle set_layout = bindless_.layout();
    if (!gfx::create_compute_pipeline(
            device_, modules_[m_loads], "fill_chain",
            std::span<const gfx::DescriptorSetLayoutHandle>(&set_layout, 1), sizeof(LoadPush), fill,
            &why_)) {
      return false;
    }
    LoadPush push;
    push.data = data_.address;
    push.mask = static_cast<u32>((u64{1} << sizes_.data_log2) - 1);
    push.threads = std::min<u32>(push.mask + 1, 1u << 22);
    const bool ok = gfx::submit_immediate(
        device_,
        [&](gfx::CommandList cb) {
          cb.bind_pipeline(gfx::BindPoint::Compute, fill.pipeline);
          cb.push_constants(fill.layout, gfx::ShaderStage::Compute, 0, sizeof(push), &push);
          cb.dispatch(push.threads / 128, 1, 1);
        },
        &why_);
    gfx::destroy_compute_pipeline(device_, fill);
    return ok;
  }

  // R430's table, made at the first corners load so that no other load's run holds its bytes:
  // cleared, then filled on the card by the cache's own insert (occupancy_corners.slang), a thread
  // a 200 mm square of the ground, so the measured run's 1,800 squares a side are 25,313 groups,
  // under the 65,535 every device takes in one dimension.
  bool fill_corners() {
    const u32 count = 1u << sizes_.corners_log2;
    const u32 side = static_cast<u32>(sizes_.corners_extent_m * 5.0f + 0.5f);
    if (!corners_.buffer.valid() &&
        !gfx::create_buffer(device_, gfx::gi_buffer_bytes(count),
                            gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress |
                                gfx::BufferUsage::TransferDst,
                            false, corners_, &why_)) {
      return false;
    }
    gfx::ComputePipeline fill;
    const gfx::DescriptorSetLayoutHandle set_layout = bindless_.layout();
    if (!gfx::create_compute_pipeline(
            device_, modules_[m_corners], "corners_fill",
            std::span<const gfx::DescriptorSetLayoutHandle>(&set_layout, 1), sizeof(LoadPush), fill,
            &why_)) {
      return false;
    }
    LoadPush push;
    push.data = corners_.address;
    push.mask = count - 1;
    push.steps = side;
    push.threads = side * side;
    // A graph for the barrier between the clear and the inserts that read what it wrote, and a
    // last pass that reads the table, so the inserts are behind a barrier before any load.
    gfx::RenderGraph graph(device_);
    const gfx::RgBuffer rg_corners = graph.import_buffer("occupancy corners", corners_);
    graph.add_pass(
        "corners clear", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) { b.write(rg_corners, gfx::Access::TransferWrite); },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.fill_buffer(corners_.buffer, 0, gfx::k_whole_size, 0);
        });
    graph.add_pass(
        "corners fill", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) { b.write(rg_corners, gfx::Access::ComputeReadWrite); },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Compute, fill.pipeline);
          cb.push_constants(fill.layout, gfx::ShaderStage::Compute, 0, sizeof(push), &push);
          cb.dispatch((push.threads + 127) / 128, 1, 1);
        });
    graph.add_pass(
        "corners filled", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) { b.read(rg_corners, gfx::Access::ComputeRead); },
        [](gfx::CommandList, gfx::RenderGraph&) {});
    bool ok = graph.compile(&why_);
    ok = ok && gfx::submit_immediate(
                   device_, [&](gfx::CommandList cb) { graph.execute(cb); }, &why_);
    gfx::destroy_compute_pipeline(device_, fill);
    corners_filled_ = ok;
    return ok;
  }

  // A bumpy tile of tile_quads^2 quads, instanced side^2 times with overlapping footprints and
  // varied heights: a two-level structure of a few hundred thousand triangles in the measured run.
  bool build_scene() {
    const u32 q = sizes_.tile_quads;
    const u32 n = q + 1;
    Vector<Vec3> positions;
    Vector<u16> indices;
    positions.reserve(n * n);
    indices.reserve(q * q * 6);
    for (u32 z = 0; z < n; ++z) {
      for (u32 x = 0; x < n; ++x) {
        const f32 fx = k_tile_size * static_cast<f32>(x) / static_cast<f32>(q);
        const f32 fz = k_tile_size * static_cast<f32>(z) / static_cast<f32>(q);
        const f32 h = 0.8f * std::sin(0.9f * fx) * std::cos(0.7f * fz) +
                      0.4f * std::sin(2.3f * fx + 1.7f * fz) +
                      0.15f * std::sin(5.1f * fx - 3.7f * fz);
        positions.push_back(Vec3{fx, h, fz});
      }
    }
    for (u32 z = 0; z < q; ++z) {
      for (u32 x = 0; x < q; ++x) {
        const u32 a = z * n + x;
        const u16 quad[6] = {static_cast<u16>(a),     static_cast<u16>(a + n),
                             static_cast<u16>(a + 1), static_cast<u16>(a + 1),
                             static_cast<u16>(a + n), static_cast<u16>(a + n + 1)};
        for (const u16 i : quad)
          indices.push_back(i);
      }
    }
    if (!gfx::upload_buffer(device_, positions.data(), positions.size() * sizeof(Vec3),
                            gfx::k_build_input_usage, vertices_, &why_) ||
        !gfx::upload_buffer(device_, indices.data(), indices.size() * sizeof(u16),
                            gfx::k_build_input_usage, indices_, &why_)) {
      return false;
    }
    gfx::ClusterGeometry geometry;
    geometry.vertices = vertices_.address;
    geometry.vertex_count = n * n;
    geometry.indices = indices_.address;
    geometry.triangle_count = q * q * 2;
    const std::span<const gfx::ClusterGeometry> geometries(&geometry, 1);
    const u32 side = sizes_.instances_side;
    const u32 count = side * side;
    if (!gfx::create_blas(device_, geometries, gfx::k_build_fast_trace, blas_, &why_) ||
        !gfx::create_tlas(device_, count, gfx::k_build_fast_trace, tlas_, &why_) ||
        !gfx::create_scratch(device_,
                             std::max(blas_.build_scratch_bytes, tlas_.build_scratch_bytes),
                             scratch_, &why_) ||
        !gfx::create_buffer(device_, count * gfx::k_instance_record_bytes, gfx::k_build_input_usage,
                            true, instances_, &why_)) {
      return false;
    }
    Vector<gfx::TlasInstance> records;
    records.reserve(count);
    for (u32 i = 0; i < count; ++i) {
      const u32 ix = i % side;
      const u32 iz = i / side;
      // A fixed pattern of heights and lifts, so every run builds the same structure.
      const f32 lift = 0.5f * static_cast<f32>((i * 7u) % 5u) - 1.0f;
      const f32 stretch = 0.6f + 0.3f * static_cast<f32>((i * 3u) % 5u);
      gfx::TlasInstance instance;
      instance.transform = translation(Vec3{k_tile_spacing * static_cast<f32>(ix), lift,
                                            k_tile_spacing * static_cast<f32>(iz)}) *
                           scaling(Vec3{1.0f, stretch, 1.0f});
      instance.blas = blas_.address;
      records.push_back(instance);
    }
    gfx::write_instances(std::span<const gfx::TlasInstance>(records.data(), records.size()),
                         instances_.mapped);
    if (!gfx::submit_immediate(
            device_,
            [&](gfx::CommandList cb) {
              gfx::build_blas(cb, blas_, geometries, gfx::k_build_fast_trace, scratch_);
              gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AccelerationBuild,
                                              gfx::MemoryAccess::AccelerationStructureRead);
              gfx::build_tlas(cb, tlas_, instances_.address, count, gfx::k_build_fast_trace,
                              scratch_);
              gfx::acceleration_build_barrier(cb, gfx::PipelineStage::ComputeShader,
                                              gfx::MemoryAccess::AccelerationStructureRead);
            },
            &why_)) {
      return false;
    }
    scene_ = bindless_.add_acceleration_structure(tlas_.handle);
    extent_ = k_tile_spacing * static_cast<f32>(side - 1) + k_tile_size;
    return scene_ != gfx::BindlessSet::k_invalid_slot;
  }

  // R290's structure larger than the L2: side^2 tiles side by side, each a geometry of its own with
  // its own vertices (so no two share memory, unlike the small structure's instances of one tile),
  // in one bottom level under a top level of one instance. Its bytes are printed by the report.
  bool build_large_scene() {
    const u32 q = sizes_.large_quads;
    const u32 n = q + 1;
    const u32 side = sizes_.large_side;
    const u32 tiles = side * side;
    Vector<Vec3> positions;
    Vector<u16> indices;
    positions.reserve(tiles * n * n);
    indices.reserve(q * q * 6);
    for (u32 t = 0; t < tiles; ++t) {
      const f32 ox = k_tile_size * static_cast<f32>(t % side);
      const f32 oz = k_tile_size * static_cast<f32>(t / side);
      const f32 lift = 0.5f * static_cast<f32>((t * 7u) % 5u) - 1.0f;
      const f32 stretch = 0.6f + 0.3f * static_cast<f32>((t * 3u) % 5u);
      for (u32 z = 0; z < n; ++z) {
        for (u32 x = 0; x < n; ++x) {
          const f32 fx = k_tile_size * static_cast<f32>(x) / static_cast<f32>(q);
          const f32 fz = k_tile_size * static_cast<f32>(z) / static_cast<f32>(q);
          const f32 h = 0.8f * std::sin(0.9f * fx) * std::cos(0.7f * fz) +
                        0.4f * std::sin(2.3f * fx + 1.7f * fz) +
                        0.15f * std::sin(5.1f * fx - 3.7f * fz);
          positions.push_back(Vec3{ox + fx, lift + stretch * h, oz + fz});
        }
      }
    }
    for (u32 z = 0; z < q; ++z) {
      for (u32 x = 0; x < q; ++x) {
        const u32 a = z * n + x;
        const u16 quad[6] = {static_cast<u16>(a),     static_cast<u16>(a + n),
                             static_cast<u16>(a + 1), static_cast<u16>(a + 1),
                             static_cast<u16>(a + n), static_cast<u16>(a + n + 1)};
        for (const u16 i : quad)
          indices.push_back(i);
      }
    }
    if (!gfx::upload_buffer(device_, positions.data(), positions.size() * sizeof(Vec3),
                            gfx::k_build_input_usage, large_vertices_, &why_) ||
        !gfx::upload_buffer(device_, indices.data(), indices.size() * sizeof(u16),
                            gfx::k_build_input_usage, large_indices_, &why_)) {
      return false;
    }
    Vector<gfx::ClusterGeometry> geometries;
    geometries.reserve(tiles);
    for (u32 t = 0; t < tiles; ++t) {
      gfx::ClusterGeometry geometry;
      geometry.vertices = large_vertices_.address + u64{t} * n * n * sizeof(Vec3);
      geometry.vertex_count = n * n;
      geometry.indices = large_indices_.address;
      geometry.triangle_count = q * q * 2;
      geometries.push_back(geometry);
    }
    const std::span<const gfx::ClusterGeometry> all(geometries.data(), geometries.size());
    gfx::BufferResource scratch;
    gfx::BufferResource instances;
    bool ok =
        gfx::create_blas(device_, all, gfx::k_build_fast_trace, large_blas_, &why_) &&
        gfx::create_tlas(device_, 1, gfx::k_build_fast_trace, large_tlas_, &why_) &&
        gfx::create_scratch(
            device_, std::max(large_blas_.build_scratch_bytes, large_tlas_.build_scratch_bytes),
            scratch, &why_) &&
        gfx::create_buffer(device_, gfx::k_instance_record_bytes, gfx::k_build_input_usage, true,
                           instances, &why_);
    if (ok) {
      gfx::TlasInstance instance;
      instance.transform = translation(Vec3{0.0f, 0.0f, 0.0f});
      instance.blas = large_blas_.address;
      gfx::write_instances(std::span<const gfx::TlasInstance>(&instance, 1), instances.mapped);
      ok = gfx::submit_immediate(
          device_,
          [&](gfx::CommandList cb) {
            gfx::build_blas(cb, large_blas_, all, gfx::k_build_fast_trace, scratch);
            gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AccelerationBuild,
                                            gfx::MemoryAccess::AccelerationStructureRead);
            gfx::build_tlas(cb, large_tlas_, instances.address, 1, gfx::k_build_fast_trace,
                            scratch);
            gfx::acceleration_build_barrier(cb, gfx::PipelineStage::ComputeShader,
                                            gfx::MemoryAccess::AccelerationStructureRead);
          },
          &why_);
    }
    // The build's scratch and its one instance record are not read again: the structure is
    // built when submit_immediate returns.
    gfx::destroy_buffer(device_, instances);
    gfx::destroy_buffer(device_, scratch);
    if (!ok) return false;
    large_scene_ = bindless_.add_acceleration_structure(large_tlas_.handle);
    large_extent_ = k_tile_size * static_cast<f32>(side);
    return large_scene_ != gfx::BindlessSet::k_invalid_slot;
  }

  void make(Kind kind, u32 form) {
    Load& load = loads_[kind][form];
    load.tried = true;
    const Variant& variant = k_variants[kind][form];
    const gfx::DescriptorSetLayoutHandle set_layout = bindless_.layout();
    std::string error;
    // The corners kind's form is the constant the resolve's pipelines take, unset at 0 as there.
    gfx::Specialization specialization;
    if (kind == k_corners && variant.live != 0)
      specialization.set(gfx::k_spec_gi_corners, variant.live);
    load.ok = gfx::create_compute_pipeline(
        device_, modules_[variant.module], variant.entry,
        std::span<const gfx::DescriptorSetLayoutHandle>(&set_layout, 1), sizeof(LoadPush),
        specialization, load.pipeline, &error);
    if (!load.ok) {
      std::fprintf(stderr, "occupancy: %s: %s\n", variant.entry, error.c_str());
      why_ = error;
      return;
    }
    // The driver's own count for this pipeline (gfx.md, "What the driver says a pipeline costs"):
    // present only under ENGINE_PIPELINE_STATISTICS=1. Several modules hold an entry of one name
    // (the instruction kind's), and the bench makes one pipeline at a time, so the last creation
    // of the name is this one.
    Vector<gfx::PipelineCreation> creations;
    gfx::pipeline_creations(device_, creations);
    for (u32 i = creations.size(); i-- > 0;) {
      if (creations[i].entry != variant.entry) continue;
      for (const gfx::PipelineStatistic& s : creations[i].statistics) {
        if (s.name == "Register Count") load.registers = s.value;
        // Reported as 2^36 plus the bytes (gfx.md); the low part is the spill.
        if (s.name == "Local Memory Size") load.local_bytes = std::fmod(s.value, 68719476736.0);
        if (s.name == "Binary Size") load.binary_bytes = s.value;
        // Read the same way, in case it carries the same high bit (the low part is the bytes).
        if (s.name == "Shared Memory Size") load.shared_bytes = std::fmod(s.value, 68719476736.0);
      }
      break;
    }
  }

  // One line a variant that ran: what the page's table is read from. Tool output, like the
  // harness's own table.
  void report() {
    if (!ready_) return;
    // The last frames' results are still in the timer: two more empty frames bring them home.
    for (u32 i = 0; i < 2; ++i) {
      gfx::CommandList cb = frames_.begin_frame();
      const u32 slot = frames_.slot();
      timer_.begin_frame(cb, slot);
      if (slot_owner_[slot] != nullptr) {
        const f64 ms = timer_.ms("load");
        if (ms > 0.0) slot_owner_[slot]->gpu_ms.push_back(ms / sizes_.per_submit);
      }
      slot_owner_[slot] = nullptr;
      timer_.end_frame(cb);
      (void)frames_.wait(frames_.end_frame());
    }
    if (large_blas_.buffer.size != 0) {
      std::printf(
          "occupancy large structure: blas_bytes=%llu triangles=%u\n",
          static_cast<unsigned long long>(large_blas_.buffer.size),
          sizes_.large_side * sizes_.large_side * sizes_.large_quads * sizes_.large_quads * 2u);
    }
    for (u32 kind = 0; kind < k_kinds; ++kind) {
      for (u32 form = 0; form < k_forms; ++form) {
        Load& load = loads_[kind][form];
        if (!load.ok || load.gpu_ms.empty()) continue;
        const Variant& variant = k_variants[kind][form];
        const u32 steps = kind == k_icache && !bench::smoke_mode() ? k_icache_copies / variant.live
                                                                   : sizes_.steps[kind];
        Vector<f64>& ms = load.gpu_ms;
        std::sort(ms.begin(), ms.end());
        const auto at = [&](f64 p) { return ms[static_cast<u32>(p * (ms.size() - 1) + 0.5)]; };
        std::printf(
            "occupancy %s/%u %s live=%u alive=%d cap=%u registers=%.0f local_bytes=%.0f "
            "binary_bytes=%.0f shared_bytes=%.0f threads=%u steps=%u gpu_ms median=%.4f p10=%.4f "
            "p90=%.4f n=%zu first_unix_ms=%lld last_unix_ms=%lld\n",
            k_kind_names[kind], form, variant.entry, variant.live, variant.alive ? 1 : 0,
            variant.cap, load.registers, load.local_bytes, load.binary_bytes, load.shared_bytes,
            sizes_.threads, steps, at(0.5), at(0.1), at(0.9), static_cast<size_t>(ms.size()),
            static_cast<long long>(load.first_unix_ms), static_cast<long long>(load.last_unix_ms));
      }
    }
    std::fflush(stdout);
  }

  void destroy() noexcept {
    if (!device_.valid()) return;
    device_.wait_idle();
    for (auto& per_kind : loads_) {
      for (Load& load : per_kind) {
        if (load.ok) gfx::destroy_compute_pipeline(device_, load.pipeline);
      }
    }
    for (gfx::ShaderModuleHandle& module : modules_) {
      if (module.valid()) gfx::destroy_shader_module(device_, module);
    }
    gfx::destroy_acceleration_structure(device_, large_tlas_);
    gfx::destroy_acceleration_structure(device_, large_blas_);
    gfx::destroy_buffer(device_, large_indices_);
    gfx::destroy_buffer(device_, large_vertices_);
    gfx::destroy_acceleration_structure(device_, tlas_);
    gfx::destroy_acceleration_structure(device_, blas_);
    gfx::destroy_buffer(device_, scratch_);
    gfx::destroy_buffer(device_, instances_);
    gfx::destroy_buffer(device_, indices_);
    gfx::destroy_buffer(device_, vertices_);
    gfx::destroy_buffer(device_, corners_);
    gfx::destroy_buffer(device_, data_);
    gfx::destroy_buffer(device_, out_);
    bindless_.destroy();
    timer_.destroy();
    frames_.destroy();
    device_.destroy();
  }

  bool ready_ = false;
  bool opened_ = false;
  std::string why_;
  Sizes sizes_{};
  gfx::Device device_;
  gfx::FrameContext frames_;
  gfx::GpuTimer timer_;
  gfx::BindlessSet bindless_;
  gfx::ShaderModuleHandle modules_[k_modules]{};
  gfx::BufferResource out_;
  gfx::BufferResource data_;
  gfx::BufferResource corners_;  // R430's table, at the first corners load
  bool corners_filled_ = false;
  gfx::BufferResource vertices_;
  gfx::BufferResource indices_;
  gfx::BufferResource instances_;
  gfx::BufferResource scratch_;
  gfx::AccelerationStructure blas_;
  gfx::AccelerationStructure tlas_;
  gfx::BufferResource large_vertices_;
  gfx::BufferResource large_indices_;
  gfx::AccelerationStructure large_blas_;
  gfx::AccelerationStructure large_tlas_;
  u32 scene_ = gfx::BindlessSet::k_invalid_slot;
  u32 large_scene_ = gfx::BindlessSet::k_invalid_slot;
  f32 extent_ = 0.0f;
  f32 large_extent_ = 0.0f;
  u32 salt_ = 1;
  u32 fixed_salt_ = 0;  // not 0: every dispatch's salt, so two loads read the same places
  Load loads_[k_kinds][k_forms];
  Load* slot_owner_[2] = {nullptr, nullptr};
};

void run_load(bench::State& state, Kind kind) {
  Fixture& fixture = Fixture::get();
  if (!fixture.ready()) {
    // Only a device that did not open is a skip; anything that failed after it is the bench's.
    if (fixture.opened()) {
      std::fprintf(stderr, "occupancy: the device opened and the setup failed: %s\n",
                   fixture.why().c_str());
      ENGINE_VERIFY(false, "occupancy bench: setup failed on a device that opened");
    }
    static bool said = false;
    if (!said) std::printf("occupancy: skipped, no device: %s\n", fixture.why().c_str());
    said = true;
    return;
  }
  if ((kind == k_rays || kind == k_diverge || kind == k_coherent) && !fixture.has_rays()) {
    static bool said = false;
    if (!said) std::printf("occupancy: rays skipped, the device has no ray queries\n");
    said = true;
    return;
  }
  const u32 arg = static_cast<u32>(state.arg());
  const u32 form = kind == k_icache    ? (arg / 10 - 1) * 2 + arg % 10
                   : kind == k_corners ? (arg >= 30 ? k_corner_forms : 0) + arg % 10 / 4
                                       : arg;
  const bool check = bench::smoke_mode();
  if (kind == k_icache && k_variants[kind][form].live > k_icache_default_copies) {
    // The driver's pipeline create grows about as the square of the module (2026-12-11, cold, no
    // cache: 0.2 s at 64 copies, 0.8 s at 256, 9 s at 1,024, 118 s at 4,096, 43 min at 16,384), so
    // a smoke run, which every suite and gate pays, and a bare run create neither large step: they
    // run only when ENGINE_OCCUPANCY_LARGE=1 asks for them, and the 4,096-copy one only in a build
    // with ENGINE_GFX_BENCH_ICACHE_4096=ON (bench.md, "The occupancy reference loads").
    const bool asked = test::detail::environment("ENGINE_OCCUPANCY_LARGE") == "1";
    const bool built = k_spirv[k_variants[kind][form].module].bytes != nullptr;
    if (!asked || !built) {
      static bool said[2] = {false, false};
      if (!said[asked ? 1 : 0]) {
        std::printf(asked ? "occupancy: icache step of %u copies not built "
                            "(ENGINE_GFX_BENCH_ICACHE_4096=ON)\n"
                          : "occupancy: icache steps past %u copies skipped; "
                            "ENGINE_OCCUPANCY_LARGE=1 runs them\n",
                    asked ? k_variants[kind][form].live : k_icache_default_copies);
      }
      said[asked ? 1 : 0] = true;
      return;
    }
  }
  if (check) fixture.clear_output();
  // Each call's window on the system clock, printed as it ends: a variant listed A B B A has two
  // runs, and the card's once-a-second watts are cut by run, not by the variant's first and last.
  const i64 start_ms = unix_ms();
  while (state.keep_running()) {
    if (!fixture.run(kind, form)) {
      // A pipeline that would not build (its line is on stderr), a graph that would not compile,
      // or a frame that never finished, on a device that has what the load needs.
      std::fprintf(stderr, "occupancy: %s/%u failed: %s\n", k_kind_names[kind], form,
                   fixture.why().c_str());
      ENGINE_VERIFY(false, "occupancy bench: a load failed to run");
    }
  }
  std::printf("occupancy run %s/%u %s start_unix_ms=%lld end_unix_ms=%lld\n", k_kind_names[kind],
              form, k_variants[kind][form].entry, static_cast<long long>(start_ms),
              static_cast<long long>(unix_ms()));
  if (check) {
    // Every thread wrote its word. The few and many forms seed their step differently (the many
    // form's step starts from the chain's last link alone), so their words differ by design and
    // are not compared; a word is zero by chance once in 2^32, hence the slack of one in 1,024.
    const u32 written = fixture.output_written();
    if (written + fixture.threads() / 1024 < fixture.threads()) {
      std::fprintf(stderr, "occupancy: %s/%u wrote %u of %u words\n", k_kind_names[kind], form,
                   written, fixture.threads());
    }
    ENGINE_VERIFY(written + fixture.threads() / 1024 >= fixture.threads(),
                  "occupancy bench: a load did not write its output");
    if (kind == k_corners && !fixture.corners_agree(form)) {
      std::fprintf(stderr, "occupancy: corners/%u: %s\n", form, fixture.why().c_str());
      ENGINE_VERIFY(false, "occupancy bench: the corners read together are not the read in turn");
    }
  }
}

}  // namespace

ENGINE_BENCH_ARGS(occupancy_arith, "gfx.occupancy.arith", 0, 1, 2, 3, 4, 5, 6) {
  run_load(state, k_arith);
}
ENGINE_BENCH_ARGS(occupancy_reads, "gfx.occupancy.reads", 0, 1, 2, 3) { run_load(state, k_reads); }
ENGINE_BENCH_ARGS(occupancy_rays, "gfx.occupancy.rays", 0, 1, 2, 3) { run_load(state, k_rays); }
// R290: the instruction kind's four steps (64 to 4,096 copies), each at 48 and 12 warps an SM, and
// the three kinds R286 left out at 48 and 12. Each pair is listed A B B A: a variant's dispatches
// from both of its runs go into one median, so a drift of the card over the pair's seconds falls on
// both sides alike (the harness prints each run; the bench's own line is the pair's).
// The instruction kind's variant is 10 * (step + 1) + (0 at 48 warps, 1 at 12), so that one step's
// pair is one filter (`--filter=gfx.occupancy.icache/3*`) for its Nsight capture.
ENGINE_BENCH_ARGS(occupancy_icache, "gfx.occupancy.icache", 10, 11, 11, 10, 20, 21, 21, 20, 30, 31,
                  31, 30, 40, 41, 41, 40) {
  run_load(state, k_icache);
}
ENGINE_BENCH_ARGS(occupancy_near, "gfx.occupancy.near", 0, 1, 1, 0) { run_load(state, k_near); }
ENGINE_BENCH_ARGS(occupancy_diverge, "gfx.occupancy.diverge", 0, 1, 1, 0) {
  run_load(state, k_diverge);
}
ENGINE_BENCH_ARGS(occupancy_coherent, "gfx.occupancy.coherent", 0, 1, 1, 0) {
  run_load(state, k_coherent);
}
// R430: a level's corners in turn, four and eight together, at one level and at three, listed A B C
// C B A as the pairs above, so a drift of the card falls on the three forms alike.
ENGINE_BENCH_ARGS(occupancy_corners, "gfx.occupancy.corners", 10, 14, 18, 18, 14, 10, 30, 34, 38,
                  38, 34, 30) {
  run_load(state, k_corners);
}
