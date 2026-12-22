// The content build's derived step for a sound (docs/subsystems/audio.md, "Built clips"): a clip's
// source — WAV, FLAC or MP3, whatever the clip store decodes — decoded once into the mix format and
// written as a `.clip`, which the store then loads as a copy or a stream. It registers itself with
// `domain/content_build`, so every host that links this module builds a manifest's "clips" with it
// and none names it; the module is WHOLE_ARCHIVE, which keeps this object, as nothing refers to it.
#include <core/json/json_value.h>
#include <domain/audio/clip_file.h>
#include <domain/audio/format.h>
#include <domain/content_build/content_build.h>
#include <foundation/io/vfs.h>

#include <cctype>
#include <span>
#include <string>
#include <string_view>

namespace engine::audio {

namespace {

// By extension, as the store's decoders are chosen by content but a command line has to choose
// between a mesh and a clip before it reads anything.
bool accepts(std::string_view path) {
  std::string ext(io::extension(path));
  for (char& c : ext)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext == ".wav" || ext == ".flac" || ext == ".mp3";
}

bool identity(const std::string& output, u64& source_hash, u64& build_key) {
  return read_clip_file_identity(output, source_hash, build_key, nullptr);
}

bool build(std::span<const u8> source, u64 source_hash, u64 build_key, const std::string& output,
           JsonValue& report, std::string& error) {
  ClipFileData data;
  const DecodeStatus status = build_clip(source, data);
  if (status != DecodeStatus::Ok) {
    error = std::string("the decoders refused it: ") + decode_status_name(status);
    return false;
  }
  // `build_clip` takes the identity over the same bytes by the same rule; the build's words are
  // the ones the skip compares, so they are what the file records.
  data.source_hash = source_hash;
  data.build_key = build_key;
  if (!write_clip_file(output, data, &error)) return false;
  report.set("channels", JsonValue(data.channels));
  report.set("frames", JsonValue(data.frames));
  report.set("seconds",
             JsonValue(static_cast<f64>(data.frames) / static_cast<f64>(k_sample_rate)));
  report.set("source_channels", JsonValue(data.source_channels));
  report.set("source_rate", JsonValue(data.source_rate));
  report.set("hash", JsonValue(clip_file_hash(data)));
  return true;
}

u64 build_key(u64 source_hash) { return clip_cache_key(source_hash); }

std::string cache_path(std::string_view ddc, u64 key) { return clip_cache_path(ddc, key); }

// Constant-initialized, so the registrar below reads a whole descriptor whatever runs first.
constexpr content_build::DerivedStep k_clip_step{.name = "audio",
                                                 .manifest_array = "clips",
                                                 .accepts = &accepts,
                                                 .build_key = &build_key,
                                                 .cache_path = &cache_path,
                                                 .identity = &identity,
                                                 .build = &build};
const content_build::DerivedStepRegistrar k_clip_step_registrar{k_clip_step};

}  // namespace

}  // namespace engine::audio
