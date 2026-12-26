#include <domain/anim/clip.h>

#include <algorithm>
#include <cmath>

namespace engine::anim {

namespace {

bool fail(std::string* error, std::string message) {
  if (error != nullptr) *error = std::move(message);
  return false;
}

// The key at or before `time`, and how far between it and the next one `time` sits. A time
// before the first key or after the last one clamps to that key with a fraction of 0, so a clip
// holds its ends rather than extrapolating — every DCC tool does the same, and extrapolating a
// quaternion past its last key is how a blend flies apart at a clip boundary.
//
// **A binary search, not a walk from the front** (A48, 2026-11-16). The walk was written for a
// track of a handful of keys, but an exporter bakes every channel at 30 keys a second, so an
// eight-second clip's track is 241 keys and the walk was up to 240 compares a track a sample, for
// every actor at its nearest tier, every tick: 16.6 us a sample of a 37-joint rig's 111 tracks
// against 3.4 us at four keys (`anim.clip.sample.keys`, docs/subsystems/anim.md). The search finds
// the same key — the last of `times[0 .. count-2]` at or before `time`, past any run of equal
// times as the walk went — so the fraction and the pose are the same to the bit (anim_tests.cpp
// holds it against the walk). Short tracks keep the walk, which is cheaper than a search's
// unpredictable branches below about eight keys.
struct KeyPair {
  u32 key = 0;
  f32 fraction = 0.0f;
};

inline constexpr u32 k_walk_keys = 8;

KeyPair locate(std::span<const f32> times, f32 time) noexcept {
  KeyPair out;
  const u32 count = static_cast<u32>(times.size());
  if (count <= 1 || time <= times[0]) return out;
  if (time >= times[count - 1]) {
    out.key = count - 1;
    return out;
  }
  u32 key = 0;
  if (count <= k_walk_keys) {
    while (key + 2 < count && times[key + 1] <= time)
      ++key;
  } else {
    // The first of times[1 .. count-2] after `time`; the key is the one before it.
    const f32* first = times.data() + 1;
    key = static_cast<u32>(std::upper_bound(first, first + (count - 2), time) - first);
  }
  const f32 span = times[key + 1] - times[key];
  out.key = key;
  out.fraction = span > 0.0f ? (time - times[key]) / span : 0.0f;
  return out;
}

Vec3 vec3_at(const f32* values) noexcept { return Vec3{values[0], values[1], values[2]}; }
Quat quat_at(const f32* values) noexcept {
  return Quat{values[0], values[1], values[2], values[3]};
}

// The cubic Hermite basis glTF's CUBICSPLINE is defined by, with the tangents scaled by the key
// interval, which is what the specification's pseudo-code does and what makes a resampled clip
// look the same as the authored one.
f32 hermite(f32 p0, f32 m0, f32 p1, f32 m1, f32 t, f32 span) noexcept {
  const f32 t2 = t * t;
  const f32 t3 = t2 * t;
  return (2.0f * t3 - 3.0f * t2 + 1.0f) * p0 + (t3 - 2.0f * t2 + t) * span * m0 +
         (-2.0f * t3 + 3.0f * t2) * p1 + (t3 - t2) * span * m1;
}

// Whether a track's times can be sampled: every one finite, none before the last. An infinite last
// key would be the clip's duration, and no playhead wraps or clamps to that.
bool times_in_order(std::span<const f32> key_times) noexcept {
  for (usize i = 0; i < key_times.size(); ++i) {
    if (!std::isfinite(key_times[i])) return false;
    if (i > 0 && key_times[i] < key_times[i - 1]) return false;
  }
  return true;
}

}  // namespace

bool Clip::add_track(u32 joint, u8 channel, u8 interpolation, u8 components,
                     std::span<const f32> key_times, std::span<const f32> key_values) {
  if (key_times.empty()) return false;
  if (components != 3 && components != 4) return false;
  const usize per_key = interpolation == k_interp_cubic ? usize{3} : usize{1};
  if (key_values.size() != key_times.size() * per_key * components) return false;
  if (!times_in_order(key_times)) return false;

  Track track;
  track.joint = joint;
  track.channel = channel;
  track.interpolation = interpolation;
  track.components = components;
  track.first_key = times.size();
  track.key_count = static_cast<u32>(key_times.size());
  track.first_value = values.size();
  times.append(key_times);
  values.append(key_values);
  tracks.push_back(track);
  const f32 last = key_times[key_times.size() - 1];
  if (last > duration) duration = last;
  if (joint >= joint_count) joint_count = joint + 1;
  return true;
}

bool Clip::add_mark(u32 joint, f32 time) {
  if (!std::isfinite(time) || time < 0.0f) return false;
  if (!marks.empty() && time < marks[marks.size() - 1].time) return false;
  ClipMark mark;
  mark.time = time;
  mark.joint = joint;
  marks.push_back(mark);
  if (joint >= joint_count) joint_count = joint + 1;
  return true;
}

bool Clip::add_weight_track(u32 first_channel, u32 channel_count, u8 interpolation,
                            std::span<const f32> key_times, std::span<const f32> key_values) {
  if (key_times.empty() || channel_count == 0) return false;
  const usize per_key = interpolation == k_interp_cubic ? usize{3} : usize{1};
  if (key_values.size() != key_times.size() * per_key * channel_count) return false;
  if (!times_in_order(key_times)) return false;

  WeightTrack track;
  track.first_channel = first_channel;
  track.channel_count = channel_count;
  track.interpolation = interpolation;
  track.first_key = times.size();
  track.key_count = static_cast<u32>(key_times.size());
  track.first_value = values.size();
  times.append(key_times);
  values.append(key_values);
  weight_tracks.push_back(track);
  const f32 last = key_times[key_times.size() - 1];
  if (last > duration) duration = last;
  if (first_channel + channel_count > morph_count) morph_count = first_channel + channel_count;
  return true;
}

// The clip's own time, wrapped or clamped. Both samplers need it and it is the one place the
// loop rule lives.
f32 Clip::clip_time(f32 time, bool loop) const noexcept {
  if (loop && duration > 0.0f) {
    f32 at = std::fmod(time, duration);
    if (at < 0.0f) at += duration;
    return at;
  }
  return time < 0.0f ? 0.0f : (time > duration ? duration : time);
}

void Clip::sample_weights(f32 time, std::span<f32> weights, bool loop) const {
  if (weights.empty() || weight_tracks.empty()) return;
  const f32 at = clip_time(time, loop);
  for (const WeightTrack& track : weight_tracks) {
    if (track.key_count == 0 || track.first_channel >= weights.size()) continue;
    const std::span<const f32> key_times(times.data() + track.first_key, track.key_count);
    const KeyPair pair = locate(key_times, at);
    const u32 width = track.channel_count;
    const u32 per_key = track.interpolation == k_interp_cubic ? 3u : 1u;
    const f32* run = values.data() + track.first_value;
    const f32* current = run + static_cast<usize>(pair.key) * per_key * width;
    const f32* value = track.interpolation == k_interp_cubic ? current + width : current;
    const u32 count = static_cast<u32>(weights.size() - track.first_channel < width
                                           ? weights.size() - track.first_channel
                                           : width);

    if (track.interpolation == k_interp_step || pair.fraction <= 0.0f ||
        pair.key + 1 >= track.key_count) {
      for (u32 c = 0; c < count; ++c)
        weights[track.first_channel + c] = value[c];
      continue;
    }
    const f32* next = run + static_cast<usize>(pair.key + 1) * per_key * width;
    const f32* next_value = track.interpolation == k_interp_cubic ? next + width : next;
    if (track.interpolation == k_interp_cubic) {
      const f32 span = key_times[pair.key + 1] - key_times[pair.key];
      const f32* out_tangent = value + width;
      const f32* in_tangent = next;
      for (u32 c = 0; c < count; ++c) {
        weights[track.first_channel + c] =
            hermite(value[c], out_tangent[c], next_value[c], in_tangent[c], pair.fraction, span);
      }
      continue;
    }
    for (u32 c = 0; c < count; ++c)
      weights[track.first_channel + c] = value[c] + (next_value[c] - value[c]) * pair.fraction;
  }
}

void Clip::sample(f32 time, PoseView out, std::span<f32> weights, bool loop) const {
  sample(time, out, loop);
  sample_weights(time, weights, loop);
}

void Clip::sample(GameTime time, PoseView out, std::span<f32> weights, bool loop) const {
  sample(static_cast<f32>(static_cast<f64>(time.us) * 1.0e-6), out, weights, loop);
}

void Clip::sample(f32 time, PoseView out, bool loop) const {
  if (out.joint_count() == 0 || !out.consistent()) return;
  const f32 at = clip_time(time, loop);

  const u32 joints = out.joint_count();
  for (const Track& track : tracks) {
    if (track.joint >= joints || track.key_count == 0) continue;
    const std::span<const f32> key_times(times.data() + track.first_key, track.key_count);
    const KeyPair pair = locate(key_times, at);
    const u32 components = track.components;
    const u32 per_key = track.interpolation == k_interp_cubic ? 3u : 1u;
    const f32* run = values.data() + track.first_value;
    const f32* current = run + static_cast<usize>(pair.key) * per_key * components;
    // A CUBICSPLINE key is in-tangent, value, out-tangent; the others are just the value.
    const f32* value = track.interpolation == k_interp_cubic ? current + components : current;

    if (track.interpolation == k_interp_step || pair.fraction <= 0.0f ||
        pair.key + 1 >= track.key_count) {
      if (track.channel == k_channel_rotation) {
        out.rotation[track.joint] = normalize(quat_at(value));
      } else if (track.channel == k_channel_scale) {
        out.scale[track.joint] = vec3_at(value);
      } else {
        out.translation[track.joint] = vec3_at(value);
      }
      continue;
    }

    const f32* next = run + static_cast<usize>(pair.key + 1) * per_key * components;
    const f32* next_value = track.interpolation == k_interp_cubic ? next + components : next;
    if (track.interpolation == k_interp_cubic) {
      const f32 span = key_times[pair.key + 1] - key_times[pair.key];
      const f32* out_tangent = value + components;  // this key's out-tangent
      const f32* in_tangent = next;                 // the next key's in-tangent
      f32 result[4] = {0.0f, 0.0f, 0.0f, 0.0f};
      for (u32 c = 0; c < components; ++c) {
        result[c] =
            hermite(value[c], out_tangent[c], next_value[c], in_tangent[c], pair.fraction, span);
      }
      if (track.channel == k_channel_rotation) {
        out.rotation[track.joint] = normalize(quat_at(result));
      } else if (track.channel == k_channel_scale) {
        out.scale[track.joint] = vec3_at(result);
      } else {
        out.translation[track.joint] = vec3_at(result);
      }
      continue;
    }

    if (track.channel == k_channel_rotation) {
      // slerp on the short arc, not a component lerp: the two keys of a quarter turn are 45
      // degrees apart in the middle either way, but a lerp gets there at the wrong speed.
      out.rotation[track.joint] =
          slerp(normalize(quat_at(value)), normalize(quat_at(next_value)), pair.fraction);
    } else if (track.channel == k_channel_scale) {
      const Vec3 a = vec3_at(value);
      out.scale[track.joint] = a + (vec3_at(next_value) - a) * pair.fraction;
    } else {
      const Vec3 a = vec3_at(value);
      out.translation[track.joint] = a + (vec3_at(next_value) - a) * pair.fraction;
    }
  }
}

void Clip::sample(GameTime time, PoseView out, bool loop) const {
  sample(static_cast<f32>(static_cast<f64>(time.us) * 1.0e-6), out, loop);
}

bool Clip::validate(std::string* error) const {
  if (!std::isfinite(duration)) return fail(error, "clip: its duration is not finite");
  for (u32 t = 0; t < tracks.size(); ++t) {
    const Track& track = tracks[t];
    const std::string where = "clip track " + std::to_string(t);
    if (track.components != 3 && track.components != 4)
      return fail(error, where + " has " + std::to_string(track.components) + " components");
    if (track.channel == k_channel_rotation && track.components != 4)
      return fail(error, where + " drives a rotation with " + std::to_string(track.components) +
                             " components");
    if (track.key_count == 0) return fail(error, where + " has no keys");
    if (u64{track.first_key} + track.key_count > times.size())
      return fail(error, where + "'s keyframe times run past the end of the clip");
    const u32 per_key = track.interpolation == k_interp_cubic ? 3u : 1u;
    const u64 value_count = u64{track.key_count} * per_key * track.components;
    if (u64{track.first_value} + value_count > values.size())
      return fail(error, where + "'s values run past the end of the clip");
    if (track.joint >= joint_count)
      return fail(error, where + " names joint " + std::to_string(track.joint) + ", outside the " +
                             std::to_string(joint_count) + " the clip was authored against");
    for (u32 k = 1; k < track.key_count; ++k) {
      if (times[track.first_key + k] < times[track.first_key + k - 1])
        return fail(error, where + "'s keyframe times are not in order");
    }
    if (times[track.first_key + track.key_count - 1] > duration)
      return fail(error, where + " runs past the clip's duration");
  }
  for (u32 t = 0; t < weight_tracks.size(); ++t) {
    const WeightTrack& track = weight_tracks[t];
    const std::string where = "clip weight track " + std::to_string(t);
    if (track.channel_count == 0) return fail(error, where + " drives no channels");
    if (track.key_count == 0) return fail(error, where + " has no keys");
    if (u64{track.first_key} + track.key_count > times.size())
      return fail(error, where + "'s keyframe times run past the end of the clip");
    const u32 per_key = track.interpolation == k_interp_cubic ? 3u : 1u;
    const u64 value_count = u64{track.key_count} * per_key * track.channel_count;
    if (u64{track.first_value} + value_count > values.size())
      return fail(error, where + "'s values run past the end of the clip");
    if (u64{track.first_channel} + track.channel_count > morph_count)
      return fail(error, where + " names morph channels outside the " +
                             std::to_string(morph_count) + " the clip was authored against");
    for (u32 k = 1; k < track.key_count; ++k) {
      if (times[track.first_key + k] < times[track.first_key + k - 1])
        return fail(error, where + "'s keyframe times are not in order");
    }
    if (times[track.first_key + track.key_count - 1] > duration)
      return fail(error, where + " runs past the clip's duration");
  }
  for (u32 m = 0; m < marks.size(); ++m) {
    const ClipMark& mark = marks[m];
    const std::string where = "clip mark " + std::to_string(m);
    if (!(mark.time >= 0.0f) || mark.time > duration)
      return fail(error, where + " is outside the clip's duration");
    if (m > 0 && mark.time < marks[m - 1].time)
      return fail(error, where + " is before the mark ahead of it");
    if (mark.joint >= joint_count)
      return fail(error, where + " names joint " + std::to_string(mark.joint) + ", outside the " +
                             std::to_string(joint_count) + " the clip was authored against");
  }
  return true;
}

}  // namespace engine::anim
