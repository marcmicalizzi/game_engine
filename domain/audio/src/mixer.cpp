#include "audio_log.h"
#include "stream.h"

#include <core/base/assert.h>
#include <core/base/macros.h>
#include <core/hash/hash.h>
#include <domain/audio/audio.h>
#include <domain/audio/mixer.h>

#include <bit>
#include <cmath>
#include <cstring>

namespace engine::audio {

namespace {

// The two sides' voice states. The controlling thread's `VoiceSlot::state` uses free/live/stopping
// with the same numbers, but the two are never compared with each other: each side reads only its
// own.
constexpr u8 k_free = 0;
constexpr u8 k_playing = 1;
constexpr u8 k_stopping = 2;

// A voice that has not been decoded for a block yet starts at its full level instead of ramping up
// from silence: ramping would smear the attack of every percussive sound across the ramp time, and
// a clip's own first samples are its attack, authored as it should be heard. The bit lives in the
// audio thread's flags only and never crosses the queue.
constexpr u8 k_voice_fresh = 1u << 7;

// Pitch is a playback rate over six octaves either way. The floor keeps the 32.32 step far from
// zero, where the run length below would divide by it.
constexpr f32 k_min_pitch = 1.0f / 64.0f;
constexpr f32 k_max_pitch = 64.0f;

constexpr f32 k_two_to_minus_32 = 2.3283064365386962890625e-10f;  // exact: a power of two

// master <- {music (2D), sfx, voice, ambient}. Music is the one non-diegetic bus by default: a
// score has no position, and a radio in the room that does is played on sfx.
constexpr BusDesc k_default_buses[] = {
    {"master", k_no_parent, 1.0f, false, ChannelMapping::FrontPair, false, {}},
    {"music", k_bus_master, 1.0f, true, ChannelMapping::FrontPair, false, {}},
    {"sfx", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, false, {}},
    {"voice", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, false, {}},
    {"ambient", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, false, {}},
};

u32 voices_for(const MixerConfig& config) noexcept {
  return config.voices != 0 ? config.voices : tunable_voices();
}

u32 commands_for(const MixerConfig& config) noexcept {
  return config.command_capacity != 0 ? config.command_capacity : tunable_command_queue();
}

u32 ramp_for(const MixerConfig& config) noexcept {
  return config.ramp_frames != 0 ? config.ramp_frames : tunable_ramp_frames();
}

bool limiter_for(const MixerConfig& config) noexcept {
  switch (config.limiter) {
    case LimiterMode::On: return true;
    case LimiterMode::Off: return false;
    case LimiterMode::Default: break;
  }
  return tunable_limiter();
}

// 32.32 fixed point. `pitch * 2^32` is exact in double for every f32 pitch (a 24-bit mantissa
// times a power of two), so the conversion drops nothing and is the same on every compiler.
u64 pitch_step(f32 pitch) noexcept {
  return static_cast<u64>(static_cast<f64>(pitch) * 4294967296.0);
}

bool finite(f32 v) noexcept { return std::isfinite(v); }

// A second-order section's denominator 1 + a1 z^-1 + a2 z^-2 has its poles inside the unit circle
// (the stability triangle): a pair outside it would grow without bound on the audio thread.
bool stable_poles(f32 a1, f32 a2) noexcept {
  return finite(a1) && finite(a2) && a2 < 1.0f && a2 > -1.0f && a1 < 1.0f + a2 && -a1 < 1.0f + a2;
}

// A submix's filter the audio thread can run: none, or a finite numerator over stable poles.
bool valid_bus_filter(const BusFilter& f) noexcept {
  return f.b0 == 0.0f || (finite(f.b0) && stable_poles(f.a1, f.a2));
}

// The gain `elapsed` frames into a ramp of `ramp`: the decode stage's formula (decoder.cpp, "the
// fixed-time ramp"), which a submix's own gain follows frame for frame.
f32 ramp_gain(f32 start, f32 target, u32 elapsed, u32 ramp) noexcept {
  if (elapsed >= ramp) return target;
  return start + (target - start) / static_cast<f32>(ramp) * static_cast<f32>(elapsed);
}

// A delay smaller than this is zero (mixer.h, `bus_filter_run`): far under anything a sample
// carries (f32's smallest step at full scale is 6e-8) and far over the denormal range (1.2e-38),
// so the products it enters with a coefficient of 1e-6 or more stay normal.
constexpr f32 k_filter_rest = 1.0e-30f;

bool valid_voice(f32 gain, f32 pitch, f32 pan) noexcept {
  return finite(gain) && gain >= 0.0f && finite(pitch) && pitch >= k_min_pitch &&
         pitch <= k_max_pitch && finite(pan);
}

// A spatial block the audio thread can trust: finite, in range, orientation of unit length. False
// only for what cannot be repaired — a position or a distance that is not a number.
bool sanitize(const SourceSpatial& in, SourceSpatial& out) noexcept {
  if (!finite(in.position.x) || !finite(in.position.y) || !finite(in.position.z)) return false;
  if (!finite(in.min_distance) || !finite(in.max_distance) || in.min_distance < 0.0f ||
      in.max_distance < 0.0f) {
    return false;
  }
  out = in;
  const Quat q = in.orientation;
  const f32 length_squared = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
  if (finite(length_squared) && length_squared > 1.0e-12f) {
    const f32 inv = 1.0f / std::sqrt(length_squared);
    out.orientation = Quat{q.x * inv, q.y * inv, q.z * inv, q.w * inv};
  } else {
    out.orientation = Quat{};
  }
  out.cone_inner_cos = finite(in.cone_inner_cos) ? clamp(in.cone_inner_cos, -1.0f, 1.0f) : -1.0f;
  out.cone_outer_cos = finite(in.cone_outer_cos) ? clamp(in.cone_outer_cos, -1.0f, 1.0f) : -1.0f;
  if (out.cone_outer_cos > out.cone_inner_cos) out.cone_outer_cos = out.cone_inner_cos;
  out.cone_outer_gain =
      finite(in.cone_outer_gain) && in.cone_outer_gain >= 0.0f ? in.cone_outer_gain : 1.0f;
  out.spread = finite(in.spread) ? clamp(in.spread, 0.0f, 1.0f) : 0.0f;
  if (static_cast<u8>(in.distance_model) > static_cast<u8>(DistanceModel::None))
    out.distance_model = DistanceModel::InverseTapered;
  if (static_cast<u8>(in.directivity) > static_cast<u8>(Directivity::Cone))
    out.directivity = Directivity::Omni;
  if (static_cast<u8>(in.mapping) > static_cast<u8>(ChannelMapping::Direct))
    out.mapping = ChannelMapping::Inherit;
  out.flags = static_cast<u8>(in.flags & k_source_2d);
  return true;
}

void store3(f32 (&out)[3], const Vec3& v) noexcept {
  out[0] = v.x;
  out[1] = v.y;
  out[2] = v.z;
}

Vec3 load3(const f32 (&in)[3]) noexcept { return Vec3{in[0], in[1], in[2]}; }

SourcePayload pack(const SourceSpatial& s) noexcept {
  SourcePayload p{};
  store3(p.position, s.position);
  p.orientation[0] = s.orientation.x;
  p.orientation[1] = s.orientation.y;
  p.orientation[2] = s.orientation.z;
  p.orientation[3] = s.orientation.w;
  p.min_distance = s.min_distance;
  p.max_distance = s.max_distance;
  p.cone_inner_cos = s.cone_inner_cos;
  p.cone_outer_cos = s.cone_outer_cos;
  p.cone_outer_gain = s.cone_outer_gain;
  p.spread = s.spread;
  p.distance_model = static_cast<u8>(s.distance_model);
  p.directivity = static_cast<u8>(s.directivity);
  p.mapping = static_cast<u8>(s.mapping);
  p.flags = s.flags;
  return p;
}

SourceSpatial unpack(const SourcePayload& p) noexcept {
  SourceSpatial s;
  s.position = load3(p.position);
  s.orientation = Quat{p.orientation[0], p.orientation[1], p.orientation[2], p.orientation[3]};
  s.min_distance = p.min_distance;
  s.max_distance = p.max_distance;
  s.cone_inner_cos = p.cone_inner_cos;
  s.cone_outer_cos = p.cone_outer_cos;
  s.cone_outer_gain = p.cone_outer_gain;
  s.spread = p.spread;
  s.distance_model = static_cast<DistanceModel>(p.distance_model);
  s.directivity = static_cast<Directivity>(p.directivity);
  s.mapping = static_cast<ChannelMapping>(p.mapping);
  s.flags = p.flags;
  return s;
}

// ---- the voice loop -----------------------------------------------------------------------------
//
// One voice's signal for one block, into the scratch buffer, before any gain: `count` frames from
// frame `first`, while the playhead stays in [0, frames - 1) — so both interpolation taps are
// inside the clip, and the loop has no bounds test, no end test and no branch on the data. The
// channel count is a template parameter (plan 11 §11.4): it changes the loop's shape, and it is
// chosen once per voice per block.
template <u32 Channels>
ENGINE_FORCE_INLINE u64 read_run(const f32* ENGINE_RESTRICT samples, u64 position, u64 step,
                                 u32 first, u32 count, f32* ENGINE_RESTRICT signal) noexcept {
  const u32 last = first + count;
  for (u32 i = first; i < last; ++i) {
    const u32 index = static_cast<u32>(position >> 32);
    const f32 frac = static_cast<f32>(static_cast<u32>(position)) * k_two_to_minus_32;
    if constexpr (Channels == 1) {
      const f32 x0 = samples[index];
      const f32 x1 = samples[index + 1u];
      signal[i] = x0 + (x1 - x0) * frac;
    } else {
      const f32* frame = samples + 2u * index;
      signal[2u * i] = frame[0] + (frame[2] - frame[0]) * frac;
      signal[2u * i + 1u] = frame[1] + (frame[3] - frame[1]) * frac;
    }
    position += step;
  }
  return position;
}

// The one output frame whose left tap is the clip's last frame: its right tap is the first frame
// again for a loop, and silence for a one-shot. Rare — a frame or two per pass through the clip —
// which is why it is out of the loop above rather than a select inside it.
template <u32 Channels>
void read_tail(const f32* samples, u32 frames, u64 position, bool loop, u32 i,
               f32* signal) noexcept {
  const f32 frac = static_cast<f32>(static_cast<u32>(position)) * k_two_to_minus_32;
  const u32 at = frames - 1u;
  if constexpr (Channels == 1) {
    const f32 x0 = samples[at];
    const f32 x1 = loop ? samples[0] : 0.0f;
    signal[i] = x0 + (x1 - x0) * frac;
  } else {
    const f32* frame = samples + 2u * at;
    const f32 x1l = loop ? samples[0] : 0.0f;
    const f32 x1r = loop ? samples[1] : 0.0f;
    signal[2u * i] = frame[0] + (x1l - frame[0]) * frac;
    signal[2u * i + 1u] = frame[1] + (x1r - frame[1]) * frac;
  }
}

// One voice for one block. Returns true when a one-shot ran off the end of its clip in this block;
// the frames after the end are zero.
template <u32 Channels>
bool read_voice(VoiceState& v, f32* signal, u32 frames) noexcept {
  const bool loop = (v.flags & k_voice_loop) != 0;
  const u64 step = v.step;
  const u64 last = static_cast<u64>(v.frames - 1u) << 32;  // the last spot with both taps inside
  const u64 end = static_cast<u64>(v.frames) << 32;
  u64 position = v.position;
  bool ended = false;
  u32 i = 0;
  while (i < frames) {
    if (position < last) {
      // Frames until the playhead reaches `last`: ceil((last - position) / step).
      const u64 steps = (last - position + step - 1u) / step;
      const u32 left = frames - i;
      const u32 run = steps < left ? static_cast<u32>(steps) : left;
      position = read_run<Channels>(v.samples, position, step, i, run, signal);
      i += run;
    } else if (position < end) {
      read_tail<Channels>(v.samples, v.frames, position, loop, i, signal);
      position += step;
      ++i;
    } else if (loop) {
      position %= end;
    } else {
      ended = true;
      std::memset(signal + static_cast<usize>(i) * Channels, 0,
                  static_cast<usize>(frames - i) * Channels * sizeof(f32));
      break;
    }
  }
  v.position = position;
  return ended;
}

// A streamed voice for one block (stream.h). The ring is read exactly as `read_voice` reads a
// looping clip of `v.frames` frames — the same runs of `read_run`, the same formula for the frame
// whose right tap wraps to slot 0 — so a stream that never runs dry mixes to the bytes the same
// clip does stored. Two limits a stored clip does not have: a run stops where the fill has not
// written yet (the voice then holds its place and plays silence for the rest of the block, counted
// in `missing` unless nothing has been decoded at all yet), and a one-shot ends at the stream frame
// the fill marked as its end, whose slot the fill wrote as a silent frame. Reads `filled` and `end`
// once, publishes `consumed` once; never waits.
template <u32 Channels>
bool read_stream(VoiceState& v, StreamRing& ring, f32* signal, u32 frames, u64& missing) noexcept {
  // `filled` first: the fill stores `end` before the `filled` that covers it, with release.
  const u64 avail = ring.filled.load(std::memory_order_acquire);
  const u64 end = ring.end.load(std::memory_order_acquire);
  const u64 slots = v.frames;
  const u64 step = v.step;
  const f32* samples = v.samples;
  u64 base = ring.base;
  u64 position = v.position;  // 32.32 frames into the ring's current pass
  bool ended = false;
  u32 i = 0;
  while (i < frames) {
    const u64 left = base + (position >> 32);  // the left tap, as a stream frame
    if (left >= end) {
      ended = true;
      std::memset(signal + static_cast<usize>(i) * Channels, 0,
                  static_cast<usize>(frames - i) * Channels * sizeof(f32));
      break;
    }
    if (left + 1u >= avail) {
      // The fill has not reached the right tap. Hold here, silent; the next block tries again.
      std::memset(signal + static_cast<usize>(i) * Channels, 0,
                  static_cast<usize>(frames - i) * Channels * sizeof(f32));
      if (avail != 0) missing += frames - i;
      break;
    }
    // The first slot the left tap may not reach in a run: the ring's last (whose right tap wraps),
    // or the frame whose right tap is not filled, or the end — whichever comes first.
    u64 limit = slots - 1u;
    if (avail - 1u - base < limit) limit = avail - 1u - base;
    if (end - base < limit) limit = end - base;
    const u64 stop = limit << 32;
    if (position < stop) {
      const u64 steps = (stop - position + step - 1u) / step;
      const u32 remaining = frames - i;
      const u32 run = steps < remaining ? static_cast<u32>(steps) : remaining;
      position = read_run<Channels>(samples, position, step, i, run, signal);
      i += run;
    } else if (position < (slots << 32)) {
      // The ring's last slot: its right tap is slot 0, the next stream frame, which the checks
      // above found filled. The same arithmetic as `read_tail` on a looping clip.
      const f32 frac = static_cast<f32>(static_cast<u32>(position)) * k_two_to_minus_32;
      const f32* frame = samples + Channels * (slots - 1u);
      if constexpr (Channels == 1) {
        signal[i] = frame[0] + (samples[0] - frame[0]) * frac;
      } else {
        signal[2u * i] = frame[0] + (samples[0] - frame[0]) * frac;
        signal[2u * i + 1u] = frame[1] + (samples[1] - frame[1]) * frac;
      }
      position += step;
      ++i;
    } else {
      position -= slots << 32;
      base += slots;
    }
  }
  v.position = position;
  ring.base = base;
  ring.consumed.store(base + (position >> 32), std::memory_order_release);
  return ended;
}

}  // namespace

std::span<const BusDesc> default_buses() noexcept { return k_default_buses; }

u64 hash_mix(ChannelLayout layout, std::span<const f32> samples) noexcept {
  return hash_combine(static_cast<u64>(layout),
                      hash_bytes(samples.data(), samples.size() * sizeof(f32)));
}

// ---- construction -------------------------------------------------------------------------------

namespace {

// 2^x by an integer power of two (ldexp, exact) times e^(r ln 2) for the fraction r in [0, 1) by
// fifteen terms of its series (the last under 1e-14): no `exp` or `pow` from the C library, whose
// last bits MSVC and glibc may disagree about (audio.md, "Determinism").
f64 exp2_series(f64 x) noexcept {
  if (!(x > -1000.0)) return 0.0;
  if (x > 1000.0) x = 1000.0;
  const f64 n = std::floor(x);
  const f64 y = (x - n) * 0.69314718055994530942;
  f64 term = 1.0;
  f64 sum = 1.0;
  for (u32 k = 1; k <= 15; ++k) {
    term = term * y / static_cast<f64>(k);
    sum += term;
  }
  return std::ldexp(sum, static_cast<int>(n));
}

}  // namespace

f32 air_lowpass_coefficient(f32 distance_m, f32 air_db_per_m_8k, f32 air_db_per_m_1k) noexcept {
  const f64 loss = static_cast<f64>(distance_m) * static_cast<f64>(air_db_per_m_8k);
  if (!(loss > 1e-6)) return 1.0f;
  // 10^(loss / 10) - 1 = (8000 / fc)^2: the one-pole's loss at 8 kHz is the air's.
  const f64 ratio = exp2_series(loss * 0.33219280948873623479) - 1.0;  // log2(10) / 10
  f64 fc = 8000.0 / std::sqrt(ratio);
  // Held no lower than where its loss at 1 kHz is the air's there (mixer.h): the middle kept.
  const f64 loss_1k = static_cast<f64>(distance_m) * static_cast<f64>(air_db_per_m_1k);
  if (loss_1k > 1e-6) {
    const f64 floor_fc = 1000.0 / std::sqrt(exp2_series(loss_1k * 0.33219280948873623479) - 1.0);
    if (floor_fc > fc) fc = floor_fc;
  }
  const f64 w = 2.0 * 3.14159265358979323846 * fc / static_cast<f64>(k_sample_rate);
  const f64 a = 1.0 - exp2_series(-w * 1.44269504088896340736);  // e^-w as 2^(-w log2 e)
  return static_cast<f32>(a < 1.0 ? a : 1.0);
}

BusFilter bus_lowpass(f32 corner_hz) noexcept {
  f32 f = finite(corner_hz) ? corner_hz : k_bus_lowpass_max_hz;
  f = f < k_bus_lowpass_min_hz ? k_bus_lowpass_min_hz
                               : (f > k_bus_lowpass_max_hz ? k_bus_lowpass_max_hz : f);
  // h = w / 2 = pi f / fs, in (0, 1.31]: the sine and the cosine by their series through h^21 and
  // h^20 (the next terms are under 1e-18), each term the last times h^2 over two integers, summed
  // in order. Then sin w = 2 sin h cos h and cos w = 1 - 2 sin^2 h, which keeps 1 - cos w to full
  // precision at a low corner, where cos w is within 4e-6 of 1.
  const f64 h = 3.14159265358979323846 * static_cast<f64>(f) / static_cast<f64>(k_sample_rate);
  const f64 h2 = h * h;
  f64 sin_term = h;
  f64 cos_term = 1.0;
  f64 sin_h = h;
  f64 cos_h = 1.0;
  for (u32 k = 1; k <= 10; ++k) {
    const f64 n = static_cast<f64>(2u * k);
    cos_term = -cos_term * h2 / (n * (n - 1.0));
    sin_term = -sin_term * h2 / (n * (n + 1.0));
    cos_h += cos_term;
    sin_h += sin_term;
  }
  const f64 sin_w = 2.0 * sin_h * cos_h;
  const f64 cos_w = 1.0 - 2.0 * sin_h * sin_h;
  const f64 alpha = sin_w * 0.70710678118654752440;  // sin w / (2 Q), Q = 1 / sqrt 2
  const f64 a0 = 1.0 + alpha;
  BusFilter out;
  out.a1 = static_cast<f32>(-2.0 * cos_w / a0);
  out.a2 = static_cast<f32>((1.0 - alpha) / a0);
  // From the rounded pair, so (b0 + 2 b0 + b0) / (1 + a1 + a2) is 1: unity at DC (mixer.h).
  out.b0 = static_cast<f32>((1.0 + static_cast<f64>(out.a1) + static_cast<f64>(out.a2)) * 0.25);
  return out;
}

void bus_filter_run(const BusFilter& filter, f32* samples, u32 stride, u32 count, f32& s1_io,
                    f32& s2_io) noexcept {
  const f32 b0 = filter.b0;
  const f32 b1 = 2.0f * b0;
  const f32 a1 = filter.a1;
  const f32 a2 = filter.a2;
  f32 s1 = s1_io;
  f32 s2 = s2_io;
  for (u32 i = 0; i < count; ++i) {
    f32& sample = samples[static_cast<usize>(i) * stride];
    const f32 x = sample;
    const f32 y = b0 * x + s1;
    const f32 n1 = (b1 * x - a1 * y) + s2;
    const f32 n2 = b0 * x - a2 * y;
    s1 = std::fabs(n1) < k_filter_rest ? 0.0f : n1;
    s2 = std::fabs(n2) < k_filter_rest ? 0.0f : n2;
    sample = y;
  }
  s1_io = s1;
  s2_io = s2;
}

Mixer::Mixer(ClipStore& clips, const MixerConfig& config)
    : clips_(&clips),
      layout_(&layout_info(config.layout)),
      decoder_(config.decoder != nullptr ? config.decoder : &k_stereo_panner),
      ramp_frames_(ramp_for(config)),
      field_ramp_frames_(config.field_ramp_frames != 0 ? config.field_ramp_frames
                                                       : tunable_field_ramp_frames()),
      commands_(commands_for(config)),
      // Twice the pool: `play()` drains this ring before it starts a voice, so between two drains
      // at most one voice starts, each voice ends at most once, and the ring can never hold more
      // than the pool plus one. The margin is so that "never" does not depend on an off-by-one.
      events_(2u * voices_for(config)) {
  if (layout_->channels == 0) {
    ENGINE_LOG_WARN(log_audio, "mixer layout unknown, declaring stereo");
    layout_ = &layout_info(ChannelLayout::Stereo);
  }
  if (!decoder_->supports(layout_->layout)) {
    ENGINE_LOG_WARN(log_audio, "decoder does not support the layout, using the stereo panner",
                    log::field("decoder", decoder_->name), log::field("layout", layout_->name));
    decoder_ = &k_stereo_panner;
  }

  const u32 voices = voices_for(config);
  slots_.resize_exact(voices);
  slot_stream_.resize_exact(voices, k_no_stream);
  slot_clip_.resize_exact(voices, ClipHandle::k_invalid);
  stolen_.resize_exact(commands_.capacity() + 1u);
  voices_.resize_exact(voices);
  voice_ring_.resize_exact(voices, nullptr);
  sources_.resize_exact(voices);
  noise_.resize_exact(voices);

  // The streams: records now, rings the first time each one plays. A ring shorter than a few
  // frames could not hold a frame and its right tap beside the spare slot, and the fill-ahead
  // cannot exceed what the ring holds.
  stream_count_ = config.streams != 0 ? config.streams : tunable_streams();
  ring_frames_ =
      config.stream_ring_frames != 0 ? config.stream_ring_frames : tunable_stream_ring_frames();
  if (ring_frames_ < 8u) ring_frames_ = 8u;
  fill_frames_ =
      config.stream_fill_frames != 0 ? config.stream_fill_frames : tunable_stream_fill_frames();
  if (fill_frames_ > ring_frames_ - 2u) fill_frames_ = ring_frames_ - 2u;
  if (stream_count_ != 0) streams_ = std::make_unique<Stream[]>(stream_count_);
  decoder_state_.resize_exact(voices * decoder_->state_floats, 0.0f);
  scratch_.resize_exact(k_max_block_frames * 2u, 0.0f);
  air_db_per_m_8k_ = config.air_db_per_m_8k > 0.0f ? config.air_db_per_m_8k : 0.0f;
  air_db_per_m_1k_ = config.air_db_per_m_1k > 0.0f ? config.air_db_per_m_1k : 0.0f;
  if (air_db_per_m_8k_ > 0.0f) air_state_.resize_exact(voices * 2u, 0.0f);

  std::span<const BusDesc> buses = config.buses.empty() ? default_buses() : config.buses;
  bool well_formed = buses.size() <= 255u && buses[0].parent == k_no_parent;
  for (usize b = 0; well_formed && b < buses.size(); ++b) {
    well_formed = finite(buses[b].gain) && buses[b].gain >= 0.0f &&
                  static_cast<u8>(buses[b].mapping) <= static_cast<u8>(ChannelMapping::Direct) &&
                  (b == 0 || buses[b].parent < b) &&
                  (buses[b].submix || buses[b].filter.b0 == 0.0f) &&
                  valid_bus_filter(buses[b].filter);
  }
  if (!well_formed) {
    ENGINE_LOG_WARN(log_audio, "malformed bus tree, using the default",
                    log::field("buses", static_cast<u64>(buses.size())));
    buses = default_buses();
  }
  const u32 bus_count = static_cast<u32>(buses.size());
  bus_parent_.resize_exact(bus_count);
  bus_gain_.resize_exact(bus_count);
  bus_effective_.resize_exact(bus_count);
  bus_gain_control_.resize_exact(bus_count);
  bus_two_d_.resize_exact(bus_count);
  bus_mapping_.resize_exact(bus_count);
  for (u32 b = 0; b < bus_count; ++b) {
    bus_parent_[b] = b == 0 ? k_no_parent : buses[b].parent;
    bus_gain_[b] = buses[b].gain;
    bus_gain_control_[b] = buses[b].gain;
    bus_two_d_[b] = buses[b].two_d ? 1u : 0u;
    bus_mapping_[b] =
        buses[b].mapping == ChannelMapping::Inherit ? ChannelMapping::FrontPair : buses[b].mapping;
  }

  // Submixes (mixer.h): the records in bus order, so a submix's parent submix is an earlier record,
  // and for every bus the submix its voices are decoded into: itself, or the nearest above it.
  bus_own_submix_.resize_exact(bus_count, k_no_submix);
  bus_target_.resize_exact(bus_count, k_no_submix);
  u32 submix_count = 0;
  for (u32 b = 0; b < bus_count; ++b)
    submix_count += buses[b].submix ? 1u : 0u;
  if (submix_count != 0) {
    submixes_.resize_exact(submix_count);
    submix_signal_.resize_exact(
        static_cast<usize>(submix_count) * k_max_block_frames * layout_->channels, 0.0f);
    u32 next = 0;
    for (u32 b = 0; b < bus_count; ++b) {
      const u8 above = b == 0 ? k_no_submix : bus_target_[buses[b].parent];
      // The plain path's gain, as `render()` composes it: a submix starts at its own gain times
      // the plain buses above it, the product `render()` will find it at, so nothing ramps at the
      // first block.
      const f32 path = b == 0 ? buses[b].gain : buses[b].gain * bus_effective_[buses[b].parent];
      bus_effective_[b] = buses[b].submix ? 1.0f : path;
      if (!buses[b].submix) {
        bus_target_[b] = above;
        continue;
      }
      Submix& m = submixes_[next];
      m.gain_start = path;
      m.gain_target = path;
      m.gain_elapsed = ramp_frames_;
      if (buses[b].filter.b0 != 0.0f) m.filter = buses[b].filter;
      m.bus = static_cast<u8>(b);
      m.parent = above;
      bus_own_submix_[b] = static_cast<u8>(next);
      bus_target_[b] = static_cast<u8>(next);
      ++next;
    }
  }

  if (limiter_for(config)) {
    const f32 ceiling = config.limiter_ceiling > 0.0f && config.limiter_ceiling <= 1.0f
                            ? config.limiter_ceiling
                            : tunable_limiter_ceiling();
    const u32 release = config.limiter_release_frames != 0 ? config.limiter_release_frames
                                                           : tunable_limiter_release_frames();
    limiter_.configure(layout_->channels, ceiling, release);
  }
  publish(audio_stats_);
}

// A fill job holds a pointer to its stream: none may outlive the mixer. The clips its voices hold,
// and its stolen voices' clips, go back to the store, which outlives it.
Mixer::~Mixer() {
  wait_streams();
  for (const u32 clip : slot_clip_) {
    if (clip != ClipHandle::k_invalid) clips_->release(ClipHandle{clip});
  }
  release_stolen(~u64{0});
}

void Mixer::release_stolen(u64 applied) noexcept {
  const u32 capacity = static_cast<u32>(stolen_.size());
  while (stolen_count_ != 0 && stolen_[stolen_head_].sequence <= applied) {
    clips_->release(ClipHandle{stolen_[stolen_head_].clip});
    stolen_head_ = stolen_head_ + 1u == capacity ? 0u : stolen_head_ + 1u;
    --stolen_count_;
  }
}

// ---- the controlling thread ---------------------------------------------------------------------

bool Mixer::push(const Command& command) noexcept {
  if (commands_.try_push(command)) {
    ++pushed_;
    return true;
  }
  ++control_.queue_full;
  return false;
}

u32 Mixer::free_stream() const noexcept {
  for (u32 i = 0; i < stream_count_; ++i) {
    if (streams_[i].state == k_stream_free) return i;
  }
  return k_no_stream;
}

void Mixer::schedule_fill(Stream& stream) noexcept {
  ++control_.stream_fills;
  jobs::JobSystem* jobs = clips_->jobs();
  if (jobs == nullptr) {
    fill_stream(stream);
    return;
  }
  stream.pending.add(1);
  jobs->schedule(jobs::Pool::Efficiency, jobs::Job{&fill_stream_job, &stream, &stream.pending});
}

void Mixer::wait_streams() noexcept {
  jobs::JobSystem* jobs = clips_->jobs();
  for (u32 i = 0; i < stream_count_; ++i) {
    Stream& stream = streams_[i];
    if (stream.pending.done()) continue;
    if (jobs != nullptr) {
      jobs->wait(stream.pending);
    } else {
      stream.pending.wait_blocking();
    }
  }
}

// Once a tick: free the streams whose voices are gone and whose last fill has landed, say once per
// voice that a stream ran dry, and top up every stream that has less than the fill-ahead decoded.
void Mixer::service_streams() noexcept {
  const u64 applied = applied_.load(std::memory_order_acquire);
  for (u32 i = 0; i < stream_count_; ++i) {
    Stream& stream = streams_[i];
    if (stream.state == k_stream_free) continue;
    if (stream.state == k_stream_playing && stream.retire_after != 0 &&
        applied >= stream.retire_after) {
      stream.state = k_stream_retiring;
    }
    if (stream.state == k_stream_retiring) {
      if (!stream.pending.done()) continue;
      close_stream(stream);
      stream.state = k_stream_free;
      --streams_in_use_;
      continue;
    }
    if (!stream.underrun_logged) {
      const u64 missing = stream.ring.underrun_frames.load(std::memory_order_relaxed);
      if (missing != 0) {
        stream.underrun_logged = true;
        ++control_.stream_underruns;
        ENGINE_LOG_WARN(log_audio, "stream underrun", log::field("clip", stream.source.key),
                        log::field("slot", stream.slot),
                        log::field("generation", stream.generation), log::field("frames", missing),
                        log::field("ring_frames", ring_frames_),
                        log::field("fill_frames", fill_frames_));
      }
    }
    // A stolen voice's stream is read only until the steal lands; it needs no more frames.
    if (stream.retire_after != 0 || !stream.pending.done() || stream.finished) continue;
    if (stream_buffered(stream) < fill_frames_) schedule_fill(stream);
  }
}

u32 Mixer::choose_slot(u8 priority, bool loop, bool& stole) const noexcept {
  stole = false;
  const u32 count = static_cast<u32>(slots_.size());
  for (u32 s = 0; s < count; ++s) {
    if (slots_[s].state == k_free) return s;
  }
  // No free voice: the one that matters least among those the new sound may take. A stopping voice
  // sorts first (it is fading out anyway), then lower priority, then older. An equal priority is
  // takeable only by a one-shot: the newest of a burst is the one to hear, but two loops of equal
  // priority taking the pool from each other would trade voices every tick for as long as there
  // are more of them than voices.
  u32 best = ClipHandle::k_invalid;
  bool best_stopping = false;
  u8 best_priority = 0;
  u64 best_sequence = 0;
  for (u32 s = 0; s < count; ++s) {
    const VoiceSlot& slot = slots_[s];
    const bool stopping = slot.state == k_stopping;
    const bool takeable =
        stopping || slot.priority < priority || (slot.priority == priority && !loop);
    if (!takeable) continue;
    bool better = false;
    if (best == ClipHandle::k_invalid) {
      better = true;
    } else if (stopping != best_stopping) {
      better = stopping;
    } else if (slot.priority != best_priority) {
      better = slot.priority < best_priority;
    } else {
      better = slot.sequence < best_sequence;
    }
    if (better) {
      best = s;
      best_stopping = stopping;
      best_priority = slot.priority;
      best_sequence = slot.sequence;
    }
  }
  stole = best != ClipHandle::k_invalid;
  return best;
}

VoiceHandle Mixer::play(const PlayParams& params) noexcept {
  // Drain first: it frees whatever has ended, and it is what bounds the event ring (constructor).
  update();

  // A clip the budget evicted is decoded again for the voices after this one; this one streams it
  // (with no job system the decode lands here, and this one plays it resident).
  clips_->request(params.clip);
  const ClipView clip = clips_->view(params.clip);
  if (clip.frames == 0 || (clip.samples == nullptr && !clip.stream)) {
    ++control_.refused_clip;
    return VoiceHandle{};
  }
  SourceSpatial source;
  if (!valid_voice(params.gain, params.pitch, params.pan) || params.bus >= bus_count() ||
      !sanitize(params.source, source)) {
    ++control_.refused_params;
    return VoiceHandle{};
  }
  // A streamed clip needs a stream as well as a voice; neither is taken until both are there.
  u32 stream = k_no_stream;
  if (clip.stream) {
    stream = free_stream();
    if (stream == k_no_stream) {
      ++control_.refused_stream;
      return VoiceHandle{};
    }
  }
  bool stole = false;
  const u32 index = choose_slot(params.priority, params.loop, stole);
  if (index == ClipHandle::k_invalid) {
    ++control_.refused_pool;
    return VoiceHandle{};
  }
  VoiceSlot& slot = slots_[index];
  u32 generation = slot.generation + 1u;
  if (generation == 0) generation = 1;  // 0 is the null handle

  Command c;
  c.kind = CommandKind::Play;
  c.channels = clip.channels;
  c.bus = params.bus;
  c.flags = params.loop ? k_voice_loop : u8{0};
  c.slot = index;
  c.generation = generation;
  c.start_frame = params.start_frame;
  PlayPayload& p = c.payload.play;
  p.samples = clip.samples;
  p.frames = clip.frames;
  p.gain = params.gain;
  p.pitch = params.pitch;
  p.pan = clamp(params.pan, -1.0f, 1.0f);
  p.source = pack(source);
  p.stream = k_no_stream;
  if (stream != k_no_stream) {
    // The voice reads the ring from its slot 0; the fill starts the clip where the voice asked.
    Stream& st = streams_[stream];
    reset_stream(st, clips_->source(params.clip), params.start_frame % clip.frames, params.loop,
                 ring_frames_);
    c.flags = static_cast<u8>(c.flags | k_voice_stream);
    c.start_frame = 0;
    p.samples = st.buffer.data();
    p.frames = ring_frames_;
    p.stream = stream;
  }
  if (!push(c)) return VoiceHandle{};

  // A stolen voice reads its clip, or its stream, until the audio thread applies this Play: the
  // clip is released, and the stream freed, once it has.
  if (stole && slot_stream_[index] != k_no_stream)
    streams_[slot_stream_[index]].retire_after = pushed_;
  if (stole && slot_clip_[index] != ClipHandle::k_invalid) {
    const u32 capacity = static_cast<u32>(stolen_.size());
    const u32 at = (stolen_head_ + stolen_count_) % capacity;
    stolen_[at] = Stolen{pushed_, slot_clip_[index]};
    ++stolen_count_;
  }
  slot_stream_[index] = stream;
  slot_clip_[index] = params.clip.index;
  clips_->retain(params.clip);
  if (stream != k_no_stream) {
    Stream& st = streams_[stream];
    st.state = k_stream_playing;
    st.slot = index;
    st.generation = generation;
    st.clip = params.clip.index;
    st.retire_after = 0;
    ++streams_in_use_;
    ++control_.stream_plays;
    // The first fill now: with no job system it lands before this returns; with one, the voice
    // holds, silent, at its first frame until it does — a start latency, not an underrun.
    schedule_fill(st);
  }

  if (slot.state == k_free) ++live_;
  slot.generation = generation;
  slot.state = k_playing;
  slot.priority = params.priority;
  slot.sequence = ++sequence_;
  slot.stop_pending = 0;
  ++control_.plays;
  if (stole) ++control_.steals;
  return VoiceHandle{index, generation};
}

namespace {

// The movable band's and the low-pass's (S121) coefficients are refused when
// their poles are not stable; everything `noise_band` and `noise_lowpass` make is.
bool valid_noise(const NoiseParams& p) noexcept {
  for (const f32 g : p.gain) {
    if (!finite(g) || g < 0.0f) return false;
  }
  return finite(p.tone.c) && stable_poles(p.tone.a1, p.tone.a2) && finite(p.lowpass.b0) &&
         stable_poles(p.lowpass.a1, p.lowpass.a2);
}

NoisePayload pack_noise(const NoiseParams& p) noexcept {
  NoisePayload out{};
  out.seed = p.seed;
  for (u32 k = 0; k < k_noise_lanes; ++k)
    out.gain[k] = p.gain[k];
  out.tone[0] = p.tone.c;
  out.tone[1] = p.tone.a1;
  out.tone[2] = p.tone.a2;
  out.lowpass[0] = p.lowpass.b0;
  out.lowpass[1] = p.lowpass.a1;
  out.lowpass[2] = p.lowpass.a2;
  return out;
}

}  // namespace

VoiceHandle Mixer::play_noise(const NoisePlayParams& params) noexcept {
  update();
  SourceSpatial source;
  if (!valid_voice(params.gain, 1.0f, params.pan) || params.bus >= bus_count() ||
      !valid_noise(params.noise) || !sanitize(params.source, source)) {
    ++control_.refused_params;
    return VoiceHandle{};
  }
  // Two commands: the ring must hold both, or neither is sent.
  if (commands_.capacity() - commands_.size_approx() < 2u) {
    ++control_.queue_full;
    return VoiceHandle{};
  }
  bool stole = false;
  const u32 index = choose_slot(params.priority, true, stole);
  if (index == ClipHandle::k_invalid) {
    ++control_.refused_pool;
    return VoiceHandle{};
  }
  VoiceSlot& slot = slots_[index];
  u32 generation = slot.generation + 1u;
  if (generation == 0) generation = 1;

  Command c;
  c.kind = CommandKind::Play;
  c.channels = 1;
  c.bus = params.bus;
  c.flags = static_cast<u8>(k_voice_loop | k_voice_noise);
  c.slot = index;
  c.generation = generation;
  c.start_frame = 0;
  PlayPayload& p = c.payload.play;
  p.samples = nullptr;
  p.frames = 1;
  p.gain = params.gain;
  p.pitch = 1.0f;
  p.pan = clamp(params.pan, -1.0f, 1.0f);
  p.source = pack(source);
  p.stream = k_no_stream;
  if (!push(c)) return VoiceHandle{};
  Command n;
  n.kind = CommandKind::SetNoise;
  n.slot = index;
  n.generation = generation;
  n.payload.noise = pack_noise(params.noise);
  push(n);  // room was checked above: the controlling thread is the ring's one producer

  // A stolen voice's clip or stream is released as a play's is (above).
  if (stole && slot_stream_[index] != k_no_stream)
    streams_[slot_stream_[index]].retire_after = pushed_;
  if (stole && slot_clip_[index] != ClipHandle::k_invalid) {
    const u32 capacity = static_cast<u32>(stolen_.size());
    const u32 at = (stolen_head_ + stolen_count_) % capacity;
    stolen_[at] = Stolen{pushed_, slot_clip_[index]};
    ++stolen_count_;
  }
  slot_stream_[index] = k_no_stream;
  slot_clip_[index] = ClipHandle::k_invalid;

  if (slot.state == k_free) ++live_;
  slot.generation = generation;
  slot.state = k_playing;
  slot.priority = params.priority;
  slot.sequence = ++sequence_;
  slot.stop_pending = 0;
  ++control_.plays;
  ++control_.noise_plays;
  if (stole) ++control_.steals;
  return VoiceHandle{index, generation};
}

bool Mixer::set_noise(VoiceHandle voice, const NoiseParams& params) noexcept {
  if (!is_live(voice) || !valid_noise(params)) return false;
  Command c;
  c.kind = CommandKind::SetNoise;
  c.slot = voice.slot;
  c.generation = voice.generation;
  c.payload.noise = pack_noise(params);
  if (!push(c)) return false;
  ++control_.noise_sets;
  return true;
}

bool Mixer::strike_noise(VoiceHandle voice, const NoiseStrike& strike) noexcept {
  if (!is_live(voice) || strike.resonator >= k_noise_resonators || !finite(strike.a) ||
      !finite(strike.b) || !finite(strike.kick)) {
    return false;
  }
  Command c;
  c.kind = CommandKind::StrikeNoise;
  c.slot = voice.slot;
  c.generation = voice.generation;
  c.payload.strike = StrikePayload{strike.resonator, strike.a, strike.b, strike.kick, strike.life};
  if (!push(c)) return false;
  ++control_.noise_strikes;
  return true;
}

bool Mixer::is_live(VoiceHandle voice) const noexcept {
  if (voice.is_null() || voice.slot >= slots_.size()) return false;
  const VoiceSlot& slot = slots_[voice.slot];
  return slot.generation == voice.generation && slot.state != k_free;
}

bool Mixer::stop(VoiceHandle voice) noexcept {
  if (!is_live(voice)) return false;
  VoiceSlot& slot = slots_[voice.slot];
  if (slot.state == k_stopping) return true;
  slot.state = k_stopping;
  ++control_.stops;
  Command c;
  c.kind = CommandKind::Stop;
  c.slot = voice.slot;
  c.generation = voice.generation;
  if (!push(c)) {
    // A lost stop is a loop that plays for ever, so it is kept and re-sent by update().
    slot.stop_pending = 1;
    pending_stops_ = true;
  }
  return true;
}

bool Mixer::set_params(VoiceHandle voice, const VoiceParams& params) noexcept {
  if (!is_live(voice)) return false;
  if (!valid_voice(params.gain, params.pitch, params.pan) || params.bus >= bus_count()) {
    ++control_.refused_params;
    return false;
  }
  Command c;
  c.kind = CommandKind::SetParams;
  c.bus = params.bus;
  c.flags = params.loop ? k_voice_loop : u8{0};
  c.slot = voice.slot;
  c.generation = voice.generation;
  c.payload.params = ParamsPayload{params.gain, params.pitch, clamp(params.pan, -1.0f, 1.0f)};
  if (!push(c)) return false;
  // A stream decides at the clip's end whether to go round again, when its fill gets there.
  if (slot_stream_[voice.slot] != k_no_stream) {
    streams_[slot_stream_[voice.slot]].loop.store(params.loop ? 1u : 0u, std::memory_order_relaxed);
  }
  ++control_.params;
  return true;
}

bool Mixer::set_source(VoiceHandle voice, const SourceSpatial& source) noexcept {
  if (!is_live(voice)) return false;
  SourceSpatial clean;
  if (!sanitize(source, clean)) {
    ++control_.refused_params;
    return false;
  }
  Command c;
  c.kind = CommandKind::SetSource;
  c.slot = voice.slot;
  c.generation = voice.generation;
  c.payload.source = pack(clean);
  if (!push(c)) return false;
  ++control_.sources;
  return true;
}

bool Mixer::set_listener(const Listener& listener) noexcept {
  const ListenerBasis basis = make_listener_basis(listener);
  Command c;
  c.kind = CommandKind::SetListener;
  ListenerPayload& p = c.payload.listener;
  store3(p.position, basis.position);
  store3(p.right, basis.right);
  store3(p.up, basis.up);
  store3(p.forward, basis.forward);
  if (!push(c)) return false;
  ++control_.listeners;
  return true;
}

bool Mixer::set_bus_gain(u8 bus, f32 gain) noexcept {
  if (bus >= bus_count() || !finite(gain) || gain < 0.0f) {
    ++control_.refused_params;
    return false;
  }
  Command c;
  c.kind = CommandKind::SetBusGain;
  c.bus = bus;
  c.payload.bus = BusPayload{gain};
  if (!push(c)) return false;
  bus_gain_control_[bus] = gain;
  ++control_.bus_gains;
  return true;
}

bool Mixer::set_bus_filter(u8 bus, const BusFilter& filter) noexcept {
  if (!bus_is_submix(bus) || !valid_bus_filter(filter)) {
    ++control_.refused_params;
    return false;
  }
  Command c;
  c.kind = CommandKind::SetBusFilter;
  c.bus = bus;
  c.payload.bus_filter = filter.b0 != 0.0f ? BusFilterPayload{filter.b0, filter.a1, filter.a2}
                                           : BusFilterPayload{0.0f, 0.0f, 0.0f};
  if (!push(c)) return false;
  ++control_.bus_filters;
  return true;
}

f32 Mixer::bus_gain(u8 bus) const noexcept {
  return bus < bus_count() ? bus_gain_control_[bus] : 0.0f;
}

u32 Mixer::update() noexcept {
  VoiceEvent event;
  u32 drained = 0;
  while (events_.try_pop(event)) {
    ++drained;
    if (event.slot >= slots_.size()) continue;
    VoiceSlot& slot = slots_[event.slot];
    // An event for a generation the slot has moved past is a voice that was stolen after it
    // ended: the slot is somebody else's now.
    if (slot.generation != event.generation || slot.state == k_free) continue;
    slot.state = k_free;
    slot.stop_pending = 0;
    --live_;
    // The audio thread freed the voice before it posted this, so its clip and its stream are read
    // no more: the clip goes back to the store, and the stream is free once its last fill, if one
    // is in flight, has landed.
    if (slot_stream_[event.slot] != k_no_stream) {
      streams_[slot_stream_[event.slot]].state = k_stream_retiring;
      slot_stream_[event.slot] = k_no_stream;
    }
    if (slot_clip_[event.slot] != ClipHandle::k_invalid) {
      clips_->release(ClipHandle{slot_clip_[event.slot]});
      slot_clip_[event.slot] = ClipHandle::k_invalid;
    }
  }
  control_.events += drained;
  if (stolen_count_ != 0) release_stolen(applied_.load(std::memory_order_acquire));

  if (pending_stops_) {
    pending_stops_ = false;
    const u32 count = static_cast<u32>(slots_.size());
    for (u32 s = 0; s < count; ++s) {
      VoiceSlot& slot = slots_[s];
      if (slot.stop_pending == 0) continue;
      Command c;
      c.kind = CommandKind::Stop;
      c.slot = s;
      c.generation = slot.generation;
      if (push(c)) {
        slot.stop_pending = 0;
      } else {
        pending_stops_ = true;
      }
    }
  }
  // The store's finished decodes, after the releases above, so what they must evict is chosen
  // from everything no voice holds as of now.
  clips_->update();
  if (streams_in_use_ != 0) service_streams();
  return drained;
}

// ---- any thread ---------------------------------------------------------------------------------
//
// The stats snapshot is a seqlock over words that are themselves atomics, so a reader racing the
// writer reads a torn snapshot at worst — which the sequence check then throws away — and never a
// data race in the language's sense. The writer is the audio thread and never waits; a reader
// retries.

namespace {

constexpr u32 k_stats_words = 11;

void pack_stats(const MixerStats& s, u64 (&w)[k_stats_words]) noexcept {
  w[0] = s.blocks;
  w[1] = s.frames;
  w[2] = s.commands;
  w[3] = s.stale_commands;
  w[4] = s.clipped_samples;
  w[5] = s.events_dropped;
  w[6] = static_cast<u64>(s.voices_playing) | (static_cast<u64>(s.voices_peak) << 32);
  w[7] = std::bit_cast<u32>(s.peak);
  w[8] = s.limited_frames;
  w[9] = std::bit_cast<u32>(s.limiter_gain);
  w[10] = s.underrun_frames;
}

MixerStats unpack_stats(const u64 (&w)[k_stats_words]) noexcept {
  MixerStats s;
  s.blocks = w[0];
  s.frames = w[1];
  s.commands = w[2];
  s.stale_commands = w[3];
  s.clipped_samples = w[4];
  s.events_dropped = w[5];
  s.voices_playing = static_cast<u32>(w[6]);
  s.voices_peak = static_cast<u32>(w[6] >> 32);
  s.peak = std::bit_cast<f32>(static_cast<u32>(w[7]));
  s.limited_frames = w[8];
  s.limiter_gain = std::bit_cast<f32>(static_cast<u32>(w[9]));
  s.underrun_frames = w[10];
  return s;
}

}  // namespace

void Mixer::publish(const MixerStats& stats) noexcept {
  u64 words[k_stats_words];
  pack_stats(stats, words);
  const u64 sequence = stats_sequence_.load(std::memory_order_relaxed);
  stats_sequence_.store(sequence + 1u, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  for (u32 i = 0; i < k_stats_words; ++i)
    stats_words_[i].store(words[i], std::memory_order_relaxed);
  stats_sequence_.store(sequence + 2u, std::memory_order_release);
}

MixerStats Mixer::stats() const noexcept {
  u64 words[k_stats_words];
  for (;;) {
    const u64 before = stats_sequence_.load(std::memory_order_acquire);
    if ((before & 1u) != 0) continue;
    for (u32 i = 0; i < k_stats_words; ++i)
      words[i] = stats_words_[i].load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (stats_sequence_.load(std::memory_order_relaxed) == before) break;
  }
  return unpack_stats(words);
}

// ---- the audio thread ---------------------------------------------------------------------------
//
// Nothing below allocates, locks or logs.

void Mixer::apply(const Command& c) noexcept {
  if (c.kind != CommandKind::SetListener && c.kind != CommandKind::SetBusGain &&
      c.kind != CommandKind::SetBusFilter && c.slot >= voices_.size()) {
    ++audio_stats_.stale_commands;
    return;
  }
  switch (c.kind) {
    case CommandKind::Play: {
      const PlayPayload& p = c.payload.play;
      VoiceState& v = voices_[c.slot];
      v.samples = p.samples;
      v.frames = p.frames;
      v.channels = c.channels;
      v.bus = c.bus;
      v.flags = static_cast<u8>(c.flags | k_voice_fresh);
      v.generation = c.generation;
      v.gain = p.gain;
      v.pan = p.pan;
      v.step = pitch_step(p.pitch);
      if ((c.flags & k_voice_stream) != 0 && p.stream < stream_count_) {
        // The ring from its slot 0, which is stream frame 0: the fill put the voice's start there.
        StreamRing& ring = streams_[p.stream].ring;
        ring.base = 0;
        voice_ring_[c.slot] = &ring;
        v.position = 0;
      } else {
        v.flags = static_cast<u8>(v.flags & ~k_voice_stream);
        v.position = static_cast<u64>(c.start_frame % p.frames) << 32;
      }
      v.state = k_playing;
      sources_[c.slot] = unpack(p.source);
      if ((c.flags & k_voice_noise) != 0) {
        // A new noise voice: still filters, the fixed bands' coefficients, every gain zero until
        // its SetNoise (pushed with it, so applied before its first block).
        NoiseState& n = noise_[c.slot];
        n = NoiseState{};
        for (u32 k = 0; k < k_noise_bands; ++k) {
          n.c[k] = k_noise_band_table[k].c;
          n.a1[k] = k_noise_band_table[k].a1;
          n.a2[k] = k_noise_band_table[k].a2;
        }
      }
      return;
    }
    case CommandKind::SetNoise: {
      const VoiceState& v = voices_[c.slot];
      if (v.state == k_free || v.generation != c.generation || (v.flags & k_voice_noise) == 0) {
        ++audio_stats_.stale_commands;
        return;
      }
      const NoisePayload& p = c.payload.noise;
      NoiseState& n = noise_[c.slot];
      const bool fresh = (v.flags & k_voice_fresh) != 0;
      if (fresh) n.rng = noise_seed(p.seed);
      n.c[k_noise_tone] = p.tone[0];
      n.a1[k_noise_tone] = p.tone[1];
      n.a2[k_noise_tone] = p.tone[2];
      // The low-pass after the bands (S121) moves at once, as the movable band does; switched on
      // or off, its delays start from rest.
      if ((n.lp_b0 != 0.0f) != (p.lowpass[0] != 0.0f)) {
        n.lp_s1 = 0.0f;
        n.lp_s2 = 0.0f;
      }
      n.lp_b0 = p.lowpass[0];
      n.lp_a1 = p.lowpass[1];
      n.lp_a2 = p.lowpass[2];
      // Every description ramps to its gains over the field's ramp from wherever they stand, and
      // a voice that has not sounded stands at nothing (S112-2): noise has no authored attack to
      // keep, as a clip's has, and a step from silence to broadband noise is a click.
      const f32 inv = 1.0f / static_cast<f32>(field_ramp_frames_);
      for (u32 k = 0; k < k_noise_lanes; ++k) {
        n.target[k] = p.gain[k];
        if (fresh) n.gain[k] = 0.0f;
        n.step[k] = (p.gain[k] - n.gain[k]) * inv;
      }
      n.ramp = field_ramp_frames_;
      return;
    }
    case CommandKind::StrikeNoise: {
      const VoiceState& v = voices_[c.slot];
      if (v.state == k_free || v.generation != c.generation || (v.flags & k_voice_noise) == 0) {
        ++audio_stats_.stale_commands;
        return;
      }
      const StrikePayload& p = c.payload.strike;
      ::engine::audio::strike_noise(noise_[c.slot],
                                    NoiseStrike{p.resonator, p.a, p.b, p.kick, p.life});
      return;
    }
    case CommandKind::Stop: {
      VoiceState& v = voices_[c.slot];
      if (v.state == k_playing && v.generation == c.generation) {
        v.state = k_stopping;
        // The fade is the decoder's ramp to zero, which takes the ramp time from the block it
        // starts in; the slot is freed at the end of the block in which it has run. A voice that
        // has not sounded yet starts at zero and has nothing to fade.
        v.fade = (v.flags & k_voice_fresh) != 0 ? 0u : ramp_frames_;
      } else {
        ++audio_stats_.stale_commands;
      }
      return;
    }
    case CommandKind::SetParams: {
      VoiceState& v = voices_[c.slot];
      if (v.state == k_free || v.generation != c.generation) {
        ++audio_stats_.stale_commands;
        return;
      }
      v.gain = c.payload.params.gain;
      v.pan = c.payload.params.pan;
      v.step = pitch_step(c.payload.params.pitch);
      v.bus = c.bus;
      // Only the loop bit changes: fresh is the audio thread's, and a voice's stream is its Play's.
      v.flags = static_cast<u8>((v.flags & (k_voice_fresh | k_voice_stream | k_voice_noise)) |
                                (c.flags & k_voice_loop));
      return;
    }
    case CommandKind::SetSource: {
      const VoiceState& v = voices_[c.slot];
      if (v.state == k_free || v.generation != c.generation) {
        ++audio_stats_.stale_commands;
        return;
      }
      sources_[c.slot] = unpack(c.payload.source);
      return;
    }
    case CommandKind::SetListener: {
      const ListenerPayload& p = c.payload.listener;
      listener_.position = load3(p.position);
      listener_.right = load3(p.right);
      listener_.up = load3(p.up);
      listener_.forward = load3(p.forward);
      return;
    }
    case CommandKind::SetBusGain: {
      if (c.bus < bus_gain_.size()) {
        bus_gain_[c.bus] = c.payload.bus.gain;
      } else {
        ++audio_stats_.stale_commands;
      }
      return;
    }
    case CommandKind::SetBusFilter: {
      const u8 own = c.bus < bus_own_submix_.size() ? bus_own_submix_[c.bus] : k_no_submix;
      if (own == k_no_submix) {
        ++audio_stats_.stale_commands;
        return;
      }
      // At once, the delays kept: the new poles carry on from the old ones' state. Switched on or
      // off, the delays start from rest, as the shaped-noise voice's low-pass does.
      Submix& m = submixes_[own];
      const BusFilterPayload& p = c.payload.bus_filter;
      if ((m.filter.b0 != 0.0f) != (p.b0 != 0.0f)) {
        for (u32 ch = 0; ch < k_max_layout_channels; ++ch) {
          m.s1[ch] = 0.0f;
          m.s2[ch] = 0.0f;
        }
      }
      m.filter = BusFilter{p.b0, p.a1, p.a2};
      return;
    }
  }
}

void Mixer::render(f32* out, u32 frames) noexcept {
  // Every command queued before this call, and no more than a ring's worth, so a controlling
  // thread writing flat out cannot keep the block from ever starting.
  u32 budget = commands_.capacity();
  Command command;
  u64 applied = 0;
  while (budget > 0 && commands_.try_pop(command)) {
    apply(command);
    ++applied;
    --budget;
  }
  audio_stats_.commands += applied;
  // After the commands took effect: a stolen voice's stream is free to reuse from here on.
  if (applied != 0) applied_.store(audio_stats_.commands, std::memory_order_release);
  if (frames == 0 || out == nullptr) {
    publish(audio_stats_);
    return;
  }

  // Bus gains compose root first: a bus's parent is always an earlier bus, so one forward pass
  // leaves every bus holding the product of the gains on its path to the master.
  // A submix's own gain is not in it: it is applied to the submix's signal, so the path of a bus
  // under one starts again from 1 there (mixer.h, "submixes").
  const u32 buses = static_cast<u32>(bus_gain_.size());
  for (u32 b = 0; b < buses; ++b) {
    const u8 parent = bus_parent_[b];
    bus_effective_[b] =
        bus_own_submix_[b] != k_no_submix
            ? 1.0f
            : (parent == k_no_parent ? bus_gain_[b] : bus_gain_[b] * bus_effective_[parent]);
  }
  // What a submix's signal is multiplied by: its own gain and the plain buses between it and the
  // submix above it (or the master). One that moved starts a ramp from wherever the last one had
  // got to, at this call's first frame, as a voice's gain does in the decode stage.
  for (Submix& m : submixes_) {
    const u8 parent = bus_parent_[m.bus];
    const f32 gain =
        parent == k_no_parent ? bus_gain_[m.bus] : bus_gain_[m.bus] * bus_effective_[parent];
    if (gain == m.gain_target) continue;
    m.gain_start = ramp_gain(m.gain_start, m.gain_target, m.gain_elapsed, ramp_frames_);
    m.gain_target = gain;
    m.gain_elapsed = 0;
  }

  const u32 channels = layout_->channels;
  for (u32 done = 0; done < frames;) {
    const u32 block = frames - done < k_max_block_frames ? frames - done : k_max_block_frames;
    mix_block(out + static_cast<usize>(done) * channels, block);
    done += block;
  }
  publish(audio_stats_);
}

void Mixer::mix_block(f32* out, u32 frames) noexcept {
  const u32 channels = layout_->channels;
  const u32 samples = frames * channels;
  std::memset(out, 0, static_cast<usize>(samples) * sizeof(f32));
  // Every submix's signal starts the block empty; its row is `k_max_block_frames` frames long.
  const usize row = static_cast<usize>(k_max_block_frames) * channels;
  const u32 submix_count = static_cast<u32>(submixes_.size());
  for (u32 m = 0; m < submix_count; ++m)
    std::memset(submix_signal_.data() + m * row, 0, static_cast<usize>(samples) * sizeof(f32));

  // Slot order is the mix order, and float addition is not associative: this order is part of what
  // the determinism test pins.
  u32 playing = 0;
  const u32 voice_count = static_cast<u32>(voices_.size());
  const u32 state_floats = decoder_->state_floats;
  f32* signal = scratch_.data();
  for (u32 s = 0; s < voice_count; ++s) {
    VoiceState& v = voices_[s];
    if (v.state == k_free) continue;

    // 1. The voice loop: the clip at the voice's pitch, before any gain — from the clip itself, or
    //    from the voice's stream (stream.h), which reads the same way.
    bool ended = false;
    if ((v.flags & k_voice_noise) != 0) {
      // A shaped-noise voice (noise_voice.h): its generator and bands, mono, and it never ends.
      render_noise(noise_[s], signal, frames);
    } else if ((v.flags & k_voice_stream) == 0) {
      ended = v.channels == 1 ? read_voice<1>(v, signal, frames) : read_voice<2>(v, signal, frames);
    } else {
      StreamRing& ring = *voice_ring_[s];
      u64 missing = 0;
      ended = v.channels == 1 ? read_stream<1>(v, ring, signal, frames, missing)
                              : read_stream<2>(v, ring, signal, frames, missing);
      if (missing != 0) {
        audio_stats_.underrun_frames += missing;
        ring.underrun_frames.store(ring.underrun_frames.load(std::memory_order_relaxed) + missing,
                                   std::memory_order_relaxed);
      }
    }

    // 2. The level and the source model: the voice's gain, its bus path, and — for a 3D source —
    //    what distance and directivity leave of it (spatial.h, the first seam).
    const SourceSpatial& source = sources_[s];
    const bool two_d = (source.flags & k_source_2d) != 0 || bus_two_d_[v.bus] != 0;
    DecodeInput in;
    in.signal = signal;
    in.frames = frames;
    in.channels = v.channels;
    in.gain = v.state == k_stopping ? 0.0f : v.gain * bus_effective_[v.bus];
    in.ramp_frames = ramp_frames_;
    in.fresh = (v.flags & k_voice_fresh) != 0;
    in.two_d = two_d;
    in.mapping = source.mapping != ChannelMapping::Inherit ? source.mapping : bus_mapping_[v.bus];
    in.pan = v.pan;
    in.source = &source;
    in.listener = &listener_;
    if (!two_d) {
      in.spatial = spatialize(source, listener_);
      in.gain *= in.spatial.attenuation;
      // The air's low-pass by distance (S114): a clip voice's, not a world voice's (those carry
      // their path in their bands and use the `None` model).
      if (air_db_per_m_8k_ > 0.0f && source.distance_model != DistanceModel::None &&
          (v.flags & k_voice_noise) == 0) {
        const Vec3 offset = source.position - listener_.position;
        const f32 a = air_lowpass_coefficient(std::sqrt(dot(offset, offset)), air_db_per_m_8k_,
                                              air_db_per_m_1k_);
        f32* state = air_state_.data() + static_cast<usize>(s) * 2u;
        if (in.fresh) {
          state[0] = 0.0f;
          state[1] = 0.0f;
        }
        const u32 ch = v.channels == 2 ? 2u : 1u;
        for (u32 c = 0; c < ch; ++c) {
          f32 y = state[c];
          for (u32 f = 0; f < frames; ++f) {
            f32& x = signal[static_cast<usize>(f) * ch + c];
            y = y + a * (x - y);
            x = y;
          }
          state[c] = y;
        }
      }
    }

    // 3. The decode stage: the one place that knows the layout (decoder.h, the second seam) —
    //    into the mix, or into the submix the voice's bus is under.
    const u8 target = bus_target_[v.bus];
    decoder_->decode(in, *layout_, decoder_state_.data() + static_cast<usize>(s) * state_floats,
                     target == k_no_submix ? out : submix_signal_.data() + target * row);

    v.flags = static_cast<u8>(v.flags & ~k_voice_fresh);
    bool faded = false;
    if (v.state == k_stopping) {
      v.fade -= frames < v.fade ? frames : v.fade;
      faded = v.fade == 0;
    }
    if (ended || faded) {
      v.state = k_free;
      if (!events_.try_push(VoiceEvent{s, v.generation})) ++audio_stats_.events_dropped;
    } else {
      ++playing;
    }
  }

  // The submixes, from the highest bus down, so a child is whole before its parent reads it: the
  // filter over the sum, then the submix's gain into the submix above it or the mix. The order is
  // fixed, and float addition is not associative: it is part of what the determinism test pins.
  const u32 ramp = ramp_frames_ != 0 ? ramp_frames_ : 1u;
  for (u32 index = submix_count; index-- > 0;) {
    Submix& m = submixes_[index];
    f32* signal_m = submix_signal_.data() + index * row;
    if (m.filter.b0 != 0.0f) {
      for (u32 c = 0; c < channels; ++c)
        bus_filter_run(m.filter, signal_m + c, channels, frames, m.s1[c], m.s2[c]);
    }
    f32* dest = m.parent == k_no_submix ? out : submix_signal_.data() + m.parent * row;
    // Ramp frames elapsed + 1 .. ramp - 1 are on the ramp; frame `ramp` and after are the target.
    u32 ramped = 0;
    if (m.gain_elapsed + 1u < ramp) {
      ramped = ramp - 1u - m.gain_elapsed;
      if (ramped > frames) ramped = frames;
      const f32 step = (m.gain_target - m.gain_start) / static_cast<f32>(ramp);
      for (u32 i = 0; i < ramped; ++i) {
        const f32 gain = m.gain_start + step * static_cast<f32>(m.gain_elapsed + i + 1u);
        for (u32 c = 0; c < channels; ++c)
          dest[i * channels + c] += signal_m[i * channels + c] * gain;
      }
    }
    const f32 gain = m.gain_target;
    for (u32 i = ramped * channels; i < samples; ++i)
      dest[i] += signal_m[i] * gain;
    m.gain_elapsed = ramp - m.gain_elapsed > frames ? m.gain_elapsed + frames : ramp;
  }

  // The master's policy: a hard clip at full scale, counted, and — when the game asks for it — a
  // look-ahead limiter in front of it that keeps the clip from firing (docs/subsystems/audio.md,
  // "The master"). The limiter is off by default: it hides a mix that is too hot, where the
  // counter says so, and it delays every sound by its look-ahead.
  f32 peak = 0.0f;
  u64 clipped = 0;
  if (limiter_.enabled()) {
    for (u32 i = 0; i < samples; ++i) {
      const f32 magnitude = std::fabs(out[i]);
      peak = magnitude > peak ? magnitude : peak;
    }
    limiter_.process(out, frames, peak);
    audio_stats_.limited_frames = limiter_.limited_frames();
    audio_stats_.limiter_gain = limiter_.last_gain();
    for (u32 i = 0; i < samples; ++i) {
      const f32 x = out[i];
      clipped += std::fabs(x) > 1.0f ? 1u : 0u;
      out[i] = x < -1.0f ? -1.0f : (x > 1.0f ? 1.0f : x);
    }
  } else {
    for (u32 i = 0; i < samples; ++i) {
      const f32 x = out[i];
      const f32 magnitude = std::fabs(x);
      peak = magnitude > peak ? magnitude : peak;
      clipped += magnitude > 1.0f ? 1u : 0u;
      out[i] = x < -1.0f ? -1.0f : (x > 1.0f ? 1.0f : x);
    }
  }

  ++audio_stats_.blocks;
  audio_stats_.frames += frames;
  audio_stats_.clipped_samples += clipped;
  audio_stats_.voices_playing = playing;
  if (playing > audio_stats_.voices_peak) audio_stats_.voices_peak = playing;
  audio_stats_.peak = peak;
}

}  // namespace engine::audio
