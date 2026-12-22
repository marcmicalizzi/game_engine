#pragma once

// The mixer: a fixed pool of voices — each one a source, an object with a spatial block — a bus
// tree whose master declares its speaker layout, one isolated decode stage from sources to that
// layout, a hard clip, and the two queues that are the only way in and out
// (docs/subsystems/audio.md).
//
// ---- the pipeline, per block --------------------------------------------------------------------
//
//   commands -> for each voice, in slot order:
//                 read the clip at the voice's pitch into a scratch signal   (the voice loop)
//                 gain x bus path x source model's attenuation               (spatial.h)
//                 decode stage: signal + SpatialParams -> layout channels    (decoder.h),
//                   into its bus's submix when the bus is under one, else into the mix
//            -> for each submix, highest bus first: low-pass (when it has one) -> its gain ->
//                 its parent submix, or the mix                              ("submixes" below)
//            -> master: look-ahead limiter (off by default, limiter.h) -> hard clip -> out
//
// Nothing before the decode stage knows the layout. That is the owner's direction for audio
// (docs/plan/05-simulation.md §5.11, "Direction note, 2026-09-24"): an object-based sound stage,
// decoded last, so that a VBAP, ambisonic, platform-object or binaural decoder replaces one table
// and touches nothing here.
//
// ---- two threads, two halves --------------------------------------------------------------------
//
// **The controlling thread** — the simulation tick, or whatever single thread drives audio — owns
// the top half of this class: it allocates voices from the pool, turns every request into a
// `Command` on a single-producer single-consumer ring, and drains `VoiceEvent`s from a second ring
// to learn which voices have ended. Exactly one thread at a time may call these; calls from
// successive threads are fine when something (a tick boundary, a join) orders them.
//
// **The audio thread** — the device's callback, or the caller's own thread under the null backend
// — owns `render()`. It applies every queued command, mixes, decodes, clips, posts ended-voice
// events and publishes a stats snapshot through a seqlock. It **allocates nothing, takes no lock,
// and logs nothing**: every buffer it touches was sized in the constructor, and both rings are
// wait-free. The tests hold it to that with a counting allocator and a counting log sink.
//
// ---- the voice policy --------------------------------------------------------------------------
//
// A play takes a free voice if there is one. With none free it **steals** the voice that matters
// least among those it may take: a voice already stopping first (it is fading out anyway),
// otherwise the lowest priority, the oldest among equals. A one-shot may take a voice of lower or
// equal priority, so the newest of a burst of equal-priority sounds is always heard — the usual
// answer for footsteps and gunfire; a loop only a lower one, because loops of equal priority taking
// the pool from each other would trade voices on every retry for as long as they outnumber it. If
// nothing is takeable the play is **refused**: `play()` returns a null handle and
// `ControlStats::refused_pool` counts it.
//
// ---- determinism -------------------------------------------------------------------------------
//
// For a given clip set, **a given layout and decoder**, a given ramp time, and a given sequence of
// commands and the frames they are applied at, the output is the same bytes on every run, compiler
// and C library: voices are mixed in slot order, every operation is IEEE-754 arithmetic with
// contraction off (ADR-0035), the playhead is 32.32 fixed point, and nothing on the audio thread
// calls a transcendental function. The test pins a hash of a scripted mix per layout. How the
// frames between two commands are divided into `render()` calls does not matter — a ramp is a time,
// not a block, so a device with a 256-frame period and one with a 4096-frame period mix the same
// commands at the same frames to the same bytes, and the test renders the session in uneven calls
// to hold it to that. Which frame a command lands on on a live device depends on when the device
// asked for its block, and that is not claimed.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/audio/clip_store.h>
#include <domain/audio/commands.h>
#include <domain/audio/decoder.h>
#include <domain/audio/format.h>
#include <domain/audio/limiter.h>
#include <domain/audio/noise_voice.h>
#include <domain/audio/spatial.h>
#include <domain/audio/spsc_queue.h>
#include <domain/audio/stream.h>

#include <atomic>
#include <memory>
#include <schemas/audio.h>
#include <span>

namespace engine::audio {

struct Stream;  // src/stream.h: a ring and the fill that keeps it ahead of its voice

// ---- buses --------------------------------------------------------------------------------------

inline constexpr u8 k_no_parent = 0xFFu;

// The default tree: 0 master, and four category buses under it.
inline constexpr u8 k_bus_master = 0;
inline constexpr u8 k_bus_music = 1;
inline constexpr u8 k_bus_sfx = 2;
inline constexpr u8 k_bus_voice = 3;
inline constexpr u8 k_bus_ambient = 4;

// ---- submixes and the bus filter (roadmap S41, stage 1)
// ------------------------------------------
//
// A bus is a gain by default: it has no signal, and its gain is a factor in every voice's level
// (the product down its path to the master), ramped by the decode stage. A bus declared a
// **submix** has a signal of its own, in the layout's channels: every voice on it, or on a plain
// bus below it, is decoded into the submix's buffer instead of the mix, at the voice's gain times
// the plain buses between the two; child submixes are added to it; then the submix's filter runs
// over the sum, its own gain times the plain buses between it and the submix above it is applied
// (ramped over `ramp_frames`, as every gain is), and the result is added to the nearest submix
// above it, or to the mix. **The order is fixed**: every
// voice in slot order, then the submixes from the highest bus index down, so a child is whole
// before its parent reads it (a bus's parent is an earlier bus) and the float sums are the same
// on every run. A tree with no submix takes none of this path and mixes the bytes it always did.
//
// **The filter** is one second-order Butterworth low-pass a submix, the form the shaped-noise
// voice's low-pass has (noise_voice.h): H(z) = b0 (1 + z^-1)^2 / (1 + a1 z^-1 + a2 z^-2), the
// bilinear transform of 1 / (s^2 + sqrt(2) s + 1) warped so its corner lands on w = 2 pi fc / fs:
//   alpha = sin w / sqrt 2, a1 = -2 cos w / (1 + alpha), a2 = (1 - alpha) / (1 + alpha),
//   b0 = (1 + a1 + a2) / 4  [ = (1 - cos w) / 2 / (1 + alpha) before a1 and a2 are rounded ].
// Its magnitude is 1 / sqrt(1 + (tan(w' / 2) / tan(w / 2))^4) at w': 1 at DC, -3.01 dB at the
// corner, 12 dB an octave above it, zero at half the rate. `b0` 0 is no filter.
struct BusFilter {
  f32 b0 = 0.0f;
  f32 a1 = 0.0f;
  f32 a2 = 0.0f;
};

// The corner is held inside these: below 20 Hz the f32 poles sit closer to z = 1 than their
// rounding, and above 20 kHz the corner is at the edge of the band the mix rate carries.
inline constexpr f32 k_bus_lowpass_min_hz = 20.0f;
inline constexpr f32 k_bus_lowpass_max_hz = 20000.0f;

// The low-pass at `corner_hz` (held inside the two above; not finite is the top). Computed in f64
// with the sine and cosine of w / 2 by their series (+, x and / in one order: no C library call,
// so the same corner is the same coefficients on every toolchain), a1 and a2 rounded to f32, and
// b0 then taken from the rounded pair, so the filter's gain at DC is 1 to b0's own rounding
// whatever the poles' rounding did (at 20 Hz 1 + a1 + a2 is 7e-6, fifty f32 steps of a1).
BusFilter bus_lowpass(f32 corner_hz) noexcept;

// One channel of a block through a `BusFilter`, in place: `count` samples `stride` apart, the two
// delays in and out through `s1` and `s2`. Transposed direct form II, a multiply and an add or a
// subtract at a time in f32 (no fused multiply-add, ADR-0035). **A delay under 1e-30 in magnitude
// is set to zero**, every frame: a low-pass whose input has stopped decays for ever, and without
// that its delays spend thousands of frames in the denormal range, where arithmetic is an order
// of magnitude slower on the audio thread; the rule is part of the filter's definition, applied
// per frame, so the bytes do not depend on how frames are divided into blocks. The mixer's
// submix pass; public so the cases and the bench run it alone.
void bus_filter_run(const BusFilter& filter, f32* samples, u32 stride, u32 count, f32& s1,
                    f32& s2) noexcept;

inline constexpr u8 k_no_submix = 0xFFu;

// The audio thread's record of one submix: where its gain's ramp started, where it is heading and
// how far it has got (the decode stage's ramp, decoder.cpp: frame k of `ramp` is at start +
// (target - start) / ramp * k, and the target itself from frame `ramp` on), its filter and the
// filter's two delays for every channel of the widest layout, the bus it is and the submix it
// feeds. Two cache lines, walked once a block; its signal is a row of the mixer's one buffer.
// Public so the size table can pin it; nothing outside the mixer reads or writes one.
struct alignas(64) Submix {
  f32 gain_start = 1.0f;
  f32 gain_target = 1.0f;
  u32 gain_elapsed = 0;
  BusFilter filter{};
  f32 s1[k_max_layout_channels] = {};
  f32 s2[k_max_layout_channels] = {};
  u8 bus = 0;
  u8 parent = k_no_submix;  // the submix this one is added to, or none: the mix
  u8 reserved[2] = {};
};

struct BusDesc {
  const char* name = "";
  // An earlier bus. Only bus 0, the master, has none; every other bus must name one below it,
  // which is what lets a single forward pass compose the gains.
  u8 parent = k_no_parent;
  f32 gain = 1.0f;
  // Every source on this bus is 2D — non-diegetic — whatever its own flag says. The default tree's
  // music bus is; a game that wants diegetic music (a radio in the room) plays it on sfx.
  bool two_d = false;
  // How a 2D source on this bus maps onto the layout when the source itself says `Inherit`.
  ChannelMapping mapping = ChannelMapping::FrontPair;
  // A submix (above): the bus has a signal of its own, its gain is applied to that signal, and it
  // can carry a filter. False, the default, is a gain in its voices' levels and nothing more.
  bool submix = false;
  // The submix's filter at the start (`set_bus_filter` moves it). A filter on a bus that is not a
  // submix, or one whose poles are not stable, is a malformed tree.
  BusFilter filter{};
};

// master <- {music (2D), sfx, voice, ambient}.
std::span<const BusDesc> default_buses() noexcept;

// Whether the master's limiter runs: as the tunable says, or forced either way.
enum class LimiterMode : u8 { Default = 0, Off, On };

// ---- configuration and requests -----------------------------------------------------------------

struct MixerConfig {
  // Voices in the pool. 0 reads the `audio.voices` tunable (64).
  u32 voices = 0;
  // Commands the ring holds. 0 reads `audio.command_queue` (1024).
  u32 command_capacity = 0;
  // Frames a gain or pan change takes to reach its target, and a stop to fade out. 0 reads
  // `audio.ramp_ms` (10 ms: 480 frames). A time, never the block size.
  u32 ramp_frames = 0;
  // The master's look-ahead limiter (limiter.h). `Default` reads `audio.limiter` (off).
  LimiterMode limiter = LimiterMode::Default;
  // Its ceiling, linear in (0, 1]. 0 reads `audio.limiter.threshold_db` (-1 dBFS) through the C
  // library's pow; a caller that pins limited output passes the linear value instead.
  f32 limiter_ceiling = 0.0f;
  // Its release, in frames. 0 reads `audio.limiter.release_ms` (100 ms).
  u32 limiter_release_frames = 0;
  // What the master feeds. Chosen by the caller from the device's own layout or from the
  // `audio.layout` setting (device.h, `resolve_layout`); `Unknown` is refused in favour of stereo,
  // with a log line.
  ChannelLayout layout = ChannelLayout::Stereo;
  // The decode stage. One that does not support `layout` is replaced by the stereo panner, with a
  // log line.
  const Decoder* decoder = &k_stereo_panner;
  // The tree. Empty is `default_buses()`. A malformed tree (a parent that is not an earlier bus, a
  // gain that is not finite, more than 255 buses, a filter on a bus that is not a submix) is
  // replaced by the default one, with a log line.
  std::span<const BusDesc> buses;
  // Streams: how many streamed voices can play at once (0 reads `audio.streams`, 16), the frames
  // each one's ring holds (0 reads `audio.stream_ring_ms`, 500 ms) and how far ahead of its voice a
  // stream is kept (0 reads `audio.stream_fill_ms`, 250 ms; clamped below the ring).
  u32 streams = 0;
  u32 stream_ring_frames = 0;
  u32 stream_fill_frames = 0;
  // Frames a shaped-noise voice's band gains take to reach a `set_noise`'s (noise_voice.h). 0 reads
  // `audio.field_ramp_ms` (50 ms: three ticks at 60 a second, since a world field is described
  // again every tick and a 10 ms ramp would stair-step it).
  u32 field_ramp_frames = 0;
  // **The air's low-pass by distance on clip voices** (S114; world_sound.md, "Distance"): the air's
  // absorption at 8 kHz in dB a metre (ISO 9613-1 at the host's air: 0.0776 at 20 degC and 70 %).
  // A 3D voice whose distance model is not `None` passes a one-pole low-pass whose loss at 8 kHz
  // is the air's over its distance, its corner held where its loss at 1 kHz is the air's at 1 kHz
  // (`air_db_per_m_1k`, 0.00498 at the same air) once the 8 kHz fit would take more there
  // (`air_lowpass_coefficient`). 0, the default, filters nothing and leaves every byte as it was.
  f32 air_db_per_m_8k = 0.0f;
  f32 air_db_per_m_1k = 0.0f;
};

// The one-pole's coefficient `a` of y += a (x - y) for a voice `distance_m` (r) away, a = 1 -
// e^(-2 pi fc / 48000) for the corner fc = max(fc8, fc1) (S114; world_sound.md, "Distance"):
//   fc8 = 8000 / sqrt(10^(r a8 / 10) - 1), where the one-pole's loss at 8 kHz,
//         10 log10(1 + (8000 / fc)^2), is the air's, r a8 (`air_db_per_m_8k`);
//   fc1 = 1000 / sqrt(10^(r a1 / 10) - 1), where its loss at 1 kHz is the air's there, r a1
//         (`air_db_per_m_1k`; no floor when 0).
// One pole cannot follow the air's slope, which rises about as f^2 at these frequencies against the
// pole's 6 dB an octave: fitted at 8 kHz alone it takes far more than the air in the middle beyond
// about 125 m at 20 degC and 70 % (20.8 dB at 1 kHz at 500 m against the air's 2.5), so past that
// the corner is held at fc1, a far clip keeps its middle, and its top loses less than the air would
// take (16.6 dB at 8 kHz at 500 m against 38.8). 1 (nothing taken) at no loss. `+ - * /`, a
// correctly rounded square root and ldexp only, so it is the same bits on every toolchain.
f32 air_lowpass_coefficient(f32 distance_m, f32 air_db_per_m_8k, f32 air_db_per_m_1k) noexcept;

// A shaped-noise voice's start (noise_voice.h): it loops until stopped, and is a source like a
// clip's, with a gain, a bus, a priority and a spatial block.
struct NoisePlayParams {
  NoiseParams noise;
  f32 gain = 1.0f;  // linear, >= 0, over the bands' own gains
  f32 pan = 0.0f;   // 2D sources: -1 left .. +1 right
  u8 bus = k_bus_ambient;
  u8 priority = 64;
  SourceSpatial source;
};

struct PlayParams {
  ClipHandle clip;
  f32 gain = 1.0f;   // linear, >= 0
  f32 pitch = 1.0f;  // playback rate: 2 is an octave up; [1/64, 64]
  f32 pan = 0.0f;    // 2D sources: -1 left .. +1 right
  u8 bus = k_bus_sfx;
  u8 priority = 128;  // higher outranks lower when the pool is full
  bool loop = false;
  u32 start_frame = 0;  // wraps into the clip
  SourceSpatial source;
};

struct VoiceParams {
  f32 gain = 1.0f;
  f32 pitch = 1.0f;
  f32 pan = 0.0f;
  u8 bus = k_bus_sfx;
  bool loop = false;
};

// What the controlling thread did, counted where it did it. Plain integers: one thread.
struct ControlStats {
  u64 plays = 0;           // voices started, including steals
  u64 steals = 0;          // plays that took a live voice
  u64 refused_pool = 0;    // every voice outranked the new sound
  u64 refused_clip = 0;    // the clip was not Ready
  u64 refused_params = 0;  // a non-finite or out-of-range parameter, or an unknown bus
  u64 queue_full = 0;      // a command the ring had no room for (a stop is retried, see update())
  u64 refused_stream = 0;  // a streamed clip with every stream playing
  u64 stops = 0;
  u64 params = 0;
  u64 sources = 0;
  u64 listeners = 0;
  u64 bus_gains = 0;
  u64 bus_filters = 0;       // `set_bus_filter` commands sent (S41)
  u64 events = 0;            // ended-voice events drained
  u64 stream_plays = 0;      // of `plays`, the voices that play a stream
  u64 stream_fills = 0;      // fills scheduled (or run inline, with no job system)
  u64 stream_underruns = 0;  // streamed voices that ran dry at least once, each logged once
  u64 noise_plays = 0;       // of `plays`, shaped-noise voices (S112)
  u64 noise_sets = 0;        // `set_noise` commands sent
  u64 noise_strikes = 0;     // `strike_noise` commands sent (S113)
};

// What the audio thread did, as of the last block it finished. Read with `Mixer::stats()` from any
// thread; the snapshot is consistent (a seqlock), never torn.
struct MixerStats {
  u64 blocks = 0;           // blocks mixed: a render() call is ceil(frames / k_max_block_frames)
  u64 frames = 0;           // frames mixed
  u64 commands = 0;         // commands applied
  u64 stale_commands = 0;   // commands naming a voice that had already ended
  u64 clipped_samples = 0;  // output samples the master's hard clip changed
  u64 events_dropped = 0;   // ended-voice events the ring refused; sized so it never happens
  u64 limited_frames = 0;   // frames the limiter turned down; 0 while it is off
  // Frames of silence streamed voices played because their stream had not decoded that far: the
  // underruns. A stream that has not decoded its first frame yet is starting, not starving, and
  // is not counted.
  u64 underrun_frames = 0;
  u32 voices_playing = 0;   // after the last block
  u32 voices_peak = 0;      // most voices playing at the end of any block
  f32 peak = 0.0f;          // largest |sample| of the last block, before the limiter and the clip
  f32 limiter_gain = 1.0f;  // the limiter's lowest gain in the last block: 1 when it did nothing
};

// ---- the two records of one voice ---------------------------------------------------------------
//
// Public so the size table can pin them (ADR-0019); nothing outside the mixer reads or writes one.

// The audio thread's voice: the part of a source the voice loop reads every block, all of it, so
// it is one record rather than columns — 48 bytes, and the default pool of 64 is 3 KB, resident in
// L1 for the block. The spatial block (56 bytes) is a parallel array read once per block by the
// source model, and the decode stage's gains are the decoder's own state.
struct VoiceState {
  const f32* samples = nullptr;  // the clip, interleaved, `channels` per frame
  u64 position = 0;              // 32.32 fixed-point frames into the clip
  u64 step = 0;                  // 32.32 frames advanced per output frame: the pitch
  u32 frames = 0;                // clip length
  u32 generation = 0;
  f32 gain = 1.0f;
  f32 pan = 0.0f;
  u32 fade = 0;  // a stopping voice: frames of its fade still to mix before the slot is freed
  u8 state = 0;  // free, playing, stopping
  u8 channels = 0;
  u8 bus = 0;
  u8 flags = 0;  // k_voice_* plus the mixer's private "fresh" bit
};

// The controlling thread's record of the same slot: enough to allocate, steal and address it.
struct VoiceSlot {
  u64 sequence = 0;  // play order, for "oldest"
  u32 generation = 0;
  u8 state = 0;  // free, live, stopping
  u8 priority = 0;
  u8 stop_pending = 0;  // a stop the ring refused; update() re-sends it
  u8 reserved = 0;
};

class Mixer {
 public:
  // The largest block the voice loop fills at once. `render()` takes any frame count and works
  // through a longer one in blocks of this size; commands are applied once, at the start of the
  // call. A block boundary is invisible in the output: a ramp that crosses one carries on where it
  // was. 1024 frames is 21 ms.
  static constexpr u32 k_max_block_frames = 1024;

  // `clips` must outlive the mixer; a voice holds a pointer into one of its clips. The mixer tells
  // the store which clips its voices hold (`ClipStore::retain`/`release`), so that the store's
  // budget never evicts one a voice is reading, and takes the store's finished decodes in
  // `update()`.
  explicit Mixer(ClipStore& clips, const MixerConfig& config = {});
  // Releases every clip its voices still hold. Close any `Output` that renders this mixer first.
  ~Mixer();
  ENGINE_NON_COPYABLE(Mixer);

  // ---- the controlling thread -----------------------------------------------------------------

  // Starts a voice. Null when refused: the clip is not Ready, a parameter is out of range, every
  // voice outranks it, or the ring is full. `ControlStats` says which.
  VoiceHandle play(const PlayParams& params) noexcept;
  // Fades the voice out over the ramp time (`ramp_frames()`) and frees it. False for a voice that
  // is not live.
  bool stop(VoiceHandle voice) noexcept;
  bool set_params(VoiceHandle voice, const VoiceParams& params) noexcept;
  // Replaces the voice's whole spatial block.
  bool set_source(VoiceHandle voice, const SourceSpatial& source) noexcept;
  bool set_listener(const Listener& listener) noexcept;
  bool set_bus_gain(u8 bus, f32 gain) noexcept;
  // A submix's filter (`bus_lowpass(hz)`, or `BusFilter{}` for none), from the audio thread's next
  // call on. **It moves at once**, its delays kept (switched on or off they start from rest): a
  // corner moved a little a tick is a sweep, a large step is heard as one. False, and counted in
  // `refused_params`, for a bus that is not a submix or a filter whose poles are not stable.
  bool set_bus_filter(u8 bus, const BusFilter& filter) noexcept;
  // **A shaped-noise voice** (noise_voice.h; S112): a Play of the noise kind and its first
  // `SetNoise`, pushed together so the audio thread applies both before the voice's first block,
  // which starts at its full description. It takes a slot by the voice policy as a looping play
  // does. Null when refused (a parameter not finite or negative, an unknown bus, the pool, the
  // ring).
  VoiceHandle play_noise(const NoisePlayParams& params) noexcept;
  // The voice's seed is kept; its gains ramp to these over `field_ramp_frames()` and its movable
  // band takes these coefficients at once. False for a voice that is not live or a value that is
  // not finite.
  bool set_noise(VoiceHandle voice, const NoiseParams& params) noexcept;
  // One of a live shaped-noise voice's resonators struck (S113; noise_voice.h, `noise_strike`):
  // applied at the start of the audio thread's next block. False for a voice that is not live or a
  // full ring (the strike is lost: a bubble, not a state).
  bool strike_noise(VoiceHandle voice, const NoiseStrike& strike) noexcept;
  u32 field_ramp_frames() const noexcept { return field_ramp_frames_; }

  // Drains the ended-voice events, freeing their slots and releasing their clips, and re-sends any
  // stop the ring refused earlier; releases a stolen voice's clip once the audio thread has applied
  // the steal; takes the clip store's finished decodes (`ClipStore::update`); tops up every stream
  // that has less than the fill-ahead decoded (a fill job each, on the clip store's Efficiency
  // pool), frees the streams whose voices have ended, and logs a streamed voice's first underrun.
  // Call once per tick. Returns the events drained.
  u32 update() noexcept;

  // Blocks until no stream fill is in flight. Tests and load screens; never the tick.
  void wait_streams() noexcept;
  u32 stream_count() const noexcept { return stream_count_; }
  // Streams a voice holds, or that are waiting for their last fill to land before they are free.
  u32 streams_in_use() const noexcept { return streams_in_use_; }
  u32 stream_ring_frames() const noexcept { return ring_frames_; }
  u32 stream_fill_frames() const noexcept { return fill_frames_; }

  // The controlling thread's view: started and not yet reported ended. A voice may have gone
  // silent on the audio thread already; it is live here until `update()` reads its event.
  bool is_live(VoiceHandle voice) const noexcept;
  u32 live_voices() const noexcept { return live_; }
  u32 voice_count() const noexcept { return static_cast<u32>(slots_.size()); }
  u32 bus_count() const noexcept { return static_cast<u32>(bus_parent_.size()); }
  f32 bus_gain(u8 bus) const noexcept;
  // Whether every source on `bus` is 2D. Fixed at construction, so any thread may ask.
  bool bus_is_2d(u8 bus) const noexcept { return bus < bus_count() && bus_two_d_[bus] != 0; }
  // Whether `bus` is a submix, and how many there are. Fixed at construction, so any thread may
  // ask.
  bool bus_is_submix(u8 bus) const noexcept {
    return bus < bus_count() && bus_own_submix_[bus] != k_no_submix;
  }
  u32 submix_count() const noexcept { return static_cast<u32>(submixes_.size()); }
  u32 command_capacity() const noexcept { return commands_.capacity(); }
  const ControlStats& control_stats() const noexcept { return control_; }
  const ClipStore& clips() const noexcept { return *clips_; }

  // ---- any thread ------------------------------------------------------------------------------

  // The declared layout and the decoder feeding it, fixed at construction.
  ChannelLayout layout() const noexcept { return layout_->layout; }
  u32 channels() const noexcept { return layout_->channels; }
  const Decoder& decoder() const noexcept { return *decoder_; }
  // Frames a change takes to arrive and a stop to fade, fixed at construction.
  u32 ramp_frames() const noexcept { return ramp_frames_; }
  // The master's limiter as configured (whether it runs, its ceiling and release), fixed at
  // construction. Read its counters through `stats()`, not here: the audio thread writes them.
  bool limiter_enabled() const noexcept { return limiter_.enabled(); }
  f32 limiter_ceiling() const noexcept { return limiter_.ceiling(); }
  // Frames between a command's effect entering the mix and leaving the master: the limiter's
  // look-ahead when it runs, 0 otherwise.
  u32 latency_frames() const noexcept { return limiter_.latency_frames(); }
  MixerStats stats() const noexcept;

  // ---- the audio thread ------------------------------------------------------------------------

  // Applies the queued commands and mixes `frames` frames of the declared layout, interleaved,
  // into `out` — `frames * channels()` floats — overwriting it. `frames == 0` applies commands and
  // publishes stats without mixing, and `out` may then be null. Parameter changes take effect at
  // the start of the call and ramp linearly to their targets over `ramp_frames()`, however the
  // frames are divided into calls; a new voice starts at its full level.
  void render(f32* out, u32 frames) noexcept;

 private:
  bool push(const Command& command) noexcept;
  u32 choose_slot(u8 priority, bool loop, bool& stole) const noexcept;
  u32 free_stream() const noexcept;
  void schedule_fill(Stream& stream) noexcept;
  void service_streams() noexcept;
  void release_stolen(u64 applied) noexcept;
  void apply(const Command& command) noexcept;
  void mix_block(f32* out, u32 frames) noexcept;
  void publish(const MixerStats& stats) noexcept;

  // A clip a stolen voice still holds, until the audio thread has applied command `sequence`.
  struct Stolen {
    u64 sequence = 0;
    u32 clip = 0;
  };

  ClipStore* clips_;
  const LayoutInfo* layout_;
  const Decoder* decoder_;
  u32 ramp_frames_;
  u32 field_ramp_frames_;

  // ---- controlling thread
  Vector<VoiceSlot> slots_;
  Vector<u32> slot_stream_;  // the stream the slot's current voice reads, or k_no_stream
  Vector<u32> slot_clip_;    // the clip the slot's current voice holds, or ClipHandle::k_invalid
  // Stolen voices' clips in the order they were stolen, a ring: at most one per command in the
  // ring plus the play that is pushing one, so it is sized once, at construction.
  Vector<Stolen> stolen_;
  u32 stolen_head_ = 0;
  u32 stolen_count_ = 0;
  Vector<f32> bus_gain_control_;
  ControlStats control_;
  u64 sequence_ = 0;
  u64 pushed_ = 0;  // commands pushed: a command's sequence number is this, after its push
  u32 live_ = 0;
  u32 streams_in_use_ = 0;
  bool pending_stops_ = false;

  // ---- streams: records fixed at construction, rings allocated at first use (stream.h)
  std::unique_ptr<Stream[]> streams_;
  u32 stream_count_ = 0;
  u32 ring_frames_ = 0;
  u32 fill_frames_ = 0;

  // ---- shared: the two rings, the count of commands applied, and the stats seqlock
  SpscQueue<Command> commands_;
  SpscQueue<VoiceEvent> events_;
  // Commands the audio thread has applied, stored with release after it applied them: a command
  // whose sequence number is at most this has taken effect, which is when a stolen voice's
  // stream is no longer read.
  alignas(64) std::atomic<u64> applied_{0};
  alignas(64) std::atomic<u64> stats_sequence_{0};
  std::atomic<u64> stats_words_[11];

  // ---- audio thread
  alignas(64) Vector<VoiceState> voices_;
  Vector<StreamRing*> voice_ring_;  // a streamed voice's ring, by slot
  Vector<SourceSpatial> sources_;
  Vector<NoiseState> noise_;   // a shaped-noise voice's state, by slot (noise_voice.h)
  Vector<f32> decoder_state_;  // voices x decoder_->state_floats
  Vector<f32> air_state_;      // the air's low-pass, two channels a voice (S114)
  f32 air_db_per_m_8k_ = 0.0f;
  f32 air_db_per_m_1k_ = 0.0f;
  Vector<f32> scratch_;  // one voice's signal for one block: k_max_block_frames x 2
  Vector<u8> bus_parent_;
  Vector<f32> bus_gain_;
  Vector<f32> bus_effective_;
  Vector<u8> bus_two_d_;
  Vector<ChannelMapping> bus_mapping_;
  // Submixes (S41): the submix a bus is (or none), the submix a voice on the bus is decoded into
  // (or none: the mix), the records in bus order, and their signals, one row of
  // `k_max_block_frames` frames of the layout each. All sized at construction; empty for a tree
  // with no submix, which then mixes exactly as it did before there were any.
  Vector<u8> bus_own_submix_;
  Vector<u8> bus_target_;
  Vector<Submix> submixes_;
  Vector<f32> submix_signal_;
  ListenerBasis listener_;
  Limiter limiter_;
  MixerStats audio_stats_;
};

// A stable 64-bit summary of a mix: its layout and its samples, by their bits. What the
// determinism test pins — the layout is part of it, because the same session decoded to two
// layouts is two different outputs.
u64 hash_mix(ChannelLayout layout, std::span<const f32> samples) noexcept;

}  // namespace engine::audio
