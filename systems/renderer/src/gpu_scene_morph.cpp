// **A scene's morph weights after the load** (renderer.md, "Morphed instances"): the static shapes
// kept on the CPU and told to a frame place when its turn comes (static_shapes.h; R425), the pose
// weights beside them, the cull's padding priced from them, and the shape caches' rebuilds. The
// buffers and the caches' blocks are made in gpu_scene.cpp's `create_morph`; a file of its own so
// that the hub does not grow for what follows the load.

#include <domain/geometry/cluster.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/morph_bound.h>
#include <systems/renderer/static_shapes.h>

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
}

void GpuScene::price_morph_padding(u32 d) {
  const u32 instance = deform_instance_[d];
  instance_table_[instance].bounds_padding = morph_base_padding_[d] + morph_padding(d);
  mark_instance_written(instance);
}

// The frame's pose weights into the reaches, and the instances of a channel whose reach moved
// priced again. Called before the frame's record upload is made, so the frame that plays the
// weights culls by the padding they need.
void GpuScene::morph_padding_frame(std::span<const f32> pose) {
  if (morph_channel_count_ == 0) return;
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
