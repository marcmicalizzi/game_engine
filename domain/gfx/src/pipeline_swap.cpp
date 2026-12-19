// A settings change's list, swapped at a frame's boundary (pipeline_swap.h; roadmap R405;
// ADR-0087 decision 9; gfx.md, "A settings change swapped at a frame's boundary").

#include <core/base/assert.h>
#include <domain/gfx/pipeline_swap.h>

namespace engine::gfx {

PipelineSwap::PipelineSwap(PipelineListKey drawn_list, const PipelineSwapConfig& config) noexcept
    : config_(config), drawn_(drawn_list) {
  if (config_.frames_in_flight == 0) config_.frames_in_flight = 1;
}

PipelineSwapAsk PipelineSwap::ask(PipelineListKey list) noexcept {
  ENGINE_ASSERT(list != 0, "a list asked for is named");
  PipelineSwapAsk out;
  if (list == pending_) {
    ++counts_.unchanged;  // already being made
    return out;
  }
  if (pending_ != 0) {
    // Superseded, not queued behind: its region goes, and it is never drawn.
    out.release = pending_region_;
    ++counts_.superseded;
    pending_ = 0;
    pending_region_ = 0;
    waited_ = 0;
  } else if (list == drawn_) {
    ++counts_.unchanged;  // drawn already, nothing pending
    state_ = PipelineSwapState::idle;
    return out;
  }
  if (list == drawn_) {
    // Back to the drawn list: the pending change is gone and nothing new is made.
    state_ = PipelineSwapState::idle;
    return out;
  }
  ++counts_.asked;
  pending_ = list;
  pending_region_ = next_region_++;
  waited_ = 0;
  state_ = PipelineSwapState::pending;
  out.want = pending_region_;
  return out;
}

PipelineSwapStep PipelineSwap::boundary(u64 frame, PipelineRegionState pending_state) noexcept {
  PipelineSwapStep out;
  if (retiring_ != 0 && frame >= retire_at_) {
    out.retire = retiring_;
    retiring_ = 0;
    ++counts_.retired;
  }
  if (pending_ == 0) return out;
  switch (pending_state) {
    case PipelineRegionState::failed:
      out.release = pending_region_;
      out.failed = pending_;
      ++counts_.failed;
      pending_ = 0;
      pending_region_ = 0;
      waited_ = 0;
      state_ = PipelineSwapState::failed;
      return out;
    case PipelineRegionState::ready:
      if (retiring_ != 0) {
        // The last swap's list is still in a frame in flight: one list retires at a time.
        ++counts_.held_by_retired;
        break;
      }
      retiring_ = drawn_;
      retire_at_ = frame + config_.frames_in_flight;
      drawn_ = pending_;
      out.swapped = true;
      out.release = pending_region_;
      ++counts_.swapped;
      if (waited_ > counts_.longest_frames) counts_.longest_frames = waited_;
      pending_ = 0;
      pending_region_ = 0;
      waited_ = 0;
      state_ = PipelineSwapState::idle;
      return out;
    case PipelineRegionState::unknown:
    case PipelineRegionState::scheduled:
    case PipelineRegionState::waiting: break;
  }
  ++waited_;
  ++counts_.frames_waited;
  return out;
}

const char* pipeline_swap_state_name(PipelineSwapState state) noexcept {
  switch (state) {
    case PipelineSwapState::idle: return "idle";
    case PipelineSwapState::pending: return "pending";
    case PipelineSwapState::failed: return "failed";
  }
  return "?";
}

}  // namespace engine::gfx
