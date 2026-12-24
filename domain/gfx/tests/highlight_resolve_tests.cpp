// The resolve's indirect highlight with `gfx::k_spec_highlight_occlusion` unset and set (R458;
// docs/experiments/highlight-occlusion.md), against the CPU reference (brdf_reference.h, `shade`
// and its `highlight`). A level quad seen from 27 degrees up, so the reflected direction is far from
// the normal, under a 2x2 occlusion map, as a smooth metal, a rough metal, a matte dielectric and a
// smooth metal with no map. The quad is drawn through the device's own raster path (raster_path.h).
// Skips only without 64-bit buffer atomics.
#include "brdf_reference.h"
#include "raster_path.h"
#include "scene_fixture.h"

#include <domain/geometry/cluster.h>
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
#include <shaders/visibility_resolve.spv.h>
#include <string>

using namespace engine;
namespace ref = engine::brdf_ref;

TEST_CASE("material resolve: the indirect highlight takes its own direction and occlusion") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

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

  // Read from R: open, half, a quarter and shut, by quadrant (-x -z, +x -z, -x +z, +x +z).
  const u8 occlusion_texels[16] = {255, 0, 0, 255, 128, 0, 0, 255, 64, 0, 0, 255, 0, 0, 0, 255};
  gfx::ImageResource occlusion_image;
  REQUIRE_MESSAGE(gfx::upload_image_2d(device, 2, 2, gfx::Format::R8G8B8A8Unorm, occlusion_texels,
                                       sizeof(occlusion_texels), occlusion_image, &error),
                  error);
  gfx::ImageViewHandle occlusion_view = {};
  REQUIRE(gfx::create_image_view(device, occlusion_image, occlusion_view, &error));
  gfx::SamplerHandle nearest = {};
  REQUIRE(gfx::create_sampler(device, gfx::Filter::Nearest, nearest, &error));
  gfx::BindlessSet bindless;
  REQUIRE(bindless.create(device, gfx::BindlessConfig{}, &error));
  const u32 occlusion_slot =
      bindless.add_sampled_image(occlusion_view, gfx::ImageLayout::ShaderReadOnly);
  const u32 nearest_slot = bindless.add_sampler(nearest);

  constexpr f32 k_strength = 0.75f;
  const Vec3 base_color{0.8f, 0.6f, 0.3f};
  struct Look {
    f32 roughness;
    f32 metallic;
    bool mapped;
    const char* name;
  };
  constexpr u32 k_looks = 4;
  const Look looks[k_looks] = {{0.3f, 1.0f, true, "smooth metal"},
                               {0.6f, 1.0f, true, "rough metal"},
                               {1.0f, 0.0f, true, "matte dielectric"},
                               {0.3f, 1.0f, false, "smooth metal, no map"}};
  gfx::ResolveMaterial material_set[k_looks];
  u32 material_index[k_looks];
  for (u32 i = 0; i < k_looks; ++i) {
    material_index[i] = i;
    material_set[i].albedo = Vec4{base_color, looks[i].roughness};
    material_set[i].emissive = Vec4{0.0f, 0.0f, 0.0f, looks[i].metallic};
    material_set[i].sampler = nearest_slot;
    if (!looks[i].mapped) continue;
    material_set[i].occlusion_texture = occlusion_slot;
    material_set[i].occlusion_strength = k_strength;
  }

  constexpr gfx::BufferUsage k_storage = gfx::BufferUsage::Storage;
  gfx::BufferResource clusters;
  gfx_test::SingleInstance scene;
  gfx::BufferResource triangles;
  gfx::BufferResource attributes;
  gfx::BufferResource materials;
  gfx::BufferResource cluster_materials;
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

  constexpr u32 k_size = 128;
  constexpr u32 k_draws = k_looks * 2;  // each look with the switch off, then on
  const Vec3 eye{0.0f, 4.0f, 8.0f};
  const Vec3 target{};
  const Vec3 up{0.0f, 1.0f, 0.0f};
  const f32 fov_y = radians(60.0f);
  const Mat4 view_proj = perspective_reversed_z(fov_y, 1.0f, 0.1f) * look_at(eye, target, up);
  gfx::BufferResource vis;
  gfx::BufferResource params;
  gfx::BufferResource host_color;
  REQUIRE(gfx::create_buffer(
      device, u64{k_size} * k_size * sizeof(u64),
      k_storage | gfx::BufferUsage::ShaderDeviceAddress | gfx::BufferUsage::TransferDst, false, vis,
      &error));
  REQUIRE(gfx::create_buffer(device, sizeof(gfx::ResolveParams) * k_looks,
                             k_storage | gfx::BufferUsage::ShaderDeviceAddress, true, params,
                             &error));
  REQUIRE(gfx::create_buffer(device, u64{k_size} * k_size * 4 * k_draws,
                             gfx::BufferUsage::TransferDst, true, host_color, &error));

  gfx::FrameContext frames;
  REQUIRE(frames.create(device, 2, &error));
  gfx::ShaderModuleHandle resolve_module =
      gfx::create_shader_module(device, shaders::k_visibility_resolve_spirv,
                                shaders::k_visibility_resolve_spirv_size, &error);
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

  const Vec4 sky{0.2f, 0.3f, 0.4f, 1.0f};
  const Vec3 sun_dir{0.0f, 1.0f, 0.0f};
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
  base.attributes = attributes.address;
  base.mode = static_cast<u32>(gfx::ResolveMode::Shaded);
  base.width = k_size;
  base.height = k_size;
  auto* blocks = static_cast<gfx::ResolveParams*>(params.mapped);
  u64 block_address[k_looks];
  for (u32 i = 0; i < k_looks; ++i) {
    blocks[i] = base;
    blocks[i].cluster_materials = cluster_materials.address + i * sizeof(u32);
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
                            &block_address[i / 2]);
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
  int worst[2] = {0, 0};
  for (u32 look = 0; look < k_looks; ++look) {
    const std::string look_name = looks[look].name;
    CAPTURE(look_name);
    u32 compared = 0;
    int moved = 0;  // how far the reference itself says the switch moves this look
    for (u32 y = 2; y < k_size; y += 5) {
      for (u32 x = 2; x < k_size; x += 5) {
        // A pixel over the horizon has no point on the plane; it lies behind the eye's own ray.
        const ref::Dvec3 along = ref::pixel_direction(
            ref::dvec3(eye), ref::dvec3(target), ref::dvec3(up), static_cast<double>(fov_y), 1.0,
            k_size, k_size, static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5);
        if (along.y >= -1e-3) continue;
        const ref::Dvec3 at =
            ref::pixel_on_plane(ref::dvec3(eye), ref::dvec3(target), ref::dvec3(up),
                                static_cast<double>(fov_y), 1.0, k_size, k_size, x, y, 0.0);
        // Clear of the quad's edge and of the map's two texel edges.
        const double ax = std::fabs(at.x);
        const double az = std::fabs(at.z);
        if (ax > 4.6 || az > 4.6 || ax < 0.4 || az < 0.4) continue;
        const u32 texel = (at.z > 0.0 ? 2u : 0u) + (at.x > 0.0 ? 1u : 0u);
        const double occlusion = looks[look].mapped
                                     ? ref::occlusion_of(occlusion_texels[texel * 4],
                                                         static_cast<double>(k_strength))
                                     : 1.0;
        ref::Surface s;
        s.position = at;
        s.normal = ref::dvec3(flat);
        s.view = ref::normalize(ref::dvec3(eye) - at);
        s.albedo = ref::dvec3(base_color);
        s.roughness = static_cast<double>(looks[look].roughness);
        s.metallic = static_cast<double>(looks[look].metallic);
        int expect[2][3];
        for (u32 on = 0; on < 2; ++on) {
          const ref::Dvec3 linear =
              ref::shade(s, ref::dvec3(sun_dir), 1.0, ref::dvec3(sky), ref::dvec3(base.ground),
                         nullptr, 0, ref::Dvec3{}, false, occlusion, on == 1);
          expect[on][0] = ref::display(linear.x);
          expect[on][1] = ref::display(linear.y);
          expect[on][2] = ref::display(linear.z);
          const u8* got = pixel(look * 2 + on, x, y);
          int here = 0;
          for (u32 c = 0; c < 3; ++c) here = std::max(here, std::abs(int{got[c]} - expect[on][c]));
          worst[on] = std::max(worst[on], here);
          CHECK_MESSAGE(here <= 2, std::string(on == 1 ? "on" : "off")
                                       << " at " << x << "," << y << ": gpu " << int{got[0]} << ","
                                       << int{got[1]} << "," << int{got[2]} << " expected "
                                       << expect[on][0] << "," << expect[on][1] << ","
                                       << expect[on][2]);
        }
        for (u32 c = 0; c < 3; ++c) moved = std::max(moved, std::abs(expect[1][c] - expect[0][c]));
        ++compared;
      }
    }
    MESSAGE(look_name << ": " << compared << " pixels, the switch moves up to " << moved
                      << " of 255");
    CHECK(compared > 100);
    // A smooth metal's highlight is most of what a crease shows, or the case would compare the
    // same picture twice.
    if (look == 0) CHECK(moved > 8);
  }
  MESSAGE("worst difference from the reference, " << std::string(raster.name()) << " path: "
                                                  << worst[0] << " of 255 off, " << worst[1]
                                                  << " on");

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
  for (gfx::BufferResource* b : {&host_color, &params, &vis, &cluster_materials, &materials,
                                 &attributes, &triangles, &clusters}) {
    gfx::destroy_buffer(device, *b);
  }
  frames.destroy();
  device.destroy();
}
