#pragma once

// The decode stage: sources in, the declared layout's channels out (docs/subsystems/audio.md,
// "The decode stage").
//
// This is the one place in the audio path that knows how many speakers there are and where they
// stand. Everything before it — the voice loop, the bus tree, the source model — works on sources
// (a signal and a `SpatialParams`); everything after it is the master's clip and the device. So a
// different way of reaching the listener's ears is a different `Decoder`, and nothing else:
//
//   * the stereo panner (v0, `k_stereo_panner`): constant power between the front pair;
//   * a vector-base amplitude panner over every speaker of a declared layout, heights included
//     (`k_vbap_panner`, S40);
//   * an ambisonic encoder into an intermediate bus and a decoder from it to the layout;
//   * the platform's object renderer (Windows Spatial Sound), which takes sources as objects;
//   * binaural rendering over headphones (Steam Audio's HRTF);
//   * an object stream to an external renderer — a sound card or receiver that places positional
//     objects against its own room calibration — which emits objects instead of channels.
//
// The first two are here, and the first is the default (the docs page's "Not yet" says what each
// other one's seam is). What they need from the mixer is here already: the source's signal before
// any panning, the direction and spread from the source model, the 2D flag and channel mapping for
// a non-diegetic source, the layout's channel-position table, per-source state of a size the
// decoder declares, and a table a mixer the decoder works out once from the layout.
//
// **Why a table of function pointers and not a virtual interface** (ADR-0027: registration points
// are constant-initialized tables): the mixer calls `decode` once per source per block, and the
// loop over the block's frames is inside it, so there is exactly one indirect call per source per
// block and none in the loop. A decoder is chosen when the mixer is built and never changes under
// it.

#include <core/base/types.h>
#include <domain/audio/format.h>
#include <domain/audio/spatial.h>

#include <schemas/audio.h>

namespace engine::audio {

// One source, one block, as the decode stage sees it.
struct DecodeInput {
  // The source's signal for this block after pitch and interpolation, before any gain:
  // `frames` frames of `channels` interleaved samples. Frames after a one-shot's end are zero.
  const f32* signal = nullptr;
  u32 frames = 0;
  u8 channels = 0;  // 1 or 2
  // The level the source is heading for: the voice's gain, its bus path, and the source model's
  // attenuation. 0 for a voice that is stopping.
  f32 gain = 0.0f;
  // How long a change takes, in frames (`audio.ramp_ms`, fixed for the mixer's life). A gain the
  // decoder derives from this block's input that differs from the one it was heading for starts a
  // linear ramp from wherever the gain is now, and reaches the new value `ramp_frames` frames
  // later — within this block or several blocks on. The ramp's length is a time, never the block
  // size: that is what makes the mix of a command sequence the same bytes whatever period the
  // device asked for (docs/subsystems/audio.md, "Parameter changes ramp in fixed time"), and a
  // decoder that ramped across the block instead would break the test that says so.
  u32 ramp_frames = 1;
  // First block of a voice: start at the target gains rather than ramping from the last block's.
  bool fresh = false;
  // Non-diegetic: map channels by `mapping` and `pan`, ignore `spatial`.
  bool two_d = false;
  ChannelMapping mapping = ChannelMapping::FrontPair;  // never Inherit here: the mixer resolved it
  f32 pan = 0.0f;
  // What the source model made of the object (3D sources).
  SpatialParams spatial;
  // The object itself, whole: a decoder that emits objects rather than channels — a platform
  // object renderer, an object stream to an external renderer — reads it from here, and the
  // listener's basis beside it, instead of the stereo panner's summary above.
  const SourceSpatial* source = nullptr;
  const ListenerBasis* listener = nullptr;
  // What the decoder's own `prepare` made of the layout: `Decoder::table_floats` floats the mixer
  // keeps, the same for every source. Null for a decoder with no `prepare`.
  const f32* table = nullptr;
};

struct Decoder {
  const char* name;
  // Floats of state the decoder keeps per source (its gains and how far their ramp has got, say).
  // The mixer allocates voices x this once, zeroed, and hands each call its own source's slice.
  u32 state_floats;
  // Whether it can feed `layout`. A mixer built with a decoder that cannot falls back to the
  // stereo panner and says so.
  bool (*supports)(ChannelLayout layout) noexcept;
  // Adds one source's block into `out`: `in.frames` frames of `layout.channels` interleaved
  // channels. Reads and rewrites `state`. Called on the audio thread: no allocation, no lock, no
  // log.
  void (*decode)(const DecodeInput& in, const LayoutInfo& layout, f32* state, f32* out) noexcept;
  // What a decoder works out from the layout alone, once, so that no block pays for it: the mixer
  // allocates `table_floats` floats, zeroed, and calls `prepare` on them in its constructor, off
  // the audio thread; every `decode` then reads them through `DecodeInput::table`. 0 and null for
  // a decoder that keeps nothing.
  u32 table_floats = 0;
  void (*prepare)(const LayoutInfo& layout, f32* table) noexcept = nullptr;
};

// v0's decoder. Constant power between the layout's front pair for a mono 3D source, panned by the
// lateral component of its direction narrowed by its spread; balance for a stereo one; the channel
// mapping for a 2D source. On a layout wider than stereo it feeds the front pair and leaves the
// other speakers silent — honest about being a stereo panner — and a mono layout gets the fold.
// Every gain change ramps linearly over `DecodeInput::ramp_frames`, spanning blocks when it must;
// a source with no change in flight costs the plain multiply-add, and one at rest at zero costs
// nothing.
extern const Decoder k_stereo_panner;

// Vector-base amplitude panning (S40; docs/subsystems/audio.md, "The vector-base panner"): a 3D
// source feeds the speakers whose span holds its direction — a pair where every speaker is at ear
// height, a triplet above it where the layout has heights — at constant power, and `spread` takes
// it from there toward every speaker alike. A direction no span holds (off the plane of a flat
// layout, below one with heights) keeps its azimuth and shares what it lost round the ear-height
// speakers. 2D sources map exactly as the stereo panner maps them, and **on a layout of two
// positioned speakers this is the stereo panner**, by calling it. The LFE takes nothing from a 3D
// source. Never the default: a caller names it in `MixerConfig::decoder`. Supports every layout
// with two or more positioned speakers.
extern const Decoder k_vbap_panner;

// Writes nothing: the mix is silence whatever the sources do. For tests that exercise the mixer's
// bookkeeping with the decode stage out of the picture, and the proof that the stage is one.
extern const Decoder k_null_decoder;

}  // namespace engine::audio
