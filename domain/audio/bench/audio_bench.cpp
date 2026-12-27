// What a voice costs the audio thread (docs/subsystems/audio.md, "Performance notes"): one 10 ms
// block (480 frames) per iteration, N voices playing, so the median divided by N is the cost of one
// voice for one block — the number a voice budget is set from. Items are voices, so "items per
// second" is voice-blocks per second.
//
//   audio.mix.3d       mono clips at assorted pitches, positioned around the listener: the voice
//                      loop's interpolating path, the source model and the stereo panner
//   audio.mix.2d       stereo clips at pitch 1, 2D on the music bus: the voice loop's cheapest path
//   audio.mix.3d_51    the first, declared 5.1: what a wider layout's stride costs the panner
//   audio.mix.3d_turning
//                      the first, with the listener turning a little every block, so every voice
//                      has a pan change in flight every block: the fixed-time ramp's price, where
//                      the rows above are its fast path (the plain multiply-add)
//   audio.mix.3d_limiter_idle
//                      the first, with the master's limiter on and the mix a quarter of its level:
//                      the limiter at rest, which only delays the block
//   audio.mix.3d_limited
//                      the first, with the limiter on and the master bus at 4x: its per-frame path
//                      on every frame, the worst it costs
//   audio.mix.3d_distinct
//                      the first with a clip of its own for every voice — 64 clips, 12 MB, where
//                      the rows above share one clip that stays in L2: what memory costs a voice,
//                      apart from its arithmetic
//   audio.mix.3d_submix
//                      the first with every voice through one submix (S41): the clear of its
//                      signal and the fold of it, once a block whatever the voices
//   audio.mix.3d_submix_lowpass
//                      the same with a 2 kHz low-pass on the submix
//   audio.mix.3d_714, audio.mix.3d_submix_lowpass_714
//                      the first and the last of those declared 7.1.4: the fold and the low-pass
//                      over twelve channels are the difference between the two
//   audio.mix.noise    shaped-noise voices (noise_voice.h; S112) positioned around the listener,
//                      every lane sounding and a ramp in flight: what a world voice costs
//   audio.mix.noise_struck  the same with every voice's four resonators ringing (S113): a
//                      trickle's bubbles at their most
//   audio.mix.stream   the first with every voice streamed: the callback reading each voice's ring
//                      instead of its clip. The fills run between blocks with the clock stopped,
//                      so the row is the audio thread's cost alone, beside `audio.mix.3d`'s
//
// The decoders beside each other (S40), 64 sources round and above the listener on 7.1.4, the same
// sources through each, so the difference between the rows is the decoder's:
//
//   audio.decode.stereo_714
//                      the stereo panner, which feeds the front pair whatever the layout
//   audio.decode.vbap_714
//                      the vector-base panner, the sources and the listener at rest: the solve
//                      every block, and up to three speakers a source (all of the ring below it)
//   audio.decode.stereo_714_turning, audio.decode.vbap_714_turning
//                      the same with the listener turning a little every block, so every source has
//                      a ramp in flight and some cross from span to span
//
// The clips are a second long and loop, so the pool is full for every block measured.
//
// And the other half of a stream, the decode job (docs/subsystems/audio.md, "Streaming"): one
// iteration is one fill of the default fill-ahead, 250 ms (12,000 frames of stereo), which is what
// a streaming voice asks of the Efficiency pool four times a second. Items are frames.
//
//   audio.stream.fill_wav        16-bit stereo WAV the store holds in memory: the conversion alone
//   audio.stream.fill_wav_file   the same WAV read from a file by range, a ranged read a fill
//   audio.stream.fill_flac       16-bit stereo FLAC in memory (verbatim subframes: the framing and
//                                its CRCs, not a predictor — a lower bound on a real FLAC)
//   audio.stream.fill_resample   the WAV at 44.1 kHz: the linear resampler at its highest order
//   audio.stream.fill_clip_file  the WAV's built `.clip`, read from the file by range: no decoder,
//                                twice the bytes of the 16-bit WAV

#include "../tests/audio_test_support.h"

#include <core/containers/vector.h>
#include <domain/audio/audio.h>
#include <foundation/bench/bench.h>

#include <test_temp_dir.h>

#include <fstream>
#include <string>

using namespace engine;
using namespace engine::audio;

namespace {

Vector<f32> noise(u32 frames, u32 channels, u64 seed) {
  Vector<f32> out;
  out.resize_exact(frames * channels);
  u64 state = seed;
  for (u32 i = 0; i < out.size(); ++i) {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    out[i] = static_cast<f32>(static_cast<i32>(state >> 40) - (1 << 23)) / 8388608.0f * 0.1f;
  }
  return out;
}

enum class Kind {
  Positioned,
  Flat,
  Turning,
  LimiterIdle,
  Limited,
  Distinct,
  Air,
  Submix,
  SubmixLowpass,
};

// The buses the rows below play on, the third of them a submix (S41), with and without a low-pass.
constexpr BusDesc k_submix_tree[] = {
    {"master", k_no_parent, 1.0f, false, ChannelMapping::FrontPair, false, 0.0f},
    {"music", k_bus_master, 1.0f, true, ChannelMapping::FrontPair, false, 0.0f},
    {"sfx", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, true, 0.0f},
};
constexpr BusDesc k_lowpass_tree[] = {
    {"master", k_no_parent, 1.0f, false, ChannelMapping::FrontPair, false, 0.0f},
    {"music", k_bus_master, 1.0f, true, ChannelMapping::FrontPair, false, 0.0f},
    {"sfx", k_bus_master, 1.0f, false, ChannelMapping::FrontPair, true, 2000.0f},
};

void run(bench::State& state, Kind kind, ChannelLayout layout) {
  const u32 voices = static_cast<u32>(state.arg());
  ClipStore clips;
  MixerConfig config;
  config.voices = voices;
  config.layout = layout;
  const bool limiter = kind == Kind::LimiterIdle || kind == Kind::Limited;
  config.limiter = limiter ? LimiterMode::On : LimiterMode::Off;
  // S114: the air's low-pass by distance on every positioned voice (0.0776 dB a metre at 8 kHz,
  // 20 degC and 70 %), its coefficient taken a voice a block.
  if (kind == Kind::Air) config.air_db_per_m_8k = 0.0776f;
  if (kind == Kind::Submix) config.buses = k_submix_tree;
  if (kind == Kind::SubmixLowpass) config.buses = k_lowpass_tree;
  Mixer mixer(clips, config);
  if (limiter) mixer.set_bus_gain(k_bus_master, kind == Kind::Limited ? 4.0f : 0.25f);
  const u8 channels = kind == Kind::Flat ? 2 : 1;
  const Vector<f32> pcm = noise(k_sample_rate, channels, 1234);
  const ClipHandle clip = clips.add_pcm(Id128{1, 1}, pcm, channels);
  // A clip of its own for every voice, for the row that prices memory rather than arithmetic.
  Vector<ClipHandle> distinct;
  if (kind == Kind::Distinct) {
    for (u32 v = 0; v < voices; ++v)
      distinct.push_back(clips.add_pcm(Id128{2, v}, noise(k_sample_rate, 1, 77u + v), 1));
  }

  for (u32 v = 0; v < voices; ++v) {
    PlayParams p;
    p.clip = kind == Kind::Distinct ? distinct[v] : clip;
    p.loop = true;
    p.start_frame = v * 997u;
    if (kind == Kind::Flat) {
      p.bus = k_bus_music;
      p.pan = static_cast<f32>(v % 9u) / 4.0f - 1.0f;
    } else {
      p.pitch = 0.8f + 0.013f * static_cast<f32>(v % 31u);
      p.source.position =
          Vec3{static_cast<f32>(v % 11u) - 5.0f, 0.0f, -1.0f - static_cast<f32>(v % 7u)};
      p.source.max_distance = 40.0f;
    }
    mixer.play(p);
  }

  Vector<f32> out;
  out.resize_exact(480u * mixer.channels());
  mixer.render(out.data(), 480);  // applies the plays; the first block is not the one measured
  u32 turn = 0;
  while (state.keep_running()) {
    if (kind == Kind::Turning) {
      // One command a block, and every positioned voice's pan moves with it.
      Listener listener;
      listener.forward = Vec3{0.01f * static_cast<f32>(++turn % 64u), 0.0f, -1.0f};
      mixer.set_listener(listener);
    }
    mixer.render(out.data(), 480);
    bench::keep(out[0]);
  }
  state.set_items(voices);
}

}  // namespace

ENGINE_BENCH_ARGS(mix_3d, "audio.mix.3d", 1, 16, 64, 256) {
  run(state, Kind::Positioned, ChannelLayout::Stereo);
}

ENGINE_BENCH_ARGS(mix_3d_air, "audio.mix.3d_air", 1, 16, 64, 256) {
  run(state, Kind::Air, ChannelLayout::Stereo);
}

ENGINE_BENCH_ARGS(mix_2d, "audio.mix.2d", 1, 16, 64, 256) {
  run(state, Kind::Flat, ChannelLayout::Stereo);
}

ENGINE_BENCH_ARGS(mix_3d_51, "audio.mix.3d_51", 64) {
  run(state, Kind::Positioned, ChannelLayout::Surround51);
}

ENGINE_BENCH_ARGS(mix_3d_turning, "audio.mix.3d_turning", 64) {
  run(state, Kind::Turning, ChannelLayout::Stereo);
}

ENGINE_BENCH_ARGS(mix_3d_limiter_idle, "audio.mix.3d_limiter_idle", 64) {
  run(state, Kind::LimiterIdle, ChannelLayout::Stereo);
}

ENGINE_BENCH_ARGS(mix_3d_limited, "audio.mix.3d_limited", 64) {
  run(state, Kind::Limited, ChannelLayout::Stereo);
}

ENGINE_BENCH_ARGS(mix_3d_distinct, "audio.mix.3d_distinct", 64) {
  run(state, Kind::Distinct, ChannelLayout::Stereo);
}

ENGINE_BENCH_ARGS(mix_3d_submix, "audio.mix.3d_submix", 64) {
  run(state, Kind::Submix, ChannelLayout::Stereo);
}

ENGINE_BENCH_ARGS(mix_3d_submix_lowpass, "audio.mix.3d_submix_lowpass", 64) {
  run(state, Kind::SubmixLowpass, ChannelLayout::Stereo);
}

ENGINE_BENCH_ARGS(mix_3d_714, "audio.mix.3d_714", 64) {
  run(state, Kind::Positioned, ChannelLayout::Surround714);
}

ENGINE_BENCH_ARGS(mix_3d_submix_lowpass_714, "audio.mix.3d_submix_lowpass_714", 64) {
  run(state, Kind::SubmixLowpass, ChannelLayout::Surround714);
}

namespace {

// `audio.mix.noise`: N shaped-noise voices (noise_voice.h; S112) positioned around the listener,
// every band and the movable band sounding, every voice's gains ramping (a `set_noise` a voice
// every fifth block, as a world field is described again each tick): the generator, nine biquads,
// the source model and the panner — what the design's 27 world voices cost the audio thread.
void run_noise(bench::State& state, bool struck = false) {
  const u32 voices = static_cast<u32>(state.arg());
  ClipStore clips;
  MixerConfig config;
  config.voices = voices;
  config.limiter = LimiterMode::Off;
  Mixer mixer(clips, config);
  Vector<VoiceHandle> handles;
  NoisePlayParams p;
  for (u32 k = 0; k < k_noise_lanes; ++k)
    p.noise.gain[k] = 0.01f;
  p.noise.tone = noise_band(1500.0f, 6.0f);
  p.source.distance_model = DistanceModel::None;
  for (u32 v = 0; v < voices; ++v) {
    p.noise.seed = 100u + v;
    p.source.position =
        Vec3{static_cast<f32>(v % 11u) - 5.0f, 0.0f, -1.0f - static_cast<f32>(v % 7u)};
    handles.push_back(mixer.play_noise(p));
  }
  Vector<f32> out;
  out.resize_exact(480u * mixer.channels());
  mixer.render(out.data(), 480);
  u32 block = 0;
  while (state.keep_running()) {
    if (++block % 5u == 0u) {
      NoiseParams n = p.noise;
      n.gain[block % k_noise_lanes] = 0.02f;
      for (const VoiceHandle h : handles)
        mixer.set_noise(h, n);
    }
    if (struck) {
      // Every resonator of every voice struck afresh each block (a 1 kHz bubble rings about 106 ms,
      // so all four ring throughout): the most a trickle's voice can ask (S113).
      for (const VoiceHandle h : handles)
        mixer.strike_noise(h, noise_strike(block % k_noise_resonators, 1000.0f, 87.0f, 0.01f));
    }
    mixer.render(out.data(), 480);
    mixer.update();
    bench::keep(out[0]);
  }
  state.set_items(voices);
}

}  // namespace

ENGINE_BENCH_ARGS(mix_noise, "audio.mix.noise", 1, 27, 64) { run_noise(state); }
// `audio.mix.noise_struck`: the same with every voice's four resonators ringing (S113).
ENGINE_BENCH_ARGS(mix_noise_struck, "audio.mix.noise_struck", 1, 27) { run_noise(state, true); }

namespace {

// `audio.mix.3d` with every voice streamed from the WAV of the same noise: the ring read. The fills
// run where they run in a game, on the job system's Efficiency pool — on another core, so the
// decoder's code and data do not pass through the caches of the thread that mixes — and the
// loop waits for them with the clock stopped, so no voice runs dry.
void run_streamed(bench::State& state) {
  const u32 voices = static_cast<u32>(state.arg());
  const Vector<f32> pcm = noise(k_sample_rate, 1, 1234);
  const Vector<u8> wav = audio::test::wav_s16(audio::test::to_s16(pcm), 1, k_sample_rate);
  jobs::JobSystemConfig jobs_config;
  jobs_config.performance_workers = 1;
  jobs_config.efficiency_workers = 2;
  jobs::JobSystem jobs(jobs_config);
  ClipStoreConfig store_config;
  store_config.stream_threshold_bytes = 1024;
  store_config.jobs = &jobs;
  ClipStore clips(store_config);
  const ClipHandle clip = clips.load(Id128{1, 1}, {wav.data(), wav.size()});
  clips.wait();
  MixerConfig config;
  config.voices = voices;
  config.streams = voices;
  Mixer mixer(clips, config);
  for (u32 v = 0; v < voices; ++v) {
    PlayParams p;
    p.clip = clip;
    p.loop = true;
    p.start_frame = v * 997u;
    p.pitch = 0.8f + 0.013f * static_cast<f32>(v % 31u);
    p.source.position =
        Vec3{static_cast<f32>(v % 11u) - 5.0f, 0.0f, -1.0f - static_cast<f32>(v % 7u)};
    p.source.max_distance = 40.0f;
    mixer.play(p);
  }
  mixer.wait_streams();
  Vector<f32> out;
  out.resize_exact(480u * mixer.channels());
  mixer.render(out.data(), 480);
  while (state.keep_running()) {
    state.pause_timing();
    mixer.update();  // the fills: the decode job's side, measured by the rows below
    mixer.wait_streams();
    state.resume_timing();
    mixer.render(out.data(), 480);
    bench::keep(out[0]);
  }
  state.set_items(voices);
}

enum class Source { Wav, WavFile, Flac, Resample, ClipFile };

// One fill of the fill-ahead per iteration: the voice plays it away with the clock stopped, and
// the next `update()` — the one timed — tops the ring up by the same amount.
void run_fill(bench::State& state, Source kind) {
  const u32 rate = kind == Source::Resample ? 44100u : k_sample_rate;
  const Vector<f32> pcm = noise(10u * rate, 2, 99);  // ten seconds, looped
  const Vector<i16> s16 = audio::test::to_s16(pcm);
  Vector<u8> file =
      kind == Source::Flac ? audio::test::flac_s16(s16, 2) : audio::test::wav_s16(s16, 2, rate);
  const engine::test::TempDir tmp("audio_bench_stream");
  const std::string path = tmp.file("clip.bin");
  if (kind == Source::ClipFile) {
    // The content build's decode of the same WAV: the frames a fill reads as they are.
    ClipFileData built;
    build_clip({file.data(), file.size()}, built);
    write_clip_file(path, built);
  } else {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(file.data()),
              static_cast<std::streamsize>(file.size()));
  }
  ClipStoreConfig store_config;
  store_config.stream_threshold_bytes = 1024;
  ClipStore clips(store_config);
  const bool from_file = kind == Source::WavFile || kind == Source::ClipFile;
  const ClipHandle clip = from_file ? clips.load_file(Id128{2, 1}, path)
                                    : clips.load(Id128{2, 1}, {file.data(), file.size()});
  MixerConfig config;
  config.voices = 1;
  config.streams = 1;
  Mixer mixer(clips, config);
  PlayParams p;
  p.clip = clip;
  p.loop = true;
  p.bus = k_bus_music;
  mixer.play(p);
  const u32 fill = mixer.stream_fill_frames();
  Vector<f32> out;
  out.resize_exact(fill * 2u);
  while (state.keep_running()) {
    state.pause_timing();
    mixer.render(out.data(), fill);  // plays the fill-ahead's worth away: the ring is now low
    state.resume_timing();
    mixer.update();  // one fill, of the same amount
  }
  bench::keep(out[0]);
  state.set_items(fill);
}

}  // namespace

ENGINE_BENCH_ARGS(mix_stream, "audio.mix.stream", 1, 16, 64) { run_streamed(state); }

namespace {

// `audio.decode.*`: N sources through `decoder` on 7.1.4, `audio.mix.3d`'s clip and pitches with
// heights from the floor to well overhead, so the triplets are used as well as the ring.
void run_decoder(bench::State& state, const Decoder& decoder, bool turning) {
  const u32 voices = static_cast<u32>(state.arg());
  ClipStore clips;
  MixerConfig config;
  config.voices = voices;
  config.layout = ChannelLayout::Surround714;
  config.decoder = &decoder;
  config.limiter = LimiterMode::Off;
  Mixer mixer(clips, config);
  const ClipHandle clip = clips.add_pcm(Id128{4, 1}, noise(k_sample_rate, 1, 1234), 1);
  for (u32 v = 0; v < voices; ++v) {
    PlayParams p;
    p.clip = clip;
    p.loop = true;
    p.start_frame = v * 997u;
    p.pitch = 0.8f + 0.013f * static_cast<f32>(v % 31u);
    p.source.position =
        Vec3{static_cast<f32>(v % 11u) - 5.0f, static_cast<f32>(v % 5u) * 1.5f - 1.0f,
             static_cast<f32>(v % 7u) - 3.5f};
    p.source.max_distance = 40.0f;
    mixer.play(p);
  }
  Vector<f32> out;
  out.resize_exact(480u * mixer.channels());
  mixer.render(out.data(), 480);  // applies the plays
  u32 turn = 0;
  while (state.keep_running()) {
    if (turning) {
      Listener listener;
      listener.forward = Vec3{0.01f * static_cast<f32>(++turn % 64u), 0.0f, -1.0f};
      mixer.set_listener(listener);
    }
    mixer.render(out.data(), 480);
    bench::keep(out[0]);
  }
  state.set_items(voices);
}

}  // namespace

ENGINE_BENCH_ARGS(decode_stereo_714, "audio.decode.stereo_714", 64) {
  run_decoder(state, k_stereo_panner, false);
}
ENGINE_BENCH_ARGS(decode_vbap_714, "audio.decode.vbap_714", 64) {
  run_decoder(state, k_vbap_panner, false);
}
ENGINE_BENCH_ARGS(decode_stereo_714_turning, "audio.decode.stereo_714_turning", 64) {
  run_decoder(state, k_stereo_panner, true);
}
ENGINE_BENCH_ARGS(decode_vbap_714_turning, "audio.decode.vbap_714_turning", 64) {
  run_decoder(state, k_vbap_panner, true);
}

ENGINE_BENCH(stream_fill_wav, "audio.stream.fill_wav") { run_fill(state, Source::Wav); }
ENGINE_BENCH(stream_fill_wav_file, "audio.stream.fill_wav_file") {
  run_fill(state, Source::WavFile);
}
ENGINE_BENCH(stream_fill_flac, "audio.stream.fill_flac") { run_fill(state, Source::Flac); }
ENGINE_BENCH(stream_fill_resample, "audio.stream.fill_resample") {
  run_fill(state, Source::Resample);
}
ENGINE_BENCH(stream_fill_clip_file, "audio.stream.fill_clip_file") {
  run_fill(state, Source::ClipFile);
}
