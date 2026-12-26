#include <systems/renderer/morph_bound.h>

#include <algorithm>
#include <cmath>

namespace engine::renderer {

f32 pose_reach_of(f32 weight) noexcept {
  const f32 size = std::fabs(weight);
  if (!std::isfinite(size)) return 0.0f;
  // Past 2^21 every float is already a whole number of steps, and the product below stays finite.
  if (size >= 2097152.0f) return size;
  return std::ceil(size / k_pose_reach_step) * k_pose_reach_step;
}

f32 morph_bound(std::span<const geometry::MorphChannel> channels, std::span<const f32> statics,
                std::span<const f32> reaches, f32 slack) noexcept {
  f32 sum = 0.0f;
  bool past = false;
  for (usize c = 0; c < channels.size(); ++c) {
    const f32 weight = c < statics.size() ? statics[c] : 0.0f;
    const f32 magnitude = weight < 0.0f ? -weight : weight;
    const f32 reach = c < reaches.size() ? reaches[c] : 0.0f;
    past = past || reach > k_pose_reach_unit;
    sum += (magnitude + reach) * channels[c].max_displacement;
  }
  return sum * (past ? std::max(slack, k_pose_bound_slack) : slack);
}

void PoseReach::reset(u32 channels) {
  reach_.assign(channels, k_pose_reach_unit);
  moved_.assign(channels, u8{0});
  floor_ = k_pose_reach_unit;
}

void PoseReach::clear() noexcept {
  reach_.clear();
  moved_.clear();
  floor_ = k_pose_reach_unit;
}

bool PoseReach::update(std::span<const f32> pose, f32 floor) noexcept {
  const bool refloored = floor != floor_;
  floor_ = floor;
  bool any = false;
  for (u32 c = 0; c < reach_.size(); ++c) {
    const f32 want = std::max(floor, c < pose.size() ? pose_reach_of(pose[c]) : 0.0f);
    const bool move = refloored || want > reach_[c] || want < reach_[c] - k_pose_reach_step;
    moved_[c] = move ? u8{1} : u8{0};
    if (!move) continue;
    reach_[c] = want;
    any = true;
  }
  return any;
}

bool PoseReach::moved(u32 first, u32 count) const noexcept {
  for (u32 c = first; c < first + count && c < moved_.size(); ++c)
    if (moved_[c] != 0) return true;
  return false;
}

std::span<const f32> PoseReach::of(u32 first, u32 count) const noexcept {
  if (first >= reach_.size()) return {};
  return {reach_.data() + first, std::min(count, reach_.size() - first)};
}

}  // namespace engine::renderer
