// The per-frame deformed-vertex pool (docs/plan/04-renderer.md §4.3, ADR-0026 decision 7,
// experiment E25). One scene, two instances of one mesh with the same world transform: instance
// 0 reads its positions out of the pool, instance 1 off the mesh's 16-bit grid. Three things are
// asserted here, and they are what makes the pool safe to build the rest of the engine on:
//
//   1. With the **identity** deformer — the pass writes the rest pose — the mesh, vertex, and
//      software rasterizers draw the deformed instance as they draw the rigid one: the same
//      coverage and the same id on every pixel, with the depth agreeing to an ulp (the rigid
//      path dequantizes in the rasterizer, the deformed one reads the float the pass stored, and
//      the two compilations round the same expression differently in the last bit). The pool's
//      slots outside the LOD cut keep the sentinel they were filled with, which is the cost rule
//      (`the cut, not the mesh`) written as an assertion.
//   2. With the **wave** deformer the rasterized picture and a KHR ray-traced picture built from
//      the same pool positions agree the way two rasterizers do, and both differ from the rigid
//      instance, so the deformation really reaches every position reader.
//   3. The cluster acceleration structure **templates** variant — templates built once from the
//      rest pose, instantiated per frame from the pool — traces the same picture as rebuilding
//      the cluster structures every frame, and costs less to do it.
//
// Test 1 runs on any device with 64-bit buffer atomics (its mesh-path third needs
// VK_EXT_mesh_shader and is skipped by name without it); 2 needs VK_KHR_ray_query; 3 needs
// VK_NV_cluster_acceleration_structure (NVIDIA RTX).
#include "raster_path.h"
#include "water_reference.h"

#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/acceleration.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/cluster_acceleration.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/flora_motion.h>
#include <domain/gfx/frame.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/ray_visibility.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/water_live_grid.h>
#include <domain/gfx/water_swash.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <shaders/cluster_mesh.spv.h>
#include <shaders/cluster_sw_raster.spv.h>
#include <shaders/cluster_vertex.spv.h>
#include <shaders/deform.spv.h>
#include <shaders/deform_group128.spv.h>
#include <shaders/ray_visibility.spv.h>
#include <string>

using namespace engine;

namespace {

constexpr u32 k_w = 320;
constexpr u32 k_h = 240;
constexpr u32 k_sentinel = 0x7fc00000u;  // a quiet NaN: no deformer ever writes it
// Pool vertices past the cut's blocks. The pass must leave them alone, which is what says the
// suballocation is packed and bounded rather than scattered over the mesh's whole vertex range.
constexpr u32 k_pool_slack = 1024;
constexpr f32 k_amplitude = 0.02f;  // of the mesh's grid box, as engine-view defaults

void make_terrain(u32 n, f32 extent, Vector<Vec3>& positions, Vector<u32>& indices) {
  for (u32 z = 0; z < n; ++z) {
    for (u32 x = 0; x < n; ++x) {
      const f32 fx = -extent + 2.0f * extent * static_cast<f32>(x) / (n - 1);
      const f32 fz = -extent + 2.0f * extent * static_cast<f32>(z) / (n - 1);
      const f32 h = 0.9f * std::sin(fx * 0.55f) * std::cos(fz * 0.4f) +
                    0.35f * std::sin(fx * 1.7f + fz * 1.1f);
      positions.push_back(Vec3{fx, h, fz});
    }
  }
  for (u32 z = 0; z + 1 < n; ++z) {
    for (u32 x = 0; x + 1 < n; ++x) {
      const u32 a = z * n + x;
      indices.push_back(a);
      indices.push_back(a + n);
      indices.push_back(a + 1);
      indices.push_back(a + 1);
      indices.push_back(a + n);
      indices.push_back(a + n + 1);
    }
  }
}

f32 depth_of(u64 word) {
  const u32 bits = static_cast<u32>(word >> 32);
  f32 depth = 0.0f;
  std::memcpy(&depth, &bits, 4);
  return depth;
}

struct Comparison {
  u32 covered_a = 0;
  u32 coverage_mismatch = 0;
  u32 both = 0;
  u32 id_mismatch = 0;
  u32 word_mismatch = 0;
  f32 max_depth_diff = 0.0f;
};

Comparison compare(const u64* a, const u64* b, u32 count) {
  Comparison c;
  for (u32 i = 0; i < count; ++i) {
    const bool in_a = a[i] != 0;
    const bool in_b = b[i] != 0;
    c.covered_a += in_a;
    if (a[i] != b[i]) ++c.word_mismatch;
    if (in_a != in_b) ++c.coverage_mismatch;
    if (in_a && in_b) {
      ++c.both;
      if (static_cast<u32>(a[i]) != static_cast<u32>(b[i])) {
        ++c.id_mismatch;
      } else {
        const f32 diff = std::fabs(depth_of(a[i]) - depth_of(b[i]));
        c.max_depth_diff = diff > c.max_depth_diff ? diff : c.max_depth_diff;
      }
    }
  }
  return c;
}

// The scene every case here draws: one terrain mesh, its LOD cut from a fixed camera, and two
// instances of it in the same place — instance 0 deformed, instance 1 rigid. The two visible
// lists hold the same clusters in the same order under the two instances, so a visibility id is
// the same word in both pictures and the two can be compared directly.
struct DeformScene {
  geometry::ClusterLodMesh lod;
  Vector<u32> cut;  // global cluster indices, the LOD cut of the camera below
  u32 pool_vertices = 0;
  Mat4 view_proj;
  Mat4 clip_to_ray;  // the ray path's: rotation and projection, no eye (view_ray.h)
  Vec3 eye{0.0f, 9.0f, 24.0f};
  f32 znear = 0.1f;

  gfx::BufferResource clusters;
  gfx::BufferResource triangles;
  gfx::BufferResource quantized;
  gfx::BufferResource attributes;
  gfx::BufferResource vertices;  // rest-pose floats, for the acceleration structure builders
  gfx::BufferResource meshes;
  gfx::BufferResource instances;
  gfx::BufferResource deform_table;
  gfx::BufferResource pool;
  gfx::BufferResource slots;  // u32 per visible entry: its block's first pool vertex
  gfx::BufferResource count_buffer;
  gfx::BufferResource visible[2];  // {0, cluster} and {1, cluster} per cut entry
  Vector<u32> slot_table;          // the CPU's copy of what the allocator would have written
  u32 cut_vertices = 0;            // what the cut's blocks take: the pool's occupancy

  bool create(const gfx::Device& device, u32 grid, u32 deform_kind, std::string* error,
              const geometry::ClusterLodOptions& options = {}) {
    Vector<Vec3> positions;
    Vector<u32> indices;
    make_terrain(grid, 10.0f, positions, indices);
    if (!geometry::build_cluster_lod(positions, indices, options, lod, error)) return false;

    const f32 fov_y = radians(60.0f);
    const Mat4 projection = perspective_reversed_z(fov_y, static_cast<f32>(k_w) / k_h, znear);
    const Mat4 eye_view = look_at(eye, Vec3{}, Vec3{0, 1, 0});
    view_proj = projection * eye_view;
    clip_to_ray = gfx::clip_to_ray(projection, eye_view);
    const Frustum frustum = frustum_from_view_proj(view_proj);
    geometry::LodView view;
    view.camera = eye;
    view.znear = znear;
    view.proj_scale = 1.0f / std::tan(fov_y * 0.5f) * static_cast<f32>(k_h) * 0.5f;
    view.threshold_px = 1.0f;
    for (u32 i = 0; i < lod.mesh.clusters.size(); ++i) {
      const geometry::ClusterDesc& c = lod.mesh.clusters[i];
      if (frustum_contains_sphere(frustum, c.center, c.radius) &&
          geometry::lod_selects(lod.lod[i], view)) {
        cut.push_back(i);
      }
    }
    if (cut.size() < 8) {
      if (error != nullptr) *error = "the camera selects too few clusters";
      return false;
    }

    // The pool is suballocated per **visible entry**, so its occupancy is the cut's vertices and
    // not the mesh's. The allocator that does this on the GPU (`deform_alloc.slang`) is a prefix
    // sum over exactly these numbers in exactly this order, and writing the same table here on the
    // CPU is what lets the cases below check the shaders' half of the contract on its own. The
    // slack past the cut is what the sentinel case reads: a block the frame did not hand out must
    // come back untouched.
    for (const u32 c : cut) {
      slot_table.push_back(cut_vertices);
      cut_vertices += lod.mesh.clusters[c].vertex_count;
    }
    pool_vertices = cut_vertices + k_pool_slack;
    constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
    constexpr gfx::BufferUsage k_address = k_storage | gfx::BufferUsage::ShaderDeviceAddress;
    const gfx::BufferUsage k_pool_usage = k_address | gfx::BufferUsage::TransferDst |
                                          gfx::BufferUsage::TransferSrc | gfx::k_build_input_usage;
    if (!gfx::upload_buffer(device, lod.mesh.clusters.data(),
                            lod.mesh.clusters.size() * sizeof(geometry::ClusterDesc), k_storage,
                            clusters, error) ||
        !gfx::upload_buffer(device, lod.mesh.triangles.data(),
                            lod.mesh.triangles.size() * sizeof(u32), k_storage, triangles, error) ||
        !gfx::upload_buffer(device, lod.mesh.quantized.data(),
                            lod.mesh.quantized.size() * sizeof(u16), k_storage, quantized, error) ||
        !gfx::upload_buffer(device, lod.mesh.attributes.data(),
                            lod.mesh.attributes.size() * sizeof(geometry::VertexAttributes),
                            k_storage, attributes, error) ||
        !gfx::upload_buffer(device, lod.mesh.vertices.data(),
                            lod.mesh.vertices.size() * sizeof(Vec3),
                            k_storage | gfx::k_build_input_usage, vertices, error) ||
        !gfx::create_buffer(device, u64{pool_vertices} * 3 * sizeof(f32), k_pool_usage, false, pool,
                            error)) {
      return false;
    }
    // What is left on the instance is which deformer it plays; where in the pool it writes is the
    // per-entry table above.
    gfx::DeformDesc desc{};
    desc.stages = gfx::k_deform_stage_procedural | deform_kind;
    gfx::MeshDesc mesh_desc{};
    mesh_desc.quant = Vec4{lod.mesh.quant_origin, lod.mesh.quant_scale};
    mesh_desc.cluster_count = lod.mesh.clusters.size();
    gfx::InstanceDesc table[2];
    for (gfx::InstanceDesc& instance : table)
      gfx::set_instance_transform(instance, Mat4::identity());
    table[0].deform = 0;  // the deformed one
    table[1].deform = gfx::k_invalid_deform;
    Vector<u32> entries[2];
    for (u32 k = 0; k < 2; ++k) {
      for (const u32 c : cut) {
        entries[k].push_back(k);
        entries[k].push_back(c);
      }
    }
    const u32 count = cut.size();
    if (!gfx::upload_buffer(device, &desc, sizeof(desc), k_storage, deform_table, error) ||
        !gfx::upload_buffer(device, table, sizeof(table), k_storage, instances, error) ||
        !gfx::upload_buffer(device, slot_table.data(), slot_table.size() * sizeof(u32), k_storage,
                            slots, error) ||
        !gfx::upload_buffer(device, &count, sizeof(count), k_storage, count_buffer, error)) {
      return false;
    }
    mesh_desc.quantized = quantized.address;
    mesh_desc.deform_pool = pool.address;
    mesh_desc.deform_slots = slots.address;
    if (!gfx::upload_buffer(device, &mesh_desc, sizeof(mesh_desc), k_storage, meshes, error))
      return false;
    for (u32 k = 0; k < 2; ++k) {
      if (!gfx::upload_buffer(device, entries[k].data(), entries[k].size() * sizeof(u32), k_storage,
                              visible[k], error)) {
        return false;
      }
    }
    return true;
  }

  u32 cut_count() const noexcept { return cut.size(); }

  gfx::DeformParams params(f32 time) const noexcept {
    gfx::DeformParams p{};
    p.clusters = clusters.address;
    p.instances = instances.address;
    p.meshes = meshes.address;
    p.attributes = attributes.address;
    p.visible = visible[0].address;  // the deformed instance's list
    p.visible_count = count_buffer.address;
    p.pool = pool.address;
    p.deform = deform_table.address;
    p.slots = slots.address;
    p.time = time;
    p.amplitude = k_amplitude;
    p.max_entries = cut.size();
    p.visible_offset = 0;
    return p;
  }

  gfx::ClusterDrawParams draw(u32 instance) const noexcept {
    gfx::ClusterDrawParams d{};
    d.view_proj = view_proj;
    d.clusters = clusters.address;
    d.mesh = meshes.address;
    d.instances = instances.address;
    d.triangles = triangles.address;
    d.visible = visible[instance].address;
    d.extent = gfx::draw_extent(k_w, k_h);
    return d;
  }

  void destroy(const gfx::Device& device) noexcept {
    for (gfx::BufferResource* b :
         {&clusters, &triangles, &quantized, &attributes, &vertices, &meshes, &instances,
          &deform_table, &pool, &slots, &count_buffer, &visible[0], &visible[1]}) {
      gfx::destroy_buffer(device, *b);
    }
  }
};

}  // namespace

TEST_CASE("deform: the identity deformer draws exactly what the rigid instance draws") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;
  const bool have_mesh = gfx_test::part(device, "the mesh path", {gfx_test::Need::MeshShader});

  DeformScene scene;
  REQUIRE_MESSAGE(scene.create(device, 97, gfx::k_deform_identity, &error), error);
  const u32 cut_count = scene.cut_count();
  const u32 triangles_per_cluster = geometry::ClusterLodOptions{}.max_triangles;

  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  constexpr gfx::BufferUsage k_address = k_storage | gfx::BufferUsage::ShaderDeviceAddress;
  const gfx::BufferUsage k_vis =
      k_address | gfx::BufferUsage::TransferDst | gfx::BufferUsage::TransferSrc;
  const u64 vis_bytes = u64{k_w} * k_h * sizeof(u64);
  const u64 pool_bytes = u64{scene.pool_vertices} * 3 * sizeof(f32);
  gfx::BufferResource vis[6];  // vertex, software, mesh; deformed then rigid in each pair
  gfx::BufferResource host;
  for (gfx::BufferResource& v : vis)
    REQUIRE(gfx::create_buffer(device, vis_bytes, k_vis, false, v, &error));
  REQUIRE(gfx::create_buffer(device, vis_bytes * 6 + pool_bytes, gfx::BufferUsage::TransferDst,
                             true, host, &error));

  gfx::FrameContext frames;
  gfx::BindlessSet bindless;
  REQUIRE(frames.create(device, 1, &error));
  REQUIRE(bindless.create(device, gfx::BindlessConfig{}, &error));
  gfx::ShaderModuleHandle vertex_module = gfx::create_shader_module(
      device, shaders::k_cluster_vertex_spirv, shaders::k_cluster_vertex_spirv_size, &error);
  gfx::ShaderModuleHandle sw_module = gfx::create_shader_module(
      device, shaders::k_cluster_sw_raster_spirv, shaders::k_cluster_sw_raster_spirv_size, &error);
  gfx::ShaderModuleHandle deform_module = gfx::create_shader_module(
      device, shaders::k_deform_spirv, shaders::k_deform_spirv_size, &error);
  REQUIRE(vertex_module.valid());
  REQUIRE(sw_module.valid());
  REQUIRE(deform_module.valid());
  gfx::GraphicsPipelineDesc vertex_desc;
  vertex_desc.vertex = vertex_module;
  vertex_desc.vertex_entry = "vs_cluster";
  vertex_desc.fragment = vertex_module;
  vertex_desc.fragment_entry = "fs_visibility";
  vertex_desc.layout = bindless.pipeline_layout();
  gfx::PipelineHandle vertex_pipeline = {};
  REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, vertex_desc, vertex_pipeline, &error),
                  error);
  gfx::ComputePipeline sw_pipeline;
  gfx::ComputePipeline deform_pipeline;
  REQUIRE(gfx::create_compute_pipeline(device, sw_module, "sw_raster_main", {},
                                       sizeof(gfx::ClusterDrawParams), sw_pipeline, &error));
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, deform_module, "deform_main", {},
                                               sizeof(gfx::DeformParams), deform_pipeline, &error),
                  error);
  gfx::ShaderModuleHandle mesh_module = {};
  gfx::PipelineHandle mesh_pipeline = {};
  if (have_mesh) {
    mesh_module = gfx::create_shader_module(device, shaders::k_cluster_mesh_spirv,
                                            shaders::k_cluster_mesh_spirv_size, &error);
    REQUIRE(mesh_module.valid());
    gfx::MeshPipelineDesc mesh_desc;
    mesh_desc.mesh = mesh_module;
    mesh_desc.fragment = mesh_module;
    mesh_desc.fragment_entry = "fs_visibility";
    mesh_desc.layout = bindless.pipeline_layout();
    REQUIRE(gfx::create_mesh_pipeline(device, mesh_desc, mesh_pipeline, &error));
  }

  gfx::ClusterDrawParams draws[6];
  for (u32 i = 0; i < 6; ++i) {
    draws[i] = scene.draw(i % 2);  // even: the deformed instance, odd: the rigid one
    draws[i].visibility = vis[i].address;
  }
  const gfx::DeformParams deform_params = scene.params(0.0f);

  gfx::RenderGraph graph(device);
  gfx::RgBuffer rg_vis[6];
  for (u32 i = 0; i < 6; ++i)
    rg_vis[i] = graph.import_buffer("vis", vis[i]);
  const gfx::RgBuffer rg_pool = graph.import_buffer("pool", scene.pool);
  const gfx::RgBuffer rg_host = graph.import_buffer("host", host);
  graph.add_pass(
      "reset", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) {
        for (const gfx::RgBuffer& v : rg_vis)
          b.write(v, gfx::Access::TransferWrite);
        b.write(rg_pool, gfx::Access::TransferWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        for (const gfx::BufferResource& v : vis)
          cb.fill_buffer(v.buffer, 0, gfx::k_whole_size, 0);
        // Every slot a sentinel: only the cut's may come back as a number.
        cb.fill_buffer(scene.pool.buffer, 0, gfx::k_whole_size, k_sentinel);
      });
  graph.add_pass(
      "deform", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) { b.write(rg_pool, gfx::Access::ComputeWrite); },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        cb.bind_pipeline(gfx::BindPoint::Compute, deform_pipeline.pipeline);
        cb.push_constants(deform_pipeline.layout, gfx::ShaderStage::Compute, 0,
                          sizeof(deform_params), &deform_params);
        cb.dispatch(cut_count, 1, 1);
      });
  for (u32 i = 0; i < 6; ++i) {
    const bool software = i / 2 == 1;
    const bool mesh_path = i / 2 == 2;
    if (mesh_path && !have_mesh) continue;
    const gfx::ClusterDrawParams* params = &draws[i];
    if (software) {
      graph.add_pass(
          "software", gfx::PassKind::Compute,
          [&, i](gfx::PassBuilder& b) {
            b.write(rg_vis[i], gfx::Access::ComputeReadWrite);
            b.read(rg_pool, gfx::Access::ComputeRead);
          },
          [&, params](gfx::CommandList cb, gfx::RenderGraph&) {
            cb.bind_pipeline(gfx::BindPoint::Compute, sw_pipeline.pipeline);
            cb.push_constants(sw_pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(*params),
                              params);
            cb.dispatch(cut_count, 1, 1);
          });
      continue;
    }
    graph.add_pass(
        "raster", gfx::PassKind::Raster,
        [&, i, mesh_path](gfx::PassBuilder& b) {
          b.render_area(k_w, k_h);
          b.write(rg_vis[i], gfx::Access::FragmentReadWrite);
          b.read(rg_pool, mesh_path ? gfx::Access::MeshRead : gfx::Access::VertexRead);
        },
        [&, params, mesh_path](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Graphics, mesh_path ? mesh_pipeline : vertex_pipeline);
          bindless.bind(cb, gfx::BindPoint::Graphics);
          cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0, sizeof(*params),
                            params);
          if (mesh_path) {
            cb.draw_mesh_tasks(cut_count, 1, 1);
          } else {
            cb.draw(triangles_per_cluster * 3, cut_count, 0, 0);
          }
        });
  }
  graph.add_pass(
      "readback", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) {
        for (const gfx::RgBuffer& v : rg_vis)
          b.read(v, gfx::Access::TransferRead);
        b.read(rg_pool, gfx::Access::TransferRead);
        b.write(rg_host, gfx::Access::TransferWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        for (u32 i = 0; i < 6; ++i) {
          const gfx::BufferCopy copy{0, vis_bytes * i, vis_bytes};
          cb.copy_buffer(vis[i].buffer, host.buffer, copy);
        }
        const gfx::BufferCopy pool_copy{0, vis_bytes * 6, pool_bytes};
        cb.copy_buffer(scene.pool.buffer, host.buffer, pool_copy);
      });
  REQUIRE_MESSAGE(graph.compile(&error), error);
  gfx::CommandList commands = frames.begin_frame();
  graph.execute(commands);
  REQUIRE(frames.wait(frames.end_frame()));

  const auto* host_bytes = static_cast<const u8*>(host.mapped);
  const char* names[3] = {"vertex", "software", "mesh"};
  for (u32 path = 0; path < 3; ++path) {
    if (path == 2 && !have_mesh) continue;
    const auto* deformed = reinterpret_cast<const u64*>(host_bytes + vis_bytes * (path * 2));
    const auto* rigid = reinterpret_cast<const u64*>(host_bytes + vis_bytes * (path * 2 + 1));
    const Comparison c = compare(deformed, rigid, k_w * k_h);
    CHECK(c.covered_a > k_w * k_h / 16);
    // Every pixel names the same surface: the same coverage and the same (entry, triangle) id.
    // The depth is not bit-identical everywhere, and cannot be: the rigid path dequantizes in
    // the rasterizer and the deformed path reads the pool slot the pass stored, so the two
    // compilations of the same expression round the multiply and the add differently in the last
    // bit. Measured worst case on the RTX 5090: 1.3e-8 of a reversed-Z depth around 0.005, which
    // is an ulp or two and a hundredth of what a silhouette pixel would cost.
    CHECK(c.coverage_mismatch == 0);
    CHECK(c.id_mismatch == 0);
    CHECK(c.max_depth_diff < 2.0e-7f);
    MESSAGE(std::string(names[path])
            << ": " << c.covered_a << " px covered, coverage mismatch " << c.coverage_mismatch
            << ", id mismatch " << c.id_mismatch << ", worst depth difference " << c.max_depth_diff
            << " over " << c.word_mismatch << " pixels whose depth bits differ");
  }

  // Every slot the allocator handed out holds a number; every slot past the cut's blocks still
  // holds the sentinel. This is the cost rule *and* the suballocation as one assertion: the pass
  // wrote the cut's blocks, they are packed from the front of the pool, and the slack behind them
  // is untouched. The per-instance pool this replaced would have needed one block per instance's
  // whole mesh — 25,135 vertices here for a cut of 1,622.
  const auto* pool_words = reinterpret_cast<const u32*>(host_bytes + vis_bytes * 6);
  u32 in_cut_untouched = 0;
  u32 outside_written = 0;
  for (u32 v = 0; v < scene.pool_vertices; ++v) {
    bool sentinel = true;
    for (u32 k = 0; k < 3; ++k)
      sentinel = sentinel && pool_words[v * 3 + k] == k_sentinel;
    if (v < scene.cut_vertices) {
      in_cut_untouched += sentinel ? 1 : 0;
    } else {
      outside_written += sentinel ? 0 : 1;
    }
  }
  CHECK(scene.cut_vertices > 0);
  CHECK(scene.cut_vertices < scene.pool_vertices);  // or the check below proves nothing
  CHECK(in_cut_untouched == 0);
  CHECK(outside_written == 0);
  MESSAGE("pool: " << scene.cut_vertices << " of " << scene.pool_vertices
                   << " vertices written for a cut of " << cut_count << " of "
                   << scene.lod.mesh.clusters.size() << " clusters; the mesh has "
                   << scene.lod.mesh.vertices.size());

  graph.reset();
  if (mesh_pipeline.valid()) gfx::destroy_pipeline(device, mesh_pipeline);
  if (mesh_module.valid()) gfx::destroy_shader_module(device, mesh_module);
  gfx::destroy_pipeline(device, vertex_pipeline);
  gfx::destroy_compute_pipeline(device, sw_pipeline);
  gfx::destroy_compute_pipeline(device, deform_pipeline);
  gfx::destroy_shader_module(device, vertex_module);
  gfx::destroy_shader_module(device, sw_module);
  gfx::destroy_shader_module(device, deform_module);
  bindless.destroy();
  frames.destroy();
  scene.destroy(device);
  gfx::destroy_buffer(device, host);
  for (gfx::BufferResource& v : vis)
    gfx::destroy_buffer(device, v);
  device.destroy();
}

// R303 (docs/experiments/deform-dispatch.md, "The group's width"): the pool pass's group is 64
// threads wide, and a cluster wider than the group is walked in steps of it. Held here against the
// same source compiled at the 128 it had before (`deform_group128.slang`): both modules run every
// per-vertex loop of `deform_main` — the procedural chain (the wave), a terrain level with no
// table, a water body with no surface, a tree and a field with no motion — over a cut built with
// clusters of up to 255 vertices, so one is wider than either group, and each loop's pool and
// normal-pool bytes must be the same word for word, every block of the cut written, and nothing
// past it. A stride that disagrees with the group leaves a wide cluster's tail unwritten. (The
// live water loop needs a grid and is held by its own case below at the shipped width.)
TEST_CASE("deform: the pool pass writes the same bytes at a group of 64 and of 128") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;

  geometry::ClusterLodOptions wide;
  wide.max_vertices = 255;
  wide.max_triangles = 256;
  DeformScene scene;
  REQUIRE_MESSAGE(scene.create(device, 97, gfx::k_deform_wave, &error, wide), error);
  u32 widest = 0;
  for (const u32 c : scene.cut)
    widest = std::max(widest, scene.lod.mesh.clusters[c].vertex_count);
  // Wider than the old group too, so both modules take more than one step over it.
  REQUIRE_MESSAGE(widest > 128, "the widest cluster of the cut holds " << widest << " vertices");

  constexpr u32 k_stages[] = {
      gfx::k_deform_stage_procedural | gfx::k_deform_wave,
      gfx::k_deform_stage_terrain,
      gfx::k_deform_stage_water,
      gfx::k_deform_stage_flora,
      gfx::k_deform_stage_flora | gfx::k_deform_flora_field,
  };
  constexpr u32 k_stage_count = sizeof(k_stages) / sizeof(k_stages[0]);
  const char* stage_names[k_stage_count] = {"chain (wave)", "terrain", "water", "tree", "field"};
  gfx::DeformDesc descs[k_stage_count] = {};
  for (u32 s = 0; s < k_stage_count; ++s)
    descs[s].stages = k_stages[s];

  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  const gfx::BufferUsage k_normal_usage = k_storage | gfx::BufferUsage::ShaderDeviceAddress |
                                          gfx::BufferUsage::TransferDst |
                                          gfx::BufferUsage::TransferSrc;
  const u64 pool_bytes = u64{scene.pool_vertices} * 3 * sizeof(f32);
  const u64 normal_bytes = u64{scene.pool_vertices} * sizeof(u32);
  const u64 side_bytes = pool_bytes + normal_bytes;
  gfx::BufferResource table;
  gfx::BufferResource normals;
  gfx::BufferResource host;
  REQUIRE(gfx::upload_buffer(device, descs, sizeof(descs), k_storage, table, &error));
  REQUIRE(gfx::create_buffer(device, normal_bytes, k_normal_usage, false, normals, &error));
  REQUIRE(gfx::create_buffer(device, side_bytes * k_stage_count * 2, gfx::BufferUsage::TransferDst,
                             true, host, &error));

  gfx::FrameContext frames;
  REQUIRE(frames.create(device, 1, &error));
  gfx::ShaderModuleHandle modules[2] = {
      gfx::create_shader_module(device, shaders::k_deform_spirv, shaders::k_deform_spirv_size,
                                &error),
      gfx::create_shader_module(device, shaders::k_deform_group128_spirv,
                                shaders::k_deform_group128_spirv_size, &error)};
  gfx::ComputePipeline pipelines[2];
  for (u32 m = 0; m < 2; ++m) {
    REQUIRE(modules[m].valid());
    REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, modules[m], "deform_main", {},
                                                 sizeof(gfx::DeformParams), pipelines[m], &error),
                    error);
  }
  gfx::DeformParams params[k_stage_count];
  for (u32 s = 0; s < k_stage_count; ++s) {
    params[s] = scene.params(0.37f);
    params[s].deform = table.address + u64{s} * sizeof(gfx::DeformDesc);
    params[s].normal_pool = normals.address;
  }

  gfx::RenderGraph graph(device);
  const gfx::RgBuffer rg_pool = graph.import_buffer("pool", scene.pool);
  const gfx::RgBuffer rg_normals = graph.import_buffer("normals", normals);
  const gfx::RgBuffer rg_host = graph.import_buffer("host", host);
  const u32 cut_count = scene.cut_count();
  for (u32 s = 0; s < k_stage_count; ++s) {
    for (u32 m = 0; m < 2; ++m) {
      const u64 at = side_bytes * (s * 2 + m);
      graph.add_pass(
          "sentinel", gfx::PassKind::Transfer,
          [&](gfx::PassBuilder& b) {
            b.write(rg_pool, gfx::Access::TransferWrite);
            b.write(rg_normals, gfx::Access::TransferWrite);
          },
          [&](gfx::CommandList cb, gfx::RenderGraph&) {
            cb.fill_buffer(scene.pool.buffer, 0, gfx::k_whole_size, k_sentinel);
            cb.fill_buffer(normals.buffer, 0, gfx::k_whole_size, k_sentinel);
          });
      graph.add_pass(
          "deform", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.write(rg_pool, gfx::Access::ComputeWrite);
            b.write(rg_normals, gfx::Access::ComputeWrite);
          },
          [&, s, m](gfx::CommandList cb, gfx::RenderGraph&) {
            cb.bind_pipeline(gfx::BindPoint::Compute, pipelines[m].pipeline);
            cb.push_constants(pipelines[m].layout, gfx::ShaderStage::Compute, 0,
                              sizeof(gfx::DeformParams), &params[s]);
            cb.dispatch(cut_count, 1, 1);
          });
      graph.add_pass(
          "readback", gfx::PassKind::Transfer,
          [&](gfx::PassBuilder& b) {
            b.read(rg_pool, gfx::Access::TransferRead);
            b.read(rg_normals, gfx::Access::TransferRead);
            b.write(rg_host, gfx::Access::TransferWrite);
          },
          [&, at](gfx::CommandList cb, gfx::RenderGraph&) {
            cb.copy_buffer(scene.pool.buffer, host.buffer, gfx::BufferCopy{0, at, pool_bytes});
            cb.copy_buffer(normals.buffer, host.buffer,
                           gfx::BufferCopy{0, at + pool_bytes, normal_bytes});
          });
    }
  }
  REQUIRE_MESSAGE(graph.compile(&error), error);
  gfx::CommandList commands = frames.begin_frame();
  graph.execute(commands);
  REQUIRE(frames.wait(frames.end_frame()));

  const auto* bytes = static_cast<const u8*>(host.mapped);
  for (u32 s = 0; s < k_stage_count; ++s) {
    INFO("stage: ", std::string(stage_names[s]));
    u32 differing = 0;
    u32 unwritten[2] = {0, 0};
    u32 stray[2] = {0, 0};
    for (u32 m = 0; m < 2; ++m) {
      const auto* pool = reinterpret_cast<const u32*>(bytes + side_bytes * (s * 2 + m));
      const auto* normal =
          reinterpret_cast<const u32*>(bytes + side_bytes * (s * 2 + m) + pool_bytes);
      for (u32 v = 0; v < scene.pool_vertices; ++v) {
        const bool sentinel = pool[v * 3] == k_sentinel && pool[v * 3 + 1] == k_sentinel &&
                              pool[v * 3 + 2] == k_sentinel && normal[v] == k_sentinel;
        const bool any_sentinel = pool[v * 3] == k_sentinel || pool[v * 3 + 1] == k_sentinel ||
                                  pool[v * 3 + 2] == k_sentinel || normal[v] == k_sentinel;
        if (v < scene.cut_vertices) {
          unwritten[m] += any_sentinel ? 1 : 0;
        } else {
          stray[m] += sentinel ? 0 : 1;
        }
      }
    }
    const u8* side64 = bytes + side_bytes * (s * 2);
    const u8* side128 = side64 + side_bytes;
    for (u64 w = 0; w < side_bytes / 4; ++w) {
      u32 a = 0;
      u32 b = 0;
      std::memcpy(&a, side64 + w * 4, 4);
      std::memcpy(&b, side128 + w * 4, 4);
      differing += a != b ? 1 : 0;
    }
    CHECK(unwritten[0] == 0);
    CHECK(unwritten[1] == 0);
    CHECK(stray[0] == 0);
    CHECK(stray[1] == 0);
    CHECK(differing == 0);
    MESSAGE(std::string(stage_names[s])
            << ": " << scene.cut_vertices << " vertices in " << cut_count << " blocks (the widest "
            << widest << "), unwritten " << unwritten[0] << " at 64 and " << unwritten[1]
            << " at 128, words differing " << differing);
  }

  graph.reset();
  for (u32 m = 0; m < 2; ++m) {
    gfx::destroy_compute_pipeline(device, pipelines[m]);
    gfx::destroy_shader_module(device, modules[m]);
  }
  frames.destroy();
  scene.destroy(device);
  gfx::destroy_buffer(device, table);
  gfx::destroy_buffer(device, normals);
  gfx::destroy_buffer(device, host);
  device.destroy();
}

TEST_CASE("deform: the wave deformer reaches the rasterizer and the ray path alike") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer, gfx_test::Need::RayQuery})) {
    return;
  }
  DeformScene scene;
  REQUIRE_MESSAGE(scene.create(device, 97, gfx::k_deform_wave, &error), error);
  const u32 cut_count = scene.cut_count();
  const u32 triangles_per_cluster = geometry::ClusterLodOptions{}.max_triangles;

  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  constexpr gfx::BufferUsage k_address = k_storage | gfx::BufferUsage::ShaderDeviceAddress;
  const gfx::BufferUsage k_vis =
      k_address | gfx::BufferUsage::TransferDst | gfx::BufferUsage::TransferSrc;
  const u64 vis_bytes = u64{k_w} * k_h * sizeof(u64);
  gfx::BufferResource vis[3];  // raster deformed, raster rigid, ray traced from the pool
  gfx::BufferResource host;
  gfx::BufferResource ray_params;
  gfx::BufferResource indices16;
  for (gfx::BufferResource& v : vis)
    REQUIRE(gfx::create_buffer(device, vis_bytes, k_vis, false, v, &error));
  REQUIRE(
      gfx::create_buffer(device, vis_bytes * 3, gfx::BufferUsage::TransferDst, true, host, &error));
  REQUIRE(gfx::create_buffer(device, sizeof(gfx::RayVisibilityParams), k_address, true, ray_params,
                             &error));
  // One geometry per cut cluster, positions taken from the pool at the instance's own offset.
  Vector<u16> expanded;
  Vector<u32> expanded_offset;
  for (const u32 c : scene.cut) {
    const geometry::ClusterDesc& desc = scene.lod.mesh.clusters[c];
    expanded_offset.push_back(expanded.size());
    gfx::expand_packed_triangles(
        std::span<const u32>(scene.lod.mesh.triangles.data() + desc.triangle_offset,
                             desc.triangle_count),
        expanded);
  }
  REQUIRE(gfx::upload_buffer(device, expanded.data(), expanded.size() * sizeof(u16),
                             gfx::k_build_input_usage, indices16, &error));
  Vector<gfx::ClusterGeometry> geometries;
  for (u32 k = 0; k < cut_count; ++k) {
    const geometry::ClusterDesc& desc = scene.lod.mesh.clusters[scene.cut[k]];
    gfx::ClusterGeometry g;
    // The pool is packed per visible entry, so entry k's block is where the slot table says.
    g.vertices = scene.pool.address + u64{scene.slot_table[k]} * 12;
    g.vertex_count = desc.vertex_count;
    g.indices = indices16.address + u64{expanded_offset[k]} * sizeof(u16);
    g.triangle_count = desc.triangle_count;
    geometries.push_back(g);
  }
  gfx::AccelerationStructure blas;
  gfx::AccelerationStructure tlas;
  gfx::BufferResource scratch;
  gfx::BufferResource tlas_instances;
  REQUIRE_MESSAGE(gfx::create_blas(device, geometries, gfx::k_build_fast_trace, blas, &error),
                  error);
  REQUIRE(gfx::create_tlas(device, 1, gfx::k_build_fast_trace, tlas, &error));
  REQUIRE(gfx::create_scratch(device,
                              blas.build_scratch_bytes > tlas.build_scratch_bytes
                                  ? blas.build_scratch_bytes
                                  : tlas.build_scratch_bytes,
                              scratch, &error));
  REQUIRE(gfx::create_buffer(device, gfx::k_instance_record_bytes, gfx::k_build_input_usage, true,
                             tlas_instances, &error));
  gfx::TlasInstance record;
  record.blas = blas.address;
  gfx::write_instances(std::span<const gfx::TlasInstance>(&record, 1), tlas_instances.mapped);

  gfx::FrameContext frames;
  gfx::BindlessSet bindless;
  REQUIRE(frames.create(device, 1, &error));
  REQUIRE(bindless.create(device, gfx::BindlessConfig{}, &error));
  const u32 scene_slot = bindless.add_acceleration_structure(tlas.handle);
  REQUIRE(scene_slot != gfx::BindlessSet::k_invalid_slot);
  gfx::ShaderModuleHandle vertex_module = gfx::create_shader_module(
      device, shaders::k_cluster_vertex_spirv, shaders::k_cluster_vertex_spirv_size, &error);
  gfx::ShaderModuleHandle deform_module = gfx::create_shader_module(
      device, shaders::k_deform_spirv, shaders::k_deform_spirv_size, &error);
  gfx::ShaderModuleHandle trace_module = gfx::create_shader_module(
      device, shaders::k_ray_visibility_spirv, shaders::k_ray_visibility_spirv_size, &error);
  REQUIRE(vertex_module.valid());
  REQUIRE(deform_module.valid());
  REQUIRE(trace_module.valid());
  gfx::GraphicsPipelineDesc vertex_desc;
  vertex_desc.vertex = vertex_module;
  vertex_desc.vertex_entry = "vs_cluster";
  vertex_desc.fragment = vertex_module;
  vertex_desc.fragment_entry = "fs_visibility";
  vertex_desc.layout = bindless.pipeline_layout();
  gfx::PipelineHandle vertex_pipeline = {};
  REQUIRE(gfx::create_graphics_pipeline(device, vertex_desc, vertex_pipeline, &error));
  gfx::ComputePipeline deform_pipeline;
  gfx::ComputePipeline trace_pipeline;
  REQUIRE(gfx::create_compute_pipeline(device, deform_module, "deform_main", {},
                                       sizeof(gfx::DeformParams), deform_pipeline, &error));
  const gfx::DescriptorSetLayoutHandle set_layout = bindless.layout();
  REQUIRE(
      gfx::create_compute_pipeline(device, trace_module, "trace_main",
                                   std::span<const gfx::DescriptorSetLayoutHandle>(&set_layout, 1),
                                   sizeof(u64), trace_pipeline, &error));

  gfx::ClusterDrawParams draw_deformed = scene.draw(0);
  draw_deformed.visibility = vis[0].address;
  gfx::ClusterDrawParams draw_rigid = scene.draw(1);
  draw_rigid.visibility = vis[1].address;
  const gfx::DeformParams deform_params = scene.params(0.75f);
  gfx::RayVisibilityParams ray{};
  ray.view_proj = scene.view_proj;
  ray.clip_to_ray = scene.clip_to_ray;
  ray.camera = Vec4{scene.eye, 0.0f};
  ray.output = vis[2].address;
  ray.instance_base = 0;  // one geometry per cut entry, in cut order: the visible index outright
  ray.width = k_w;
  ray.height = k_h;
  ray.scene = scene_slot;
  ray.visible = draw_deformed.visible;  // the entry's pair is the id (gfx.md, "The tie rule")
  ray.instances = draw_deformed.instances;
  ray.meshes = draw_deformed.mesh;
  std::memcpy(ray_params.mapped, &ray, sizeof(ray));
  const u64 ray_address = ray_params.address;

  // Frame A: fill the pool, then build the bottom-level structure from it. The build reads the
  // pool, so it cannot share a command buffer with the pass that writes it without the barrier
  // the graph would give; this keeps the two plainly separate.
  REQUIRE(gfx::submit_immediate(
      device,
      [&](gfx::CommandList cb) {
        cb.bind_pipeline(gfx::BindPoint::Compute, deform_pipeline.pipeline);
        cb.push_constants(deform_pipeline.layout, gfx::ShaderStage::Compute, 0,
                          sizeof(deform_params), &deform_params);
        cb.dispatch(cut_count, 1, 1);
      },
      &error));
  REQUIRE(gfx::submit_immediate(
      device,
      [&](gfx::CommandList cb) {
        gfx::build_blas(cb, blas, geometries, gfx::k_build_fast_trace, scratch);
        gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AccelerationBuild,
                                        gfx::MemoryAccess::AccelerationStructureRead);
        gfx::build_tlas(cb, tlas, tlas_instances.address, 1, gfx::k_build_fast_trace, scratch);
        gfx::acceleration_build_barrier(cb, gfx::PipelineStage::ComputeShader,
                                        gfx::MemoryAccess::AccelerationStructureRead);
      },
      &error));

  gfx::RenderGraph graph(device);
  gfx::RgBuffer rg_vis[3];
  for (u32 i = 0; i < 3; ++i)
    rg_vis[i] = graph.import_buffer("vis", vis[i]);
  const gfx::RgBuffer rg_pool = graph.import_buffer("pool", scene.pool);
  const gfx::RgBuffer rg_host = graph.import_buffer("host", host);
  graph.add_pass(
      "reset", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) {
        for (const gfx::RgBuffer& v : rg_vis)
          b.write(v, gfx::Access::TransferWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        for (const gfx::BufferResource& v : vis)
          cb.fill_buffer(v.buffer, 0, gfx::k_whole_size, 0);
      });
  for (u32 i = 0; i < 2; ++i) {
    const gfx::ClusterDrawParams* params = i == 0 ? &draw_deformed : &draw_rigid;
    graph.add_pass(
        "raster", gfx::PassKind::Raster,
        [&, i](gfx::PassBuilder& b) {
          b.render_area(k_w, k_h);
          b.write(rg_vis[i], gfx::Access::FragmentReadWrite);
          b.read(rg_pool, gfx::Access::VertexRead);
        },
        [&, params](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Graphics, vertex_pipeline);
          bindless.bind(cb, gfx::BindPoint::Graphics);
          cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0, sizeof(*params),
                            params);
          cb.draw(triangles_per_cluster * 3, cut_count, 0, 0);
        });
  }
  graph.add_pass(
      "trace", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) { b.write(rg_vis[2], gfx::Access::ComputeWrite); },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        cb.bind_pipeline(gfx::BindPoint::Compute, trace_pipeline.pipeline);
        bindless.bind(cb, gfx::BindPoint::Compute);
        cb.push_constants(trace_pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                          &ray_address);
        cb.dispatch(gfx::ray_visibility_group_count(k_w), gfx::ray_visibility_group_count(k_h), 1);
      });
  graph.add_pass(
      "readback", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) {
        for (const gfx::RgBuffer& v : rg_vis)
          b.read(v, gfx::Access::TransferRead);
        b.write(rg_host, gfx::Access::TransferWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        for (u32 i = 0; i < 3; ++i) {
          const gfx::BufferCopy copy{0, vis_bytes * i, vis_bytes};
          cb.copy_buffer(vis[i].buffer, host.buffer, copy);
        }
      });
  REQUIRE_MESSAGE(graph.compile(&error), error);
  gfx::CommandList commands = frames.begin_frame();
  graph.execute(commands);
  REQUIRE(frames.wait(frames.end_frame()));

  const auto* deformed = static_cast<const u64*>(host.mapped);
  const u64* rigid = deformed + u64{k_w} * k_h;
  const u64* traced = rigid + u64{k_w} * k_h;
  const Comparison moved = compare(deformed, rigid, k_w * k_h);
  const Comparison rt = compare(deformed, traced, k_w * k_h);
  CHECK(moved.covered_a > k_w * k_h / 16);
  // The deformer has to have done something, or the comparison below proves nothing.
  CHECK(moved.word_mismatch > moved.covered_a / 8);
  // Raster against the ray path built from the same pool: the usual shared-edge tolerances.
  CHECK(rt.coverage_mismatch * 200 <= rt.covered_a);
  CHECK(rt.id_mismatch * 100 <= rt.both);
  CHECK(rt.max_depth_diff < 2e-3f);
  MESSAGE("wave: " << moved.covered_a << " px covered, " << moved.word_mismatch
                   << " differ from the rigid instance; raster vs rt coverage mismatch "
                   << rt.coverage_mismatch << ", id mismatch " << rt.id_mismatch << " of "
                   << rt.both << ", depth " << rt.max_depth_diff);

  graph.reset();
  gfx::destroy_pipeline(device, vertex_pipeline);
  gfx::destroy_compute_pipeline(device, deform_pipeline);
  gfx::destroy_compute_pipeline(device, trace_pipeline);
  gfx::destroy_shader_module(device, vertex_module);
  gfx::destroy_shader_module(device, deform_module);
  gfx::destroy_shader_module(device, trace_module);
  bindless.destroy();
  frames.destroy();
  gfx::destroy_acceleration_structure(device, blas);
  gfx::destroy_acceleration_structure(device, tlas);
  scene.destroy(device);
  for (gfx::BufferResource* b : {&host, &ray_params, &indices16, &scratch, &tlas_instances})
    gfx::destroy_buffer(device, *b);
  for (gfx::BufferResource& v : vis)
    gfx::destroy_buffer(device, v);
  device.destroy();
}

TEST_CASE("deform: instantiated cluster templates trace what the rebuilt clusters trace") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer, gfx_test::Need::RayQuery,
                                  gfx_test::Need::ClusterAccelerationStructure})) {
    return;
  }
  gfx::ClusterAsProperties props;
  REQUIRE(gfx::cluster_as_properties(device, props));
  MESSAGE("template alignment " << props.template_alignment << ", cluster alignment "
                                << props.cluster_alignment);
  DeformScene scene;
  REQUIRE_MESSAGE(scene.create(device, 97, gfx::k_deform_wave, &error), error);
  const u32 cut_count = scene.cut_count();
  const u32 cluster_count = scene.lod.mesh.clusters.size();

  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  constexpr gfx::BufferUsage k_address = k_storage | gfx::BufferUsage::ShaderDeviceAddress;
  const gfx::BufferUsage k_vis =
      k_address | gfx::BufferUsage::TransferDst | gfx::BufferUsage::TransferSrc;
  const u64 vis_bytes = u64{k_w} * k_h * sizeof(u64);
  gfx::BufferResource vis[2];  // rebuilt, instantiated
  gfx::BufferResource host;
  gfx::BufferResource ray_params[2];
  gfx::BufferResource indices8;
  gfx::BufferResource build_records;
  gfx::BufferResource template_records;
  gfx::BufferResource instantiate_records;
  gfx::BufferResource tlas_instances[2];
  for (gfx::BufferResource& v : vis)
    REQUIRE(gfx::create_buffer(device, vis_bytes, k_vis, false, v, &error));
  REQUIRE(
      gfx::create_buffer(device, vis_bytes * 2, gfx::BufferUsage::TransferDst, true, host, &error));
  for (gfx::BufferResource& p : ray_params)
    REQUIRE(
        gfx::create_buffer(device, sizeof(gfx::RayVisibilityParams), k_address, true, p, &error));
  Vector<u8> packed8;
  gfx::pack_cluster_indices(
      std::span<const u32>(scene.lod.mesh.triangles.data(), scene.lod.mesh.triangles.size()),
      packed8);
  REQUIRE(gfx::upload_buffer(device, packed8.data(), packed8.size(), gfx::k_build_input_usage,
                             indices8, &error));

  gfx::ClusterSetLimits limits;
  limits.max_clusters = cut_count;
  limits.max_triangles_per_cluster = geometry::ClusterLodOptions{}.max_triangles;
  limits.max_vertices_per_cluster = geometry::ClusterLodOptions{}.max_vertices;
  limits.max_geometry_index = cut_count - 1;
  gfx::ClusterSetLimits instantiate_limits = limits;
  instantiate_limits.instantiate = true;
  gfx::ClusterSetLimits template_limits = limits;
  template_limits.max_clusters = cluster_count;
  template_limits.max_geometry_index = 0;
  gfx::ClusterSet rebuilt;
  gfx::ClusterSet instantiated;
  gfx::ClusterTemplateSet templates;
  gfx::ClusterBlas blas[2];
  gfx::AccelerationStructure tlas[2];
  REQUIRE_MESSAGE(gfx::create_cluster_set(device, limits, rebuilt, &error), error);
  REQUIRE_MESSAGE(gfx::create_cluster_set(device, instantiate_limits, instantiated, &error), error);
  REQUIRE_MESSAGE(gfx::create_cluster_templates(device, template_limits, templates, &error), error);
  for (u32 i = 0; i < 2; ++i) {
    REQUIRE(gfx::create_cluster_blas(device, cut_count, blas[i], &error));
    REQUIRE(gfx::create_tlas(device, 1, gfx::k_build_fast_trace, tlas[i], &error));
    REQUIRE(gfx::create_buffer(device, gfx::k_instance_record_bytes, gfx::k_build_input_usage, true,
                               tlas_instances[i], &error));
  }
  REQUIRE(gfx::create_buffer(device, gfx::k_cluster_build_record_bytes * cut_count,
                             gfx::k_build_input_usage, true, build_records, &error));
  REQUIRE(gfx::create_buffer(device, gfx::k_cluster_template_record_bytes * cluster_count,
                             gfx::k_build_input_usage, true, template_records, &error));
  REQUIRE(gfx::create_buffer(device, gfx::k_cluster_instantiate_record_bytes * cut_count,
                             gfx::k_build_input_usage, true, instantiate_records, &error));
  u64 scratch_bytes = rebuilt.build_scratch_bytes;
  for (const u64 bytes : {instantiated.build_scratch_bytes, templates.build_scratch_bytes,
                          blas[0].build_scratch_bytes, tlas[0].build_scratch_bytes}) {
    scratch_bytes = bytes > scratch_bytes ? bytes : scratch_bytes;
  }
  gfx::BufferResource scratch;
  REQUIRE(gfx::create_scratch(device, scratch_bytes, scratch, &error));

  // Templates: one per cluster of the mesh, from the rest pose, with cluster id and base
  // geometry index zero, so an instantiation's offsets are the visible entry outright.
  Vector<gfx::ClusterBuildInput> template_inputs;
  for (u32 c = 0; c < cluster_count; ++c) {
    const geometry::ClusterDesc& desc = scene.lod.mesh.clusters[c];
    gfx::ClusterBuildInput in;
    in.cluster_id = 0;
    in.triangle_count = desc.triangle_count;
    in.vertex_count = desc.vertex_count;
    in.vertices = scene.vertices.address + u64{desc.vertex_offset} * sizeof(Vec3);
    in.indices = indices8.address + u64{desc.triangle_offset} * 3;
    template_inputs.push_back(in);
  }
  gfx::write_cluster_template_records(
      std::span<const gfx::ClusterBuildInput>(template_inputs.data(), template_inputs.size()),
      template_records.mapped);

  // The cut's records, both ways: a rebuild from the pool, and an instantiation of the cluster's
  // template with the same pool positions.
  Vector<gfx::ClusterBuildInput> build_inputs;
  for (u32 k = 0; k < cut_count; ++k) {
    const geometry::ClusterDesc& desc = scene.lod.mesh.clusters[scene.cut[k]];
    gfx::ClusterBuildInput in;
    in.cluster_id = k;  // the visible entry
    in.triangle_count = desc.triangle_count;
    in.vertex_count = desc.vertex_count;
    in.vertices = scene.pool.address + u64{scene.slot_table[k]} * 12;
    in.indices = indices8.address + u64{desc.triangle_offset} * 3;
    build_inputs.push_back(in);
  }
  gfx::write_cluster_build_records(
      std::span<const gfx::ClusterBuildInput>(build_inputs.data(), build_inputs.size()),
      build_records.mapped);

  gfx::FrameContext frames;
  gfx::BindlessSet bindless;
  gfx::GpuTimer timer;
  REQUIRE(frames.create(device, 1, &error));
  REQUIRE(bindless.create(device, gfx::BindlessConfig{}, &error));
  REQUIRE(timer.create(device, 1, 8, &error));
  gfx::ShaderModuleHandle deform_module = gfx::create_shader_module(
      device, shaders::k_deform_spirv, shaders::k_deform_spirv_size, &error);
  gfx::ShaderModuleHandle trace_module = gfx::create_shader_module(
      device, shaders::k_ray_visibility_spirv, shaders::k_ray_visibility_spirv_size, &error);
  REQUIRE(deform_module.valid());
  REQUIRE(trace_module.valid());
  gfx::ComputePipeline deform_pipeline;
  gfx::ComputePipeline trace_pipeline;
  REQUIRE(gfx::create_compute_pipeline(device, deform_module, "deform_main", {},
                                       sizeof(gfx::DeformParams), deform_pipeline, &error));
  const gfx::DescriptorSetLayoutHandle set_layout = bindless.layout();
  REQUIRE(
      gfx::create_compute_pipeline(device, trace_module, "trace_main",
                                   std::span<const gfx::DescriptorSetLayoutHandle>(&set_layout, 1),
                                   sizeof(u64), trace_pipeline, &error));

  // Frame A: the pool, then the templates. Both are the "once" half of the templates variant.
  const gfx::DeformParams deform_params = scene.params(0.75f);
  f64 template_ms = 0.0;
  {
    gfx::CommandList cb = frames.begin_frame();
    timer.begin_frame(cb, frames.slot());
    cb.bind_pipeline(gfx::BindPoint::Compute, deform_pipeline.pipeline);
    cb.push_constants(deform_pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(deform_params),
                      &deform_params);
    cb.dispatch(cut_count, 1, 1);
    gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AllCommands,
                                    gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
    timer.begin(cb, "templates");
    gfx::build_cluster_templates(cb, templates, template_records.address, 0, scratch);
    timer.end(cb);
    gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AllCommands,
                                    gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
    REQUIRE(frames.wait(frames.end_frame()));
  }
  u64 template_bytes = 0;
  const auto* template_sizes = static_cast<const u32*>(templates.sizes.mapped);
  const auto* template_addresses = static_cast<const u64*>(templates.addresses.mapped);
  for (u32 c = 0; c < cluster_count; ++c) {
    template_bytes += template_sizes[c];
    REQUIRE(template_addresses[c] != 0);
  }
  Vector<gfx::ClusterInstantiateInput> instantiate_inputs;
  for (u32 k = 0; k < cut_count; ++k) {
    gfx::ClusterInstantiateInput in;
    in.cluster_id = k;
    in.geometry_index = k;
    in.cluster_template = template_addresses[scene.cut[k]];
    in.vertices = scene.pool.address + u64{scene.slot_table[k]} * 12;
    instantiate_inputs.push_back(in);
  }
  gfx::write_cluster_instantiate_records(std::span<const gfx::ClusterInstantiateInput>(
                                             instantiate_inputs.data(), instantiate_inputs.size()),
                                         instantiate_records.mapped);

  // Frame B: the per-frame half, both ways, timed against each other.
  f64 rebuild_ms = 0.0;
  f64 instantiate_ms = 0.0;
  {
    gfx::CommandList cb = frames.begin_frame();
    timer.begin_frame(cb, frames.slot());
    template_ms = timer.ms("templates");
    timer.begin(cb, "rebuild");
    gfx::build_cluster_set(cb, rebuilt, build_records.address, 0, scratch);
    timer.end(cb);
    gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AllCommands,
                                    gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
    timer.begin(cb, "instantiate");
    gfx::instantiate_cluster_templates(cb, instantiated, instantiate_records.address, 0, scratch);
    timer.end(cb);
    gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AllCommands,
                                    gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
    gfx::build_cluster_blas(cb, blas[0], rebuilt.addresses.address, cut_count, scratch);
    gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AllCommands,
                                    gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
    gfx::build_cluster_blas(cb, blas[1], instantiated.addresses.address, cut_count, scratch);
    gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AllCommands,
                                    gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
    REQUIRE(frames.wait(frames.end_frame()));
  }
  u64 rebuilt_bytes = 0;
  u64 instantiated_bytes = 0;
  const auto* rebuilt_sizes = static_cast<const u32*>(rebuilt.sizes.mapped);
  const auto* instantiated_sizes = static_cast<const u32*>(instantiated.sizes.mapped);
  for (u32 k = 0; k < cut_count; ++k) {
    rebuilt_bytes += rebuilt_sizes[k];
    instantiated_bytes += instantiated_sizes[k];
  }

  u32 scene_slot[2];
  for (u32 i = 0; i < 2; ++i) {
    gfx::TlasInstance record;
    record.blas = blas[i].address;
    REQUIRE(record.blas != 0);
    gfx::write_instances(std::span<const gfx::TlasInstance>(&record, 1), tlas_instances[i].mapped);
    scene_slot[i] = bindless.add_acceleration_structure(tlas[i].handle);
    REQUIRE(scene_slot[i] != gfx::BindlessSet::k_invalid_slot);
    gfx::RayVisibilityParams ray{};
    ray.view_proj = scene.view_proj;
    ray.clip_to_ray = scene.clip_to_ray;
    ray.camera = Vec4{scene.eye, 0.0f};
    ray.output = vis[i].address;
    ray.instance_base = 0;
    ray.width = k_w;
    ray.height = k_h;
    ray.scene = scene_slot[i];
    ray.visible = scene.visible[0].address;  // the entry's pair is the id (gfx.md, "The tie rule")
    ray.instances = scene.instances.address;
    ray.meshes = scene.meshes.address;
    std::memcpy(ray_params[i].mapped, &ray, sizeof(ray));
  }
  const u64 ray_address[2] = {ray_params[0].address, ray_params[1].address};

  // Frame C: the two top-level builds and the two traces.
  {
    gfx::CommandList cb = frames.begin_frame();
    timer.begin_frame(cb, frames.slot());
    rebuild_ms = timer.ms("rebuild");
    instantiate_ms = timer.ms("instantiate");
    for (u32 i = 0; i < 2; ++i) {
      gfx::build_tlas(cb, tlas[i], tlas_instances[i].address, 1, gfx::k_build_fast_trace, scratch);
      gfx::acceleration_build_barrier(
          cb, gfx::PipelineStage::AllCommands,
          gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
    }
    for (const gfx::BufferResource& v : vis)
      cb.fill_buffer(v.buffer, 0, gfx::k_whole_size, 0);
    gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AllCommands,
                                    gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
    cb.bind_pipeline(gfx::BindPoint::Compute, trace_pipeline.pipeline);
    bindless.bind(cb, gfx::BindPoint::Compute);
    for (u32 i = 0; i < 2; ++i) {
      cb.push_constants(trace_pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                        &ray_address[i]);
      cb.dispatch(gfx::ray_visibility_group_count(k_w), gfx::ray_visibility_group_count(k_h), 1);
    }
    gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AllCommands,
                                    gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
    for (u32 i = 0; i < 2; ++i) {
      const gfx::BufferCopy copy{0, vis_bytes * i, vis_bytes};
      cb.copy_buffer(vis[i].buffer, host.buffer, copy);
    }
    REQUIRE(frames.wait(frames.end_frame()));
  }

  const auto* rebuilt_out = static_cast<const u64*>(host.mapped);
  const u64* instantiated_out = rebuilt_out + u64{k_w} * k_h;
  const Comparison c = compare(rebuilt_out, instantiated_out, k_w * k_h);
  CHECK(c.covered_a > k_w * k_h / 16);
  CHECK(c.coverage_mismatch * 1000 <= c.covered_a);
  CHECK(c.id_mismatch * 1000 <= c.both);
  CHECK(c.max_depth_diff < 2e-3f);
  MESSAGE("cut " << cut_count << " of " << cluster_count << " clusters; rebuild " << rebuild_ms
                 << " ms (" << rebuilt_bytes << " B), instantiate " << instantiate_ms << " ms ("
                 << instantiated_bytes << " B); " << cluster_count << " templates " << template_ms
                 << " ms (" << template_bytes << " B)");
  MESSAGE("rebuilt vs instantiated: coverage mismatch " << c.coverage_mismatch << ", id mismatch "
                                                        << c.id_mismatch << " of " << c.both
                                                        << ", depth " << c.max_depth_diff);

  gfx::destroy_compute_pipeline(device, deform_pipeline);
  gfx::destroy_compute_pipeline(device, trace_pipeline);
  gfx::destroy_shader_module(device, deform_module);
  gfx::destroy_shader_module(device, trace_module);
  timer.destroy();
  bindless.destroy();
  frames.destroy();
  for (u32 i = 0; i < 2; ++i) {
    gfx::destroy_cluster_blas(device, blas[i]);
    gfx::destroy_acceleration_structure(device, tlas[i]);
    gfx::destroy_buffer(device, tlas_instances[i]);
    gfx::destroy_buffer(device, ray_params[i]);
    gfx::destroy_buffer(device, vis[i]);
  }
  gfx::destroy_cluster_set(device, rebuilt);
  gfx::destroy_cluster_set(device, instantiated);
  gfx::destroy_cluster_templates(device, templates);
  scene.destroy(device);
  for (gfx::BufferResource* b :
       {&host, &indices8, &build_records, &template_records, &instantiate_records, &scratch})
    gfx::destroy_buffer(device, *b);
  device.destroy();
}

// **The water stage** (S100; water_waves.slang, `water_vertex_lift`; docs/subsystems/water.md,
// "The mesh"). Over the grid's cut: (1) a body whose surface has no waves, no swash and no field
// writes exactly the pool the identity deformer writes, word for word — the rest pose to the bit,
// which is what keeps every still body's picture; (2) a windy body over a planar beach — the
// offshore four sines, the shoaling and breaking train, the bank's sheet and parked vertices —
// lifts every vertex by what water_reference.h's double-precision `vertex_lift` says, at a clock
// where the train is mid-swash.
TEST_CASE(
    "deform: the water stage is the rest pose without waves and the height function with them") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  DeformScene scene;
  REQUIRE_MESSAGE(scene.create(device, 97, gfx::k_deform_identity, &error), error);
  const u32 cut_count = scene.cut_count();
  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  constexpr gfx::BufferUsage k_address = k_storage | gfx::BufferUsage::ShaderDeviceAddress;
  const u64 pool_bytes = u64{scene.pool_vertices} * 3 * sizeof(f32);
  gfx::BufferResource host;
  REQUIRE(
      gfx::create_buffer(device, pool_bytes, gfx::BufferUsage::TransferDst, true, host, &error));
  gfx::FrameContext frames;
  REQUIRE(frames.create(device, 1, &error));
  gfx::ShaderModuleHandle deform_module = gfx::create_shader_module(
      device, shaders::k_deform_spirv, shaders::k_deform_spirv_size, &error);
  REQUIRE(deform_module.valid());
  gfx::ComputePipeline deform_pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, deform_module, "deform_main", {},
                                               sizeof(gfx::DeformParams), deform_pipeline, &error),
                  error);
  // One pool pass with `desc` as the deformed instance's record, read back.
  const auto run = [&](const gfx::DeformDesc& desc, Vector<f32>& out) {
    gfx::BufferResource table;
    REQUIRE(gfx::upload_buffer(device, &desc, sizeof(desc), k_storage, table, &error));
    gfx::DeformParams params = scene.params(0.0f);
    params.deform = table.address;
    gfx::RenderGraph graph(device);
    const gfx::RgBuffer rg_pool = graph.import_buffer("pool", scene.pool);
    const gfx::RgBuffer rg_host = graph.import_buffer("host", host);
    graph.add_pass(
        "reset", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) { b.write(rg_pool, gfx::Access::TransferWrite); },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.fill_buffer(scene.pool.buffer, 0, gfx::k_whole_size, k_sentinel);
        });
    graph.add_pass(
        "deform", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) { b.write(rg_pool, gfx::Access::ComputeWrite); },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Compute, deform_pipeline.pipeline);
          cb.push_constants(deform_pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(params),
                            &params);
          cb.dispatch(cut_count, 1, 1);
        });
    graph.add_pass(
        "readback", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(rg_pool, gfx::Access::TransferRead);
          b.write(rg_host, gfx::Access::TransferWrite);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.copy_buffer(scene.pool.buffer, host.buffer, gfx::BufferCopy{0, 0, pool_bytes});
        });
    REQUIRE_MESSAGE(graph.compile(&error), error);
    gfx::CommandList commands = frames.begin_frame();
    graph.execute(commands);
    REQUIRE(frames.wait(frames.end_frame()));
    out.resize(static_cast<u32>(scene.pool_vertices * 3));
    std::memcpy(out.data(), host.mapped, pool_bytes);
    graph.reset();
    gfx::destroy_buffer(device, table);
  };

  // (1) No waves: the identity deformer's pool, word for word.
  Vector<f32> identity;
  gfx::DeformDesc rigid{};
  rigid.stages = gfx::k_deform_stage_procedural | gfx::k_deform_identity;
  run(rigid, identity);
  gfx::WaterSurface still{};
  gfx::BufferResource still_buffer;
  REQUIRE(gfx::upload_buffer(device, &still, sizeof(still), k_address, still_buffer, &error));
  gfx::DeformDesc water{};
  water.stages = gfx::k_deform_stage_water;
  water.joints = still_buffer.address;
  water.first_part = std::bit_cast<u32>(37.25f);
  Vector<f32> lifted;
  run(water, lifted);
  REQUIRE(lifted.size() == identity.size());
  CHECK(std::memcmp(lifted.data(), identity.data(), u64{scene.cut_vertices} * 3 * sizeof(f32)) ==
        0);

  // (2) A windy body over a planar beach across the grid: the shore at x = 4 m, 1:12 below it and
  // the bank above, the train's period 2.5 s, H_m0 0.4 m, R 0.3 m: the four sines offshore of\n
  // // 1.55 m deep, the train inshore of 0.54 m, both between.
  gfx::WaterSurface surface{};
  const u32 size = 97;
  surface.size = size;
  surface.texel_m = 0.25f;
  surface.origin = Vec2{-12.0f, -12.0f};
  surface.period_s = static_cast<f32>(gfx::swash_period(2.5));
  const f64 omega = 6.283185307179586 / static_cast<f64>(surface.period_s);
  surface.k0 = static_cast<f32>(omega * omega / gfx::k_swash_g);
  surface.height_m = 0.4f;
  surface.run_up_m = 0.3f;
  surface.slope = 1.0f / 12.0f;
  surface.along_m = 8.0f;
  surface.wind = Vec2{1.0f, 0.0f};
  surface.amplitude = 0.04f;
  surface.wavelength = 3.0f;
  surface.chop = 0.5f;
  surface.seed = 3;
  surface.direction = Vec2{1.0f, 0.0f};
  Vector<f32> depth(size * size);
  for (u32 j = 0; j < size; ++j)
    for (u32 i = 0; i < size; ++i)
      depth[j * size + i] = (4.0f - (-12.0f + 0.25f * static_cast<f32>(i))) / 12.0f;
  Vector<f32> arrival(size * size);
  gfx::water_arrival_field(depth.data(), size, 0.25, static_cast<f64>(surface.period_s),
                           arrival.data());
  // The field's floats a texel: the depth, the arrival, the grown share (whole here), no slope of
  // its own, and (S102's second pass) the four of the second train and the energy flux, none here.
  constexpr u32 k_texel = gfx::k_water_field_channels;
  Vector<f32> field(k_texel * size * size);
  for (u32 i = 0; i < size * size; ++i) {
    for (u32 c = 0; c < k_texel; ++c)
      field[k_texel * i + c] = 0.0f;
    field[k_texel * i] = depth[i];
    field[k_texel * i + 1] = arrival[i];
    field[k_texel * i + 2] = 1.0f;
  }
  gfx::BufferResource field_buffer;
  gfx::BufferResource surface_buffer;
  REQUIRE(gfx::upload_buffer(device, field.data(), u64{field.size()} * sizeof(f32), k_address,
                             field_buffer, &error));
  surface.field = field_buffer.address;
  REQUIRE(gfx::upload_buffer(device, &surface, sizeof(surface), k_address, surface_buffer, &error));
  water.joints = surface_buffer.address;
  const f32 clock = 37.25f;
  water.first_part = std::bit_cast<u32>(clock);
  run(water, lifted);
  const Vec3 origin = scene.lod.mesh.quant_origin;
  const f32 step = scene.lod.mesh.quant_scale;
  // Every vertex of the cut against the double reference. Since S100 stage B the sheet's surface
  // is continuous through the front, so no vertex near it is left out.
  const auto compare = [&](const gfx::WaterSurface& body, const char* what, u32 moved_share) {
    u32 checked = 0, wrong = 0, bank = 0, moved = 0;
    f64 worst = 0.0;
    for (u32 e = 0; e < cut_count; ++e) {
      const geometry::ClusterDesc& c = scene.lod.mesh.clusters[scene.cut[e]];
      for (u32 v = 0; v < c.vertex_count; ++v) {
        const u32 vertex = c.vertex_offset + v;
        const u32 slot = scene.slot_table[e] + v;
        const f32 rx = origin.x + static_cast<f32>(scene.lod.mesh.quantized[vertex * 3]) * step;
        const f32 ry = origin.y + static_cast<f32>(scene.lod.mesh.quantized[vertex * 3 + 1]) * step;
        const f32 rz = origin.z + static_cast<f32>(scene.lod.mesh.quantized[vertex * 3 + 2]) * step;
        const f64 want =
            water_ref::vertex_lift(body, field.data(), static_cast<f64>(rx), static_cast<f64>(rz),
                                   0.0, static_cast<f64>(clock), 0.0);
        const f64 got = static_cast<f64>(lifted[slot * 3 + 1]) - static_cast<f64>(ry);
        ++checked;
        if (rx > 3.5f) ++bank;
        if (std::fabs(got) > 1e-3) ++moved;
        const f64 err = std::fabs(got - want);
        worst = std::max(worst, err);
        if (err > 2e-3 + 0.02 * std::fabs(want)) ++wrong;
        CHECK(std::fabs(lifted[slot * 3] - rx) <= 1e-5f * (1.0f + std::fabs(rx)));
        CHECK(std::fabs(lifted[slot * 3 + 2] - rz) <= 1e-5f * (1.0f + std::fabs(rz)));
      }
    }
    CHECK(checked > 1000u);
    CHECK(bank > 100u);
    CHECK(moved > checked / moved_share);
    CHECK(wrong == 0u);
    MESSAGE("water stage, " << std::string(what) << ": " << checked << " vertices, " << bank
                            << " over the bank, " << moved << " lifted, worst " << worst
                            << " m from the double reference");
  };
  compare(surface, "the four sines and the train", 2u);

  // (3) The same beach under the wind's spectrum (S100 stage B): sixteen narrow bands, each a
  // carrier under its travelling envelope, a lee that grows from a fifth of the fetch at the
  // field's -x side to the whole of it at +x, and a mesh that carries a wave of four spacings and
  // none of two — 0.5 m along a ring, 0.25 m between rings at the outline.
  gfx::water_spectrum(6.0, 3000.0, Vec2{1.0f, 0.0f}, 5, surface.waves);
  surface.flags |= gfx::k_water_surface_spectrum;
  surface.mesh_far_m = 0.5f;
  surface.mesh_near_m = 0.25f;
  surface.mesh_grade = 0.15f;
  for (u32 j = 0; j < size; ++j)
    for (u32 i = 0; i < size; ++i)
      field[k_texel * (j * size + i) + 2] =
          0.2f + 0.8f * static_cast<f32>(i) / static_cast<f32>(size - 1);
  gfx::BufferResource lee_field;
  gfx::BufferResource lee_surface;
  REQUIRE(gfx::upload_buffer(device, field.data(), u64{field.size()} * sizeof(f32), k_address,
                             lee_field, &error));
  surface.field = lee_field.address;
  REQUIRE(gfx::upload_buffer(device, &surface, sizeof(surface), k_address, lee_surface, &error));
  water.joints = lee_surface.address;
  run(water, lifted);
  compare(surface, "the spectrum's bands in a lee on a mesh", 4u);

  // (3b) W338 stage 1: a table drawn with the ripples (`gfx::k_water_surface_capillary`) moves each
  // band's envelope at the capillary-gravity relation's group speed from its k. One band at the
  // slowest wave (k = (g / (σ/ρ))^(1/2), 366.8 /m, 1.71 cm), where that speed is the crests' own
  // and twice gravity's half, on a mesh spacing set to 2 mm so the footprint keeps it; the same
  // reference. The revert this catches is a shader that ignores the flag: the envelope then sits
  // cycles × (1 − 0.5) / 4 × 37.25 / 1024 = 63 cells behind (13826 cycles), and the reference's two
  // lifts differ by more than `compare`'s own bound (2 mm and 2 % of the lift) at more than a
  // hundred vertices, counted below, every one of which `compare` would count wrong.
  gfx::WaterSurface fast = surface;
  for (gfx::WaterWave& w : fast.waves)
    w = gfx::WaterWave{};
  const f64 k_min = std::sqrt(gfx::k_water_spectrum_g / gfx::k_water_tension);
  const f64 omega_min = std::sqrt(2.0 * gfx::k_water_spectrum_g * k_min);
  fast.waves[0].k = static_cast<f32>(k_min);
  fast.waves[0].amplitude = 0.05f;
  // One cycle under the clock's nearest (13826): odd, so cycles × 2 × ratio / 8 is 3456.25 and the
  // shader's float ratio and the reference's double one round the cells alike, where 13826 would
  // put them on a half.
  fast.waves[0].cycles = static_cast<f32>(
      std::floor(omega_min * gfx::k_water_period_s / 6.283185307179586 + 0.5) - 1.0);
  fast.waves[0].phase = 0.375f;
  fast.mesh_far_m = 0.002f;
  fast.mesh_near_m = 0.002f;
  fast.flags |= gfx::k_water_surface_capillary;
  gfx::WaterSurface gravity = fast;
  gravity.flags &= ~gfx::k_water_surface_capillary;
  u32 apart = 0;
  u32 counted = 0;
  for (u32 e = 0; e < cut_count; ++e) {
    const geometry::ClusterDesc& c = scene.lod.mesh.clusters[scene.cut[e]];
    for (u32 v = 0; v < c.vertex_count; ++v) {
      const u32 vertex = c.vertex_offset + v;
      const f32 rx = origin.x + static_cast<f32>(scene.lod.mesh.quantized[vertex * 3]) * step;
      const f32 rz = origin.z + static_cast<f32>(scene.lod.mesh.quantized[vertex * 3 + 2]) * step;
      const f64 slow =
          water_ref::vertex_lift(gravity, field.data(), static_cast<f64>(rx), static_cast<f64>(rz),
                                 0.0, static_cast<f64>(clock), 0.0);
      const f64 quick =
          water_ref::vertex_lift(fast, field.data(), static_cast<f64>(rx), static_cast<f64>(rz),
                                 0.0, static_cast<f64>(clock), 0.0);
      ++counted;
      if (std::fabs(quick - slow) > 2e-3 + 0.02 * std::fabs(quick)) ++apart;
    }
  }
  MESSAGE("water stage, the slowest wave at its own group speed: "
          << apart << " of " << counted << " vertices apart from gravity's");
  CHECK(apart > 100u);
  gfx::BufferResource fast_surface;
  REQUIRE(gfx::upload_buffer(device, &fast, sizeof(fast), k_address, fast_surface, &error));
  water.joints = fast_surface.address;
  run(water, lifted);
  compare(fast, "the slowest wave, its envelope at its crests' speed", 4u);

  // (4) S102's second pass (water_flux.h): a second train crossing the first — eight of its waves
  // in the first's seven, from 25 degrees off — and an energy-flux field: the incident share
  // rising along the shore from 0.6 to 1.4, the share breaking left falling to a half in the
  // shallows, a setup of up to 6 cm at the shore. The lift's new terms against the same reference.
  surface.train_m = 0.34f;
  surface.cross_m = 0.21f;
  surface.cross_period_s = surface.period_s * 7.0f / 8.0f;
  const f64 cross_omega = 6.283185307179586 / static_cast<f64>(surface.cross_period_s);
  surface.cross_k0 = static_cast<f32>(cross_omega * cross_omega / gfx::k_swash_g);
  Vector<f32> second(size * size);
  gfx::water_arrival_field(depth.data(), size, 0.25, static_cast<f64>(surface.cross_period_s),
                           second.data(), 3, Vec2{0.9063078f, 0.4226183f});
  for (u32 j = 0; j < size; ++j) {
    for (u32 i = 0; i < size; ++i) {
      const u32 at = j * size + i;
      const f32 shallow = 1.0f - std::clamp(depth[at], 0.0f, 1.0f);
      field[k_texel * at + 4] = second[at];
      field[k_texel * at + 5] = 0.6f + 0.8f * static_cast<f32>(j) / static_cast<f32>(size - 1);
      field[k_texel * at + 6] = 1.0f - 0.5f * shallow;
      field[k_texel * at + 7] = 0.06f * shallow;
    }
  }
  gfx::BufferResource flux_field;
  gfx::BufferResource flux_surface;
  REQUIRE(gfx::upload_buffer(device, field.data(), u64{field.size()} * sizeof(f32), k_address,
                             flux_field, &error));
  surface.field = flux_field.address;
  REQUIRE(gfx::upload_buffer(device, &surface, sizeof(surface), k_address, flux_surface, &error));
  water.joints = flux_surface.address;
  run(water, lifted);
  compare(surface, "two trains over an energy-flux field", 4u);

  gfx::destroy_buffer(device, flux_field);
  gfx::destroy_buffer(device, flux_surface);
  gfx::destroy_buffer(device, fast_surface);
  gfx::destroy_buffer(device, lee_field);
  gfx::destroy_buffer(device, lee_surface);
  gfx::destroy_buffer(device, still_buffer);
  gfx::destroy_buffer(device, field_buffer);
  gfx::destroy_buffer(device, surface_buffer);
  gfx::destroy_compute_pipeline(device, deform_pipeline);
  gfx::destroy_shader_module(device, deform_module);
  frames.destroy();
  scene.destroy(device);
  gfx::destroy_buffer(device, host);
  device.destroy();
}

// **A live body** (W192, first slice, 2026-11-27; water_live_grid.h; docs/subsystems/water.md, "A
// body drawn from the live state"). The scene's 97 x 97 grid is the body's: one cell centred on
// every vertex. Over a stand-in bed (a bowl) the test fills a state (a reservoir standing at 1 m
// behind a dam at x = 2 m, dry past it and over the bowl's rim) and holds the stage to: (1) every
// wet vertex at `level_offset + bed + h` in f32, in that order, to the bit; (2) every dry vertex by
// the rule (W233: the mirror below says it), and parked under the bed with no wet neighbour, to the
// bit; (3) x and z untouched;
// (4) a wet vertex's normal the central difference of its neighbours' levels, within the octahedral
// word's step; (5) a second state buffer named in the descriptor is the one read; (6) with no grid
// (`cache` 0) the record is the water stage it was: a still body is the rest pose, word for word.
TEST_CASE("deform: a live water body stands at the bed plus the depth its state holds") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  constexpr u32 k_grid = 97;
  DeformScene scene;
  REQUIRE_MESSAGE(scene.create(device, k_grid, gfx::k_deform_identity, &error), error);
  const u32 cut_count = scene.cut_count();
  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  constexpr gfx::BufferUsage k_address = k_storage | gfx::BufferUsage::ShaderDeviceAddress;
  const u64 pool_bytes = u64{scene.pool_vertices} * 3 * sizeof(f32);
  const u64 normal_bytes = u64{scene.pool_vertices} * sizeof(u32);
  gfx::BufferResource host;
  gfx::BufferResource host_normals;
  gfx::BufferResource normals;
  REQUIRE(
      gfx::create_buffer(device, pool_bytes, gfx::BufferUsage::TransferDst, true, host, &error));
  REQUIRE(gfx::create_buffer(device, normal_bytes, gfx::BufferUsage::TransferDst, true,
                             host_normals, &error));
  REQUIRE(
      gfx::create_buffer(device, normal_bytes,
                         k_address | gfx::BufferUsage::TransferSrc | gfx::BufferUsage::TransferDst,
                         false, normals, &error));
  gfx::FrameContext frames;
  REQUIRE(frames.create(device, 1, &error));
  gfx::ShaderModuleHandle deform_module = gfx::create_shader_module(
      device, shaders::k_deform_spirv, shaders::k_deform_spirv_size, &error);
  REQUIRE(deform_module.valid());
  gfx::ComputePipeline deform_pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, deform_module, "deform_main", {},
                                               sizeof(gfx::DeformParams), deform_pipeline, &error),
                  error);
  // One pool pass with `desc` as the deformed instance's record, positions and normals read back.
  const auto run = [&](const gfx::DeformDesc& desc, Vector<f32>& out, Vector<u32>& out_normals) {
    gfx::BufferResource table;
    REQUIRE(gfx::upload_buffer(device, &desc, sizeof(desc), k_storage, table, &error));
    gfx::DeformParams params = scene.params(0.0f);
    params.deform = table.address;
    params.normal_pool = normals.address;
    gfx::RenderGraph graph(device);
    const gfx::RgBuffer rg_pool = graph.import_buffer("pool", scene.pool);
    const gfx::RgBuffer rg_normals = graph.import_buffer("normals", normals);
    const gfx::RgBuffer rg_host = graph.import_buffer("host", host);
    const gfx::RgBuffer rg_host_normals = graph.import_buffer("host normals", host_normals);
    graph.add_pass(
        "reset", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.write(rg_pool, gfx::Access::TransferWrite);
          b.write(rg_normals, gfx::Access::TransferWrite);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.fill_buffer(scene.pool.buffer, 0, gfx::k_whole_size, k_sentinel);
          cb.fill_buffer(normals.buffer, 0, gfx::k_whole_size, k_sentinel);
        });
    graph.add_pass(
        "deform", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          b.write(rg_pool, gfx::Access::ComputeWrite);
          b.write(rg_normals, gfx::Access::ComputeWrite);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Compute, deform_pipeline.pipeline);
          cb.push_constants(deform_pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(params),
                            &params);
          cb.dispatch(cut_count, 1, 1);
        });
    graph.add_pass(
        "readback", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(rg_pool, gfx::Access::TransferRead);
          b.read(rg_normals, gfx::Access::TransferRead);
          b.write(rg_host, gfx::Access::TransferWrite);
          b.write(rg_host_normals, gfx::Access::TransferWrite);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.copy_buffer(scene.pool.buffer, host.buffer, gfx::BufferCopy{0, 0, pool_bytes});
          cb.copy_buffer(normals.buffer, host_normals.buffer, gfx::BufferCopy{0, 0, normal_bytes});
        });
    REQUIRE_MESSAGE(graph.compile(&error), error);
    gfx::CommandList commands = frames.begin_frame();
    graph.execute(commands);
    REQUIRE(frames.wait(frames.end_frame()));
    out.resize(static_cast<u32>(scene.pool_vertices * 3));
    std::memcpy(out.data(), host.mapped, pool_bytes);
    out_normals.resize(scene.pool_vertices);
    std::memcpy(out_normals.data(), host_normals.mapped, normal_bytes);
    graph.reset();
    gfx::destroy_buffer(device, table);
  };

  // The grid: the scene's vertices are at -10 + i * 20 / 96 on both axes, so the cells are that
  // wide and cell (0, 0)'s low corner is half a cell before the first vertex.
  const f32 cell = 20.0f / static_cast<f32>(k_grid - 1);
  gfx::WaterLiveGrid grid{};
  grid.nx = k_grid;
  grid.ny = k_grid;
  grid.cell_m = cell;
  grid.level_offset = -0.75f;
  grid.origin_x = -10.0f - 0.5f * cell;
  grid.origin_z = -10.0f - 0.5f * cell;
  grid.dry_depth_m = 1.0e-9f;
  // A centimetre rather than the renderer's 5 cm (k_water_bank_park_m), so more of the rim's dry
  // vertices beside the reservoir stand at its level than parked: both branches are held below.
  grid.park_m = 0.01f;
  // A bowl for the bed, a reservoir at 1 m above the datum behind a dam at x = 2 m: wet where the
  // bowl is below the reservoir's level, dry past the dam (a floor below the water) and over the
  // rim (a bank above it). The second buffer holds the reservoir 12.5 cm higher.
  constexpr f32 k_reservoir = 1.0f;
  Vector<f32> bed(k_grid * k_grid);
  Vector<f32> depth(k_grid * k_grid);
  Vector<f32> deeper(k_grid * k_grid);
  for (u32 z = 0; z < k_grid; ++z) {
    for (u32 x = 0; x < k_grid; ++x) {
      const f32 cx = -10.0f + cell * static_cast<f32>(x);
      const f32 cz = -10.0f + cell * static_cast<f32>(z);
      const u32 at = z * k_grid + x;
      bed[at] = 0.02f * (cx * cx + cz * cz);
      depth[at] = cx < 2.0f ? std::max(k_reservoir - bed[at], 0.0f) : 0.0f;
      deeper[at] = cx < 2.0f ? std::max(k_reservoir + 0.125f - bed[at], 0.0f) : 0.0f;
    }
  }
  gfx::BufferResource bed_buffer;
  gfx::BufferResource state_buffer;
  gfx::BufferResource deeper_buffer;
  gfx::BufferResource grid_buffer;
  gfx::BufferResource deeper_grid_buffer;
  REQUIRE(gfx::upload_buffer(device, bed.data(), u64{bed.size()} * sizeof(f32), k_address,
                             bed_buffer, &error));
  REQUIRE(gfx::upload_buffer(device, depth.data(), u64{depth.size()} * sizeof(f32), k_address,
                             state_buffer, &error));
  REQUIRE(gfx::upload_buffer(device, deeper.data(), u64{deeper.size()} * sizeof(f32), k_address,
                             deeper_buffer, &error));
  grid.bed = bed_buffer.address;
  grid.state = state_buffer.address;
  REQUIRE(gfx::upload_buffer(device, &grid, sizeof(grid), k_address, grid_buffer, &error));
  gfx::WaterLiveGrid deeper_grid = grid;
  deeper_grid.state = deeper_buffer.address;
  REQUIRE(gfx::upload_buffer(device, &deeper_grid, sizeof(deeper_grid), k_address,
                             deeper_grid_buffer, &error));

  // The CPU's stage, in f32 and the shader's operand order. Since W233 a dry vertex reads six
  // neighbours (the four and the two the mesh's diagonal joins it to; a wet vertex reads the four)
  // and carries each wet one's level a cell on by its rise from the cell beyond it, kept within the
  // park depth of the level either way; a wet neighbour is a bank where its level or its carried
  // level is not over the vertex's ground, the vertex stands at the lowest of the banks' carried
  // levels, none over its ground; where no wet neighbour is a bank (a floor below the water) it
  // sinks under its ground by the least excess of a wet neighbour, the lower of its level and its
  // carried level over the ground, and by the park at most (W242).
  struct Expected {
    f32 y = 0.0f;
    bool wet = false;
    bool beside = false;      // dry with a wet neighbour of the six
    bool at_level = false;    // ... and standing at a carried level, not parked
    bool level_bank = false;  // ... and one of them has its own level not over the ground
    f32 low_level = 0.0f;     // ... the lowest of their own levels
    f32 ground = 0.0f;        // a dry vertex's own bed, in mesh space
    bool on_floor = false;    // ... beside water, and no wet neighbour a bank
    f32 excess = 0.0f;        // ... the least excess of its wet neighbours over the ground
    Vec3 normal{};
    bool interior = false;  // wet with all four neighbours wet: the central difference
  };
  // The rule's mirror; systems/water_live/tests/live_front.h's `vertex_height` mirrors it in double
  // for W250's measurement, and changes with it.
  const auto expected = [&](const Vector<f32>& h, const Vector<f32>& b, f32 rx, f32 rz) {
    const f32 fx = std::floor((rx - grid.origin_x) / grid.cell_m);
    const f32 fz = std::floor((rz - grid.origin_z) / grid.cell_m);
    const u32 x = static_cast<u32>(std::clamp(fx, 0.0f, static_cast<f32>(k_grid - 1)));
    const u32 z = static_cast<u32>(std::clamp(fz, 0.0f, static_cast<f32>(k_grid - 1)));
    const auto level = [&](u32 cx, u32 cz, f32& out) {
      const u32 at = cz * k_grid + cx;
      out = grid.level_offset + b[at] + h[at];
      return h[at] > grid.dry_depth_m;
    };
    Expected e;
    f32 self = 0.0f;
    e.wet = level(x, z, self);
    constexpr i32 k_step[6][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {1, -1}, {-1, 1}};
    f32 n[6] = {};
    bool w[6] = {};
    const u32 reads = e.wet ? 4u : 6u;
    for (u32 k = 0; k < reads; ++k) {
      const i32 cx = static_cast<i32>(x) + k_step[k][0];
      const i32 cz = static_cast<i32>(z) + k_step[k][1];
      w[k] = cx >= 0 && cx < static_cast<i32>(k_grid) && cz >= 0 && cz < static_cast<i32>(k_grid) &&
             level(static_cast<u32>(cx), static_cast<u32>(cz), n[k]);
    }
    e.y = self;
    if (!e.wet) {
      e.ground = grid.level_offset + b[z * k_grid + x];
      const f32 parked = e.ground - grid.park_m;
      bool bank = false;
      f32 lowest = 0.0f;
      f32 sink = grid.park_m;
      for (u32 k = 0; k < 6; ++k) {
        if (!w[k]) continue;
        e.low_level = e.beside ? std::min(e.low_level, n[k]) : n[k];
        e.beside = true;
        if (n[k] <= e.ground) e.level_bank = true;
        f32 carried = n[k];
        const i32 cx = static_cast<i32>(x) + 2 * k_step[k][0];
        const i32 cz = static_cast<i32>(z) + 2 * k_step[k][1];
        f32 beyond = 0.0f;
        if (cx >= 0 && cx < static_cast<i32>(k_grid) && cz >= 0 && cz < static_cast<i32>(k_grid) &&
            level(static_cast<u32>(cx), static_cast<u32>(cz), beyond))
          carried =
              std::min(std::max(n[k] + (n[k] - beyond), n[k] - grid.park_m), n[k] + grid.park_m);
        if (std::min(n[k], carried) <= e.ground) {
          const f32 at = std::min(carried, e.ground);
          lowest = bank ? std::min(lowest, at) : at;
          bank = true;
        } else {
          const f32 over = std::min(n[k], carried) - e.ground;
          e.excess = e.on_floor ? std::min(e.excess, over) : over;
          e.on_floor = true;
          sink = std::min(sink, over);
        }
      }
      e.on_floor = e.on_floor && !bank;
      e.y = bank ? lowest : e.ground - sink;
      e.at_level = e.y != parked;
    }
    e.interior = e.wet && w[0] && w[1] && w[2] && w[3];
    const f32 gx = e.interior ? (n[1] - n[0]) / (2.0f * cell) : 0.0f;
    const f32 gz = e.interior ? (n[3] - n[2]) / (2.0f * cell) : 0.0f;
    e.normal = normalize(Vec3{-gx, 1.0f, -gz});
    return e;
  };

  const Vec3 origin = scene.lod.mesh.quant_origin;
  const f32 step = scene.lod.mesh.quant_scale;
  // `bank`: the plane bank's state (every dry vertex beside the water stands at a carried level);
  // otherwise the bowl's (the rim at the reservoir's level, the dam's face parked).
  const auto check = [&](const Vector<f32>& h, const Vector<f32>& b, const Vector<f32>& got,
                         const Vector<u32>& words, const char* what, bool bank) {
    u32 wet = 0, beside_level = 0, beside_parked = 0, parked = 0, wrong = 0, moved_xz = 0;
    u32 interior = 0, normal_wrong = 0, over_bed = 0, wet_wrong = 0, over_level = 0;
    u32 bank_parked = 0, floor_sunk = 0, shallow_floor = 0;
    f32 worst_normal = 0.0f;
    for (u32 e = 0; e < cut_count; ++e) {
      const geometry::ClusterDesc& c = scene.lod.mesh.clusters[scene.cut[e]];
      for (u32 v = 0; v < c.vertex_count; ++v) {
        const u32 vertex = c.vertex_offset + v;
        const u32 slot = scene.slot_table[e] + v;
        const f32 rx = origin.x + static_cast<f32>(scene.lod.mesh.quantized[vertex * 3]) * step;
        const f32 rz = origin.z + static_cast<f32>(scene.lod.mesh.quantized[vertex * 3 + 2]) * step;
        const Expected want = expected(h, b, rx, rz);
        if (std::bit_cast<u32>(got[slot * 3 + 1]) != std::bit_cast<u32>(want.y)) ++wrong;
        // W233's two properties, over every state: no dry vertex stands over its own bed, so no
        // sheet is drawn over dry ground ahead of a front; and a wet vertex is the bits it was
        // (`level_offset + bed + h`: only the dry branch changed).
        if (!want.wet && got[slot * 3 + 1] > want.ground) ++over_bed;
        if (want.wet && std::bit_cast<u32>(got[slot * 3 + 1]) != std::bit_cast<u32>(want.y))
          ++wet_wrong;
        // And (2026-12-01) no dry vertex stands more than the park over a wet neighbour's own
        // level (the carried rise is kept to it), and none beside a wet neighbour whose own level
        // is not over its ground parks (a bank by its level stays a bank when the carry crosses
        // the ground).
        if (want.beside && got[slot * 3 + 1] > want.low_level + grid.park_m) ++over_level;
        if (want.level_bank && !want.at_level) ++bank_parked;
        // And (W242) a floor beside water sinks no further under its ground than the least
        // excess of a wet neighbour, so the drawn front does not step as one turns bank.
        if (want.on_floor && want.excess < grid.park_m) {
          ++shallow_floor;
          if (got[slot * 3 + 1] < want.ground - want.excess) ++floor_sunk;
        }
        if (std::fabs(got[slot * 3] - rx) > 1e-5f * (1.0f + std::fabs(rx)) ||
            std::fabs(got[slot * 3 + 2] - rz) > 1e-5f * (1.0f + std::fabs(rz)))
          ++moved_xz;
        if (want.wet) {
          ++wet;
        } else if (want.at_level) {
          ++beside_level;
        } else if (want.beside) {
          ++beside_parked;
        } else {
          ++parked;
        }
        if (want.interior) {
          ++interior;
          const Vec3 n = geometry::decode_normal_oct(words[slot]);
          const f32 err = length(n - want.normal);
          worst_normal = std::max(worst_normal, err);
          if (err > 0.01f) ++normal_wrong;
        }
      }
    }
    CHECK(wrong == 0u);
    CHECK(moved_xz == 0u);
    CHECK(over_bed == 0u);
    CHECK(wet_wrong == 0u);
    CHECK(over_level == 0u);
    CHECK(bank_parked == 0u);
    CHECK(floor_sunk == 0u);
    // The cut's vertices (about 1,600 of the grid's 9,409 at the scene's LOD) in each regime.
    CHECK(wet > 300u);
    CHECK(beside_level > 3u);  // the rim, or the plane bank: a bank above the water
    if (bank) {
      CHECK(beside_parked == 0u);  // a plane bank under a plane surface: none parked
    } else {
      CHECK(beside_parked > 3u);  // the dam's face: a floor below the reservoir
    }
    CHECK(parked > 300u);
    CHECK(interior > 300u);
    CHECK(normal_wrong == 0u);
    MESSAGE("live water, " << std::string(what) << ": " << wet << " wet, " << beside_level
                           << " dry at a carried level, " << beside_parked
                           << " dry beside water and parked, " << parked << " parked, "
                           << shallow_floor << " floors under a front shallower than the park, "
                           << "worst normal " << worst_normal);
    return shallow_floor;
  };

  gfx::DeformDesc live{};
  live.stages = gfx::k_deform_stage_water;
  live.cache = grid_buffer.address;
  live.first_part = std::bit_cast<u32>(37.25f);  // the clock: the live stage reads none of it
  Vector<f32> lifted;
  Vector<u32> words;
  run(live, lifted, words);
  check(depth, bed, lifted, words, "the reservoir", false);
  live.cache = deeper_grid_buffer.address;
  run(live, lifted, words);
  check(deeper, bed, lifted, words, "the second buffer", false);

  // (7) W233: a plane bank of 1 degree whose fall line is turned 135 degrees from +x (across the
  // mesh's diagonal) under a surface falling 1:100 towards the shore, as a spill over a sill does:
  // the carried surface is the plane's own at every dry vertex beside the water, so none parks,
  // where without the carry about half of them would (the surface falls faster than the bank
  // rises). And in the dry bank a pit, columns 8 to 42 and rows 64 to 91, of one repeating row: a
  // wall; a pool; a ledge whose level stands 8 cm over the pool's, so the wall beyond it is carried
  // 8 cm over the ledge's level and kept to the park over it; a dry top; and a 3 mm film down a
  // slope of 5 mm a cell from it (a rise under the park, so the bound on the carried rise leaves it
  // alone), thinning no faster than a plane, so each wet neighbour's level is under the
  // top's ground and its carried level over it: the top stands at its ground and is not parked.
  Vector<f32> plane_bed(k_grid * k_grid);
  Vector<f32> plane_depth(k_grid * k_grid);
  {
    const f64 slope = std::tan(1.0 * 3.14159265358979323846 / 180.0);
    const f64 nx = -0.70710678118654752;
    const f64 nz = 0.70710678118654752;
    // The pit's row: {bed over 0.4 m, depth}.
    // Seven columns, so the cut's coarser vertices meet every column of it in some period.
    constexpr f32 k_pit[7][2] = {{0.50f, 0.0f}, {0.0f, 0.03f},    {0.10f, 0.01f}, {0.50f, 0.0f},
                                 {0.30f, 0.0f}, {0.295f, 0.003f}, {0.29f, 0.003f}};
    for (u32 z = 0; z < k_grid; ++z) {
      for (u32 x = 0; x < k_grid; ++x) {
        const f64 cx = -10.0 + static_cast<f64>(cell) * static_cast<f64>(x);
        const f64 cz = -10.0 + static_cast<f64>(cell) * static_cast<f64>(z);
        const f64 up = (cx - 0.0731) * nx + (cz - 0.0417) * nz;  // along the fall line, uphill
        const f64 ground = 0.75 + slope * up;
        const f64 surface = 0.75 - up / 100.0;
        const u32 at = z * k_grid + x;
        plane_bed[at] = static_cast<f32>(ground);
        plane_depth[at] = static_cast<f32>(std::max(surface - ground, 0.0));
        if (x >= 8 && x < 43 && z >= 64 && z < 92) {
          plane_bed[at] = 0.4f + k_pit[(x - 8) % 7][0];
          plane_depth[at] = k_pit[(x - 8) % 7][1];
        }
      }
    }
  }
  gfx::BufferResource plane_bed_buffer;
  gfx::BufferResource plane_state_buffer;
  gfx::BufferResource plane_grid_buffer;
  REQUIRE(gfx::upload_buffer(device, plane_bed.data(), u64{plane_bed.size()} * sizeof(f32),
                             k_address, plane_bed_buffer, &error));
  REQUIRE(gfx::upload_buffer(device, plane_depth.data(), u64{plane_depth.size()} * sizeof(f32),
                             k_address, plane_state_buffer, &error));
  gfx::WaterLiveGrid plane_grid = grid;
  plane_grid.bed = plane_bed_buffer.address;
  plane_grid.state = plane_state_buffer.address;
  REQUIRE(gfx::upload_buffer(device, &plane_grid, sizeof(plane_grid), k_address, plane_grid_buffer,
                             &error));
  live.cache = plane_grid_buffer.address;
  run(live, lifted, words);
  check(plane_depth, plane_bed, lifted, words, "a 1 degree bank under a 1:100 fall, and a pit",
        true);
  for (gfx::BufferResource* b : {&plane_bed_buffer, &plane_state_buffer, &plane_grid_buffer})
    gfx::destroy_buffer(device, *b);

  // (8) W242: fronts over a dry floor, one every thirteen columns (so the cut's coarser vertices
  // meet every column in some period): five deep columns, the cell beyond the tip, the tip, six
  // dry. In rows 0 to 47 the floor is flat and the tip a 2 mm film with the cell beyond it r times
  // as deep, r from 0.25 to 4, so the tip's carried level crosses the floor at r = 2 in the middle
  // of them; in rows 48 to 96 the remaining state the 2026-12-01 mend left, a surface rising 4 mm a
  // cell towards the dry vertex up a 3 degree bank, the tip's own level from 5 mm under the dry
  // vertex's bed to 5 mm over it. Every dry vertex beside a front whose excess is under the park
  // stands no further under its bed than that excess; without W242 it parks.
  Vector<f32> front_bed(k_grid * k_grid);
  Vector<f32> front_depth(k_grid * k_grid);
  {
    const f32 rise = cell * static_cast<f32>(std::tan(3.0 * 3.14159265358979323846 / 180.0));
    for (u32 z = 0; z < k_grid; ++z) {
      const bool flat = z < 48;
      const f32 r = 0.25f + 3.75f * static_cast<f32>(z) / 47.0f;
      const f32 over = -0.005f + 0.01f * static_cast<f32>(z - std::min(z, 48u)) / 48.0f;
      for (u32 x = 0; x < k_grid; ++x) {
        const u32 c = x % 13;  // 0 to 4 deep; 5 beyond the tip; 6 the tip; 7 to 12 dry
        const u32 at = z * k_grid + x;
        const f32 below = static_cast<f32>(c < 7 ? 7 - c : 0);  // cells under the dry vertex
        front_bed[at] = flat ? 0.5f : 0.5f - rise * below;
        const f32 level = 0.5f + over - 0.004f * static_cast<f32>(c < 7 ? 6 - c : 0);
        if (flat) {
          front_depth[at] = c < 5 ? 0.3f : (c == 5 ? r * 0.002f : (c == 6 ? 0.002f : 0.0f));
        } else {
          front_depth[at] = c < 7 ? level - front_bed[at] : 0.0f;
        }
      }
    }
  }
  gfx::BufferResource front_bed_buffer;
  gfx::BufferResource front_state_buffer;
  gfx::BufferResource front_grid_buffer;
  REQUIRE(gfx::upload_buffer(device, front_bed.data(), u64{front_bed.size()} * sizeof(f32),
                             k_address, front_bed_buffer, &error));
  REQUIRE(gfx::upload_buffer(device, front_depth.data(), u64{front_depth.size()} * sizeof(f32),
                             k_address, front_state_buffer, &error));
  gfx::WaterLiveGrid front_grid = grid;
  front_grid.bed = front_bed_buffer.address;
  front_grid.state = front_state_buffer.address;
  REQUIRE(gfx::upload_buffer(device, &front_grid, sizeof(front_grid), k_address, front_grid_buffer,
                             &error));
  live.cache = front_grid_buffer.address;
  run(live, lifted, words);
  CHECK(check(front_depth, front_bed, lifted, words, "fronts over a dry floor", false) > 20u);
  for (gfx::BufferResource* b : {&front_bed_buffer, &front_state_buffer, &front_grid_buffer})
    gfx::destroy_buffer(device, *b);

  // (6) No grid: a still body's record is the rest pose, word for word, as it was.
  Vector<f32> identity;
  Vector<u32> identity_normals;
  gfx::DeformDesc rigid{};
  rigid.stages = gfx::k_deform_stage_procedural | gfx::k_deform_identity;
  run(rigid, identity, identity_normals);
  gfx::WaterSurface still{};
  gfx::BufferResource still_buffer;
  REQUIRE(gfx::upload_buffer(device, &still, sizeof(still), k_address, still_buffer, &error));
  gfx::DeformDesc water{};
  water.stages = gfx::k_deform_stage_water;
  water.joints = still_buffer.address;
  water.first_part = std::bit_cast<u32>(37.25f);
  run(water, lifted, words);
  CHECK(std::memcmp(lifted.data(), identity.data(), u64{scene.cut_vertices} * 3 * sizeof(f32)) ==
        0);

  for (gfx::BufferResource* b : {&still_buffer, &bed_buffer, &state_buffer, &deeper_buffer,
                                 &grid_buffer, &deeper_grid_buffer, &normals, &host_normals, &host})
    gfx::destroy_buffer(device, *b);
  gfx::destroy_compute_pipeline(device, deform_pipeline);
  gfx::destroy_shader_module(device, deform_module);
  frames.destroy();
  scene.destroy(device);
  device.destroy();
}

// G301 (docs/experiments/sward-on-steep-slopes.md): **the pool stands a lifted field's blades back
// up on their roots**, on the device. The grid's cut drawn as a field instance whose record is a
// turn sheared vertically by the ground's rest past the cap, calm, with no rest distance (a share
// of the wind of 1 at every root): every vertex the pool writes is `gfx::field_lift_position` of
// its rest position about its part's root plus its root's `gfx::field_lift_spread` (G307), the CPU
// mirror of deform.slang's `field_lift_apply`,
// which every way out of `field_vertex` past the keep calls. A vertex at a fraction of 0 (a root)
// and one above it take the same path in a calm, so both are here. sward_lift_tests.cpp holds the
// mirror to the record's own linear map off the device.
TEST_CASE("deform: a lifted field's pool stands every blade up on its root, as the CPU mirror") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;

  DeformScene scene;
  REQUIRE_MESSAGE(scene.create(device, 33, gfx::k_deform_identity, &error), error);
  const u32 cut_count = scene.cut_count();
  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  constexpr gfx::BufferUsage k_address = k_storage | gfx::BufferUsage::ShaderDeviceAddress;

  // The record: a yaw of 0.4 rad tipped 15 degrees about z (R = T Y, a tip like the cap's, though
  // the placement never pairs it with a lift that has a z part), its row 1 sheared by a rise,
  // row 1 += 0.45 row 0 - 0.2 row 2. G307: the tip is what gives the pool's spread
  // (`gfx::field_lift_spread`) something to move; with none, u is e_y and the spread is zero, and
  // a shader that dropped it would still match. Here it moves the roots at (2, 0.5, -1) and
  // (-3, 0, 2) by 51 and 70 mm, past the bound below (1e-5 of 1 + |want|) by over a thousand.
  const f32 c = std::cos(0.4f);
  const f32 s = std::sin(0.4f);
  const f32 tip_c = std::cos(0.2617994f);
  const f32 tip_s = std::sin(0.2617994f);
  const f32 tip[3][3] = {{tip_c, -tip_s, 0.0f}, {tip_s, tip_c, 0.0f}, {0.0f, 0.0f, 1.0f}};
  const f32 yaw[3][3] = {{c, 0.0f, s}, {0.0f, 1.0f, 0.0f}, {-s, 0.0f, c}};
  Mat4 world = Mat4::identity();
  for (u32 i = 0; i < 3; ++i)
    for (u32 j = 0; j < 3; ++j)
      world.at(i, j) = tip[i][0] * yaw[0][j] + tip[i][1] * yaw[1][j] + tip[i][2] * yaw[2][j];
  for (u32 j = 0; j < 3; ++j) world.at(1, j) += 0.45f * world.at(0, j) - 0.2f * world.at(2, j);
  gfx::InstanceDesc record;
  gfx::set_instance_transform(record, world);
  record.flags &= ~gfx::k_instance_uniform_scale;
  record.deform = 0;
  const gfx::FieldLift lift = gfx::field_lift(record);
  REQUIRE(lift.on);

  // Three blades, their roots across the grid; every vertex a part of one, a fifth of them roots.
  const Vec4 blades[3] = {Vec4{0.0f, 0.0f, 0.0f, 0.3f}, Vec4{2.0f, 0.5f, -1.0f, 0.3f},
                          Vec4{-3.0f, 0.0f, 2.0f, 0.3f}};
  const u32 vertex_count = static_cast<u32>(scene.lod.mesh.quantized.size() / 3);
  Vector<u32> motion(vertex_count);
  for (u32 v = 0; v < vertex_count; ++v)
    motion[v] = (v % 3) | ((v % 5 == 0 ? 0u : 40000u) << 16);
  Vector<u8> flora(static_cast<u32>(gfx::k_flora_field_frame_bytes + 256), u8{0});  // calm
  const gfx::FloraFieldFrame calm{};
  const f32 share = gfx::field_fade(calm, 0.0f);
  REQUIRE(share == 1.0f);

  gfx::BufferResource instances, blade_buffer, motion_buffer, flora_buffer, table, host;
  gfx::DeformDesc desc{};
  desc.stages = gfx::k_deform_stage_flora | gfx::k_deform_flora_field;
  desc.joint_count = 3;
  desc.first_channel = std::bit_cast<u32>(1.0f);  // the compliance; the calm takes no share of it
  REQUIRE(gfx::upload_buffer(device, &record, sizeof(record), k_address, instances, &error));
  REQUIRE(gfx::upload_buffer(device, blades, sizeof(blades), k_address, blade_buffer, &error));
  desc.joints = blade_buffer.address;
  REQUIRE(gfx::upload_buffer(device, motion.data(), motion.size() * sizeof(u32), k_address,
                             motion_buffer, &error));
  REQUIRE(gfx::upload_buffer(device, flora.data(), flora.size(), k_address, flora_buffer, &error));
  REQUIRE(gfx::upload_buffer(device, &desc, sizeof(desc), k_address, table, &error));
  const u64 pool_bytes = u64{scene.pool_vertices} * 3 * sizeof(f32);
  REQUIRE(
      gfx::create_buffer(device, pool_bytes, gfx::BufferUsage::TransferDst, true, host, &error));

  gfx::FrameContext frames;
  REQUIRE(frames.create(device, 1, &error));
  gfx::ShaderModuleHandle module = gfx::create_shader_module(device, shaders::k_deform_spirv,
                                                             shaders::k_deform_spirv_size, &error);
  REQUIRE(module.valid());
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "deform_main", {},
                                               sizeof(gfx::DeformParams), pipeline, &error),
                  error);
  gfx::DeformParams params = scene.params(0.0f);
  params.instances = instances.address;
  params.deform = table.address;
  params.motion = motion_buffer.address;
  params.flora = flora_buffer.address + gfx::k_flora_field_frame_bytes;

  gfx::RenderGraph graph(device);
  const gfx::RgBuffer rg_pool = graph.import_buffer("pool", scene.pool);
  const gfx::RgBuffer rg_host = graph.import_buffer("host", host);
  graph.add_pass(
      "reset", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) { b.write(rg_pool, gfx::Access::TransferWrite); },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        cb.fill_buffer(scene.pool.buffer, 0, gfx::k_whole_size, k_sentinel);
      });
  graph.add_pass(
      "deform", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) { b.write(rg_pool, gfx::Access::ComputeWrite); },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
        cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(params), &params);
        cb.dispatch(cut_count, 1, 1);
      });
  graph.add_pass(
      "readback", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) {
        b.read(rg_pool, gfx::Access::TransferRead);
        b.write(rg_host, gfx::Access::TransferWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        cb.copy_buffer(scene.pool.buffer, host.buffer, gfx::BufferCopy{0, 0, pool_bytes});
      });
  REQUIRE_MESSAGE(graph.compile(&error), error);
  gfx::CommandList commands = frames.begin_frame();
  graph.execute(commands);
  REQUIRE(frames.wait(frames.end_frame()));
  const auto* pool = static_cast<const f32*>(host.mapped);

  const Vec3 origin = scene.lod.mesh.quant_origin;
  const f32 step = scene.lod.mesh.quant_scale;
  u32 checked = 0, wrong = 0, moved = 0;
  f32 worst = 0.0f;
  for (u32 e = 0; e < cut_count; ++e) {
    const geometry::ClusterDesc& cluster = scene.lod.mesh.clusters[scene.cut[e]];
    for (u32 v = 0; v < cluster.vertex_count; ++v) {
      const u32 vertex = cluster.vertex_offset + v;
      const u32 slot = scene.slot_table[e] + v;
      const Vec3 rest{origin.x + static_cast<f32>(scene.lod.mesh.quantized[vertex * 3]) * step,
                      origin.y + static_cast<f32>(scene.lod.mesh.quantized[vertex * 3 + 1]) * step,
                      origin.z + static_cast<f32>(scene.lod.mesh.quantized[vertex * 3 + 2]) * step};
      const Vec3 root = blades[vertex % 3].xyz();
      const Vec3 want = gfx::field_lift_position(lift, rest, root, share) +
                        gfx::field_lift_spread(lift, root, share);  // G307
      const Vec3 got{pool[slot * 3], pool[slot * 3 + 1], pool[slot * 3 + 2]};
      const f32 err = length(got - want);
      worst = std::max(worst, err);
      ++checked;
      if (err > 1.0e-5f * (1.0f + length(want))) ++wrong;
      if (length(want - rest) > 1.0e-3f) ++moved;
    }
  }
  MESSAGE("a lifted field's pool: " << checked << " vertices checked against the CPU mirror, "
                                    << moved << " stood up from their rest, " << wrong
                                    << " wrong, the worst " << worst << " m");
  CHECK(checked == scene.cut_vertices);
  CHECK(moved * 2 > checked);  // the stand-up is not a no-op for this record
  CHECK(wrong == 0);

  graph.reset();
  for (gfx::BufferResource* b :
       {&instances, &blade_buffer, &motion_buffer, &flora_buffer, &table, &host})
    gfx::destroy_buffer(device, *b);
  gfx::destroy_compute_pipeline(device, pipeline);
  gfx::destroy_shader_module(device, module);
  frames.destroy();
  scene.destroy(device);
  device.destroy();
}

// G366 (renderer.md, "The flutter eased with a blade's size"), on the device. Three blades in a
// steady wind whose roots stand 2, 5.4 and 8 m from the eye, 8 mm wide under a scale of 1000
// pixels a metre at a metre: 4, 1.48 and 1 pixels. With no gust waves the gust is a half, so a
// vertex's angle about its root is its fraction of `c s (1 + 0.425 a sin(clock + phase))`, `a` the
// share of the flutter left, and two frames a quarter of the flutter's turn apart give `0.425 a`
// whatever the blade's phase is. What must hold: the two words change no byte of a pipeline without
// the constant; the constant changes nothing where either word is 0; and with all three the share
// is `gfx::field_flutter_share`'s at each blade, while the lean the flutter is added to is whole.
TEST_CASE("deform: a field's flutter is eased by its blade's pixels, and its lean is not") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;

  DeformScene scene;
  REQUIRE_MESSAGE(scene.create(device, 33, gfx::k_deform_identity, &error), error);
  const u32 cut_count = scene.cut_count();
  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  constexpr gfx::BufferUsage k_address = k_storage | gfx::BufferUsage::ShaderDeviceAddress;
  constexpr f32 k_ease = 0.3f;
  constexpr f32 k_compliance = 0.2f;
  constexpr f32 k_width = 0.008f;
  constexpr f32 k_flutter = 0.25f + 0.35f * 0.5f;  // deform.slang's, at a gust of a half
  constexpr u32 k_fraction = 40000;
  const Vec4 blades[3] = {Vec4{2.0f, 0.0f, 0.0f, 0.3f}, Vec4{0.0f, 0.0f, 5.4f, 0.3f},
                          Vec4{0.0f, 0.0f, -8.0f, 0.3f}};
  const u32 vertex_count = static_cast<u32>(scene.lod.mesh.quantized.size() / 3);
  Vector<u32> motion(vertex_count);
  for (u32 v = 0; v < vertex_count; ++v)
    motion[v] = (v % 3) | (k_fraction << 16);
  gfx::BufferResource blade_buffer, motion_buffer, host;
  REQUIRE(gfx::upload_buffer(device, blades, sizeof(blades), k_address, blade_buffer, &error));
  REQUIRE(gfx::upload_buffer(device, motion.data(), motion.size() * sizeof(u32), k_address,
                             motion_buffer, &error));
  const u64 pool_bytes = u64{scene.pool_vertices} * 3 * sizeof(f32);
  REQUIRE(
      gfx::create_buffer(device, pool_bytes, gfx::BufferUsage::TransferDst, true, host, &error));
  gfx::FrameContext frames;
  REQUIRE(frames.create(device, 1, &error));
  gfx::ShaderModuleHandle module = gfx::create_shader_module(device, shaders::k_deform_spirv,
                                                             shaders::k_deform_spirv_size, &error);
  REQUIRE(module.valid());
  gfx::ComputePipeline plain;
  gfx::ComputePipeline eased;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "deform_main", {},
                                               sizeof(gfx::DeformParams), plain, &error),
                  error);
  gfx::Specialization spec;
  spec.set(gfx::k_spec_flora_flutter_ease, std::bit_cast<u32>(k_ease));
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "deform_main", {},
                                               sizeof(gfx::DeformParams), spec, eased, &error),
                  error);

  // The pool as `pipeline` writes it with the record saying `width_m`, the block `scale`, and the
  // flutter's clock at `clock` radians.
  const auto pose = [&](const gfx::ComputePipeline& pipeline, f32 width_m, f32 scale, f32 clock) {
    Vector<u8> flora(static_cast<u32>(gfx::k_flora_field_frame_bytes + 256), u8{0});
    gfx::FloraFieldFrame field{};
    field.wind = Vec4{1.0f, 0.0f, 1.0f, clock};
    field.pixel_scale = scale;
    std::memcpy(flora.data(), &field, sizeof(field));
    gfx::DeformDesc desc{};
    desc.stages = gfx::k_deform_stage_flora | gfx::k_deform_flora_field;
    desc.joints = blade_buffer.address;
    desc.joint_count = 3;
    desc.first_channel = std::bit_cast<u32>(k_compliance);
    desc.first_part = std::bit_cast<u32>(width_m);
    gfx::BufferResource flora_buffer, table;
    REQUIRE(
        gfx::upload_buffer(device, flora.data(), flora.size(), k_address, flora_buffer, &error));
    REQUIRE(gfx::upload_buffer(device, &desc, sizeof(desc), k_address, table, &error));
    gfx::DeformParams params = scene.params(0.0f);
    params.deform = table.address;
    params.motion = motion_buffer.address;
    params.flora = flora_buffer.address + gfx::k_flora_field_frame_bytes;
    gfx::RenderGraph graph(device);
    const gfx::RgBuffer rg_pool = graph.import_buffer("pool", scene.pool);
    const gfx::RgBuffer rg_host = graph.import_buffer("host", host);
    graph.add_pass(
        "reset", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) { b.write(rg_pool, gfx::Access::TransferWrite); },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.fill_buffer(scene.pool.buffer, 0, gfx::k_whole_size, k_sentinel);
        });
    graph.add_pass(
        "deform", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) { b.write(rg_pool, gfx::Access::ComputeWrite); },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
          cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(params), &params);
          cb.dispatch(cut_count, 1, 1);
        });
    graph.add_pass(
        "readback", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(rg_pool, gfx::Access::TransferRead);
          b.write(rg_host, gfx::Access::TransferWrite);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.copy_buffer(scene.pool.buffer, host.buffer, gfx::BufferCopy{0, 0, pool_bytes});
        });
    REQUIRE_MESSAGE(graph.compile(&error), error);
    gfx::CommandList commands = frames.begin_frame();
    graph.execute(commands);
    REQUIRE(frames.wait(frames.end_frame()));
    const auto* mapped = static_cast<const f32*>(host.mapped);
    Vector<f32> out(scene.cut_vertices * 3);
    std::memcpy(out.data(), mapped, u64{out.size()} * sizeof(f32));
    graph.reset();
    gfx::destroy_buffer(device, flora_buffer);
    gfx::destroy_buffer(device, table);
    return out;
  };

  constexpr f32 k_quarter = 1.57079633f;
  const Vector<f32> was = pose(plain, 0.0f, 0.0f, 0.0f);
  const u64 bytes = u64{was.size()} * sizeof(f32);
  // Without the constant neither word is read.
  CHECK(std::memcmp(pose(plain, k_width, 1000.0f, 0.0f).data(), was.data(), bytes) == 0);
  // With it, a share of exactly 1 where either word is 0. Another pipeline of the same module, so
  // held to rounding and not to the bit.
  const auto farthest = [&](const Vector<f32>& a) {
    f32 worst = 0.0f;
    for (u32 i = 0; i < a.size(); ++i)
      worst = std::max(worst, std::fabs(a[i] - was[i]));
    return worst;
  };
  CHECK(farthest(pose(eased, k_width, 0.0f, 0.0f)) <= 1.0e-5f);
  CHECK(farthest(pose(eased, 0.0f, 1000.0f, 0.0f)) <= 1.0e-5f);

  const Vector<f32> now = pose(eased, k_width, 1000.0f, 0.0f);
  const Vector<f32> later = pose(eased, k_width, 1000.0f, k_quarter);
  const Vector<f32> opposite = pose(eased, k_width, 1000.0f, 2.0f * k_quarter);
  gfx::FloraFieldFrame block{};
  block.pixel_scale = 1000.0f;
  const Vec3 origin = scene.lod.mesh.quant_origin;
  const f32 step = scene.lod.mesh.quant_scale;
  const f32 of = static_cast<f32>(k_fraction) / 65535.0f * k_compliance;
  f32 worst_share[3] = {};
  f32 worst_lean[3] = {};
  u32 checked[3] = {};
  for (u32 e = 0; e < cut_count; ++e) {
    const geometry::ClusterDesc& cluster = scene.lod.mesh.clusters[scene.cut[e]];
    for (u32 v = 0; v < cluster.vertex_count; ++v) {
      const u32 vertex = cluster.vertex_offset + v;
      const u32 slot = scene.slot_table[e] + v;
      const u32 part = vertex % 3;
      const f32 x =
          origin.x + static_cast<f32>(scene.lod.mesh.quantized[vertex * 3]) * step - blades[part].x;
      const f32 y = origin.y + static_cast<f32>(scene.lod.mesh.quantized[vertex * 3 + 1]) * step -
                    blades[part].y;
      if (x * x + y * y < 1.0f) continue;  // too near the axis to read an angle off
      // The angle the pose turned it by, up towards +x, about the axis through its root.
      const auto turned = [&](const Vector<f32>& pool) {
        const f32 px = pool[slot * 3] - blades[part].x;
        const f32 py = pool[slot * 3 + 1] - blades[part].y;
        return std::atan2(px * y - py * x, px * x + py * y);
      };
      const f32 a0 = turned(now);
      const f32 a1 = turned(later);
      const f32 a2 = turned(opposite);
      const f32 lean = 0.5f * (a0 + a2);  // the flutter's two halves cancel
      const f32 swing = std::sqrt((a0 - lean) * (a0 - lean) + (a1 - lean) * (a1 - lean));
      const f32 want = gfx::field_flutter_share(block, k_width, length(blades[part].xyz()), k_ease);
      worst_lean[part] = std::max(worst_lean[part], std::fabs(lean / of - 1.0f));
      worst_share[part] = std::max(worst_share[part], std::fabs(swing / (of * k_flutter) - want));
      ++checked[part];
    }
  }
  CHECK(gfx::field_flutter_share(block, k_width, 2.0f, k_ease) == 1.0f);
  CHECK(gfx::field_flutter_share(block, k_width, 5.4f, k_ease) < 0.9f);
  CHECK(gfx::field_flutter_share(block, k_width, 8.0f, k_ease) == 1.0f - k_ease);
  for (u32 part = 0; part < 3; ++part) {
    CAPTURE(part);
    MESSAGE("blade " << part << ": " << checked[part] << " vertices, the lean within "
                     << worst_lean[part] << " and the flutter's share within "
                     << worst_share[part]);
    CHECK(checked[part] > 20u);
    CHECK(worst_lean[part] <= 1.0e-3f);
    CHECK(worst_share[part] <= 1.0e-3f);
  }

  for (gfx::BufferResource* b : {&blade_buffer, &motion_buffer, &host})
    gfx::destroy_buffer(device, *b);
  gfx::destroy_compute_pipeline(device, plain);
  gfx::destroy_compute_pipeline(device, eased);
  gfx::destroy_shader_module(device, module);
  frames.destroy();
  scene.destroy(device);
  device.destroy();
}
