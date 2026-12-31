// A hit on the resident cluster structure cache is met in its rest pose
// (docs/subsystems/renderer.md, "How a hit resolves"; roadmap R583). `hit_visible_entry` hands such
// a hit on with bit 31 set: it names no visible entry, so nothing may look a pool block up by it.
// `fetch_triangle` did, for an instance with a deform record, which a field at rest is: two billion
// words from the table.
//
// Two cases. One reads the shader sources and needs no device: the lookup stands behind the mark's
// test, and no file that decodes a hit looks a block up for itself. One asks the device, through
// shaders/reconstruct_probe.slang's `cached_hit_main`, and **stays in bounds whether the rule holds
// or not**: the probe first says how far from the table's start the device takes the marked word to
// lie, and the table's address is then moved back by as much, so that a lookup by the mark lands on
// a word of a small real buffer that names a real block, and the case fails by the positions.
#include "raster_path.h"
#include "scene_fixture.h"

#include <domain/geometry/cluster.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/cluster_acceleration.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <shaders/reconstruct_probe.spv.h>
#include <string>

using namespace engine;

namespace {

// scene.slang's `k_hit_cached`, which has no name on this side.
constexpr u32 k_hit_cached = 0x80000000u;

// Mirrors CachedHitParams in shaders/reconstruct_probe.slang.
struct CachedHitParams {
  u64 clusters = 0;
  u64 mesh = 0;
  u64 triangles = 0;
  u64 instances = 0;
  u64 out = 0;
  u32 entry = 0;
  u32 where = 0;
  u32 pad[2] = {};
};
static_assert(sizeof(CachedHitParams) == 56);

// A source's code with its line comments and every space taken out, so that a reflow says nothing.
std::string code_of(const std::filesystem::path& path) {
  std::ifstream in(path);
  std::string code;
  std::string line;
  while (std::getline(in, line)) {
    const std::string kept = line.substr(0, line.find("//"));
    for (const char c : kept) {
      if (c != ' ' && c != '\t' && c != '\r') code.push_back(c);
    }
  }
  return code;
}

u32 count_of(const std::string& text, const std::string& what) {
  u32 n = 0;
  for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
    ++n;
  return n;
}

std::string hex_of(u64 value) {
  char text[24];
  std::snprintf(text, sizeof(text), "0x%016llx", static_cast<unsigned long long>(value));
  return text;
}

// Everything the device case makes, let go in one place whichever way the case ends. A `REQUIRE`
// that fires leaves by a throw, and a device that goes with an allocation still alive aborts the
// process: that red then costs every case behind this one its result (2026-12-30).
struct CachedHitRig {
  gfx::Device device;
  gfx_test::SingleInstance scene;
  gfx::BufferResource clusters, triangles, pool, table, mesh, instance, out, params;
  gfx::BindlessSet bindless;
  gfx::ShaderModuleHandle module;
  gfx::ComputePipeline pipeline;

  CachedHitRig() = default;
  CachedHitRig(const CachedHitRig&) = delete;
  CachedHitRig& operator=(const CachedHitRig&) = delete;
  ~CachedHitRig() {
    if (!device.valid()) return;  // never opened, or a skip has let it go
    gfx::destroy_compute_pipeline(device, pipeline);
    gfx::destroy_shader_module(device, module);
    bindless.destroy();
    for (gfx::BufferResource* b :
         {&clusters, &triangles, &pool, &table, &mesh, &instance, &out, &params})
      gfx::destroy_buffer(device, *b);
    scene.destroy(device);
    device.destroy();
  }
};

}  // namespace

TEST_CASE("cached hit: a marked index is never one into the pool's table, by the sources") {
  const std::filesystem::path dir =
      test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders");
  if (!test::path_exists((dir / "material.slang").string())) {
    MESSAGE("no shader sources here (" << dir.string() << "): nothing to read");
    return;
  }
  const std::string material = code_of(dir / "material.slang");
  const size_t from = material.find("TriangleFetchfetch_triangle(");
  REQUIRE(from != std::string::npos);
  const size_t to = material.find("returnfetched;", from);
  REQUIRE(to != std::string::npos);
  const std::string fetch = material.substr(from, to - from);
  CHECK(count_of(fetch, "deform_base(") == 1u);
  CHECK(count_of(fetch,
                 "uintbase=k_no_pool_slot;"
                 "if((entry&k_hit_cached)==0)base=deform_base(mesh,instance,entry);") == 1u);
  // Every file that decodes a ray's hit takes its triangle from that one function.
  u32 readers = 0;
  for (const auto& file : std::filesystem::directory_iterator(dir)) {
    if (file.path().extension() != ".slang") continue;
    const std::string name = file.path().filename().string();
    if (name == "scene.slang") continue;  // where both functions are written
    const std::string code = code_of(file.path());
    if (count_of(code, "hit_visible_entry(") == 0) continue;
    ++readers;
    CAPTURE(name);
    CHECK(count_of(code, "deform_base(") == 0u);
  }
  CHECK(readers >= 5u);  // the bounce, the hits' shading, panes, refraction, the path tracer
}

TEST_CASE("cached hit: a marked index reads the rest pose of an instance with a deform record") {
  CachedHitRig rig;
  gfx::Device& device = rig.device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  const Vec3 corners[3] = {Vec3{0.0f, 0.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}};
  const u32 indices[3] = {0, 1, 2};
  geometry::ClusterMesh mesh;
  REQUIRE_MESSAGE(
      geometry::build_clusters(corners, indices, geometry::ClusterBuildOptions{}, mesh, &error),
      error);
  REQUIRE(mesh.clusters.size() == 1u);
  REQUIRE(mesh.clusters[0].triangle_count == 1u);
  const geometry::ClusterDesc& cluster = mesh.clusters[0];

  // The pool's one block holds the rest pose 5 m up, and every word of the table names it:
  // whichever word a lookup lands on, the answer is a triangle nobody could take for the rest pose.
  constexpr f32 k_lift = 5.0f;
  constexpr u32 k_words = 64;
  constexpr u32 k_middle = k_words / 2;
  Vector<f32> pool;
  for (u32 v = 0; v < cluster.vertex_count; ++v) {
    const Vec3 rest = geometry::dequantize_position(mesh, cluster.vertex_offset + v);
    pool.push_back(rest.x);
    pool.push_back(rest.y + k_lift);
    pool.push_back(rest.z);
  }
  const u32 table[k_words] = {};

  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  constexpr gfx::BufferUsage k_addressed = k_storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx_test::SingleInstance& scene = rig.scene;
  gfx::BufferResource& b_clusters = rig.clusters;
  gfx::BufferResource& b_triangles = rig.triangles;
  gfx::BufferResource& b_pool = rig.pool;
  gfx::BufferResource& b_table = rig.table;
  gfx::BufferResource& b_mesh = rig.mesh;
  gfx::BufferResource& b_instance = rig.instance;
  gfx::BufferResource& b_out = rig.out;
  gfx::BufferResource& b_params = rig.params;
  REQUIRE_MESSAGE(scene.create(device, mesh, 1, &error), error);
  REQUIRE_MESSAGE(gfx::upload_buffer(device, mesh.clusters.data(), sizeof(geometry::ClusterDesc),
                                     k_storage, b_clusters, &error),
                  error);
  REQUIRE_MESSAGE(
      gfx::upload_buffer(device, mesh.triangles.data(), mesh.triangles.size() * sizeof(u32),
                         k_storage, b_triangles, &error),
      error);
  REQUIRE_MESSAGE(
      gfx::upload_buffer(device, pool.data(), pool.size() * sizeof(f32), k_storage, b_pool, &error),
      error);
  REQUIRE_MESSAGE(gfx::upload_buffer(device, table, sizeof(table), k_storage, b_table, &error),
                  error);
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, sizeof(gfx::MeshDesc), k_addressed, true, b_mesh, &error), error);
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, sizeof(gfx::InstanceDesc), k_addressed, true, b_instance, &error),
      error);
  constexpr u64 k_out_bytes = 4 * 4 * sizeof(u32);
  REQUIRE_MESSAGE(gfx::create_buffer(device, k_out_bytes, k_addressed, true, b_out, &error), error);
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, sizeof(CachedHitParams), k_addressed, true, b_params, &error),
      error);

  gfx::MeshDesc mesh_desc{};
  mesh_desc.quant = Vec4{mesh.quant_origin, mesh.quant_scale};
  mesh_desc.quantized = scene.quantized.address;
  mesh_desc.cluster_count = 1;
  mesh_desc.deform_pool = b_pool.address;
  gfx::InstanceDesc instance{};
  gfx::set_instance_placement(instance, Mat4::identity(), WorldPos::origin());
  instance.deform = 0;  // it has a record, as every instance of a field has, swaying or at rest
  std::memcpy(b_instance.mapped, &instance, sizeof(instance));

  // material.slang declares the scene's bindings; the probe reads none.
  gfx::BindlessSet& bindless = rig.bindless;
  REQUIRE_MESSAGE(bindless.create(device, gfx::BindlessConfig{}, &error), error);
  rig.module = gfx::create_shader_module(device, shaders::k_reconstruct_probe_spirv,
                                         shaders::k_reconstruct_probe_spirv_size, &error);
  REQUIRE_MESSAGE(rig.module.valid(), error);
  const gfx::DescriptorSetLayoutHandle set_layout = bindless.layout();
  gfx::ComputePipeline& pipeline = rig.pipeline;
  REQUIRE_MESSAGE(
      gfx::create_compute_pipeline(device, rig.module, "cached_hit_main",
                                   std::span<const gfx::DescriptorSetLayoutHandle>(&set_layout, 1),
                                   sizeof(u64), pipeline, &error),
      error);

  u32 out[4][4] = {};
  const auto probe = [&](u64 table_address, u32 entry, u32 where) {
    mesh_desc.deform_slots = table_address;
    std::memcpy(b_mesh.mapped, &mesh_desc, sizeof(mesh_desc));
    CachedHitParams params;
    params.clusters = b_clusters.address;
    params.mesh = b_mesh.address;
    params.triangles = b_triangles.address;
    params.instances = b_instance.address;
    params.out = b_out.address;
    params.entry = entry;
    params.where = where;
    std::memcpy(b_params.mapped, &params, sizeof(params));
    std::memset(b_out.mapped, 0xcd, k_out_bytes);
    const u64 address = b_params.address;
    const bool ran = gfx::submit_immediate(
        device,
        [&](gfx::CommandList cb) {
          cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
          bindless.bind(cb, gfx::BindPoint::Compute);
          cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(u64), &address);
          cb.dispatch(1, 1, 1);
        },
        &error);
    std::memcpy(out, b_out.mapped, k_out_bytes);
    return ran;
  };
  // How far the fetched corners lie from the rest pose lifted by `lift`, metres, at the most.
  const u32 packed = mesh.triangles[cluster.triangle_offset];
  const auto off_by = [&](f32 lift) {
    f32 worst = 0.0f;
    for (u32 k = 0; k < 3; ++k) {
      const Vec3 rest = geometry::dequantize_position(
          mesh, cluster.vertex_offset + geometry::ClusterMesh::unpack(packed, k));
      f32 got[3];
      std::memcpy(got, out[k], sizeof(got));
      worst = std::fmax(worst, std::fabs(got[0] - rest.x));
      worst = std::fmax(worst, std::fabs(got[1] - (rest.y + lift)));
      worst = std::fmax(worst, std::fabs(got[2] - rest.z));
    }
    return worst;
  };

  // An unmarked entry takes its block, so the pool and its table are there to be read.
  REQUIRE_MESSAGE(probe(b_table.address, k_middle, 0), error);
  CHECK(out[3][0] == 0u);
  CHECK(off_by(k_lift) < 1.0e-4f);

  // Both forms a cached structure's name takes: the drawn one's and the shadow caster's.
  const u32 names[] = {k_hit_cached | gfx::k_cluster_cache_geometry,
                       k_hit_cached | gfx::k_cluster_cache_geometry | gfx::k_cluster_cache_caster};
  for (const u32 marked : names) {
    CAPTURE(marked);
    REQUIRE_MESSAGE(probe(b_table.address, marked, 1), error);
    const u64 offset = u64{out[0][0]} | (u64{out[0][1]} << 32);
    // The shader hands the device a 32-bit index, a stride of four bytes and a 64-bit base, and
    // nothing in it says where the index grows to the address's width. Grown before the product it
    // is unsigned or signed; grown after it, the product is a 32-bit one and has lost its top two
    // bits, the mark among them (signed or not is then one answer: bit 31 of both names' product is
    // clear). An index inside a real table gives the same address all three ways. An answer that is
    // none of them is not one to move an address by.
    const u64 as_unsigned = u64{marked} * sizeof(u32);
    const u64 as_signed =
        static_cast<u64>(i64{static_cast<i32>(marked)} * static_cast<i64>(sizeof(u32)));
    const u64 as_narrow = static_cast<u32>(as_unsigned);
    const std::string way = offset == as_unsigned ? "unsigned, widened before the product"
                            : offset == as_signed ? "signed, widened before the product"
                            : offset == as_narrow ? "a 32-bit product, widened after it"
                                                  : "none of the three ways";
    MESSAGE("marked index " << hex_of(marked) << ": the device's offset is " << hex_of(offset)
                            << ", " << way << " (unsigned " << hex_of(as_unsigned) << ", signed "
                            << hex_of(as_signed) << ", 32-bit " << hex_of(as_narrow) << ")");
    REQUIRE((offset == as_unsigned || offset == as_signed || offset == as_narrow));
    const u64 moved = b_table.address + k_middle * sizeof(u32) - offset;
    REQUIRE(moved != 0u);
    REQUIRE_MESSAGE(probe(moved, marked, 0), error);
    CHECK(out[3][0] == gfx::k_no_pool_slot);
    CHECK(off_by(0.0f) < 1.0e-4f);
  }
}
