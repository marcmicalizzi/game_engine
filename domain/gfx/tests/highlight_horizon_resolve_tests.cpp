// The resolve's indirect highlight by the world's horizon, `gfx::k_spec_highlight_occlusion` at
// `gfx::k_highlight_horizon` (roadmap R539; docs/experiments/highlight-horizon.md, "The form in
// single precision"), against the CPU: brdf_reference.h's `shade` with the highlight's light put in
// place of the ambient at the normal, its share of sky the f32 form's own (highlight_horizon.h).
//
// Two quads under a bright sky over a dark ground, with no sun. A wall seen level, so that the
// horizon its lobes reflect lies across the picture and the share runs from the ground to the sky;
// and a level floor, which has no ground to show. Each as metals of three roughnesses, a
// dielectric, and a metal under an occlusion map, with the constant unset, 0, 1 and 2.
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
#include <domain/gfx/highlight_horizon.h>
#include <domain/gfx/highlight_occlusion.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/visibility_resolve.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <shaders/visibility_resolve.spv.h>
#include <string>
#include <vector>

using namespace engine;
namespace ref = engine::brdf_ref;

namespace {

struct Quad {
  const char* name;
  Vec3 positions[4];  // counter-clockwise seen from the eye, through the origin's plane
  Vec3 normal;
  Vec3 eye;     // looking at the origin
  double held;  // how far from the origin, by any axis, a pixel is compared
};

struct Look {
  f32 roughness;
  f32 metallic;
  bool mapped;
  const char* name;
};
constexpr u32 k_looks = 5;
constexpr Look k_look_set[k_looks] = {{0.2f, 1.0f, false, "smooth metal"},
                                      {0.4f, 1.0f, false, "rough metal"},
                                      {0.8f, 1.0f, false, "matte metal"},
                                      {0.4f, 0.0f, false, "dielectric"},
                                      {0.4f, 1.0f, true, "rough metal under a map"}};

// The pictures of a look, in order.
enum Picture : u32 { Unset, Off, Along, Horizon };
constexpr u32 k_pictures = 4;
constexpr u32 k_draws = k_looks * k_pictures;
constexpr u32 k_size = 128;

constexpr u8 k_red = 128;  // the occlusion map's one texel
constexpr f32 k_strength = 0.75f;
constexpr Vec3 k_base{0.9f, 0.7f, 0.5f};
constexpr Vec4 k_sky{2.0f, 2.0f, 2.0f, 1.0f};
constexpr Vec4 k_ground{0.1f, 0.1f, 0.1f, 0.0f};
constexpr f32 k_fov_y = 60.0f;

struct Point {
  ref::Surface surface;
  double occlusion = 1.0;
  double share = 0.0;  // of the lobe above the horizon, by the f32 form
};

// What each choice should show at a point, linear.
ref::Dvec3 expected(const Point& at, Picture picture) {
  const ref::Surface& s = at.surface;
  const ref::Dvec3 sun{0.0, 1.0, 0.0};
  const ref::Dvec3 shaded =
      ref::shade(s, sun, 0.0, ref::dvec3(k_sky), ref::dvec3(k_ground), nullptr, 0, ref::Dvec3{},
                 false, at.occlusion, picture == Along);
  if (picture != Horizon) return shaded;
  const ref::Dvec3 over = ref::sky_radiance(ref::dvec3(k_sky));
  const ref::Dvec3 under = ref::ground_radiance(ref::dvec3(k_ground), sun, 0.0, ref::dvec3(k_sky));
  const double n_dot_v = std::max(ref::dot(s.normal, s.view), 0.0);
  const ref::Dvec3 light =
      ref::lerp(under, over, at.share) *
      ref::highlight_open_share(n_dot_v, ref::alpha_of(s.roughness), at.occlusion);
  const ref::Dvec3 ambient = ref::hemisphere_ambient(over, under, s.normal.y);
  return shaded + ref::env_specular_of(s, n_dot_v) * (light - ambient * at.occlusion);
}

// Draws the quad in every look and picture into `out`, k_draws images of k_size squared, RGBA8.
void draw_quad(gfx::Device& device, const Quad& quad, std::vector<u8>& out, std::string& path) {
  std::string error;
  const u32 indices[6] = {0, 1, 2, 0, 2, 3};
  const Vec3 normals[4] = {quad.normal, quad.normal, quad.normal, quad.normal};
  const Vec2 uvs[4] = {Vec2{0.0f, 0.0f}, Vec2{1.0f, 0.0f}, Vec2{1.0f, 1.0f}, Vec2{0.0f, 1.0f}};
  geometry::AttributeSource source;
  source.normals = normals;
  source.uvs = uvs;
  geometry::ClusterMesh mesh;
  REQUIRE(geometry::build_clusters(quad.positions, indices, geometry::ClusterBuildOptions{}, mesh,
                                   &error, source));

  const u8 texel[4] = {k_red, 0, 0, 255};
  gfx::ImageResource occlusion_image;
  REQUIRE_MESSAGE(gfx::upload_image_2d(device, 1, 1, gfx::Format::R8G8B8A8Unorm, texel,
                                       sizeof(texel), occlusion_image, &error),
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

  gfx::ResolveMaterial material_set[k_looks];
  u32 material_index[k_looks];
  for (u32 i = 0; i < k_looks; ++i) {
    material_index[i] = i;
    material_set[i].albedo = Vec4{k_base, k_look_set[i].roughness};
    material_set[i].emissive = Vec4{0.0f, 0.0f, 0.0f, k_look_set[i].metallic};
    material_set[i].sampler = nearest_slot;
    if (!k_look_set[i].mapped) continue;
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

  const Mat4 view_proj = perspective_reversed_z(radians(k_fov_y), 1.0f, 0.1f) *
                         look_at(quad.eye, Vec3{}, Vec3{0.0f, 1.0f, 0.0f});
  constexpr u64 k_image_bytes = u64{k_size} * k_size * 4;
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
  REQUIRE(gfx::create_buffer(device, k_image_bytes * k_draws, gfx::BufferUsage::TransferDst, true,
                             host_color, &error));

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
  gfx::PipelineHandle pipelines[k_pictures] = {};
  for (u32 i = 0; i < k_pictures; ++i) {
    gfx::GraphicsPipelineDesc desc;
    desc.vertex = resolve_module;
    desc.vertex_entry = "vs_fullscreen";
    desc.fragment = resolve_module;
    desc.fragment_entry = "fs_resolve";
    desc.layout = bindless.pipeline_layout();
    desc.color_format = gfx::Format::R8G8B8A8Unorm;
    if (i == Off) desc.specialization.set(gfx::k_spec_highlight_occlusion, 0u);
    if (i == Along)
      desc.specialization.set(gfx::k_spec_highlight_occlusion, gfx::k_highlight_along_lobe);
    if (i == Horizon)
      desc.specialization.set(gfx::k_spec_highlight_occlusion, gfx::k_highlight_horizon);
    REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, desc, pipelines[i], &error), error);
  }

  gfx::ClusterDrawParams draw{};
  draw.view_proj = view_proj;
  draw.clusters = clusters.address;
  draw.mesh = scene.meshes.address;
  draw.instances = scene.instances.address;
  draw.triangles = triangles.address;
  draw.visibility = vis.address;
  draw.extent = gfx::draw_extent(k_size, k_size);

  gfx::ResolveParams base{};
  base.sky = k_sky;
  base.ground = k_ground;
  base.sun = Vec4{0.0f, 1.0f, 0.0f, 0.0f};  // no light of its own, nor any off the ground
  base.camera = Vec4{quad.eye, 0.0f};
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
          cb.bind_pipeline(gfx::BindPoint::Graphics, pipelines[i % k_pictures]);
          bindless.bind(cb, gfx::BindPoint::Graphics);
          cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0, sizeof(u64),
                            &block_address[i / k_pictures]);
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
          region.bufferOffset = k_image_bytes * i;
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
  const u8* bytes = static_cast<const u8*>(host_color.mapped);
  out.assign(bytes, bytes + k_image_bytes * k_draws);
  path = raster.name();

  graph.reset();
  for (const gfx::PipelineHandle pipeline : pipelines) gfx::destroy_pipeline(device, pipeline);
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
}

// The surface point pixel (x, y) shows in `look`; false where it shows none clear of the edge.
bool point_at(const Quad& quad, const Look& look, u32 x, u32 y, Point& out) {
  const ref::Dvec3 eye = ref::dvec3(quad.eye);
  const ref::Dvec3 normal = ref::dvec3(quad.normal);
  const ref::Dvec3 onward = ref::normalize(ref::pixel_direction(
      eye, ref::Dvec3{}, ref::Dvec3{0.0, 1.0, 0.0}, static_cast<double>(radians(k_fov_y)), 1.0,
      k_size, k_size, static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5));
  const double facing = ref::dot(onward, normal);
  if (facing >= -1e-3) return false;
  const ref::Dvec3 at = eye + onward * (-ref::dot(eye, normal) / facing);
  if (std::max({std::fabs(at.x), std::fabs(at.y), std::fabs(at.z)}) > quad.held) return false;
  ref::Surface& s = out.surface;
  s.position = at;
  s.normal = normal;
  s.view = -onward;
  s.albedo = ref::dvec3(k_base);
  s.roughness = static_cast<double>(look.roughness);
  s.metallic = static_cast<double>(look.metallic);
  out.occlusion =
      look.mapped ? ref::occlusion_of(k_red, static_cast<double>(k_strength)) : 1.0;
  const Vec3 view{static_cast<f32>(s.view.x), static_cast<f32>(s.view.y),
                  static_cast<f32>(s.view.z)};
  const Vec3 f0 = look.metallic == 1.0f ? k_base : Vec3{0.04f};
  out.share = static_cast<double>(gfx::highlight_horizon_share(
      gfx::highlight_horizon_frame(quad.normal, view, Vec3::up()), f0,
      static_cast<f32>(ref::alpha_of(s.roughness))));
  return true;
}

}  // namespace

TEST_CASE("material resolve: the indirect highlight shows a wall the horizon and a floor none") {
  const Quad quads[2] = {
      {"wall",
       {Vec3{-3.0f, -3.0f, 0.0f}, Vec3{3.0f, -3.0f, 0.0f}, Vec3{3.0f, 3.0f, 0.0f},
        Vec3{-3.0f, 3.0f, 0.0f}},
       Vec3{0.0f, 0.0f, 1.0f},
       Vec3{4.0f, 0.0f, 4.0f},
       2.8},
      {"floor",
       {Vec3{-5.0f, 0.0f, 5.0f}, Vec3{5.0f, 0.0f, 5.0f}, Vec3{5.0f, 0.0f, -5.0f},
        Vec3{-5.0f, 0.0f, -5.0f}},
       Vec3{0.0f, 1.0f, 0.0f},
       Vec3{0.0f, 4.0f, 8.0f},
       4.6},
  };

  // **The premises, with no device.** By the references alone: the wall's smooth metal reflects
  // both sides of the horizon in this picture, the floor reflects one, and in both the picture of
  // the horizon is not the one along the lobe, by much more than the bar the device is held to. And
  // the occlusion map shows at every point: the same metal without it is out by more than that bar.
  constexpr int k_seen = 12;
  static_assert(k_look_set[4].mapped && !k_look_set[1].mapped);
  static_assert(k_look_set[4].roughness == k_look_set[1].roughness &&
                k_look_set[4].metallic == k_look_set[1].metallic);
  for (const Quad& quad : quads) {
    CAPTURE(std::string(quad.name));
    double least = 1.0;
    double most = 0.0;
    int from_off = 0;
    int from_along = 0;
    int least_by_map = 255;
    u32 points = 0;
    for (u32 y = 2; y < k_size; y += 5) {
      for (u32 x = 2; x < k_size; x += 5) {
        Point at;
        if (!point_at(quad, k_look_set[0], x, y, at)) continue;
        ++points;
        least = std::min(least, at.share);
        most = std::max(most, at.share);
        const int code = int{ref::display(expected(at, Horizon).x)};
        from_off = std::max(from_off, std::abs(code - int{ref::display(expected(at, Off).x)}));
        from_along =
            std::max(from_along, std::abs(code - int{ref::display(expected(at, Along).x)}));
        Point bare;
        Point mapped;
        REQUIRE(point_at(quad, k_look_set[1], x, y, bare));
        REQUIRE(point_at(quad, k_look_set[4], x, y, mapped));
        const int without = int{ref::display(expected(bare, Horizon).x)};
        const int with = int{ref::display(expected(mapped, Horizon).x)};
        least_by_map = std::min(least_by_map, std::abs(without - with));
      }
    }
    MESSAGE(std::string(quad.name)
            << ", smooth metal, by the references: " << points << " points, the sky's share "
            << least << " to " << most << ", the choice moves up to " << from_off
            << " of 255 from off and " << from_along << " from along_lobe; the map moves the rough "
            << "metal's horizon by at least " << least_by_map);
    REQUIRE(points > 100u);
    REQUIRE(from_along > k_seen);
    REQUIRE(least_by_map > 2);  // the device's bar, below
    if (&quad == &quads[0]) {
      REQUIRE(least < 0.2);
      REQUIRE(most > 0.8);
      REQUIRE(from_off > k_seen);
    } else {
      REQUIRE(least > 1.0 - 1e-6);
      REQUIRE(from_off <= 1);  // the normal sees the sky alone too; a code for the f32 share
    }
  }

  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;

  constexpr usize k_image_bytes = usize{k_size} * k_size * 4;
  for (const Quad& quad : quads) {
    CAPTURE(std::string(quad.name));
    std::vector<u8> pictures;
    std::string path;
    draw_quad(device, quad, pictures, path);
    REQUIRE(pictures.size() == k_image_bytes * k_draws);
    int worst[k_pictures] = {};
    for (u32 look = 0; look < k_looks; ++look) {
      CAPTURE(std::string(k_look_set[look].name));
      const auto image = [&](u32 picture) {
        return pictures.data() + k_image_bytes * (look * k_pictures + picture);
      };
      // Off is the picture of a pipeline that never named the constant, to the byte.
      CHECK(std::memcmp(image(Unset), image(Off), k_image_bytes) == 0);
      u32 compared = 0;
      for (u32 y = 2; y < k_size; y += 5) {
        for (u32 x = 2; x < k_size; x += 5) {
          Point at;
          if (!point_at(quad, k_look_set[look], x, y, at)) continue;
          ++compared;
          for (const Picture picture : {Off, Along, Horizon}) {
            const ref::Dvec3 linear = expected(at, picture);
            const int want[3] = {int{ref::display(linear.x)}, int{ref::display(linear.y)},
                                 int{ref::display(linear.z)}};
            const u8* got = image(picture) + (usize{y} * k_size + x) * 4;
            int here = 0;
            for (u32 c = 0; c < 3; ++c) here = std::max(here, std::abs(int{got[c]} - want[c]));
            worst[picture] = std::max(worst[picture], here);
            CHECK_MESSAGE(here <= 2, "choice " << static_cast<u32>(picture) - 1u << " at " << x
                                               << "," << y << ": gpu " << int{got[0]} << ","
                                               << int{got[1]} << "," << int{got[2]} << " expected "
                                               << want[0] << "," << want[1] << "," << want[2]
                                               << ", share " << at.share);
          }
        }
      }
      CHECK(compared > 100u);
    }
    MESSAGE(std::string(quad.name) << ", " << path << " path, worst from the references: "
                                   << worst[Off] << " of 255 off, " << worst[Along]
                                   << " along_lobe, " << worst[Horizon] << " horizon");
  }
  device.destroy();
}
