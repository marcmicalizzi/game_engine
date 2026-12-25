// **A scene's morph weights after the load** (renderer.md, "Morphed instances"): the static shapes
// kept on the CPU and told to a frame place when its turn comes (static_shapes.h; R425), the pose
// weights beside them, the cull's padding priced from them, and the shape caches' rebuilds. The
// buffers and the caches' blocks are made in gpu_scene.cpp's `create_morph`; a file of its own so
// that the hub does not grow for what follows the load.

#include "renderer_log.h"

#include <core/hash/hash.h>
#include <domain/geometry/cluster.h>
#include <domain/gfx/cluster_cull.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/morph_bound.h>
#include <systems/renderer/shape_cache.h>
#include <systems/renderer/static_shapes.h>

#include <cmath>
#include <limits>
#include <span>
#include <string>

namespace engine::renderer {

namespace {

// Off: it moves which clusters a morphing instance draws (the LOD spheres take the padding too),
// and its worth is not measured (renderer.md, "The pose bound follows the weights"; R25).
tunables::Bool pose_bound{
    "renderer.deform.pose_bound", false,
    "A morphing instance's spheres are padded for the pose weights the frame plays, "
    "rounded up to eighths, not for every channel at full weight; a weight past one "
    "is padded for either way"};

// Which instances of a scene past the shape caches' budget hold one (R25). `load`, the default, is
// the instances in the scene's order, for good; `near` the ones nearest the eye, a shape shared by
// every instance that has it. Off because a cached normal is rounded to 16 bits an axis and an
// uncached one is not, so a block that changes hands may move a pixel by that, and because its
// worth is not measured.
enum class ShapeCachePolicy : u8 { Load, Near };
constexpr const char* k_shape_cache_choices[] = {"load", "near"};
tunables::Enum<ShapeCachePolicy> shape_cache_policy{
    "renderer.deform.shape_cache_policy", ShapeCachePolicy::Load, k_shape_cache_choices,
    "Who holds a static shape cache when the budget is short: load, the scene's instances in "
    "order, for good; near, the instances nearest the eye, one block a shape (read when the scene "
    "is loaded)"};
tunables::Int shape_cache_moves{
    "renderer.deform.shape_cache_moves", 16, 1, 4096,
    "Under the near policy, the static shape caches handed out in a frame at most, each one "
    "dispatch over its mesh; the instances past it wait for the next frame and are counted"};
// How much farther than an instance a block's nearest reader has to be for its place to be taken.
constexpr f32 k_shape_margin = 1.25f;

// A mesh's run of an array indexed by the scene's channel, from its first channel on.
std::span<const f32> run_from(std::span<const f32> weights, u32 first) noexcept {
  if (first >= weights.size()) return {};
  return weights.subspan(first);
}

}  // namespace

// **What a morphing instance needs from the cull pass**, exactly as a skinned one does: the
// cluster spheres and both LOD spheres are the *rest* pose's, and a vertex a channel moves is no
// longer inside them. `bounds_padding` is added to all three, so the bound here is
// `geometry::morph_bounds_padding`'s: the sum over channels of |weight| x the channel's largest
// displacement, which is the triangle inequality and nothing cleverer, because the channels of a
// face move the same region in the same direction as often as not.
//
// The static half is known; the **pose** half is priced at each channel's reach (morph_bound.h),
// which is 1, the range a glTF weights track lives in, or the frame's weight where that is past
// it (or the frame's weight alone, under `renderer.deform.pose_bound`). That is conservative in
// the honest direction: a sphere too big draws a cluster that might have been culled, a sphere too
// small drops a limb off the screen.
f32 GpuScene::morph_padding(u32 d) const noexcept {
  const gfx::DeformDesc& desc = deform_descs_[d];
  const Vector<geometry::MorphChannel>& channels = data_->lod.mesh.morph_channels;
  return morph_bound({channels.data() + desc.first_channel, desc.channel_count}, shapes_.of(d),
                     pose_reach_.of(desc.first_channel, desc.channel_count), pose_reach_.slack());
}

// The load's static shapes, the end of `create_morph`. Every place's region is written here at
// once, which is right here alone: no frame of this scene is on the card.
void GpuScene::start_static_shapes(std::span<const f32> weights) {
  shapes_.reset(load_deforms_, morph_channel_count_);
  morph_base_padding_.assign(load_deforms_, 0.0f);
  pose_reach_.reset(morph_channel_count_);
  for (u32 d = 0; d < load_deforms_; ++d) {
    const gfx::DeformDesc& desc = deform_descs_[d];
    if (desc.channel_count == 0) continue;
    shapes_.set(d, desc.channel_count, run_from(weights, desc.first_channel));
    gfx::InstanceDesc& instance = instance_table_[deform_instance_[d]];
    morph_base_padding_[d] = instance.bounds_padding;
    instance.bounds_padding += morph_padding(d);
  }
  for (u32 region = 0; region < k_joint_slots; ++region)
    (void)shapes_.write(place_at(region), morph_weight_slot(place_at(region)));
  // The first blocks in the load's order, every one that fits: there is no eye yet.
  if (shape_cache_.entries() > 0) {
    shape_cache_.open(static_cast<u32>(static_cache_bytes_ / sizeof(gfx::DeformCacheVertex)));
    for (u32 d = 0; d < shapes_.entries(); ++d)
      key_shape(d);
    (void)shape_cache_.plan(1.0f, shape_cache_.entries());
    read_shape_cache();
  }
  if (static_uncached_instances_ > 0) {
    ENGINE_LOG_WARN(log_renderer, "morphed instances past the static shape cache",
                    log::field("uncached_instances", static_uncached_instances_),
                    log::field("cached_instances", static_cached_instances_),
                    log::field("cache_bytes", static_cache_bytes_),
                    log::field("setting", "static_shape_kib"));
  }
}

// ---- the caches that follow the eye (shape_cache.h; R25) ----------------------------------------

bool GpuScene::start_shape_cache() {
  if (shape_cache_policy.get() != ShapeCachePolicy::Near) return false;
  shape_cache_.reset(deform_descs_.size());
  return true;
}

// An entry's shape by what makes it: its mesh and its static weights. Two entries whose keys agree
// read one block, so the hash is the whole 64 bits.
void GpuScene::key_shape(u32 d) noexcept {
  if (shape_cache_.entries() == 0) return;
  const std::span<const f32> weights = shapes_.of(d);
  const u64 mesh = hash_combine(k_hash_seed, u64{instance_table_[deform_instance_[d]].mesh});
  shape_cache_.want(d, hash_bytes(weights.data(), weights.size_bytes(), mesh));
}

// The plan's answer into the records: a frame of a morphed scene copies them into its own table,
// so the change is the recording's and no table on the card is touched.
void GpuScene::read_shape_cache() noexcept {
  for (u32 d = 0; d < shapes_.entries(); ++d) {
    gfx::DeformDesc& desc = deform_descs_[d];
    if ((desc.stages & gfx::k_deform_stage_static) == 0) continue;
    const u32 offset = shape_cache_.offset(d);
    desc.cache = offset == ShapeCache::k_none
                     ? 0
                     : static_cache.address + u64{offset} * sizeof(gfx::DeformCacheVertex);
  }
  const ShapeCache::Counts counts = shape_cache_.counts();
  static_cached_instances_ = counts.cached;
  static_uncached_instances_ = counts.uncached;
}

// A recording's blocks, before its deform table is copied and its rebuilds are taken. An entry is
// ranked by its origin's distance from the eye over its scale, which is how large it is drawn;
// another policy is another number here.
void GpuScene::shape_cache_frame(const WorldEye& eye) {
  if (shape_cache_.entries() == 0) return;
  if (!shape_cache_.settled()) {
    const std::span<f32> distances = shape_cache_.distances();
    for (u32 d = 0; d < distances.size(); ++d) {
      const gfx::InstanceDesc& instance = instance_table_[deform_instance_[d]];
      const f32 scale = instance.scale_max > 0.0f ? instance.scale_max : 1.0f;
      const f32 away = length(relative(gfx::instance_cell(instance), eye)) / scale;
      distances[d] = std::isfinite(away) ? away : std::numeric_limits<f32>::max();
    }
    if (shape_cache_.plan(k_shape_margin, static_cast<u32>(shape_cache_moves.get())))
      read_shape_cache();
  }
  // The table keeps what is to be rebuilt, a block and not an entry at a time.
  shapes_.drop_marks();
  shape_cache_.owed([this](u32 d) { shapes_.mark(d); });
}

// The recording was accepted, or refused: what it rebuilt and the records it carried are on the
// card, or they are the next one's again (`morph_padding_frame` writes the records).
void GpuScene::morph_submitted(bool accepted) {
  if (!accepted) {
    shapes_.refused();
    return;
  }
  shapes_.committed();
  if (shape_cache_.entries() > 0) shape_cache_.committed();
}

void GpuScene::price_morph_padding(u32 d) {
  const u32 instance = deform_instance_[d];
  instance_table_[instance].bounds_padding = morph_base_padding_[d] + morph_padding(d);
  mark_instance_written(instance);
}

// The frame's pose weights into the reaches, and the instances of a channel whose reach moved
// priced again. Called before the frame's record upload is made, so the frame that plays the
// weights culls by the padding they need.
//
// First, after a refused recording, every morphed instance's record: that recording emptied the
// list `prepare_records` reads, or in a streamed world the runs of the one table set it flipped to
// (`prepare_tables`), which may have owed a padding since before the last accepted frame (R425; the
// other records it lost are R452's).
void GpuScene::morph_padding_frame(std::span<const f32> pose) {
  if (morph_channel_count_ == 0) return;
  if (shapes_.resend()) {
    for (u32 d = 0; d < shapes_.entries(); ++d)
      if (deform_descs_[d].channel_count != 0) mark_instance_written(deform_instance_[d]);
  }
  if (!pose_reach_.update(pose, pose_bound.get() ? 0.0f : k_pose_reach_unit)) return;
  for (u32 d = 0; d < shapes_.entries(); ++d) {
    const gfx::DeformDesc& desc = deform_descs_[d];
    if (pose_reach_.moved(desc.first_channel, desc.channel_count)) price_morph_padding(d);
  }
}

void GpuScene::set_static_weights(std::span<const f32> weights) {
  if (morph_channel_count_ == 0 || morph_weights.mapped == nullptr) return;
  for (u32 d = 0; d < shapes_.entries(); ++d) {
    const gfx::DeformDesc& desc = deform_descs_[d];
    if (desc.channel_count == 0) continue;
    shapes_.set(d, desc.channel_count, run_from(weights, desc.first_channel));
    key_shape(d);
    price_morph_padding(d);
  }
}

u32 GpuScene::instance_morph_channels(u32 instance) const noexcept {
  if (morph_channel_count_ == 0 || instance >= instance_table_.size()) return 0;
  const u32 d = instance_table_[instance].deform;
  // The weights' regions hold the load's entries (`morph_weight_floats`); a tail's have none.
  return d < deform_descs_.size() && d < load_deforms_ && deform_instance_[d] == instance
             ? deform_descs_[d].channel_count
             : 0u;
}

bool GpuScene::set_instance_static_weights(u32 instance, std::span<const f32> weights,
                                           std::string* error) {
  const u32 channels = instance_morph_channels(instance);
  if (channels == 0 || morph_weights.mapped == nullptr) {
    if (error != nullptr)
      *error = "instance " + std::to_string(instance) + " has no morph channels";
    return false;
  }
  if (weights.size() > channels) {
    if (error != nullptr) {
      *error = std::to_string(weights.size()) + " weights for instance " +
               std::to_string(instance) + "'s " + std::to_string(channels) + " morph channels";
    }
    return false;
  }
  // Only this entry's shape; every other instance keeps its. No region of the buffer is touched
  // here: frames on the card may be reading them (static_shapes.h).
  const u32 d = instance_table_[instance].deform;
  shapes_.set(d, channels, weights);
  key_shape(d);
  price_morph_padding(d);
  return true;
}

u64 GpuScene::write_morph_weights(FramePlace place, std::span<const f32> pose) noexcept {
  f32* region = morph_weight_slot(place);
  u64 floats = shapes_.write(place, region);
  // The load's entries carry weights; a streamed world's trees past them carry none (renderer.md,
  // "Streamed trees sway").
  for (u32 d = 0; d < load_deforms_; ++d) {
    f32* half = region + u64{d} * 2 * morph_channel_count_ + morph_channel_count_;
    const gfx::DeformDesc& desc = deform_descs_[d];
    for (u32 c = 0; c < desc.channel_count; ++c) {
      const u32 at = desc.first_channel + c;
      half[c] = at < pose.size() ? pose[at] : 0.0f;
    }
    floats += desc.channel_count;
  }
  return floats;
}

u32 GpuScene::take_static_cache_rebuilds() noexcept {
  return shapes_.take([this](u32 d) {
    // The stage as well: a live water grid's `cache` is its host's copy, not a shape's (W192).
    return d < deform_descs_.size() && deform_descs_[d].cache != 0 &&
           (deform_descs_[d].stages & gfx::k_deform_stage_static) != 0;
  });
}

}  // namespace engine::renderer
