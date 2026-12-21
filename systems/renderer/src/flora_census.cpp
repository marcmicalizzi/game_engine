// What a swaying tree's motion is a frame, for the chain's census (R206; renderer.md, "What a gale
// builds"; flythrough.h, `VisibleCensus::motion`). A measurement, never read by a frame: with
// `renderer.rt.census_motion` off (the default) it costs one tunable read a frame and holds
// nothing.
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/flora_motion.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/gpu_scene.h>

#include <algorithm>
#include <cmath>

namespace engine::renderer {
namespace {

tunables::Bool census_motion{"renderer.rt.census_motion", false,
                             "Measure every swaying tree's motion a frame (its parts' tips against "
                             "the last frame's pose) and its crown's distance, for engine-view "
                             "--census's histogram of the deforming entries (R206)"};
// R413 (renderer.md, "What a ring's sway costs"): the swaying trees counted by ring every posed
// frame, and the mask of the tail's rings placed rigid.
tunables::Bool census_rings{"renderer.flora.ring_census", false,
                            "Count the swaying trees and their parts by ring every posed frame, "
                            "for the summary's flora.rings (R413); off, the default, counts "
                            "nothing"};
tunables::Int still_rings{"renderer.flora.still_rings", 0, 0, 255,
                          "A mask over the tail's rings (bit r for ring r) whose trees are placed "
                          "rigid at their sway's padding, for a measurement of what a ring's sway "
                          "costs (R413); 0, the default, sways what the rules sway. Read when a "
                          "tile is written"};

// A part's tip as the pose puts it: the bend at its whole weight, then its ancestors' frame.
Vec3 posed_tip(const gfx::FloraPartPose& pose, Vec3 tip) noexcept {
  Vec3 p;
  Vec3 n;
  gfx::flora_bend(pose, 1.0f, tip, Vec3{0.0f, 1.0f, 0.0f}, p, n);
  return p;
}

}  // namespace

// `place` is the frame's (frame_places.h; T383): last frame's poses are the region of the place
// before it, which no frame writes again for `k_joint_slots - 1` frames, so both are on the
// host's mapping. (After a recording that failed, the place before is still the last submitted
// frame's, and this frame's region is posed again: the measure is this frame against that one.)
void GpuScene::measure_motion(FramePlace place, const WorldEye& eye) {
  if (!census_motion.get()) {
    motion_.clear();
    return;
  }
  const u32 slot = place.index();
  if (flora_poses_.mapped == nullptr || k_joint_slots < 2) return;
  motion_.assign(instance_table_.size(), Vec2{0.0f, 0.0f});
  // A tree is measured only where the slot held the same tree, posed, the frame before: a tree a
  // tile has just brought (or a record handed on to another) would read another's last pose.
  if (motion_last_.size() < instance_table_.size()) motion_last_.resize(instance_table_.size(), 0);
  const u32 before = FramePlaces::before(place).index();
  const u8* base = static_cast<const u8*>(flora_poses_.mapped) + gfx::k_flora_field_frame_bytes;
  const auto* now =
      reinterpret_cast<const gfx::FloraPartPose*>(base + u64{slot} * flora_region_bytes());
  const auto* last =
      reinterpret_cast<const gfx::FloraPartPose*>(base + u64{before} * flora_region_bytes());
  for (const FloraInstance& tree : flora_instances_) {
    if (tree.instance >= instance_table_.size() || tree.mesh >= flora_meshes_.size()) continue;
    const u64 key = (tree.last_tick << 32) | tree.first_part;
    const bool held = motion_last_[tree.instance] == key - (u64{1} << 32);
    motion_last_[tree.instance] = key;
    if (!held) continue;
    const FloraMesh& mesh = flora_meshes_[tree.mesh];
    f32 most = 0.0f;
    for (u32 p = 0; p < mesh.part_count(); ++p) {
      const geometry::ClusterFileMotionPart& part = mesh.parts[p];
      const Vec3 tip = part.pivot + part.direction * part.length;
      const Vec3 a = posed_tip(now[tree.first_part + p], tip);
      const Vec3 b = posed_tip(last[tree.first_part + p], tip);
      most = std::max(most, length(a - b));
    }
    const gfx::InstanceDesc& placed = instance_table_[tree.instance];
    // The crown: the mesh's rest bounds' centre carried by the instance's 3x4 into the eye's frame.
    const Vec4 bounds = tree.mesh < flora_bounds_.size() ? flora_bounds_[tree.mesh] : Vec4{};
    const Vec3 centre{bounds.x, bounds.y, bounds.z};
    const Vec3 from_eye = relative(gfx::instance_cell(placed), eye) +
                          Vec3{dot(placed.rows[0].xyz(), centre), dot(placed.rows[1].xyz(), centre),
                               dot(placed.rows[2].xyz(), centre)};
    motion_[tree.instance] = Vec2{most * placed.scale_max, std::max(length(from_eye), 1e-3f)};
  }
}

u32 flora_still_rings_tunable() noexcept { return static_cast<u32>(still_rings.get()); }

// **The swaying trees by ring** (R413): every tree the poser holds, by its slot's rank in the drop
// order (0 the load's, a tail tree's ring + 1), and its parts. What splitting each part into one
// rigid piece, or two, would add is read off the parts: a tree of `n` parts becomes `n` or `2 n`
// instances. A frame's counts into fixed arrays; nothing allocates.
void GpuScene::count_sway_rings() {
  if (!census_rings.get()) return;
  constexpr u32 ranks = FloraStats::k_ring_ranks;
  u32 trees[ranks] = {};
  u32 parts[ranks] = {};
  for (const FloraInstance& tree : flora_instances_) {
    if (tree.mesh >= flora_meshes_.size()) continue;
    const u32 rank = std::min(rt_instance_rank(tree.instance), ranks - 1);
    ++trees[rank];
    parts[rank] += flora_meshes_[tree.mesh].part_count();
  }
  for (u32 r = 0; r < ranks; ++r) {
    flora_stats_.ring_trees[r] += trees[r];
    flora_stats_.ring_parts[r] += parts[r];
    flora_stats_.ring_trees_max[r] = std::max(flora_stats_.ring_trees_max[r], trees[r]);
    flora_stats_.ring_parts_max[r] = std::max(flora_stats_.ring_parts_max[r], parts[r]);
  }
  ++flora_stats_.ring_frames;
}

// The summary's `flora.rings`: null unless the census counted a frame or a ring was placed rigid.
JsonValue GpuScene::sway_rings_summary() const {
  const FloraStats& f = flora_stats_;
  if (f.ring_frames == 0 && f.still_rings == 0) return JsonValue{};
  JsonValue out = JsonValue::object();
  out.set("frames", JsonValue(f.ring_frames));
  out.set("still_rings", JsonValue(static_cast<u64>(f.still_rings)));
  out.set("stilled", JsonValue(f.ring_stilled));
  JsonValue ranks = JsonValue::array();
  const f64 frames = f.ring_frames > 0 ? static_cast<f64>(f.ring_frames) : 1.0;
  for (u32 r = 0; r < FloraStats::k_ring_ranks; ++r) {
    JsonValue rank = JsonValue::object();
    rank.set("rank", JsonValue(static_cast<u64>(r)));
    const f64 trees = static_cast<f64>(f.ring_trees[r]) / frames;
    const f64 parts = static_cast<f64>(f.ring_parts[r]) / frames;
    rank.set("trees_mean", JsonValue(trees));
    rank.set("trees_max", JsonValue(static_cast<u64>(f.ring_trees_max[r])));
    rank.set("parts_mean", JsonValue(parts));
    rank.set("parts_max", JsonValue(static_cast<u64>(f.ring_parts_max[r])));
    // The instances a split adds over the trees themselves, at the mean: one rigid piece a part,
    // and two.
    rank.set("added_one_mean", JsonValue(parts - trees));
    rank.set("added_two_mean", JsonValue(2.0 * parts - trees));
    ranks.push_back(std::move(rank));
  }
  out.set("ranks", std::move(ranks));
  return out;
}

}  // namespace engine::renderer
