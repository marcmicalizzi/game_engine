// The resolve's indirect highlight by the world's horizon, `gfx::k_spec_highlight_occlusion` at
// `gfx::k_highlight_horizon` (roadmap R539; docs/experiments/highlight-horizon.md, "The form in
// single precision"), against the CPU: brdf_reference.h's `shade` with the highlight's light put in
// place of the ambient at the normal, its share of sky the f32 form's own (highlight_horizon.h).
//
// Two quads under a bright sky over a dark ground, with no sun. A wall seen level, so that the
// horizon its lobes reflect lies across the picture and the share runs from the ground to the sky;
// and a level floor, which has no ground to show. Each as metals of three roughnesses, a
// dielectric, and a metal under an occlusion map, with the constant unset, 0, 1 and 2.
// Then the same quads twice more, for the two lights the first does not have:
//  - a bounce's cache whose every cell lets through a ratio of its own a channel, so the light by
//    the horizon has a gain other than 1;
//  - a frame's sky, whose table is read along the lobe and whose ground is the frame's. The table
//  is
//    made here, a plain function of direction, and what is under its horizon is bright, so that a
//    read under the horizon shows; the double mirror (sky_reference.h) reads it back.
// What each choice should show is worked out before a device is opened, and the cases ask of those
// numbers that the light in question can be seen.
// Skips only without 64-bit buffer atomics.
#include "brdf_reference.h"
#include "raster_path.h"
#include "scene_fixture.h"
#include "sky_reference.h"

#include <domain/geometry/cluster.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/frame.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/highlight_horizon.h>
#include <domain/gfx/highlight_occlusion.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/sky.h>
#include <domain/gfx/view_ray.h>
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
namespace sref = engine::sky_ref;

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

// A frame's sky: the block a frame would have, and the double mirror's of it.
struct FrameSky {
  gfx::SkyParams params;
  sref::Sky sky;
  sref::Tables tables;
  sref::Frame frame;
};

// What lights the quads. The stand-in's two halves; or those through a bounce's cache whose every
// cell lets `through` of them by; or, with `sky`, that frame's sky.
struct World {
  bool bounce = false;
  Vec3 through{1.0f, 1.0f, 1.0f};
  const FrameSky* sky = nullptr;
};

// Halves hold each exactly, and no two channels take the same.
constexpr Vec3 k_through{0.5f, 0.75f, 0.25f};

// highlight_horizon.h's `highlight_horizon_sky_direction` in double.
ref::Dvec3 lifted(ref::Dvec3 lobe) {
  if (lobe.y >= 0.0) return lobe;
  return ref::normalize(ref::Dvec3{lobe.x, 0.0, lobe.z});
}

ref::Dvec3 lobe_of(const ref::Surface& s) {
  return ref::highlight_direction(s.normal, s.view, std::max(ref::dot(s.normal, s.view), 0.0),
                                  ref::alpha_of(s.roughness));
}

// What each choice should show at a point under a frame's sky, linear: the frame's harmonics in the
// diffuse share and in what `off` and `along_lobe` reflect, and for `horizon` the frame's table
// along the lobe over the frame's ground. No sun, no air before the surface, an exposure of 1.
ref::Dvec3 expected_under_sky(const FrameSky& world, const Point& at, Picture picture) {
  const ref::Surface& s = at.surface;
  const double n_dot_v = std::max(ref::dot(s.normal, s.view), 0.0);
  const ref::Dvec3 ambient = sref::ambient(world.frame, s.normal);
  const ref::Dvec3 specular = ref::env_specular_of(s, n_dot_v);
  const ref::Dvec3 off =
      ambient * (ref::env_albedo(s, n_dot_v) * (1.0 - s.metallic) + specular) * at.occlusion;
  if (picture == Unset || picture == Off) return off;
  const ref::Dvec3 lobe = lobe_of(s);
  const ref::Dvec3 light =
      picture == Along
          ? sref::ambient(world.frame, lobe)
          : ref::lerp(world.frame.ground,
                      sref::view_radiance(world.sky, world.tables, lifted(lobe)) + world.sky.night,
                      at.share);
  const double open = ref::highlight_open_share(n_dot_v, ref::alpha_of(s.roughness), at.occlusion);
  return off + specular * (light * open - ambient * at.occlusion);
}

// What each choice should show at a point, linear.
ref::Dvec3 expected(const World& world, const Point& at, Picture picture) {
  if (world.sky != nullptr) return expected_under_sky(*world.sky, at, picture);
  const ref::Surface& s = at.surface;
  const ref::Dvec3 sun{0.0, 1.0, 0.0};
  // The cache's ratio is of the hemisphere's luminance, and the stand-in's is grey: all the light
  // there is here, through the ratio. A ratio of 1 is no cache.
  const ref::Dvec3 through = ref::dvec3(world.through);
  const ref::Dvec3 shaded =
      ref::shade(s, sun, 0.0, ref::dvec3(k_sky), ref::dvec3(k_ground), nullptr, 0, ref::Dvec3{},
                 false, at.occlusion, picture == Along);
  if (picture != Horizon) return shaded * through;
  const ref::Dvec3 over = ref::sky_radiance(ref::dvec3(k_sky));
  const ref::Dvec3 under = ref::ground_radiance(ref::dvec3(k_ground), sun, 0.0, ref::dvec3(k_sky));
  const double n_dot_v = std::max(ref::dot(s.normal, s.view), 0.0);
  const ref::Dvec3 light =
      ref::lerp(under, over, at.share) *
      ref::highlight_open_share(n_dot_v, ref::alpha_of(s.roughness), at.occlusion);
  const ref::Dvec3 ambient = ref::hemisphere_ambient(over, under, s.normal.y);
  return (shaded + ref::env_specular_of(s, n_dot_v) * (light - ambient * at.occlusion)) * through;
}

// The largest difference of any channel of two of them, in codes.
int apart(ref::Dvec3 a, ref::Dvec3 b) {
  return std::max({std::abs(int{ref::display(a.x)} - int{ref::display(b.x)}),
                   std::abs(int{ref::display(a.y)} - int{ref::display(b.y)}),
                   std::abs(int{ref::display(a.z)} - int{ref::display(b.z)})});
}

// The frame's sky the third case draws under. No sun and no moon; air that takes nothing and adds
// nothing. The table is warm and bright along the horizon, more so towards +x, and blue and dark at
// the zenith; its half under the horizon is `loud` in every channel, which nothing may read.
constexpr double k_loud = 4.0;
void make_sky(const Mat4& projection, const Mat4& view, double loud, FrameSky& out) {
  gfx::SkyParams& p = out.params;
  p = gfx::SkyParams{};
  // The heights and the ozone's are divided by; the air itself is nothing.
  p.rayleigh = Vec4{0.0f, 0.0f, 0.0f, 8.0f};
  p.mie_scattering = Vec4{0.0f, 0.0f, 0.0f, 1.2f};
  p.mie_extinction = Vec4{0.0f, 0.0f, 0.0f, 0.8f};
  p.ozone = Vec4{0.0f, 0.0f, 0.0f, 25.0f};
  p.radii = Vec4{6360.0f, 6460.0f, 15.0f, 0.0f};
  p.local_albedo = Vec4{0.30f, 0.20f, 0.10f, 0.0f};
  p.night = Vec4{0.02f, 0.03f, 0.05f, 0.0f};
  p.sun = Vec4{0.0f, 1.0f, 0.0f, 4.65e-3f};
  p.moon = Vec4{0.0f, -1.0f, 0.0f, 4.5e-3f};
  p.camera = Vec4{0.0f, 0.0f, 0.0f, gfx::k_sky_min_altitude_km};
  p.celestial_x = Vec4{1.0f, 0.0f, 0.0f, 0.0f};
  p.celestial_y = Vec4{0.0f, 1.0f, 0.0f, 0.0f};
  p.celestial_z = Vec4{0.0f, 0.0f, 1.0f, 0.0f};
  p.exposure = Vec4{gfx::k_sky_exposure_auto, 0.0f, 40000.0f, 0.75f};
  p.shoulder = 1.0f;  // a clip, as the stand-in's
  p.view_count = 1;
  p.views[0].clip_to_ray = gfx::clip_to_ray(projection, view);
  p.views[0].pixel = Vec4{0.01f, 0.0f, 0.0f, 0.0f};
  out.sky = sref::from_params(p);

  const auto fill = [](sref::Table& t, u32 width, u32 height, sref::Dvec4 value) {
    t.width = width;
    t.height = height;
    t.texels.assign(usize{width} * height, value);
  };
  sref::Tables& tables = out.tables;
  fill(tables.transmittance, gfx::k_sky_transmittance_width, gfx::k_sky_transmittance_height,
       {1.0, 1.0, 1.0, 1.0});
  fill(tables.aerial, gfx::k_sky_aerial_width, gfx::k_sky_aerial_height * gfx::k_sky_aerial_depth,
       {0.0, 0.0, 0.0, 1.0});
  sref::Table& over = tables.sky_view;
  fill(over, gfx::k_sky_view_width, gfx::k_sky_view_height, {loud, loud, loud, 1.0});
  for (u32 y = 0; y < over.height; ++y) {
    for (u32 x = 0; x < over.width; ++x) {
      const ref::Dvec3 dir = sref::view_direction(out.sky, out.sky.altitude, (x + 0.5) / over.width,
                                                  (y + 0.5) / over.height);
      // The halves meet at the horizon as seen from the sky's least height, a little under level. A
      // read at level takes a share of a row between the two, so the rows there are sky as well.
      if (y >= over.height / 2) continue;
      const double level = std::sqrt(dir.x * dir.x + dir.z * dir.z);
      const double glow = 1.0 + 0.4 * (level > 0.0 ? dir.x / level : 0.0);
      const ref::Dvec3 value = ref::lerp(ref::Dvec3{0.60, 0.42, 0.28} * glow,
                                         ref::Dvec3{0.05, 0.12, 0.30}, std::max(dir.y, 0.0));
      over.texels[usize{y} * over.width + x] = {value.x, value.y, value.z, 1.0};
    }
  }
  out.frame = sref::frame(out.sky, tables);
}

Mat4 projection_of() { return perspective_reversed_z(radians(k_fov_y), 1.0f, 0.1f); }
Mat4 view_of(const Quad& quad) { return look_at(quad.eye, Vec3{}, Vec3{0.0f, 1.0f, 0.0f}); }

Vec4 narrowed(sref::Dvec4 v) {
  return Vec4{static_cast<f32>(v.x), static_cast<f32>(v.y), static_cast<f32>(v.z),
              static_cast<f32>(v.w)};
}
Vec4 narrowed(ref::Dvec3 v) { return narrowed(sref::Dvec4{v.x, v.y, v.z, 0.0}); }

// The bounce's cache (gi_cache.h): at this scale every point is on the coarsest level, whose cells
// are 6.4 m, so the read is one level's eight cells. Every cell a quad's points can ask for holds
// `through` over more samples than the read needs to take it whole.
constexpr u32 k_cells = 4096;
constexpr f32 k_cell_scale = 100.0f;
std::vector<u32> bounce_cells(const Quad& quad, Vec3 through) {
  constexpr u32 k_level = gfx::k_gi_levels - 1;
  constexpr u32 k_words = gfx::k_gi_cell_bytes / sizeof(u32);
  constexpr u32 k_samples = 1024;
  static_assert(gfx::gi_cell_mm(k_level) == 6400 && k_samples > gfx::k_gi_confident);
  std::vector<u32> words(gfx::k_gi_header_bytes / sizeof(u32) + usize{k_cells} * (1 + k_words), 0u);
  u32* keys = words.data() + gfx::k_gi_header_bytes / sizeof(u32);
  u32* cells = keys + k_cells;
  const u32 face = gfx::gi_face(quad.normal.x, quad.normal.y, quad.normal.z);
  for (i64 z = -3; z <= 3; ++z) {
    for (i64 y = -3; y <= 3; ++y) {
      for (i64 x = -3; x <= 3; ++x) {
        const u64 hash = gfx::gi_hash(x, y, z, k_level, face);
        u32 slot = gfx::gi_bucket_of(hash, k_cells);
        const u32 end = slot + gfx::k_gi_bucket;
        while (slot < end && keys[slot] != 0u)
          ++slot;
        REQUIRE(slot < end);
        keys[slot] = gfx::gi_key_of(hash);
        u32* cell = cells + usize{slot} * k_words;
        cell[6] = gfx::gi_half_bits(through.x) | (gfx::gi_half_bits(through.y) << 16);
        cell[7] = gfx::gi_half_bits(through.z) | (k_samples << 16);
      }
    }
  }
  return words;
}

// Draws the quad in every look and picture into `out`, k_draws images of k_size squared, RGBA8.
void draw_quad(gfx::Device& device, const Quad& quad, const World& world, std::vector<u8>& out,
               std::string& path) {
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

  // The world's own buffers: a cache of `through` round the origin, or a frame's sky.
  gfx::BufferResource cells;
  gfx::BufferResource sky_tables[3];  // transmittance, sky view, aerial
  gfx::BufferResource sky_frame;
  gfx::BufferResource sky_params;
  if (world.bounce) {
    const std::vector<u32> words = bounce_cells(quad, world.through);
    REQUIRE(gfx::upload_buffer(device, words.data(), words.size() * sizeof(u32), k_storage, cells,
                               &error));
  }
  if (world.sky != nullptr) {
    const sref::Table* sources[3] = {&world.sky->tables.transmittance, &world.sky->tables.sky_view,
                                     &world.sky->tables.aerial};
    for (u32 i = 0; i < 3; ++i) {
      std::vector<Vec4> texels;
      texels.reserve(sources[i]->texels.size());
      for (const sref::Dvec4& t : sources[i]->texels)
        texels.push_back(narrowed(t));
      REQUIRE(gfx::upload_buffer(device, texels.data(), texels.size() * sizeof(Vec4), k_storage,
                                 sky_tables[i], &error));
    }
    gfx::SkyFrame frame;
    for (u32 i = 0; i < 9; ++i)
      frame.sh[i] = narrowed(world.sky->frame.sh[i]);
    frame.ground = narrowed(world.sky->frame.ground);
    frame.exposure = Vec4{1.0f, 0.0f, 0.0f, 0.0f};
    REQUIRE(gfx::upload_buffer(device, &frame, sizeof(frame), k_storage, sky_frame, &error));
    gfx::SkyParams block = world.sky->params;
    block.transmittance = sky_tables[0].address;
    block.sky_view = sky_tables[1].address;
    block.aerial = sky_tables[2].address;
    block.frame = sky_frame.address;
    REQUIRE(gfx::upload_buffer(device, &block, sizeof(block), k_storage, sky_params, &error));
  }

  const Mat4 view_proj = projection_of() * view_of(quad);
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
  if (world.bounce) {
    base.gi_cells = cells.address;
    base.gi_count = k_cells;
    base.gi_cell_scale = k_cell_scale;
    base.gi_flags = gfx::k_gi_read | gfx::gi_flag_numbers(gfx::k_gi_confident, 0);
  }
  if (world.sky != nullptr) base.sky_params = sky_params.address;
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
        for (const gfx::RgImage image : targets)
          b.read(image, gfx::Access::TransferRead);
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
  for (const gfx::PipelineHandle pipeline : pipelines)
    gfx::destroy_pipeline(device, pipeline);
  raster.destroy(device);
  gfx::destroy_shader_module(device, resolve_module);
  bindless.destroy();
  gfx::destroy_sampler(device, nearest);
  gfx::destroy_image_view(device, occlusion_view);
  gfx::destroy_image(device, occlusion_image);
  scene.destroy(device);
  for (gfx::BufferResource* b : {&host_color, &params, &vis, &cluster_materials, &materials,
                                 &attributes, &triangles, &clusters, &cells, &sky_tables[0],
                                 &sky_tables[1], &sky_tables[2], &sky_frame, &sky_params}) {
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
  out.occlusion = look.mapped ? ref::occlusion_of(k_red, static_cast<double>(k_strength)) : 1.0;
  const Vec3 view{static_cast<f32>(s.view.x), static_cast<f32>(s.view.y),
                  static_cast<f32>(s.view.z)};
  const Vec3 f0 = look.metallic == 1.0f ? k_base : Vec3{0.04f};
  out.share = static_cast<double>(
      gfx::highlight_horizon_share(gfx::highlight_horizon_frame(quad.normal, view, Vec3::up()), f0,
                                   static_cast<f32>(ref::alpha_of(s.roughness))));
  return true;
}

const Quad k_quads[2] = {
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

constexpr int k_bar = 2;    // of 255: what the device is held to
constexpr int k_seen = 12;  // what a premise asks to be sure of seeing a light

// Draws `quad` under `world` and holds every look and picture to `expected`.
void compare_with_device(gfx::Device& device, const Quad& quad, const World& world) {
  constexpr usize k_image_bytes = usize{k_size} * k_size * 4;
  std::vector<u8> pictures;
  std::string path;
  draw_quad(device, quad, world, pictures, path);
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
          const ref::Dvec3 linear = expected(world, at, picture);
          const int want[3] = {int{ref::display(linear.x)}, int{ref::display(linear.y)},
                               int{ref::display(linear.z)}};
          const u8* got = image(picture) + (usize{y} * k_size + x) * 4;
          int here = 0;
          for (u32 c = 0; c < 3; ++c)
            here = std::max(here, std::abs(int{got[c]} - want[c]));
          worst[picture] = std::max(worst[picture], here);
          CHECK_MESSAGE(here <= k_bar, "choice " << static_cast<u32>(picture) - 1u << " at " << x
                                                 << "," << y << ": gpu " << int{got[0]} << ","
                                                 << int{got[1]} << "," << int{got[2]}
                                                 << " expected " << want[0] << "," << want[1] << ","
                                                 << want[2] << ", share " << at.share);
        }
      }
    }
    CHECK(compared > 100u);
  }
  MESSAGE(std::string(quad.name) << ", " << path << " path, worst from the references: "
                                 << worst[Off] << " of 255 off, " << worst[Along] << " along_lobe, "
                                 << worst[Horizon] << " horizon");
}

// Opens a device and holds both quads to the references under each one's world.
void compare_both(const World (&worlds)[2]) {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  if (!gfx_test::require(device, {gfx_test::Need::VisibilityBuffer})) return;
  for (u32 i = 0; i < 2; ++i) {
    CAPTURE(std::string(k_quads[i].name));
    compare_with_device(device, k_quads[i], worlds[i]);
  }
  device.destroy();
}

}  // namespace

TEST_CASE("material resolve: the indirect highlight shows a wall the horizon and a floor none") {
  const World world;

  // **The premises, with no device.** By the references alone: the wall's smooth metal reflects
  // both sides of the horizon in this picture, the floor reflects one, and in both the picture of
  // the horizon is not the one along the lobe, by much more than the bar the device is held to. And
  // the occlusion map shows at every point: the same metal without it is out by more than that bar.
  static_assert(k_look_set[4].mapped && !k_look_set[1].mapped);
  static_assert(k_look_set[4].roughness == k_look_set[1].roughness &&
                k_look_set[4].metallic == k_look_set[1].metallic);
  for (const Quad& quad : k_quads) {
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
        const int code = int{ref::display(expected(world, at, Horizon).x)};
        from_off =
            std::max(from_off, std::abs(code - int{ref::display(expected(world, at, Off).x)}));
        from_along =
            std::max(from_along, std::abs(code - int{ref::display(expected(world, at, Along).x)}));
        Point bare;
        Point mapped;
        REQUIRE(point_at(quad, k_look_set[1], x, y, bare));
        REQUIRE(point_at(quad, k_look_set[4], x, y, mapped));
        const int without = int{ref::display(expected(world, bare, Horizon).x)};
        const int with = int{ref::display(expected(world, mapped, Horizon).x)};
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
    REQUIRE(least_by_map > k_bar);
    if (&quad == &k_quads[0]) {
      REQUIRE(least < 0.2);
      REQUIRE(most > 0.8);
      REQUIRE(from_off > k_seen);
    } else {
      REQUIRE(least > 1.0 - 1e-6);
      REQUIRE(from_off <= 1);  // the normal sees the sky alone too; a code for the f32 share
    }
  }

  const World worlds[2];
  compare_both(worlds);
}

// The light by the horizon is scaled by what the scene let through at the normal, as the light
// along the lobe is. Above, nothing is in the way and that gain is 1 to rounding, so a resolve that
// left it out would pass.
TEST_CASE("material resolve: the horizon's light is scaled by what the bounce let through") {
  const World plain;
  const World let{true, k_through, nullptr};
  // **The premise, with no device**: with the gain left out of the highlight, every metal without a
  // map would be this far out, everywhere.
  for (const Quad& quad : k_quads) {
    CAPTURE(std::string(quad.name));
    int least = 255;
    u32 points = 0;
    for (u32 look = 0; look < k_looks; ++look) {
      if (k_look_set[look].metallic != 1.0f || k_look_set[look].mapped) continue;
      for (u32 y = 2; y < k_size; y += 5) {
        for (u32 x = 2; x < k_size; x += 5) {
          Point at;
          if (!point_at(quad, k_look_set[look], x, y, at)) continue;
          ++points;
          least = std::min(least, apart(expected(plain, at, Horizon), expected(let, at, Horizon)));
        }
      }
    }
    MESSAGE(std::string(quad.name) << ", three metals, by the references: " << points
                                   << " points, the gain moves the horizon's highlight by at least "
                                   << least << " of 255");
    REQUIRE(points > 300u);
    REQUIRE(least > k_seen);
  }
  const World worlds[2] = {let, let};
  compare_both(worlds);
}

// Under a frame's sky the light by the horizon is made of other things than the stand-in's two
// colours: the frame's sky table along the lobe, lifted to the horizon where the lobe looks down,
// with the night's glow, and the frame's own ground.
TEST_CASE("material resolve: the horizon's light under a frame's sky is its table's and ground's") {
  FrameSky skies[2];
  World worlds[2];
  const World stand_in;
  for (u32 i = 0; i < 2; ++i) {
    make_sky(projection_of(), view_of(k_quads[i]), k_loud, skies[i]);
    worlds[i].sky = &skies[i];
  }
  // **The references read none of the table's loud half, with no device**: with that light a
  // hundred times louder they give the same numbers to the bit, in every look and picture. A read
  // that took a share of it would stand on a step between two rows, where a device's own rounding
  // of the angle moves the picture.
  for (u32 i = 0; i < 2; ++i) {
    const Quad& quad = k_quads[i];
    CAPTURE(std::string(quad.name));
    FrameSky louder;
    make_sky(projection_of(), view_of(quad), 100.0 * k_loud, louder);
    World by_louder;
    by_louder.sky = &louder;
    u32 asked = 0;
    u32 moved = 0;
    for (const Look& look : k_look_set) {
      for (u32 y = 2; y < k_size; y += 5) {
        for (u32 x = 2; x < k_size; x += 5) {
          Point at;
          if (!point_at(quad, look, x, y, at)) continue;
          for (const Picture picture : {Off, Along, Horizon}) {
            const ref::Dvec3 a = expected(worlds[i], at, picture);
            const ref::Dvec3 b = expected(by_louder, at, picture);
            ++asked;
            if (a.x != b.x || a.y != b.y || a.z != b.z) ++moved;
          }
        }
      }
    }
    CHECK(asked > 1500u);
    CHECK_MESSAGE(moved == 0u, moved << " of " << asked << " answers read the loud half");
  }
  // **The premises, with no device**, on the smooth metal, whose picture is the highlight alone:
  // each light a resolve could take in place of the right one, and how far out it would be. The
  // last, `from_loud_half`, is no light a resolve could take: its read of the sky gives the frame's
  // ground under level and never the table (`sky_environment`, sky.slang), so one that did not lift
  // the lobe would show that ground, which no number here measures. It says that the table's half
  // under the horizon is loud enough to be seen by whatever did read it.
  for (u32 i = 0; i < 2; ++i) {
    const Quad& quad = k_quads[i];
    const FrameSky& sky = skies[i];
    CAPTURE(std::string(quad.name));
    double least = 1.0;
    double most = 0.0;
    u32 points = 0;
    u32 down = 0;  // where the lobe looks under the horizon
    int from_off = 0;
    int from_along = 0;
    int from_stand_in = 255;  // the least: the stand-in's two colours in place of the frame's
    int from_no_night = 0;
    int from_loud_half = 0;  // the table itself read where the lobe looks under the horizon
    for (u32 y = 2; y < k_size; y += 5) {
      for (u32 x = 2; x < k_size; x += 5) {
        Point at;
        if (!point_at(quad, k_look_set[0], x, y, at)) continue;
        ++points;
        least = std::min(least, at.share);
        most = std::max(most, at.share);
        const ref::Dvec3 right = expected(worlds[i], at, Horizon);
        from_off = std::max(from_off, apart(right, expected(worlds[i], at, Off)));
        from_along = std::max(from_along, apart(right, expected(worlds[i], at, Along)));
        from_stand_in = std::min(from_stand_in, apart(right, expected(stand_in, at, Horizon)));
        const ref::Surface& s = at.surface;
        const ref::Dvec3 specular =
            ref::env_specular_of(s, std::max(ref::dot(s.normal, s.view), 0.0));
        const ref::Dvec3 lobe = lobe_of(s);
        from_no_night =
            std::max(from_no_night, apart(right, right - specular * sky.sky.night * at.share));
        if (lobe.y >= 0.0) continue;
        ++down;
        const ref::Dvec3 loud = sref::view_radiance(sky.sky, sky.tables, lobe);
        const ref::Dvec3 taken = sref::view_radiance(sky.sky, sky.tables, lifted(lobe));
        from_loud_half =
            std::max(from_loud_half, apart(right, right + specular * (loud - taken) * at.share));
      }
    }
    MESSAGE(std::string(quad.name)
            << ", smooth metal under a frame's sky, by the references: " << points << " points, "
            << down << " with the lobe under the horizon, the sky's share " << least << " to "
            << most << "; the horizon's picture is up to " << from_off << " of 255 from off, "
            << from_along << " from along_lobe, at least " << from_stand_in
            << " from the stand-in's colours, up to " << from_no_night
            << " from one with no night, up to " << from_loud_half
            << " from the table's loud half, read under the horizon");
    REQUIRE(points > 100u);
    REQUIRE(from_off > k_seen);
    REQUIRE(from_along > k_seen);
    REQUIRE(from_stand_in > k_bar);
    REQUIRE(from_no_night > k_bar);
    if (i == 0) {
      REQUIRE(least < 0.2);
      REQUIRE(most > 0.8);
      REQUIRE(down > 50u);
      REQUIRE(down < points - 50u);
      REQUIRE(from_loud_half > k_seen);
    } else {
      REQUIRE(down == 0u);
    }
  }
  compare_both(worlds);
}
