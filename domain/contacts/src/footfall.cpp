#include <core/containers/vector.h>
#include <domain/contacts/footfall.h>

#include <cmath>
#include <utility>

namespace engine::contacts {

u32 marks_passed(const anim::Clip& clip, f64 from_s, f64 to_s, bool loop,
                 std::span<u32> out) noexcept {
  const u32 marks = clip.marks.size();
  if (marks == 0 || !std::isfinite(from_s) || !std::isfinite(to_s) || !(to_s > from_s)) return 0;
  const f64 duration = static_cast<f64>(clip.duration);
  if (!std::isfinite(duration)) return 0;
  const bool cycles = loop && duration > 0.0;

  f64 from = from_s;
  f64 first_cycle = 0.0;
  f64 last_cycle = 0.0;
  if (cycles) {
    if (to_s - from > duration) from = to_s - duration;
    // Past 2^53 cycles an f64 cannot count them one by one, and the loop below would not end.
    constexpr f64 k_most_cycles = 4.0e15;
    if (!(std::abs(from / duration) < k_most_cycles)) return 0;
    if (!(std::abs(to_s / duration) < k_most_cycles)) return 0;
    // One cycle more at the front than the start lies in, for a mark whose sum below rounds up
    // onto it. The comparison decides, and both ticks beside a time make it with the same sum.
    first_cycle = std::floor(from / duration) - 1.0;
    last_cycle = std::floor(to_s / duration);
  }
  u32 passed = 0;
  for (f64 cycle = first_cycle; cycle <= last_cycle; cycle += 1.0) {
    for (u32 m = 0; m < marks; ++m) {
      const f64 at = static_cast<f64>(clip.marks[m].time) + cycle * duration;
      if (at < from || at >= to_s) continue;
      if (passed < out.size()) out[passed] = m;
      ++passed;
    }
  }
  return passed;
}

bool mark_clip(const ClipFootfalls& record, const anim::Skeleton& skeleton, anim::Clip& clip,
               std::string* error) {
  const auto fail = [&](std::string message) {
    if (error != nullptr) *error = std::move(message);
    return false;
  };
  if (record.clip != clip.name)
    return fail("clip: \"" + record.clip + "\" is not this clip's name, \"" + clip.name + "\"");
  Vector<anim::ClipMark> marks;
  marks.reserve(record.marks.size());
  for (u32 i = 0; i < record.marks.size(); ++i) {
    const FootfallMark& entry = record.marks[i];
    const std::string where = "marks[" + std::to_string(i) + "]";
    if (!(entry.time_s >= 0.0f) || entry.time_s > clip.duration)
      return fail(where + ".time_s: must be inside the clip, 0 to its duration");
    if (i > 0 && entry.time_s < record.marks[i - 1].time_s)
      return fail(where + ".time_s: must not be before the mark ahead of it");
    const i32 joint = entry.joint.empty() ? anim::k_no_joint : skeleton.find(entry.joint);
    if (joint < 0)
      return fail(where + ".joint: the skeleton has no joint named \"" + entry.joint + "\"");
    anim::ClipMark mark;
    mark.time = entry.time_s;
    mark.joint = static_cast<u32>(joint);
    marks.push_back(mark);
  }
  clip.marks.clear();
  for (const anim::ClipMark& mark : marks)
    clip.add_mark(mark.joint, mark.time);
  return true;
}

}  // namespace engine::contacts
