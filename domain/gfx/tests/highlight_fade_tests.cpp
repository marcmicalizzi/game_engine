// Where a smooth surface's mirror ray fades out (R71: roughness 0.20) the indirect highlight goes
// on at the value it has just past the fade, under an occlusion map too (R458; docs/experiments/
// highlight-occlusion.md, "What the tree has"). A level metal quad with nothing over it, under a
// map of 0.9, seen at n.v 0.2, at a roughness just under the fade's end and one just past it, with
// `gfx::k_spec_highlight_occlusion` unset and set, against brdf_reference.h's `shade`. No sun, so
// the highlight is the whole picture. Just under the end the ray's own share is under 4 in ten
// thousand, so what the pixel shows is what the ray fades to. Skips without VK_KHR_ray_query.
#include "brdf_reference.h"
#include "raster_path.h"
#include "scene_fixture.h"

#include <domain/geometry/cluster.h>
#include <domain/gfx/acceleration.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/frame.h>
#include <domain/gfx/highlight_occlusion.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/visibility_resolve.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <shaders/visibility_resolve_rt.spv.h>
#include <span>
#include <string>

using namespace engine;
namespace ref = engine::brdf_ref;

TEST_CASE("material resolve: the indirect highlight does not step where the mirror ray fades out") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device,
                         {gfx_test::Need::VisibilityBuffer, gfx_test::Need::AccelerationStructure,
                          gfx_test::Need::RayQuery})) {
    return;
  }

  const Vec3 positions[4] = {Vec3{-5.0f, 0.0f, -5.0f}, Vec3{5.0f, 0.0f, -5.0f},
                             Vec3{5.0f, 0.0f, 5.0f}, Vec3{-5.0f, 0.0f, 5.0f}};
  const u32 indices[6] = {0, 2, 1, 0, 3, 2};
  const Vec3 flat{0.0f, 1.0f, 0.0f};
  const Vec3 normals[4] = {flat, flat, flat, flat};
  const Vec2 uvs[4] = {Vec2{0.0f, 0.0f}, Vec2{1.0f, 0.0f}, Vec2{1.0f, 1.0f}, Vec2{0.0f, 1.0f}};
  geometry::AttributeSource source;
  source.normals = normals;
  source.uvs = uvs;
  geometry::ClusterMesh mesh;
  REQUIRE(geometry::build_clusters(positions, indices, geometry::ClusterBuildOptions{}, mesh,
                                   &error, source));
  REQUIRE(mesh.clusters.size() == 1);
  const geometry::ClusterDesc& cluster = mesh.clusters[0];

  // One shut texel at a strength of a tenth: a map of 0.9 everywhere.
  const u8 occlusion_texel[4] = {0, 0, 0, 255};
  constexpr f32 k_strength = 0.1f;
  gfx::ImageResource occlusion_image;
  REQUIRE_MESSAGE(gfx::upload_image_2d(device, 1, 1, gfx::Format::R8G8B8A8Unorm, occlusion_texel,
                                       sizeof(occlusion_texel), occlusion_image, &error),
                  error);
  gfx::ImageViewHandle occlusion_view = {};
  REQUIRE(gfx::create_image_view(device, occlusion_image, occlusion_view, &error));
  gfx::SamplerHandle nearest = {};
  REQUIRE(gfx::create_sampler(device, gfx::Filter::Nearest, nearest, &error));
  gfx::BindlessSet bindless;
  REQUIRE(bindless.create(device, gfx::BindlessConfig{}, &error));
  REQUIRE(bindless.has_acceleration_structures());
  const u32 occlusion_slot =
      bindless.add_sampled_image(occlusion_view, gfx::ImageLayout::ShaderReadOnly);
  const u32 nearest_slot = bindless.add_sampler(nearest);

  // Under the end the ray still leaves: its weight in roughness, 0.005, times the metal's share,
  // over 0.8 at every compared view, is over the floor of 1 / 256. Both carry the bit that lets a
  // material trace, as two texels of one roughness map would.
  constexpr u32 k_sides = 2;
  constexpr f32 k_roughness[k_sides] = {0.1995f, 0.2005f};
  const Vec3 base_color{0.9f, 0.9f, 0.9f};
  gfx::ResolveMaterial material_set[k_sides];
  u32 material_index[k_sides];
  for (u32 i = 0; i < k_sides; ++i) {
    material_index[i] = i;
    material_set[i].albedo = Vec4{base_color, k_roughness[i]};
    material_set[i].emissive = Vec4{0.0f, 0.0f, 0.0f, 1.0f};  // w: a metal
    material_set[i].sampler = nearest_slot;
    material_set[i].occlusion_texture = occlusion_slot;
    material_set[i].occlusion_strength = k_strength;
    material_set[i].flags |= gfx::k_material_may_reflect;
  }

  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  gfx::BufferResource clusters;
  gfx_test::SingleInstance scene;
  gfx::BufferResource triangles;
  gfx::BufferResource attributes;
  gfx::BufferResource materials;
  gfx::BufferResource cluster_materials;
  gfx::BufferResource as_vertices;
  gfx::BufferResource as_indices;
  REQUIRE(gfx::upload_buffer(device, mesh.clusters.data(), sizeof(geometry::ClusterDesc), k_storage,
                             clusters, &error));
  REQUIRE(scene.create(device, mesh, 1, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.triangles.data(), mesh.triangles.size() * sizeof(u32),
                             k_storage, triangles, &error));
  REQUIRE(gfx::upload_buffer(device, mesh.attributes.data(),
                             mesh.attributes.size() * sizeof(geometry::VertexAttributes), k_storage,
                             attributes, &error));
  REQUIRE(
      gfx::upload_buffer(device, material_set, sizeof(material_set), k_storage, materials, &error));
  REQUIRE(gfx::upload_buffer(device, material_index, sizeof(material_index), k_storage,
                             cluster_materials, &error));

  // The traced scene is the quad alone, so every mirror ray meets nothing and takes the sky.
  Vector<u16> as_index_data;
  gfx::expand_packed_triangles(
      std::span<const u32>(mesh.triangles.data() + cluster.triangle_offset, cluster.triangle_count),
      as_index_data);
  REQUIRE(gfx::upload_buffer(device, mesh.vertices.data(), mesh.vertices.size() * sizeof(Vec3),
                             gfx::k_build_input_usage, as_vertices, &error));
  REQUIRE(gfx::upload_buffer(device, as_index_data.data(), as_index_data.size() * sizeof(u16),
                             gfx::k_build_input_usage, as_indices, &error));
  gfx::ClusterGeometry geometry_of_quad[1];
  geometry_of_quad[0].vertices = as_vertices.address + u64{cluster.vertex_offset} * sizeof(Vec3);
  geometry_of_quad[0].vertex_count = cluster.vertex_count;
  geometry_of_quad[0].indices = as_indices.address;
  geometry_of_quad[0].triangle_count = cluster.triangle_count;
  const std::span<const gfx::ClusterGeometry> quad(geometry_of_quad, 1);
  gfx::AccelerationStructure blas;
  gfx::AccelerationStructure tlas;
  REQUIRE_MESSAGE(gfx::create_blas(device, quad, gfx::k_build_fast_trace, blas, &error), error);
  REQUIRE_MESSAGE(gfx::create_tlas(device, 1, gfx::k_build_fast_trace, tlas, &error), error);
  gfx::BufferResource scratch;
  gfx::BufferResource instances;
  REQUIRE(gfx::create_scratch(device, std::max(blas.build_scratch_bytes, tlas.build_scratch_bytes),
                              scratch, &error));
  REQUIRE(gfx::create_buffer(device, gfx::k_instance_record_bytes, gfx::k_build_input_usage, true,
                             instances, &error));
  gfx::TlasInstance instance_record[1];
  instance_record[0].blas = blas.address;
  gfx::write_instances(std::span<const gfx::TlasInstance>(instance_record, 1), instances.mapped);
  REQUIRE(gfx::submit_immediate(
      device,
      [&](gfx::CommandList cb) {
        gfx::build_blas(cb, blas, quad, gfx::k_build_fast_trace, scratch);
        gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AccelerationBuild,
                                        gfx::MemoryAccess::AccelerationStructureRead |
                                            gfx::MemoryAccess::AccelerationStructureWrite);
        gfx::build_tlas(cb, tlas, instances.address, 1, gfx::k_build_fast_trace, scratch);
        gfx::acceleration_build_barrier(cb, gfx::PipelineStage::FragmentShader,
                                        gfx::MemoryAccess::AccelerationStructureRead);
      },
      &error));
  const u32 scene_slot = bindless.add_acceleration_structure(tlas.handle);
  REQUIRE(scene_slot != gfx::BindlessSet::k_invalid_slot);

  // Each side of the fade's end with the switch off, then on; and under it once more with the ray's
  // diagnostic, which draws every traced pixel red where its ray met nothing.
  constexpr u32 k_size = 128;
  constexpr u32 k_draws = k_sides * 2 + 1;
  constexpr u32 k_diagnostic = k_draws - 1;
  const Vec3 eye{0.0f, 2.0f, 9.797959f};  // ten metres off at a sine of 0.2
  const Vec3 target{};
  const Vec3 up{0.0f, 1.0f, 0.0f};
  const f32 fov_y = radians(30.0f);
  const Mat4 view_proj = perspective_reversed_z(fov_y, 1.0f, 0.1f) * look_at(eye, target, up);
  gfx::BufferResource vis;
  gfx::BufferResource params;
  gfx::BufferResource host_color;
  REQUIRE(gfx::create_buffer(
      device, u64{k_size} * k_size * sizeof(u64),
      k_storage | gfx::BufferUsage::ShaderDeviceAddress | gfx::BufferUsage::TransferDst, false, vis,
      &error));
  REQUIRE(gfx::create_buffer(device, sizeof(gfx::ResolveParams) * k_draws,
                             k_storage | gfx::BufferUsage::ShaderDeviceAddress, true, params,
                             &error));
  REQUIRE(gfx::create_buffer(device, u64{k_size} * k_size * 4 * k_draws,
                             gfx::BufferUsage::TransferDst, true, host_color, &error));

  gfx::FrameContext frames;
  REQUIRE(frames.create(device, 2, &error));
  gfx::ShaderModuleHandle resolve_module =
      gfx::create_shader_module(device, shaders::k_visibility_resolve_rt_spirv,
                                shaders::k_visibility_resolve_rt_spirv_size, &error);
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
  resolve_desc.specialization.set(gfx::k_spec_scene_reflect, 1u);
  gfx::PipelineHandle off_pipeline = {};
  gfx::PipelineHandle on_pipeline = {};
  REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, resolve_desc, off_pipeline, &error), error);
  resolve_desc.specialization.set(gfx::k_spec_highlight_occlusion, 1u);
  REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, resolve_desc, on_pipeline, &error), error);

  gfx::ClusterDrawParams draw{};
  draw.view_proj = view_proj;
  draw.clusters = clusters.address;
  draw.mesh = scene.meshes.address;
  draw.instances = scene.instances.address;
  draw.triangles = triangles.address;
  draw.visibility = vis.address;
  draw.extent = gfx::draw_extent(k_size, k_size);

  const Vec4 sky{2.0f, 2.0f, 2.0f, 1.0f};  // bright enough to spread the dark side's codes
  const Vec3 sun_dir{0.0f, 1.0f, 0.0f};
  gfx::ResolveParams base{};
  base.sky = sky;
  base.sun = Vec4{sun_dir, 0.0f};
  base.camera = Vec4{eye, 0.0f};
  base.view_proj = view_proj;
  base.visibility = vis.address;
  base.clusters = clusters.address;
  base.mesh = scene.meshes.address;
  base.instances = scene.instances.address;
  base.triangles = triangles.address;
  base.materials = materials.address;
  base.attributes = attributes.address;
  base.mode = static_cast<u32>(gfx::ResolveMode::Shaded);
  base.width = k_size;
  base.height = k_size;
  base.scene = scene_slot;
  base.shadow_flags = gfx::k_shadow_surface_reflect;
  base.shadow_bias = 0.01f;
  auto* blocks = static_cast<gfx::ResolveParams*>(params.mapped);
  u64 block_address[k_draws];
  for (u32 i = 0; i < k_draws; ++i) {
    const u32 side = i == k_diagnostic ? 0u : i / 2;
    blocks[i] = base;
    blocks[i].cluster_materials = cluster_materials.address + side * sizeof(u32);
    if (i == k_diagnostic) blocks[i].shadow_flags |= gfx::k_shadow_surface_reflect_diagnostic;
    block_address[i] = params.address + i * sizeof(gfx::ResolveParams);
  }

  gfx::RenderGraph graph(device);
  const gfx::RgBuffer rg_vis = graph.import_buffer("vis", vis);
  const gfx::RgBuffer rg_host = graph.import_buffer("host", host_color);
  gfx::RgImage targets[k_draws];
  for (gfx::RgImage& image : targets) {
    image = graph.create_image("resolved",
                               {k_size, k_size, gfx::Format::R8G8B8A8Unorm,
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
  for (u32 i = 0; i < k_draws; ++i) {
    graph.add_pass(
        "resolve", gfx::PassKind::Raster,
        [&, i](gfx::PassBuilder& b) {
          gfx::ClearColor clear{};
          b.color_attachment(targets[i], gfx::LoadOp::Clear, clear);
          b.read(rg_vis, gfx::Access::FragmentRead);
        },
        [&, i](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Graphics, i % 2 == 0 ? off_pipeline : on_pipeline);
          bindless.bind(cb, gfx::BindPoint::Graphics);
          cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0, sizeof(u64),
                            &block_address[i]);
          cb.draw(3, 1, 0, 0);
        });
  }
  graph.add_pass(
      "readback", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) {
        for (const gfx::RgImage image : targets) b.read(image, gfx::Access::TransferRead);
        b.write(rg_host, gfx::Access::TransferWrite);
      },
      [&](gfx::CommandList cb, gfx::RenderGraph& g) {
        for (u32 i = 0; i < k_draws; ++i) {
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

  const auto pixel = [&](u32 image, u32 x, u32 y) {
    return static_cast<const u8*>(host_color.mapped) +
           (u64{k_size} * k_size * image + y * k_size + x) * 4;
  };
  // The metal has no diffuse and there is no sun, so the picture is the highlight, and `shade` too.
  const double map = ref::occlusion_of(occlusion_texel[0], static_cast<double>(k_strength));
  const auto highlight = [&](const ref::Surface& s, double occlusion, bool on) {
    return ref::shade(s, ref::dvec3(sun_dir), 0.0, ref::dvec3(sky), ref::dvec3(base.ground),
                      nullptr, 0, ref::Dvec3{}, false, occlusion, on)
        .y;
  };
  u32 compared = 0;
  u32 traced = 0;
  int worst = 0;       // from the reference, every picture
  int worst_step = 0;  // between the two sides with the switch on
  for (u32 y = 2; y < k_size; y += 2) {
    for (u32 x = 2; x < k_size; x += 4) {
      const ref::Dvec3 along = ref::pixel_direction(
          ref::dvec3(eye), ref::dvec3(target), ref::dvec3(up), static_cast<double>(fov_y), 1.0,
          k_size, k_size, static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5);
      if (along.y >= -1e-3) continue;
      const ref::Dvec3 at =
          ref::pixel_on_plane(ref::dvec3(eye), ref::dvec3(target), ref::dvec3(up),
                              static_cast<double>(fov_y), 1.0, k_size, k_size, x, y, 0.0);
      if (std::fabs(at.x) > 4.6 || std::fabs(at.z) > 4.6) continue;
      ref::Surface s;
      s.position = at;
      s.normal = ref::dvec3(flat);
      s.view = ref::normalize(ref::dvec3(eye) - at);
      s.albedo = ref::dvec3(base_color);
      s.metallic = 1.0;
      for (u32 i = 0; i < k_sides * 2; ++i) {
        const bool on = i % 2 == 1;
        const bool ray = i / 2 == 0;
        s.roughness = static_cast<double>(k_roughness[i / 2]);
        // With the switch off the map has never darkened a traced pixel; with it on, the light the
        // ray fades to is the neighbour's, its share of the opening taken.
        const int expect = ref::display(highlight(s, ray && !on ? 1.0 : map, on));
        const int got = pixel(i, x, y)[1];
        const int here = std::abs(got - expect);
        if (here > 2 && worst <= 2) {
          CHECK_MESSAGE(here <= 2, "roughness " << s.roughness << std::string(on ? " on" : " off")
                                                << " at " << x << "," << y << ": gpu " << got
                                                << " expected " << expect);
        }
        worst = std::max(worst, here);
      }
      worst_step = std::max(worst_step, std::abs(int{pixel(1, x, y)[1]} - int{pixel(3, x, y)[1]}));
      const u8* seen = pixel(k_diagnostic, x, y);
      if (seen[0] == 255 && seen[1] == 0) ++traced;
      ++compared;
    }
  }
  CHECK(compared > 100);
  CHECK(traced == compared);  // or the pictures under the end say nothing about the ray's fade
  CHECK(worst <= 2);
  CHECK(worst_step <= 2);

  // The step itself at n.v 0.2, as the share the highlight keeps of what it is with no map.
  constexpr u32 k_middle = k_size / 2;
  ref::Surface s;
  s.position = ref::pixel_on_plane(ref::dvec3(eye), ref::dvec3(target), ref::dvec3(up),
                                   static_cast<double>(fov_y), 1.0, k_size, k_size, k_middle,
                                   k_middle, 0.0);
  s.normal = ref::dvec3(flat);
  s.view = ref::normalize(ref::dvec3(eye) - s.position);
  s.albedo = ref::dvec3(base_color);
  s.metallic = 1.0;
  double kept[k_sides * 2];
  for (u32 i = 0; i < k_sides * 2; ++i) {
    s.roughness = static_cast<double>(k_roughness[i / 2]);
    const double code = static_cast<double>(pixel(i, k_middle, k_middle)[1]);
    kept[i] = std::pow(code / 255.0, 2.2) / highlight(s, 1.0, i % 2 == 1);
  }
  MESSAGE("under a map of " << map << " the highlight keeps, under the fade's end and past it: off "
                            << kept[0] << " and " << kept[2] << ", on " << kept[1] << " and "
                            << kept[3] << "; " << compared << " pixels, worst " << worst
                            << " of 255 from the reference, worst step with the switch on "
                            << worst_step);
  // The opening holds 0.11 of a lobe this smooth, where the map says 0.90. Bounds of two codes.
  CHECK(kept[2] == doctest::Approx(0.90).epsilon(0.02));
  CHECK(kept[3] == doctest::Approx(0.114).epsilon(0.01));
  CHECK(kept[1] == doctest::Approx(0.114).epsilon(0.01));

  graph.reset();
  gfx::destroy_pipeline(device, on_pipeline);
  gfx::destroy_pipeline(device, off_pipeline);
  raster.destroy(device);
  gfx::destroy_shader_module(device, resolve_module);
  bindless.destroy();
  gfx::destroy_sampler(device, nearest);
  gfx::destroy_image_view(device, occlusion_view);
  gfx::destroy_image(device, occlusion_image);
  scene.destroy(device);
  gfx::destroy_acceleration_structure(device, tlas);
  gfx::destroy_acceleration_structure(device, blas);
  for (gfx::BufferResource* b :
       {&host_color, &params, &vis, &instances, &scratch, &as_indices, &as_vertices,
        &cluster_materials, &materials, &attributes, &triangles, &clusters}) {
    gfx::destroy_buffer(device, *b);
  }
  frames.destroy();
  device.destroy();
}
