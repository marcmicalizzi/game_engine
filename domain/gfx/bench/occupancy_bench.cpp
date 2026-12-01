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
#include <core/base/assert.h>
#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/gfx/acceleration.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/device.h>
#include <domain/gfx/frame.h>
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
#include <shaders/occupancy_loads.spv.h>
#include <shaders/occupancy_rays.spv.h>
#include <string>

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
};
static_assert(sizeof(LoadPush) == 40);

enum Kind : u32 { k_arith = 0, k_reads = 1, k_rays = 2, k_kinds = 3 };
// Forms 4 to 6 are the arithmetic's sweep alone (occupancy_loads.slang); the other loads have 0
// to 3.
constexpr u32 k_forms = 7;
constexpr const char* k_kind_names[k_kinds] = {"arith", "reads", "rays"};
constexpr const char* k_entries[k_kinds][k_forms] = {
    {"arith_few", "arith_many", "arith_few_most", "arith_most", "arith_sweep_a", "arith_sweep_b",
     "arith_sweep_c"},
    {"reads_few", "reads_many", "reads_few_most", "reads_most"},
    {"rays_few", "rays_many", "rays_few_most", "rays_most"}};
// Each load's own K and K_MOST (shaders/occupancy_*.slang), and whether the form keeps them alive.
constexpr u32 k_live[k_kinds][k_forms] = {
    {76, 76, 150, 150, 12, 25, 54}, {88, 88, 150, 150}, {60, 60, 150, 150}};
constexpr bool k_alive[k_forms] = {false, true, false, true, true, true, true};

// How big a run is: the smoke run's sizes keep CTest under two seconds and 256 MB of the device.
struct Sizes {
  u32 threads;
  u32 data_log2;  // the reads' buffer holds 2^data_log2 words
  u32 steps[k_kinds];
  u32 tile_quads;      // one bottom-level tile is tile_quads^2 quads
  u32 instances_side;  // the top level is side^2 instances of it
  // Dispatches a submit: back to back inside one timed zone, so the card is not idle between them
  // while the host waits (the watts are read over the run); a dispatch's time is the zone's share.
  u32 per_submit;
};

Sizes run_sizes() {
  if (bench::smoke_mode()) return Sizes{1u << 13, 20, {64, 16, 1}, 16, 2, 1};
  // 2^21 threads are eight full waves of 48 warps on the 170 SMs of an RTX 5090; a gigabyte of
  // words is ten times its L2. The steps put each load at several milliseconds there.
  return Sizes{1u << 21, 28, {24576, 64, 96}, 64, 7, 4};
}

constexpr f32 k_tile_size = 16.0f;
constexpr f32 k_tile_spacing = 12.0f;  // tiles overlap, as a forest's instances do

struct Load {
  bool tried = false;
  bool ok = false;
  gfx::ComputePipeline pipeline;
  f64 registers = -1.0;
  f64 local_bytes = -1.0;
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
  bool has_rays() const noexcept { return scene_ != gfx::BindlessSet::k_invalid_slot; }

  // One dispatch of `kind`'s form, timed, waited for.
  bool run(Kind kind, u32 form) {
    Load& load = loads_[kind][form];
    if (!load.tried) make(kind, form);
    if (!load.ok) return false;
    LoadPush push;
    push.out = out_.address;
    push.data = data_.address;
    push.mask = static_cast<u32>((u64{1} << sizes_.data_log2) - 1);
    push.steps = sizes_.steps[kind];
    push.scene = has_rays() ? scene_ : 0;
    push.salt = salt_++;
    push.extent = extent_;
    push.threads = sizes_.threads;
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
    const bool rays = kind == k_rays;
    const gfx::RgBuffer rg_scene =
        rays ? graph.import_buffer("occupancy tlas", tlas_.buffer) : gfx::RgBuffer{};
    const u32 last = sizes_.per_submit - 1;
    for (u32 i = 0; i <= last; ++i) {
      graph.add_pass(
          "occupancy load", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.write(rg_out, gfx::Access::ComputeWrite);
            if (kind == k_reads) b.read(rg_data, gfx::Access::ComputeRead);
            if (rays) b.read(rg_scene, gfx::Access::RayQueryRead);
          },
          [&, i](gfx::CommandList pass, gfx::RenderGraph&) {
            if (i == 0) timer_.begin(pass, "load");
            bindless_.bind(pass, gfx::BindPoint::Compute);
            pass.bind_pipeline(gfx::BindPoint::Compute, load.pipeline.pipeline);
            pass.push_constants(load.pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(push),
                                &push);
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
    loads_module_ = gfx::create_shader_module(device_, shaders::k_occupancy_loads_spirv,
                                              shaders::k_occupancy_loads_spirv_size, &why_);
    if (!loads_module_.valid()) return false;
    gfx::name_shader_module(device_, loads_module_, "occupancy_loads");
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
      if (!build_scene()) return false;
    }
    return true;
  }

  bool fill_data() {
    gfx::ComputePipeline fill;
    const gfx::DescriptorSetLayoutHandle set_layout = bindless_.layout();
    if (!gfx::create_compute_pipeline(
            device_, loads_module_, "fill_chain",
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
    rays_module_ = gfx::create_shader_module(device_, shaders::k_occupancy_rays_spirv,
                                             shaders::k_occupancy_rays_spirv_size, &why_);
    if (!rays_module_.valid()) return false;
    gfx::name_shader_module(device_, rays_module_, "occupancy_rays");
    return scene_ != gfx::BindlessSet::k_invalid_slot;
  }

  void make(Kind kind, u32 form) {
    Load& load = loads_[kind][form];
    load.tried = true;
    const gfx::ShaderModuleHandle module = kind == k_rays ? rays_module_ : loads_module_;
    const gfx::DescriptorSetLayoutHandle set_layout = bindless_.layout();
    std::string error;
    load.ok = gfx::create_compute_pipeline(
        device_, module, k_entries[kind][form],
        std::span<const gfx::DescriptorSetLayoutHandle>(&set_layout, 1), sizeof(LoadPush),
        load.pipeline, &error);
    if (!load.ok) {
      std::fprintf(stderr, "occupancy: %s: %s\n", k_entries[kind][form], error.c_str());
      why_ = error;
      return;
    }
    // The driver's own count for this pipeline (gfx.md, "What the driver says a pipeline costs"):
    // present only under ENGINE_PIPELINE_STATISTICS=1.
    Vector<gfx::PipelineCreation> creations;
    gfx::pipeline_creations(device_, creations);
    for (u32 i = creations.size(); i-- > 0;) {
      if (creations[i].entry != k_entries[kind][form]) continue;
      for (const gfx::PipelineStatistic& s : creations[i].statistics) {
        if (s.name == "Register Count") load.registers = s.value;
        // Reported as 2^36 plus the bytes (gfx.md); the low part is the spill.
        if (s.name == "Local Memory Size") load.local_bytes = std::fmod(s.value, 68719476736.0);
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
    for (u32 kind = 0; kind < k_kinds; ++kind) {
      for (u32 form = 0; form < k_forms; ++form) {
        Load& load = loads_[kind][form];
        if (!load.ok || load.gpu_ms.empty()) continue;
        Vector<f64>& ms = load.gpu_ms;
        std::sort(ms.begin(), ms.end());
        const auto at = [&](f64 p) { return ms[static_cast<u32>(p * (ms.size() - 1) + 0.5)]; };
        std::printf(
            "occupancy %s/%u %s live=%u alive=%d registers=%.0f local_bytes=%.0f threads=%u "
            "steps=%u gpu_ms median=%.4f p10=%.4f p90=%.4f n=%zu first_unix_ms=%lld "
            "last_unix_ms=%lld\n",
            k_kind_names[kind], form, k_entries[kind][form], k_live[kind][form],
            k_alive[form] ? 1 : 0, load.registers, load.local_bytes, sizes_.threads,
            sizes_.steps[kind], at(0.5), at(0.1), at(0.9), static_cast<size_t>(ms.size()),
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
    if (rays_module_.valid()) gfx::destroy_shader_module(device_, rays_module_);
    if (loads_module_.valid()) gfx::destroy_shader_module(device_, loads_module_);
    gfx::destroy_acceleration_structure(device_, tlas_);
    gfx::destroy_acceleration_structure(device_, blas_);
    gfx::destroy_buffer(device_, scratch_);
    gfx::destroy_buffer(device_, instances_);
    gfx::destroy_buffer(device_, indices_);
    gfx::destroy_buffer(device_, vertices_);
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
  gfx::ShaderModuleHandle loads_module_{};
  gfx::ShaderModuleHandle rays_module_{};
  gfx::BufferResource out_;
  gfx::BufferResource data_;
  gfx::BufferResource vertices_;
  gfx::BufferResource indices_;
  gfx::BufferResource instances_;
  gfx::BufferResource scratch_;
  gfx::AccelerationStructure blas_;
  gfx::AccelerationStructure tlas_;
  u32 scene_ = gfx::BindlessSet::k_invalid_slot;
  f32 extent_ = 0.0f;
  u32 salt_ = 1;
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
  if (kind == k_rays && !fixture.has_rays()) {
    static bool said = false;
    if (!said) std::printf("occupancy: rays skipped, the device has no ray queries\n");
    said = true;
    return;
  }
  const u32 form = static_cast<u32>(state.arg());
  const bool check = bench::smoke_mode();
  if (check) fixture.clear_output();
  while (state.keep_running()) {
    if (!fixture.run(kind, form)) {
      // A pipeline that would not build (its line is on stderr), a graph that would not compile,
      // or a frame that never finished, on a device that has what the load needs.
      std::fprintf(stderr, "occupancy: %s/%u failed: %s\n", k_kind_names[kind], form,
                   fixture.why().c_str());
      ENGINE_VERIFY(false, "occupancy bench: a load failed to run");
    }
  }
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
  }
}

}  // namespace

ENGINE_BENCH_ARGS(occupancy_arith, "gfx.occupancy.arith", 0, 1, 2, 3, 4, 5, 6) {
  run_load(state, k_arith);
}
ENGINE_BENCH_ARGS(occupancy_reads, "gfx.occupancy.reads", 0, 1, 2, 3) { run_load(state, k_reads); }
ENGINE_BENCH_ARGS(occupancy_rays, "gfx.occupancy.rays", 0, 1, 2, 3) { run_load(state, k_rays); }
