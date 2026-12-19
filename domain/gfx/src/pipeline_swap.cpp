// A settings change's list, swapped at a frame's boundary (pipeline_swap.h; roadmap R405;
// ADR-0087 decision 9; gfx.md, "A settings change swapped at a frame's boundary").

#include <core/base/assert.h>
#include <domain/gfx/pipeline_swap.h>

namespace engine::gfx {

PipelineSwap::PipelineSwap(PipelineListKey drawn_list, const PipelineSwapConfig& config) noexcept
    : config_(config), drawn_list_(drawn_list) {
  if (config_.frames_in_flight == 0) config_.frames_in_flight = 1;
}

void PipelineSwap::clear_pending() noexcept {
  pending_ = 0;
  pending_list_ = 0;
  waited_ = 0;
}

PipelineSwapAsk PipelineSwap::ask(PipelineListKey list) noexcept {
  ENGINE_ASSERT(list != 0, "a list asked for is named");
  PipelineSwapAsk out;
  if (pending_ != 0 && list == pending_list_) {
    ++counts_.unchanged;  // already being made
    return out;
  }
  if (pending_ != 0) {
    // Superseded, not queued behind: its region goes, its table is never drawn.
    out.release = pending_region();
    out.superseded = pending_;
    ++counts_.superseded;
    clear_pending();
  } else if (list == drawn_list_) {
    ++counts_.unchanged;  // drawn already, nothing pending
    state_ = PipelineSwapState::idle;
    return out;
  }
  if (list == drawn_list_) {
    // Back to the drawn list: the pending change is gone and nothing new is made.
    state_ = PipelineSwapState::idle;
    return out;
  }
  ++counts_.asked;
  pending_ = next_table_++;
  pending_list_ = list;
  waited_ = 0;
  state_ = PipelineSwapState::pending;
  out.table = pending_;
  out.want = pending_region();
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
      out.release = pending_region();
      out.failed = pending_;
      ++counts_.failed;
      clear_pending();
      state_ = PipelineSwapState::failed;
      return out;
    case PipelineRegionState::ready:
      if (retiring_ != 0) {
        // The last swap's table is still in a frame in flight: one table retires at a time.
        ++counts_.held_by_retired;
        break;
      }
      retiring_ = drawn_;
      retire_at_ = frame + config_.frames_in_flight;
      out.release = pending_region();
      drawn_ = pending_;
      drawn_list_ = pending_list_;
      out.swapped = true;
      ++counts_.swapped;
      if (waited_ > counts_.longest_frames) counts_.longest_frames = waited_;
      clear_pending();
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
