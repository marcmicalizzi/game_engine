#pragma once

// **The edge filter as a frame pass of the renderer's own** (roadmap R478; docs/subsystems/
// renderer.md, "The edge filter"; docs/experiments/one-frame-edge-filter.md, which designs it).
// Where `renderer.edge_filter` is on it is registered beside the white balance, and like a declared
// white it draws nothing and adds no pass to the graph: it writes the views' `EdgeView`s
// (edge_filter.h) into the frame slot's host-visible block and names the block to the encode
// (`FramePassReport::edges_address`), whose second module (shaders/frame_encode_edges.slang) reads
// the visibility buffer through it and mixes an edge's two sides before the transfer.
//
// **Off is nothing**: no pass registered, no block, no module loaded, and the encode, where another
// pass brings it, the module it was.

#include <core/containers/vector.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <systems/renderer/edge_filter.h>
#include <systems/renderer/frame_pass.h>

#include <string>

namespace engine::renderer {

// A view as the filter reads it: its words and its pixels' tangents. `visibility` 0, which leaves
// the view unfiltered, for a Panini view, whose pixels are resampled from a wider source so that a
// pixel's neighbours are not the words', and for a matrix that makes no picture plane.
EdgeView edge_view_of(const FramePassView& view) noexcept;

class EdgeFilterPass {
 public:
  bool create(const gfx::Device& device, u32 frames_in_flight, std::string* error);
  // The device is idle (every caller waits first).
  void destroy() noexcept;

  // The frame pass: `user` is the pass.
  static bool record_thunk(const FramePassContext& context, void* user, std::string* error);

  u64 device_bytes() const noexcept;

  // Whether the frame last recorded was filtered: the pass ran in it and a view of it had words. A
  // debug view is drawn without frame passes and a Panini view is left alone, and a capture of
  // either must not say it was filtered. `begin_frame` at each frame's start, which says whether the
  // picture is one frame's: the setting is weighed at the load, and a game may switch the
  // accumulation on after it (R496), under which the pass names no block and mixes nothing.
  void begin_frame(bool one_frame) noexcept {
    filtered_ = false;
    aside_ = !one_frame;
  }
  bool filtered() const noexcept { return filtered_; }

 private:
  bool record(const FramePassContext& context, std::string* error);

  const gfx::Device* device_ = nullptr;
  // Per frame slot: `k_max_views` EdgeViews, host-visible, written while the slot is this frame's.
  Vector<gfx::BufferResource> blocks_;
  bool filtered_ = false;
  bool aside_ = false;  // the frame being recorded is blended with others
};

}  // namespace engine::renderer
