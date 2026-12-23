#include <systems/renderer/static_shapes.h>

namespace engine::renderer {

void StaticShapes::reset(u32 entries, u32 channels) {
  channels_ = channels;
  weights_.assign(entries * channels, 0.0f);
  counts_.assign(entries, 0u);
  owed_.assign(entries, k_every_place);
  marks_.assign(entries, u8{1});
  taken_.assign(entries, u8{0});
  priced_.assign(entries, u8{0});
  for (u32& owing : owing_)
    owing = entries;
  marked_ = entries > 0;
  open_ = repriced_ = false;
}

void StaticShapes::clear() noexcept {
  weights_.clear();
  counts_.clear();
  owed_.clear();
  marks_.clear();
  taken_.clear();
  priced_.clear();
  channels_ = 0;
  for (u32& owing : owing_)
    owing = 0;
  marked_ = open_ = repriced_ = false;
}

void StaticShapes::set(u32 entry, u32 count, std::span<const f32> weights) noexcept {
  if (entry >= owed_.size()) return;
  const u32 own = count < channels_ ? count : channels_;
  f32* out = weights_.data() + u64{entry} * channels_;
  for (u32 c = 0; c < own; ++c)
    out[c] = c < weights.size() ? weights[c] : 0.0f;
  counts_[entry] = own;
  for (u32 p = 0; p < FramePlaces::k_places; ++p)
    if ((owed_[entry] & bit(place_at(p))) == 0) ++owing_[p];
  owed_[entry] = k_every_place;
  mark(entry);
}

std::span<const f32> StaticShapes::of(u32 entry) const noexcept {
  if (entry >= owed_.size()) return {};
  return {weights_.data() + u64{entry} * channels_, counts_[entry]};
}

u64 StaticShapes::write(FramePlace place, f32* region) noexcept {
  u32& owing = owing_[place.index()];
  if (owing == 0) return 0;
  u64 floats = 0;
  for (u32 e = 0; e < owed_.size() && owing > 0; ++e) {
    if ((owed_[e] & bit(place)) == 0) continue;
    const f32* from = weights_.data() + u64{e} * channels_;
    f32* to = region + u64{e} * 2 * channels_;
    for (u32 c = 0; c < counts_[e]; ++c)
      to[c] = from[c];
    floats += counts_[e];
    owed_[e] = static_cast<u8>(owed_[e] & static_cast<u8>(~bit(place)));
    --owing;
  }
  return floats;
}

void StaticShapes::mark(u32 entry) noexcept {
  if (entry >= marks_.size()) return;
  marks_[entry] = 1;
  marked_ = true;
}

void StaticShapes::price(u32 entry) noexcept {
  if (entry >= priced_.size()) return;
  priced_[entry] = 1;
  repriced_ = true;
}

void StaticShapes::committed() noexcept {
  open_ = false;
  if (!repriced_) return;
  for (u8& priced : priced_)
    priced = 0;
  repriced_ = false;
}

void StaticShapes::drop_marks() noexcept {
  if (marked_)
    for (u8& mark : marks_)
      mark = 0;
  marked_ = open_ = false;
}

}  // namespace engine::renderer
