// The resolve's water branch against a second implementation (water_reference.h; docs/subsystems/
// water.md, "Testing"): a level quad with a water material, seen from above under a known sun and
// the stand-in sky, shaded once per block — waves at two clocks and two roughnesses, a mirror over
// shallow water, and the shore's fade — and every compared pixel held to the CPU reference in
// double precision within the shading test's own 2 of 255 (shading_tests.cpp says why that is the
// tolerance). The quad's UVs are the water mesh's: x the distance from the edge, y the depth,
// constant over the quad so the interpolation is not what is tested. The pixels compared are the
// quad's middle half, where every wave is longer than four footprints and so drawn whole by both
// (a wave the footprint fades is the same function in both, but its fade's edge is where a
// footprint computed from a float derivative and one from a double difference may disagree).
// Skips only without 64-bit buffer atomics.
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
#include <domain/gfx/water_spectrum.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <shaders/visibility_resolve_water.spv.h>
#include <string>
#include <vector>

using namespace engine;
namespace ref = engine::brdf_ref;
namespace wref = engine::water_ref;

namespace {

constexpr u32 k_size = 128;
constexpr u32 k_blocks = 17;
// The synthetic depth maps (water.md, "The depth map"): 64 texels a side over the quad's 10 m.
constexpr u32 k_map_size = 64;
constexpr f32 k_map_origin = -5.0f;
constexpr f32 k_map_texel = 10.0f / 63.0f;

}  // namespace

// The harness, with the resolve's pipeline made at the value `shore_fade` of
// `renderer.water.shore_fade` (gfx::k_water_shore_fade_*; the default's word carries nothing).
static void check_water_branch(u32 shore_fade) {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  const Vec3 positions[4] = {Vec3{-5.0f, 0.0f, -5.0f}, Vec3{5.0f, 0.0f, -5.0f},
                             Vec3{5.0f, 0.0f, 5.0f}, Vec3{-5.0f, 0.0f, 5.0f}};
  const u32 indices[6] = {0, 2, 1, 0, 3, 2};
  const Vec3 up{0.0f, 1.0f, 0.0f};
  const Vec3 normals[4] = {up, up, up, up};
  // Two attribute sets: open water (5 m from the edge, 1.2 m deep) and the shore (0.3 m from the
  // edge, 0.4 m deep), each constant over the quad.
  const Vec2 open_uv[4] = {Vec2{5.0f, 1.2f}, Vec2{5.0f, 1.2f}, Vec2{5.0f, 1.2f}, Vec2{5.0f, 1.2f}};
  const Vec2 shore_uv[4] = {Vec2{0.3f, 0.4f}, Vec2{0.3f, 0.4f}, Vec2{0.3f, 0.4f}, Vec2{0.3f, 0.4f}};
  // And a bottom that slopes: 0.5 m deep at x = -5 to 1.5 m at x = 5 (both exact in a half float),
  // the depth 1 + 0.1 x, for the volume tier's plane through the triangle's depths.
  const Vec2 slope_uv[4] = {Vec2{5.0f, 0.5f}, Vec2{5.0f, 1.5f}, Vec2{5.0f, 1.5f}, Vec2{5.0f, 0.5f}};
  // And a channel's still water (W161; water.md, "Shading"): UV.x the flow's phase, the same at
  // every corner, and UV.y a hydraulic depth of 0.5 m whose half has none of the five low bits a
  // reach's Froude number rides in (`water_channel_unpack`), so the section stands still: no
  // detail, no trains, no standing waves and no white, and the surface is the level plane at the
  // body's roughness — the volume tier's own surface, which the reference below draws.
  const Vec2 channel_uv[4] = {Vec2{1.0f, 0.5f}, Vec2{1.0f, 0.5f}, Vec2{1.0f, 0.5f},
                              Vec2{1.0f, 0.5f}};
  // And a still body's last millimetres (W375): 0.3 m from the edge, and a depth of nothing at
  // x = -5 to 1/256 m at x = 5 (both exact in a half), so the compared pixels run from 0.8 mm to
  // 3 mm, over the film's ramp and past its end at 2 mm. The depth is an attribute here and not a
  // height off the mesh's grid, so the ramp is held to the tolerance itself.
  constexpr f32 k_lip = 0.00390625f;
  const Vec2 lip_uv[4] = {Vec2{0.3f, 0.0f}, Vec2{0.3f, k_lip}, Vec2{0.3f, k_lip}, Vec2{0.3f, 0.0f}};
  geometry::ClusterMesh mesh;
  geometry::ClusterMesh shore_mesh;
  geometry::ClusterMesh slope_mesh;
  geometry::ClusterMesh channel_mesh;
  geometry::ClusterMesh lip_mesh;
  {
    geometry::AttributeSource source;
    source.normals = normals;
    source.uvs = open_uv;
    REQUIRE(geometry::build_clusters(positions, indices, geometry::ClusterBuildOptions{}, mesh,
                                     &error, source));
    source.uvs = shore_uv;
    REQUIRE(geometry::build_clusters(positions, indices, geometry::ClusterBuildOptions{},
                                     shore_mesh, &error, source));
    source.uvs = slope_uv;
    REQUIRE(geometry::build_clusters(positions, indices, geometry::ClusterBuildOptions{},
                                     slope_mesh, &error, source));
    source.uvs = channel_uv;
    REQUIRE(geometry::build_clusters(positions, indices, geometry::ClusterBuildOptions{},
                                     channel_mesh, &error, source));
    source.uvs = lip_uv;
    REQUIRE(geometry::build_clusters(positions, indices, geometry::ClusterBuildOptions{}, lip_mesh,
                                     &error, source));
  }
  REQUIRE(mesh.clusters.size() == 1);

  // The materials: waves at a broad glitter, waves at the scene's, a mirror, the shore.
  gfx::WaterShading wave;
  wave.shallow = Vec3{0.30f, 0.55f, 0.50f};
  wave.deep = Vec3{0.02f, 0.06f, 0.08f};
  wave.roughness = 0.3f;
  wave.depth_fade_m = 2.0f;
  wave.wave_amplitude_m = 0.05f;
  wave.wave_length_m = 2.5f;
  wave.chop = 0.6f;
  wave.shore_m = 1.0f;
  wave.direction = Vec2{0.6f, 0.8f};
  wave.seed = 9;
  gfx::WaterShading sharp = wave;
  sharp.roughness = 0.08f;
  gfx::WaterShading mirror = wave;
  mirror.wave_amplitude_m = 0.0f;
  // The volume tier (gfx::set_water_optics): the sharp waves over a ground of sand (a plain
  // material, 7), and the broad ones over no ground (their shallow colour), silty and passing less.
  gfx::WaterOptics clear;
  clear.turbidity = 0.3f;
  clear.ground = 7;
  gfx::WaterOptics silty;
  silty.absorption = Vec3{0.6f, 0.2f, 0.12f};
  silty.turbidity = 1.0f;
  silty.transmission = 0.6f;
  gfx::ResolveMaterial material_table[26];
  gfx::set_water_material(material_table[0], wave);
  gfx::set_water_material(material_table[1], sharp);
  gfx::set_water_material(material_table[2], mirror);
  gfx::set_water_material(material_table[3], sharp);
  gfx::set_water_optics(material_table[3], material_table[4], clear);
  gfx::set_water_material(material_table[5], wave);
  gfx::set_water_optics(material_table[5], material_table[6], silty);
  material_table[7].albedo = Vec4{0.55f, 0.45f, 0.32f, 0.9f};
  // The depth maps (gfx::set_water_depth_map): a bottom that slopes as the attributes' plane does,
  // 1 + 0.1 x, and a bowl, 2.3 m deep in the middle and 0.3 m at the corners. The sharp waves over
  // the sand see through each (the volume tier's march), and the broad ones fade by the bowl (the
  // low tier's fade from the map).
  const auto slope_depth = [](f64 x, f64) { return 1.0 + 0.1 * x; };
  const auto bowl_depth = [](f64 x, f64 z) { return 0.3 + 2.0 * (1.0 - (x * x + z * z) / 50.0); };
  std::vector<u16> map_texels[2];
  const f32 map_max[2] = {1.5f, 2.3f};
  for (u32 k = 0; k < 2; ++k) {
    map_texels[k].resize(k_map_size * k_map_size);
    for (u32 j = 0; j < k_map_size; ++j) {
      for (u32 i = 0; i < k_map_size; ++i) {
        const f64 x = static_cast<f64>(k_map_origin) + i * static_cast<f64>(k_map_texel);
        const f64 z = static_cast<f64>(k_map_origin) + j * static_cast<f64>(k_map_texel);
        const f64 d = k == 0 ? slope_depth(x, z) : bowl_depth(x, z);
        map_texels[k][j * k_map_size + i] =
            static_cast<u16>(std::floor(d / static_cast<f64>(map_max[k]) * 65535.0 + 0.5));
      }
    }
  }
  gfx::ImageResource map_image[2];
  gfx::ImageViewHandle map_view[2];
  gfx::WaterDepthFrame map_frame[2];
  gfx::set_water_material(material_table[8], sharp);
  gfx::set_water_optics(material_table[8], material_table[9], clear);
  gfx::set_water_material(material_table[10], sharp);
  gfx::set_water_optics(material_table[10], material_table[11], clear);
  gfx::set_water_material(material_table[12], wave);
  // An open sea's waves from the spectrum (water_spectrum.h; S93): the sharp waves' material made
  // open, its waves sixteen Gerstner waves from JONSWAP at 6 m/s over 5 km of fetch (a 5.9 m peak,
  // the band 23 m to 0.4 m), its next entry empty and the table in the five after it.
  gfx::set_water_material(material_table[14], sharp);
  material_table[14].flags |= gfx::k_material_water_open;
  gfx::WaterWave spectrum_waves[gfx::k_water_waves];
  gfx::water_spectrum(6.0, 5000.0, Vec2{0.6f, 0.8f}, 9, spectrum_waves);
  gfx::set_water_spectrum(material_table[14], &material_table[16], spectrum_waves);
  // A channel's water over the same sand (W161): the sharp waves' material with the channel bit,
  // as the GPU scene sets it, and the clear optics.
  gfx::set_water_material(material_table[21], sharp);
  material_table[21].flags |= gfx::k_material_water_channel;
  gfx::set_water_optics(material_table[21], material_table[22], clear);
  // The last millimetres' bodies (W375): the mirror over the sand in the volume tier (the low
  // tier's is material 2), and the low tier's mirror with no shore width.
  gfx::set_water_material(material_table[23], mirror);
  gfx::set_water_optics(material_table[23], material_table[24], clear);
  gfx::WaterShading shoreless = mirror;
  shoreless.shore_m = 0.0f;
  gfx::set_water_material(material_table[25], shoreless);
  const u32 material_index[26] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12,
                                  13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25};
  // Block: material, attributes (0 open, 1 shore, 2 the slope, 3 the channel, 4 the lip), clock.
  struct Block {
    u32 material;
    u32 attributes;
    f32 time;
  };
  const Block block_of[k_blocks] = {
      {0, 0, 0.0f},   {0, 0, 37.25f},  {1, 0, 500.0f}, {2, 0, 0.0f},    {0, 1, 0.0f},
      {3, 0, 500.0f}, {3, 2, 37.25f},  {5, 1, 0.0f},   {8, 0, 37.25f},  {10, 0, 500.0f},
      {12, 0, 0.0f},  {14, 0, 37.25f}, {14, 1, 0.0f},  {21, 3, 37.25f}, {2, 4, 0.0f},
      {23, 4, 0.0f},  {25, 4, 0.0f}};
  // The map each material reads (k_material_water_depth_map), or none.
  const i32 map_of_material[26] = {-1, -1, -1, -1, -1, -1, -1, -1, 0,  -1, 1,  -1, 1,
                                   -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
  // The depth's change a metre along x, and with one the depth at x = 0.
  const f32 slope_of[5] = {0.0f, 0.0f, 0.1f, 0.0f, 0.1f * k_lip};
  const f32 centre_of[5] = {0.0f, 0.0f, 1.0f, 0.0f, 0.5f * k_lip};

  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  gfx::BufferResource clusters;
  gfx::BufferResource triangles;
  gfx::BufferResource attributes[5];
  gfx::BufferResource materials;
  gfx::BufferResource cluster_materials;
  gfx_test::SingleInstance scene;
  REQUIRE(gfx::upload_buffer(device, mesh.clusters.data(), sizeof(geometry::ClusterDesc), k_storage,
                             clusters, &error));
  REQUIRE(scene.create(device, mesh, 1, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.triangles.data(), mesh.triangles.size() * sizeof(u32),
                             k_storage, triangles, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.attributes.data(),
                             mesh.attributes.size() * sizeof(geometry::VertexAttributes), k_storage,
                             attributes[0], &error));
  REQUIRE(shore_mesh.attributes.size() == mesh.attributes.size());
  REQUIRE(gfx::upload_buffer(device, shore_mesh.attributes.data(),
                             shore_mesh.attributes.size() * sizeof(geometry::VertexAttributes),
                             k_storage, attributes[1], &error));
  REQUIRE(slope_mesh.attributes.size() == mesh.attributes.size());
  REQUIRE(gfx::upload_buffer(device, slope_mesh.attributes.data(),
                             slope_mesh.attributes.size() * sizeof(geometry::VertexAttributes),
                             k_storage, attributes[2], &error));
  REQUIRE(channel_mesh.attributes.size() == mesh.attributes.size());
  REQUIRE(gfx::upload_buffer(device, channel_mesh.attributes.data(),
                             channel_mesh.attributes.size() * sizeof(geometry::VertexAttributes),
                             k_storage, attributes[3], &error));
  REQUIRE(lip_mesh.attributes.size() == mesh.attributes.size());
  REQUIRE(gfx::upload_buffer(device, lip_mesh.attributes.data(),
                             lip_mesh.attributes.size() * sizeof(geometry::VertexAttributes),
                             k_storage, attributes[4], &error));
  REQUIRE(gfx::upload_buffer(device, material_index, sizeof(material_index), k_storage,
                             cluster_materials, &error));

  const Vec3 eye{0.0f, 10.0f, 0.0f};
  const Vec3 target{};
  const Vec3 view_up{0.0f, 0.0f, -1.0f};
  const f32 fov_y = radians(60.0f);
  const Mat4 view_proj = perspective_reversed_z(fov_y, 1.0f, 0.1f) * look_at(eye, target, view_up);
  gfx::BufferResource vis;
  gfx::BufferResource params;
  gfx::BufferResource host_color;
  REQUIRE(gfx::create_buffer(
      device, u64{k_size} * k_size * sizeof(u64),
      k_storage | gfx::BufferUsage::ShaderDeviceAddress | gfx::BufferUsage::TransferDst, false, vis,
      &error));
  REQUIRE(gfx::create_buffer(device, sizeof(gfx::ResolveParams) * k_blocks,
                             k_storage | gfx::BufferUsage::ShaderDeviceAddress, true, params,
                             &error));
  REQUIRE(gfx::create_buffer(device, u64{k_size} * k_size * 4 * k_blocks,
                             gfx::BufferUsage::TransferDst, true, host_color, &error));
  gfx::FrameContext frames;
  REQUIRE(frames.create(device, 2, &error));
  gfx::BindlessSet bindless;
  REQUIRE(bindless.create(device, gfx::BindlessConfig{}, &error));
  gfx::SamplerHandle map_sampler;
  REQUIRE(gfx::create_sampler(device, gfx::Filter::Linear, map_sampler, &error));
  const u32 map_sampler_slot = bindless.add_sampler(map_sampler);
  for (u32 k = 0; k < 2; ++k) {
    std::vector<u8> rgba(k_map_size * k_map_size * 4);
    for (u32 t = 0; t < k_map_size * k_map_size; ++t) {
      rgba[t * 4 + 0] = static_cast<u8>(map_texels[k][t] >> 8);
      rgba[t * 4 + 1] = static_cast<u8>(map_texels[k][t] & 0xffu);
      rgba[t * 4 + 2] = 0;
      rgba[t * 4 + 3] = 255;
    }
    REQUIRE(gfx::upload_image_2d(device, k_map_size, k_map_size, gfx::Format::R8G8B8A8Unorm,
                                 rgba.data(), rgba.size(), map_image[k], &error));
    REQUIRE(gfx::create_image_view(device, map_image[k], map_view[k], &error));
    map_frame[k].texture =
        bindless.add_sampled_image(map_view[k], gfx::ImageLayout::ShaderReadOnly);
    map_frame[k].sampler = map_sampler_slot;
    map_frame[k].size = k_map_size;
    map_frame[k].origin_m = Vec2{k_map_origin, k_map_origin};
    map_frame[k].texel_m = k_map_texel;
    map_frame[k].depth_max = map_max[k];
  }
  gfx::set_water_depth_map(material_table[8], material_table[9], map_frame[0]);
  gfx::set_water_depth_map(material_table[10], material_table[11], map_frame[1]);
  gfx::set_water_depth_map(material_table[12], material_table[13], map_frame[1]);
  REQUIRE((material_table[12].flags & gfx::k_material_water_volume) == 0u);
  REQUIRE((material_table[12].flags & gfx::k_material_water_depth_map) != 0u);
  REQUIRE(gfx::upload_buffer(device, material_table, sizeof(material_table), k_storage, materials,
                             &error));
  gfx::ShaderModuleHandle resolve_module =
      gfx::create_shader_module(device, shaders::k_visibility_resolve_water_spirv,
                                shaders::k_visibility_resolve_water_spirv_size, &error);
  REQUIRE(resolve_module.valid());
  gfx_test::ClusterRaster raster;
  REQUIRE_MESSAGE(raster.create(device, bindless.pipeline_layout(),
                                geometry::ClusterBuildOptions{}.max_triangles, &error),
                  error);
  gfx::GraphicsPipelineDesc resolve_desc;
  if (shore_fade != gfx::k_water_shore_fade_baked)
    resolve_desc.specialization.set(gfx::k_spec_water_shore_fade, shore_fade);
  resolve_desc.vertex = resolve_module;
  resolve_desc.vertex_entry = "vs_fullscreen";
  resolve_desc.fragment = resolve_module;
  resolve_desc.fragment_entry = "fs_resolve";
  resolve_desc.layout = bindless.pipeline_layout();
  resolve_desc.color_format = gfx::Format::R8G8B8A8Unorm;
  gfx::PipelineHandle resolve_pipeline = {};
  REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, resolve_desc, resolve_pipeline, &error),
                  error);

  gfx::ClusterDrawParams draw{};
  draw.view_proj = view_proj;
  draw.clusters = clusters.address;
  draw.mesh = scene.meshes.address;
  draw.instances = scene.instances.address;
  draw.triangles = triangles.address;
  draw.visibility = vis.address;
  draw.extent = gfx::draw_extent(k_size, k_size);

  const Vec4 sky{0.2f, 0.3f, 0.4f, 1.0f};
  const Vec3 sun_dir = normalize(Vec3{0.0f, 1.0f, 0.45f});
  gfx::ResolveParams base{};
  base.sky = sky;
  base.sun = Vec4{sun_dir, 1.0f};
  base.camera = Vec4{eye, 0.0f};
  base.view_proj = view_proj;
  base.visibility = vis.address;
  base.clusters = clusters.address;
  base.mesh = scene.meshes.address;
  base.instances = scene.instances.address;
  base.triangles = triangles.address;
  base.materials = materials.address;
  base.width = k_size;
  base.height = k_size;
  auto* blocks = static_cast<gfx::ResolveParams*>(params.mapped);
  u64 block_address[k_blocks];
  for (u32 i = 0; i < k_blocks; ++i) {
    blocks[i] = base;
    blocks[i].cluster_materials = cluster_materials.address + block_of[i].material * sizeof(u32);
    blocks[i].attributes = attributes[block_of[i].attributes].address;
    blocks[i].water_time_s = block_of[i].time;
    block_address[i] = params.address + i * sizeof(gfx::ResolveParams);
  }

  gfx::RenderGraph graph(device);
  const gfx::RgBuffer rg_vis = graph.import_buffer("vis", vis);
  const gfx::RgBuffer rg_host = graph.import_buffer("host", host_color);
  gfx::RgImage targets[k_blocks];
  for (u32 i = 0; i < k_blocks; ++i) {
    targets[i] = graph.create_image(
        "resolved", {k_size, k_size, gfx::Format::R8G8B8A8Unorm,
                     gfx::ImageUsage::ColorAttachment | gfx::ImageUsage::TransferSrc});
  }
  graph.add_pass(
      "clear", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) { b.write(rg_vis, gfx::Access::TransferWrite); },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        cb.fill_buffer(vis.buffer, 0, gfx::k_whole_size, 0);
      });
  graph.add_pass(
      "visibility", gfx::PassKind::Raster,
      [&](gfx::PassBuilder& b) {
        b.render_area(k_size, k_size);
        b.write(rg_vis, gfx::Access::FragmentReadWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) { raster.draw(cb, bindless, draw, 1); });
  for (u32 i = 0; i < k_blocks; ++i) {
    graph.add_pass(
        "resolve", gfx::PassKind::Raster,
        [&, i](gfx::PassBuilder& b) {
          gfx::ClearColor clear_color{};
          b.color_attachment(targets[i], gfx::LoadOp::Clear, clear_color);
          b.read(rg_vis, gfx::Access::FragmentRead);
        },
        [&, i](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Graphics, resolve_pipeline);
          bindless.bind(cb, gfx::BindPoint::Graphics);
          cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0, sizeof(u64),
                            &block_address[i]);
          cb.draw(3, 1, 0, 0);
        });
  }
  graph.add_pass(
      "readback", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) {
        for (u32 i = 0; i < k_blocks; ++i)
          b.read(targets[i], gfx::Access::TransferRead);
        b.write(rg_host, gfx::Access::TransferWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph& g) {
        for (u32 i = 0; i < k_blocks; ++i) {
          VkBufferImageCopy region{};
          region.bufferOffset = u64{k_size} * k_size * 4 * i;
          region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
          region.imageExtent = {k_size, k_size, 1};
          vkCmdCopyImageToBuffer(gfx::vk::native(cb), gfx::vk::native(g.image(targets[i]).image),
                                 gfx::vk::native(g.image_layout(targets[i])),
                                 gfx::vk::native(host_color.buffer), 1, &region);
        }
      });
  REQUIRE_MESSAGE(graph.compile(&error), error);
  gfx::CommandList commands = frames.begin_frame();
  graph.execute(commands);
  REQUIRE(frames.wait(frames.end_frame()));

  auto pixel = [&](u32 image, u32 x, u32 y) {
    return static_cast<const u8*>(host_color.mapped) +
           (u64{k_size} * k_size * image + y * k_size + x) * 4;
  };
  auto on_plane = [&](u32 x, u32 y) {
    return ref::pixel_on_plane(ref::dvec3(eye), ref::dvec3(target), ref::dvec3(view_up),
                               static_cast<double>(fov_y), 1.0, k_size, k_size, x, y, 0.0);
  };
  const ref::Dvec3 sun_ref = ref::dvec3(sun_dir);
  const ref::Dvec3 sky_ref = ref::dvec3(sky);
  // A level surface's ambient under the stand-in: the sky's radiance, all of it (the normal up).
  const ref::Dvec3 ambient = ref::sky_radiance(sky_ref);
  const Vec2* uv_of[5] = {open_uv, shore_uv, slope_uv, channel_uv, lip_uv};

  int worst_all = 0;
  int differs_with_time = 0;
  int differs_with_volume = 0;
  // How far the low tier's closed shore block, 0.3 m in of a shore of 1 m, stands from the
  // reference drawn with the default's fade over the shore (W375): within the tolerance at the
  // default, and past it at `mirror`, whose top is whole there.
  constexpr u32 k_shore_block = 4;
  int faded_worst = 0;
  // How far the low tier's lip stands, at `mirror`, from the reference with the film whole at 3 mm
  // in place of 2: past the tolerance, or the blocks below would not hold the ramp they are for.
  constexpr u32 k_lip_block = 14;
  int other_ramp_worst = 0;
  for (u32 b = 0; b < k_blocks; ++b) {
    const gfx::ResolveMaterial& material = material_table[block_of[b].material];
    const wref::Params w_block = wref::params_of(material);
    const bool volume = (material.flags & gfx::k_material_water_volume) != 0;
    const bool channel = (material.flags & gfx::k_material_water_channel) != 0;
    // **A bed under any water is wet** (W161; water.md, "Translucent by volume"): every volume
    // block has water over its bed, so the reference's bed is the dry one darkened by Lekner and
    // Dorf's factor at a whole weight (wet_reference.h, the mirror of wet_ground.slang) — the
    // channel's, the windless bodies' and the bed of no ground, the shallow colour, alike.
    // `dry_worst` is the same pixels against the bed drawn dry: a resolve that kept a windless
    // body's or a channel's bed dry meets the dry reference and misses the wet one. Since W164 the
    // water's top is counted once (water.md, "One count of the top"): the bed is the factor
    // without its two transmissions where the tier draws the top, and with them, at the sun's and
    // the view's angles, where the shore's fade has taken the top away.
    int dry_worst = 0;
    const Vec2 uv = uv_of[block_of[b].attributes][0];
    const double slope = static_cast<double>(slope_of[block_of[b].attributes]);
    const double centre = static_cast<double>(centre_of[block_of[b].attributes]);
    const i32 map = map_of_material[block_of[b].material];
    const wref::DepthMap depth_map =
        map >= 0 ? wref::depth_map_of(material_table[block_of[b].material + 1],
                                      map_texels[map].data(), k_map_size)
                 : wref::DepthMap{};
    int worst = 0;
    for (u32 y = k_size / 4; y < 3 * k_size / 4; y += 4) {
      for (u32 x = k_size / 4; x < 3 * k_size / 4; x += 4) {
        const ref::Dvec3 p = on_plane(x, y);
        // The footprint as the resolve takes it: the larger of a pixel's steps on the plane.
        const ref::Dvec3 px = on_plane(x + 1, y) - p;
        const ref::Dvec3 py = on_plane(x, y + 1) - p;
        const double footprint = std::max(std::sqrt(ref::dot(px, px)), std::sqrt(ref::dot(py, py)));
        // The depth at the point: the attribute's, or on the slope its plane through the corners.
        // With a map, the map's bilinear sample there.
        const double depth = map >= 0       ? wref::depth_sample(depth_map, p.x, p.z)
                             : slope != 0.0 ? centre + slope * p.x
                                            : static_cast<double>(uv.y);
        // The waves: the spectrum's table where the material has one (S93), the four sines else.
        const bool spectral = (material.flags & gfx::k_material_water_spectrum) != 0;
        gfx::WaterWave table[gfx::k_water_waves];
        if (spectral)
          std::memcpy(static_cast<void*>(table), &material_table[block_of[b].material + 2],
                      sizeof(table));
        // The slope variance the footprint leaves out of the spectrum's normal widens the lobe
        // (S100 stage B; water.slang, `water_roughness`).
        wref::Params w = w_block;
        double dropped = 0.0;
        // A still channel's surface is the level plane at the body's roughness, its shore whole at
        // half a metre of water (the fade is over 3 cm at most).
        const ref::Dvec3 n =
            channel ? ref::Dvec3{0.0, 1.0, 0.0}
            : spectral
                ? wref::normal_spectrum(table, p.x, p.z, static_cast<double>(block_of[b].time),
                                        footprint, depth, &dropped)
                : wref::normal(w, p.x, p.z, static_cast<double>(block_of[b].time), footprint,
                               depth);
        if (!channel)
          w.roughness =
              wref::roughness_with(w.roughness, (1.0 - gfx::k_water_micro_share) * dropped);
        // The shore's fade: the distance from the edge, or for an open body the depth's share of
        // the calm depth (water_edge).
        // Off the default a shore of one and the share the value gives the top, `wref::still_top`:
        // the tier reads the two as a ratio alone, and a body of no shore width has one too.
        const double faded_edge =
            channel ? w.shore : wref::edge(w, material.flags, static_cast<double>(uv.x), depth);
        double from_edge = faded_edge;
        if (!channel && shore_fade != gfx::k_water_shore_fade_baked) {
          from_edge =
              wref::still_top(shore_fade, w, material.flags, static_cast<double>(uv.x), depth);
          w.shore = 1.0;
        }
        const ref::Dvec3 v = ref::normalize(ref::dvec3(eye) - p);
        ref::Dvec3 linear;
        ref::Dvec3 linear_dry;
        // How far the drawn pixel is from the low tier's reference with its top at another weight.
        const auto off_low = [&](double weight) {
          wref::Params whole = w;
          whole.shore = 1.0;
          const ref::Dvec3 other = wref::radiance(whole, n, v, weight, depth, sun_ref,
                                                  ref::splat(1.0), ambient, sky_ref);
          const u8 codes[3] = {ref::display(other.x), ref::display(other.y), ref::display(other.z)};
          const u8* drawn = pixel(b, x, y);
          int off = 0;
          for (u32 c = 0; c < 3; ++c)
            off = std::max(off, std::abs(int{drawn[c]} - int{codes[c]}));
          return off;
        };
        // The low tier's shore block by the default's fade, which `mirror`'s picture must miss.
        if (b == k_shore_block)
          faded_worst = std::max(faded_worst, off_low(faded_edge / w_block.shore));
        if (b == k_lip_block)
          other_ramp_worst = std::max(
              other_ramp_worst,
              off_low(ref::clamp01((depth - wref::k_live_wet_m) / (3.0e-3 - wref::k_live_wet_m))));
        if (volume) {
          // No shadow is asked for, so the sun reaches the surface and the bottom whole; the
          // ground is the plain material's colour, or the shallow colour with none.
          const gfx::ResolveMaterial& optics = material_table[block_of[b].material + 1];
          ref::Dvec3 n_b = ref::normalize(ref::Dvec3{slope, 1.0, 0.0});
          const wref::Path path = map >= 0 ? wref::path_map(depth_map, p.x, p.z, n, v, depth, n_b)
                                           : wref::path(n, v, depth, slope, 0.0);
          const ref::Dvec3 dry = optics.sampler == gfx::k_water_no_ground
                                     ? w.shallow
                                     : ref::dvec3(material_table[optics.sampler].albedo);
          // W164: the top counted once — the tier's in the share it draws (the shore's fade); in
          // the rest a film's on the bed, its way out at the bed's normal in the bed's albedo
          // (wet_reference.h, `bed`) and its mirror of the sky at the same normal.
          namespace wet = gfx::wet_reference;
          const double top =
              depth > 0.0 ? (w.shore > 0.0 ? std::clamp(from_edge / w.shore, 0.0, 1.0) : 1.0) : 0.0;
          const double cos_bed = std::max(ref::dot(n_b, v), ref::k_min_n_dot_v);
          const auto bed = [&](double a) {
            return depth > 0.0 ? wet::bed_of_dry(a, top, cos_bed) : a;
          };
          const ref::Dvec3 albedo{bed(dry.x), bed(dry.y), bed(dry.z)};
          const ref::Dvec3 film_mirror =
              sky_ref * ((depth > 0.0 ? 1.0 - top : 0.0) *
                         ref::env_specular(ref::splat(wet::k_film_f0), wet::k_film_roughness,
                                           std::max(ref::dot(n_b, v), 0.0))
                             .x);
          const wref::Optics o = wref::optics_of(optics);
          const ref::Dvec3 under =
              wref::volume(o, path, n_b, albedo, sun_ref, ref::splat(1.0), 1.0, 1.0, ambient, top);
          linear =
              wref::radiance_volume(w, n, v, from_edge, sun_ref, ref::splat(1.0), sky_ref, under) +
              film_mirror;
          const ref::Dvec3 under_dry =
              wref::volume(o, path, n_b, dry, sun_ref, ref::splat(1.0), 1.0, 1.0, ambient, top);
          linear_dry = wref::radiance_volume(w, n, v, from_edge, sun_ref, ref::splat(1.0), sky_ref,
                                             under_dry) +
                       film_mirror;
        } else {
          linear =
              wref::radiance(w, n, v, from_edge, depth, sun_ref, ref::splat(1.0), ambient, sky_ref);
          linear_dry = linear;
        }
        const u8* got = pixel(b, x, y);
        const u8 expect[3] = {ref::display(linear.x), ref::display(linear.y),
                              ref::display(linear.z)};
        const u8 expect_dry[3] = {ref::display(linear_dry.x), ref::display(linear_dry.y),
                                  ref::display(linear_dry.z)};
        for (u32 c = 0; c < 3; ++c) {
          worst = std::max(worst, std::abs(int{got[c]} - int{expect[c]}));
          dry_worst = std::max(dry_worst, std::abs(int{got[c]} - int{expect_dry[c]}));
        }
        if (b == 1) {
          const u8* at_zero = pixel(0, x, y);
          if (at_zero[0] != got[0] || at_zero[1] != got[1] || at_zero[2] != got[2])
            ++differs_with_time;
        }
        // The volume tier draws another picture than the painted bottom under the same waves.
        if (b == 5) {
          const u8* low = pixel(2, x, y);
          if (low[0] != got[0] || low[1] != got[1] || low[2] != got[2]) ++differs_with_volume;
        }
      }
    }
    MESSAGE("water block " << b << std::string(channel ? " (a channel)" : "") << ": worst " << worst
                           << " of 255 against the reference, " << dry_worst
                           << " against the bed drawn dry (" << std::string(raster.name())
                           << " path)");
    CHECK(worst <= 2);
    // The bed drawn dry is a picture of its own: more than the tolerance off every volume block.
    if (volume) CHECK(dry_worst > 2);
    worst_all = std::max(worst_all, worst);
  }
  MESSAGE("water branch against its reference, shore fade "
          << shore_fade << ": worst " << worst_all
          << " of 255; the shore block against the default's fade: " << faded_worst
          << "; the lip against a film whole at 3 mm: " << other_ramp_worst);
  if (shore_fade == gfx::k_water_shore_fade_baked) CHECK(faded_worst <= 2);
  if (shore_fade == gfx::k_water_shore_fade_mirror) CHECK(faded_worst > 2);
  if (shore_fade == gfx::k_water_shore_fade_mirror) CHECK(other_ramp_worst > 2);
  // The clock moves the waves: the same pixels 37.25 s on are not the same picture.
  CHECK(differs_with_time > 100);
  CHECK(differs_with_volume > 100);
  // The march over the sloped map lands where the plane through the same slope does: block 8 is
  // block 6's waves and clock over the map instead of the attributes, and draws within 2 of it.
  int slope_map_vs_plane = 0;
  for (u32 y = k_size / 4; y < 3 * k_size / 4; ++y) {
    for (u32 x = k_size / 4; x < 3 * k_size / 4; ++x) {
      const u8* plane = pixel(6, x, y);
      const u8* marched = pixel(8, x, y);
      for (u32 c = 0; c < 3; ++c)
        slope_map_vs_plane =
            std::max(slope_map_vs_plane, std::abs(int{plane[c]} - int{marched[c]}));
    }
  }
  MESSAGE("the sloped map's march against the plane through its slope: worst " << slope_map_vs_plane
                                                                               << " of 255");
  CHECK(slope_map_vs_plane <= 2);

  graph.reset();
  gfx::destroy_pipeline(device, resolve_pipeline);
  raster.destroy(device);
  gfx::destroy_shader_module(device, resolve_module);
  bindless.destroy();
  for (u32 k = 0; k < 2; ++k) {
    gfx::destroy_image_view(device, map_view[k]);
    gfx::destroy_image(device, map_image[k]);
  }
  gfx::destroy_sampler(device, map_sampler);
  scene.destroy(device);
  for (gfx::BufferResource* b :
       {&host_color, &params, &vis, &attributes[0], &attributes[1], &attributes[2], &attributes[3],
        &attributes[4], &cluster_materials, &materials, &triangles, &clusters}) {
    gfx::destroy_buffer(device, *b);
  }
  frames.destroy();
  device.destroy();
}

TEST_CASE("material resolve: the water branch matches its CPU reference") {
  check_water_branch(gfx::k_water_shore_fade_baked);
}

// The same blocks at `renderer.water.shore_fade` `mirror` (W375; water.md, "The shore"), held to
// the same 2 of 255: the two closed shore blocks' top is whole at 0.4 m of depth where the default
// draws 0.3 of it, the open sea's keep their own fade by depth, and the three lip blocks (both
// tiers, and a body of no shore width) run up the film's ramp from 0.8 mm and over its end at 2 mm.
TEST_CASE("material resolve: the water branch keeps its mirror at the shore (W375)") {
  check_water_branch(gfx::k_water_shore_fade_mirror);
}

// **A reach is shaded by its vertices' normals** (W161; water.md, "What a vertex carries"): a bent
// pair, two triangles of a channel's still reach meeting along the quad's diagonal at a dihedral
// of 6 alpha — 3.4 degrees at roughness 0.1, alpha = 0.01 rad, nine times the GGX lobe's half width
// at half maximum, alpha sqrt(sqrt(2) - 1) = 0.64 alpha — the two shared vertices carrying the
// averaged normal (up) and each outer vertex its own face's. The sun stands so that, the eye
// overhead, the half vector at the edge leans 1.5 alpha towards face A: a face drawn by its own
// plane is 1.5 alpha off it on one side of the edge and 4.5 alpha on the other, where D is 43
// times smaller, while the interpolated field is continuous across the edge and meets the half
// vector halfway across face A. The eye stands 600 m off with a field of 1 degree, so the view
// turns the half vector by 0.014 alpha a strip and a face drawn by its plane is one value. The
// still channel's surface is its plane at the body's roughness (block 13 of the case above), so
// the reference takes the interpolated normal as the plane. Two assertions: the block within 2 of
// 255 of it; and the step in linear luminance across the shared edge — the mean of the pixels
// within two of it on one side against the other's — no larger than the largest change between
// two neighbouring two-pixel strips inside either face: a facet's step is a lobe's jump between
// two near-uniform faces, a smooth field's is its own gradient at the edge, a sixth of its
// steepest.
TEST_CASE("material resolve: a channel's reach is shaded by its vertices' normals") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  constexpr double k_alpha = 0.01;          // brdf_alpha(0.1)
  constexpr double k_tilt = 3.0 * k_alpha;  // each face off the averaged normal
  constexpr double k_lean = 1.5 * k_alpha;  // the half vector at the edge, towards face A
  constexpr double k_sun = 0.05;            // the sun's irradiance: the lobe's peak 0.8, unclipped
  constexpr double k_depth = 0.5;
  // Across the edge, towards face A's outer vertex (5, -5); the outer vertices 7.07 m off the edge.
  const ref::Dvec3 across = ref::normalize(ref::Dvec3{1.0, 0.0, -1.0});
  const double rise = 5.0 * std::sqrt(2.0) * std::tan(k_tilt);
  const f32 lift = static_cast<f32>(rise);
  const Vec3 positions[4] = {Vec3{-5.0f, 0.0f, -5.0f}, Vec3{5.0f, lift, -5.0f},
                             Vec3{5.0f, 0.0f, 5.0f}, Vec3{-5.0f, lift, 5.0f}};
  const u32 indices[6] = {0, 2, 1, 0, 3, 2};  // face A holds vertex 1, face B vertex 3
  const auto face_normal = [&](u32 a, u32 b, u32 c) {
    const ref::Dvec3 n =
        ref::normalize(ref::cross(ref::dvec3(positions[b]) - ref::dvec3(positions[a]),
                                  ref::dvec3(positions[c]) - ref::dvec3(positions[a])));
    return n.y < 0.0 ? -n : n;
  };
  const ref::Dvec3 n_a = face_normal(0, 2, 1);
  const ref::Dvec3 n_b = face_normal(0, 3, 2);
  const auto vec3_of = [](ref::Dvec3 v) {
    return Vec3{static_cast<f32>(v.x), static_cast<f32>(v.y), static_cast<f32>(v.z)};
  };
  const Vec3 up{0.0f, 1.0f, 0.0f};
  const Vec3 normals[4] = {up, vec3_of(n_a), up, vec3_of(n_b)};
  const Vec2 uvs[4] = {Vec2{1.0f, 0.5f}, Vec2{1.0f, 0.5f}, Vec2{1.0f, 0.5f}, Vec2{1.0f, 0.5f}};
  geometry::ClusterMesh mesh;
  {
    geometry::AttributeSource source;
    source.normals = normals;
    source.uvs = uvs;
    REQUIRE(geometry::build_clusters(positions, indices, geometry::ClusterBuildOptions{}, mesh,
                                     &error, source));
  }
  REQUIRE(mesh.clusters.size() == 1);

  // A channel's still water at roughness 0.1 over the case above's sand.
  gfx::WaterShading still;
  still.shallow = Vec3{0.30f, 0.55f, 0.50f};
  still.deep = Vec3{0.02f, 0.06f, 0.08f};
  still.roughness = 0.1f;
  still.depth_fade_m = 2.0f;
  still.shore_m = 1.0f;
  still.seed = 9;
  gfx::WaterOptics clear;
  clear.turbidity = 0.3f;
  clear.ground = 2;
  gfx::ResolveMaterial material_table[3];
  gfx::set_water_material(material_table[0], still);
  material_table[0].flags |= gfx::k_material_water_channel;
  gfx::set_water_optics(material_table[0], material_table[1], clear);
  material_table[2].albedo = Vec4{0.55f, 0.45f, 0.32f, 0.9f};
  const u32 material_index[1] = {0};

  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  gfx::BufferResource clusters;
  gfx::BufferResource triangles;
  gfx::BufferResource attributes;
  gfx::BufferResource materials;
  gfx::BufferResource cluster_materials;
  gfx_test::SingleInstance scene;
  REQUIRE(gfx::upload_buffer(device, mesh.clusters.data(), sizeof(geometry::ClusterDesc), k_storage,
                             clusters, &error));
  REQUIRE(scene.create(device, mesh, 1, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.triangles.data(), mesh.triangles.size() * sizeof(u32),
                             k_storage, triangles, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.attributes.data(),
                             mesh.attributes.size() * sizeof(geometry::VertexAttributes), k_storage,
                             attributes, &error));
  REQUIRE(gfx::upload_buffer(device, material_table, sizeof(material_table), k_storage, materials,
                             &error));
  REQUIRE(gfx::upload_buffer(device, material_index, sizeof(material_index), k_storage,
                             cluster_materials, &error));

  const Vec3 eye{0.0f, 600.0f, 0.0f};
  const Vec3 target{};
  const Vec3 view_up{0.0f, 0.0f, -1.0f};
  const f32 fov_y = radians(1.0f);
  const Mat4 view_proj = perspective_reversed_z(fov_y, 1.0f, 0.1f) * look_at(eye, target, view_up);
  gfx::BufferResource vis;
  gfx::BufferResource params;
  gfx::BufferResource host_color;
  REQUIRE(gfx::create_buffer(
      device, u64{k_size} * k_size * sizeof(u64),
      k_storage | gfx::BufferUsage::ShaderDeviceAddress | gfx::BufferUsage::TransferDst, false, vis,
      &error));
  REQUIRE(gfx::create_buffer(device, sizeof(gfx::ResolveParams),
                             k_storage | gfx::BufferUsage::ShaderDeviceAddress, true, params,
                             &error));
  REQUIRE(gfx::create_buffer(device, u64{k_size} * k_size * 4, gfx::BufferUsage::TransferDst, true,
                             host_color, &error));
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
  gfx::GraphicsPipelineDesc resolve_desc;
  resolve_desc.vertex = resolve_module;
  resolve_desc.vertex_entry = "vs_fullscreen";
  resolve_desc.fragment = resolve_module;
  resolve_desc.fragment_entry = "fs_resolve";
  resolve_desc.layout = bindless.pipeline_layout();
  resolve_desc.color_format = gfx::Format::R8G8B8A8Unorm;
  gfx::PipelineHandle resolve_pipeline = {};
  REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, resolve_desc, resolve_pipeline, &error),
                  error);

  gfx::ClusterDrawParams draw{};
  draw.view_proj = view_proj;
  draw.clusters = clusters.address;
  draw.mesh = scene.meshes.address;
  draw.instances = scene.instances.address;
  draw.triangles = triangles.address;
  draw.visibility = vis.address;
  draw.extent = gfx::draw_extent(k_size, k_size);

  // The sun: the half vector of it and the eye overhead leans k_lean from up towards face A's
  // normal, which leans from up away from `across`.
  const ref::Dvec3 up_d{0.0, 1.0, 0.0};
  const ref::Dvec3 sun_ref =
      ref::normalize(up_d * std::cos(2.0 * k_lean) - across * std::sin(2.0 * k_lean));
  auto* block = static_cast<gfx::ResolveParams*>(params.mapped);
  *block = gfx::ResolveParams{};
  block->sky = Vec4{0.0f, 0.0f, 0.0f, 1.0f};
  block->sun = Vec4{vec3_of(sun_ref), static_cast<f32>(k_sun)};
  block->camera = Vec4{eye, 0.0f};
  block->view_proj = view_proj;
  block->visibility = vis.address;
  block->clusters = clusters.address;
  block->mesh = scene.meshes.address;
  block->instances = scene.instances.address;
  block->triangles = triangles.address;
  block->materials = materials.address;
  block->cluster_materials = cluster_materials.address;
  block->attributes = attributes.address;
  block->width = k_size;
  block->height = k_size;
  const u64 block_address = params.address;

  gfx::RenderGraph graph(device);
  const gfx::RgBuffer rg_vis = graph.import_buffer("vis", vis);
  const gfx::RgBuffer rg_host = graph.import_buffer("host", host_color);
  const gfx::RgImage target_image = graph.create_image(
      "resolved", {k_size, k_size, gfx::Format::R8G8B8A8Unorm,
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
        b.render_area(k_size, k_size);
        b.write(rg_vis, gfx::Access::FragmentReadWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) { raster.draw(cb, bindless, draw, 1); });
  graph.add_pass(
      "resolve", gfx::PassKind::Raster,
      [&](gfx::PassBuilder& b) {
        gfx::ClearColor clear_color{};
        b.color_attachment(target_image, gfx::LoadOp::Clear, clear_color);
        b.read(rg_vis, gfx::Access::FragmentRead);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        cb.bind_pipeline(gfx::BindPoint::Graphics, resolve_pipeline);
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
        region.imageExtent = {k_size, k_size, 1};
        vkCmdCopyImageToBuffer(gfx::vk::native(cb), gfx::vk::native(g.image(target_image).image),
                               gfx::vk::native(g.image_layout(target_image)),
                               gfx::vk::native(host_color.buffer), 1, &region);
      });
  REQUIRE_MESSAGE(graph.compile(&error), error);
  gfx::CommandList commands = frames.begin_frame();
  graph.execute(commands);
  REQUIRE(frames.wait(frames.end_frame()));

  // The reference, a pixel at a time: the view ray meets one of the two faces; the plane is the
  // interpolated normal there, and the still channel's surface is that plane.
  const wref::Params w = wref::params_of(material_table[0]);
  const wref::Optics o = wref::optics_of(material_table[1]);
  const ref::Dvec3 sand = ref::dvec3(material_table[2].albedo);
  // The bed under the reach's whole top: Lekner and Dorf's, the top counted by the tier (W164).
  namespace wet = gfx::wet_reference;
  const ref::Dvec3 bed{wet::bed_of_dry(sand.x, 1.0, 1.0), wet::bed_of_dry(sand.y, 1.0, 1.0),
                       wet::bed_of_dry(sand.z, 1.0, 1.0)};
  const ref::Dvec3 eye_d = ref::dvec3(eye);
  const u32 faces[2][3] = {{0, 2, 1}, {0, 3, 2}};
  // Two-pixel strips by the distance from the edge, on face A's side (0) and face B's (1).
  constexpr u32 k_strips = 48;
  const double footprint = 2.0 * static_cast<double>(eye.y) *
                           std::tan(0.5 * static_cast<double>(fov_y)) / static_cast<double>(k_size);
  const double strip_m = 2.0 * footprint;
  double sum[2][k_strips] = {};
  double sum_ref[2][k_strips] = {};
  u32 count[2][k_strips] = {};
  const auto linear_luminance = [](const u8* c) {
    const auto lin = [](u8 v) { return std::pow(static_cast<double>(v) / 255.0, 2.2); };
    return 0.2126 * lin(c[0]) + 0.7152 * lin(c[1]) + 0.0722 * lin(c[2]);
  };
  int worst = 0;
  u32 compared = 0;
  for (u32 y = 0; y < k_size; ++y) {
    for (u32 x = 0; x < k_size; ++x) {
      const ref::Dvec3 dir = ref::pixel_direction(
          eye_d, ref::dvec3(target), ref::dvec3(view_up), static_cast<double>(fov_y), 1.0, k_size,
          k_size, static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5);
      bool hit = false;
      ref::Dvec3 p{};
      ref::Dvec3 n_s{};
      for (u32 f = 0; f < 2 && !hit; ++f) {
        const ref::Dvec3 p0 = ref::dvec3(positions[faces[f][0]]);
        const ref::Dvec3 e1 = ref::dvec3(positions[faces[f][1]]) - p0;
        const ref::Dvec3 e2 = ref::dvec3(positions[faces[f][2]]) - p0;
        const ref::Dvec3 q = ref::cross(dir, e2);
        const double det = ref::dot(e1, q);
        if (std::abs(det) < 1e-12) continue;
        const ref::Dvec3 s0 = eye_d - p0;
        const double b1 = ref::dot(s0, q) / det;
        const ref::Dvec3 r1 = ref::cross(s0, e1);
        const double b2 = ref::dot(dir, r1) / det;
        if (b1 < 0.0 || b2 < 0.0 || b1 + b2 > 1.0) continue;
        const double t = ref::dot(e2, r1) / det;
        hit = true;
        p = eye_d + dir * t;
        n_s = ref::normalize(ref::dvec3(normals[faces[f][0]]) * (1.0 - b1 - b2) +
                             ref::dvec3(normals[faces[f][1]]) * b1 +
                             ref::dvec3(normals[faces[f][2]]) * b2);
      }
      // Clear of the quad's outline by 0.3 m, so no pixel is part water and part nothing.
      if (!hit || std::abs(p.x) > 4.7 || std::abs(p.z) > 4.7) continue;
      const ref::Dvec3 v = ref::normalize(eye_d - p);
      const wref::Path path = wref::path(n_s, v, k_depth, 0.0, 0.0);
      const ref::Dvec3 under =
          wref::volume(o, path, up_d, bed, sun_ref, ref::splat(k_sun), 1.0, 1.0, ref::splat(0.0));
      const ref::Dvec3 linear = wref::radiance_volume(w, n_s, v, w.shore, sun_ref,
                                                      ref::splat(k_sun), ref::splat(0.0), under);
      const u8 expect[3] = {ref::display(linear.x), ref::display(linear.y), ref::display(linear.z)};
      const u8* got = static_cast<const u8*>(host_color.mapped) + (u64{y} * k_size + x) * 4;
      for (u32 c = 0; c < 3; ++c)
        worst = std::max(worst, std::abs(int{got[c]} - int{expect[c]}));
      ++compared;
      const double d = ref::dot(p, across);
      // A pixel whose centre lies on the edge itself is on neither side: the rasterizer gives it
      // to one face by its tie rule, which the side of a rounded `d` does not know.
      if (std::abs(d) < 0.25 * footprint) continue;
      const u32 side = d > 0.0 ? 0u : 1u;
      const double strip = std::floor(std::abs(d) / strip_m);
      if (strip >= static_cast<double>(k_strips)) continue;
      const u32 k = static_cast<u32>(strip);
      sum[side][k] += linear_luminance(got);
      sum_ref[side][k] += linear_luminance(expect);
      ++count[side][k];
    }
  }
  REQUIRE(count[0][0] >= 50);
  REQUIRE(count[1][0] >= 50);
  // The step across the edge and the largest change between neighbouring strips inside a face.
  const auto mean = [&](const double (&s)[2][k_strips], u32 side, u32 k) {
    return s[side][k] / static_cast<double>(count[side][k]);
  };
  const auto measure = [&](const double (&s)[2][k_strips], double& edge_step, double& inside) {
    edge_step = std::abs(mean(s, 0, 0) - mean(s, 1, 0));
    inside = 0.0;
    for (u32 side = 0; side < 2; ++side) {
      for (u32 k = 0; k + 1 < k_strips; ++k) {
        if (count[side][k] < 16 || count[side][k + 1] < 16) continue;
        inside = std::max(inside, std::abs(mean(s, side, k) - mean(s, side, k + 1)));
      }
    }
  };
  double step = 0.0;
  double interior = 0.0;
  measure(sum, step, interior);
  double step_ref = 0.0;
  double interior_ref = 0.0;
  measure(sum_ref, step_ref, interior_ref);
  MESSAGE("the bent pair: worst " << worst << " of 255 against the reference over " << compared
                                  << " pixels; the step across the edge " << step
                                  << " against the largest change inside a face " << interior
                                  << " (the reference's: " << step_ref << " and " << interior_ref
                                  << "), " << count[0][0] << " and " << count[1][0]
                                  << " pixels in the edge's strips (" << std::string(raster.name())
                                  << " path)");
  CHECK(compared > 10000);
  CHECK(worst <= 2);
  CHECK(step <= interior);

  graph.reset();
  gfx::destroy_pipeline(device, resolve_pipeline);
  raster.destroy(device);
  gfx::destroy_shader_module(device, resolve_module);
  bindless.destroy();
  scene.destroy(device);
  for (gfx::BufferResource* b : {&host_color, &params, &vis, &attributes, &cluster_materials,
                                 &materials, &triangles, &clusters}) {
    gfx::destroy_buffer(device, *b);
  }
  frames.destroy();
  device.destroy();
}

// **The sun under the water is foreshortened, held against the physics and not the mirror** (R277;
// docs/experiments/live-water-surface-grounding.md, "The sun under the surface is not
// foreshortened"). A level bed of the body's shallow colour under a centimetre of clear water that
// scatters nothing, the sun 30 degrees up at a normal irradiance E, no sky, seen from straight
// above: what comes out is worked here by hand, never through water_reference.h, which mirrors the
// shader line for line and so cannot see a fault both share. A beam of normal irradiance E puts
// E sin e on a square metre of level surface; (1 - F) of it crosses (Schlick at the sun's angle,
// the engine's Fresnel: 0.051 here against the exact unpolarised 0.060 for n = 1.33, so the case
// holds the geometry and not the Fresnel model); the refracted beam runs d / cos θl down to the bed
// and is dimmed by e^(-σ d / cos θl); the bed, Lambertian, sends albedo / π of it back up, along
// the refracted view's d / cos θt, out through (1 - F) at the view. With no sky the surface
// reflects nothing, and the glitter at roughness 0.1 is under 1e-4 of the bed's light with the half
// vector 30 degrees off the normal. Before R277 the shader lit the bed with E (1 - F) cos θl, too
// bright by cos θl / sin e = 1.52 at this sun: the guard below says the two predictions are more
// than twice the tolerance apart on every channel, so a missing factor cannot pass.
TEST_CASE("material resolve: the sun under a centimetre of water is foreshortened") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  constexpr double k_sun = 4.0;     // E, the sun's irradiance normal to its beam
  constexpr double k_depth = 0.01;  // the water over the bed, metres
  constexpr double k_elevation = 30.0 * 3.14159265358979323846 / 180.0;
  constexpr double k_n = 1.33;  // water's index, the engine's
  const Vec3 positions[4] = {Vec3{-5.0f, 0.0f, -5.0f}, Vec3{5.0f, 0.0f, -5.0f},
                             Vec3{5.0f, 0.0f, 5.0f}, Vec3{-5.0f, 0.0f, 5.0f}};
  const u32 indices[6] = {0, 2, 1, 0, 3, 2};
  const Vec3 up{0.0f, 1.0f, 0.0f};
  const Vec3 normals[4] = {up, up, up, up};
  // UV.x 5 m from the edge (past the shore's 1 m fade), UV.y the depth.
  const Vec2 uv{5.0f, static_cast<f32>(k_depth)};
  const Vec2 uvs[4] = {uv, uv, uv, uv};
  geometry::ClusterMesh mesh;
  {
    geometry::AttributeSource source;
    source.normals = normals;
    source.uvs = uvs;
    REQUIRE(geometry::build_clusters(positions, indices, geometry::ClusterBuildOptions{}, mesh,
                                     &error, source));
  }
  REQUIRE(mesh.clusters.size() == 1);

  // A windless body (a level mirror at roughness 0.1) over no ground: the bed is its shallow
  // colour, wetted as every bed under the volume tier is. Clear water that absorbs as fresh water
  // does and scatters nothing, so no light comes from the column itself.
  gfx::WaterShading pool;
  pool.shallow = Vec3{0.30f, 0.55f, 0.50f};
  pool.deep = Vec3{0.02f, 0.06f, 0.08f};
  pool.roughness = 0.1f;
  pool.depth_fade_m = 2.0f;
  pool.wave_amplitude_m = 0.0f;
  pool.shore_m = 1.0f;
  pool.seed = 9;
  gfx::WaterOptics clear;
  clear.scattering = Vec3{0.0f, 0.0f, 0.0f};
  clear.turbidity = 0.0f;
  clear.transmission = 1.0f;
  gfx::ResolveMaterial material_table[2];
  gfx::set_water_material(material_table[0], pool);
  gfx::set_water_optics(material_table[0], material_table[1], clear);
  REQUIRE((material_table[0].flags & gfx::k_material_water_volume) != 0u);
  const u32 material_index[1] = {0};

  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  gfx::BufferResource clusters;
  gfx::BufferResource triangles;
  gfx::BufferResource attributes;
  gfx::BufferResource materials;
  gfx::BufferResource cluster_materials;
  gfx_test::SingleInstance scene;
  REQUIRE(gfx::upload_buffer(device, mesh.clusters.data(), sizeof(geometry::ClusterDesc), k_storage,
                             clusters, &error));
  REQUIRE(scene.create(device, mesh, 1, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.triangles.data(), mesh.triangles.size() * sizeof(u32),
                             k_storage, triangles, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.attributes.data(),
                             mesh.attributes.size() * sizeof(geometry::VertexAttributes), k_storage,
                             attributes, &error));
  REQUIRE(gfx::upload_buffer(device, material_table, sizeof(material_table), k_storage, materials,
                             &error));
  REQUIRE(gfx::upload_buffer(device, material_index, sizeof(material_index), k_storage,
                             cluster_materials, &error));

  const Vec3 eye{0.0f, 600.0f, 0.0f};
  const Vec3 target{};
  const Vec3 view_up{0.0f, 0.0f, -1.0f};
  const f32 fov_y = radians(1.0f);
  const Mat4 view_proj = perspective_reversed_z(fov_y, 1.0f, 0.1f) * look_at(eye, target, view_up);
  gfx::BufferResource vis;
  gfx::BufferResource params;
  gfx::BufferResource host_color;
  REQUIRE(gfx::create_buffer(
      device, u64{k_size} * k_size * sizeof(u64),
      k_storage | gfx::BufferUsage::ShaderDeviceAddress | gfx::BufferUsage::TransferDst, false, vis,
      &error));
  REQUIRE(gfx::create_buffer(device, sizeof(gfx::ResolveParams),
                             k_storage | gfx::BufferUsage::ShaderDeviceAddress, true, params,
                             &error));
  REQUIRE(gfx::create_buffer(device, u64{k_size} * k_size * 4, gfx::BufferUsage::TransferDst, true,
                             host_color, &error));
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
  gfx::GraphicsPipelineDesc resolve_desc;
  resolve_desc.vertex = resolve_module;
  resolve_desc.vertex_entry = "vs_fullscreen";
  resolve_desc.fragment = resolve_module;
  resolve_desc.fragment_entry = "fs_resolve";
  resolve_desc.layout = bindless.pipeline_layout();
  resolve_desc.color_format = gfx::Format::R8G8B8A8Unorm;
  gfx::PipelineHandle resolve_pipeline = {};
  REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, resolve_desc, resolve_pipeline, &error),
                  error);

  gfx::ClusterDrawParams draw{};
  draw.view_proj = view_proj;
  draw.clusters = clusters.address;
  draw.mesh = scene.meshes.address;
  draw.instances = scene.instances.address;
  draw.triangles = triangles.address;
  draw.visibility = vis.address;
  draw.extent = gfx::draw_extent(k_size, k_size);

  const double sin_e = std::sin(k_elevation);
  const double cos_e = std::cos(k_elevation);
  auto* block = static_cast<gfx::ResolveParams*>(params.mapped);
  *block = gfx::ResolveParams{};
  block->sky = Vec4{0.0f, 0.0f, 0.0f, 1.0f};
  block->sun =
      Vec4{static_cast<f32>(cos_e), static_cast<f32>(sin_e), 0.0f, static_cast<f32>(k_sun)};
  block->camera = Vec4{eye, 0.0f};
  block->view_proj = view_proj;
  block->visibility = vis.address;
  block->clusters = clusters.address;
  block->mesh = scene.meshes.address;
  block->instances = scene.instances.address;
  block->triangles = triangles.address;
  block->materials = materials.address;
  block->cluster_materials = cluster_materials.address;
  block->attributes = attributes.address;
  block->width = k_size;
  block->height = k_size;
  const u64 block_address = params.address;

  gfx::RenderGraph graph(device);
  const gfx::RgBuffer rg_vis = graph.import_buffer("vis", vis);
  const gfx::RgBuffer rg_host = graph.import_buffer("host", host_color);
  const gfx::RgImage target_image = graph.create_image(
      "resolved", {k_size, k_size, gfx::Format::R8G8B8A8Unorm,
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
        b.render_area(k_size, k_size);
        b.write(rg_vis, gfx::Access::FragmentReadWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) { raster.draw(cb, bindless, draw, 1); });
  graph.add_pass(
      "resolve", gfx::PassKind::Raster,
      [&](gfx::PassBuilder& b) {
        gfx::ClearColor clear_color{};
        b.color_attachment(target_image, gfx::LoadOp::Clear, clear_color);
        b.read(rg_vis, gfx::Access::FragmentRead);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        cb.bind_pipeline(gfx::BindPoint::Graphics, resolve_pipeline);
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
        region.imageExtent = {k_size, k_size, 1};
        vkCmdCopyImageToBuffer(gfx::vk::native(cb), gfx::vk::native(g.image(target_image).image),
                               gfx::vk::native(g.image_layout(target_image)),
                               gfx::vk::native(host_color.buffer), 1, &region);
      });
  REQUIRE_MESSAGE(graph.compile(&error), error);
  gfx::CommandList commands = frames.begin_frame();
  graph.execute(commands);
  REQUIRE(frames.wait(frames.end_frame()));

  // The physics, by hand. Schlick's reflectance at normal incidence for n = 1.33, and at a cosine.
  const double f0 = ((k_n - 1.0) / (k_n + 1.0)) * ((k_n - 1.0) / (k_n + 1.0));
  const auto fresnel = [f0](double c) { return f0 + (1.0 - f0) * std::pow(1.0 - c, 5.0); };
  // The beam under the surface: Snell's cosine with the vertical.
  const double cos_l = std::sqrt(1.0 - (cos_e / k_n) * (cos_e / k_n));
  const ref::Dvec3 sigma = ref::dvec3(clear.absorption);
  // The bed's albedo: the shallow colour under standing water, Lekner and Dorf's a / (n^2 (1 - r_i
  // a)) with the top's two transmissions left to the surface, which this case counts by hand
  // (W164; held by wet_ground's own cases). The pool's top is whole, so no angle enters it.
  namespace wet = gfx::wet_reference;
  const ref::Dvec3 bed{wet::bed_of_dry(static_cast<double>(pool.shallow.x), 1.0, 1.0),
                       wet::bed_of_dry(static_cast<double>(pool.shallow.y), 1.0, 1.0),
                       wet::bed_of_dry(static_cast<double>(pool.shallow.z), 1.0, 1.0)};
  // The irradiance on the level bed: E sin e through the surface and down d / cos θl.
  const double on_bed = k_sun * sin_e * (1.0 - fresnel(sin_e));
  // What the shader drew before R277: the beam's normal illuminance taken as already inside.
  const double on_bed_unmended = k_sun * (1.0 - fresnel(sin_e)) * cos_l;
  const ref::Dvec3 eye_d = ref::dvec3(eye);
  int worst = 0;
  u32 compared = 0;
  int apart = 255;  // the fewest codes between the two predictions on any channel
  double got_sum[3] = {};
  double expect_sum[3] = {};
  for (u32 y = 0; y < k_size; ++y) {
    for (u32 x = 0; x < k_size; ++x) {
      const ref::Dvec3 dir = ref::pixel_direction(
          eye_d, ref::dvec3(target), ref::dvec3(view_up), static_cast<double>(fov_y), 1.0, k_size,
          k_size, static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5);
      const ref::Dvec3 p = eye_d + dir * (-eye_d.y / dir.y);
      if (std::abs(p.x) > 4.7 || std::abs(p.z) > 4.7) continue;
      const double cos_i = -dir.y;
      const double cos_t = std::sqrt(1.0 - (1.0 - cos_i * cos_i) / (k_n * k_n));
      const double out = 1.0 - fresnel(cos_i);
      const double c_down[3] = {sigma.x, sigma.y, sigma.z};
      const double albedo[3] = {bed.x, bed.y, bed.z};
      const u8* got = static_cast<const u8*>(host_color.mapped) + (u64{y} * k_size + x) * 4;
      for (u32 c = 0; c < 3; ++c) {
        const double through =
            std::exp(-c_down[c] * k_depth / cos_l) * std::exp(-c_down[c] * k_depth / cos_t) * out;
        const double radiance = albedo[c] / ref::k_pi * on_bed * through;
        const double radiance_unmended = albedo[c] / ref::k_pi * on_bed_unmended * through;
        const u8 expect = ref::display(radiance);
        worst = std::max(worst, std::abs(int{got[c]} - int{expect}));
        apart = std::min(apart, int{ref::display(radiance_unmended)} - int{expect});
        got_sum[c] += static_cast<double>(got[c]);
        expect_sum[c] += static_cast<double>(expect);
      }
      ++compared;
    }
  }
  const double n_px = std::max(1.0, static_cast<double>(compared));
  MESSAGE("the sun under a centimetre of water at 30 degrees: worst "
          << worst << " of 255 over " << compared << " pixels; mean drawn " << got_sum[0] / n_px
          << ", " << got_sum[1] / n_px << ", " << got_sum[2] / n_px << " against the physics' "
          << expect_sum[0] / n_px << ", " << expect_sum[1] / n_px << ", " << expect_sum[2] / n_px
          << "; cos(theta_l) / sin(e) " << cos_l / sin_e << "; the unmended prediction " << apart
          << " codes or more off it (" << std::string(raster.name()) << " path)");
  CHECK(compared > 10000);
  CHECK(apart > 4);
  CHECK(worst <= 2);

  graph.reset();
  gfx::destroy_pipeline(device, resolve_pipeline);
  raster.destroy(device);
  gfx::destroy_shader_module(device, resolve_module);
  bindless.destroy();
  scene.destroy(device);
  for (gfx::BufferResource* b : {&host_color, &params, &vis, &attributes, &cluster_materials,
                                 &materials, &triangles, &clusters}) {
    gfx::destroy_buffer(device, *b);
  }
  frames.destroy();
  device.destroy();
}

// **A body drawn from a live state** (gfx::k_material_water_live; water.md, "A body drawn from the
// live state"; roadmap R265). The pool stands a live body's mesh on the state's surface; the branch
// then takes the depth from that surface's height over the ground (here the vertex's still depth,
// UV.y, lifted by the pixel's height over the level) and the normal from the surface's own (the
// vertices', which the pool writes), with no sines: the material keeps a wind's waves, and a pixel
// that read them would miss the reference by far more than its tolerance. The quad leans so its
// water runs from 8 cm deep through a film to nothing, over a bed that stays wet: the film fades
// to the bed over its last 3 cm with no edge, and every pixel is held to the reference's volume.
// The harness, at a sun of `k_sun`: overhead at the surface's mirror (the glitter's peak, the first
// case) or, with `low_sun`, 20 degrees up and away from it, where the bared bed's sunlit form
// shows. At `shore_fade` `mirror` (W375) the first comparison's film is the last 2 mm and not 3 cm.
static void check_live_body(double k_sun, bool low_sun,
                            u32 shore_fade = gfx::k_water_shore_fade_baked) {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  // The still depth every vertex carries (a half's exact value) and the lean, metres a metre of x:
  // the depth is 0 at x = -1.25 m and 3 cm, the film's end, at x = 1.15 m.
  constexpr f32 k_still = 0.015625f;
  constexpr f32 k_lean = 0.0125f;
  constexpr double k_film = 0.03;  // water.slang's k_channel_shore_depth (S108)
  const Vec3 positions[4] = {Vec3{-5.0f, -5.0f * k_lean, -5.0f}, Vec3{5.0f, 5.0f * k_lean, -5.0f},
                             Vec3{5.0f, 5.0f * k_lean, 5.0f}, Vec3{-5.0f, -5.0f * k_lean, 5.0f}};
  const u32 indices[6] = {0, 2, 1, 0, 3, 2};
  // The surface's normal as the pool would write it, on purpose not the quad's own facing.
  const ref::Dvec3 n_ref = ref::normalize(ref::Dvec3{0.05, 1.0, 0.02});
  const Vec3 n_f{static_cast<f32>(n_ref.x), static_cast<f32>(n_ref.y), static_cast<f32>(n_ref.z)};
  const Vec3 normals[4] = {n_f, n_f, n_f, n_f};
  const Vec2 uvs[4] = {Vec2{1.0f, k_still}, Vec2{1.0f, k_still}, Vec2{1.0f, k_still},
                       Vec2{1.0f, k_still}};
  geometry::ClusterMesh mesh;
  {
    geometry::AttributeSource source;
    source.normals = normals;
    source.uvs = uvs;
    REQUIRE(geometry::build_clusters(positions, indices, geometry::ClusterBuildOptions{}, mesh,
                                     &error, source));
  }
  REQUIRE(mesh.clusters.size() == 1);

  // A live body at roughness 0.1, its wind's waves left in the material (which it must not read).
  gfx::WaterShading still;
  still.shallow = Vec3{0.30f, 0.55f, 0.50f};
  still.deep = Vec3{0.02f, 0.06f, 0.08f};
  still.roughness = 0.1f;
  still.depth_fade_m = 2.0f;
  still.wave_amplitude_m = 0.05f;
  still.shore_m = 2.0f;  // a still body's fade over its outline, which a live body does not take
  still.seed = 9;
  gfx::WaterOptics clear;
  clear.turbidity = 0.3f;
  clear.ground = 2;
  gfx::ResolveMaterial material_table[3];
  gfx::set_water_material(material_table[0], still);
  material_table[0].flags |= gfx::k_material_water_live;
  gfx::set_water_optics(material_table[0], material_table[1], clear);
  material_table[2].albedo = Vec4{0.55f, 0.45f, 0.32f, 0.9f};
  const u32 material_index[1] = {0};

  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  gfx::BufferResource clusters;
  gfx::BufferResource triangles;
  gfx::BufferResource attributes;
  gfx::BufferResource materials;
  gfx::BufferResource cluster_materials;
  gfx_test::SingleInstance scene;
  REQUIRE(gfx::upload_buffer(device, mesh.clusters.data(), sizeof(geometry::ClusterDesc), k_storage,
                             clusters, &error));
  REQUIRE(scene.create(device, mesh, 1, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.triangles.data(), mesh.triangles.size() * sizeof(u32),
                             k_storage, triangles, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.attributes.data(),
                             mesh.attributes.size() * sizeof(geometry::VertexAttributes), k_storage,
                             attributes, &error));
  REQUIRE(gfx::upload_buffer(device, material_table, sizeof(material_table), k_storage, materials,
                             &error));
  REQUIRE(gfx::upload_buffer(device, material_index, sizeof(material_index), k_storage,
                             cluster_materials, &error));

  const Vec3 eye{0.0f, 600.0f, 0.0f};
  const Vec3 target{};
  const Vec3 view_up{0.0f, 0.0f, -1.0f};
  const f32 fov_y = radians(1.0f);
  const Mat4 view_proj = perspective_reversed_z(fov_y, 1.0f, 0.1f) * look_at(eye, target, view_up);
  gfx::BufferResource vis;
  gfx::BufferResource params;
  gfx::BufferResource host_color;
  REQUIRE(gfx::create_buffer(
      device, u64{k_size} * k_size * sizeof(u64),
      k_storage | gfx::BufferUsage::ShaderDeviceAddress | gfx::BufferUsage::TransferDst, false, vis,
      &error));
  REQUIRE(gfx::create_buffer(device, sizeof(gfx::ResolveParams),
                             k_storage | gfx::BufferUsage::ShaderDeviceAddress, true, params,
                             &error));
  REQUIRE(gfx::create_buffer(device, u64{k_size} * k_size * 4, gfx::BufferUsage::TransferDst, true,
                             host_color, &error));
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
  gfx::GraphicsPipelineDesc resolve_desc;
  if (shore_fade != gfx::k_water_shore_fade_baked)
    resolve_desc.specialization.set(gfx::k_spec_water_shore_fade, shore_fade);
  resolve_desc.vertex = resolve_module;
  resolve_desc.vertex_entry = "vs_fullscreen";
  resolve_desc.fragment = resolve_module;
  resolve_desc.fragment_entry = "fs_resolve";
  resolve_desc.layout = bindless.pipeline_layout();
  resolve_desc.color_format = gfx::Format::R8G8B8A8Unorm;
  gfx::PipelineHandle resolve_pipeline = {};
  REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, resolve_desc, resolve_pipeline, &error),
                  error);

  gfx::ClusterDrawParams draw{};
  draw.view_proj = view_proj;
  draw.clusters = clusters.address;
  draw.mesh = scene.meshes.address;
  draw.instances = scene.instances.address;
  draw.triangles = triangles.address;
  draw.visibility = vis.address;
  draw.extent = gfx::draw_extent(k_size, k_size);

  // The sun where the eye overhead sees its mirror in the surface's normal: the glitter's peak,
  // which any other normal (a wave's) moves off by many times the lobe's width.
  const ref::Dvec3 up_d{0.0, 1.0, 0.0};
  const ref::Dvec3 sun_ref = low_sun ? ref::normalize(ref::Dvec3{0.9397, 0.3420, 0.0})
                                     : ref::normalize(n_ref * (2.0 * ref::dot(n_ref, up_d)) - up_d);
  auto* block = static_cast<gfx::ResolveParams*>(params.mapped);
  *block = gfx::ResolveParams{};
  block->sky = Vec4{0.0f, 0.0f, 0.0f, 1.0f};
  block->sun = Vec4{static_cast<f32>(sun_ref.x), static_cast<f32>(sun_ref.y),
                    static_cast<f32>(sun_ref.z), static_cast<f32>(k_sun)};
  block->camera = Vec4{eye, 0.0f};
  block->view_proj = view_proj;
  block->visibility = vis.address;
  block->clusters = clusters.address;
  block->mesh = scene.meshes.address;
  block->instances = scene.instances.address;
  block->triangles = triangles.address;
  block->materials = materials.address;
  block->cluster_materials = cluster_materials.address;
  block->attributes = attributes.address;
  block->width = k_size;
  block->height = k_size;
  const u64 block_address = params.address;

  gfx::RenderGraph graph(device);
  const gfx::RgBuffer rg_vis = graph.import_buffer("vis", vis);
  const gfx::RgBuffer rg_host = graph.import_buffer("host", host_color);
  const gfx::RgImage target_image = graph.create_image(
      "resolved", {k_size, k_size, gfx::Format::R8G8B8A8Unorm,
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
        b.render_area(k_size, k_size);
        b.write(rg_vis, gfx::Access::FragmentReadWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) { raster.draw(cb, bindless, draw, 1); });
  graph.add_pass(
      "resolve", gfx::PassKind::Raster,
      [&](gfx::PassBuilder& b) {
        gfx::ClearColor clear_color{};
        b.color_attachment(target_image, gfx::LoadOp::Clear, clear_color);
        b.read(rg_vis, gfx::Access::FragmentRead);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        cb.bind_pipeline(gfx::BindPoint::Graphics, resolve_pipeline);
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
        region.imageExtent = {k_size, k_size, 1};
        vkCmdCopyImageToBuffer(gfx::vk::native(cb), gfx::vk::native(g.image(target_image).image),
                               gfx::vk::native(g.image_layout(target_image)),
                               gfx::vk::native(host_color.buffer), 1, &region);
      });
  REQUIRE_MESSAGE(graph.compile(&error), error);
  gfx::CommandList commands = frames.begin_frame();
  graph.execute(commands);
  REQUIRE(frames.wait(frames.end_frame()));

  // The reference, a pixel at a time: the view ray meets the quad's plane; the depth is the still
  // depth plus the height there, never below nothing; the film's share of the surface is its depth
  // over 3 cm; the bed under any of it, and where none is left, wet.
  const wref::Params w = wref::params_of(material_table[0]);
  const wref::Optics o = wref::optics_of(material_table[1]);
  const ref::Dvec3 sand = ref::dvec3(material_table[2].albedo);
  // W164: the film's top is the tier's in its share, `edge`, and the bed's own at the sun's and
  // the view's angles in the rest, down to the bed with no water left, ground in air.
  namespace wet = gfx::wet_reference;
  const ref::Dvec3 eye_d = ref::dvec3(eye);
  const ref::Dvec3 p0 = ref::dvec3(positions[0]);
  const ref::Dvec3 plane =
      ref::normalize(ref::cross(ref::dvec3(positions[3]) - p0, ref::dvec3(positions[1]) - p0));
  int worst = 0;
  int ramp_worst = 0;
  int ramp_past = 0;
  u32 ramped = 0;
  // Half a step of the mesh's grid, and two of a float's at the eye's 600 m, where the point is
  // rebuilt: 0.2 mm, a tenth of the ramp.
  const double depth_error = 0.5 * static_cast<double>(mesh.quant_scale) + 2.0 * 6.103515625e-5;
  u32 compared = 0;
  u32 dry = 0;
  u32 film = 0;
  u32 deep = 0;
  for (u32 y = 0; y < k_size; ++y) {
    for (u32 x = 0; x < k_size; ++x) {
      const ref::Dvec3 dir = ref::pixel_direction(
          eye_d, ref::dvec3(target), ref::dvec3(view_up), static_cast<double>(fov_y), 1.0, k_size,
          k_size, static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5);
      const double t = ref::dot(p0 - eye_d, plane) / ref::dot(dir, plane);
      const ref::Dvec3 p = eye_d + dir * t;
      // Clear of the quad's outline by 0.3 m, so no pixel is part water and part nothing.
      if (std::abs(p.x) > 4.7 || std::abs(p.z) > 4.7) continue;
      const double depth = std::max(static_cast<double>(k_still) + p.y, 0.0);
      const ref::Dvec3 v = ref::normalize(eye_d - p);
      struct Codes {
        int c[3];
      };
      const auto codes_at = [&](double d) {
        const double edge = shore_fade == gfx::k_water_shore_fade_mirror
                                ? wref::live_film(d)
                                : std::clamp(d / k_film, 0.0, 1.0);
        const wref::Path path = wref::path(n_ref, v, d, 0.0, 0.0);
        const double cos_view = std::max(v.y, ref::k_min_n_dot_v);
        const ref::Dvec3 bed{wet::bed_of_dry(sand.x, edge, cos_view),
                             wet::bed_of_dry(sand.y, edge, cos_view),
                             wet::bed_of_dry(sand.z, edge, cos_view)};
        const ref::Dvec3 under = wref::volume(o, path, up_d, bed, sun_ref, ref::splat(k_sun), 1.0,
                                              1.0, ref::splat(0.0), edge);
        const ref::Dvec3 linear = wref::radiance_volume(w, n_ref, v, edge * w.shore, sun_ref,
                                                        ref::splat(k_sun), ref::splat(0.0), under);
        return Codes{{int{ref::display(linear.x)}, int{ref::display(linear.y)},
                      int{ref::display(linear.z)}}};
      };
      const Codes expect = codes_at(depth);
      const u8* got = static_cast<const u8*>(host_color.mapped) + (u64{y} * k_size + x) * 4;
      // `mirror`'s ramp is 1.9 mm of depth, which here is a height off the mesh's 16-bit grid seen
      // from 600 m, good to `depth_error` and not to a code at the glitter's peak: so on the ramp a
      // pixel is held to the codes the reference takes over the depths it may have been drawn at,
      // within the same 2, and its distance from the one at its own depth is printed.
      const bool ramp = shore_fade == gfx::k_water_shore_fade_mirror && depth > 0.0 &&
                        depth < wref::k_live_film_m + depth_error;
      if (ramp) {
        const Codes less = codes_at(std::max(depth - depth_error, 0.0));
        const Codes more = codes_at(depth + depth_error);
        for (u32 c = 0; c < 3; ++c) {
          const int low = std::min({less.c[c], expect.c[c], more.c[c]});
          const int high = std::max({less.c[c], expect.c[c], more.c[c]});
          ramp_worst = std::max(ramp_worst, std::abs(int{got[c]} - expect.c[c]));
          ramp_past = std::max({ramp_past, low - int{got[c]}, int{got[c]} - high});
        }
        ++ramped;
      } else {
        for (u32 c = 0; c < 3; ++c)
          worst = std::max(worst, std::abs(int{got[c]} - expect.c[c]));
      }
      ++compared;
      if (depth <= 0.0) {
        ++dry;
      } else if (depth < k_film) {
        ++film;
      } else {
        ++deep;
      }
    }
  }
  MESSAGE("the live body at a sun of "
          << k_sun << ": worst " << worst << " of 255 against the reference over " << compared
          << " pixels (" << dry << " bed, " << film << " film, " << deep << " deeper; "
          << std::string(raster.name()) << " path); shore fade " << shore_fade << ", " << ramped
          << " of them on the 2 mm ramp, off by " << ramp_worst << " and past the codes within "
          << depth_error * 1000.0 << " mm of their depth by " << ramp_past);
  CHECK(compared > 10000);
  CHECK(dry > 1000);
  CHECK(film > 1000);
  CHECK(film > ramped + 1000);
  CHECK(deep > 1000);
  CHECK(worst <= 2);
  if (shore_fade == gfx::k_water_shore_fade_mirror) CHECK(ramped > 200);
  CHECK(ramp_past <= 2);

  // **The same body as a scene with a live grid draws it** (R273; water.md, "Thin live water on
  // the ground"): the pipeline with `k_resolve_diagnose_water_live` and the body's grid named, its
  // state the still depth plus the height at every cell's centre. The depth at a pixel is then the
  // state's, bilinear between the centres (`water_ref::live_sample`), and the surface fades in over
  // the film's 0.1 to 2 mm (`water_ref::live_film`) in place of the 3 cm above; within the same 2
  // of 255. **Its normal is the state's surface's slope** (R273, 2026-12-10), here k_lean along x,
  // the cell centres' own slopes interpolated since 2026-12-11 (one-sided where the front leaves a
  // neighbour dry), and not the vertices' `n_ref`, which leans the other way: a pixel shaded by
  // the mesh's normal moves the sun's glitter by many times the lobe. The pipeline without the
  // switch, above, is what a scene with no live grid would draw. **Run again with the grid's
  // Manning's n 0.012** (R273, 2026-12-16; water.slang, `water_live_dropped`), the water runs down
  // the lean at a Froude number from under 1 in the thinnest film to 2 at 8 cm, and every pixel is
  // the reference with the flow's variance joined to the lobe, within the same 2 of 255, and the
  // picture is not the one with no n, which is the body's own lobe. **And with the flow's detail**
  // (R274; water.md, "The flow's own surface"): `running` m/s of depth-mean velocity in the state's
  // momenta and `gfx::k_spec_water_live_detail` on, every pixel is the reference with the ripples
  // in its normal and what they draw out of the lobe, by the footprint of the drawn plane.
  constexpr u32 k_cells = 40;
  constexpr f32 k_cell = 0.25f;
  const auto live_run = [&](f32 manning, std::vector<u8>& picture, f32 running = 0.0f) {
    const bool detailed = running > 0.0f;
    constexpr f32 k_detail_time = 0.37f;
    gfx::WaterLiveGrid grid{};
    grid.manning_n = manning;
    grid.nx = k_cells;
    grid.ny = k_cells;
    grid.cell_m = k_cell;
    grid.origin_x = -5.0f;
    grid.origin_z = -5.0f;
    grid.dry_depth_m = 1.0e-9f;
    grid.instance = 0;
    grid.material = 0;
    std::vector<f32> depths(k_cells * k_cells);
    std::vector<f32> beds(k_cells * k_cells, 0.0f);
    for (u32 z = 0; z < k_cells; ++z) {
      for (u32 x = 0; x < k_cells; ++x) {
        const f32 xc = -5.0f + k_cell * (static_cast<f32>(x) + 0.5f);
        depths[z * k_cells + x] = std::max(k_still + k_lean * xc, 0.0f);
      }
    }
    // The state's planes: the depths, and behind them the momenta where the detail reads them, down
    // the lean and a little across it.
    std::vector<f32> planes = depths;
    if (detailed) {
      for (const f32 speed : {-0.8f * running, 0.6f * running})
        for (const f32 h : depths)
          planes.push_back(h * speed);
    }
    gfx::BufferResource state;
    gfx::BufferResource bed_heights;
    gfx::BufferResource grids;
    REQUIRE(gfx::upload_buffer(device, planes.data(), planes.size() * sizeof(f32), k_storage, state,
                               &error));
    REQUIRE(gfx::upload_buffer(device, beds.data(), beds.size() * sizeof(f32), k_storage,
                               bed_heights, &error));
    grid.state = state.address;
    grid.bed = bed_heights.address;
    REQUIRE(gfx::upload_buffer(device, &grid, sizeof(grid), k_storage, grids, &error));
    resolve_desc.specialization.set(gfx::k_spec_resolve_diagnose,
                                    gfx::k_resolve_diagnose_water_live);
    gfx::GraphicsPipelineDesc live_desc = resolve_desc;
    if (detailed) live_desc.specialization.set(gfx::k_spec_water_live_detail, 1u);
    gfx::PipelineHandle live_pipeline = {};
    REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, live_desc, live_pipeline, &error),
                    error);
    block->water_live = grids.address;
    block->water_live_count = 1;
    block->water_time_s = detailed ? k_detail_time : 0.0f;
    gfx::RenderGraph live_graph(device);
    const gfx::RgBuffer live_vis = live_graph.import_buffer("vis", vis);
    const gfx::RgBuffer live_host = live_graph.import_buffer("host", host_color);
    const gfx::RgImage live_target = live_graph.create_image(
        "resolved", {k_size, k_size, gfx::Format::R8G8B8A8Unorm,
                     gfx::ImageUsage::ColorAttachment | gfx::ImageUsage::TransferSrc});
    live_graph.add_pass(
        "resolve", gfx::PassKind::Raster,
        [&](gfx::PassBuilder& b) {
          gfx::ClearColor clear_color{};
          b.color_attachment(live_target, gfx::LoadOp::Clear, clear_color);
          b.read(live_vis, gfx::Access::FragmentRead);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Graphics, live_pipeline);
          bindless.bind(cb, gfx::BindPoint::Graphics);
          cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0, sizeof(u64),
                            &block_address);
          cb.draw(3, 1, 0, 0);
        });
    live_graph.add_pass(
        "readback", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(live_target, gfx::Access::TransferRead);
          b.write(live_host, gfx::Access::TransferWrite);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph& g) {
          VkBufferImageCopy region{};
          region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
          region.imageExtent = {k_size, k_size, 1};
          vkCmdCopyImageToBuffer(gfx::vk::native(cb), gfx::vk::native(g.image(live_target).image),
                                 gfx::vk::native(g.image_layout(live_target)),
                                 gfx::vk::native(host_color.buffer), 1, &region);
        });
    REQUIRE_MESSAGE(live_graph.compile(&error), error);
    gfx::CommandList live_commands = frames.begin_frame();
    live_graph.execute(live_commands);
    REQUIRE(frames.wait(frames.end_frame()));
    int live_worst = 0;
    u32 live_compared = 0;
    u32 live_dry = 0;
    u32 thin = 0;
    u32 live_deep = 0;
    u32 live_rippled = 0;  // pixels whose detail tilts the surface at all (R274)
    // Where the view ray through a place of the screen meets the drawn plane.
    const auto on_drawn = [&](double sx, double sy) {
      const ref::Dvec3 dir = ref::pixel_direction(eye_d, ref::dvec3(target), ref::dvec3(view_up),
                                                  static_cast<double>(fov_y), 1.0, k_size, k_size,
                                                  sx, sy);
      return eye_d + dir * (ref::dot(p0 - eye_d, plane) / ref::dot(dir, plane));
    };
    for (u32 y = 0; y < k_size; ++y) {
      for (u32 x = 0; x < k_size; ++x) {
        const double sx = static_cast<double>(x) + 0.5;
        const double sy = static_cast<double>(y) + 0.5;
        const ref::Dvec3 p = on_drawn(sx, sy);
        if (std::abs(p.x) > 4.7 || std::abs(p.z) > 4.7) continue;
        const wref::LiveSample a = wref::live_sample(grid, depths.data(), beds.data(), p.x, p.z);
        REQUIRE(a.inside);
        const double depth = a.depth;
        // R274's detail, by the larger of the point's two screen gradients on the drawn plane.
        wref::LiveDetail detail;
        detail.dropped = wref::live_dropped(grid, a.depth, a.slope_x, a.slope_z);
        if (detailed) {
          const ref::Dvec3 dx = on_drawn(sx + 0.5, sy) - on_drawn(sx - 0.5, sy);
          const ref::Dvec3 dy = on_drawn(sx, sy + 0.5) - on_drawn(sx, sy - 0.5);
          detail = wref::live_detail(wref::live_flow(grid, planes.data(), p.x, p.z),
                                     static_cast<double>(k_cell), p.x, p.z,
                                     static_cast<double>(k_detail_time),
                                     std::sqrt(std::max(ref::dot(dx, dx), ref::dot(dy, dy))),
                                     false);
          if (wref::length2(detail.slope()) > 0.0) ++live_rippled;
        }
        // The normal is the state's surface's own (R273, 2026-12-10), not the mesh's `n_ref`.
        const ref::Dvec3 n_live = ref::normalize(ref::Dvec3{
            -(a.slope_x + detail.slope().x), 1.0, -(a.slope_z + detail.slope().z)});
        const ref::Dvec3 v = ref::normalize(eye_d - p);
        const wref::Path path = wref::path(n_live, v, depth, 0.0, 0.0);
        // W164: the tier's top in its share, the live film's, and the bed's own in the rest, as
        // the first comparison above takes them.
        const double live_edge = wref::live_film(depth);
        const double cos_view = std::max(v.y, ref::k_min_n_dot_v);
        const ref::Dvec3 bed{wet::bed_of_dry(sand.x, live_edge, cos_view),
                             wet::bed_of_dry(sand.y, live_edge, cos_view),
                             wet::bed_of_dry(sand.z, live_edge, cos_view)};
        const ref::Dvec3 under = wref::volume(o, path, up_d, bed, sun_ref, ref::splat(k_sun), 1.0,
                                              1.0, ref::splat(0.0), live_edge);
        wref::Params w_flow = w;
        w_flow.roughness = wref::roughness_with(w.roughness, detail.dropped);
        const ref::Dvec3 linear =
            wref::radiance_volume(w_flow, n_live, v, wref::live_film(depth) * w.shore, sun_ref,
                                  ref::splat(k_sun), ref::splat(0.0), under);
        const u8 expect[3] = {ref::display(linear.x), ref::display(linear.y),
                              ref::display(linear.z)};
        const u8* got = static_cast<const u8*>(host_color.mapped) + (u64{y} * k_size + x) * 4;
        for (u32 c = 0; c < 3; ++c)
          live_worst = std::max(live_worst, std::abs(int{got[c]} - int{expect[c]}));
        ++live_compared;
        if (depth <= 0.0) {
          ++live_dry;
        } else if (depth < wref::k_live_film_m) {
          ++thin;
        } else {
          ++live_deep;
        }
      }
    }
    MESSAGE("the live body with its grid read, Manning's n "
            << manning << ": worst " << live_worst << " of 255 over " << live_compared
            << " pixels (" << live_dry << " bed, " << thin << " under the film's 2 mm, "
            << live_deep << " deeper, " << live_rippled << " rippled at " << running << " m/s)");
    if (detailed) CHECK(live_rippled > 1000);
    CHECK(live_compared > 10000);
    CHECK(live_dry > 1000);
    CHECK(thin > 100);
    CHECK(live_deep > 1000);
    CHECK(live_worst <= 2);
    const u8* bytes = static_cast<const u8*>(host_color.mapped);
    picture.assign(bytes, bytes + u64{k_size} * k_size * 4);
    live_graph.reset();
    gfx::destroy_pipeline(device, live_pipeline);
    for (gfx::BufferResource* b : {&grids, &bed_heights, &state})
      gfx::destroy_buffer(device, *b);
  };
  std::vector<u8> still_lobe;
  std::vector<u8> flow_lobe;
  live_run(0.0f, still_lobe);
  live_run(0.012f, flow_lobe);
  const bool lobes_differ = still_lobe != flow_lobe;
  CHECK(lobes_differ);
  std::vector<u8> detail;
  live_run(0.012f, detail, 0.7f);
  const bool detail_differs = detail != flow_lobe;
  CHECK(detail_differs);

  graph.reset();
  gfx::destroy_pipeline(device, resolve_pipeline);
  raster.destroy(device);
  gfx::destroy_shader_module(device, resolve_module);
  bindless.destroy();
  scene.destroy(device);
  for (gfx::BufferResource* b : {&host_color, &params, &vis, &attributes, &cluster_materials,
                                 &materials, &triangles, &clusters}) {
    gfx::destroy_buffer(device, *b);
  }
  frames.destroy();
  device.destroy();
}

TEST_CASE("material resolve: a live body is shaded by its lifted surface's depth and normal") {
  check_live_body(0.05, false);
}

// The same at `renderer.water.shore_fade` `mirror` (W375; water.md, "The shore"), within the same 2
// of 255: a frame that reads no film draws the top by the film's 2 mm too, where the default's 3 cm
// would halve the sun's peak a centimetre and a half deep; a frame that reads it draws as it did.
TEST_CASE("material resolve: a live body keeps its mirror to the film's depth (W375)") {
  check_live_body(0.05, false, gfx::k_water_shore_fade_mirror);
}

// **The bared bed in the sun** (W164; water.md, "One count of the top"): the same body under a sun
// of 15 at 20 degrees, where the bared bed (no depth, a whole film: the live arm's wetness) is
// filmed ground in air — its albedo carrying the way out at the bed's normal and the diffuse way
// in, the sun's beam its own (1 - F(sun)) over (1 - r_e) — and the film fades to it over its last
// 3 cm. Held to the same 2 of 255. The codes, derived: the sand's red 0.55 wet is 0.55 x 0.6642
// (Lekner and Dorf) x 1.049 (the film's top seen from straight above) = 0.383, lit by
// 15 x 0.859 (1 - F at sin 20 degrees) x 0.342 / 0.934 / pi = 1.501, so 0.575 linear, code 198
// through `display`'s 2.2 power (green 0.443, code 176; blue 0.292, code 146). A bared bottom
// drawn with the factor's own top is 1 / 1.049 of that, a code times 1 - 1.049^(-1 / 2.2) =
// 0.0215: 4.3 codes in red, 3.8 in green, 3.1 in blue, so the case goes red on it at twice its
// bound in red. Nothing clips, which is what bounds the sun: the quad is wet throughout and its
// brightest pixel is the bed under the deepest water, 0.55 x 0.6642 x 1.146 x 15 x 0.859 x 0.342
// / pi = 0.59 linear before 8 cm of clear water dims it and adds its own scattered light (the
// fade between is flat, so no film pixel is brighter); the sky is black, so the mirrors add
// nothing, and the water's glint, 35 degrees off a near-level normal at roughness 0.1, adds
// under 1e-3.
TEST_CASE("material resolve: a live body's bared bed is filmed ground in the sun") {
  check_live_body(15.0, true);
}

// **Thin live water drawn as wet ground** (R273; water.md, "Thin live water on the ground";
// docs/experiments/live-water-surface-grounding.md, "What each reader of a live body reads"). A
// ground quad leaning 0.1 m a metre towards a sun 16.7° up, under a live grid whose state holds
// nothing over its near rows, a ramp to 3 mm, and 3 mm over the rest (the film is whole from 2 mm;
// 3 mm keeps it whole under the 16-bit grid's step in the drawn plane's height). Where it is whole
// the ground's own pixel is the body's sheet over the ground wetted to saturation 1
// (`water_live_wetness`, `water_sheet_over_ground`), its surface the state's slope, held to the
// reference in double within 2 of 255; where the state is dry, and on a bank whose cells hold
// 3 mm but whose state's surface stands half a metre under the drawn ground, the pixels are the
// bytes the frame draws with the reading taken out (no grid named); with the reading taken out the
// sheet's pixels are dry ground, which differs; and a pipeline without the switch
// (`k_resolve_diagnose_water_live`) draws the same bytes with the grid named and without. The
// worked figure of the grounding (0.47 of the dry soil's brightness since W164 counted the water's
// top once, 0.42 before, for a whole film over level soil at that sun, before the film's
// reflection of the sky) is held only as the reference's own
// sum at the worked sky and view, within a hundredth: the drawn quad leans and is seen from
// overhead under no sky, so its ratio is another. The soil's albedo, 0.0789, is the one at which
// the engine's wet factor is the grounding's 0.51.
TEST_CASE("material resolve: thin live water is drawn on the ground's pixels as wet ground") {
  namespace wet = gfx::wet_reference;
  constexpr double k_elevation = 16.7 * 3.14159265358979323846 / 180.0;
  {
    // The worked sum on level soil (the grounding's "What it does to a film"): a soil whose wet
    // factor is 0.51, E = 1, the sky's light 0.0425 of it, the view 60° from the vertical across
    // the sun's plane, no reflection of the sky.
    // The bed under the sheet is the factor with its top taken off (W164, `wet_ground_untop`):
    // the sheet's water draws the top.
    const double a = 0.0789;
    const double factor = wet::albedo(a, 1.0, 0.5, 1.0);
    const ref::Dvec3 wetted = ref::splat(wet::untop_of(factor, 1.0));
    const ref::Dvec3 sun{-std::cos(k_elevation), std::sin(k_elevation), 0.0};
    const ref::Dvec3 up{0.0, 1.0, 0.0};
    const ref::Dvec3 v{0.0, std::cos(60.0 * 3.14159265358979323846 / 180.0),
                       std::sin(60.0 * 3.14159265358979323846 / 180.0)};
    gfx::ResolveMaterial body;
    gfx::WaterShading shading;
    shading.roughness = 0.06f;
    gfx::set_water_material(body, shading);
    wref::Params w = wref::params_of(body);
    w.roughness = wref::roughness_with(w.roughness, 0.0);
    wref::Optics clear;
    clear.extinction = ref::splat(0.0);
    clear.scattering = ref::splat(0.0);
    clear.transmission = 1.0;
    const double sky = 0.0425;
    const ref::Dvec3 sheet = wref::sheet_over_ground(
        w, clear, v, up, up, wetted, sun, ref::splat(1.0), 1.0, ref::splat(sky), ref::splat(0.0));
    const double dry = (a / ref::k_pi) * std::sin(k_elevation) + a * sky;
    const double share = sheet.x / dry;
    // W164 (2026-12-18): the grounding's sum, 0.51 x (0.8 x 0.0914 + 0.98 x 0.0425) x 0.949 =
    // 0.0556, counted the water's top twice (the factor already holds its two transmissions), which
    // W164 removes: counted once it is 0.51 x 1.146321 x (0.8 x 0.0914 + 0.934 x 0.0425) x 0.949 =
    // 0.0626 against 0.1339, 0.4675, where the reference read 0.467561 at its first run.
    constexpr double k_counted_once =
        0.51 * 1.146321 * (0.8 * 0.0914 + 0.934 * 0.0425) * 0.949 / 0.1339;
    MESSAGE("the worked film: wet factor " << factor / a << ", " << share
                                           << " of the dry soil (the grounding's counted once, "
                                           << k_counted_once << ")");
    CHECK(std::abs(factor / a - 0.51) < 0.005);
    CHECK(std::abs(share - k_counted_once) < 0.01);
  }

  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  constexpr double k_sun = 3.0;
  constexpr f32 k_lean = 0.1f;
  const Vec3 positions[4] = {Vec3{-5.0f, -5.0f * k_lean, -5.0f}, Vec3{5.0f, 5.0f * k_lean, -5.0f},
                             Vec3{5.0f, 5.0f * k_lean, 5.0f}, Vec3{-5.0f, -5.0f * k_lean, 5.0f}};
  const u32 indices[6] = {0, 2, 1, 0, 3, 2};
  const ref::Dvec3 n_ground = ref::normalize(ref::Dvec3{-static_cast<double>(k_lean), 1.0, 0.0});
  const Vec3 n_f{static_cast<f32>(n_ground.x), static_cast<f32>(n_ground.y),
                 static_cast<f32>(n_ground.z)};
  const Vec3 normals[4] = {n_f, n_f, n_f, n_f};
  const Vec2 uvs[4] = {Vec2{0.0f, 0.0f}, Vec2{0.0f, 0.0f}, Vec2{0.0f, 0.0f}, Vec2{0.0f, 0.0f}};
  geometry::ClusterMesh mesh;
  {
    geometry::AttributeSource source;
    source.normals = normals;
    source.uvs = uvs;
    REQUIRE(geometry::build_clusters(positions, indices, geometry::ClusterBuildOptions{}, mesh,
                                     &error, source));
  }
  REQUIRE(mesh.clusters.size() == 1);

  // The ground (its one cluster's material), the live body's water and its optics.
  gfx::WaterShading still;
  still.shallow = Vec3{0.30f, 0.55f, 0.50f};
  still.deep = Vec3{0.02f, 0.06f, 0.08f};
  still.roughness = 0.06f;
  still.depth_fade_m = 1.0f;
  gfx::WaterOptics clear;
  clear.turbidity = 0.3f;
  gfx::ResolveMaterial material_table[3];
  material_table[0].albedo = Vec4{0.55f, 0.45f, 0.32f, 0.9f};
  gfx::set_water_material(material_table[1], still);
  material_table[1].flags |= gfx::k_material_water_live;
  gfx::set_water_optics(material_table[1], material_table[2], clear);
  const u32 material_index[1] = {0};

  // The grid over the quad, in the ground's own frame (its instance is the body's): 40 cells of
  // 0.25 m a side, the bed the ground's plane at each centre, the depth by row. **A bank above the
  // water** on the columns past x = 3 m: their bed half a metre under the drawn plane, so the
  // state's surface there stands under the drawn ground and those pixels read no depth however deep
  // the cells are (`water_live_wetness`'s clamp at the pixel's height).
  constexpr f32 k_bank_x = 3.0f;
  constexpr f32 k_bank_drop = 0.5f;
  constexpr u32 k_cells = 40;
  constexpr f32 k_cell = 0.25f;
  gfx::WaterLiveGrid grid{};
  grid.nx = k_cells;
  grid.ny = k_cells;
  grid.cell_m = k_cell;
  grid.origin_x = -5.0f;
  grid.origin_z = -5.0f;
  grid.dry_depth_m = 1.0e-9f;
  grid.instance = 0;
  grid.material = 1;
  grid.terrain_mesh = 0;
  std::vector<f32> depths(k_cells * k_cells);
  std::vector<f32> beds(k_cells * k_cells);
  for (u32 z = 0; z < k_cells; ++z) {
    const f32 zc = -5.0f + k_cell * (static_cast<f32>(z) + 0.5f);
    for (u32 x = 0; x < k_cells; ++x) {
      const f32 xc = -5.0f + k_cell * (static_cast<f32>(x) + 0.5f);
      beds[z * k_cells + x] = k_lean * xc - (xc > k_bank_x ? k_bank_drop : 0.0f);
      depths[z * k_cells + x] =
          zc < -2.0f ? 0.0f : (zc < 0.0f ? 3.0e-3f * (zc + 2.0f) / 2.0f : 3.0e-3f);
    }
  }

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
  REQUIRE(gfx::upload_buffer(device, mesh.clusters.data(), sizeof(geometry::ClusterDesc), k_storage,
                             clusters, &error));
  REQUIRE(scene.create(device, mesh, 1, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.triangles.data(), mesh.triangles.size() * sizeof(u32),
                             k_storage, triangles, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.attributes.data(),
                             mesh.attributes.size() * sizeof(geometry::VertexAttributes), k_storage,
                             attributes, &error));
  REQUIRE(gfx::upload_buffer(device, material_table, sizeof(material_table), k_storage, materials,
                             &error));
  REQUIRE(gfx::upload_buffer(device, material_index, sizeof(material_index), k_storage,
                             cluster_materials, &error));
  REQUIRE(gfx::upload_buffer(device, depths.data(), depths.size() * sizeof(f32), k_storage, state,
                             &error));
  REQUIRE(
      gfx::upload_buffer(device, beds.data(), beds.size() * sizeof(f32), k_storage, bed, &error));
  grid.state = state.address;
  grid.bed = bed.address;
  REQUIRE(gfx::upload_buffer(device, &grid, sizeof(grid), k_storage, grids, &error));

  const Vec3 eye{0.0f, 600.0f, 0.0f};
  const Vec3 target{};
  const Vec3 view_up{0.0f, 0.0f, -1.0f};
  const f32 fov_y = radians(1.0f);
  const Mat4 view_proj = perspective_reversed_z(fov_y, 1.0f, 0.1f) * look_at(eye, target, view_up);
  gfx::BufferResource vis;
  gfx::BufferResource params;
  gfx::BufferResource host_color;
  REQUIRE(gfx::create_buffer(
      device, u64{k_size} * k_size * sizeof(u64),
      k_storage | gfx::BufferUsage::ShaderDeviceAddress | gfx::BufferUsage::TransferDst, false, vis,
      &error));
  REQUIRE(gfx::create_buffer(device, sizeof(gfx::ResolveParams),
                             k_storage | gfx::BufferUsage::ShaderDeviceAddress, true, params,
                             &error));
  REQUIRE(gfx::create_buffer(device, u64{k_size} * k_size * 4, gfx::BufferUsage::TransferDst, true,
                             host_color, &error));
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
  // The pipeline with the switch, as a scene with a live body makes it, and without.
  gfx::PipelineHandle live_pipeline = {};
  gfx::PipelineHandle plain_pipeline = {};
  for (gfx::PipelineHandle* made : {&live_pipeline, &plain_pipeline}) {
    gfx::GraphicsPipelineDesc resolve_desc;
    resolve_desc.vertex = resolve_module;
    resolve_desc.vertex_entry = "vs_fullscreen";
    resolve_desc.fragment = resolve_module;
    resolve_desc.fragment_entry = "fs_resolve";
    resolve_desc.layout = bindless.pipeline_layout();
    resolve_desc.color_format = gfx::Format::R8G8B8A8Unorm;
    if (made == &live_pipeline)
      resolve_desc.specialization.set(gfx::k_spec_resolve_diagnose,
                                      gfx::k_resolve_diagnose_water_live);
    REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, resolve_desc, *made, &error), error);
  }

  gfx::ClusterDrawParams draw{};
  draw.view_proj = view_proj;
  draw.clusters = clusters.address;
  draw.mesh = scene.meshes.address;
  draw.instances = scene.instances.address;
  draw.triangles = triangles.address;
  draw.visibility = vis.address;
  draw.extent = gfx::draw_extent(k_size, k_size);

  const ref::Dvec3 sun_ref{-std::cos(k_elevation), std::sin(k_elevation), 0.0};
  auto* block = static_cast<gfx::ResolveParams*>(params.mapped);
  const u64 block_address = params.address;
  // One frame: the pipeline and whether the block names the grid; the picture's bytes out.
  const auto frame = [&](gfx::PipelineHandle pipeline, bool named, std::vector<u8>& out) {
    *block = gfx::ResolveParams{};
    block->sky = Vec4{0.0f, 0.0f, 0.0f, 1.0f};
    block->sun = Vec4{static_cast<f32>(sun_ref.x), static_cast<f32>(sun_ref.y),
                      static_cast<f32>(sun_ref.z), static_cast<f32>(k_sun)};
    block->camera = Vec4{eye, 0.0f};
    block->view_proj = view_proj;
    block->visibility = vis.address;
    block->clusters = clusters.address;
    block->mesh = scene.meshes.address;
    block->instances = scene.instances.address;
    block->triangles = triangles.address;
    block->materials = materials.address;
    block->cluster_materials = cluster_materials.address;
    block->attributes = attributes.address;
    block->width = k_size;
    block->height = k_size;
    block->water_live = named ? grids.address : 0;
    block->water_live_count = named ? 1u : 0u;
    gfx::RenderGraph graph(device);
    const gfx::RgBuffer rg_vis = graph.import_buffer("vis", vis);
    const gfx::RgBuffer rg_host = graph.import_buffer("host", host_color);
    const gfx::RgImage target_image = graph.create_image(
        "resolved", {k_size, k_size, gfx::Format::R8G8B8A8Unorm,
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
          b.render_area(k_size, k_size);
          b.write(rg_vis, gfx::Access::FragmentReadWrite);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) { raster.draw(cb, bindless, draw, 1); });
    graph.add_pass(
        "resolve", gfx::PassKind::Raster,
        [&](gfx::PassBuilder& b) {
          gfx::ClearColor clear_color{};
          b.color_attachment(target_image, gfx::LoadOp::Clear, clear_color);
          b.read(rg_vis, gfx::Access::FragmentRead);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Graphics, pipeline);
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
          region.imageExtent = {k_size, k_size, 1};
          vkCmdCopyImageToBuffer(gfx::vk::native(cb), gfx::vk::native(g.image(target_image).image),
                                 gfx::vk::native(g.image_layout(target_image)),
                                 gfx::vk::native(host_color.buffer), 1, &region);
        });
    REQUIRE_MESSAGE(graph.compile(&error), error);
    gfx::CommandList commands = frames.begin_frame();
    graph.execute(commands);
    REQUIRE(frames.wait(frames.end_frame()));
    const u8* bytes = static_cast<const u8*>(host_color.mapped);
    out.assign(bytes, bytes + u64{k_size} * k_size * 4);
    graph.reset();
  };
  std::vector<u8> drawn;
  std::vector<u8> taken_out;
  std::vector<u8> plain_named;
  std::vector<u8> plain_unnamed;
  frame(live_pipeline, true, drawn);
  frame(live_pipeline, false, taken_out);
  frame(plain_pipeline, true, plain_named);
  frame(plain_pipeline, false, plain_unnamed);

  // The reference, a pixel at a time, where the film is whole: the view ray meets the ground's
  // plane, the state's depth and slope there as the shader reads them, the sheet over the ground
  // wetted at saturation 1 (the plain ground's porosity, 0.5) under a whole film, its top taken
  // off because the sheet draws it (W164, `wet_ground_untop`; water.md, "One count of the top").
  wref::Params w = wref::params_of(material_table[1]);
  w.roughness = wref::roughness_with(w.roughness, 0.0);
  const wref::Optics o = wref::optics_of(material_table[2]);
  const ref::Dvec3 soil = ref::dvec3(material_table[0].albedo);
  const ref::Dvec3 wetted{wet::untop_of(wet::albedo(soil.x, 1.0, 0.5, 1.0), 1.0),
                          wet::untop_of(wet::albedo(soil.y, 1.0, 0.5, 1.0), 1.0),
                          wet::untop_of(wet::albedo(soil.z, 1.0, 0.5, 1.0), 1.0)};
  const ref::Dvec3 eye_d = ref::dvec3(eye);
  const ref::Dvec3 p0 = ref::dvec3(positions[0]);
  const ref::Dvec3 plane =
      ref::normalize(ref::cross(ref::dvec3(positions[3]) - p0, ref::dvec3(positions[1]) - p0));
  int worst = 0;
  u32 sheeted = 0;
  u32 dry = 0;
  u32 dry_same = 0;
  u32 sheet_darker = 0;
  u32 bank = 0;
  u32 bank_same = 0;
  double drawn_sum = 0.0;
  double dry_sum = 0.0;
  for (u32 y = 0; y < k_size; ++y) {
    for (u32 x = 0; x < k_size; ++x) {
      const ref::Dvec3 dir = ref::pixel_direction(
          eye_d, ref::dvec3(target), ref::dvec3(view_up), static_cast<double>(fov_y), 1.0, k_size,
          k_size, static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5);
      const double t = ref::dot(p0 - eye_d, plane) / ref::dot(dir, plane);
      const ref::Dvec3 p = eye_d + dir * t;
      if (std::abs(p.x) > 4.5 || std::abs(p.z) > 4.5) continue;
      const u64 at = (u64{y} * k_size + x) * 4;
      if (p.z < -2.3) {  // every cell round it dry: the bytes the frame draws with no grid named
        ++dry;
        if (std::memcmp(&drawn[at], &taken_out[at], 3) == 0) ++dry_same;
        continue;
      }
      if (p.z < 0.3) continue;  // the ramp: drawn, not compared
      // Between the last column at the plane and the first under the bank (centres 2.875 and
      // 3.125 m) the bilinear surface crosses the drawn ground: drawn, not compared.
      if (p.x > 2.8 && p.x < 3.2) continue;
      const wref::LiveSample a = wref::live_sample(grid, depths.data(), beds.data(), p.x, p.z);
      REQUIRE(a.inside);
      const double depth = wref::live_depth(a, p.y);
      if (p.x >= 3.2) {  // the bank: 3 mm in its cells, its surface half a metre under the pixel
        REQUIRE(a.depth > wref::k_live_film_m);
        REQUIRE(depth == 0.0);
        ++bank;
        if (std::memcmp(&drawn[at], &taken_out[at], 3) == 0) ++bank_same;
        continue;
      }
      REQUIRE(wref::live_sheets(grid));
      REQUIRE(wref::live_film(depth) == 1.0);
      REQUIRE(wref::live_saturation(depth) == 1.0);
      const ref::Dvec3 n_sheet = ref::normalize(ref::Dvec3{-a.slope_x, 1.0, -a.slope_z});
      const ref::Dvec3 v = ref::normalize(eye_d - p);
      const ref::Dvec3 linear =
          wref::sheet_over_ground(w, o, v, n_sheet, n_ground, wetted, sun_ref, ref::splat(k_sun),
                                  1.0, ref::splat(0.0), ref::splat(0.0));
      const u8 expect[3] = {ref::display(linear.x), ref::display(linear.y), ref::display(linear.z)};
      for (u32 c = 0; c < 3; ++c)
        worst = std::max(worst, std::abs(int{drawn[at + c]} - int{expect[c]}));
      if (int{taken_out[at + 1]} > int{drawn[at + 1]} + 4) ++sheet_darker;
      drawn_sum += drawn[at + 1];
      dry_sum += taken_out[at + 1];
      ++sheeted;
    }
  }
  MESSAGE("thin live water: the sheet worst "
          << worst << " of 255 against the reference over " << sheeted << " pixels, "
          << sheet_darker << " darker than the same pixels dry (green "
          << drawn_sum / std::max(sheeted, 1u) << " against " << dry_sum / std::max(sheeted, 1u)
          << "); " << dry_same << " of " << dry << " dry pixels and " << bank_same << " of " << bank
          << " bank pixels the bytes with no grid named (" << std::string(raster.name())
          << " path)");
  CHECK(sheeted > 3000);
  CHECK(worst <= 2);
  CHECK(sheet_darker == sheeted);
  CHECK(dry > 1500);
  CHECK(dry_same == dry);
  // A bank above deep water beside it is dry ground: the cells' depth read at the pixel's own
  // height, not drawn as a sheet a cell inland.
  CHECK(bank > 400);
  CHECK(bank_same == bank);
  // Without the switch the reading is folded away: one pipeline, the same bytes with the grid named
  // and without (a pipeline that read the grid would draw the sheet here).
  CHECK(plain_named == plain_unnamed);

  gfx::destroy_pipeline(device, live_pipeline);
  gfx::destroy_pipeline(device, plain_pipeline);
  raster.destroy(device);
  gfx::destroy_shader_module(device, resolve_module);
  bindless.destroy();
  scene.destroy(device);
  for (gfx::BufferResource* b : {&host_color, &params, &vis, &attributes, &cluster_materials,
                                 &materials, &triangles, &clusters, &state, &bed, &grids}) {
    gfx::destroy_buffer(device, *b);
  }
  frames.destroy();
  device.destroy();
}

// ---- S100 stage B, on the CPU: the wind's sea, the lee and the shallows -------------------------
// (water_spectrum.h, water_swash.h and water_reference.h, which mirrors water_waves.slang; the pool
// pass holds the shader to the same reference in deform_tests.cpp.)

// **A lake's wind sea** (docs/experiments/shore.md, "The spectrum for every body"): 7 m/s over 0.9
// km of water. The table's sixteen bands hold the height the fetch-limited growth law gives and
// JONSWAP's peak period; drawn as narrow bands — a carrier under a travelling envelope — they keep
// the variance of the sines they replace, the gradient is the height's, the clock wraps with no
// jump, and one band alone does not repeat forty wavelengths on (a sine does, exactly).
TEST_CASE("water: a lake's wind sea has the growth law's height and period, and never repeats") {
  const f64 u10 = 7.0;
  const f64 fetch = 900.0;
  const f64 g = 9.81;
  gfx::WaterWave waves[gfx::k_water_waves];
  gfx::water_spectrum(u10, fetch, Vec2{1.0f, 0.0f}, 631, waves);
  f64 variance = 0.0;
  u32 peak_band = 0;
  for (u32 i = 0; i < gfx::k_water_waves; ++i) {
    variance += 0.5 * static_cast<f64>(waves[i].amplitude) * static_cast<f64>(waves[i].amplitude);
    if (waves[i].amplitude > waves[peak_band].amplitude) peak_band = i;
  }
  // The Coastal Engineering Manual's fetch-limited growth (II-2): g H / U^2 = 1.6e-3 (g F /
  // U^2)^1/2 and JONSWAP's peak, f_p U / g = 3.5 (g F / U^2)^(-1/3) (Hasselmann et al. 1973).
  const f64 x = g * fetch / (u10 * u10);
  const f64 law_height = 1.6e-3 * u10 * u10 / g * std::sqrt(x);
  const f64 law_period = u10 / (3.5 * g) * std::cbrt(x);
  const f64 height = 4.0 * std::sqrt(variance);
  const f64 period = 6.283185307179586 / gfx::jonswap_peak(u10, fetch);
  MESSAGE("7 m/s over 0.9 km: H_m0 "
          << height << " m (the growth law " << law_height << "), T_p " << period << " s (the law "
          << law_period << "), peak wavelength " << g * period * period / 6.283185307 << " m");
  CHECK(height == doctest::Approx(law_height).epsilon(0.2));
  CHECK(period == doctest::Approx(law_period).epsilon(0.03));
  // The band nearest the peak is the table's largest.
  const f64 peak_omega = static_cast<f64>(waves[peak_band].cycles) * 6.283185307179586 / 1024.0;
  CHECK(peak_omega == doctest::Approx(gfx::jonswap_peak(u10, fetch)).epsilon(0.15));
  // A fully developed sea grows no further: 7 m/s past 98 km is the same table (W136-2: where the
  // peak law meets Pierson and Moskowitz's 0.13, 110 km until then).
  CHECK(gfx::jonswap_peak(u10, 600000.0) ==
        gfx::jonswap_peak(u10, gfx::k_water_developed_fetch * u10 * u10 / g));
  CHECK(gfx::jonswap_peak(u10, 90000.0) > gfx::jonswap_peak(u10, 600000.0));

  // The bands' sum over a 60 m patch at eight clocks: the variance of the sines.
  const auto sum_at = [&](f64 px, f64 pz, f64 t) {
    wref::Sum s;
    for (const gfx::WaterWave& w : waves)
      wref::wave_add(w, px, pz, t, 0.0, 1.0, 0.0, s);
    return s;
  };
  f64 mean = 0.0, square = 0.0;
  u32 count = 0;
  for (u32 k = 0; k < 8; ++k)
    for (u32 j = 0; j < 80; ++j)
      for (u32 i = 0; i < 80; ++i) {
        const f64 h = sum_at(-30.0 + 0.77 * i, -30.0 + 0.77 * j, 3.0 + 117.0 * k).height;
        mean += h;
        square += h * h;
        ++count;
      }
  mean /= count;
  const f64 measured = square / count - mean * mean;
  MESSAGE("the bands' variance over the patch " << measured << " m^2 against the sines' "
                                                << variance);
  CHECK(measured == doctest::Approx(variance).epsilon(0.15));
  // The gradient is the height's, by a central difference over a millimetre.
  for (u32 k = 0; k < 16; ++k) {
    const f64 px = -7.0 + 1.37 * k, pz = 3.0 - 0.91 * k, t = 11.0 + 61.0 * k, e = 1e-3;
    const wref::Sum s = sum_at(px, pz, t);
    const f64 dx = (sum_at(px + e, pz, t).height - sum_at(px - e, pz, t).height) / (2.0 * e);
    const f64 dz = (sum_at(px, pz + e, t).height - sum_at(px, pz - e, t).height) / (2.0 * e);
    CHECK(std::fabs(s.gx - dx) < 2e-4);
    CHECK(std::fabs(s.gz - dz) < 2e-4);
  }
  // The clock wraps at 1,024 s with no jump: every carrier and every envelope is periodic in it.
  for (u32 k = 0; k < 16; ++k) {
    const f64 px = 40.0 - 5.3 * k, pz = -12.0 + 2.9 * k;
    CHECK(std::fabs(sum_at(px, pz, 0.0).height - sum_at(px, pz, 1024.0).height) < 1e-9);
  }
  // One band alone, forty of its wavelengths on along its travel: a sine is itself again; the band
  // is not (the correlation over 4,000 places).
  const gfx::WaterWave& band = waves[peak_band];
  const f64 lambda = 6.283185307179586 / static_cast<f64>(band.k);
  f64 aa = 0.0, bb = 0.0, ab = 0.0;
  for (u32 i = 0; i < 4000; ++i) {
    const f64 px = -200.0 + 0.613 * i, pz = 150.0 - 0.357 * i;
    wref::Sum a, b;
    wref::wave_add(band, px, pz, 5.0, 0.0, 1.0, 0.0, a);
    wref::wave_add(band, px + 40.0 * lambda * static_cast<f64>(band.direction.x),
                   pz + 40.0 * lambda * static_cast<f64>(band.direction.y), 5.0, 0.0, 1.0, 0.0, b);
    aa += a.height * a.height;
    bb += b.height * b.height;
    ab += a.height * b.height;
  }
  const f64 correlation = ab / std::sqrt(aa * bb);
  MESSAGE("one band against itself forty wavelengths on: correlation " << correlation);
  CHECK(std::fabs(correlation) < 0.2);
  // In a lee the long waves go first: at a tenth of the fetch the peak is all but gone and the
  // shortest band barely touched.
  CHECK(gfx::water_grown_share(static_cast<f64>(waves[peak_band].grow), 0.1) < 0.01);
  CHECK(gfx::water_grown_share(static_cast<f64>(waves[gfx::k_water_waves - 1].grow), 0.1) > 0.9);
  CHECK(gfx::water_grown_share(static_cast<f64>(waves[peak_band].grow), 1.0) == 1.0);
}

// **The fetch at every place** (gfx::water_fetch_field): a round lake of 80 m radius on a metre
// grid. Along the wind's diameter the fetch is the chord behind the place; the wind's own shore has
// none; an island casts a lee; and a beach's texels keep the fetch of the water at their foot.
TEST_CASE("water: a closed body's fetch is its own reach along the wind") {
  const u32 n = 201;
  Vector<f32> depth(n * n);
  const auto fill = [&](bool island) {
    for (u32 j = 0; j < n; ++j)
      for (u32 i = 0; i < n; ++i) {
        const f64 px = static_cast<f64>(i) - 100.0, pz = static_cast<f64>(j) - 100.0;
        const bool land =
            std::hypot(px, pz) > 80.0 || (island && std::fabs(px) < 10.0 && std::fabs(pz) < 20.0);
        depth[j * n + i] = land ? -0.5f : 1.0f;
      }
  };
  fill(false);
  Vector<f32> fetch(n * n);
  const auto at = [&](i32 px, i32 pz) {
    return static_cast<f64>(fetch[(pz + 100) * n + px + 100]);
  };
  const f64 longest = gfx::water_fetch_field(depth.data(), n, 1.0, Vec2{1.0f, 0.0f}, fetch.data());
  CHECK(longest == doctest::Approx(160.0).epsilon(0.02));
  CHECK(at(0, 0) == doctest::Approx(81.0).epsilon(0.03));
  CHECK(at(78, 0) == doctest::Approx(159.0).epsilon(0.03));
  CHECK(at(-79, 0) < 3.0);
  CHECK(at(-90, 0) == 0.0);
  // The beach past the downwind shore holds the sea's fetch, decaying over 20 m of land.
  CHECK(at(84, 0) > 0.75 * at(78, 0));
  // Half way up the lake's side the chord is shorter: 2 sqrt(80^2 - 60^2) = 105.8 m.
  CHECK(at(50, 60) == doctest::Approx(52.9 + 50.0).epsilon(0.08));
  // Across the wind's diagonal the centre still has the radius behind it.
  gfx::water_fetch_field(depth.data(), n, 1.0, Vec2{0.6f, 0.8f}, fetch.data());
  CHECK(at(0, 0) == doctest::Approx(81.0).epsilon(0.06));
  CHECK(at(-48, -64) < 4.0);
  // An island 20 m long along the wind: right behind it the fetch is a fraction of the open
  // lake's, and it regrows.
  fill(true);
  gfx::water_fetch_field(depth.data(), n, 1.0, Vec2{1.0f, 0.0f}, fetch.data());
  CHECK(at(12, 0) < 0.5 * 93.0);
  CHECK(at(70, 0) > at(12, 0) + 50.0);
  CHECK(at(0, 60) == doctest::Approx(52.9).epsilon(0.1));
}

// **A crest crossing a bay has no corner** (docs/experiments/shore.md, "The shallows"). A round bay
// 60 m across on a metre grid, shelving 1:15 from its rim: the train's crests are level lines of
// the arrival field, and a crest's direction is the field's gradient's. Walked along a depth
// contour in millimetre steps, the direction the read gives turns from one step to the next by at
// most what a C1 field allows — the field's largest second difference over its gradient, times the
// step (the bound below) — and never by a jump. A bilinear read of the same texels, which is what
// stage A drew, jumps at every texel border the walk crosses: the corners counted here are the
// facets of the forest's item 29.
TEST_CASE("water: a crest that crosses a bay's depth contours turns no corner") {
  const u32 n = 129;
  const f64 texel = 1.0;
  gfx::WaterSurface s{};
  s.size = n;
  s.texel_m = static_cast<f32>(texel);
  s.origin = Vec2{-64.0f, -64.0f};
  s.period_s = static_cast<f32>(gfx::swash_period(1.2));
  Vector<f32> depth(n * n);
  for (u32 j = 0; j < n; ++j)
    for (u32 i = 0; i < n; ++i)
      depth[j * n + i] = static_cast<f32>(
          (30.0 - std::hypot(static_cast<f64>(i) - 64.0, static_cast<f64>(j) - 64.0)) / 15.0);
  Vector<f32> arrival(n * n);
  gfx::water_arrival_field(depth.data(), n, texel, static_cast<f64>(s.period_s), arrival.data());
  Vector<f32> field(gfx::k_water_field_channels * n * n);
  for (u32 i = 0; i < n * n; ++i) {
    for (u32 c = 0; c < gfx::k_water_field_channels; ++c)
      field[gfx::k_water_field_channels * i + c] = 0.0f;  // no slope, no second train, no flux
    field[gfx::k_water_field_channels * i] = depth[i];
    field[gfx::k_water_field_channels * i + 1] = arrival[i];
    field[gfx::k_water_field_channels * i + 2] = 1.0f;
  }
  // Stage A's read: the bilinear's own gradient in the cell.
  const auto bilinear_grad = [&](f64 px, f64 pz, f64& gx, f64& gz) {
    const f64 fx = px + 64.0, fz = pz + 64.0;
    const u32 i = static_cast<u32>(std::floor(fx)), j = static_cast<u32>(std::floor(fz));
    const f64 u = fx - i, w = fz - j;
    const auto tau = [&](u32 at) { return static_cast<f64>(arrival[at]); };
    const f64 a = tau(j * n + i), b = tau(j * n + i + 1);
    const f64 c = tau((j + 1) * n + i), d = tau((j + 1) * n + i + 1);
    gx = (b - a) + ((d - c) - (b - a)) * w;
    gz = (c - a) + ((d - b) - (c - a)) * u;
  };
  // The field's largest second difference inside the walked ring, and its smallest gradient there.
  f64 second = 0.0;
  for (u32 j = 30; j < 99; ++j)
    for (u32 i = 30; i < 99; ++i) {
      const f64 r = std::hypot(static_cast<f64>(i) - 64.0, static_cast<f64>(j) - 64.0);
      if (r < 25.5 || r > 28.5) continue;
      const auto tau = [&](u32 at) { return static_cast<f64>(arrival[at]); };
      const f64 c = tau(j * n + i);
      second = std::max(second, std::fabs(tau(j * n + i + 1) - 2.0 * c + tau(j * n + i - 1)));
      second = std::max(second, std::fabs(tau((j + 1) * n + i) - 2.0 * c + tau((j - 1) * n + i)));
      second = std::max(second, std::fabs(tau((j + 1) * n + i + 1) - tau((j + 1) * n + i) -
                                          tau(j * n + i + 1) + c));
    }
  // The contour 0.2 m deep: inshore of the train's source (1 / k0 = 0.36 m deep, 24.6 m out), where
  // the depth governs.
  const f64 radius = 27.0;
  const f64 step = 1e-3;
  const u32 steps = static_cast<u32>(6.283185307179586 * radius / step);
  f64 smallest = 1e30;
  f64 worst_smooth = 0.0, worst_bilinear = 0.0;
  u32 corners_smooth = 0, corners_bilinear = 0;
  f64 last_smooth = 0.0, last_bilinear = 0.0;
  const auto turn = [](f64 a, f64 b) {
    f64 d = std::fabs(a - b);
    if (d > 3.14159265358979) d = 6.283185307179586 - d;
    return d;
  };
  // Two passes: the gradient's smallest length first, for the bound; then the turns against it.
  for (u32 pass = 0; pass < 2; ++pass) {
    const f64 bound = pass == 1 ? 4.0 * second / (texel * texel) / smallest * step : 0.0;
    for (u32 k = 0; k <= steps; ++k) {
      const f64 a = static_cast<f64>(k) * step / radius;
      const f64 px = radius * std::cos(a), pz = radius * std::sin(a);
      const wref::Field f = wref::field_at(s, field.data(), px, pz);
      if (pass == 0) {
        smallest = std::min(smallest, std::hypot(f.arrival_grad[0], f.arrival_grad[1]));
        continue;
      }
      f64 bx = 0.0, bz = 0.0;
      bilinear_grad(px, pz, bx, bz);
      const f64 smooth = std::atan2(f.arrival_grad[1], f.arrival_grad[0]);
      const f64 faceted = std::atan2(bz, bx);
      if (k > 0) {
        const f64 ts = turn(smooth, last_smooth), tb = turn(faceted, last_bilinear);
        worst_smooth = std::max(worst_smooth, ts);
        worst_bilinear = std::max(worst_bilinear, tb);
        if (ts > bound) ++corners_smooth;
        if (tb > bound) ++corners_bilinear;
      }
      last_smooth = smooth;
      last_bilinear = faceted;
    }
    if (pass == 1)
      MESSAGE("a crest round the 27 m contour in 1 mm steps: the C1 read turns at most "
              << worst_smooth * 57.2957795 << " deg a step (the bound " << bound * 57.2957795
              << "), 0 corners wanted and " << corners_smooth << " found; the bilinear read turns "
              << worst_bilinear * 57.2957795 << " deg at a texel's border, " << corners_bilinear
              << " corners in " << 6.283185307 * radius << " m");
  }
  CHECK(smallest > 0.0);
  CHECK(corners_smooth == 0u);
  CHECK(corners_bilinear > 100u);
}
