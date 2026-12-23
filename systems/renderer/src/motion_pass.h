#pragma once

// **Sampling over time's inputs** (docs/subsystems/renderer.md, "Sampling over time: the inputs";
// ADR-0064; roadmap R154): everything a renderer with `renderer.reconstruction.inputs` on keeps
// that one without it does not — the frame's sub-pixel phase, last frame's views and eye, last
// frame's visibility buffer, the instances that moved and where they stood, the deformed-vertex
// pool as last frame's inputs wrote it, the motion buffer and the blocks its pass reads.
// `SceneRenderer` holds one behind a pointer that is null when the inputs are off, so a renderer
// without them makes no buffer, records no pass and draws the frame it always drew.
//
// A frame's order: `frame_offset` (the phase's offset, handed to `ViewSet::update`),
// `swap_visibility` (the frame draws into the buffer the frame before last drew into, and last
// frame's is kept), `prepare` (every view's block and the moved table, written into this frame
// slot's own buffers; then this frame becomes "last"), `previous` (the pool pass's block for its
// second write) and `record` (the pass's dispatches).

#include <domain/gfx/motion.h>
#include <domain/gfx/render_graph.h>
#include <systems/renderer/accumulation_off.h>
#include <systems/renderer/scene_renderer.h>

#include <span>
#include <string>

namespace engine::renderer {

// The most instances the moved table holds. An instance moved past it is not followed: its motion
// is the camera's, as a rigid instance's that never moved is, and the renderer says so once.
inline constexpr u32 k_motion_moved_capacity = 4096;

// **A buffer the frame before read is imported naming that read** (R421; renderer.md, "The frames
// in flight share the chain"). With the inputs on, the visibility buffer a frame draws into is the
// one the frame before read as last frame's (the accumulation and the reconstruction at the
// compute stage, and the frame before that one's resolve at the fragment stage, which at three
// frames in flight may not be done), and the motion buffer and its depths likewise. The graph puts
// no barrier before a first write behind an import that names no last use, and the queue orders
// nothing between two submissions, so the first write of each (the "reset" pass's fill or the
// "trace" pass for the visibility buffer, the "motion" pass for the other two) was ordered behind
// those reads only by whichever barriers of the frame happened to chain. `named` false is the
// import as it was, for a renderer without the inputs, whose frame is not changed by this.
inline gfx::RgBuffer import_kept(gfx::RenderGraph& graph, const char* name,
                                 const gfx::BufferResource& buffer, bool named) {
  if (!named) return graph.import_buffer(name, buffer);
  return graph.import_buffer(
      name, buffer, gfx::PipelineStage::ComputeShader | gfx::PipelineStage::FragmentShader,
      gfx::MemoryAccess::MemoryRead);
}

class MotionPass {
 public:
  // What a frame hands over: where its buffers are and what its pool pass read.
  struct Frame {
    u32 slot = 0;
    WorldPos eye{};  // the frame's camera, in f64: the eyes' difference is taken here
    gfx::FrameEye gpu_eye;
    u64 visibility = 0;                  // this frame's visibility buffer, its first word
    u64 vis_offset[k_max_views] = {};    // each view's first element of it
    u64 pair_entries[k_max_views] = {};  // each view's pair -> entry table, or 0
    u64 pairs = 0;
    u64 visible = 0;
    u64 instances = 0;
    u64 meshes = 0;
    u64 clusters = 0;
    u64 triangles = 0;
    u32 instance_count = 0;
    // The pool pass's inputs that change from frame to frame, as this frame's blocks carry them.
    u64 deform_table = 0;
    f32 deform_time = 0.0f;
    u64 flora = 0;
    // The scene's tables changed so that nothing of last frame's can be followed (the pairs
    // numbered again, a growth, a relayout: `GpuScene::TableUpdate::whole`): an instance's deform
    // record may then not be the one last frame's table holds at its index, and any pair may name
    // another instance. Not set by a frame whose only change was records written in place (a move),
    // after which both still hold (R194), nor since R194's second leg by one that wrote slots and
    // no more, which says which in `fresh`.
    bool tables_changed = false;
    // The instance slots written since the last frame (`GpuScene::TableUpdate::fresh`), sorted:
    // their instances are new, every other one keeps its names and its inputs. At most
    // `GpuScene::TableUpdate::k_fresh_capacity`; more is `tables_changed`.
    std::span<const GpuScene::TableUpdate::SlotRun> fresh;
  };

  bool create(const gfx::Device& device, const GpuScene& scene, const ViewSet& views,
              u32 frames_in_flight, std::string* error);
  void destroy(const gfx::Device& device) noexcept;
  // The screen-sized two (the motion buffer, the kept visibility buffer), for a target resized.
  // The history does not survive it.
  bool resize(const gfx::Device& device, const ViewSet& views, std::string* error);
  // The screen-sized buffers given back ahead of a `resize`, so that what is made between the two
  // asks the device for its memory with these gone (R495; the accumulation's resize).
  void release_screen(const gfx::Device& device) noexcept;
  // What the device would not give the last `create`, `resize`, `keep_motion` or `keep_depth` that
  // returned false (R495); empty where one failed for another reason.
  const MemoryRefusal& refusal() const noexcept { return refusal_; }
  // A camera cut, a teleport, a load: the next frame has no last frame (its motion is zero but
  // for the offset's) and the phase starts again.
  void reset() noexcept;

  void frame_offset(f32& x, f32& y) const noexcept;
  void swap_visibility(gfx::BufferResource& current) noexcept;
  // Before the scene writes `indices`' new placements: each one's transform as it stands, for the
  // instances not yet in the table. False once, when the table is full.
  bool note_moves(const GpuScene& scene, std::span<const u32> indices);
  // `places` is the renderer's (frame_places.h): the place this recording's tables were written
  // in, and whether last frame's may be read.
  void prepare(const Frame& frame, const ViewSet& views, const GpuScene& scene,
               const FramePlaces& places);
  // The pool pass's block for its second write: `current` with last frame's inputs and the second
  // pool. With no last frame to read (the first frame, as many frames in flight as places, a table
  // change, a recording before this one that was never submitted) the inputs are this frame's, and
  // a deformed vertex's motion is its instance's and the camera's.
  gfx::DeformParams previous(const gfx::DeformParams& current) const noexcept;
  // Whether the last prepared recording's second write is given last frame's deform table.
  bool reads_last_inputs() const noexcept { return prev_inputs_; }
  void record(gfx::CommandList cb, const gfx::ComputePipeline& pipeline, gfx::GpuTimer& timer,
              u32 slot) const;

  bool has_pool() const noexcept { return prev_pool_.buffer.valid(); }
  const gfx::BufferResource& output() const noexcept { return output_; }
  const gfx::BufferResource& prev_pool() const noexcept { return prev_pool_; }
  const gfx::BufferResource& prev_visibility() const noexcept { return prev_vis_; }
  u32 moved_count() const noexcept { return static_cast<u32>(moved_.size()); }
  // The moved table `slot`'s frame was prepared with (sorted by instance; 0 when it is empty): a
  // reader asks it whether an instance is one that has ever been moved.
  u64 moved_address(u32 slot) const noexcept {
    return moved_.empty() ? 0 : moved_buffers_[slot].address;
  }
  // Whether the last prepared frame had a last frame to measure from.
  bool had_history() const noexcept { return had_history_; }
  // **What a reader of the inputs asks** (accumulation_pass.h): the frames prepared since the pass
  // was made, which no reset turns back, so a reader knows whether the frame it last saw is the
  // one this frame was measured from; each view's region of the motion buffer and of last frame's
  // visibility buffer, as the last prepared frame's blocks name them; and whether the scene's
  // tables changed under that frame, when a pair of last frame's may name another instance.
  u64 serial() const noexcept { return serial_; }
  u64 motion_address(u32 view) const noexcept {
    return output_.address + view_offset_[view] * sizeof(u32);
  }
  u64 prev_visibility_address(u32 view) const noexcept {
    return prev_vis_.address + view_offset_[view] * sizeof(u64);
  }
  bool tables_changed() const noexcept { return tables_changed_; }
  // The slots the last prepared frame's tables wrote since the frame before (R194 leg 2), as the
  // shaders read them: `uint2 {begin, end}` runs at `fresh_address(slot)`, `fresh_count()` of them.
  u32 fresh_count() const noexcept { return fresh_count_; }
  u64 fresh_address(u32 slot) const noexcept {
    return fresh_count_ > 0 ? fresh_buffers_[slot].address : 0;
  }
  // **Last frame's motion buffer, kept for a reader that asks** (the accumulation: whether the
  // surface a history tap showed was moving as this pixel's is). A second buffer of the motion
  // buffer's size, swapped with it each frame; without the ask there is one, as there always was.
  bool keep_motion(const gfx::Device& device, const ViewSet& views, std::string* error);
  const gfx::BufferResource& prev_motion() const noexcept { return prev_output_; }
  u64 prev_motion_address(u32 view) const noexcept {
    return prev_output_.address + view_offset_[view] * sizeof(u32);
  }
  // **The depth each pixel's point had a frame ago, for a reader that asks** (R194; the
  // accumulation's test of a history against what last frame drew where the vector points): an f32
  // a source pixel beside the motion buffer (`gfx::MotionParams::prev_depth`), written by the same
  // pass. Without the ask nothing is made and nothing written.
  bool keep_depth(const gfx::Device& device, const ViewSet& views, std::string* error);
  const gfx::BufferResource& depth() const noexcept { return depth_; }
  u64 depth_address(u32 view) const noexcept {
    return depth_.address + view_offset_[view] * sizeof(f32);
  }
  // The offsets a cycle holds: `k_sample_phases` unless a reader of the inputs asks for another
  // count (the accumulation's `renderer.reconstruction.phases`).
  void set_phases(u32 phases) noexcept { phases_ = phases > 0 ? phases : 1; }
  u32 phases() const noexcept { return phases_; }
  // The frames prepared since the last reset, as a frame being filled reads it (before `prepare`):
  // 0 is the frame with no frame before it (R455, sun_disc.h). Read after `prepare` it counts the
  // frame prepared too (R456: the history's length).
  u64 frames_since_reset() const noexcept { return phase_; }
  // **The cross-fade's turn for the frame being drawn** (R158 leg 3; `gfx::CullParams::fade_turn`):
  // phase k of n turns the hash's ring of 65535 by k * 65535 / n, so a cycle's thresholds are
  // evenly spaced; 0 unless a reader asked (`renderer.reconstruction.fade_turn` under the
  // accumulation). Read where `frame_offset` is, before `prepare` moves the phase on.
  void set_fade_turn(bool on) noexcept { fade_turn_ = on; }
  // **The offsets drawn in the order `paired_phase` gives** (R162, view_set.h): the same cycle of
  // offsets, ordered so that the even frames' and the odd frames' are each spread over the pixel.
  // Asked by the sun's alternating rays, whose pixels trace every other frame.
  void set_paired_offsets(bool on) noexcept { paired_offsets_ = on; }
  // The frames prepared since the history began, less one: 0 for the first (a reader after
  // `prepare`).
  u64 drawn_count() const noexcept { return phase_ > 0 ? phase_ - 1 : 0; }
  // The phase the last prepared frame was drawn at (a reader after `prepare`: a frame pass).
  u32 drawn_phase() const noexcept {
    return phase_ > 0 ? static_cast<u32>((phase_ - 1) % phases_) : 0u;
  }
  u32 fade_turn() const noexcept {
    if (!fade_turn_) return 0;
    return static_cast<u32>((phase_ % phases_) * 65535u / phases_);
  }
  // What the inputs keep on the device: the motion buffer, the kept visibility buffer, the second
  // pool, the blocks and the moved tables.
  u64 device_bytes() const noexcept;

 private:
  struct Last {
    bool valid = false;
    FramePlace place;  // the place its tables and poses were written in
    WorldPos eye{};
    gfx::FrameEye gpu_eye;
    Mat4 view_proj[k_max_views];  // un-offset
    u64 deform_table = 0;
    f32 deform_time = 0.0f;
    u64 flora = 0;
  };

  gfx::BufferResource output_;       // u32 a source pixel, the views back to back
  gfx::BufferResource prev_vis_;     // last frame's visibility buffer
  gfx::BufferResource prev_output_;  // last frame's motion buffer, only under `keep_motion`
  bool keep_motion_ = false;
  gfx::BufferResource
      depth_;  // f32 a source pixel: the point's last depth, only under `keep_depth`
  bool keep_depth_ = false;
  MemoryRefusal refusal_;  // `refusal`
  gfx::BufferResource prev_pool_;
  Vector<gfx::BufferResource> params_;         // per frame slot: MotionParams a view, host-visible
  Vector<gfx::BufferResource> moved_buffers_;  // per frame slot: the moved table, host-visible
  Vector<gfx::BufferResource> fresh_buffers_;  // per frame slot: the fresh runs, host-visible
  u32 fresh_count_ = 0;
  Vector<gfx::MovedInstance> moved_;  // sorted by instance: last frame's transforms
  Last last_;
  // What `previous` hands the pool pass this frame.
  u64 prev_deform_table_ = 0;
  f32 prev_deform_time_ = 0.0f;
  u64 prev_flora_ = 0;
  bool prev_inputs_ = false;  // last frame's table and part poses may be read (frame_places.h)
  u32 view_count_ = 0;
  u32 view_width_[k_max_views] = {};
  u32 view_height_[k_max_views] = {};
  u64 view_offset_[k_max_views] = {};
  u64 phase_ = 0;
  u64 serial_ = 0;
  u32 phases_ = k_sample_phases;
  bool tables_changed_ = false;
  bool fade_turn_ = false;
  bool paired_offsets_ = false;
  bool had_history_ = false;
  bool full_warned_ = false;
};

}  // namespace engine::renderer
