// Thin live water's waterline and surface on the ground (roadmap R273, 2026-12-10;
// docs/water-shading.md, "Thin live water on the ground";
// docs/experiments/live-water-track-regime.md, §4 and §5 step 1): the water's surface a ground
// pixel reads is taken from the wet cells only, so the waterline is where the water's level meets
// the drawn ground and never a band past it to the dry cells' centres; and its slope is one field
// across the cells, so the sheet draws no facet on the lines through the centres. Held against the
// reference in double (water_reference.h, `live_sample`, `sheet_over_ground`) within the shading
// tests' 2 of 255, and the reference's slope against the levels' own with no device. The device
// cases skip only without 64-bit buffer atomics.
#include "brdf_reference.h"
#include "raster_path.h"
#include "scene_fixture.h"
#include "water_live_detail_reference.h"
#include "water_reference.h"
#include "wet_reference.h"

#include <domain/geometry/cluster.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/frame.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/water_live_grid.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <shaders/visibility_resolve_water.spv.h>
#include <string>
#include <vector>

using namespace engine;
namespace ref = engine::brdf_ref;
namespace wref = engine::water_ref;

namespace {

constexpr u32 k_frame = 128;
constexpr double k_pi_d = 3.14159265358979323846;
// The ground: a strip of 64 columns along x over [-5, 5], each the full 10 m along z.
constexpr u32 k_columns = 64;
constexpr double k_column_m = 10.0 / k_columns;
// The grid over it: 20 cells of 0.5 m a side, its low corner at (-5, -5).
constexpr u32 k_cells = 20;
constexpr f32 k_cell = 0.5f;
// The eye overhead with a 1° view: a pixel is 0.082 m of ground.
const Vec3 k_eye{0.0f, 600.0f, 0.0f};
const Vec3 k_target{};
const Vec3 k_view_up{0.0f, 0.0f, -1.0f};
const f32 k_fov_y = radians(1.0f);

// The drawn strip: its vertices at the columns' edges (two a column edge, z = -5 and 5).
struct Strip {
  std::vector<Vec3> positions;
  std::vector<Vec3> normals;
  static u32 column_of(double x) {
    return std::min(static_cast<u32>(std::max((x + 5.0) / k_column_m, 0.0)), k_columns - 1);
  }
  // The drawn ground's height at x: the column's two edges, linear between.
  double height(double x) const {
    const u32 i = column_of(x);
    const double t = (x - (-5.0 + k_column_m * i)) / k_column_m;
    const double y0 = static_cast<double>(positions[2 * i].y);
    const double y1 = static_cast<double>(positions[2 * i + 2].y);
    return y0 + (y1 - y0) * t;
  }
  // The ground's shading normal at x: the column's two vertex normals interpolated.
  ref::Dvec3 normal(double x) const {
    const u32 i = column_of(x);
    const double s = (x - (-5.0 + k_column_m * i)) / k_column_m;
    const ref::Dvec3 n0 = ref::dvec3(normals[2 * i]);
    const ref::Dvec3 n1 = ref::dvec3(normals[2 * i + 2]);
    return ref::normalize(n0 + (n1 - n0) * s);
  }
  // Where pixel (x, y)'s view ray meets the drawn strip (its column found by x, which the
  // near-vertical ray settles in a few steps).
  ref::Dvec3 point(u32 x, u32 y) const {
    const ref::Dvec3 eye = ref::dvec3(k_eye);
    const ref::Dvec3 dir = ref::pixel_direction(
        eye, ref::dvec3(k_target), ref::dvec3(k_view_up), static_cast<double>(k_fov_y), 1.0,
        k_frame, k_frame, static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5);
    double t = -eye.y / dir.y;
    for (u32 step = 0; step < 4; ++step) {
      const ref::Dvec3 at = eye + dir * t;
      t = (height(at.x) - eye.y) / dir.y;
    }
    return eye + dir * t;
  }
};

// A strip of the ground `y(x)` with its shading normal from the slope `dy(x)`.
template <typename Height, typename Slope>
Strip make_strip(Height y, Slope dy) {
  Strip s;
  for (u32 i = 0; i <= k_columns; ++i) {
    const double x = -5.0 + k_column_m * i;
    const ref::Dvec3 n = ref::normalize(ref::Dvec3{-dy(x), 1.0, 0.0});
    for (const f32 z : {-5.0f, 5.0f}) {
      s.positions.push_back(Vec3{static_cast<f32>(x), static_cast<f32>(y(x)), z});
      s.normals.push_back(
          Vec3{static_cast<f32>(n.x), static_cast<f32>(n.y), static_cast<f32>(n.z)});
    }
  }
  return s;
}

// The grid over the strip, the park as the GPU scene gives a grid (5 cm), its instance and water
// material the frame's (0 and 1).
gfx::WaterLiveGrid strip_grid() {
  gfx::WaterLiveGrid grid{};
  grid.nx = k_cells;
  grid.ny = k_cells;
  grid.cell_m = k_cell;
  grid.origin_x = -5.0f;
  grid.origin_z = -5.0f;
  grid.dry_depth_m = 1.0e-9f;
  grid.park_m = 0.05f;
  grid.instance = 0;
  grid.material = 1;
  grid.terrain_mesh = 0;
  return grid;
}
// A cell's centre along x.
double cell_centre(u32 x) { return -5.0 + static_cast<double>(k_cell) * (x + 0.5); }

// The materials: the ground (every cluster's), the live body's water `still` and its optics.
struct StripMaterials {
  gfx::ResolveMaterial table[3];
};
StripMaterials strip_materials(const gfx::WaterShading& still) {
  gfx::WaterOptics clear;
  clear.turbidity = 0.3f;
  StripMaterials m;
  m.table[0].albedo = Vec4{0.55f, 0.45f, 0.32f, 0.9f};
  gfx::set_water_material(m.table[1], still);
  m.table[1].flags |= gfx::k_material_water_live;
  gfx::set_water_optics(m.table[1], m.table[2], clear);
  return m;
}

// A ground mesh (`positions`, `normals`, `indices`) drawn from the eye overhead under a sun
// `sun_ref` of radiance `sun` and a black sky, with the resolve pipeline a scene with a live body
// makes: `drawn` with the grid named, `taken_out` without; `path` the rasterizer's name. `flume` is
// what the pipeline gives `gfx::k_spec_water_live_flume` (W365); `k_flume_unset`, the default,
// gives it nothing, as the renderer does with the switch off.
constexpr u32 k_flume_unset = ~0u;
// What R274 adds to a draw: what the pipeline gives `gfx::k_spec_water_live_detail` (or nothing),
// the depth-mean velocity every cell's momenta are made of, laid behind the depths as the live
// state's planes are (`WaterLiveGrid::state`), and the water's clock. The default uploads the
// depths alone, as every case before it did.
struct FlowDraw {
  u32 detail = k_flume_unset;
  bool momenta = false;
  f32 u = 0.0f;
  f32 w = 0.0f;
  f32 time_s = 0.0f;
};
// The state's planes h, hu, hv of a flow of one velocity over `depths`.
std::vector<f32> flow_planes(const std::vector<f32>& depths, f32 u, f32 w) {
  std::vector<f32> planes = depths;
  for (const f32 speed : {u, w})
    for (const f32 h : depths)
      planes.push_back(h * speed);
  return planes;
}
void draw_ground(gfx::Device& device, const std::vector<Vec3>& positions,
                 const std::vector<Vec3>& normals, const std::vector<u32>& indices,
                 const StripMaterials& m, gfx::WaterLiveGrid grid, const std::vector<f32>& depths,
                 const std::vector<f32>& beds, ref::Dvec3 sun_ref, double sun,
                 std::vector<u8>& drawn, std::vector<u8>& taken_out, std::string& path,
                 u32 flume = k_flume_unset, const FlowDraw& flow = {}) {
  std::string error;
  std::vector<Vec2> uvs(positions.size(), Vec2{0.0f, 0.0f});
  geometry::ClusterMesh mesh;
  {
    geometry::AttributeSource source;
    source.normals = normals;
    source.uvs = uvs;
    REQUIRE(geometry::build_clusters(positions, indices, geometry::ClusterBuildOptions{}, mesh,
                                     &error, source));
  }
  const u32 cluster_count = static_cast<u32>(mesh.clusters.size());
  REQUIRE(cluster_count > 0);
  const std::vector<u32> material_index(cluster_count, 0u);

  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  gfx::BufferResource clusters;
  gfx::BufferResource triangles;
  gfx::BufferResource attributes;
  gfx::BufferResource materials;
  gfx::BufferResource cluster_materials;
  gfx::BufferResource state;
  gfx::BufferResource bed;
  gfx::BufferResource grids;
  gfx_test::SingleInstance scene;
  REQUIRE(gfx::upload_buffer(device, mesh.clusters.data(),
                             mesh.clusters.size() * sizeof(geometry::ClusterDesc), k_storage,
                             clusters, &error));
  REQUIRE(scene.create(device, mesh, cluster_count, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.triangles.data(), mesh.triangles.size() * sizeof(u32),
                             k_storage, triangles, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.attributes.data(),
                             mesh.attributes.size() * sizeof(geometry::VertexAttributes), k_storage,
                             attributes, &error));
  REQUIRE(gfx::upload_buffer(device, m.table, sizeof(m.table), k_storage, materials, &error));
  REQUIRE(gfx::upload_buffer(device, material_index.data(), material_index.size() * sizeof(u32),
                             k_storage, cluster_materials, &error));
  const std::vector<f32> planes = flow.momenta ? flow_planes(depths, flow.u, flow.w) : depths;
  REQUIRE(gfx::upload_buffer(device, planes.data(), planes.size() * sizeof(f32), k_storage, state,
                             &error));
  REQUIRE(
      gfx::upload_buffer(device, beds.data(), beds.size() * sizeof(f32), k_storage, bed, &error));
  grid.state = state.address;
  grid.bed = bed.address;
  REQUIRE(gfx::upload_buffer(device, &grid, sizeof(grid), k_storage, grids, &error));

  const Mat4 view_proj =
      perspective_reversed_z(k_fov_y, 1.0f, 0.1f) * look_at(k_eye, k_target, k_view_up);
  gfx::BufferResource vis;
  gfx::BufferResource params;
  gfx::BufferResource host_color;
  REQUIRE(gfx::create_buffer(
      device, u64{k_frame} * k_frame * sizeof(u64),
      k_storage | gfx::BufferUsage::ShaderDeviceAddress | gfx::BufferUsage::TransferDst, false, vis,
      &error));
  REQUIRE(gfx::create_buffer(device, sizeof(gfx::ResolveParams),
                             k_storage | gfx::BufferUsage::ShaderDeviceAddress, true, params,
                             &error));
  REQUIRE(gfx::create_buffer(device, u64{k_frame} * k_frame * 4, gfx::BufferUsage::TransferDst,
                             true, host_color, &error));
  gfx::FrameContext frames;
  REQUIRE(frames.create(device, 2, &error));
  gfx::BindlessSet bindless;
  REQUIRE(bindless.create(device, gfx::BindlessConfig{}, &error));
  gfx::ShaderModuleHandle resolve_module =
      gfx::create_shader_module(device, shaders::k_visibility_resolve_water_spirv,
                                shaders::k_visibility_resolve_water_spirv_size, &error);
  REQUIRE(resolve_module.valid());
  gfx_test::ClusterRaster raster;
  REQUIRE_MESSAGE(raster.create(device, bindless.pipeline_layout(),
                                geometry::ClusterBuildOptions{}.max_triangles, &error),
                  error);
  path = std::string(raster.name());
  // The pipeline as a scene with a live body makes it.
  gfx::PipelineHandle live_pipeline = {};
  {
    gfx::GraphicsPipelineDesc resolve_desc;
    resolve_desc.vertex = resolve_module;
    resolve_desc.vertex_entry = "vs_fullscreen";
    resolve_desc.fragment = resolve_module;
    resolve_desc.fragment_entry = "fs_resolve";
    resolve_desc.layout = bindless.pipeline_layout();
    resolve_desc.color_format = gfx::Format::R8G8B8A8Unorm;
    resolve_desc.specialization.set(gfx::k_spec_resolve_diagnose,
                                    gfx::k_resolve_diagnose_water_live);
    if (flume != k_flume_unset)
      resolve_desc.specialization.set(gfx::k_spec_water_live_flume, flume);
    if (flow.detail != k_flume_unset)
      resolve_desc.specialization.set(gfx::k_spec_water_live_detail, flow.detail);
    REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, resolve_desc, live_pipeline, &error),
                    error);
  }

  gfx::ClusterDrawParams draw{};
  draw.view_proj = view_proj;
  draw.clusters = clusters.address;
  draw.mesh = scene.meshes.address;
  draw.instances = scene.instances.address;
  draw.triangles = triangles.address;
  draw.visibility = vis.address;
  draw.extent = gfx::draw_extent(k_frame, k_frame);

  auto* block = static_cast<gfx::ResolveParams*>(params.mapped);
  const u64 block_address = params.address;
  // One frame: whether the block names the grid; the picture's bytes out.
  const auto frame = [&](bool named, std::vector<u8>& out) {
    *block = gfx::ResolveParams{};
    block->sky = Vec4{0.0f, 0.0f, 0.0f, 1.0f};
    block->sun = Vec4{static_cast<f32>(sun_ref.x), static_cast<f32>(sun_ref.y),
                      static_cast<f32>(sun_ref.z), static_cast<f32>(sun)};
    block->camera = Vec4{k_eye, 0.0f};
    block->view_proj = view_proj;
    block->visibility = vis.address;
    block->clusters = clusters.address;
    block->mesh = scene.meshes.address;
    block->instances = scene.instances.address;
    block->triangles = triangles.address;
    block->materials = materials.address;
    block->cluster_materials = cluster_materials.address;
    block->attributes = attributes.address;
    block->width = k_frame;
    block->height = k_frame;
    block->water_live = named ? grids.address : 0;
    block->water_live_count = named ? 1u : 0u;
    block->water_time_s = flow.time_s;
    gfx::RenderGraph graph(device);
    const gfx::RgBuffer rg_vis = graph.import_buffer("vis", vis);
    const gfx::RgBuffer rg_host = graph.import_buffer("host", host_color);
    const gfx::RgImage target_image = graph.create_image(
        "resolved", {k_frame, k_frame, gfx::Format::R8G8B8A8Unorm,
                     gfx::ImageUsage::ColorAttachment | gfx::ImageUsage::TransferSrc});
    graph.add_pass(
        "clear", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) { b.write(rg_vis, gfx::Access::TransferWrite); },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.fill_buffer(vis.buffer, 0, gfx::k_whole_size, 0);
        });
    graph.add_pass(
        "visibility", gfx::PassKind::Raster,
        [&](gfx::PassBuilder& b) {
          b.render_area(k_frame, k_frame);
          b.write(rg_vis, gfx::Access::FragmentReadWrite);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          raster.draw(cb, bindless, draw, cluster_count);
        });
    graph.add_pass(
        "resolve", gfx::PassKind::Raster,
        [&](gfx::PassBuilder& b) {
          gfx::ClearColor clear_color{};
          b.color_attachment(target_image, gfx::LoadOp::Clear, clear_color);
          b.read(rg_vis, gfx::Access::FragmentRead);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Graphics, live_pipeline);
          bindless.bind(cb, gfx::BindPoint::Graphics);
          cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0, sizeof(u64),
                            &block_address);
          cb.draw(3, 1, 0, 0);
        });
    graph.add_pass(
        "readback", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(target_image, gfx::Access::TransferRead);
          b.write(rg_host, gfx::Access::TransferWrite);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph& g) {
          VkBufferImageCopy region{};
          region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
          region.imageExtent = {k_frame, k_frame, 1};
          vkCmdCopyImageToBuffer(gfx::vk::native(cb), gfx::vk::native(g.image(target_image).image),
                                 gfx::vk::native(g.image_layout(target_image)),
                                 gfx::vk::native(host_color.buffer), 1, &region);
        });
    REQUIRE_MESSAGE(graph.compile(&error), error);
    gfx::CommandList commands = frames.begin_frame();
    graph.execute(commands);
    REQUIRE(frames.wait(frames.end_frame()));
    const u8* bytes = static_cast<const u8*>(host_color.mapped);
    out.assign(bytes, bytes + u64{k_frame} * k_frame * 4);
    graph.reset();
  };
  frame(true, drawn);
  frame(false, taken_out);

  gfx::destroy_pipeline(device, live_pipeline);
  raster.destroy(device);
  gfx::destroy_shader_module(device, resolve_module);
  bindless.destroy();
  scene.destroy(device);
  for (gfx::BufferResource* b : {&host_color, &params, &vis, &attributes, &cluster_materials,
                                 &materials, &triangles, &clusters, &state, &bed, &grids}) {
    gfx::destroy_buffer(device, *b);
  }
  frames.destroy();
}

// The strip drawn as `draw_ground` draws a mesh: each column two triangles.
void draw_strip(gfx::Device& device, const Strip& strip, const StripMaterials& m,
                gfx::WaterLiveGrid grid, const std::vector<f32>& depths,
                const std::vector<f32>& beds, ref::Dvec3 sun_ref, double sun,
                std::vector<u8>& drawn, std::vector<u8>& taken_out, std::string& path,
                u32 flume = k_flume_unset, const FlowDraw& flow = {}) {
  std::vector<u32> indices;
  for (u32 i = 0; i < k_columns; ++i) {
    const u32 a = 2 * i;  // (x_i, -5), (x_i, 5), (x_i+1, -5), (x_i+1, 5)
    for (const u32 v : {a, a + 3, a + 2, a, a + 1, a + 3})
      indices.push_back(v);
  }
  draw_ground(device, strip.positions, strip.normals, indices, m, grid, depths, beds, sun_ref, sun,
              drawn, taken_out, path, flume, flow);
}

// **The renderer's own ground with a twist** (W374, 2026-12-20): the surface y = s x + tau x z
// drawn as the world's ring 0 draws ground, quads of 0.5 m on its lattice each split on one
// diagonal (from its low corner to its high one), and under it a grid whose cells' centres sit at
// the quads' centres, its bed the surface at each centre. The bed's bilinear is the surface itself
// (x z is bilinear), and the drawn triangles stand over it by tau v (h - u) at a point (u, v) of a
// quad of side h on its low triangle and tau u (h - v) on its high one, never under it, a quarter
// of the quad's twist at its centre: the drawing's error, which a load reports as
// `bed_point_diff_max_m`. With tau 0.1 that is 6.25 mm, and a film of 3 mm lies over the bed, so
// where the triangles stand over it by more than 3 mm they stand over the water's surface too.
constexpr double k_twist_rise = 0.1;
constexpr double k_twist = 0.1;
constexpr f32 k_twist_film = 0.003f;
constexpr u32 k_twist_quads = 20;  // 0.5 m quads over [-5, 5]
double twist_surface(double x, double z) { return k_twist_rise * x + k_twist * x * z; }
struct Twist {
  std::vector<Vec3> positions;
  std::vector<Vec3> normals;
  std::vector<u32> indices;
  // The drawn ground's height at (x, z): the quad's triangle, linear on it.
  double height(double x, double z) const {
    constexpr double h = 10.0 / k_twist_quads;
    const u32 i = std::min(static_cast<u32>(std::max((x + 5.0) / h, 0.0)), k_twist_quads - 1);
    const u32 j = std::min(static_cast<u32>(std::max((z + 5.0) / h, 0.0)), k_twist_quads - 1);
    const double x0 = -5.0 + h * i;
    const double z0 = -5.0 + h * j;
    const double u = (x - x0) / h;
    const double v = (z - z0) / h;
    const u32 row = k_twist_quads + 1;
    const auto y = [&](u32 a, u32 b) {
      return static_cast<double>(positions[(j + b) * row + (i + a)].y);
    };
    // Low triangle (u >= v): corners (0,0), (1,0), (1,1); high: (0,0), (1,1), (0,1).
    if (u >= v) return y(0, 0) + (y(1, 0) - y(0, 0)) * (u - v) + (y(1, 1) - y(0, 0)) * v;
    return y(0, 0) + (y(0, 1) - y(0, 0)) * (v - u) + (y(1, 1) - y(0, 0)) * u;
  }
  // Where pixel (x, y)'s view ray meets the drawn ground.
  ref::Dvec3 point(u32 x, u32 y) const {
    const ref::Dvec3 eye = ref::dvec3(k_eye);
    const ref::Dvec3 dir = ref::pixel_direction(
        eye, ref::dvec3(k_target), ref::dvec3(k_view_up), static_cast<double>(k_fov_y), 1.0,
        k_frame, k_frame, static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5);
    double t = -eye.y / dir.y;
    for (u32 step = 0; step < 6; ++step) {
      const ref::Dvec3 at = eye + dir * t;
      t = (height(at.x, at.z) - eye.y) / dir.y;
    }
    return eye + dir * t;
  }
};
// One shading normal for every vertex (the plane's, s along x), so the ground's own light is the
// same wherever the ray meets it and the case watches the water alone.
ref::Dvec3 twist_normal() { return ref::normalize(ref::Dvec3{-k_twist_rise, 1.0, 0.0}); }
Twist make_twist() {
  Twist t;
  constexpr double h = 10.0 / k_twist_quads;
  const ref::Dvec3 n = twist_normal();
  const Vec3 n_f{static_cast<f32>(n.x), static_cast<f32>(n.y), static_cast<f32>(n.z)};
  for (u32 j = 0; j <= k_twist_quads; ++j) {
    for (u32 i = 0; i <= k_twist_quads; ++i) {
      const double x = -5.0 + h * i;
      const double z = -5.0 + h * j;
      t.positions.push_back(
          Vec3{static_cast<f32>(x), static_cast<f32>(twist_surface(x, z)), static_cast<f32>(z)});
      t.normals.push_back(n_f);
    }
  }
  const u32 row = k_twist_quads + 1;
  for (u32 j = 0; j < k_twist_quads; ++j) {
    for (u32 i = 0; i < k_twist_quads; ++i) {
      const u32 a = j * row + i;  // (0,0); a + 1 (1,0); a + row (0,1); a + row + 1 (1,1)
      // Counter-clockwise seen from above (+y), the eye's side: the low triangle (0,0), (1,1),
      // (1,0) and the high one (0,0), (0,1), (1,1), as the strip's columns wind.
      for (const u32 v : {a, a + row + 1, a + 1, a, a + row, a + row + 1})
        t.indices.push_back(v);
    }
  }
  return t;
}
// The twist's state: every cell the film deep, its bed the surface at its centre.
void twist_state(std::vector<f32>& depths, std::vector<f32>& beds) {
  depths.assign(k_cells * k_cells, k_twist_film);
  beds.assign(k_cells * k_cells, 0.0f);
  for (u32 z = 0; z < k_cells; ++z) {
    for (u32 x = 0; x < k_cells; ++x)
      beds[z * k_cells + x] = static_cast<f32>(twist_surface(cell_centre(x), cell_centre(z)));
  }
}

// The ground wetted at saturation 1 under the strip's soil, under a whole film, its top taken off
// because the sheet draws it (W164, `wet_ground_untop`; water.md, "One count of the top").
ref::Dvec3 wetted_soil(const StripMaterials& m) {
  namespace wet = gfx::wet_reference;
  const ref::Dvec3 soil = ref::dvec3(m.table[0].albedo);
  return ref::Dvec3{wet::untop_of(wet::albedo(soil.x, 1.0, 0.5, 1.0), 1.0),
                    wet::untop_of(wet::albedo(soil.y, 1.0, 0.5, 1.0), 1.0),
                    wet::untop_of(wet::albedo(soil.z, 1.0, 0.5, 1.0), 1.0)};
}

// The ground the reach and the branches' strip lie on: a plane rising along x by `reach_rise()`,
// which with the eye overhead puts the sun's half vector at the plane's normal under a sun
// `k_reach_elevation` up (cos e / (1 + sin e)).
constexpr double k_reach_elevation = 60.0 * k_pi_d / 180.0;
double reach_rise() { return std::cos(k_reach_elevation) / (1.0 + std::sin(k_reach_elevation)); }

// The curved reach's state: the bed the plane at each centre, the depth 5 mm + c x² (c = 0.04 per
// metre), so the level is rise x + 0.005 + c x² and its slope along x rise + 2 c x. `along_z`
// lays the same reach along z instead (the bed rising and the water deepening along z, every
// column alike), which only the case with no device reads.
constexpr double k_curve = 0.04;
constexpr double k_least_m = 0.005;
void curved_state(std::vector<f32>& depths, std::vector<f32>& beds, bool along_z = false) {
  const double rise = reach_rise();
  depths.assign(k_cells * k_cells, 0.0f);
  beds.assign(k_cells * k_cells, 0.0f);
  for (u32 z = 0; z < k_cells; ++z) {
    for (u32 x = 0; x < k_cells; ++x) {
      const double c = cell_centre(along_z ? z : x);
      beds[z * k_cells + x] = static_cast<f32>(rise * c);
      depths[z * k_cells + x] = static_cast<f32>(k_least_m + k_curve * c * c);
    }
  }
}

// **The branches' strip** (R273, 2026-12-11): a curved bed, B(x) = rise x + 0.04 x², and a column
// of cells wet or dry the same in every row, so that along x every rule of
// `water_live_centre_slope` is met (centres at x = -4.75 + 0.5 i). Wet cells hold 0.2 m, so a wet
// level is B + 0.2, and a difference of two levels over the quadratic is its derivative B' at the
// midpoint of the two centres, exactly: a central difference is B' at the centre, a one-sided one
// B' half a cell off it. The curve is what lets the rules be told apart (on a plane every one of
// them gives the rise):
// - i 0 to 3 wet, 4 dry, 5 and 6 wet: centre 4 (x = -2.75) is a dry centre between two wet ones
//   and takes their central difference, B'(-2.75); with no slope there the pixel at that centre
//   would take centre 5's, B'(-2.0), 0.06 off. Centre 3 takes B'(-3.5) one-sided, 5 and 6 B'(-2.0);
// - 7 and 8 dry: a dry bar two cells wide, neither centre with a slope; the patch between them has
//   no wet corner and is dry ground (x in (-1.25, -0.75));
// - 9 wet between two dry: a wet centre alone, level; with 8 and 10 without a slope the field is 0
//   from centre 8 to centre 10 (x in (-0.75, 0.25)), a flat band where B' is near the rise;
// - 10 and 11 dry, a second bar (x in (0.25, 0.75)); 12 to 19 wet.
// A dry centre beside a wet one carries the wet level, which stands over its bed (by 0.07 to 0.37
// m on this bed) and is mirrored under it by the park (`water_live_carried`, W242), so the film
// is whole over most of a patch and thins to nothing in the fifth of it nearest a dry centre (the
// bed's sag under a patch's chord, at most 2.5 mm, moves that by a hundredth of the patch); the
// drawn case compares only where the film is whole. The slopes read the raw levels, never a
// carried one.
constexpr f32 k_branch_depth_m = 0.2f;
constexpr double k_branch_curve = 0.04;
double branch_bed(double x) { return reach_rise() * x + k_branch_curve * x * x; }
double branch_slope(double x) { return reach_rise() + 2.0 * k_branch_curve * x; }
bool branch_wet(u32 i) { return i <= 3 || i == 5 || i == 6 || i == 9 || i >= 12; }
void branch_state(std::vector<f32>& depths, std::vector<f32>& beds) {
  depths.assign(k_cells * k_cells, 0.0f);
  beds.assign(k_cells * k_cells, 0.0f);
  for (u32 z = 0; z < k_cells; ++z) {
    for (u32 x = 0; x < k_cells; ++x) {
      beds[z * k_cells + x] = static_cast<f32>(branch_bed(cell_centre(x)));
      depths[z * k_cells + x] = branch_wet(x) ? k_branch_depth_m : 0.0f;
    }
  }
}
// The strip's regions along x: centres 2 to 6, the flat band (8 to 10), the two dry bars.
bool branch_rising(double x) { return x >= -3.75 && x <= -1.75; }
bool branch_level(double x) { return x > -0.7 && x < 0.2; }
bool branch_bar(double x) { return (x > -1.2 && x < -0.8) || (x > 0.3 && x < 0.7); }
// Within a pixel of a line through centres where the patch turns from wet to dry ground: the
// waterlines, drawn and not compared.
bool branch_waterline(double x) {
  for (const double line : {-1.25, -0.75, 0.25, 0.75})
    if (std::abs(x - line) < 0.1) return true;
  return false;
}

}  // namespace

// **The slope by hand** (R273, 2026-12-11), with no device.
// - The curved reach, along x and again laid along z: a central difference of a quadratic is its
//   derivative at the centre, and the bilinear mean of a field linear along an axis is that field,
//   so wherever all four centres are interior (|x|, |z| up to 4.2 m) the slope along the reach is
//   rise + 2 c times the coordinate and across it 0, to the f32 rounding of the state (about 1e-7
//   of slope). This is held against the levels' own derivative on both axes, a formula apart from
//   the mirror's differences and weights, so the mirror and the shader cannot share a mistake there
//   (a wrong row, column or weight on either axis).
// - The branches' strip holds the rules' own outputs, which the mirror shares with the shader: at
//   the centres 2 to 6, the derivative B' where they are central and B' half a cell off where they
//   are one-sided; 0 over the wet centre alone's band; nothing across; no water over the bars. One
//   of them is held against the derivative itself: the dry centre between two wet ones, B'(-2.75)
//   at centre 4 and just right of it, which no slope there would miss by 0.06.
TEST_CASE("water reference: thin live water's slope is the levels' own derivative") {
  const gfx::WaterLiveGrid grid = strip_grid();
  const double rise = reach_rise();
  std::vector<f32> depths;
  std::vector<f32> beds;
  // A lattice of 121 rows by 647 columns over [-4.2, 4.2] on both axes.
  const auto at_row = [](int j) { return -4.2 + 0.07 * j; };
  const auto at_column = [](int i) { return -4.2 + 0.013 * i; };
  for (const bool along_z : {false, true}) {
    curved_state(depths, beds, along_z);
    double worst_along = 0.0;
    double worst_across = 0.0;
    u32 samples = 0;
    for (int j = 0; j <= 120; ++j) {
      for (int i = 0; i <= 646; ++i) {
        // Along the reach the lattice's columns, across it its rows.
        const double u = at_column(i);
        const double v = at_row(j);
        const double x = along_z ? v : u;
        const double z = along_z ? u : v;
        const wref::LiveSample a = wref::live_sample(grid, depths.data(), beds.data(), x, z);
        REQUIRE(a.wet);
        const double along = along_z ? a.slope_z : a.slope_x;
        const double across = along_z ? a.slope_x : a.slope_z;
        worst_along = std::max(worst_along, std::abs(along - (rise + 2.0 * k_curve * u)));
        worst_across = std::max(worst_across, std::abs(across));
        ++samples;
      }
    }
    MESSAGE("the curved reach along " << (along_z ? "z" : "x") << ": " << samples
                                      << " samples, the slope along it off rise + 2 c u by "
                                      << worst_along << " at most, across it off 0 by "
                                      << worst_across);
    CHECK(worst_along < 1.0e-5);
    CHECK(worst_across < 1.0e-5);
  }

  branch_state(depths, beds);
  // The centres 2 to 6 and just right of the dry one, each with the slope the levels give there.
  struct Expect {
    double x;
    double slope;
  };
  const Expect at_centres[6] = {
      {-3.75, branch_slope(-3.75)},           // 2: central
      {-3.25, branch_slope(-3.5)},            // 3: one-sided, towards 2
      {-2.75, branch_slope(-2.75)},           // 4: dry between two wet, central
      {-2.75 + 1.0e-6, branch_slope(-2.75)},  // just right of 4: its slope, 1.2e-7 of 5's in it
      {-2.25, branch_slope(-2.0)},            // 5: one-sided, towards 6
      {-1.75, branch_slope(-2.0)},            // 6: one-sided, towards 5
  };
  double worst_centre = 0.0;
  double worst_dry = 0.0;
  double worst_level = 0.0;
  double worst_across = 0.0;
  u32 centres = 0;
  u32 level = 0;
  u32 bar = 0;
  u32 bar_dry = 0;
  for (int j = 0; j <= 120; ++j) {
    const double z = at_row(j);
    for (const Expect& e : at_centres) {
      const wref::LiveSample a = wref::live_sample(grid, depths.data(), beds.data(), e.x, z);
      REQUIRE(a.wet);
      const double off = std::abs(a.slope_x - e.slope);
      worst_centre = std::max(worst_centre, off);
      if (e.x > -2.76 && e.x < -2.74) worst_dry = std::max(worst_dry, off);
      worst_across = std::max(worst_across, std::abs(a.slope_z));
      ++centres;
    }
    for (int i = 0; i <= 646; ++i) {
      const double x = at_column(i);
      const wref::LiveSample a = wref::live_sample(grid, depths.data(), beds.data(), x, z);
      if (branch_bar(x)) {
        ++bar;
        if (!a.wet) ++bar_dry;
        continue;
      }
      if (!branch_level(x)) continue;
      REQUIRE(a.wet);
      worst_across = std::max(worst_across, std::abs(a.slope_z));
      worst_level = std::max(worst_level, std::abs(a.slope_x));
      ++level;
    }
  }
  MESSAGE("the branches' strip: the centres off their slopes by "
          << worst_centre << " over " << centres
          << " samples (the dry centre between two wet off B' by " << worst_dry
          << "), the level band off 0 by " << worst_level << " over " << level << ", " << bar_dry
          << " of " << bar << " samples over the bars dry");
  CHECK(centres == 726);
  CHECK(level > 5000);
  CHECK(bar > 5000);
  CHECK(worst_dry < 1.0e-5);
  CHECK(worst_centre < 1.0e-5);
  CHECK(worst_level < 1.0e-5);
  CHECK(worst_across < 1.0e-5);
  CHECK(bar_dry == bar);
}

// **A concave bank** (R273, 2026-12-10). The ground is a bowl's side along x, y = 0.02 x² (a strip
// of 64 columns, each 0.156 m), under a live grid of 0.5 m cells whose bed is the bowl at each
// centre and whose water stands at one level, 0.0392 m, the bowl's height at x = ±1.4 m: the cells
// centred at |x| ≤ 1.25 m are wet, those at 1.75 m and past dry. Between a wet centre (1.25) and a
// dry one (1.75) the drawn ground lies under the chord of the two beds, which is where the bank's
// bed taken into the water's surface drew a sheet up to the dry centre: 3.4 mm of film at x = 1.6 m
// by that chord, a straight grid line at its end (the hollow's grey patch and bright line, both the
// ground's own pixels by the ids capture of 2026-12-10). With the surface from the wet cells only,
// the dry centre carries the wet level and the depth is the level over the drawn ground:
// - past the waterline by more than a pixel (|x| ≥ 1.5 m) every pixel is the bytes the frame
//   draws with no grid named (a count of zero film pixels there);
// - inside it by more than a pixel (|x| ≤ 1.3 m) every pixel is wet, darker than dry ground;
// - where the film is whole (|x| ≤ 1.3 m: 2.4 mm or more over the drawn ground) the pixel is the
//   body's sheet over the ground wetted to saturation 1, its normal the level's, within 2 of 255 of
//   the reference.
// A pixel is 0.082 m of ground at this view, so the bands are a pixel and more either side of the
// analytic contour.
TEST_CASE("material resolve: thin live water ends where its level meets a concave bank") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  constexpr double k_bowl = 0.02;
  constexpr double k_elevation = 16.7 * k_pi_d / 180.0;
  constexpr double k_sun = 3.0;
  const Strip strip = make_strip([](double x) { return static_cast<f32>(k_bowl * x * x); },
                                 [](double x) { return 2.0 * k_bowl * x; });
  gfx::WaterShading still;
  still.shallow = Vec3{0.30f, 0.55f, 0.50f};
  still.deep = Vec3{0.02f, 0.06f, 0.08f};
  still.roughness = 0.06f;
  still.depth_fade_m = 1.0f;
  const StripMaterials materials = strip_materials(still);

  // The bed the bowl at each centre, the water at one level wherever the bed is under it.
  constexpr double k_waterline = 1.4;
  const f32 level = static_cast<f32>(k_bowl * k_waterline * k_waterline);
  const gfx::WaterLiveGrid grid = strip_grid();
  std::vector<f32> depths(k_cells * k_cells);
  std::vector<f32> beds(k_cells * k_cells);
  for (u32 z = 0; z < k_cells; ++z) {
    for (u32 x = 0; x < k_cells; ++x) {
      const double xc = cell_centre(x);
      const f32 bed = static_cast<f32>(k_bowl * xc * xc);
      beds[z * k_cells + x] = bed;
      depths[z * k_cells + x] = bed < level ? level - bed : 0.0f;
    }
  }
  const ref::Dvec3 sun_ref{-std::cos(k_elevation), std::sin(k_elevation), 0.0};
  std::vector<u8> drawn;
  std::vector<u8> taken_out;
  std::string path;
  draw_strip(device, strip, materials, grid, depths, beds, sun_ref, k_sun, drawn, taken_out, path);

  // The reference, a pixel at a time: the state where the view ray meets the strip, as the shader
  // reads it, and where the film is whole the sheet over the ground wetted at saturation 1.
  wref::Params w = wref::params_of(materials.table[1]);
  w.roughness = wref::roughness_with(w.roughness, 0.0);
  const wref::Optics o = wref::optics_of(materials.table[2]);
  const ref::Dvec3 wetted = wetted_soil(materials);
  const ref::Dvec3 eye_d = ref::dvec3(k_eye);
  int worst = 0;
  u32 sheeted = 0;
  u32 wet_inside = 0;
  u32 inside = 0;
  u32 past = 0;
  u32 past_same = 0;
  for (u32 y = 0; y < k_frame; ++y) {
    for (u32 x = 0; x < k_frame; ++x) {
      const ref::Dvec3 p = strip.point(x, y);
      if (std::abs(p.x) > 4.5 || std::abs(p.z) > 4.5) continue;
      const u64 at = (u64{y} * k_frame + x) * 4;
      const double side = std::abs(p.x);
      if (side >= k_waterline + 0.1) {  // past the waterline by more than a pixel
        ++past;
        if (std::memcmp(&drawn[at], &taken_out[at], 3) == 0) ++past_same;
        continue;
      }
      if (side > k_waterline - 0.1) continue;  // the waterline's own pixels: drawn, not compared
      ++inside;
      if (int{taken_out[at + 1]} > int{drawn[at + 1]} + 4) ++wet_inside;
      const wref::LiveSample a = wref::live_sample(grid, depths.data(), beds.data(), p.x, p.z);
      REQUIRE(a.inside);
      const double depth = wref::live_depth(a, p.y);
      if (wref::live_film(depth) < 1.0) continue;
      REQUIRE(wref::live_saturation(depth) == 1.0);
      const ref::Dvec3 n_sheet = ref::normalize(ref::Dvec3{-a.slope_x, 1.0, -a.slope_z});
      const ref::Dvec3 v = ref::normalize(eye_d - p);
      const ref::Dvec3 linear =
          wref::sheet_over_ground(w, o, v, n_sheet, strip.normal(p.x), wetted, sun_ref,
                                  ref::splat(k_sun), 1.0, ref::splat(0.0), ref::splat(0.0));
      const u8 expect[3] = {ref::display(linear.x), ref::display(linear.y), ref::display(linear.z)};
      for (u32 c = 0; c < 3; ++c)
        worst = std::max(worst, std::abs(int{drawn[at + c]} - int{expect[c]}));
      ++sheeted;
    }
  }
  MESSAGE("a concave bank: " << past_same << " of " << past
                             << " pixels past the waterline the bytes with no grid named, "
                             << wet_inside << " of " << inside
                             << " inside it darker than dry; the sheet worst " << worst
                             << " of 255 against the reference over " << sheeted << " pixels ("
                             << path << " path)");
  CHECK(past > 4000);
  CHECK(past_same == past);
  CHECK(inside > 2000);
  CHECK(wet_inside == inside);
  CHECK(sheeted > 1500);
  CHECK(worst <= 2);
  device.destroy();
}

// **A curved reach draws no facet on the lines through its centres** (R273, 2026-12-11). The
// ground is a plane rising along x, y = s x, and the water over it deepens away from x = 0, its
// depth at each centre 5 mm + c x² (c = 0.04 per metre, `curved_state`), so the level's slope
// s + 2 c x curves through the water's lobe (roughness 0.4) across the whole reach, s = cos e /
// (1 + sin e) putting the sun's half vector with the eye overhead at x = 0 under a sun e = 60° up;
// the film is whole everywhere. **The mechanics' bound**: between two neighbouring pixels the
// surface's slope moves by its curvature 2c times the pixel's 0.082 m (0.0066). The bilinear
// patch's own derivative, which the sheet drew by until this date, is the difference of the patch's
// two centres: constant from one centre to the next and stepping by 2c times the cell's 0.5 m
// (0.04) **on each line through the centres**, where the patch moves to the next pair of cells
// (`i0 = floor(f - 0.5)` in `water_live_sample`); on the state's own cell edges, midway between
// two centres, it draws no step at all. So the steps are watched where the old field had them,
// on pairs of pixels either side of a line through the centres:
// - every pixel is the sheet over the ground wetted to saturation 1 within 2 of 255 of the
//   reference, whose slope is the cell centres' own slopes interpolated (`water_ref::live_sample`);
// - at every pair of neighbouring pixels either side of a line through the centres the drawn step
//   is no more than the reference's own step there, the surface's curvature over a pixel, plus 2;
// - and, resting on no reference, no more than the largest step the picture draws between two
//   pixels within one patch, plus 2: a field that steps on those lines draws them at once.
TEST_CASE("material resolve: thin live water's slope is continuous across its cells") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  constexpr double k_sun = 3.0;
  const double rise = reach_rise();
  const Strip strip = make_strip([rise](double x) { return static_cast<f32>(rise * x); },
                                 [rise](double) { return rise; });
  gfx::WaterShading still;
  still.shallow = Vec3{0.30f, 0.55f, 0.50f};
  still.deep = Vec3{0.02f, 0.06f, 0.08f};
  still.roughness = 0.4f;
  still.depth_fade_m = 1.0f;
  const StripMaterials materials = strip_materials(still);
  const gfx::WaterLiveGrid grid = strip_grid();
  std::vector<f32> depths;
  std::vector<f32> beds;
  curved_state(depths, beds);
  const ref::Dvec3 sun_ref{-std::cos(k_reach_elevation), std::sin(k_reach_elevation), 0.0};
  std::vector<u8> drawn;
  std::vector<u8> taken_out;
  std::string path;
  draw_strip(device, strip, materials, grid, depths, beds, sun_ref, k_sun, drawn, taken_out, path);

  wref::Params w = wref::params_of(materials.table[1]);
  w.roughness = wref::roughness_with(w.roughness, 0.0);
  const wref::Optics o = wref::optics_of(materials.table[2]);
  const ref::Dvec3 wetted = wetted_soil(materials);
  const ref::Dvec3 eye_d = ref::dvec3(k_eye);
  // The reference's bytes and the patch each pixel's ground point is drawn from along x, the
  // stencil's low cell `floor(f - 0.5)` (-1 off the reach).
  std::vector<u8> expect(u64{k_frame} * k_frame * 4, 0);
  std::vector<int> cell(u64{k_frame} * k_frame, -1);
  int worst = 0;
  u32 sheeted = 0;
  for (u32 y = 0; y < k_frame; ++y) {
    for (u32 x = 0; x < k_frame; ++x) {
      const ref::Dvec3 p = strip.point(x, y);
      if (std::abs(p.x) > 4.4 || std::abs(p.z) > 4.4) continue;
      const u64 at = (u64{y} * k_frame + x) * 4;
      const wref::LiveSample a = wref::live_sample(grid, depths.data(), beds.data(), p.x, p.z);
      REQUIRE(a.inside);
      const double depth = wref::live_depth(a, p.y);
      REQUIRE(wref::live_film(depth) == 1.0);
      const ref::Dvec3 n_sheet = ref::normalize(ref::Dvec3{-a.slope_x, 1.0, -a.slope_z});
      const ref::Dvec3 v = ref::normalize(eye_d - p);
      const ref::Dvec3 linear =
          wref::sheet_over_ground(w, o, v, n_sheet, strip.normal(p.x), wetted, sun_ref,
                                  ref::splat(k_sun), 1.0, ref::splat(0.0), ref::splat(0.0));
      expect[at] = ref::display(linear.x);
      expect[at + 1] = ref::display(linear.y);
      expect[at + 2] = ref::display(linear.z);
      for (u32 c = 0; c < 3; ++c)
        worst = std::max(worst, std::abs(int{drawn[at + c]} - int{expect[at + c]}));
      cell[u64{y} * k_frame + x] =
          static_cast<int>(std::floor((p.x + 5.0) / static_cast<double>(k_cell) - 0.5));
      ++sheeted;
    }
  }
  // Every pair of neighbouring pixels along a row: across a line through the centres where their
  // patches differ, inside one patch where they do not.
  u32 lines = 0;
  u32 within = 0;
  int drawn_step_max = 0;
  int expect_step_max = 0;
  int inside_step_max = 0;
  for (u32 y = 0; y < k_frame; ++y) {
    for (u32 x = 0; x + 1 < k_frame; ++x) {
      const int left = cell[u64{y} * k_frame + x];
      const int right = cell[u64{y} * k_frame + x + 1];
      if (left < 0 || right < 0) continue;
      const u64 a = (u64{y} * k_frame + x) * 4;
      int drawn_step = 0;
      int expect_step = 0;
      for (u32 c = 0; c < 3; ++c) {
        drawn_step = std::max(drawn_step, std::abs(int{drawn[a + 4 + c]} - int{drawn[a + c]}));
        expect_step = std::max(expect_step, std::abs(int{expect[a + 4 + c]} - int{expect[a + c]}));
      }
      if (left == right) {
        inside_step_max = std::max(inside_step_max, drawn_step);
        continue;
      }
      ++lines;
      if (drawn_step <= expect_step + 2) ++within;
      drawn_step_max = std::max(drawn_step_max, drawn_step);
      expect_step_max = std::max(expect_step_max, expect_step);
    }
  }
  MESSAGE("a curved reach: the sheet worst "
          << worst << " of 255 against the reference over " << sheeted << " pixels; " << within
          << " of " << lines
          << " steps across a line through the centres within the reference's own plus 2 (the "
             "largest drawn "
          << drawn_step_max << ", the reference's " << expect_step_max
          << "; the largest inside a patch " << inside_step_max << ") (" << path << " path)");
  CHECK(sheeted > 8000);
  CHECK(worst <= 2);
  CHECK(lines > 1000);
  CHECK(within == lines);
  CHECK(drawn_step_max <= inside_step_max + 2);
  device.destroy();
}

// **Every rule of the centres' slope, drawn** (R273, 2026-12-11): the branches' strip
// (`branch_state`, its curved bed drawn as the ground) under the curved reach's sun and water,
// against the reference, so the shader's rules no other case reaches are held to the mirror's: a
// dry centre between two wet ones (whose slope the case above holds to the bed's own derivative),
// a wet centre alone (its band drawn level where the bed rises, which is the field the rules make,
// not a fault), a dry bar two cells wide. On the curved bed the rules give different slopes, so a
// rule taken wrongly moves the sun's glint on its flank by 0.06 of slope or more, several codes.
// - every pixel whose film is whole, off the waterlines, is the sheet over the ground wetted to
//   saturation 1 within 2 of 255 of the reference, and the counts show each region drawn: centres
//   2 to 6 round the dry centre between two wet ones, the level band round the wet centre alone;
// - every pixel over a dry bar, off its waterlines, is the bytes the frame draws with no grid
//   named.
TEST_CASE("material resolve: thin live water's slope keeps its rules at dry centres") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  constexpr double k_sun = 3.0;
  const Strip strip = make_strip([](double x) { return static_cast<f32>(branch_bed(x)); },
                                 [](double x) { return branch_slope(x); });
  gfx::WaterShading still;
  still.shallow = Vec3{0.30f, 0.55f, 0.50f};
  still.deep = Vec3{0.02f, 0.06f, 0.08f};
  still.roughness = 0.4f;
  still.depth_fade_m = 1.0f;
  const StripMaterials materials = strip_materials(still);
  const gfx::WaterLiveGrid grid = strip_grid();
  std::vector<f32> depths;
  std::vector<f32> beds;
  branch_state(depths, beds);
  const ref::Dvec3 sun_ref{-std::cos(k_reach_elevation), std::sin(k_reach_elevation), 0.0};
  std::vector<u8> drawn;
  std::vector<u8> taken_out;
  std::string path;
  draw_strip(device, strip, materials, grid, depths, beds, sun_ref, k_sun, drawn, taken_out, path);

  wref::Params w = wref::params_of(materials.table[1]);
  w.roughness = wref::roughness_with(w.roughness, 0.0);
  const wref::Optics o = wref::optics_of(materials.table[2]);
  const ref::Dvec3 wetted = wetted_soil(materials);
  const ref::Dvec3 eye_d = ref::dvec3(k_eye);
  int worst = 0;
  u32 sheeted = 0;
  u32 rising = 0;
  u32 level = 0;
  u32 bar = 0;
  u32 bar_same = 0;
  for (u32 y = 0; y < k_frame; ++y) {
    for (u32 x = 0; x < k_frame; ++x) {
      const ref::Dvec3 p = strip.point(x, y);
      if (std::abs(p.x) > 4.4 || std::abs(p.z) > 4.4 || branch_waterline(p.x)) continue;
      const u64 at = (u64{y} * k_frame + x) * 4;
      if (branch_bar(p.x)) {
        ++bar;
        if (std::memcmp(&drawn[at], &taken_out[at], 3) == 0) ++bar_same;
        continue;
      }
      const wref::LiveSample a = wref::live_sample(grid, depths.data(), beds.data(), p.x, p.z);
      REQUIRE(a.inside);
      if (!a.wet) continue;
      const double depth = wref::live_depth(a, p.y);
      if (wref::live_film(depth) < 1.0) continue;
      REQUIRE(wref::live_saturation(depth) == 1.0);
      const ref::Dvec3 n_sheet = ref::normalize(ref::Dvec3{-a.slope_x, 1.0, -a.slope_z});
      const ref::Dvec3 v = ref::normalize(eye_d - p);
      const ref::Dvec3 linear =
          wref::sheet_over_ground(w, o, v, n_sheet, strip.normal(p.x), wetted, sun_ref,
                                  ref::splat(k_sun), 1.0, ref::splat(0.0), ref::splat(0.0));
      const u8 expect[3] = {ref::display(linear.x), ref::display(linear.y), ref::display(linear.z)};
      for (u32 c = 0; c < 3; ++c)
        worst = std::max(worst, std::abs(int{drawn[at + c]} - int{expect[c]}));
      ++sheeted;
      if (branch_rising(p.x)) ++rising;
      if (branch_level(p.x)) ++level;
    }
  }
  MESSAGE("the branches' strip: the sheet worst "
          << worst << " of 255 against the reference over " << sheeted << " pixels (" << rising
          << " over centres 2 to 6 round the dry centre between two wet, " << level
          << " in the level band round the wet centre alone); " << bar_same << " of " << bar
          << " pixels over the dry bars the bytes with no grid named (" << path << " path)");
  CHECK(sheeted > 4000);
  CHECK(worst <= 2);
  CHECK(rising > 1500);
  CHECK(level > 500);
  CHECK(bar > 400);
  CHECK(bar_same == bar);
  device.destroy();
}

// The lobe case's strip: a uniform 5 mm film on the reach's plane rising towards a sun 60° up.
constexpr double k_lobe_sun = 3.0;
constexpr f32 k_lobe_film = 0.005f;

struct LobeParting {
  u32 sheeted = 0;
  u32 parted = 0;  // pixels where the references with and without the flow's lobe part by over 2
  u32 off_judged = 0;  // and where it parts so from the lobe R273's policy gives (W365)
};

// Over the lobe case's strip at Manning's n `n`, both references on the processor: the sheet with
// the flow's variance joined to its lobe and the sheet as a mirror, counted where they part by more
// than 2 of 255, the bound a drawn picture is held to against either. `film`, `sun` and `flume` are
// the flume case's (W365): its depth, its sun and the policy the lobe is taken by.
LobeParting lobe_parting(f32 n, f32 film = k_lobe_film, double sun = k_lobe_sun,
                         bool flume = false) {
  const double rise = reach_rise();
  const Strip strip = make_strip([rise](double x) { return static_cast<f32>(rise * x); },
                                 [rise](double) { return rise; });
  gfx::WaterShading still;
  still.shallow = Vec3{0.30f, 0.55f, 0.50f};
  still.deep = Vec3{0.02f, 0.06f, 0.08f};
  still.roughness = 0.06f;
  still.depth_fade_m = 1.0f;
  const StripMaterials materials = strip_materials(still);
  const std::vector<f32> depths(k_cells * k_cells, film);
  std::vector<f32> beds(k_cells * k_cells, 0.0f);
  for (u32 z = 0; z < k_cells; ++z) {
    for (u32 x = 0; x < k_cells; ++x)
      beds[z * k_cells + x] = static_cast<f32>(rise * cell_centre(x));
  }
  const ref::Dvec3 sun_ref{-std::cos(k_reach_elevation), std::sin(k_reach_elevation), 0.0};
  const wref::Params body = wref::params_of(materials.table[1]);
  const wref::Optics o = wref::optics_of(materials.table[2]);
  const ref::Dvec3 wetted = wetted_soil(materials);
  const ref::Dvec3 eye_d = ref::dvec3(k_eye);
  gfx::WaterLiveGrid grid = strip_grid();
  grid.manning_n = n;
  LobeParting out;
  for (u32 y = 0; y < k_frame; ++y) {
    for (u32 x = 0; x < k_frame; ++x) {
      const ref::Dvec3 p = strip.point(x, y);
      if (std::abs(p.x) > 4.2 || std::abs(p.z) > 4.2) continue;
      const wref::LiveSample a = wref::live_sample(grid, depths.data(), beds.data(), p.x, p.z);
      if (!a.inside) continue;
      const ref::Dvec3 n_sheet = ref::normalize(ref::Dvec3{-a.slope_x, 1.0, -a.slope_z});
      const ref::Dvec3 v = ref::normalize(eye_d - p);
      // The sheet with the slope variance `dropped` joined to its lobe.
      const auto sheet = [&](double dropped) {
        wref::Params w = body;
        w.roughness = wref::roughness_with(w.roughness, dropped);
        return wref::sheet_over_ground(w, o, v, n_sheet, strip.normal(p.x), wetted, sun_ref,
                                       ref::splat(sun), 1.0, ref::splat(0.0), ref::splat(0.0));
      };
      const auto apart = [](const ref::Dvec3& a_lit, const ref::Dvec3& b_lit) {
        return std::max({std::abs(int{ref::display(a_lit.x)} - int{ref::display(b_lit.x)}),
                         std::abs(int{ref::display(a_lit.y)} - int{ref::display(b_lit.y)}),
                         std::abs(int{ref::display(a_lit.z)} - int{ref::display(b_lit.z)})});
      };
      const ref::Dvec3 lobe = sheet(wref::live_dropped(grid, a.depth, a.slope_x, a.slope_z, flume));
      if (apart(lobe, sheet(0.0)) > 2) ++out.parted;
      if (apart(lobe, sheet(wref::live_dropped(grid, a.depth, a.slope_x, a.slope_z))) > 2)
        ++out.off_judged;
      ++out.sheeted;
    }
  }
  return out;
}

// **The lobe case's slow film is chosen by the references, not by hand** (R273, 2026-12-17). Its
// two earlier films, n 0.1 (Froude 0.68) and n 0.055 (Froude 1.24), were guesses whose lobe parted
// from the mirror's on none of the strip's pixels, so the device case could not tell them from a
// mirror. Swept from 0.055 to 0.04 the references part on none at 0.055 and on every pixel from
// 0.052; the case takes 0.05, one step of the sweep clear of that edge, and this case holds it
// there with no device, so a change of the law that moves the edge past it shows here first.
constexpr f32 k_lobe_slow_n = 0.05f;

TEST_CASE("water reference: the lobe case's slow film parts from the mirror") {
  for (const f32 n : {0.055f, 0.052f, 0.05f, 0.048f, 0.046f, 0.044f, 0.042f, 0.04f}) {
    const LobeParting at = lobe_parting(n);
    MESSAGE("n " << n << ": " << at.parted << " of " << at.sheeted << " pixels part by over 2");
  }
  for (const f32 n : {k_lobe_slow_n, 0.04f}) {
    const LobeParting at = lobe_parting(n);
    CHECK(at.sheeted > 8000);
    CHECK(u64{at.parted} * 4 > u64{at.sheeted} * 3);
  }
}

// **The flume case's streams are held by the references too** (W365, 2026-12-22): 10 cm of water on
// the same plane, at n 0.24, which no bed has and which brings this steep plane inside the flume's
// range (surface Froude number 0.55), and at n 0.08, past the critical flow (1.41 by the mean). The
// sun is a tenth of the film's, since the law's narrower lobe under the film's sun is past white,
// where a picture cannot tell it from a mirror. In the flume's range the law's lobe parts from
// R273's as well, so the device case would see a switch that did nothing.
constexpr f32 k_flume_depth = 0.10f;
constexpr double k_flume_sun = 0.3;
constexpr f32 k_flume_tranquil_n = 0.24f;
constexpr f32 k_flume_rapid_n = 0.08f;

TEST_CASE("water reference: the flume case's streams part from the mirror and the judged lobe") {
  for (const f32 n : {k_flume_tranquil_n, k_flume_rapid_n}) {
    const LobeParting at = lobe_parting(n, k_flume_depth, k_flume_sun, true);
    MESSAGE("n " << n << ": of " << at.sheeted << " pixels " << at.parted
                 << " part from the mirror, " << at.off_judged << " from the judged lobe");
    CHECK(at.sheeted > 8000);
    CHECK(u64{at.parted} * 4 > u64{at.sheeted} * 3);
    if (n == k_flume_tranquil_n) CHECK(u64{at.off_judged} * 4 > u64{at.sheeted} * 3);
  }
}

// **The law from a flume's runs, by hand** (W365, 2026-12-22; water.slang, `water_live_flume_rms`;
// water-shading.md, "The lobe by a flume's runs"), with no device. `mean_at` gives the depth's mean
// speed at a surface Froude number, so the case states the source's quantity and the law makes its
// own:
// - 0 at rest and on a dry sample;
// - 0.048 at surface Froude numbers 0.41, 0.55 and 0.68, 10 cm deep, inside the source's range, and
//   at the depth and the surface speed of each of its twelve runs with waves (Table II), so neither
//   ramp nor the film's mix reaches one; the fourth, 0.30 m/s, stands on a ramp's end;
// - 0.007 at its slowest run's surface speed, 0.19 m/s over 42.2 mm, and on a deep slow river that
//   value's square law held from 0.23 m/s;
// - the engine's own past the range: 0.048 still at the mean's Froude number 1, 0.25 at 2 and held;
// - R273's policy to the bit at 2 cm and under, half of each at 3 cm;
// - continuous: a step of 0.01 in the surface's Froude number moves it by 0.008 at most, a step of
//   1 mm/s by 0.0015, a millimetre of depth by 0.003, where a cut at 0.23 m/s or at 0.41 would be
//   0.038; and it never falls as the flow quickens;
// - the variance the lobe takes is its square, by Manning's speed, and nothing on a level surface
//   or with no n; the policy left at its default is R273's.
TEST_CASE("water: live water's lobe by a flume's runs, by hand") {
  const auto mean_at = [](double surface_froude, double depth) {
    return surface_froude * std::sqrt(9.81 * depth) * 6.0 / 7.0;
  };
  CHECK(wref::live_flume_rms(0.0, 0.1) == 0.0);
  CHECK(wref::live_flume_rms(-1.0, 0.1) == 0.0);
  CHECK(wref::live_flume_rms(1.0, 0.0) == 0.0);
  for (const double froude : {0.41, 0.55, 0.68})
    CHECK(wref::live_flume_rms(mean_at(froude, 0.1), 0.1) == doctest::Approx(0.048).epsilon(1e-9));
  struct Run {
    double depth_mm;
    double surface_speed;
  };
  constexpr Run k_runs[] = {{72.9, 0.35}, {101.0, 0.41}, {42.2, 0.30}, {101.3, 0.49},
                            {43.0, 0.34}, {73.1, 0.46},  {40.5, 0.36}, {43.4, 0.40},
                            {99.0, 0.60}, {72.4, 0.54},  {43.1, 0.43}, {73.2, 0.58}};
  for (const Run& run : k_runs) {
    CAPTURE(run.depth_mm);
    CHECK(wref::live_flume_rms(run.surface_speed * 6.0 / 7.0, 0.001 * run.depth_mm) ==
          doctest::Approx(0.048).epsilon(1e-9));
  }
  CHECK(wref::live_flume_rms(0.19 * 6.0 / 7.0, 0.0422) == doctest::Approx(0.007).epsilon(1e-9));
  CHECK(wref::live_flume_rms(0.5, 3.0) ==
        doctest::Approx(0.007 * (0.23 * 0.23) / (0.19 * 0.19)).epsilon(1e-9));
  const double critical = std::sqrt(9.81 * 0.1);  // the mean speed at Froude 1, 10 cm deep
  CHECK(wref::live_flume_rms(critical, 0.1) == doctest::Approx(0.048).epsilon(1e-9));
  CHECK(wref::live_flume_rms(1.5 * critical, 0.1) == doctest::Approx(0.149).epsilon(1e-9));
  CHECK(wref::live_flume_rms(2.0 * critical, 0.1) == doctest::Approx(0.25).epsilon(1e-9));
  CHECK(wref::live_flume_rms(7.0 * critical, 0.1) == doctest::Approx(0.25).epsilon(1e-9));
  for (const double depth : {0.001, 0.005, 0.02}) {
    for (u32 i = 1; i <= 40; ++i) {
      const double speed = 0.05 * i;
      CHECK(wref::live_flume_rms(speed, depth) ==
            wref::live_slope_rms(speed / std::sqrt(9.81 * depth)));
    }
  }
  const double half = 0.4;  // m/s: the standing waves whole at 3 cm, the flow under critical
  CHECK(wref::live_flume_rms(half, 0.03) ==
        doctest::Approx(0.5 * (0.048 + wref::live_slope_rms(half / std::sqrt(9.81 * 0.03))))
            .epsilon(1e-9));

  double by_froude = 0.0;
  double by_speed = 0.0;
  double fell = 0.0;
  for (const double depth : {0.01, 0.025, 0.03, 0.04, 0.054, 0.1, 1.0, 3.0}) {
    double last = 0.0;
    for (u32 i = 1; i <= 400; ++i) {
      const double rms = wref::live_flume_rms(mean_at(0.01 * i, depth), depth);
      by_froude = std::max(by_froude, std::abs(rms - last));
      fell = std::max(fell, last - rms);
      last = rms;
    }
    last = 0.0;
    for (u32 i = 1; i <= 3000; ++i) {
      const double rms = wref::live_flume_rms(0.001 * i, depth);
      by_speed = std::max(by_speed, std::abs(rms - last));
      fell = std::max(fell, last - rms);
      last = rms;
    }
  }
  double by_depth = 0.0;
  for (const double speed : {0.1, 0.2, 0.3}) {
    double last = wref::live_flume_rms(speed, 0.01);
    for (u32 i = 11; i <= 200; ++i) {
      const double rms = wref::live_flume_rms(speed, 0.001 * i);
      by_depth = std::max(by_depth, std::abs(rms - last));
      last = rms;
    }
  }
  MESSAGE("the largest step: " << by_froude << " by 0.01 of Froude number, " << by_speed
                               << " by 1 mm/s, " << by_depth << " by 1 mm of depth");
  CHECK(by_froude < 0.008);
  CHECK(by_speed < 0.0015);
  CHECK(by_depth < 0.003);
  CHECK(fell < 1.0e-12);

  gfx::WaterLiveGrid g = strip_grid();
  CHECK(wref::live_dropped(g, 0.1, 0.003, 0.0, true) == 0.0);
  // The stream the row's pictures are owed on: 10 cm on a slope of 0.003 at n 0.025, 0.472 m/s in
  // the mean, a surface Froude number of 0.556.
  g.manning_n = 0.025f;
  CHECK(wref::live_dropped(g, 0.1, 0.0, 0.0, true) == 0.0);
  CHECK(wref::live_dropped(g, 0.0, 0.003, 0.0, true) == 0.0);
  CHECK(wref::live_dropped(g, 0.1, 0.003, 0.0, true) ==
        doctest::Approx(0.048 * 0.048).epsilon(1e-9));
  CHECK(wref::live_dropped(g, 0.1, 0.0, 0.003, true) ==
        doctest::Approx(0.048 * 0.048).epsilon(1e-9));
  const double judged = wref::live_slope_rms(std::sqrt(0.003) * std::pow(0.1, 1.0 / 6.0) /
                                             (static_cast<double>(g.manning_n) * std::sqrt(9.81)));
  CHECK(judged < 0.008);
  CHECK(wref::live_dropped(g, 0.1, 0.003, 0.0) == doctest::Approx(judged * judged).epsilon(1e-9));
}

// **The lobe by the flow, by hand** (R273, 2026-12-16; water.slang, `water_live_slope_rms` and
// `water_live_dropped`; the policy a judgement call until W365), with no device:
// - the rms slope is nothing at rest, the calm sheet's 0.015 at Froude 1, linear under it, the
//   broken front's 0.25 at Froude 2 and held past it, and never falls as the flow quickens;
// - the variance is nothing with no Manning's n, on a dry sample and on a level surface;
// - and on a uniform film, 5 mm on a slope of 0.268, the Froude number is the slope's square root
//   times the depth's sixth root over n sqrt(g), a formula apart from the mirror's (Manning's speed
//   over sqrt(g h)): 0.0683 / n, so n 0.1 is subcritical (0.68) and n 0.04, the hollow's, is not
//   (1.71).
// - the film's knee moves to the ground's relief where one is carried and stays at 2 mm under it,
//   and the layer's packer writes the relief into the entry's specular word only when one is given.
TEST_CASE("water: thin live water's lobe by its flow, and its film by the ground's relief") {
  CHECK(wref::live_slope_rms(0.0) == 0.0);
  CHECK(wref::live_slope_rms(-1.0) == 0.0);
  CHECK(wref::live_slope_rms(0.5) == doctest::Approx(0.0075).epsilon(1e-12));
  CHECK(wref::live_slope_rms(1.0) == doctest::Approx(0.015).epsilon(1e-12));
  CHECK(wref::live_slope_rms(1.5) == doctest::Approx(0.1325).epsilon(1e-12));
  CHECK(wref::live_slope_rms(2.0) == doctest::Approx(0.25).epsilon(1e-12));
  CHECK(wref::live_slope_rms(7.0) == doctest::Approx(0.25).epsilon(1e-12));
  double last = 0.0;
  for (u32 i = 0; i <= 400; ++i) {
    const double rms = wref::live_slope_rms(0.01 * i);
    CHECK(rms >= last);
    last = rms;
  }
  gfx::WaterLiveGrid g = strip_grid();
  CHECK(wref::live_dropped(g, 0.005, 0.268, 0.0) == 0.0);
  for (const f32 n : {0.1f, 0.04f}) {
    g.manning_n = n;
    CHECK(wref::live_dropped(g, 0.0, 0.268, 0.0) == 0.0);
    CHECK(wref::live_dropped(g, 0.005, 0.0, 0.0) == 0.0);
    const double froude =
        std::sqrt(0.268) * std::pow(0.005, 1.0 / 6.0) / (static_cast<double>(n) * std::sqrt(9.81));
    const double sigma = wref::live_slope_rms(froude);
    CHECK(wref::live_dropped(g, 0.005, 0.268, 0.0) == doctest::Approx(sigma * sigma).epsilon(1e-9));
    CHECK(wref::live_dropped(g, 0.005, 0.0, 0.268) == doctest::Approx(sigma * sigma).epsilon(1e-9));
  }
  g.manning_n = 0.1f;
  CHECK(wref::live_dropped(g, 0.005, 0.268, 0.0) < 0.015 * 0.015);
  g.manning_n = 0.04f;
  CHECK(wref::live_dropped(g, 0.005, 0.268, 0.0) > 0.015 * 0.015);

  CHECK(wref::live_film_to(0.002, 0.0) == 1.0);
  CHECK(wref::live_film_to(0.002, 0.001) == 1.0);
  CHECK(wref::live_film_to(0.002, 0.006) < 0.4);
  CHECK(wref::live_film_to(0.006, 0.006) == 1.0);
  gfx::ResolveMaterial plain;
  gfx::set_terrain_layer(plain, gfx::TerrainLayerFields{});
  CHECK(plain.specular.x == 0.0f);
  gfx::ResolveMaterial relieved;
  gfx::TerrainLayerFields fields;
  fields.relief_m = 0.006f;
  gfx::set_terrain_layer(relieved, fields);
  CHECK(relieved.specular.x == 0.006f);
  CHECK(relieved.specular.y == 0.0f);
  CHECK(relieved.specular.w == 0.0f);
}

// **Running water's lobe is widened by its flow, still water's is not** (R273, 2026-12-16; the
// owner's answer of 2026-12-14, the run's regime's option B). The strip is the curved reach's plane
// rising along x towards a sun 60° up, the half vector at its normal at x = 0 with the eye
// overhead, under a uniform film of 5 mm, so the level's slope is the plane's (0.268) and every
// pixel is the body's sheet (roughness 0.06, a mirror) over the ground wetted to saturation 1:
// - drawn with the grid's Manning's n 0.05 (Froude 1.37, chosen by the references with no device,
//   above) and again with 0.04 (Froude 1.71), each is the reference with the flow's variance joined
//   to the lobe (`water_ref::live_dropped`) within 2 of 255 and differs from the mirror's over most
//   of the strip, and the two differ (n 0.1, Froude 0.68, and n 0.055, Froude 1.24, drew none of
//   their pixels off the mirror's on both tiers, as the references say);
// - a level film of the same depth over level ground, with n 0.04, draws the bytes it draws with no
//   n: still water has no speed and its lobe is the body's own.
//
// `check_flow_lobe` is that check for a depth, two Manning's n, a sun and what the pipeline gives
// the flume's constant (W365); the reference takes the flume's law where that is 1.
namespace {

void check_flow_lobe(gfx::Device& device, f32 k_film, const f32 (&speeds)[2], double k_sun,
                     u32 flume) {
  const double rise = reach_rise();
  const Strip strip = make_strip([rise](double x) { return static_cast<f32>(rise * x); },
                                 [rise](double) { return rise; });
  gfx::WaterShading still;
  still.shallow = Vec3{0.30f, 0.55f, 0.50f};
  still.deep = Vec3{0.02f, 0.06f, 0.08f};
  still.roughness = 0.06f;
  still.depth_fade_m = 1.0f;
  const StripMaterials materials = strip_materials(still);
  std::vector<f32> depths(k_cells * k_cells, k_film);
  std::vector<f32> beds(k_cells * k_cells, 0.0f);
  for (u32 z = 0; z < k_cells; ++z) {
    for (u32 x = 0; x < k_cells; ++x)
      beds[z * k_cells + x] = static_cast<f32>(rise * cell_centre(x));
  }
  const ref::Dvec3 sun_ref{-std::cos(k_reach_elevation), std::sin(k_reach_elevation), 0.0};
  const wref::Params body = wref::params_of(materials.table[1]);
  const wref::Optics o = wref::optics_of(materials.table[2]);
  const ref::Dvec3 wetted = wetted_soil(materials);
  const ref::Dvec3 eye_d = ref::dvec3(k_eye);

  std::vector<u8> pictures[2];
  for (u32 k = 0; k < 2; ++k) {
    gfx::WaterLiveGrid grid = strip_grid();
    grid.manning_n = speeds[k];
    std::vector<u8> taken_out;
    std::string path;
    draw_strip(device, strip, materials, grid, depths, beds, sun_ref, k_sun, pictures[k], taken_out,
               path, flume);
    const std::vector<u8>& drawn = pictures[k];
    int worst = 0;
    u32 sheeted = 0;
    u32 widened = 0;
    double froude_seen = 0.0;
    for (u32 y = 0; y < k_frame; ++y) {
      for (u32 x = 0; x < k_frame; ++x) {
        const ref::Dvec3 p = strip.point(x, y);
        if (std::abs(p.x) > 4.2 || std::abs(p.z) > 4.2) continue;
        const u64 at = (u64{y} * k_frame + x) * 4;
        const wref::LiveSample a = wref::live_sample(grid, depths.data(), beds.data(), p.x, p.z);
        REQUIRE(a.inside);
        REQUIRE(wref::live_film(wref::live_depth(a, p.y)) == 1.0);
        const ref::Dvec3 n_sheet = ref::normalize(ref::Dvec3{-a.slope_x, 1.0, -a.slope_z});
        const ref::Dvec3 v = ref::normalize(eye_d - p);
        froude_seen = std::sqrt(std::sqrt(a.slope_x * a.slope_x + a.slope_z * a.slope_z)) *
                      std::pow(a.depth, 1.0 / 6.0) /
                      (static_cast<double>(grid.manning_n) * std::sqrt(9.81));
        wref::Params w = body;
        w.roughness = wref::roughness_with(
            w.roughness, wref::live_dropped(grid, a.depth, a.slope_x, a.slope_z, flume == 1u));
        wref::Params w0 = body;
        w0.roughness = wref::roughness_with(w0.roughness, 0.0);
        const ref::Dvec3 linear =
            wref::sheet_over_ground(w, o, v, n_sheet, strip.normal(p.x), wetted, sun_ref,
                                    ref::splat(k_sun), 1.0, ref::splat(0.0), ref::splat(0.0));
        const ref::Dvec3 mirror =
            wref::sheet_over_ground(w0, o, v, n_sheet, strip.normal(p.x), wetted, sun_ref,
                                    ref::splat(k_sun), 1.0, ref::splat(0.0), ref::splat(0.0));
        const u8 expect[3] = {ref::display(linear.x), ref::display(linear.y),
                              ref::display(linear.z)};
        const u8 bare[3] = {ref::display(mirror.x), ref::display(mirror.y), ref::display(mirror.z)};
        int off_bare = 0;
        for (u32 c = 0; c < 3; ++c) {
          worst = std::max(worst, std::abs(int{drawn[at + c]} - int{expect[c]}));
          off_bare = std::max(off_bare, std::abs(int{drawn[at + c]} - int{bare[c]}));
        }
        if (off_bare > 2) ++widened;
        ++sheeted;
      }
    }
    MESSAGE("a film running at n " << speeds[k] << " (Froude " << froude_seen << "): worst "
                                   << worst << " of 255 against the reference with its lobe over "
                                   << sheeted << " pixels, " << widened
                                   << " more than 2 off the mirror's (" << path << " path)");
    CHECK(sheeted > 8000);
    CHECK(worst <= 2);
    CHECK(widened * 2 > sheeted);
  }
  const bool speeds_differ = pictures[0] != pictures[1];
  CHECK(speeds_differ);

  // Still water: a level film over level ground, the same bytes with n and without.
  const Strip level = make_strip([](double) { return 0.0f; }, [](double) { return 0.0; });
  const std::vector<f32> flat(k_cells * k_cells, 0.0f);
  std::vector<u8> with_n;
  std::vector<u8> without_n;
  std::vector<u8> taken_out;
  std::string path;
  gfx::WaterLiveGrid grid = strip_grid();
  draw_strip(device, level, materials, grid, depths, flat, sun_ref, k_sun, without_n, taken_out,
             path, flume);
  grid.manning_n = 0.04f;
  draw_strip(device, level, materials, grid, depths, flat, sun_ref, k_sun, with_n, taken_out, path,
             flume);
  u32 differ = 0;
  for (u64 i = 0; i < with_n.size(); ++i)
    if (with_n[i] != without_n[i]) ++differ;
  MESSAGE("a still film: " << differ << " bytes differ with n 0.04 and with none");
  CHECK(with_n.size() == u64{k_frame} * k_frame * 4);
  CHECK(differ == 0);
}

}  // namespace

TEST_CASE("material resolve: thin live water's lobe widens with its flow") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;
  const f32 speeds[2] = {k_lobe_slow_n, 0.04f};
  check_flow_lobe(device, k_lobe_film, speeds, k_lobe_sun, k_flume_unset);
  device.destroy();
}

// **The same with the flume's law on** (W365, 2026-12-22; `renderer.water.live_flume_slope`): the
// streams of the reference's case above, 10 cm deep, one inside the flume's range and one past the
// critical flow, each within 2 of 255 of the reference with the law's variance in its lobe, and
// still water the same bytes with an n and without. Then what the switch leaves alone, as bytes: a
// pipeline given the constant as 0 draws the one given nothing, on the stream and on the film; and
// the 5 mm film, thinner than the law reaches, draws its R273 bytes with the switch on, where the
// stream's differ.
TEST_CASE("material resolve: live water's lobe by a flume's runs") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;
  const f32 speeds[2] = {k_flume_tranquil_n, k_flume_rapid_n};
  check_flow_lobe(device, k_flume_depth, speeds, k_flume_sun, 1u);

  const double rise = reach_rise();
  const Strip strip = make_strip([rise](double x) { return static_cast<f32>(rise * x); },
                                 [rise](double) { return rise; });
  gfx::WaterShading still;
  still.roughness = 0.06f;
  const StripMaterials materials = strip_materials(still);
  std::vector<f32> beds(k_cells * k_cells, 0.0f);
  for (u32 z = 0; z < k_cells; ++z) {
    for (u32 x = 0; x < k_cells; ++x)
      beds[z * k_cells + x] = static_cast<f32>(rise * cell_centre(x));
  }
  const ref::Dvec3 sun_ref{-std::cos(k_reach_elevation), std::sin(k_reach_elevation), 0.0};
  const auto drawn = [&](f32 depth, f32 n, double sun, u32 flume) {
    gfx::WaterLiveGrid grid = strip_grid();
    grid.manning_n = n;
    const std::vector<f32> depths(k_cells * k_cells, depth);
    std::vector<u8> picture;
    std::vector<u8> taken_out;
    std::string path;
    draw_strip(device, strip, materials, grid, depths, beds, sun_ref, sun, picture, taken_out, path,
               flume);
    return picture;
  };
  const std::vector<u8> stream =
      drawn(k_flume_depth, k_flume_tranquil_n, k_flume_sun, k_flume_unset);
  const std::vector<u8> film = drawn(k_lobe_film, k_lobe_slow_n, k_lobe_sun, k_flume_unset);
  REQUIRE(stream.size() == u64{k_frame} * k_frame * 4);
  REQUIRE(film.size() == stream.size());
  const bool stream_off = drawn(k_flume_depth, k_flume_tranquil_n, k_flume_sun, 0u) == stream;
  const bool stream_on = drawn(k_flume_depth, k_flume_tranquil_n, k_flume_sun, 1u) == stream;
  const bool film_off = drawn(k_lobe_film, k_lobe_slow_n, k_lobe_sun, 0u) == film;
  const bool film_on = drawn(k_lobe_film, k_lobe_slow_n, k_lobe_sun, 1u) == film;
  CHECK(stream_off);
  CHECK_FALSE(stream_on);
  CHECK(film_off);
  CHECK(film_on);
  device.destroy();
}

// ---- the flow's own ripples on the ground's sheet (R274) ----------------------------------------
namespace {

// A uniform flow over the lobe case's plane: its depth, its depth-mean velocity, its sun, and what
// the pipeline gives W365's constant (the reference takes the flume's law where that is 1).
struct DetailStream {
  const char* name;
  f32 depth;
  f32 u;
  f32 w;
  double sun;
  u32 flume = 1u;
};
// Inside the flume's range at 10 cm, where this eye's pixel (0.08 m) holds the carried pattern and
// not the crests, a tenth of a metre long; at 40 cm by the same surface Froude number, whose crests
// it holds; and 10 cm at twice the critical speed, past the cap, with both sets of fronts. The last
// is the first by R273's law, W365 off, whose lobe is some six times narrower and so far brighter
// at the sun's mirror, where this plane stands. Its sun is a thirtieth of the first's, under which
// every pixel is past white with the ripples and without, and keeps the strip under 150 of 255: a
// lobe this narrow is up to 3 % off the reference in the resolve's 32-bit floats, with the detail
// off as with it on (measured 2026-12-23), which is 2 codes there and 3 at 230.
constexpr DetailStream k_detail_streams[] = {
    {"10 cm at 0.47 m/s", 0.10f, -0.42f, 0.21f, 0.3},
    {"40 cm at 0.94 m/s", 0.40f, -0.84f, -0.42f, 0.3},
    {"10 cm at 2.0 m/s", 0.10f, -1.79f, 0.89f, 3.0},
    {"10 cm at 0.47 m/s, W365 off", 0.10f, -0.42f, 0.21f, 0.01, k_flume_unset}};
constexpr f32 k_detail_time = 0.37f;

// The plane, its materials and beds, and a pixel's colour by the reference in double: the sheet
// over the wet ground with the state's slope, the detail's joined to it and the variance it left in
// the lobe, or (`rippled` false) the law's whole variance in the lobe and no ripple.
struct DetailScene {
  double rise = reach_rise();
  Strip strip = make_strip([](double x) { return static_cast<f32>(reach_rise() * x); },
                           [](double) { return reach_rise(); });
  StripMaterials materials;
  std::vector<f32> beds = std::vector<f32>(k_cells * k_cells, 0.0f);
  gfx::WaterLiveGrid grid = strip_grid();
  ref::Dvec3 sun{-std::cos(k_reach_elevation), std::sin(k_reach_elevation), 0.0};

  DetailScene() {
    gfx::WaterShading still;
    still.shallow = Vec3{0.30f, 0.55f, 0.50f};
    still.deep = Vec3{0.02f, 0.06f, 0.08f};
    still.roughness = 0.06f;
    still.depth_fade_m = 1.0f;
    materials = strip_materials(still);
    for (u32 z = 0; z < k_cells; ++z) {
      for (u32 x = 0; x < k_cells; ++x)
        beds[z * k_cells + x] = static_cast<f32>(rise * cell_centre(x));
    }
    grid.manning_n = k_flume_tranquil_n;  // any above 0: the speed is the state's
  }
  static bool inside(ref::Dvec3 p) { return std::abs(p.x) <= 4.2 && std::abs(p.z) <= 4.2; }
  // The larger of the point's two screen gradients, by the pixels either side.
  double footprint(u32 x, u32 y) const {
    const ref::Dvec3 dx = (strip.point(x + 1, y) - strip.point(x - 1, y)) * 0.5;
    const ref::Dvec3 dy = (strip.point(x, y + 1) - strip.point(x, y - 1)) * 0.5;
    return std::sqrt(std::max(ref::dot(dx, dx), ref::dot(dy, dy)));
  }
  wref::LiveDetail detail(const DetailStream& s, const std::vector<f32>& planes, ref::Dvec3 p,
                          double pixel) const {
    return wref::live_detail(wref::live_flow(grid, planes.data(), p.x, p.z),
                             static_cast<double>(grid.cell_m), p.x, p.z,
                             static_cast<double>(k_detail_time), pixel, s.flume == 1u);
  }
  ref::Dvec3 colour(const DetailStream& s, const std::vector<f32>& planes, ref::Dvec3 p,
                    double pixel, bool rippled) const {
    const wref::LiveSample a = wref::live_sample(grid, planes.data(), beds.data(), p.x, p.z);
    const wref::LiveDetail d = detail(s, planes, p, pixel);
    const wref::Slope2 slope = rippled ? d.slope() : wref::Slope2{};
    wref::Params w = wref::params_of(materials.table[1]);
    w.roughness = wref::roughness_with(w.roughness, rippled ? d.dropped : d.dropped + d.drawn);
    return wref::sheet_over_ground(
        w, wref::optics_of(materials.table[2]), ref::normalize(ref::dvec3(k_eye) - p),
        ref::normalize(ref::Dvec3{-(a.slope_x + slope.x), 1.0, -(a.slope_z + slope.z)}),
        strip.normal(p.x), wetted_soil(materials), sun, ref::splat(s.sun), 1.0, ref::splat(0.0),
        ref::splat(0.0));
  }
};
int codes_apart(const u8* drawn, const ref::Dvec3& lit) {
  return std::max({std::abs(int{drawn[0]} - int{ref::display(lit.x)}),
                   std::abs(int{drawn[1]} - int{ref::display(lit.y)}),
                   std::abs(int{drawn[2]} - int{ref::display(lit.z)})});
}

}  // namespace

// **The device case's streams show the detail, by the references alone** (R274), so that the case
// below cannot pass on a switch that does nothing: over a quarter of the strip and more the picture
// with ripples parts from the one without by more than the 2 of 255 a drawn one is held to (by hand
// about 0.6 of it in the first, whose drawn slope is 0.014 under a lobe of 0.048); the pixel holds
// the carried pattern in every stream, the crests in the second and third. **And why the stream
// with W365 off has a sun of its own**: under the first's, 0.3, both of its pictures are white at
// every pixel of the strip, so on a device the switch would change no byte there (2026-12-23, the
// first run on a card, which asked for one).
TEST_CASE("water reference: the detail case's streams part from the smooth sheet") {
  const DetailScene scene;
  for (const DetailStream& s : k_detail_streams) {
    CAPTURE(std::string(s.name));
    const std::vector<f32> planes =
        flow_planes(std::vector<f32>(k_cells * k_cells, s.depth), s.u, s.w);
    u32 sheeted = 0;
    u32 parted = 0;
    double drawn = 0.0;
    double standing = 0.0;
    double left = 0.0;
    for (u32 y = 1; y + 1 < k_frame; ++y) {
      for (u32 x = 1; x + 1 < k_frame; ++x) {
        const ref::Dvec3 p = scene.strip.point(x, y);
        if (!DetailScene::inside(p)) continue;
        const double pixel = scene.footprint(x, y);
        const wref::LiveDetail d = scene.detail(s, planes, p, pixel);
        drawn += d.drawn;
        standing += d.drawn_standing;
        left += d.dropped;
        const ref::Dvec3 smooth = scene.colour(s, planes, p, pixel, false);
        const u8 codes[3] = {ref::display(smooth.x), ref::display(smooth.y),
                             ref::display(smooth.z)};
        if (codes_apart(codes, scene.colour(s, planes, p, pixel, true)) > 2) ++parted;
        ++sheeted;
      }
    }
    REQUIRE(sheeted > 8000);
    MESSAGE(std::string(s.name) << ": " << parted << " of " << sheeted
                                << " pixels part; the slope variance is " << drawn / sheeted
                                << " drawn, " << standing / sheeted << " of it standing, and "
                                << left / sheeted << " in the lobe");
    CHECK(parted * 4 > sheeted);
    CHECK(drawn > standing);
    if (&s == &k_detail_streams[1] || &s == &k_detail_streams[2]) CHECK(standing > 0.2 * drawn);
  }

  DetailStream bright = k_detail_streams[3];
  bright.sun = k_detail_streams[0].sun;
  const std::vector<f32> planes =
      flow_planes(std::vector<f32>(k_cells * k_cells, bright.depth), bright.u, bright.w);
  const u8 white[3] = {255, 255, 255};
  u32 sheeted = 0;
  u32 clipped = 0;
  for (u32 y = 1; y + 1 < k_frame; ++y) {
    for (u32 x = 1; x + 1 < k_frame; ++x) {
      const ref::Dvec3 p = scene.strip.point(x, y);
      if (!DetailScene::inside(p)) continue;
      const double pixel = scene.footprint(x, y);
      if (codes_apart(white, scene.colour(bright, planes, p, pixel, false)) == 0 &&
          codes_apart(white, scene.colour(bright, planes, p, pixel, true)) == 0)
        ++clipped;
      ++sheeted;
    }
  }
  MESSAGE("W365 off under the first stream's sun: "
          << clipped << " of " << sheeted << " pixels white with the ripples and without");
  CHECK(clipped == sheeted);
}

// **A live body's flow drawn on the ground's sheet** (R274; `renderer.water.live_detail`): each of
// the four streams, its momenta behind its depths, 0.37 s into the water's clock, is the reference
// in double within 2 of 255 over the strip, the ripples in the normal and what they draw out of the
// lobe, by the footprint the resolve finds. Then what the switch leaves alone, as bytes, with W365
// on and off, each under the sun its ripples show in: the constant given as 0 draws the pipeline
// given nothing, on running water, and given as 1 does not; and **still water under
// no wind is flat**: a level sheet with no momenta draws the same bytes with the switch on.
TEST_CASE("material resolve: live water's flow detail") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;
  const DetailScene scene;
  const auto draw = [&](const Strip& ground, const std::vector<f32>& beds, const DetailStream& s,
                        u32 flume, u32 detail, std::string& path) {
    FlowDraw flow;
    flow.detail = detail;
    flow.momenta = true;
    flow.u = s.u;
    flow.w = s.w;
    flow.time_s = k_detail_time;
    std::vector<u8> picture;
    std::vector<u8> taken_out;
    draw_strip(device, ground, scene.materials, scene.grid,
               std::vector<f32>(k_cells * k_cells, s.depth), beds, scene.sun, s.sun, picture,
               taken_out, path, flume, flow);
    REQUIRE(picture.size() == u64{k_frame} * k_frame * 4);
    return picture;
  };
  std::string path;
  for (const DetailStream& s : k_detail_streams) {
    CAPTURE(std::string(s.name));
    const std::vector<u8> picture = draw(scene.strip, scene.beds, s, s.flume, 1u, path);
    const std::vector<f32> planes =
        flow_planes(std::vector<f32>(k_cells * k_cells, s.depth), s.u, s.w);
    int worst = 0;
    u32 sheeted = 0;
    u32 rippled = 0;
    for (u32 y = 1; y + 1 < k_frame; ++y) {
      for (u32 x = 1; x + 1 < k_frame; ++x) {
        const ref::Dvec3 p = scene.strip.point(x, y);
        if (!DetailScene::inside(p)) continue;
        const double pixel = scene.footprint(x, y);
        const u8* got = picture.data() + (u64{y} * k_frame + x) * 4;
        worst = std::max(worst, codes_apart(got, scene.colour(s, planes, p, pixel, true)));
        if (codes_apart(got, scene.colour(s, planes, p, pixel, false)) > 2) ++rippled;
        ++sheeted;
      }
    }
    MESSAGE(std::string(s.name) << ": worst " << worst << " of 255 against the reference over "
                                << sheeted << " pixels, " << rippled
                                << " more than 2 off the smooth sheet's (" << path << " path)");
    CHECK(sheeted > 8000);
    CHECK(worst <= 2);
    CHECK(rippled * 4 > sheeted);
  }

  for (const DetailStream* s : {&k_detail_streams[0], &k_detail_streams[3]}) {
    CAPTURE(std::string(s->name));
    const std::vector<u8> unset = draw(scene.strip, scene.beds, *s, s->flume, k_flume_unset, path);
    const bool off = draw(scene.strip, scene.beds, *s, s->flume, 0u, path) == unset;
    const bool on = draw(scene.strip, scene.beds, *s, s->flume, 1u, path) == unset;
    CHECK(off);
    CHECK_FALSE(on);
  }
  const Strip level = make_strip([](double) { return 0.0f; }, [](double) { return 0.0; });
  const std::vector<f32> flat(k_cells * k_cells, 0.0f);
  for (const f32 depth : {k_lobe_film, 0.40f}) {
    const DetailStream still{"still", depth, 0.0f, 0.0f, k_lobe_sun};
    for (const u32 flume : {k_flume_unset, 1u}) {
      const bool same = draw(level, flat, still, flume, 1u, path) ==
                        draw(level, flat, still, flume, k_flume_unset, path);
      CHECK(same);
    }
  }
  device.destroy();
}

// **A thin sheet's depth on the drawn ground is the state's** (W374, 2026-12-20; water-shading.md,
// "Thin live water on the ground"), with no device, on the reference the shader mirrors:
// - over the twisted ground, every point of a lattice over [-4.4, 4.4] on both axes, all four of
//   whose cells hold water, reads the state's own depth (the live arm's) within 1e-9, and some of
//   them stand over the state's surface, where the rule before it read none;
// - the same ground with its bed half a metre under the drawn triangles (a bank over the water,
//   R273's) reads none anywhere;
// - with the cells from column 12 on dry, the depth across the line through centre 11, where the
//   stencil turns from four wet cells to three, steps by no more than 1e-6, and just short of the
//   dry centre 12 the depth is the surface over the point's own height, R273's waterline.
TEST_CASE("water reference: a thin sheet's depth on the drawn ground is the state's") {
  const gfx::WaterLiveGrid grid = strip_grid();
  const Twist twist = make_twist();
  std::vector<f32> depths;
  std::vector<f32> beds;
  twist_state(depths, beds);
  u32 points = 0;
  u32 state_depth = 0;
  u32 over = 0;
  double drawn_off = 0.0;
  for (int j = 0; j <= 88; ++j) {
    for (int i = 0; i <= 88; ++i) {
      const double x = -4.4 + 0.1 * i + 0.013;
      const double z = -4.4 + 0.1 * j + 0.007;
      const double y = twist.height(x, z);
      const wref::LiveSample a = wref::live_sample(grid, depths.data(), beds.data(), x, z);
      REQUIRE(a.wet);
      REQUIRE(a.share == doctest::Approx(1.0));
      ++points;
      drawn_off = std::max(drawn_off, y - a.bed);
      if (std::abs(wref::live_depth(a, y) - a.depth) < 1.0e-9) ++state_depth;
      if (y > a.surface) ++over;
    }
  }
  MESSAGE("the twist: " << state_depth << " of " << points << " points read the state's depth, "
                        << over << " stand over its surface; the drawn ground at most "
                        << drawn_off * 1000.0 << " mm over the bed");
  CHECK(state_depth == points);
  CHECK(over > 100);
  CHECK(drawn_off < 0.0063);
  CHECK(drawn_off > 0.005);

  // A bank: the bed half a metre under the drawn ground, the cells as deep as before.
  std::vector<f32> sunk = beds;
  for (f32& b : sunk)
    b -= 0.5f;
  u32 bank_wet = 0;
  for (int j = 0; j <= 88; ++j) {
    for (int i = 0; i <= 88; ++i) {
      const double x = -4.4 + 0.1 * i + 0.013;
      const double z = -4.4 + 0.1 * j + 0.007;
      const wref::LiveSample a = wref::live_sample(grid, depths.data(), sunk.data(), x, z);
      if (wref::live_depth(a, twist.height(x, z)) > 0.0) ++bank_wet;
    }
  }
  CHECK(bank_wet == 0);

  // The waterline: columns 12 on dry.
  std::vector<f32> edged = depths;
  for (u32 zc = 0; zc < k_cells; ++zc) {
    for (u32 xc = 12; xc < k_cells; ++xc)
      edged[zc * k_cells + xc] = 0.0f;
  }
  const double line = cell_centre(11);
  const double dry_centre = cell_centre(12);
  double step = 0.0;
  double at_dry = 0.0;
  for (int j = 0; j <= 40; ++j) {
    const double z = -4.0 + 0.2 * j + 0.003;
    const auto depth_at = [&](double x) {
      const wref::LiveSample a = wref::live_sample(grid, edged.data(), beds.data(), x, z);
      return wref::live_depth(a, twist.height(x, z));
    };
    step = std::max(step, std::abs(depth_at(line - 1.0e-7) - depth_at(line + 1.0e-7)));
    const double x = dry_centre - 1.0e-9;
    const wref::LiveSample a = wref::live_sample(grid, edged.data(), beds.data(), x, z);
    REQUIRE(a.wet);
    const double own = std::max(a.surface - twist.height(x, z), 0.0);
    at_dry = std::max(at_dry, std::abs(wref::live_depth(a, twist.height(x, z)) - own));
  }
  MESSAGE("the waterline: a step of " << step << " m across the line through centre 11; " << at_dry
                                      << " m off R273's depth at the dry centre");
  CHECK(step < 1.0e-6);
  CHECK(at_dry < 1.0e-8);
}

// **The lowering fades out from the bound to twice it** (W374, 2026-12-21; water-shading.md,
// "A thin sheet over the drawn ground"), with no device, on the reference the shader mirrors. The
// twist's state with every cell 0.2 m deep (D), so the share is 1 at every point of the lattice,
// and the ground set at a stated height over the bilinear bed, in metres and not in
// `k_live_drawn_m`, so the case goes red if the bound is raised or lowered or the fade taken out.
// With k = 0.05 the height read is the bed's for d <= k, the bed's plus 2 (d - k) from k to 2k, and
// the ground's own past 2k:
// - d = 0.04 (0.8 k): the state's depth, D = 0.2;
// - d = 0.075 (1.5 k): the lowering half faded, k - (d - k) = 0.025, so the height read is the
//   bed's plus 0.05 and the depth D - 0.05 = 0.15 (the clamp it replaced read 0.175; the bound
//   raised tenfold, 0.2);
// - d = 0.1 (2 k) and d = 0.15 (3 k): the surface over the ground's own height exactly, 0.1 and
//   0.05 (the clamp read 0.15 and 0.1);
// - a bank 0.125 (2.5 k) over a sheet 0.1 (2 k) deep reads none (the clamp read 0.025);
// - continuous at k and at 2k: the depth falls at most twice as fast as the ground rises, so two
//   points 1 mm apart, 0.5 mm each side, differ by at most 2 mm (1 mm at k, 1.5 mm at 2k); a cut
//   to the ground's own height at either would step by 50 mm or more.
TEST_CASE("water reference: the drawn ground's lowering fades out from the bound to twice it") {
  const gfx::WaterLiveGrid grid = strip_grid();
  std::vector<f32> depths;
  std::vector<f32> beds;
  twist_state(depths, beds);
  std::vector<f32> deep(depths.size(), 0.2f);
  std::vector<f32> shallower(depths.size(), 0.1f);
  double under = 0.0;
  double faded = 0.0;
  double own = 0.0;
  double bank = 0.0;
  double at_k = 0.0;
  double at_2k = 0.0;
  u32 points = 0;
  for (int j = 0; j <= 88; ++j) {
    for (int i = 0; i <= 88; ++i) {
      const double x = -4.4 + 0.1 * i + 0.013;
      const double z = -4.4 + 0.1 * j + 0.007;
      const wref::LiveSample a = wref::live_sample(grid, deep.data(), beds.data(), x, z);
      REQUIRE(a.wet);
      REQUIRE(a.share == doctest::Approx(1.0));
      ++points;
      const auto over = [&](double d) { return wref::live_depth(a, a.bed + d); };
      under = std::max(under, std::abs(over(0.04) - a.depth));
      faded = std::max(faded, std::abs(over(0.075) - (a.depth - 0.05)));
      for (const double d : {0.1, 0.15})
        own = std::max(own, std::abs(over(d) - std::max(a.surface - (a.bed + d), 0.0)));
      at_k = std::max(at_k, std::abs(over(0.0495) - over(0.0505)));
      at_2k = std::max(at_2k, std::abs(over(0.0995) - over(0.1005)));
      const wref::LiveSample s = wref::live_sample(grid, shallower.data(), beds.data(), x, z);
      REQUIRE(s.wet);
      bank = std::max(bank, wref::live_depth(s, s.bed + 0.125));
    }
  }
  MESSAGE("the fade over " << points << " points: " << under << " m off the state's depth at 0.04, "
                           << faded << " m off 0.15 at 0.075, " << own
                           << " m off the ground's own height at 0.1 and 0.15, the bank " << bank
                           << " m deep; steps of " << at_k << " and " << at_2k
                           << " m across 1 mm at the bound and twice it");
  CHECK(points == 89u * 89u);
  CHECK(under < 1.0e-9);
  CHECK(faded < 1.0e-9);
  CHECK(own < 1.0e-9);
  CHECK(bank == 0.0);
  CHECK(at_k < 0.002 + 1.0e-9);
  CHECK(at_2k < 0.002 + 1.0e-9);
}

// **A thin sheet on the renderer's own ground draws no stripe** (W374, 2026-12-20; the forest's
// need 208): the twisted ground drawn as the world's ring 0 draws it, 0.5 m quads split on one
// diagonal, standing up to 6.25 mm over the state's bed, under 3 mm of still water in every cell.
// Before W374 a ground pixel read the water's surface over its own height, so wherever the
// triangles stood over the surface it read none and the sheet was cut into the drawing's stripes.
// - every pixel over [-4.4, 4.4] on both axes is darker than the same pixel with no grid named
//   (none drawn without water), the ones whose ground stands over the state's surface counted;
// - every one is the body's sheet over the ground wetted to saturation 1 at the state's own depth
//   (the depth the body's own pixels read, so the two surfaces draw one sheet across a stripe's
//   edge), within 2 of 255 of the reference.
TEST_CASE("material resolve: a thin live sheet on twisted ground is never cut by it") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  constexpr double k_elevation = 16.7 * k_pi_d / 180.0;
  constexpr double k_sun = 3.0;
  const Twist twist = make_twist();
  gfx::WaterShading still;
  still.shallow = Vec3{0.30f, 0.55f, 0.50f};
  still.deep = Vec3{0.02f, 0.06f, 0.08f};
  still.roughness = 0.06f;
  still.depth_fade_m = 1.0f;
  const StripMaterials materials = strip_materials(still);
  const gfx::WaterLiveGrid grid = strip_grid();
  std::vector<f32> depths;
  std::vector<f32> beds;
  twist_state(depths, beds);
  const ref::Dvec3 sun_ref{-std::cos(k_elevation), std::sin(k_elevation), 0.0};
  std::vector<u8> drawn;
  std::vector<u8> taken_out;
  std::string path;
  draw_ground(device, twist.positions, twist.normals, twist.indices, materials, grid, depths, beds,
              sun_ref, k_sun, drawn, taken_out, path);

  wref::Params w = wref::params_of(materials.table[1]);
  w.roughness = wref::roughness_with(w.roughness, 0.0);
  const wref::Optics o = wref::optics_of(materials.table[2]);
  const ref::Dvec3 wetted = wetted_soil(materials);
  const ref::Dvec3 eye_d = ref::dvec3(k_eye);
  const ref::Dvec3 n_ground = twist_normal();
  int worst = 0;
  u32 sheeted = 0;
  u32 darker = 0;
  u32 over = 0;
  u32 over_darker = 0;
  for (u32 y = 0; y < k_frame; ++y) {
    for (u32 x = 0; x < k_frame; ++x) {
      const ref::Dvec3 p = twist.point(x, y);
      if (std::abs(p.x) > 4.4 || std::abs(p.z) > 4.4) continue;
      const u64 at = (u64{y} * k_frame + x) * 4;
      const wref::LiveSample a = wref::live_sample(grid, depths.data(), beds.data(), p.x, p.z);
      REQUIRE(a.wet);
      const double depth = wref::live_depth(a, p.y);
      REQUIRE(std::abs(depth - a.depth) < 1.0e-6);
      REQUIRE(wref::live_film(depth) == 1.0);
      REQUIRE(wref::live_saturation(depth) == 1.0);
      const bool is_darker = int{taken_out[at + 1]} > int{drawn[at + 1]} + 4;
      if (is_darker) ++darker;
      // The drawn ground over the state's surface by more than the 16-bit grid's step: where the
      // rule before W374 read no water.
      if (p.y > a.surface + 2.0e-4) {
        ++over;
        if (is_darker) ++over_darker;
      }
      const ref::Dvec3 n_sheet = ref::normalize(ref::Dvec3{-a.slope_x, 1.0, -a.slope_z});
      const ref::Dvec3 v = ref::normalize(eye_d - p);
      const ref::Dvec3 linear =
          wref::sheet_over_ground(w, o, v, n_sheet, n_ground, wetted, sun_ref, ref::splat(k_sun),
                                  1.0, ref::splat(0.0), ref::splat(0.0));
      const u8 expect[3] = {ref::display(linear.x), ref::display(linear.y), ref::display(linear.z)};
      for (u32 c = 0; c < 3; ++c)
        worst = std::max(worst, std::abs(int{drawn[at + c]} - int{expect[c]}));
      ++sheeted;
    }
  }
  MESSAGE("a thin sheet on twisted ground: "
          << darker << " of " << sheeted << " pixels darker than dry, " << over_darker << " of "
          << over
          << " whose ground stands over the water's surface; "
             "the sheet worst "
          << worst << " of 255 against the reference (" << path << " path)");
  CHECK(sheeted > 10000);
  CHECK(darker == sheeted);
  CHECK(over > 300);
  CHECK(over_darker == over);
  CHECK(worst <= 2);
  device.destroy();
}
