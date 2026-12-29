// The wind at a place, read by the trees and the water (wind_places.h; gfx.md, "The wind at a
// place"; roadmap W215).
#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_wind.h>
#include <systems/renderer/wind_places.h>
#include <systems/renderer/wind_tile_cache.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>
#include <renderer_log.h>
#include <utility>

namespace engine::renderer {

namespace {

tunables::Bool wind_field_wait{
    "renderer.wind.field_wait", true,
    "A scene's wind field (W215): the first frame waits for its build, at most "
    "renderer.wind.field_wait_s, so every picture has it; false draws the free wind until the "
    "worker is done and then eases the trees in over 2 s (the form a streamed tile's arrival will "
    "take)"};
tunables::Float wind_field_wait_s{
    "renderer.wind.field_wait_s", 120.0, 0.0, 86400.0,
    "The longest the first frame waits for a scene's wind field (W271), seconds: past it the wait "
    "gives up with a warning naming the tiles built, the free wind holds, and the field is taken "
    "up and eased in when its worker is done"};
tunables::Int wind_field_workers{
    "renderer.wind.field_workers", 4, 1, 64,
    "The runners a scene's wind field is built by (W277), each a thread of the field's own pool "
    "(wind-0 and on) holding one sector's grid at a time, 52 bytes a cell (0.83 GB at the build's "
    "ceiling of 16 million cells): at most as many as renderer.wind.field_memory_mib holds at the "
    "plan's largest grid (W297), its tiles nearest the eye first, read at the field's start"};
tunables::Int wind_field_memory_mib{
    "renderer.wind.field_memory_mib", k_wind_runners_budget_mib, 256, 16384,
    "The most memory a scene's wind field's runners hold while they build (W297), MiB: a field "
    "starts as many of renderer.wind.field_workers as this holds at 52 bytes a cell of its plan's "
    "largest sector grid, never fewer than one, and warns once when it starts fewer. 2048 keeps "
    "the default four on the city fixture (439 MiB a runner) and two at the build's ceiling (793 "
    "MiB); 16384, the most it takes, is 20 runners at the ceiling, so no setting reaches the 29.5 "
    "to 53 GB that 64 runners held before the budget. Read at the field's start"};
tunables::Int wind_field_keep{
    "renderer.wind.field_keep", 64, 1, 512,
    "The most wind field tiles kept round the eye (W277): only the nearest this many are built, "
    "and a tile past the bound is given back (and read back from the derived-data root, or built "
    "again to the same bytes, if the eye returns); read at the field's start"};
tunables::Bool wind_field_multigrid{
    "renderer.wind.field_multigrid", false,
    "A scene's wind field's tiles are solved by multigrid cycles instead of the line relaxation "
    "(W298): the same tolerance in fewer passes over a sector's grid, each cell within one step of "
    "the encoding of the line solve's, and 60 bytes a cell a runner instead of 52. Read at the "
    "field's start"};
tunables::Int wind_trees_a_frame{
    "renderer.wind.trees_a_frame", 0, 0, 1 << 24,
    "The most trees whose place in a scene's wind field is sampled again in one frame after the "
    "wind turns or a tile arrives (W231): 0 samples every tree in that frame; a number samples "
    "that many a frame, so the trees follow a turn some frames late, in the way "
    "renderer.wind.trees_take names. Read at the field's start"};
constexpr const char* k_trees_take_choices[] = {"together", "eased", "landing"};
static_assert(std::size(k_trees_take_choices) == static_cast<usize>(TreesTake::Landing) + 1u);
tunables::Enum<TreesTake> wind_trees_take{
    "renderer.wind.trees_take", TreesTake::Together, k_trees_take_choices,
    "How the trees take a turn of the wind that renderer.wind.trees_a_frame sampled in slices "
    "(W231; nothing while that is 0): together, every tree at once in the frame after the last "
    "slice; eased, every tree from that frame on, over as long as the slices took; landing, each "
    "slice's trees at once in the frame after that slice. A tile's arrival is eased over 2 s in "
    "all three. Read at the field's start"};

std::string field_of(const std::string& path, const char* what) {
  return path + ": sky.wind.field" + what;
}

// The opt-in's numbers, checked; the builder is named but not looked for.
bool wind_field_numbers(const scene::WindField& field, const std::string& path, WindFieldOptIn& out,
                        std::string& error) {
  out = WindFieldOptIn{};
  out.builder = field.builder.empty() ? std::string("field") : field.builder;
  if (!(field.cell_m >= 2.0f && field.cell_m <= 16.0f)) {
    error = field_of(path, ".cell_m") + " is outside [2, 16] m";
    return false;
  }
  if (field.layers_m.size() > k_wind_place_max_layers) {
    error = field_of(path, ".layers_m") + " has more than four slices";
    return false;
  }
  for (u32 l = 0; l < field.layers_m.size(); ++l) {
    const f32 h = field.layers_m[l];
    if (!(h > 0.0f && h <= 60.0f) || (l > 0 && !(h > field.layers_m[l - 1]))) {
      error = field_of(path, ".layers_m[") + std::to_string(l) +
              "] is outside (0, 60] m or not above the slice before it";
      return false;
    }
    out.layers_m.push_back(static_cast<f64>(h));
  }
  if (!(field.margin_m >= 0.0f && field.margin_m <= 256.0f)) {
    error = field_of(path, ".margin_m") + " is outside [0, 256] m";
    return false;
  }
  out.cell_m = static_cast<f64>(field.cell_m);
  out.margin_m = static_cast<f64>(field.margin_m);
  // The area a field is asked for (W271): none, or a rectangle of the ground with some extent.
  if (!field.area_m.empty()) {
    const auto& a = field.area_m;
    if (a.size() != 4 || !(a[2] > a[0]) || !(a[3] > a[1]) ||
        !(std::fabs(a[0]) <= 1.0e7f && std::fabs(a[1]) <= 1.0e7f && std::fabs(a[2]) <= 1.0e7f &&
          std::fabs(a[3]) <= 1.0e7f)) {
      error =
          field_of(path, ".area_m") +
          " is not four numbers x0, z0, x1, z1 with x1 over x0 and z1 over z0, within 10,000 km";
      return false;
    }
    for (const f32 v : a)
      out.area_m.push_back(static_cast<f64>(v));
  }
  return true;
}

// The builder by the opt-in's name, last, so a build without the capability refuses a file for
// its numbers or its boxes with the same sentence a build with it does.
const gfx::WindFieldBuilder* wind_field_builder(const WindFieldOptIn& opt_in,
                                                const std::string& path, std::string& error) {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder(opt_in.builder);
  if (builder == nullptr)
    error = field_of(path, ".builder") + " names \"" + opt_in.builder +
            "\", a wind field builder which this build does not have (the wind_field capability "
            "registers \"field\"; ENGINE_WITH_WIND_FIELD)";
  return builder;
}

}  // namespace

// A point of an instance's mesh space in the world, in f64 from its cell (ADR-0053).
WorldPos wind_place_of(const gfx::InstanceDesc& d, Vec3 p) noexcept {
  const auto row = [&](u32 r) {
    return static_cast<f64>(d.rows[r].x) * static_cast<f64>(p.x) +
           static_cast<f64>(d.rows[r].y) * static_cast<f64>(p.y) +
           static_cast<f64>(d.rows[r].z) * static_cast<f64>(p.z) + static_cast<f64>(d.rows[r].w);
  };
  return WorldPos{static_cast<f64>(d.cell.x) * k_world_cell_m + row(0),
                  static_cast<f64>(d.cell.y) * k_world_cell_m + row(1),
                  static_cast<f64>(d.cell.z) * k_world_cell_m + row(2)};
}

bool read_scene_wind_field(const scene::WindField& field, const std::string& path,
                           WindFieldOptIn& out, std::string& error) {
  return wind_field_numbers(field, path, out, error) &&
         wind_field_builder(out, path, error) != nullptr;
}

bool check_scene_wind_field(const scene::WindField& field, const SceneDesc& desc,
                            const std::string& path, std::string& error) {
  WindFieldOptIn opt_in;
  if (!wind_field_numbers(field, path, opt_in, error)) return false;
  Vector<gfx::WindFieldBox> boxes;
  scene_wind_boxes(desc, boxes);
  // The tiles are planned without the builder first, so a build without the capability refuses a
  // file for its boxes with the sentence a build with it reads.
  Vector<gfx::WindFieldBuildDesc> tiles;
  const std::span<const gfx::WindFieldBox> all(boxes.data(), boxes.size());
  if (!scene_wind_tiles(all, opt_in, nullptr, tiles, &error)) {
    error = path + ": " + error;
    return false;
  }
  const gfx::WindFieldBuilder* builder = wind_field_builder(opt_in, path, error);
  if (builder == nullptr) return false;
  if (!scene_wind_tiles(all, opt_in, builder, tiles, &error)) {
    error = path + ": " + error;
    return false;
  }
  for (u32 t = 0; t < tiles.size(); ++t) {
    const u64 cells = builder->sector_cells != nullptr ? builder->sector_cells(tiles[t]) : 0u;
    if (cells > tiles[t].max_sector_cells) {
      error =
          field_of(path, "") + ": its tallest box makes a sector's grid of " +
          std::to_string(cells) + " cells, over the build's ceiling of " +
          std::to_string(tiles[t].max_sector_cells) +
          " (gfx::k_wind_field_max_sector_cells; a lower box, a smaller margin or coarser "
          "cells)" +
          (tiles.size() > 1 ? " in its tile from (" + std::to_string(tiles[t].corner_x_mm / 1000) +
                                  ", " + std::to_string(tiles[t].corner_z_mm / 1000) + ") m"
                            : std::string());
      return false;
    }
  }
  return true;
}

namespace {

// A plan's largest sector grid, sized without building (a builder that cannot size one at the
// build's ceiling): the load's fill and the start's own sizing are this one loop (W297).
u64 wind_plan_largest_cells(const gfx::WindFieldBuilder& builder,
                            std::span<const gfx::WindFieldBuildDesc> descs) {
  u64 largest = 0;
  for (const gfx::WindFieldBuildDesc& d : descs)
    largest = std::max(
        largest, builder.sector_cells != nullptr ? builder.sector_cells(d) : d.max_sector_cells);
  return largest;
}

}  // namespace

u64 wind_boxes_hash(std::span<const gfx::WindFieldBox> boxes) noexcept {
  u64 h = hash_combine(k_hash_seed, boxes.size());
  for (const gfx::WindFieldBox& b : boxes)
    for (const f64 v : {b.x, b.z, b.half_x, b.half_z, b.axis_x, b.axis_z, b.base_y, b.top_y})
      h = hash_combine(h, std::bit_cast<u64>(v));
  return h;
}

void size_scene_wind_field(const SceneData& data, WindFieldSized& out) {
  out = WindFieldSized{};
  if (!data.sky.has_value() || !data.sky->wind.has_value() || !data.sky->wind->field.has_value())
    return;
  WindFieldOptIn opt_in;
  std::string error;
  if (!read_scene_wind_field(*data.sky->wind->field, "the scene", opt_in, error)) return;
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder(opt_in.builder);
  if (builder == nullptr) return;
  Vector<gfx::WindFieldBox> boxes;
  scene_wind_boxes(data, boxes);
  const std::span<const gfx::WindFieldBox> all(boxes.data(), boxes.size());
  Vector<gfx::WindFieldBuildDesc> tiles;
  if (!scene_wind_tiles(all, opt_in, builder, tiles, nullptr)) return;
  out.largest_sector_cells = wind_plan_largest_cells(
      *builder, std::span<const gfx::WindFieldBuildDesc>(tiles.data(), tiles.size()));
  out.boxes = boxes.size();
  out.tiles = tiles.size();
  out.boxes_hash = wind_boxes_hash(all);
}

namespace {

// One declared box in the world: `m_in` is the instance's 3x4 from its mesh space to `origin`
// (rows), so its columns are the instance's axes with the scale in them. A turned box (W220) has
// its own axes: the box's turn is applied to the columns first, so the field sees the box as it
// stands (an upright box, as it sees every one: a box a turn tilts is its eight corners' extent on
// its most nearly level axis's bearing, W270).
bool wind_box(const PropCollider& box, const WorldPos& origin, const f64 (&m_in)[3][4],
              gfx::WindFieldBox& w) noexcept {
  if (box.shape != PropShape::box) return false;
  const f64 c[3] = {static_cast<f64>(box.center.x), static_cast<f64>(box.center.y),
                    static_cast<f64>(box.center.z)};
  f64 centre[3];
  for (u32 r = 0; r < 3; ++r)
    centre[r] = m_in[r][0] * c[0] + m_in[r][1] * c[1] + m_in[r][2] * c[2] + m_in[r][3];
  f64 m[3][4];
  for (u32 r = 0; r < 3; ++r)
    for (u32 k = 0; k < 4; ++k)
      m[r][k] = m_in[r][k];
  if (!(box.turn == Quat::identity())) {
    const Vec3 axes[3] = {rotate(box.turn, Vec3{1.0f, 0.0f, 0.0f}),
                          rotate(box.turn, Vec3{0.0f, 1.0f, 0.0f}),
                          rotate(box.turn, Vec3{0.0f, 0.0f, 1.0f})};
    for (u32 r = 0; r < 3; ++r)
      for (u32 k = 0; k < 3; ++k)
        m[r][k] = m_in[r][0] * static_cast<f64>(axes[k].x) +
                  m_in[r][1] * static_cast<f64>(axes[k].y) +
                  m_in[r][2] * static_cast<f64>(axes[k].z);
  }
  w.x = origin.x + centre[0];
  w.z = origin.z + centre[2];
  f64 up = 0.0;
  if (m[0][1] == 0.0 && m[2][1] == 0.0) {
    // Upright (its y axis plumb, the turns a scene's buildings have): the footprint is the box's
    // own x and z axes and its eight corners' extent is exactly this, the arithmetic since W215.
    const f64 la = std::sqrt(m[0][0] * m[0][0] + m[2][0] * m[2][0]);
    const f64 lc = std::sqrt(m[0][2] * m[0][2] + m[2][2] * m[2][2]);
    if (!(la > 0.0) || !(lc > 0.0)) return false;
    w.axis_x = m[0][0] / la;
    w.axis_z = m[2][0] / la;
    w.half_x = la * static_cast<f64>(box.half_extents.x);
    w.half_z = lc * static_cast<f64>(box.half_extents.z);
    up = std::fabs(m[1][1]) * static_cast<f64>(box.half_extents.y);
  } else {
    // Tilted (W270): the field's boxes stand upright, so the box is its eight corners' extent: on
    // the bearing of the axis that lies most nearly level (x, then z, then y: a quarter turn about
    // x or z stands one of them up and lays another down), half extents the corners' reach along
    // that bearing and across it, and its height their reach up and down. A box no turn leaves out.
    const f64 half[3] = {static_cast<f64>(box.half_extents.x), static_cast<f64>(box.half_extents.y),
                         static_cast<f64>(box.half_extents.z)};
    const u32 order[3] = {0, 2, 1};
    u32 pick = 3;
    f64 best = 0.0;
    for (const u32 k : order) {
      const f64 level = m[0][k] * m[0][k] + m[2][k] * m[2][k];
      const f64 whole = level + m[1][k] * m[1][k];
      if (!(whole > 0.0)) continue;
      // An earlier axis keeps the bearing unless a later one is plainly more level (a float's
      // rounding of a quarter turn must not swap two level axes).
      if (pick == 3 || level / whole > best + 1.0e-6) pick = k, best = level / whole;
    }
    if (pick == 3) return false;
    const f64 l = std::sqrt(m[0][pick] * m[0][pick] + m[2][pick] * m[2][pick]);
    if (!(l > 0.0)) return false;
    const f64 ux = m[0][pick] / l, uz = m[2][pick] / l;
    f64 hx = 0.0, hz = 0.0;
    for (u32 k = 0; k < 3; ++k) {
      hx += std::fabs(m[0][k] * ux + m[2][k] * uz) * half[k];
      hz += std::fabs(-m[0][k] * uz + m[2][k] * ux) * half[k];
      up += std::fabs(m[1][k]) * half[k];
    }
    if (!(hx > 0.0) || !(hz > 0.0)) return false;
    w.axis_x = ux;
    w.axis_z = uz;
    w.half_x = hx;
    w.half_z = hz;
  }
  w.base_y = origin.y + centre[1] - up;
  w.top_y = origin.y + centre[1] + up;
  return true;
}

// **What stands under a space's roof is not a building to the wind** (W323; terrain.md, "Spaces
// under the ground"): a platform and its walls under a street would be an obstacle standing on the
// field's ground. A box that reaches over the roof (a stair's housing) is kept. Before the boxes
// are stacked, so nothing on the street takes a platform's foot for its own.
void leave_out_under_ground(const scene_gen::TerrainSpaces& spaces,
                            Vector<gfx::WindFieldBox>& boxes) {
  if (spaces.empty()) return;
  Vector<gfx::WindFieldBox> kept;
  kept.reserve(boxes.size());
  for (const gfx::WindFieldBox& b : boxes)
    if (!spaces.roofs(b.x, b.z, b.top_y)) kept.push_back(b);
  boxes = std::move(kept);
}

}  // namespace

void stand_stacked_boxes(std::span<gfx::WindFieldBox> boxes) {
  // Lowest base first, so a box's support has its own ground already when the box is reached.
  Vector<u32> order;
  for (u32 i = 0; i < boxes.size(); ++i)
    order.push_back(i);
  std::stable_sort(order.begin(), order.end(),
                   [&](u32 a, u32 b) { return boxes[a].base_y < boxes[b].base_y; });
  Vector<f64> ground;
  ground.resize(static_cast<u32>(boxes.size()), 0.0);
  for (u32 i = 0; i < boxes.size(); ++i)
    ground[i] = boxes[i].base_y;
  for (u32 a = 0; a < order.size(); ++a) {
    const gfx::WindFieldBox& b = boxes[order[a]];
    for (u32 c = 0; c < a; ++c) {
      const gfx::WindFieldBox& s = boxes[order[c]];
      // A support: lower, reaching up to this box's base, its footprint under this box's centre.
      if (!(s.base_y < b.base_y) || !(s.top_y >= b.base_y - k_wind_stack_gap_m)) continue;
      const f64 dx = b.x - s.x, dz = b.z - s.z;
      if (dx * dx + dz * dz > s.half_x * s.half_x + s.half_z * s.half_z) continue;
      const f64 along = dx * s.axis_x + dz * s.axis_z, across = -dx * s.axis_z + dz * s.axis_x;
      if (std::fabs(along) > s.half_x || std::fabs(across) > s.half_z) continue;
      ground[order[a]] = std::min(ground[order[a]], ground[order[c]]);
    }
  }
  for (u32 i = 0; i < boxes.size(); ++i)
    boxes[i].base_y = ground[i];
}

void scene_wind_boxes(const SceneData& data, Vector<gfx::WindFieldBox>& out) {
  out.clear();
  const u32 n = std::min(data.instances.size(), data.instance_colliders.size());
  for (u32 i = 0; i < n; ++i) {
    const u16 c = data.instance_colliders[i];
    if (c == 0 || c > data.colliders.size()) continue;
    const gfx::InstanceDesc& d = data.instances[i];
    f64 m[3][4];
    for (u32 r = 0; r < 3; ++r) {
      m[r][0] = static_cast<f64>(d.rows[r].x), m[r][1] = static_cast<f64>(d.rows[r].y);
      m[r][2] = static_cast<f64>(d.rows[r].z), m[r][3] = static_cast<f64>(d.rows[r].w);
    }
    const WorldPos origin{static_cast<f64>(d.cell.x) * k_world_cell_m,
                          static_cast<f64>(d.cell.y) * k_world_cell_m,
                          static_cast<f64>(d.cell.z) * k_world_cell_m};
    // Every box of the body (W220: `parts` entries from the one the instance names).
    const u32 parts = data.colliders[c - 1u].parts;
    for (u32 b = 0; b < parts && c - 1u + b < data.colliders.size(); ++b) {
      gfx::WindFieldBox w;
      if (wind_box(data.colliders[c - 1u + b], origin, m, w)) out.push_back(w);
    }
  }
  leave_out_under_ground(data.terrain.spaces, out);
  stand_stacked_boxes(std::span<gfx::WindFieldBox>(out.data(), out.size()));
}

void scene_wind_boxes(const SceneDesc& desc, Vector<gfx::WindFieldBox>& out) {
  out.clear();
  for (const SceneInstance& inst : desc.instances) {
    if (inst.collider == 0 || inst.collider > desc.colliders.size()) continue;
    const Mat4 t = mat4_from_transform(inst.transform);
    f64 m[3][4];
    for (u32 r = 0; r < 3; ++r)
      for (u32 k = 0; k < 4; ++k)
        m[r][k] = static_cast<f64>(r == 0 ? t.c[k].x : r == 1 ? t.c[k].y : t.c[k].z);
    const u32 first = inst.collider - 1u;
    for (u32 b = 0; b < desc.colliders[first].parts && first + b < desc.colliders.size(); ++b) {
      gfx::WindFieldBox w;
      if (wind_box(desc.colliders[first + b], inst.origin, m, w)) out.push_back(w);
    }
  }
  leave_out_under_ground(desc.terrain.spaces, out);
  stand_stacked_boxes(std::span<gfx::WindFieldBox>(out.data(), out.size()));
}
bool scene_wind_tile(std::span<const gfx::WindFieldBox> boxes, const WindFieldOptIn& opt_in,
                     gfx::WindFieldBuildDesc& out, std::string* error) {
  out = gfx::WindFieldBuildDesc{};
  if (boxes.empty()) {
    if (error != nullptr)
      *error =
          "sky.wind.field: no instance declares a collision box, so nothing stands in the wind";
    return false;
  }
  f64 x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300, ground = 1e300;
  for (const gfx::WindFieldBox& b : boxes) {
    const f64 rx = std::fabs(b.axis_x) * b.half_x + std::fabs(b.axis_z) * b.half_z;
    const f64 rz = std::fabs(b.axis_z) * b.half_x + std::fabs(b.axis_x) * b.half_z;
    x0 = std::min(x0, b.x - rx), x1 = std::max(x1, b.x + rx);
    z0 = std::min(z0, b.z - rz), z1 = std::max(z1, b.z + rz);
    ground = std::min(ground, b.base_y);
  }
  const f64 cell = opt_in.cell_m;
  // The corner on whole cells of the world's grid from the origin, in whole millimetres.
  const f64 cx = std::floor((x0 - opt_in.margin_m) / cell) * cell;
  const f64 cz = std::floor((z0 - opt_in.margin_m) / cell) * cell;
  const f64 nx = std::ceil((x1 + opt_in.margin_m - cx) / cell);
  const f64 nz = std::ceil((z1 + opt_in.margin_m - cz) / cell);
  if (nx > k_wind_place_max_cells || nz > k_wind_place_max_cells) {
    if (error != nullptr)
      *error = "sky.wind.field: the boxes and the margin span more than 512 cells a side";
    return false;
  }
  out.corner_x_mm = static_cast<i64>(std::llround(cx * 1000.0));
  out.corner_z_mm = static_cast<i64>(std::llround(cz * 1000.0));
  out.nx = static_cast<u32>(nx);
  out.nz = static_cast<u32>(nz);
  out.cell_m = cell;
  out.ground_y = ground;
  out.boxes = boxes;
  out.layers_m = std::span<const f64>(opt_in.layers_m.data(), opt_in.layers_m.size());
  return true;
}

bool scene_wind_tiles(std::span<const gfx::WindFieldBox> boxes, const WindFieldOptIn& opt_in,
                      const gfx::WindFieldBuilder* builder, Vector<gfx::WindFieldBuildDesc>& out,
                      std::string* error) {
  out.clear();
  if (boxes.empty()) {
    if (error != nullptr)
      *error =
          "sky.wind.field: no instance declares a collision box, so nothing stands in the wind";
    return false;
  }
  // The one-tile form, as since W215, wherever it fits. **A field that names no area and does not
  // fit one tile is refused by name** (W271): its tiles would be every tile over the boxes'
  // extent, which on a city is hundreds of tiles and hours of one worker before the field is
  // whole, so the scene says which ground it wants (`sky.wind.field.area_m`).
  if (opt_in.area_m.empty()) {
    gfx::WindFieldBuildDesc one;
    std::string why;
    if (scene_wind_tile(boxes, opt_in, one, &why)) {
      const u64 cells =
          builder != nullptr && builder->sector_cells != nullptr ? builder->sector_cells(one) : 0u;
      if (cells <= one.max_sector_cells) {
        out.push_back(one);
        return true;
      }
      why = "sky.wind.field: one tile over every box makes a sector's grid of " +
            std::to_string(cells) + " cells, over the build's ceiling of " +
            std::to_string(one.max_sector_cells);
    }
    if (error != nullptr)
      *error = why +
               "; a field past one tile names the ground it is built over, "
               "sky.wind.field.area_m (x0, z0, x1, z1 in world metres), and is built as tiles of "
               "the world there";
    return false;
  }
  // Tiles of the world's lattice over the area asked for.
  if (opt_in.area_m.size() != 4) {
    if (error != nullptr) *error = "sky.wind.field.area_m is not four numbers x0, z0, x1, z1";
    return false;
  }
  f64 lowest = 1e300;
  const f64 x0 = opt_in.area_m[0], z0 = opt_in.area_m[1], x1 = opt_in.area_m[2],
            z1 = opt_in.area_m[3];
  for (const gfx::WindFieldBox& b : boxes)
    lowest = std::min(lowest, b.base_y);
  // A tile's corner on whole millimetres of whole cells, so the tiles abut on one lattice.
  const i64 cell_mm = std::llround(opt_in.cell_m * 1000.0);
  const i64 side_mm = cell_mm * k_wind_tile_cells;
  const f64 side = static_cast<f64>(side_mm) * 0.001;
  const i64 i0 = static_cast<i64>(std::floor(x0 / side)),
            i1 = static_cast<i64>(std::ceil(x1 / side));
  const i64 k0 = static_cast<i64>(std::floor(z0 / side)),
            k1 = static_cast<i64>(std::ceil(z1 / side));
  const i64 count = (i1 - i0) * (k1 - k0);
  if (count > i64{k_wind_place_max_tiles}) {
    if (error != nullptr)
      *error = "sky.wind.field: the field wants " + std::to_string(count) + " tiles of " +
               std::to_string(side_mm / 1000) + " m, over the " +
               std::to_string(k_wind_place_max_tiles) +
               " a request may keep (sky.wind.field.area_m asks for a smaller area)";
    return false;
  }
  for (i64 k = k0; k < k1; ++k)
    for (i64 i = i0; i < i1; ++i) {
      gfx::WindFieldBuildDesc d;
      d.boxes = boxes;
      d.corner_x_mm = i * side_mm;
      d.corner_z_mm = k * side_mm;
      d.nx = d.nz = k_wind_tile_cells;
      d.cell_m = opt_in.cell_m;
      d.layers_m = std::span<const f64>(opt_in.layers_m.data(), opt_in.layers_m.size());
      d.reach = true;
      // The tile's ground: the lowest base of the boxes standing in it (the slices' heights are
      // above it), the scene's lowest where none does.
      const f64 tx0 = static_cast<f64>(d.corner_x_mm) * 0.001,
                tz0 = static_cast<f64>(d.corner_z_mm) * 0.001;
      f64 ground = 1e300;
      for (const gfx::WindFieldBox& b : boxes)
        if (b.x >= tx0 && b.x < tx0 + side && b.z >= tz0 && b.z < tz0 + side)
          ground = std::min(ground, b.base_y);
      d.ground_y = ground < 1e299 ? ground : lowest;
      out.push_back(d);
    }
  return true;
}

f32 sample_tree_places(const gfx::WindFieldView& view, Vec2 to,
                       std::span<const FloraInstance> trees,
                       std::span<const gfx::InstanceDesc> instances, std::span<const Vec4> bounds,
                       Vector<FloraPlace>& out) {
  const u32 n = static_cast<u32>(trees.size());
  out.resize(n, FloraPlace{});
  return sample_tree_range(view, to, trees, instances, bounds, 0, n,
                           std::span<FloraPlace>(out.data(), out.size()));
}

f32 sample_tree_range(const gfx::WindFieldView& view, Vec2 to, std::span<const FloraInstance> trees,
                      std::span<const gfx::InstanceDesc> instances, std::span<const Vec4> bounds,
                      u32 begin, u32 end, std::span<FloraPlace> out) noexcept {
  f32 most = 1.0f;
  for (u32 i = begin; i < end; ++i) {
    const FloraInstance& fi = trees[i];
    if (fi.instance >= instances.size() || fi.mesh >= bounds.size()) continue;
    const Vec4 b = bounds[fi.mesh];
    const WorldPos crown = wind_place_of(instances[fi.instance], Vec3{b.x, b.y, b.z});
    const gfx::WindResponse r = gfx::wind_response(view, to, crown, crown.y);
    out[i] = FloraPlace{static_cast<f32>(r.along), static_cast<f32>(r.across),
                        static_cast<f32>(r.turbulence)};
    most = std::max(most, std::max(static_cast<f32>(std::hypot(r.along, r.across)),
                                   static_cast<f32>(r.turbulence)));
  }
  return most;
}

void flora_place_wind(const FloraPlace& place, f32 weight, Vec2 to, f32 strength, f32 mean,
                      Vec2& to_here, f32& strength_here) noexcept {
  const f32 along = 1.0f + (place.along - 1.0f) * weight;
  const f32 across = place.across * weight;
  const f32 turbulence = 1.0f + (place.turbulence - 1.0f) * weight;
  if (along == 1.0f && across == 0.0f && turbulence == 1.0f) {
    // The open air's response, and every response at an ease of 0: the free wind, to the bit.
    to_here = to;
    strength_here = strength;
    return;
  }
  const Vec2 local{along * to.x - across * to.y, along * to.y + across * to.x};
  const f32 factor = length(local);
  to_here = factor > 0.0f ? local * (1.0f / factor) : to;
  strength_here = std::max(factor * mean + turbulence * (strength - mean), 0.0f);
}

WindPlaces::~WindPlaces() {
  stop();
  // Every runner ends within a sweep of its solve (the stop) and is waited for before the plan, the
  // tiles and the flag they read go.
  if (jobs_ != nullptr) {
    jobs_->wait(*runners_);
    jobs_.reset();
  }
}

void WindPlaces::stop() noexcept {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    stop_.store(true, std::memory_order_release);
  }
  work_cv_.notify_all();
  done_cv_.notify_all();
}

// The solves' question before each sweep (`gfx::WindFieldBuildDesc::stop`), counted.
bool WindPlaces::ask_stop(const void* self) {
  WindPlaces& p = *static_cast<WindPlaces*>(const_cast<void*>(self));
  p.stop_asks_.fetch_add(1u, std::memory_order_acq_rel);
  if (!p.stop_.load(std::memory_order_acquire)) return false;
  p.stop_answers_.fetch_add(1u, std::memory_order_acq_rel);
  return true;
}

u32 wind_field_runners(u32 asked, u64 budget_bytes, u64 largest_sector_cells,
                       u64 bytes_per_cell) noexcept {
  const u32 want = std::clamp(asked, 1u, k_wind_runners_max);
  const u64 peak = largest_sector_cells * bytes_per_cell;
  if (peak == 0) return want;
  const u64 held = budget_bytes / peak;
  return held >= want ? want : std::max(static_cast<u32>(held), 1u);
}

u32 WindPlaces::runners() const noexcept {
  return jobs_ != nullptr ? jobs_->worker_count(jobs::Pool::Performance) : 0u;
}

u32 WindPlaces::started_tile(u32 n) const noexcept {
  return n < started_.size() ? started_[n] : k_no_tile;
}

f64 WindPlaces::eye_distance2(u32 tile) const noexcept {
  const f64 dx = centre_x_[tile] - eye_x_, dz = centre_z_[tile] - eye_z_;
  return dx * dx + dz * dz;
}

// **The next tile** (W277): the idle tile nearest the eye (ties to the lower index; the plan's
// order with no eye), if it is among the `keep` nearest of the whole plan; else none, and the
// runner waits for the eye to move or a tile to be given back.
u32 WindPlaces::pick_locked() {
  const u32 n = descs_.size();
  if (config_.await_eye && !eye_known_ && n > 1) return k_no_tile;
  const auto distance = [&](u32 t) { return eye_known_ ? eye_distance2(t) : static_cast<f64>(t); };
  u32 best = k_no_tile;
  f64 best_d = 0.0;
  for (u32 t = 0; t < n; ++t) {
    if (state_[t] != k_idle) continue;
    const f64 d = distance(t);
    if (best == k_no_tile || d < best_d) best = t, best_d = d;
  }
  if (best == k_no_tile) return k_no_tile;
  u32 nearer = 0;
  for (u32 t = 0; t < n; ++t) {
    const f64 d = distance(t);
    nearer += d < best_d || (d == best_d && t < best) ? 1u : 0u;
  }
  return nearer < config_.keep ? best : k_no_tile;
}

bool WindPlaces::start(const SceneData& data, const WindFieldOptIn& opt_in, std::string* error,
                       const WindPlacesConfig& config) {
  builder_ = gfx::find_wind_field_builder(opt_in.builder);
  if (builder_ == nullptr) {
    if (error != nullptr) *error = "no wind field builder \"" + opt_in.builder + "\"";
    return false;
  }
  scene_wind_boxes(data, boxes_);
  for (const f64 h : opt_in.layers_m)
    layers_.push_back(h);
  WindFieldOptIn kept = opt_in;
  kept.layers_m.clear();
  for (const f64 h : layers_)
    kept.layers_m.push_back(h);
  if (!scene_wind_tiles(std::span<const gfx::WindFieldBox>(boxes_.data(), boxes_.size()), kept,
                        builder_, descs_, error))
    return false;
  const u32 n = descs_.size();
  config_ = config;
  config_.keep = std::max(config.keep, 1u);
  for (gfx::WindFieldBuildDesc& d : descs_) {
    d.layers_m = std::span<const f64>(layers_.data(), layers_.size());
    if (data.wind.roughness_m > 0.0) d.z0_m = data.wind.roughness_m;
    // A release stops every tile under way at its solve's next sweep.
    d.stop = &ask_stop;
    d.stop_context = this;
    d.multigrid = config.multigrid;  // W298
    centre_x_.push_back(static_cast<f64>(d.corner_x_mm) * 0.001 + 0.5 * d.cell_m * d.nx);
    centre_z_.push_back(static_cast<f64>(d.corner_z_mm) * 0.001 + 0.5 * d.cell_m * d.nz);
  }
  side_m_ = descs_[0].cell_m * descs_[0].nx;
  // **The runners the budget holds** (W297; wind_field.md, "What the runners may hold"): a runner
  // holds one sector's grid at a time, so its peak is the plan's largest grid at 52 bytes a cell
  // (sized without building; a builder that cannot size one is taken at the build's ceiling), and
  // the runners started are as many of those asked as the budget holds, at least one. Read once,
  // here. **The load has sized it already** (`size_scene_wind_field`, from the same loaded
  // instances), so a plan whose boxes hash as the load's, with as many tiles, takes its figure and
  // sizes nothing on the frame's thread; a scene made by hand, or boxes moved since, is sized here.
  const WindFieldSized* sized = config.sized;
  config_.sized = nullptr;
  const std::span<const gfx::WindFieldBox> planned(boxes_.data(), boxes_.size());
  if (sized != nullptr && sized->boxes != 0 && sized->boxes == boxes_.size() && sized->tiles == n &&
      sized->boxes_hash == wind_boxes_hash(planned))
    largest_cells_ = sized->largest_sector_cells;
  else
    largest_cells_ = wind_plan_largest_cells(
        *builder_, std::span<const gfx::WindFieldBuildDesc>(descs_.data(), descs_.size()));
  const u32 asked = std::clamp(config.workers, 1u, k_wind_runners_max);
  config_.workers =
      wind_field_runners(asked, config.memory_bytes, largest_cells_, runner_bytes_per_cell());
  if (config_.workers < asked)
    ENGINE_LOG_WARN(log_renderer, "the wind field starts fewer runners than asked, by its memory",
                    log::field("asked", asked), log::field("started", config_.workers),
                    log::field("runner_mib", runner_peak_bytes() >> 20),
                    log::field("budget_mib", config.memory_bytes >> 20),
                    log::field("largest_sector_cells", largest_cells_));
  // Everything the frame and the runners keep, made here: no frame allocates for the field.
  tiles_.resize(n);
  state_.resize(n, u8{k_idle});
  finished_.reserve(n);
  taking_.reserve(n);
  visible_.reserve(n);
  visible_of_.reserve(n);
  kept_distance_.reserve(n);
  started_.reserve(std::min(k_started_kept, 8u * n));
  ENGINE_LOG_INFO(log_renderer, "the wind field builds", log::field("boxes", boxes_.size()),
                  log::field("tiles", n), log::field("cells_x", descs_[0].nx),
                  log::field("cells_z", descs_[0].nz), log::field("cell_m", descs_[0].cell_m),
                  log::field("slices", layers_.size()), log::field("workers", config_.workers),
                  log::field("keep", config_.keep),
                  log::field("runner_mib", runner_peak_bytes() >> 20));
  // The runners, one a worker of the field's own pool (unpinned beside the frame's, as the
  // poser's is): each takes tiles until the stop, a failure, or nothing within the bound is left.
  // Named for the field (`wind-<i>`, the idle efficiency worker `wind-e0`; W297), so a profile
  // tells them from the engine pool's `perf-<i>`.
  jobs::JobSystemConfig pool;
  pool.performance_workers = config_.workers;
  pool.efficiency_workers = 1;  // never used; 0 would be one a CPU
  pool.pin_threads = false;
  pool.name = "wind";
  jobs_ = std::make_unique<jobs::JobSystem>(pool);
  runners_ = std::make_unique<jobs::Counter>();
  Vector<jobs::Job> runs;
  for (u32 w = 0; w < config_.workers; ++w)
    runs.push_back(jobs::Job{&runner, this, nullptr});
  jobs_->schedule(jobs::Pool::Performance, std::span<const jobs::Job>(runs.data(), runs.size()),
                  *runners_);
  return true;
}

// **The built tiles, kept** (W216; wind_tile_cache.h; wind_field.md, "A built tile kept and read
// back"). All three run on a runner, outside the lock, on the tile's own slot: the frame's thread
// reads, writes and hashes nothing for it. A field with no root, or whose builder names no key,
// keeps nothing and runs as it did.
gfx::WindFieldTileKey WindPlaces::kept_key(u32 t) {
  if (config_.ddc_root.empty() || builder_->tile_key == nullptr) return {};
  // Once a field, by the first runner here: what a killed writer left beside the tiles.
  if (!swept_.exchange(true, std::memory_order_acq_rel)) {
    if (const u32 removed = sweep_wind_tiles(config_.ddc_root); removed != 0)
      ENGINE_LOG_INFO(log_renderer, "kept wind tiles: stale temporary files removed",
                      log::field("count", removed));
  }
  return builder_->tile_key(descs_[t]);
}

bool WindPlaces::read_kept(u32 t, const gfx::WindFieldTileKey& key,
                           gfx::WindFieldBuildReport& report) {
  if (key.key == 0) return false;
  WindTileAccount account;
  std::string why;
  switch (read_wind_tile(config_.ddc_root, key, descs_[t], tiles_[t], account, why)) {
    case WindTileRead::absent: return false;
    case WindTileRead::refused:
      tiles_refused_.fetch_add(1u, std::memory_order_acq_rel);
      ENGINE_LOG_INFO(log_renderer, "a kept wind tile is not its key's, and is built again",
                      log::field("tile", t), log::field("why", why),
                      log::field("path", wind_tile_path(config_.ddc_root, key.key)));
      return false;
    case WindTileRead::hit: break;
  }
  report.clamped = account.clamped;
  report.capped = account.capped;
  tiles_read_.fetch_add(1u, std::memory_order_acq_rel);
  return true;
}

void WindPlaces::keep_built(u32 t, const gfx::WindFieldTileKey& key,
                            const gfx::WindFieldBuildReport& report) {
  // A tile no sector of which solved anything is the open response, a fill: as cheap to build as to
  // read, and a city's outskirts would keep half a mebibyte each of the same bytes. And only what
  // the desc asked for is kept, since that is all a reader will take.
  if (key.key == 0 || report.cells_solved == 0 || !wind_tile_is(tiles_[t], descs_[t])) return;
  const io::Status status = write_wind_tile(config_.ddc_root, key, tiles_[t],
                                            WindTileAccount{report.clamped, report.capped});
  if (status == io::Status::Ok) {
    tiles_written_.fetch_add(1u, std::memory_order_acq_rel);
    return;
  }
  // The tile in hand is good and the load goes on; the next load builds it again. Said for the
  // first alone: a root that takes no file takes none of a city's.
  if (tiles_unwritten_.fetch_add(1u, std::memory_order_acq_rel) == 0)
    ENGINE_LOG_WARN(log_renderer, "a built wind tile could not be kept, the next load builds it",
                    log::field("tile", t), log::field("status", io::status_name(status)),
                    log::field("path", wind_tile_path(config_.ddc_root, key.key)));
}

// **A runner** (W277): takes the next tile under the lock, reads it (W216) or builds it outside it
// into the tile's own slot (a tile is a function of its desc alone, so the bytes never depend on
// which runner built it or when, nor on whether this process did), and hands it to the frame as
// finished. Ends at the stop, at a failure, and waits while nothing within the bound is left to
// build.
void WindPlaces::runner(void* self_ptr) {
  WindPlaces& self = *static_cast<WindPlaces*>(self_ptr);
  for (;;) {
    u32 t = k_no_tile;
    {
      std::unique_lock<std::mutex> lock(self.mutex_);
      self.work_cv_.wait(lock, [&] {
        if (self.stop_.load(std::memory_order_acquire) || self.build_failed_) return true;
        t = self.pick_locked();
        return t != k_no_tile;
      });
      if (self.stop_.load(std::memory_order_acquire) || self.build_failed_) return;
      self.state_[t] = k_building;
      if (self.started_.size() < self.started_.capacity()) self.started_.push_back(t);
      self.tiles_started_.fetch_add(1u, std::memory_order_acq_rel);
    }
    gfx::WindFieldBuildReport one;
    std::string why;
    const gfx::WindFieldTileKey key = self.kept_key(t);
    const bool read = self.read_kept(t, key, one);
    const bool ok = read || self.builder_->build(self.descs_[t], self.tiles_[t], &one, &why);
    if (!ok) {
      {
        const std::lock_guard<std::mutex> lock(self.mutex_);
        self.state_[t] = k_idle;
        if (!self.stop_.load(std::memory_order_acquire) && !self.build_failed_) {
          self.build_failed_ = true;
          self.build_error_ = why;
        }
      }
      self.done_cv_.notify_all();
      self.work_cv_.notify_all();  // the other runners end too
      return;
    }
    // Before the tile is counted finished: the frame moves it out of its slot from then on.
    if (!read) self.keep_built(t, key, one);
    u32 done = 0;
    {
      const std::lock_guard<std::mutex> lock(self.mutex_);
      done = ++self.logged_;
    }
    // One line a finished tile, from its runner (a sink takes records from any thread), so a field
    // of several tiles says how far it is; never a line a frame. Said before the tile is counted
    // built, so whoever reads the count has the line.
    if (read)
      ENGINE_LOG_INFO(log_renderer, "a wind field tile is read", log::field("tile", t),
                      log::field("built", done), log::field("tiles", self.descs_.size()),
                      log::field("cells", u64{self.descs_[t].nx} * self.descs_[t].nz));
    else
      ENGINE_LOG_INFO(log_renderer, "a wind field tile is built", log::field("tile", t),
                      log::field("built", done), log::field("tiles", self.descs_.size()),
                      log::field("seconds", one.seconds),
                      log::field("cells", u64{self.descs_[t].nx} * self.descs_[t].nz),
                      log::field("solved", one.cells_solved));
    {
      const std::lock_guard<std::mutex> lock(self.mutex_);
      self.state_[t] = k_built;
      self.finished_.push_back(t);
      gfx::WindFieldBuildReport& r = self.built_report_;
      r.cells_solved += one.cells_solved;
      r.clamped += one.clamped;
      r.sweeps_max = std::max(r.sweeps_max, one.sweeps_max);
      r.seconds += one.seconds;
      r.zone_places += one.zone_places;
      r.zone_visits += one.zone_visits;
      r.capped += one.capped;
      r.cell_sweeps += one.cell_sweeps;
      self.tiles_built_.fetch_add(1u, std::memory_order_acq_rel);
    }
    self.done_cv_.notify_all();
  }
}

void WindPlaces::fail(const std::string& why) {
  failed_ = true;
  error_ = why;
  ++warnings_;
  ENGINE_LOG_WARN(log_renderer, "the wind field is not built, the free wind holds",
                  log::field("why", error_));
}

// **The bound near the eye** (W277): past `keep` tiles in the view, the farthest are given back,
// but only those farther than the `keep`-th nearest tile of the plan by more than half a tile's
// side, so an eye standing on the line between two tiles does not give one back and build it
// again with each step. A tile given back is idle again, and built again to the same bytes if the
// eye returns, or read back where the field keeps its tiles (W216).
void WindPlaces::evict() {
  if (!eye_known_ || visible_.size() <= config_.keep) return;
  kept_distance_.clear();
  for (u32 t = 0; t < descs_.size(); ++t)
    kept_distance_.push_back(eye_distance2(t));
  const u32 k = std::min(config_.keep, kept_distance_.size()) - 1u;
  std::nth_element(kept_distance_.begin(), kept_distance_.begin() + k, kept_distance_.end());
  const f64 limit = std::sqrt(kept_distance_[k]) + 0.5 * side_m_;
  while (visible_.size() > config_.keep) {
    u32 far = k_no_tile;
    f64 far_d = limit * limit;
    for (u32 v = 0; v < visible_.size(); ++v) {
      const f64 d = eye_distance2(visible_of_[v]);
      if (d > far_d) far = v, far_d = d;
    }
    if (far == k_no_tile) break;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      state_[visible_of_[far]] = k_idle;
    }
    visible_.erase_unordered_at(far);
    visible_of_.erase_unordered_at(far);
    ++evictions_;
    view_changed = true;
  }
}

bool WindPlaces::frame(f64 world_time_s, f64 wait_s, const WorldPos* eye) {
  if (failed_) return false;
  if (stop_.load(std::memory_order_acquire)) {
    // Released: nothing more is taken up; once every runner has ended the field is said stopped.
    if (runners_ != nullptr && runners_->done())
      fail("the wind field's build was stopped after " + std::to_string(tiles_built()) + " of " +
           std::to_string(descs_.size()) + " tiles");
    return false;
  }
  if (eye != nullptr) {
    // Where the next tiles are measured from; the runners waiting for an eye or a tile in the bound
    // are woken when it moved.
    bool moved = false;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      moved = !eye_known_ || eye->x != eye_x_ || eye->z != eye_z_;
      eye_x_ = eye->x;
      eye_z_ = eye->z;
      eye_known_ = true;
    }
    if (moved) work_cv_.notify_all();
  }
  // Waited for (the default): the first frame of a plan of one tile waits for it, at most `wait_s`,
  // so a field built in that time is there from the first picture and a capture is the same
  // however fast the frames ran. **Only a plan of one tile waits**, and only the first frame.
  bool in_wait = false;
  const bool first = !waited_;
  waited_ = true;
  if (first && wait_s > 0.0 && descs_.size() == 1u) {
    ++waits_;
    std::unique_lock<std::mutex> lock(mutex_);
    in_wait = done_cv_.wait_for(lock, std::chrono::duration<f64>(wait_s), [this] {
      return !finished_.empty() || build_failed_ || stop_.load(std::memory_order_acquire);
    });
    in_wait = in_wait && !finished_.empty();
    if (!in_wait) {
      ++gave_up_;
      ++warnings_;
      ENGINE_LOG_WARN(log_renderer,
                      "the wind field is not there after the first frame's wait, the free wind "
                      "holds until it arrives",
                      log::field("waited_s", wait_s), log::field("tiles_built", tiles_built()),
                      log::field("tiles", descs_.size()));
    }
  }
  // The trees' ease as it stood before this frame changed the view: an arrival and a tile given
  // back in one frame (the common case once the view holds `keep`) both ease from it, so it is
  // read once, before either moves `arrived_s_`.
  const f32 weight_now = weight(world_time_s);
  // **A tile is seen when it is done**: the tiles finished since the last frame are taken up.
  taking_.clear();
  bool build_failed = false;  // `build_failed_` is the runners' too: read under the lock only
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    build_failed = build_failed_;
    if (build_failed) {
      error_ = build_error_;
    } else {
      for (const u32 t : finished_) {
        taking_.push_back(t);
        state_[t] = k_seen;
      }
      finished_.clear();
      report_ = built_report_;
    }
  }
  if (build_failed) {
    fail(error_);
    stop();
    visible_.clear();
    visible_of_.clear();
    ready_ = false;
    return false;
  }
  if (!taking_.empty()) {
    for (const u32 t : taking_) {
      visible_.push_back(std::move(tiles_[t]));
      visible_of_.push_back(t);
    }
    weight_before = weight_now;
    if (!in_wait) ++late_arrivals_;
    // In slices the trees' ease begins when they take the pass that samples this tile
    // (`adopt_pass`), not here, where they still hold the last one's places.
    if (in_wait)
      arrived_s_ = world_time_s - k_wind_place_ease_s;
    else if (config_.trees_a_frame == 0)
      arrived_s_ = world_time_s;
    ++view_version_;
    view_changed = true;
    trees_fresh = false;
    if (!arrived_) {
      arrived_ = true;
      u64 cells = 0, bytes = 0;
      for (const gfx::WindFieldTile& t : visible_)
        cells += u64{t.nx} * t.nz, bytes += t.bytes();
      ENGINE_LOG_INFO(log_renderer, "the wind field is there", log::field("tiles", visible_.size()),
                      log::field("of", descs_.size()), log::field("cells", cells),
                      log::field("slices", layers_.size()), log::field("bytes", bytes),
                      log::field("solved", report_.cells_solved),
                      log::field("sweeps_max", report_.sweeps_max),
                      log::field("clamped", report_.clamped),
                      log::field("seconds", report_.seconds), log::field("read", tiles_read()));
    }
  }
  const u32 before = evictions_;
  evict();
  if (evictions_ != before) {
    weight_before = weight_now;
    if (config_.trees_a_frame == 0) arrived_s_ = world_time_s;
    ++view_version_;
    trees_fresh = false;
  }
  ready_ = !visible_.empty();
  return ready_;
}

gfx::WindFieldView WindPlaces::view() const noexcept {
  return gfx::WindFieldView{std::span<const gfx::WindFieldTile>(visible_.data(), visible_.size())};
}

f32 WindPlaces::weight(f64 world_time_s) const noexcept {
  if (!arrived_) return 0.0f;
  const f64 t = (world_time_s - arrived_s_) / ease_s_;
  return static_cast<f32>(std::clamp(t, 0.0, 1.0));
}

void WindPlaces::reserve(u32 tree_count, u32 bodies) {
  water_.reserve(bodies);
  if (config_.trees_a_frame == 0) return;
  trees.reserve(tree_count);
  trees_next_.reserve(tree_count);
  trees_from.reserve(tree_count);
  trees_now.reserve(tree_count);
}

// **A view that changed after the trees took their places** (W277: a tile arrived or was given
// back): each tree's ease starts from what it read at this moment, so a tile's arrival never steps
// a tree that was already under the field.
void WindPlaces::ease_from_read(f32 w) {
  const u32 n = trees.size();
  trees_from.resize(n, FloraPlace{1.0f, 0.0f, 1.0f});
  for (u32 i = 0; i < n; ++i) {
    const FloraPlace a = trees_from_free ? FloraPlace{1.0f, 0.0f, 1.0f} : trees_from[i];
    const FloraPlace& b = trees[i];
    trees_from[i] =
        FloraPlace{a.along + (b.along - a.along) * w, a.across + (b.across - a.across) * w,
                   a.turbulence + (b.turbulence - a.turbulence) * w};
  }
  trees_from_free = false;
}

void WindPlaces::sample_whole(Vec2 to, std::span<const FloraInstance> list,
                              std::span<const gfx::InstanceDesc> instances,
                              std::span<const Vec4> bounds) {
  if (view_changed && tree_samples > 0 && trees.size() == list.size())
    ease_from_read(weight_before);
  view_changed = false;
  trees_most = sample_tree_places(view(), to, list, instances, bounds, trees);
  tree_samples += list.size();
  trees_to = to;
  trees_fresh = true;
}

void WindPlaces::adopt_pass(f64 world_time_s) {
  if (pass_eases_ || config_.trees_take == TreesTake::Eased) {
    // The trees' first places ease from the free wind; later ones from what each reads now, whose
    // bound is the blend of the two bounds (a blend's length is at most the lengths' blend).
    if (!trees.empty()) {
      const f32 w = weight(world_time_s);
      const f32 from = trees_from_free ? 1.0f : from_most_;
      from_most_ = from + (own_most_ - from) * w;
      ease_from_read(w);
    }
    arrived_s_ = world_time_s;
    ease_s_ = k_wind_place_ease_s;
    if (pass_eases_) {
      tile_ease_s_ = world_time_s;
    } else {
      // **A turn's ease lasts as long as its pass took to sample**, so where the wind keeps turning
      // it ends as the next pass is taken and the trees never stand still between two; and never
      // less than what is left of a tile's, whose places the trees are still going to.
      ease_s_ =
          std::max(world_time_s - pass_began_s_, tile_ease_s_ + k_wind_place_ease_s - world_time_s);
      if (!(ease_s_ > 0.0)) {
        // The world's clock stood still over the pass: there is no time to ease in, so at once.
        ease_s_ = k_wind_place_ease_s;
        arrived_s_ = world_time_s - k_wind_place_ease_s;
      }
    }
  }
  trees.swap(trees_next_);
  trees_to = pass_to_;
  own_most_ = pass_most_;
  pass_ = Pass::none;
  pass_eases_ = false;
  ++tree_passes_;
}

void WindPlaces::land_slice() {
  std::copy(trees_next_.data() + landed_, trees_next_.data() + pass_at_, trees.data() + landed_);
  landed_ = pass_at_;
  if (pass_ != Pass::sampled) {
    own_most_ = std::max(own_most_, pass_most_);  // part of the trees still read the last pass
    return;
  }
  trees_to = pass_to_;
  own_most_ = pass_most_;
  pass_ = Pass::none;
  pass_lands_ = false;
  ++tree_passes_;
}

// One frame in slices, in this order: what the last frame sampled is taken up (this frame's padding
// has read its largest), a pass that is due begins, its next slice is sampled, and the padding's
// scale is set to what the trees may read in the next frame.
bool WindPlaces::sample_slice(Vec2 to, f64 world_time_s, std::span<const FloraInstance> list,
                              std::span<const gfx::InstanceDesc> instances,
                              std::span<const Vec4> bounds) {
  const u32 n = static_cast<u32>(list.size());
  if (pass_lands_)
    land_slice();
  else if (pass_ == Pass::sampled)
    adopt_pass(world_time_s);
  if (pass_ == Pass::none) {
    const bool turned = to.x * trees_to.x + to.y * trees_to.y < std::cos(k_wind_place_turn);
    if (trees.empty() || view_changed || turned) {
      pass_ = Pass::sampling;
      pass_eases_ = trees.empty() || view_changed;
      pass_lands_ = !pass_eases_ && config_.trees_take == TreesTake::Landing;
      landed_ = 0;
      pass_at_ = 0;
      pass_began_s_ = world_time_s;
      pass_to_ = to;
      pass_most_ = 1.0f;
      trees_next_.resize(n, FloraPlace{});
      view_changed = false;
    }
  }
  if (pass_ == Pass::sampling) {
    // A tile that changed the view under the pass: the trees sampled from here on read it, so the
    // trees ease into this pass too, and `view_changed` stays set for the next one to begin with.
    // **A pass that lands stops landing there**: the trees that have landed keep their places, the
    // rest keep their old ones, and all of them ease from what they read when the pass is done.
    if (view_changed) {
      pass_eases_ = true;
      pass_lands_ = false;
    }
    const u32 begin = pass_at_;
    const u32 end = n - begin > config_.trees_a_frame ? begin + config_.trees_a_frame : n;
    // A tree the sampler leaves out keeps the place it has, as in the whole form (`trees` is as
    // long as the list here, or empty before the first places: `slices_frame` takes any other
    // length).
    if (trees.empty())
      std::fill(trees_next_.data() + begin, trees_next_.data() + end, FloraPlace{});
    else
      std::copy(trees.data() + begin, trees.data() + end, trees_next_.data() + begin);
    pass_most_ =
        std::max(pass_most_, sample_tree_range(view(), pass_to_, list, instances, bounds, begin,
                                               end, std::span<FloraPlace>(trees_next_.data(), n)));
    tree_samples += end - begin;
    pass_at_ = end;
    if (end == n) pass_ = Pass::sampled;
  }
  // **What the next frame's padding reads**: the largest any tree may read in the next frame. The
  // trees' own places; while they ease, those they ease from (a blend of two places is no larger
  // than the larger of them); and what the next frame takes up, the whole pass once it is sampled
  // or, where the slices land, all of it so far.
  const bool eased = !(weight(world_time_s) < 1.0f);
  trees_most = eased ? own_most_ : std::max(from_most_, own_most_);
  if (pass_ == Pass::sampled || pass_lands_) trees_most = std::max(trees_most, pass_most_);
  if (trees.empty()) return false;
  trees_fresh = eased && pass_ == Pass::none;
  return true;
}

bool WindPlaces::slices_frame(Vec2 to, f64 world_time_s, std::span<const FloraInstance> list,
                              std::span<const gfx::InstanceDesc> instances,
                              std::span<const Vec4> bounds) {
  // Whole in slices too: no tree, the first places of a field the first frame waited for (so every
  // picture of the scene has them), and a list whose length changed under its places.
  const u32 n = static_cast<u32>(list.size());
  const bool whole = n == 0 || (tree_samples == 0 && waits_ > gave_up_) ||
                     (!trees.empty() && trees.size() != n) ||
                     (pass_ != Pass::none && trees_next_.size() != n);
  if (!whole) return sample_slice(to, world_time_s, list, instances, bounds);
  if (tree_samples > 0) {
    // The places the trees ease from are another list's: from the free wind, as the whole form does
    // then, and from now where a tile was waiting for its pass. A turn's own ease is dropped: the
    // trees read their new places at once.
    if (view_changed || pass_eases_) tile_ease_s_ = world_time_s;
    arrived_s_ = tile_ease_s_;
    ease_s_ = k_wind_place_ease_s;
  } else {
    tile_ease_s_ = arrived_s_;
  }
  trees_from_free = true;
  from_most_ = 1.0f;
  pass_ = Pass::none;
  pass_eases_ = false;
  pass_lands_ = false;
  sample_whole(to, list, instances, bounds);
  own_most_ = trees_most;
  return true;
}

TreePlacesFrame WindPlaces::trees_frame(Vec2 to, f64 world_time_s,
                                        std::span<const FloraInstance> list,
                                        std::span<const gfx::InstanceDesc> instances,
                                        std::span<const Vec4> bounds) {
  const u32 n = static_cast<u32>(list.size());
  const bool turned = to.x * trees_to.x + to.y * trees_to.y < std::cos(k_wind_place_turn);
  if (!trees_fresh || turned || trees.size() != n) {
    if (config_.trees_a_frame == 0)
      sample_whole(to, list, instances, bounds);
    else if (!slices_frame(to, world_time_s, list, instances, bounds))
      return TreePlacesFrame{};
  }
  TreePlacesFrame out{trees.data(), weight(world_time_s)};
  if (!trees_from_free && trees_from.size() == n) {
    // Easing from what the trees read before the view changed (in the eased form, before a turn's
    // pass too): the blend, at the full weight.
    const f32 w = out.weight;
    if (w < 1.0f) {
      trees_now.resize(n, FloraPlace{});
      for (u32 i = 0; i < n; ++i) {
        const FloraPlace& a = trees_from[i];
        const FloraPlace& b = trees[i];
        trees_now[i] =
            FloraPlace{a.along + (b.along - a.along) * w, a.across + (b.across - a.across) * w,
                       a.turbulence + (b.turbulence - a.turbulence) * w};
      }
      out.places = trees_now.data();
    }
    out.weight = 1.0f;
  }
  return out;
}

const gfx::WindAreaResponse& WindPlaces::water_area(u32 body, Vec2 to, f64 x0, f64 z0, f64 x1,
                                                    f64 z1, f64 height_m) {
  if (body >= water_.size()) water_.resize(body + 1u, WaterArea{});
  WaterArea& w = water_[body];
  const f64 rect[5] = {x0, z0, x1, z1, height_m};
  if (w.view == view_version_ && w.view != 0 && std::memcmp(&w.to, &to, sizeof(to)) == 0 &&
      std::memcmp(w.rect, rect, sizeof(rect)) == 0)
    return w.area;
  w.area = gfx::wind_area_response(view(), to, x0, z0, x1, z1, height_m);
  w.view = view_version_;
  w.to = to;
  std::memcpy(w.rect, rect, sizeof(rect));
  water_samples_ += w.area.samples;
  return w.area;
}

// ---- the GPU scene's half
// ------------------------------------------------------------------------

// The water: once a frame, before the bodies' seas are stepped. The build starts on the scene's
// first frame; once the tile is there, each body's wind is the free wind (the live one, else the
// hand's, else the scene's at the sky's hour) times its area's response, handed to the body's sea
// as a live wind of its own, so it steps there by the sea's growth law.
void GpuScene::wind_places_frame(f64 sky_time_s, f64 world_time_s, const gfx::WindLive& live) {
  if (data_ == nullptr || !data_->sky.has_value() || !data_->sky->wind.has_value() ||
      !data_->sky->wind->field.has_value())
    return;
  if (wind_places_ == nullptr) {
    wind_places_ = std::make_unique<WindPlaces>();
    WindFieldOptIn opt_in;
    std::string error;
    // The load refused what the schema refuses (check_scene_wind_field); a start that still fails
    // (a scene made by hand, not read from a file) is said once and the free wind holds.
    // The runners and the bound are read once, at the field's start (W277); the runners wait for
    // the first frame's eye before a plan of several tiles takes its first.
    WindPlacesConfig config;
    config.workers = static_cast<u32>(wind_field_workers.get());
    config.keep = static_cast<u32>(wind_field_keep.get());
    config.await_eye = true;
    config.memory_bytes = static_cast<u64>(wind_field_memory_mib.get()) << 20;
    config.multigrid = wind_field_multigrid.get();  // W298
    config.sized = &data_->wind_sized;              // the load's sizing (W297)
    config.trees_a_frame = static_cast<u32>(wind_trees_a_frame.get());
    config.trees_take = wind_trees_take.get();
    // W216: the root this scene's meshes and micromaps are kept under, none where it was loaded
    // with no cache or made by hand.
    if (data_->mesh_options.cache) config.ddc_root = data_->mesh_options.ddc;
    if (!read_scene_wind_field(*data_->sky->wind->field, "the scene", opt_in, error) ||
        !wind_places_->start(*data_, opt_in, &error, config))
      wind_places_->fail(error);
    else
      wind_places_->reserve(flora_instances_.capacity(), water_wind_.size());
  }
  // The eye the last frame stood at (`flora_frame` sets it every frame, after this): the tiles
  // nearest it are built first and kept.
  if (!wind_places_->frame(world_time_s, wind_field_wait.get() ? wind_field_wait_s.get() : 0.0,
                           tail_eye_known_ ? &tail_eye_ : nullptr))
    return;
  gfx::WindLive free = live;
  if (!free.set) {
    gfx::WindDesc held;
    const gfx::WindDesc& used = scene_wind_in_use(data_->wind, held);
    if (used.kind == gfx::WindKind::none) return;
    const gfx::WindSample now = gfx::wind_at(used, sky_time_s);
    free.set = true;
    free.mean_m_s = now.speed_m_s;
    free.to_deg = std::atan2(static_cast<f64>(now.to.y), static_cast<f64>(now.to.x)) *
                  (180.0 / gfx::k_wind_pi);
  }
  const Vec2 to = gfx::wind_unit(free.to_deg);
  for (u32 body = 0; body < water_wind_.size(); ++body) {
    WaterWindBody& b = water_wind_[body];
    if (b.mesh >= data_->parts.size()) continue;
    const geometry::ClusterMeshPart& part = data_->parts[b.mesh];
    // A body with no instance has no place in the world to read: the free wind holds.
    const u32 at = b.instance;
    if (at >= data_->instances.size()) continue;
    // The body's area: its mesh's grid square in the world (its x and z extents), clipped to the
    // tile and sampled at most k_wind_area_samples_side a side by the sampler, once until the free
    // wind's direction, the body's place or the view changes (W231).
    const f32 side = 65535.0f * part.quant_scale;
    const WorldPos lo = wind_place_of(data_->instances[at], part.quant_origin);
    const WorldPos hi =
        wind_place_of(data_->instances[at], part.quant_origin + Vec3{side, 0.0f, side});
    const gfx::WindAreaResponse& area =
        wind_places_->water_area(body, to, std::min(lo.x, hi.x), std::min(lo.z, hi.z),
                                 std::max(lo.x, hi.x), std::max(lo.z, hi.z), lo.y + 1.0);
    if (!area.inside) continue;
    const Vec2 turned = gfx::wind_turned(to, area.along, area.across);
    b.place_live = free;
    b.place_live.mean_m_s = free.mean_m_s * area.speed;
    b.place_live.to_deg = std::atan2(static_cast<f64>(turned.y), static_cast<f64>(turned.x)) *
                          (180.0 / gfx::k_wind_pi);
    b.place_speed = area.speed;
  }
}

// The trees: each swaying instance's place at its crown's middle (its mesh's bound's centre), when
// the tile has arrived or the free wind turned past `k_wind_place_turn`; and the frame's mean and
// ease for the poser.
void GpuScene::wind_places_pose(FloraPoseFrame& frame, f64 sky_time_s, const gfx::WindLive& live) {
  if (wind_places_ == nullptr || !wind_places_->ready()) return;
  const TreePlacesFrame read = wind_places_->trees_frame(
      frame.wind_to, frame.time_s,
      std::span<const FloraInstance>(flora_instances_.data(), flora_instances_.size()),
      std::span<const gfx::InstanceDesc>(instance_table_.data(), instance_table_.size()),
      std::span<const Vec4>(flora_bounds_.data(), flora_bounds_.size()));
  // The free mean the gust is over: the live wind's (through the trees' lag), the hand's, or the
  // scene's at the sky's hour, over the mean day's 5 m/s; the frame's own strength where none is.
  f32 mean = frame.wind_strength;
  const gfx::WindLive held_live = flora_wind_lag_.held(live);
  if (held_live.set) {
    mean = static_cast<f32>(held_live.mean_m_s / k_flora_wind_mean_m_s);
  } else if (data_ != nullptr) {
    gfx::WindDesc held;
    const gfx::WindDesc& used = scene_wind_in_use(data_->wind, held);
    if (used.kind != gfx::WindKind::none)
      mean = static_cast<f32>(gfx::wind_at(used, sky_time_s).speed_m_s / k_flora_wind_mean_m_s);
  }
  frame.places = read.places;
  frame.place_weight = read.weight;
  frame.wind_mean = mean;
}

f32 GpuScene::wind_places_ceiling() const noexcept {
  return wind_places_ != nullptr && wind_places_->ready() ? wind_places_->trees_most : 1.0f;
}

}  // namespace engine::renderer
