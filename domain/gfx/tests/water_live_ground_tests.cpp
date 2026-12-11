// Thin live water's waterline and surface on the ground (roadmap R273, 2026-12-10;
// docs/subsystems/water.md, "Thin live water on the ground";
// docs/experiments/live-water-track-regime.md, §4 and §5 step 1): the water's surface a ground
// pixel reads is taken from the wet cells only, so the waterline is where the water's level meets
// the drawn ground and never a band past it to the dry cells' centres; and its slope is one field
// across the cells, so the sheet draws no facet at a cell's edge. Held against the reference in
// double (water_reference.h, `live_sample`, `sheet_over_ground`) within the shading tests' 2 of
// 255. Skips only without 64-bit buffer atomics.
#include "brdf_reference.h"
#include "raster_path.h"
#include "scene_fixture.h"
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

// The strip drawn from the eye overhead under a sun `sun_ref` of radiance `sun` and a black sky,
// with the resolve pipeline a scene with a live body makes: `drawn` with the grid named,
// `taken_out` without; `path` the rasterizer's name.
void draw_strip(gfx::Device& device, const Strip& strip, const StripMaterials& m,
                gfx::WaterLiveGrid grid, const std::vector<f32>& depths,
                const std::vector<f32>& beds, ref::Dvec3 sun_ref, double sun,
                std::vector<u8>& drawn, std::vector<u8>& taken_out, std::string& path) {
  std::string error;
  std::vector<Vec2> uvs(strip.positions.size(), Vec2{0.0f, 0.0f});
  std::vector<u32> indices;
  for (u32 i = 0; i < k_columns; ++i) {
    const u32 a = 2 * i;  // (x_i, -5), (x_i, 5), (x_i+1, -5), (x_i+1, 5)
    for (const u32 v : {a, a + 3, a + 2, a, a + 1, a + 3})
      indices.push_back(v);
  }
  geometry::ClusterMesh mesh;
  {
    geometry::AttributeSource source;
    source.normals = strip.normals;
    source.uvs = uvs;
    REQUIRE(geometry::build_clusters(strip.positions, indices, geometry::ClusterBuildOptions{},
                                     mesh, &error, source));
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
  REQUIRE(gfx::upload_buffer(device, depths.data(), depths.size() * sizeof(f32), k_storage, state,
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

// The ground wetted at saturation 1 under the strip's soil.
ref::Dvec3 wetted_soil(const StripMaterials& m) {
  namespace wet = gfx::wet_reference;
  const ref::Dvec3 soil = ref::dvec3(m.table[0].albedo);
  return ref::Dvec3{wet::albedo(soil.x, 1.0, 0.5), wet::albedo(soil.y, 1.0, 0.5),
                    wet::albedo(soil.z, 1.0, 0.5)};
}

}  // namespace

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

// **A curved reach draws no facet at a cell's edge** (R273, 2026-12-10 night). The ground is a
// plane rising along x, y = s x, and the water over it deepens away from x = 0, its depth at each
// centre 5 mm + c x² (c = 0.04 per metre), so the level's slope s + 2 c x curves through the
// water's lobe (roughness 0.4) across the whole reach, s = cos e / (1 + sin e) putting the sun's
// half vector with the eye overhead at x = 0 under a sun e = 60° up; the film is whole everywhere.
// **The mechanics' bound**: between two neighbouring pixels the surface's slope moves by its
// curvature 2c times the pixel's 0.082 m (0.0066), while the bilinear patch's own derivative, which
// the sheet drew by until this date, is constant along a cell and steps by 2c times the cell's 0.5
// m (0.04) at each of its edges: six pixels' worth at once, and flat bands between. So along every
// row of the reach:
// - every pixel is the sheet over the ground wetted to saturation 1 within 2 of 255 of the
//   reference, whose slope is the cell centres' own slopes interpolated (`water_ref::live_sample`);
// - at every pair of neighbouring pixels on either side of a cell's edge the drawn step is no more
//   than the reference's own step there, the surface's curvature over a pixel, plus 2 of 255.
TEST_CASE("material resolve: thin live water's slope is continuous across its cells") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  constexpr double k_elevation = 60.0 * k_pi_d / 180.0;
  constexpr double k_sun = 3.0;
  const double rise = std::cos(k_elevation) / (1.0 + std::sin(k_elevation));
  constexpr double k_curve = 0.04;
  constexpr double k_least_m = 0.005;
  const Strip strip = make_strip([rise](double x) { return static_cast<f32>(rise * x); },
                                 [rise](double) { return rise; });
  gfx::WaterShading still;
  still.shallow = Vec3{0.30f, 0.55f, 0.50f};
  still.deep = Vec3{0.02f, 0.06f, 0.08f};
  still.roughness = 0.4f;
  still.depth_fade_m = 1.0f;
  const StripMaterials materials = strip_materials(still);
  const gfx::WaterLiveGrid grid = strip_grid();
  std::vector<f32> depths(k_cells * k_cells);
  std::vector<f32> beds(k_cells * k_cells);
  for (u32 z = 0; z < k_cells; ++z) {
    for (u32 x = 0; x < k_cells; ++x) {
      const double xc = cell_centre(x);
      beds[z * k_cells + x] = static_cast<f32>(rise * xc);
      depths[z * k_cells + x] = static_cast<f32>(k_least_m + k_curve * xc * xc);
    }
  }
  const ref::Dvec3 sun_ref{-std::cos(k_elevation), std::sin(k_elevation), 0.0};
  std::vector<u8> drawn;
  std::vector<u8> taken_out;
  std::string path;
  draw_strip(device, strip, materials, grid, depths, beds, sun_ref, k_sun, drawn, taken_out, path);

  wref::Params w = wref::params_of(materials.table[1]);
  w.roughness = wref::roughness_with(w.roughness, 0.0);
  const wref::Optics o = wref::optics_of(materials.table[2]);
  const ref::Dvec3 wetted = wetted_soil(materials);
  const ref::Dvec3 eye_d = ref::dvec3(k_eye);
  // The reference's bytes and the cell each pixel's ground point lies in, along x (-1 off the
  // reach).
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
      cell[u64{y} * k_frame + x] = static_cast<int>(std::floor((p.x + 5.0) / k_cell));
      ++sheeted;
    }
  }
  // Every pair of neighbouring pixels along a row whose ground points lie in neighbouring cells.
  u32 edges = 0;
  u32 within = 0;
  int drawn_step_max = 0;
  int expect_step_max = 0;
  for (u32 y = 0; y < k_frame; ++y) {
    for (u32 x = 0; x + 1 < k_frame; ++x) {
      const int left = cell[u64{y} * k_frame + x];
      const int right = cell[u64{y} * k_frame + x + 1];
      if (left < 0 || right < 0 || left == right) continue;
      const u64 a = (u64{y} * k_frame + x) * 4;
      int drawn_step = 0;
      int expect_step = 0;
      for (u32 c = 0; c < 3; ++c) {
        drawn_step = std::max(drawn_step, std::abs(int{drawn[a + 4 + c]} - int{drawn[a + c]}));
        expect_step = std::max(expect_step, std::abs(int{expect[a + 4 + c]} - int{expect[a + c]}));
      }
      ++edges;
      if (drawn_step <= expect_step + 2) ++within;
      drawn_step_max = std::max(drawn_step_max, drawn_step);
      expect_step_max = std::max(expect_step_max, expect_step);
    }
  }
  MESSAGE("a curved reach: the sheet worst " << worst << " of 255 against the reference over "
                                             << sheeted << " pixels; " << within << " of " << edges
                                             << " steps across a cell's edge within the "
                                                "reference's own plus 2 (the largest drawn "
                                             << drawn_step_max << ", the reference's "
                                             << expect_step_max << ") (" << path << " path)");
  CHECK(sheeted > 8000);
  CHECK(worst <= 2);
  CHECK(edges > 1000);
  CHECK(within == edges);
  device.destroy();
}
