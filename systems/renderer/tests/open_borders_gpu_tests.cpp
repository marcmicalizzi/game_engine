// A module's held open borders, drawn (geometry.md, "A module's open borders, held when its file
// asks"; roadmap G348). Copies of one strip of ground laid edge to edge over a floor of their own,
// seen from views that lie wholly inside the strips: every pixel has to name a strip, and one that
// names the floor or nothing is a gap in a joint. By the ids and not by colour, on the mesh, vertex
// and software rasterizers and the ray visibility pass, at cuts of 1, 2 and 4 pixels of error.
//
//   - **End to end**, along the strip's largest extent, the two rows of a held joint are the same
//     points of the 16-bit grid, so no pixel is a gap; the same strips from a file that does not
//     ask have gaps, or the views prove nothing.
//   - **Side by side**, across its short way, the second row stands off the grid by up to half a
//     step, under a millimetre here, on the paths that draw the grid. The count is said, and held
//     only to be under the count of the strips that did not ask. These strips' relief is turned a
//     quarter, so that the long edges carry the ends' kind of profile: the other strip's are
//     straight runs of grain, which the first coarser level thins without moving. The strips that
//     did not ask part by a fraction of a pixel, so the joint is looked at in many places and from
//     both sides, and judged where they do. If they part in none, the case stops, for it has shown
//     nothing.
//
// **The software path leaves out a triangle whose pixel box is over 64 by 64**, or with a corner
// behind the camera (cluster_sw_raster.slang): a frame gives it only clusters under 32 pixels
// across and the hardware draws the rest (`RasterMode::Auto`), where `RasterMode::Software` gives
// it everything. So a pixel such a triangle covers is counted by itself (`left_out`) and is no gap,
// every other pixel that names no strip is one, and a view is judged by the cuts at which the path
// left nothing out.
//
// **A seam is a hole the path leaves with nothing coarse drawn**: a pixel that is a gap in the same
// view drawn at full detail, before the cuts. Pixel for pixel it is counted by itself at each cut
// (`seams`) and is no gap. The rasterizers are held to none; the ray path's are printed, since a
// ray within a float step of an edge two strips share can miss both (inferred; roadmap R582).
//
// A path is passed over, with a message, only where the device has not got what it needs; a scene
// that does not load or is not created fails, and so does a run in which no path was drawn.
#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>
#include <open_border_module.h>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_picture_width = 96;
constexpr u32 k_picture_height = 256;

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  // False for one thing only, a device that has not got what the path needs. A scene that does not
  // load and one that cannot be created are failures and not a path to skip.
  bool build(const gfx::Device& device, const SceneDesc& desc, const RenderSettings& settings) {
    const bool loaded = load_scene(desc, data, error);
    REQUIRE_MESSAGE(loaded, "the scene did not load: " << error);
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = unavailable_reason(availability, device);
      return false;
    }
    const bool scene_made = scene.create(device, data, resolved, &error);
    REQUIRE_MESSAGE(scene_made, "the GPU scene was not created: " << error);
    SceneRenderer::Desc rd;
    rd.width = k_picture_width;
    rd.height = k_picture_height;
    const bool renderer_made = renderer.create(device, scene, resolved, rd, &error);
    REQUIRE_MESSAGE(renderer_made, "the renderer was not created: " << error);
    return true;
  }
};

// The strip's long edges are one profile as well as its ends: its relief across the width repeats
// every seven cells and its crown is zero at both.
test::OpenBorderModuleOptions strip_options() {
  test::OpenBorderModuleOptions options;
  options.width = 56;
  return options;
}

// One kind of strips, asked or not, as two files: the strip laid end to end, and the one laid side
// by side, whose relief is turned a quarter.
struct StripFiles {
  std::string lengthwise;
  std::string sideways;

  bool empty() const { return lengthwise.empty() || sideways.empty(); }
};

StripFiles write_strips(const std::string& dir, const std::string& stem,
                        const std::string& node_extras) {
  test::OpenBorderModuleOptions options = strip_options();
  StripFiles files;
  files.lengthwise = test::write_part_border_gltf(test::make_open_border_module(options), dir, stem,
                                                  ~0u, node_extras);
  options.turned = true;
  files.sideways = test::write_part_border_gltf(test::make_open_border_module(options), dir,
                                                stem + "_turned", ~0u, node_extras);
  return files;
}

// The strips' z is up and the world's is y: x stays, z becomes y and y becomes -z.
SceneInstance laid_flat(u32 mesh, Vec3 at) {
  SceneInstance instance;
  instance.mesh = mesh;
  instance.transform.position = at;
  instance.transform.rotation =
      quat_from_axis_angle(Vec3{1.0f, 0.0f, 0.0f}, -0.5f * std::numbers::pi_v<f32>);
  return instance;
}

// `strips` copies `step` apart, along x or across it, and the floor three metres under them, the
// last instance.
SceneDesc strips_over_floor(const StripFiles& files, const std::string& floor,
                            const std::string& ddc, u32 strips, Vec3 step) {
  SceneDesc desc;
  desc.ddc = ddc;
  desc.meshes.push_back(step.x > 0.0f ? files.lengthwise : files.sideways);
  desc.meshes.push_back(floor);
  for (u32 i = 0; i < strips; ++i)
    desc.instances.push_back(laid_flat(0, step * static_cast<f32>(i)));
  desc.instances.push_back(laid_flat(1, Vec3{0.0f, -3.0f, 0.0f}));
  return desc;
}

test::PartBorderWall make_floor() {
  test::PartBorderWall floor;
  for (const Vec2 p : {Vec2{-400.0f, -400.0f}, Vec2{600.0f, -400.0f}, Vec2{600.0f, 400.0f},
                       Vec2{-400.0f, 400.0f}}) {
    floor.positions.push_back(Vec3{p.x, p.y, 0.0f});
    floor.uvs.push_back(Vec2{p.x / 1024.0f, p.y / 1024.0f});
  }
  test::PartBorderWallPart part;
  test::add_wall_quad(floor, 0, 1, 2, 3);
  part.index_count = floor.indices.size();
  floor.parts.push_back(part);
  return floor;
}

Camera looking(WorldPos eye, WorldPos at, f32 fov_y) {
  Camera camera;
  camera.position = eye;
  camera.target = at;
  camera.fov_y = fov_y;
  return camera;
}

// ---- what the software path leaves out ----------------------------------------------------------

// `k_max_bbox_pixels` in cluster_sw_raster.slang.
constexpr f64 k_software_box_pixels = 64.0 * 64.0;
// The shader places a corner in float32 and this file in float64, about 1/10,000 of a pixel apart
// here: a place this close to a line may fall on either side of it.
constexpr f64 k_place_slack_px = 1.0 / 1024.0;

// A triangle's corners in the picture: pixel x and y, each times w, and w.
struct PictureTriangle {
  f64 x[3] = {};
  f64 y[3] = {};
  f64 w[3] = {};

  bool behind() const { return w[0] <= 1e-6 || w[1] <= 1e-6 || w[2] <= 1e-6; }

  // The pixels of the box the shader walks, clamped to the picture as it clamps it, with every
  // side moved out by `grow`. Of a triangle in front of the camera.
  f64 box_pixels(f64 grow) const {
    f64 lo_x = 1e30, lo_y = 1e30, hi_x = -1e30, hi_y = -1e30;
    for (u32 k = 0; k < 3; ++k) {
      lo_x = std::min(lo_x, x[k] / w[k] - grow);
      hi_x = std::max(hi_x, x[k] / w[k] + grow);
      lo_y = std::min(lo_y, y[k] / w[k] - grow);
      hi_y = std::max(hi_y, y[k] / w[k] + grow);
    }
    const f64 width = std::min(std::ceil(hi_x), static_cast<f64>(k_picture_width) - 1.0) -
                      std::max(std::floor(lo_x), 0.0) + 1.0;
    const f64 height = std::min(std::ceil(hi_y), static_cast<f64>(k_picture_height) - 1.0) -
                       std::max(std::floor(lo_y), 0.0) + 1.0;
    return width > 0.0 && height > 0.0 ? width * height : 0.0;
  }

  // Whether the ray through the centre of this pixel meets it: inside its three edges, each a line
  // of the picture wherever the corners stand, those behind the camera with them.
  bool covers(u32 pixel_x, u32 pixel_y) const {
    const f64 px = static_cast<f64>(pixel_x) + 0.5, py = static_cast<f64>(pixel_y) + 0.5;
    f64 line[3][3];
    for (u32 k = 0; k < 3; ++k) {
      const u32 a = (k + 1) % 3, b = (k + 2) % 3;
      line[k][0] = y[a] * w[b] - w[a] * y[b];
      line[k][1] = w[a] * x[b] - x[a] * w[b];
      line[k][2] = x[a] * y[b] - y[a] * x[b];
    }
    const f64 area = line[0][0] * x[0] + line[0][1] * y[0] + line[0][2] * w[0];
    if (area == 0.0) return false;
    for (const auto& edge : line) {
      const f64 inside = (edge[0] * px + edge[1] * py + edge[2]) * (area < 0.0 ? -1.0 : 1.0);
      if (inside < -k_place_slack_px * std::hypot(edge[0], edge[1])) return false;
    }
    return true;
  }
};

u64 triangle_key(u32 instance, u32 cluster, u32 triangle) {
  return u64{instance} << 40 | u64{cluster} << 8 | triangle;
}

// The strips' triangles the software path leaves out of one picture.
struct LeftOut {
  std::vector<PictureTriangle> triangles;
  std::vector<u64> surely;  // of those, the ones no rounding puts under the limit; sorted keys

  bool covers(u32 x, u32 y) const {
    return std::any_of(triangles.begin(), triangles.end(),
                       [&](const PictureTriangle& t) { return t.covers(x, y); });
  }
};

// Over the clusters `whole` names, which is the same view at the same cut drawn by a path that
// leaves nothing out: the cull pass chooses one cut whichever path draws it.
LeftOut left_out_of(const CapturedFrame& whole, const SceneData& data, const Camera& camera,
                    u32 strips) {
  std::vector<u64> clusters;
  for (u32 p = 0; p < whole.width * whole.height; ++p) {
    const u32 instance = whole.ids[p * k_id_words];
    if (instance < strips)
      clusters.push_back(triangle_key(instance, whole.ids[p * k_id_words + 1], 0));
  }
  std::sort(clusters.begin(), clusters.end());
  clusters.erase(std::unique(clusters.begin(), clusters.end()), clusters.end());

  ViewSet views;
  REQUIRE(views.build(ViewSetDesc{}, k_picture_width, k_picture_height));
  views.update(camera);
  const Mat4& view_proj = views[0].view_proj;
  const WorldEye eye = frame_eye(camera);
  const geometry::ClusterMesh& mesh = data.lod.mesh;
  REQUIRE(mesh.quantized.size() >= mesh.vertices.size() * 3);
  LeftOut out;
  for (const u64 key : clusters) {
    const u32 instance_index = static_cast<u32>(key >> 40);
    const u32 cluster_index = static_cast<u32>(key >> 8);
    const gfx::InstanceDesc& instance = data.instances[instance_index];
    const geometry::ClusterMeshPart& part = data.parts[instance.mesh];
    const geometry::ClusterDesc& cluster = mesh.clusters[cluster_index];
    const Vec3 from_eye = relative(
        WorldCell{instance.cell, Vec3{instance.rows[0].w, instance.rows[1].w, instance.rows[2].w}},
        eye);
    const f64 at[3] = {static_cast<f64>(from_eye.x), static_cast<f64>(from_eye.y),
                       static_cast<f64>(from_eye.z)};
    const f64 step = static_cast<f64>(part.quant_scale);
    for (u32 t = 0; t < cluster.triangle_count; ++t) {
      const u32 packed = mesh.triangles[cluster.triangle_offset + t];
      PictureTriangle triangle;
      for (u32 k = 0; k < 3; ++k) {
        // The point the rasterizers draw: the mesh's own grid, not the floats.
        const u32 v = (cluster.vertex_offset + geometry::ClusterMesh::unpack(packed, k)) * 3;
        const f64 p[3] = {
            static_cast<f64>(part.quant_origin.x) + static_cast<f64>(mesh.quantized[v]) * step,
            static_cast<f64>(part.quant_origin.y) + static_cast<f64>(mesh.quantized[v + 1]) * step,
            static_cast<f64>(part.quant_origin.z) + static_cast<f64>(mesh.quantized[v + 2]) * step};
        f64 clip[4] = {static_cast<f64>(view_proj.at(0, 3)), static_cast<f64>(view_proj.at(1, 3)),
                       static_cast<f64>(view_proj.at(2, 3)), static_cast<f64>(view_proj.at(3, 3))};
        for (u32 axis = 0; axis < 3; ++axis) {
          const Vec4& row = instance.rows[axis];
          const f64 q = static_cast<f64>(row.x) * p[0] + static_cast<f64>(row.y) * p[1] +
                        static_cast<f64>(row.z) * p[2] + at[axis];
          for (u32 r = 0; r < 4; ++r)
            clip[r] += static_cast<f64>(view_proj.at(r, axis)) * q;
        }
        triangle.x[k] = (clip[0] * 0.5 + clip[3] * 0.5) * static_cast<f64>(k_picture_width);
        triangle.y[k] = (clip[3] * 0.5 - clip[1] * 0.5) * static_cast<f64>(k_picture_height);
        triangle.w[k] = clip[3];
      }
      const bool behind = triangle.behind();
      if (!behind && triangle.box_pixels(k_place_slack_px) <= k_software_box_pixels) continue;
      out.triangles.push_back(triangle);
      if (behind || triangle.box_pixels(-k_place_slack_px) > k_software_box_pixels)
        out.surely.push_back(triangle_key(instance_index, cluster_index, t));
    }
  }
  std::sort(out.surely.begin(), out.surely.end());
  return out;
}

// What one picture says of the strips.
struct Counts {
  u32 gaps = 0;    // pixels that name no strip, but for `left_out` and `seams`
  u32 strips = 0;  // pixels that name one
  // Pixels that name no strip and that a triangle this path leaves out by design covers.
  u32 left_out = 0;
  u32 seams = 0;  // pixels that would be gaps, and are gaps of the same view at full detail
  // Pixels beside or above one of another strip that is drawn at another level, by the clusters
  // the two name: a joint whose two sides are different cuts, which is where a gap can be.
  u32 uneven = 0;
};

// `left_out` is null for a path that draws every triangle. `seams` is the view's, in order of the
// pixels, and `gap_pixels` takes the gaps' places in that order, where it is asked for.
Counts count_pixels(const CapturedFrame& shot, const SceneData& data, u32 strips,
                    const LeftOut* left_out, const std::vector<u32>& seams,
                    std::vector<u32>* gap_pixels = nullptr) {
  Counts out;
  const auto strip_at = [&](u32 p) { return shot.ids[p * k_id_words]; };
  const auto level_at = [&](u32 p) {
    const u32 cluster = shot.ids[p * k_id_words + 1];
    return cluster < data.lod.lod.size() ? data.lod.lod[cluster].level : ~0u;
  };
  const auto uneven = [&](u32 a, u32 b) {
    return strip_at(b) < strips && strip_at(a) != strip_at(b) && level_at(a) != level_at(b);
  };
  for (u32 y = 0; y < shot.height; ++y) {
    for (u32 x = 0; x < shot.width; ++x) {
      const u32 p = y * shot.width + x;
      if (strip_at(p) >= strips) {
        if (left_out != nullptr && left_out->covers(x, y)) {
          ++out.left_out;
        } else if (std::binary_search(seams.begin(), seams.end(), p)) {
          ++out.seams;
        } else {
          ++out.gaps;
          if (gap_pixels != nullptr) gap_pixels->push_back(p);
        }
        continue;
      }
      ++out.strips;
      if ((x + 1 < shot.width && uneven(p, p + 1)) ||
          (y + 1 < shot.height && uneven(p, p + shot.width)))
        ++out.uneven;
    }
  }
  return out;
}

struct Path {
  const char* name;
  RasterMode raster;
};
constexpr Path k_paths[] = {{"mesh", RasterMode::Hardware},
                            {"vertex", RasterMode::Vertex},
                            {"software", RasterMode::Software},
                            {"ray visibility", RasterMode::RayTrace}};
constexpr f32 k_cuts_px[] = {1.0f, 2.0f, 4.0f};
constexpr u32 k_cut_count = static_cast<u32>(std::size(k_cuts_px));

// **What makes a threshold of zero full detail.** The cull pass draws a cluster whose own error is
// at or under the threshold and whose parent's is over it, so at zero a coarser level that moved
// nothing would be drawn in the finest's place. No level above the finest has an error of zero
// here, so what is drawn is the finest level and all of it.
void require_no_free_level(const SceneData& data) {
  u32 free_levels = 0;
  for (const geometry::ClusterLodDesc& lod : data.lod.lod) {
    if (!((lod.level == 0 ? lod.parent_error : lod.own_error) > 0.0f)) ++free_levels;
  }
  REQUIRE(free_levels == 0);
}

// The view's seams: the pixels that are gaps with every cluster at its finest level. `whole_rig`
// is the scene on the path that leaves nothing out, for the software path, and null for the rest.
std::vector<u32> seams_of(Rig& rig, Rig* whole_rig, const Camera& camera, u32 strips) {
  CaptureChannels channels;
  channels.ids = true;
  FrameDesc frame;
  frame.camera = camera;
  frame.lod_px = 0.0f;
  std::string why;
  CapturedFrame shot;
  REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, shot, &why), why);
  REQUIRE(shot.ids.size() == shot.width * shot.height * k_id_words);
  LeftOut left_out;
  if (whole_rig != nullptr) {
    CapturedFrame whole;
    REQUIRE_MESSAGE(whole_rig->renderer.capture(frame, channels, whole, &why), why);
    REQUIRE(whole.ids.size() == shot.ids.size());
    left_out = left_out_of(whole, rig.data, camera, strips);
  }
  std::vector<u32> seams;
  const Counts full = count_pixels(shot, rig.data, strips,
                                   whole_rig != nullptr ? &left_out : nullptr, {}, &seams);
  // It is full detail: every pixel of a strip names a cluster of the finest level, so no joint
  // lies between two.
  u32 coarser = 0;
  for (u32 p = 0; p < shot.width * shot.height; ++p) {
    const u32 cluster = shot.ids[p * k_id_words + 1];
    if (shot.ids[p * k_id_words] < strips &&
        (cluster >= rig.data.lod.lod.size() || rig.data.lod.lod[cluster].level != 0))
      ++coarser;
  }
  REQUIRE(coarser == 0);
  REQUIRE(full.uneven == 0);
  return seams;
}

// The counts of every view at every cut, in that order; false when this device has not got the
// path.
bool count_views(const gfx::Device& device, const Path& path, const SceneDesc& desc,
                 const std::vector<Camera>& cameras, std::vector<Counts>& counts,
                 std::string& why) {
  counts.clear();
  RenderSettings settings;
  settings.raster = path.raster;
  settings.shadows = ShadowMode::Off;
  Rig rig;
  if (!rig.build(device, desc, settings)) {
    why = rig.error;
    return false;
  }
  // The same scene on the vertex path, which every device that gets here draws, beside the software
  // path: the clusters of each cut.
  const bool software = path.raster == RasterMode::Software;
  Rig whole_rig;
  if (software) {
    settings.raster = RasterMode::Vertex;
    REQUIRE_MESSAGE(whole_rig.build(device, desc, settings), whole_rig.error);
  }
  CaptureChannels channels;
  channels.ids = true;
  const u32 strips = desc.instances.size() - 1;
  require_no_free_level(rig.data);
  const std::string strips_file = desc.meshes[0].substr(desc.meshes[0].find_last_of("/\\") + 1);
  CAPTURE(strips_file);
  for (const Camera& camera : cameras) {
    const u32 view = static_cast<u32>(counts.size()) / k_cut_count;
    CAPTURE(view);
    const std::vector<u32> seams = seams_of(rig, software ? &whole_rig : nullptr, camera, strips);
    const u32 seam_count = static_cast<u32>(seams.size());
    if (path.raster == RasterMode::RayTrace) {
      // Not held to none: a ray within a float step of an edge two instances share can miss both,
      // where a rasterizer's fill rule gives the pixel to one of them (roadmap R582).
      WARN(seam_count == 0);
      if (seam_count != 0) {
        MESSAGE(std::string(path.name)
                << ", " << strips_file << ", view " << view << ": seams at full detail "
                << seam_count << ", the first at pixel " << seams[0] % k_picture_width << ", "
                << seams[0] / k_picture_width);
      }
    } else {
      CHECK(seam_count == 0);
    }
    for (const f32 cut : k_cuts_px) {
      FrameDesc frame;
      frame.camera = camera;
      frame.lod_px = cut;
      CapturedFrame shot;
      REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, shot, &why), why);
      REQUIRE(shot.ids.size() == shot.width * shot.height * k_id_words);
      if (!software) {
        counts.push_back(count_pixels(shot, rig.data, strips, nullptr, seams));
        continue;
      }
      CapturedFrame whole;
      REQUIRE_MESSAGE(whole_rig.renderer.capture(frame, channels, whole, &why), why);
      REQUIRE(whole.ids.size() == shot.ids.size());
      const LeftOut left_out = left_out_of(whole, rig.data, camera, strips);
      // What this file says the path leaves out, it does leave out: no pixel names one of them.
      u32 named = 0;
      for (u32 p = 0; p < shot.width * shot.height; ++p) {
        const u32* id = &shot.ids[p * k_id_words];
        if (id[0] < strips && std::binary_search(left_out.surely.begin(), left_out.surely.end(),
                                                 triangle_key(id[0], id[1], id[2])))
          ++named;
      }
      CHECK(named == 0);
      counts.push_back(count_pixels(shot, rig.data, strips, &left_out, seams));
    }
  }
  return true;
}

std::string listed(const std::vector<Counts>& counts, u32 Counts::* what) {
  std::string text;
  for (const Counts& one : counts)
    text += (text.empty() ? "" : ", ") + std::to_string(one.*what);
  return text;
}

// Over every view, or over the cuts of one.
u32 total(const std::vector<Counts>& counts, u32 Counts::* what) {
  u32 sum = 0;
  for (const Counts& one : counts)
    sum += one.*what;
  return sum;
}
u32 of_view(const std::vector<Counts>& counts, u32 Counts::* what, u32 view) {
  u32 sum = 0;
  for (u32 cut = 0; cut < k_cut_count; ++cut)
    sum += counts[view * k_cut_count + cut].*what;
  return sum;
}
// Over the views, a figure a cut.
std::string listed_by_cut(const std::vector<Counts>& counts, u32 Counts::* what) {
  std::string text;
  for (u32 cut = 0; cut < k_cut_count; ++cut) {
    u32 sum = 0;
    for (u32 at = cut; at < counts.size(); at += k_cut_count)
      sum += counts[at].*what;
    text += (text.empty() ? "" : ", ") + std::to_string(sum);
  }
  return text;
}

// One view of both kinds of strips, over the cuts at which the path drew every triangle of both.
struct Judged {
  u32 uneven = 0;      // the held strips' joint pixels between two levels
  u32 held_gaps = 0;   // and their gaps
  u32 loose_gaps = 0;  // the gaps of the strips that did not ask
};
Judged judge(const std::vector<Counts>& held, const std::vector<Counts>& loose, u32 view) {
  Judged out;
  for (u32 cut = 0; cut < k_cut_count; ++cut) {
    const Counts& a = held[view * k_cut_count + cut];
    const Counts& b = loose[view * k_cut_count + cut];
    if (a.left_out != 0 || b.left_out != 0) continue;
    out.uneven += a.uneven;
    out.held_gaps += a.gaps;
    out.loose_gaps += b.gaps;
  }
  return out;
}

}  // namespace

TEST_CASE("open borders drawn: strips laid edge to edge show no floor through a held joint") {
  gfx::Device device;
  std::string why;
  if (!device.create(renderer_test::device_options(), &why)) {
    MESSAGE("renderer unavailable here: " << why);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("no 64-bit buffer atomics here");
    device.destroy();
    return;
  }
  const test::TempDir tmp("engine_open_borders_drawn");
  REQUIRE(tmp.ok());
  const test::OpenBorderModuleOptions options = strip_options();
  const StripFiles asks = write_strips(tmp.path(), "asks", "{\"hold_borders\":true}");
  const StripFiles plain = write_strips(tmp.path(), "plain", "");
  const std::string floor = test::write_part_border_gltf(make_floor(), tmp.path(), "floor");
  REQUIRE(!asks.empty());
  REQUIRE(!plain.empty());
  REQUIRE(!floor.empty());
  const std::string ddc = tmp.file("ddc");

  const f32 length = static_cast<f32>(options.length);  // 96 m, joints at x = 96 and 192
  const f32 width = static_cast<f32>(options.width);    // 56 m, the middle at z = -28
  // From 14 m over the first strip down at the first joint, and from 60 m along both, where the
  // strips are drawn coarser the farther they are. The picture is narrow so that its sides stay
  // inside the 56 m.
  const std::vector<Camera> along{
      looking(WorldPos{80.0, 14.0, -28.0}, WorldPos{94.0, 0.0, -28.0}, 0.7f),
      looking(WorldPos{20.0, 60.0, -28.0}, WorldPos{130.5, 0.0, -28.0}, 0.5f)};
  // Down at the joint two strips make side by side, at z = -56: from over the first strip every
  // eight metres along it, and from over the second between those. A crack is seen from the side
  // whose edge is the lower, so one side alone would miss half of them.
  std::vector<Camera> across;
  for (f64 x = 8.0; x <= 88.0; x += 8.0)
    across.push_back(looking(WorldPos{x, 14.0, -46.0}, WorldPos{x, 0.0, -60.0}, 0.7f));
  for (f64 x = 12.0; x <= 84.0; x += 8.0)
    across.push_back(looking(WorldPos{x, 14.0, -66.0}, WorldPos{x, 0.0, -52.0}, 0.7f));

  u32 paths_drawn = 0;
  for (const Path& path : k_paths) {
    CAPTURE(std::string(path.name));
    std::vector<Counts> held;
    std::vector<Counts> loose;
    const Vec3 end_to_end{length, 0.0f, 0.0f};
    if (!count_views(device, path, strips_over_floor(asks, floor, ddc, 3, end_to_end), along, held,
                     why)) {
      MESSAGE(std::string(path.name) << ": not drawn here: " << why);
      continue;
    }
    ++paths_drawn;
    REQUIRE_MESSAGE(count_views(device, path, strips_over_floor(plain, floor, ddc, 3, end_to_end),
                                along, loose, why),
                    why);
    MESSAGE(std::string(path.name)
            << ", end to end: gap pixels by view and cut, held " << listed(held, &Counts::gaps)
            << "; not asked " << listed(loose, &Counts::gaps));
    MESSAGE(std::string(path.name)
            << ", end to end: joint pixels between two levels, held "
            << listed(held, &Counts::uneven) << "; not asked " << listed(loose, &Counts::uneven));
    MESSAGE(std::string(path.name)
            << ", end to end: pixels of triangles this path leaves to the hardware, no gaps, held "
            << listed(held, &Counts::left_out) << "; not asked "
            << listed(loose, &Counts::left_out));
    MESSAGE(std::string(path.name)
            << ", end to end: seams, holes at full detail too and no gaps, held "
            << listed(held, &Counts::seams) << "; not asked " << listed(loose, &Counts::seams));
    REQUIRE(total(held, &Counts::strips) > 0);
    REQUIRE(total(loose, &Counts::strips) > 0);
    for (u32 view = 0; view < along.size(); ++view) {
      CAPTURE(view);
      CHECK(of_view(held, &Counts::gaps, view) == 0);
      // At cuts where the path drew every triangle, each view shows the held joint between two
      // different cuts, or no gap there says nothing, and the joint nobody held open, or the view
      // could not have shown one.
      const Judged seen = judge(held, loose, view);
      REQUIRE(seen.uneven > 0);
      REQUIRE(seen.loose_gaps > 0);
    }

    const Vec3 side_by_side{0.0f, 0.0f, -width};
    REQUIRE_MESSAGE(count_views(device, path, strips_over_floor(asks, floor, ddc, 2, side_by_side),
                                across, held, why),
                    why);
    REQUIRE_MESSAGE(count_views(device, path, strips_over_floor(plain, floor, ddc, 2, side_by_side),
                                across, loose, why),
                    why);
    // Judged at the views where the joint nobody held shows a gap, at cuts where the path drew
    // every triangle: a view where it shows none could not have shown the held one's either.
    u32 judged = 0;
    for (u32 view = 0; view < across.size(); ++view) {
      const Judged seen = judge(held, loose, view);
      if (seen.loose_gaps == 0) continue;
      ++judged;
      CAPTURE(view);
      CHECK(seen.held_gaps < seen.loose_gaps);
    }
    MESSAGE(std::string(path.name)
            << ", side by side: gap pixels by cut, held " << listed_by_cut(held, &Counts::gaps)
            << "; not asked " << listed_by_cut(loose, &Counts::gaps) << "; views judged " << judged
            << " of " << across.size());
    MESSAGE(std::string(path.name)
            << ", side by side: joint pixels between two levels, held "
            << listed_by_cut(held, &Counts::uneven) << "; not asked "
            << listed_by_cut(loose, &Counts::uneven));
    MESSAGE(std::string(path.name)
            << ", side by side: pixels of triangles this path leaves to the hardware, no gaps, "
            << "held " << listed_by_cut(held, &Counts::left_out) << "; not asked "
            << listed_by_cut(loose, &Counts::left_out));
    MESSAGE(std::string(path.name)
            << ", side by side: seams, holes at full detail too and no gaps, held "
            << listed_by_cut(held, &Counts::seams) << "; not asked "
            << listed_by_cut(loose, &Counts::seams));
    REQUIRE(total(held, &Counts::strips) > 0);
    REQUIRE(judged > 0);
    CHECK(total(held, &Counts::gaps) < total(loose, &Counts::gaps));
  }
  // A device that made it this far draws the vertex path at least, so a run that drew nothing is
  // no answer.
  REQUIRE(paths_drawn > 0);
  device.destroy();
}
