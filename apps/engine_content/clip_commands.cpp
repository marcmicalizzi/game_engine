// engine-content's `info` of a `.clip` (docs/subsystems/audio.md, "Built clips";
// docs/subsystems/apps.md, "engine-content"). The step that writes one is the audio module's
// (domain/audio/src/clip_step.cpp), registered with the content build: `build` runs it on an audio
// source and `build-all` on a manifest's "clips".
//
// Without the audio capability (`msvc-minimal`, `ENGINE_WITH_AUDIO=OFF`) there is no step: `build`
// of an audio file is refused as a mesh it cannot import, a manifest's "clips" are not built and
// `build-all` warns of them, and `info` says what it would say of any file it does not know.
#include "content_commands.h"

#if defined(ENGINE_CONTENT_AUDIO)
#include <core/hash/hash.h>
#include <core/json/json.h>
#include <domain/audio/clip_file.h>
#include <domain/audio/format.h>
#include <foundation/io/vfs.h>

#include <cstdio>
#include <string>
#endif

namespace engine::content {

#if defined(ENGINE_CONTENT_AUDIO)

bool clip_info(const std::string& path, int& code) {
  std::string file;
  if (io::read_file(path, file) != io::Status::Ok) return false;
  const std::span<const u8> bytes(reinterpret_cast<const u8*>(file.data()), file.size());
  if (!audio::is_clip_file(bytes)) return false;
  audio::ClipFileHeader header;
  Vector<audio::ClipFileSection> records;
  std::string error;
  audio::ClipFileData data;
  if (!audio::read_clip_file_table(bytes, header, records, &error) ||
      !audio::read_clip_file_memory(bytes, data, &error)) {
    std::fprintf(stderr, "engine-content: %s\n", error.c_str());
    code = 1;
    return true;
  }
  // The table as the bytes have it, a newer build's sections included, each with its payload's
  // own hash, as `info` reports a container's.
  JsonValue sections = JsonValue::array();
  for (const audio::ClipFileSection& section : records) {
    JsonValue entry = JsonValue::object();
    entry.set("kind", JsonValue(section.kind));
    entry.set("name", JsonValue(audio::clip_section_name(section.kind)));
    entry.set("element_size", JsonValue(section.element_size));
    entry.set("element_count", JsonValue(section.element_count));
    entry.set("offset", JsonValue(section.offset));
    const u64 payload = u64{section.element_size} * section.element_count;
    if (section.offset <= file.size() && payload <= file.size() - section.offset)
      entry.set("hash", JsonValue(hash_bytes(file.data() + section.offset, payload)));
    sections.push_back(std::move(entry));
  }
  JsonValue summary = JsonValue::object();
  summary.set("path", JsonValue(path));
  summary.set("kind", JsonValue("clip"));
  summary.set("version", JsonValue(header.version));
  summary.set("flags", JsonValue(header.flags));
  summary.set("total_bytes", JsonValue(header.total_bytes));
  summary.set("hash", JsonValue(header.content_hash));
  summary.set("sections", std::move(sections));
  summary.set("channels", JsonValue(data.channels));
  summary.set("frames", JsonValue(data.frames));
  summary.set("sample_rate", JsonValue(audio::k_sample_rate));
  summary.set("seconds",
              JsonValue(static_cast<f64>(data.frames) / static_cast<f64>(audio::k_sample_rate)));
  summary.set("source_channels", JsonValue(data.source_channels));
  summary.set("source_rate", JsonValue(data.source_rate));
  summary.set("source_hash", JsonValue(data.source_hash));
  summary.set("build_key", JsonValue(data.build_key));
  std::string line = write_json(summary, JsonWriteOptions{.pretty = false});
  line.push_back('\n');
  std::fwrite(line.data(), 1, line.size(), stdout);
  code = 0;
  return true;
}

#else

bool clip_info(const std::string&, int&) { return false; }

#endif

}  // namespace engine::content
