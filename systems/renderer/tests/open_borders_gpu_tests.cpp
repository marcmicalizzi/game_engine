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
//     only to be under the count of the strips that did not ask.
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

// The strips' z is up and the world's is y: x stays, z becomes y and y becomes -z.
SceneInstance laid_flat(u32 mesh, Vec3 at) {
  SceneInstance instance;
  instance.mesh = mesh;
  instance.transform.position = at;
  instance.transform.rotation =
      quat_from_axis_angle(Vec3{1.0f, 0.0f, 0.0f}, -0.5f * std::numbers::pi_v<f32>);
  return instance;
}

// `strips` copies `step` apart, and the floor three metres under them, the last instance.
SceneDesc strips_over_floor(const std::string& strip, const std::string& floor,
                            const std::string& ddc, u32 strips, Vec3 step) {
  SceneDesc desc;
  desc.ddc = ddc;
  desc.meshes.push_back(strip);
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

// What one picture says of the strips.
struct Counts {
  u32 gaps = 0;    // pixels that name no strip
  u32 strips = 0;  // pixels that name one
  // Pixels beside or above one of another strip that is drawn at another level, by the clusters
  // the two name: a joint whose two sides are different cuts, which is where a gap can be.
  u32 uneven = 0;
};

Counts count_pixels(const CapturedFrame& shot, const SceneData& data, u32 strips) {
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
        ++out.gaps;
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
  CaptureChannels channels;
  channels.ids = true;
  const u32 strips = desc.instances.size() - 1;
  for (const Camera& camera : cameras) {
    for (const f32 cut : k_cuts_px) {
      FrameDesc frame;
      frame.camera = camera;
      frame.lod_px = cut;
      CapturedFrame shot;
      REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, shot, &why), why);
      REQUIRE(shot.ids.size() == shot.width * shot.height * k_id_words);
      counts.push_back(count_pixels(shot, rig.data, strips));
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
  const test::PartBorderWall strip = test::make_open_border_module(options);
  const std::string asks =
      test::write_part_border_gltf(strip, tmp.path(), "asks", ~0u, "{\"hold_borders\":true}");
  const std::string plain = test::write_part_border_gltf(strip, tmp.path(), "plain");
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
  // Down at the joint two strips make side by side, at z = -56.
  const std::vector<Camera> across{
      looking(WorldPos{48.0, 14.0, -46.0}, WorldPos{48.0, 0.0, -60.0}, 0.7f)};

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
    REQUIRE(total(held, &Counts::strips) > 0);
    REQUIRE(total(loose, &Counts::strips) > 0);
    for (u32 view = 0; view < along.size(); ++view) {
      CAPTURE(view);
      // Each view shows the held joint between two different cuts, or no gap there says nothing,
      // and the joint nobody held open, or the view could not have shown one.
      CHECK(of_view(held, &Counts::uneven, view) > 0);
      CHECK(of_view(held, &Counts::gaps, view) == 0);
      CHECK(of_view(loose, &Counts::gaps, view) > 0);
    }

    const Vec3 side_by_side{0.0f, 0.0f, -width};
    REQUIRE_MESSAGE(count_views(device, path, strips_over_floor(asks, floor, ddc, 2, side_by_side),
                                across, held, why),
                    why);
    REQUIRE_MESSAGE(count_views(device, path, strips_over_floor(plain, floor, ddc, 2, side_by_side),
                                across, loose, why),
                    why);
    MESSAGE(std::string(path.name)
            << ", side by side: gap pixels by cut, held " << listed(held, &Counts::gaps)
            << "; not asked " << listed(loose, &Counts::gaps));
    MESSAGE(std::string(path.name)
            << ", side by side: joint pixels between two levels, held "
            << listed(held, &Counts::uneven) << "; not asked " << listed(loose, &Counts::uneven));
    REQUIRE(total(held, &Counts::strips) > 0);
    CHECK(total(loose, &Counts::gaps) > 0);
    CHECK(total(held, &Counts::gaps) < total(loose, &Counts::gaps));
  }
  // A device that made it this far draws the vertex path at least, so a run that drew nothing is
  // no answer.
  REQUIRE(paths_drawn > 0);
  device.destroy();
}
