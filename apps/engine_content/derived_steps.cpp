// The audio capability's derived step (derived_steps.h; docs/subsystems/audio.md, "Built clips"): a
// clip's source — WAV, FLAC or MP3, whatever the clip store decodes — decoded once into the mix
// format and written as a `.clip`, which the store then loads as a copy or a stream. content_build
// runs it through its derived-step table, which a module that must build without any capability can
// hold; engine-content and engine-host each compile this file and hand the table over.
#include "derived_steps.h"

#if defined(ENGINE_DERIVED_STEPS_AUDIO)
#include <core/json/json_value.h>
#include <domain/audio/clip_file.h>
#include <domain/audio/format.h>
#include <foundation/io/vfs.h>

#include <cctype>
#endif

#include <string_view>
#include <utility>

namespace engine::content {

namespace {

// Every array a step reads, whether or not this build has the step: what a build without one can
// still name.
struct StepArray {
  const char* array;
  const char* capability;
  const char* build_switch;
};
constexpr StepArray k_step_arrays[] = {{"clips", "audio", "ENGINE_WITH_AUDIO"}};

#if defined(ENGINE_DERIVED_STEPS_AUDIO)

// By extension, as the store's decoders are chosen by content but a command line has to choose
// between a mesh and a clip before it reads anything.
bool accepts(std::string_view path) {
  std::string ext(io::extension(path));
  for (char& c : ext)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext == ".wav" || ext == ".flac" || ext == ".mp3";
}

bool identity(const std::string& output, u64& source_hash, u64& build_key) {
  return audio::read_clip_file_identity(output, source_hash, build_key, nullptr);
}

bool build(std::span<const u8> source, u64 source_hash, u64 build_key, const std::string& output,
           JsonValue& report, std::string& error) {
  audio::ClipFileData data;
  const audio::DecodeStatus status = audio::build_clip(source, data);
  if (status != audio::DecodeStatus::Ok) {
    error = std::string("the decoders refused it: ") + audio::decode_status_name(status);
    return false;
  }
  // `build_clip` takes the identity over the same bytes by the same rule; the build's words are
  // the ones the skip compares, so they are what the file records.
  data.source_hash = source_hash;
  data.build_key = build_key;
  if (!audio::write_clip_file(output, data, &error)) return false;
  report.set("channels", JsonValue(data.channels));
  report.set("frames", JsonValue(data.frames));
  report.set("seconds",
             JsonValue(static_cast<f64>(data.frames) / static_cast<f64>(audio::k_sample_rate)));
  report.set("source_channels", JsonValue(data.source_channels));
  report.set("source_rate", JsonValue(data.source_rate));
  report.set("hash", JsonValue(audio::clip_file_hash(data)));
  return true;
}

u64 build_key(u64 source_hash) { return audio::clip_cache_key(source_hash); }

std::string cache_path(std::string_view ddc, u64 key) { return audio::clip_cache_path(ddc, key); }

const content_build::DerivedStep k_audio_step{"audio",     "clips",   &accepts, &build_key,
                                              &cache_path, &identity, &build};

#endif

}  // namespace

#if defined(ENGINE_DERIVED_STEPS_AUDIO)
std::span<const content_build::DerivedStep* const> derived_steps() {
  static const content_build::DerivedStep* const k_steps[] = {&k_audio_step};
  return k_steps;
}
#else
std::span<const content_build::DerivedStep* const> derived_steps() { return {}; }
#endif

Vector<content_build::Diagnostic> unbuilt_step_arrays(const std::string& manifest) {
  Vector<content_build::Diagnostic> out;
  for (const StepArray& known : k_step_arrays) {
    bool built = false;
    for (const content_build::DerivedStep* step : derived_steps())
      built = built || std::string_view(step->manifest_array) == known.array;
    if (built) continue;
    // `read_derived_entries` reads a step's `manifest_array` and nothing else of it, so the array
    // is found by the one reader. One it refuses is an array that asks for the step all the same.
    content_build::DerivedStep absent;
    absent.name = known.capability;
    absent.manifest_array = known.array;
    Vector<content_build::DerivedEntry> entries;
    std::string error;
    if (content_build::read_derived_entries(manifest, absent, entries, error) && entries.empty())
      continue;
    content_build::Diagnostic warning;
    warning.rule = k_rule_step_not_built;
    warning.message = std::string("the manifest's \"") + known.array +
                      "\" are not built: this build has no " + known.capability + " capability (" +
                      known.build_switch + ")";
    out.push_back(std::move(warning));
  }
  return out;
}

}  // namespace engine::content
