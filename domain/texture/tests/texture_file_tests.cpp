// The `.tex` container: a built texture written, read back and compared field by field; the same
// bytes read from memory; the identity alone; the forward-compatibility rule (a section of an
// unknown kind is skipped); and every way a file can be broken, each with a sentence of its own
// and an empty result. The layout is the cluster container's, so these are that file's tests in
// the shape of a texture.
#include "fixtures.h"

#include <core/hash/hash.h>
#include <domain/texture/texture_build.h>
#include <domain/texture/texture_file.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cstring>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::texture;

namespace {

std::span<const u8> view(const std::string& bytes) {
  return std::span<const u8>(reinterpret_cast<const u8*>(bytes.data()), bytes.size());
}

void patch(std::string& file, usize at, const void* data, usize bytes) {
  std::memcpy(file.data() + at, data, bytes);
}

void rehash(std::string& file) {
  const u64 content = hash_bytes(file.data() + 32, file.size() - 32);
  patch(file, 24, &content, sizeof(content));
}

// A 37 x 21 BC7 texture with its full chain: odd sides, so the last blocks of every level are
// partial and the chain's sides round down, and a recorded identity.
TextureData make_fixture() {
  Vector<u8> pixels;
  test_fixtures::colour_image(37, 21, true, pixels);
  TextureBuildOptions options;
  options.format = FormatChoice::bc7;
  TextureData data;
  std::string error;
  const bool built = build_texture(std::span<const u8>(pixels.data(), pixels.size()), 37, 21, 4,
                                   options, data, nullptr, &error);
  REQUIRE_MESSAGE(built, error);
  data.source_hash = 0x1122334455667788ull;
  data.build_key = texture_cache_key(data.source_hash, options);
  return data;
}

void check_equal(const TextureData& a, const TextureData& b) {
  CHECK(a.format == b.format);
  CHECK(a.color_space == b.color_space);
  CHECK(a.width == b.width);
  CHECK(a.height == b.height);
  CHECK(a.flags == b.flags);
  CHECK(a.source_channels == b.source_channels);
  CHECK(a.source_hash == b.source_hash);
  CHECK(a.build_key == b.build_key);
  REQUIRE(a.levels.size() == b.levels.size());
  for (u32 i = 0; i < a.levels.size(); ++i) {
    CHECK(a.levels[i].width == b.levels[i].width);
    CHECK(a.levels[i].height == b.levels[i].height);
    CHECK(a.levels[i].offset == b.levels[i].offset);
    CHECK(a.levels[i].bytes == b.levels[i].bytes);
  }
  REQUIRE(a.data.size() == b.data.size());
  CHECK(std::memcmp(a.data.data(), b.data.data(), a.data.size()) == 0);
  REQUIRE(a.normal_variance.size() == b.normal_variance.size());
  if (!a.normal_variance.empty())
    CHECK(std::memcmp(a.normal_variance.data(), b.normal_variance.data(),
                      a.normal_variance.size()) == 0);
}

// C62 (texture.md, "Content classes"): section 6 carries the image's class record as bytes, only
// when there is one, so an unclassified texture is the bytes it was; a streamed tail keeps it.
TEST_CASE("texture file: content classes are section 6, written only when classified") {
  const test::TempDir tmp("texture_classes");
  TextureData data = make_fixture();
  const u64 plain_hash = texture_file_hash(data);
  std::string error;
  const std::string plain_path = tmp.file("plain.tex");
  REQUIRE_MESSAGE(write_texture_file(plain_path, data, &error), error);
  std::string plain;
  REQUIRE(io::read_file(plain_path, plain) == io::Status::Ok);
  TextureData none;
  REQUIRE_MESSAGE(read_texture_file_memory(view(plain), none, &error), error);
  CHECK(none.content_classes.empty());
  CHECK(texture_file_hash(none) == plain_hash);

  for (u8 b : {u8{24}, u8{0}, u8{0}, u8{0}, u8{'e'}})
    data.content_classes.push_back(b);
  CHECK(texture_file_hash(data) != plain_hash);
  const std::string path = tmp.file("classed.tex");
  REQUIRE_MESSAGE(write_texture_file(path, data, &error), error);
  TextureData read;
  REQUIRE_MESSAGE(read_texture_file(path, read, &error), error);
  check_equal(read, data);
  REQUIRE(read.content_classes.size() == data.content_classes.size());
  CHECK(std::memcmp(read.content_classes.data(), data.content_classes.data(),
                    data.content_classes.size()) == 0);
  TextureData tail;
  REQUIRE_MESSAGE(read_texture_file_levels(path, 1, tail, &error), error);
  CHECK(tail.content_classes.size() == data.content_classes.size());
  CHECK(std::string(texture_section_name(6)) == "content_classes");
}

// **A cache entry written again while someone holds it** (roadmap F33; io.md, "Writing a file"):
// held as MSVC's runtime opens a file (an `ifstream` shares reading and writing, never deletion),
// which on Windows refuses the rename over it. A built texture's file is named by its key, so the
// same bytes there are the answer: the write succeeds, leaves it and leaves no temporary. Through
// `write_file_atomic` it failed after its retries.
TEST_CASE("texture file: a write over a held file of the same bytes succeeds and leaves no temp") {
  const test::TempDir tmp("texture_held");
  const TextureData data = make_fixture();
  const std::string path = tmp.file("held.tex");
  std::string error;
  REQUIRE_MESSAGE(write_texture_file(path, data, &error), error);
  std::string first;
  REQUIRE(io::read_file(path, first) == io::Status::Ok);
  {
    std::ifstream holder(path, std::ios::binary);
    REQUIRE(holder.is_open());
    error.clear();
    CHECK_MESSAGE(write_texture_file(path, data, &error), error);
  }
  std::string after;
  REQUIRE(io::read_file(path, after) == io::Status::Ok);
  CHECK(after == first);
  Vector<io::DirEntry> entries;
  REQUIRE(io::list_directory(tmp.path(), entries) == io::Status::Ok);
  REQUIRE(entries.size() == 1);
  CHECK(entries[0].name == "held.tex");
}

// One file, one answer (C69): a section 6 whose elements are not bytes is not the classes
// module's record, and both readers refuse it. The streamed tail's reader once skipped it and
// returned the texture with no class, which is `none`, where the whole-file reader refused.
TEST_CASE("texture file: a classes section of elements that are not bytes is refused by both") {
  const test::TempDir tmp("texture_classes");
  TextureData data = make_fixture();
  for (u8 b : {u8{4}, u8{0}, u8{0}, u8{0}, u8{'e'}, u8{'n'}, u8{'g'}, u8{'i'}})
    data.content_classes.push_back(b);
  std::string error;
  const std::string written = tmp.file("written.tex");
  REQUIRE_MESSAGE(write_texture_file(written, data, &error), error);
  std::string file;
  REQUIRE(io::read_file(written, file) == io::Status::Ok);
  TextureFileHeader header;
  std::memcpy(&header, file.data(), sizeof(header));
  usize classes_at = 0;
  for (u32 i = 0; i < header.section_count; ++i) {
    const usize at = sizeof(header) + sizeof(TextureFileSection) * i;
    TextureFileSection s;
    std::memcpy(&s, file.data() + at, sizeof(s));
    if (s.kind == static_cast<u32>(TextureSection::ContentClasses)) classes_at = at;
  }
  REQUIRE(classes_at != 0);
  TextureFileSection classes;
  std::memcpy(&classes, file.data() + classes_at, sizeof(classes));
  classes.element_size = 4;  // the same eight bytes, as two four-byte elements
  classes.element_count = 2;
  patch(file, classes_at, &classes, sizeof(classes));
  rehash(file);
  const std::string path = tmp.file("words.tex");
  REQUIRE(io::write_file(path, file) == io::Status::Ok);

  TextureData whole;
  CHECK_FALSE(read_texture_file_memory(view(file), whole, &error));
  CHECK_MESSAGE(error.find("content classes") != std::string::npos, error);
  CHECK(whole.content_classes.empty());
  for (u32 first : {0u, 1u}) {
    CAPTURE(first);
    TextureData tail;
    error.clear();
    CHECK_FALSE(read_texture_file_levels(path, first, tail, &error));
    CHECK_MESSAGE(error.find("content classes") != std::string::npos, error);
    CHECK(tail.levels.empty());
  }
}

TEST_CASE("texture variance: optional chain round trips and malformed payloads are refused") {
  const test::TempDir tmp("normal_variance");
  Vector<u8> pixels;
  test_fixtures::normal_image(37, 21, pixels);
  TextureBuildOptions options;
  options.normal_map = true;
  TextureData data;
  std::string error;
  REQUIRE(build_texture({pixels.data(), pixels.size()}, 37, 21, 4, options, data, nullptr, &error));
  REQUIRE(!data.normal_variance.empty());
  for (u32 i = 0; i < data.levels.size(); ++i)
    CHECK(data.normal_variance_level_bytes(i).size() ==
          texture_level_bytes(TextureFormat::bc4, data.levels[i].width, data.levels[i].height));
  CHECK(data.normal_variance_level_bytes(data.levels.size()).empty());
  const auto path = tmp.file("normal.tex");
  REQUIRE(write_texture_file(path, data, &error));
  TextureData read;
  REQUIRE(read_texture_file(path, read, &error));
  check_equal(data, read);
  data.normal_variance.pop_back();
  CHECK_FALSE(validate_texture(data, &error));
  data.normal_variance.clear();
  CHECK(validate_texture(data, &error));
  REQUIRE(write_texture_file(path, data, &error));
  REQUIRE(read_texture_file(path, read, &error));
  CHECK(read.normal_variance.empty());
  data.normal_variance.resize(8);
  data.flags &= ~k_texture_normal_map;
  CHECK_FALSE(validate_texture(data, &error));
  // An unmipped map resolves every texel it has: its chain would be one level of zeros, so a build
  // writes none, and neither does any texture that is not a normal map.
  options.mips = false;
  REQUIRE(build_texture({pixels.data(), pixels.size()}, 37, 21, 4, options, data, nullptr, &error));
  CHECK(data.normal_variance.empty());
  options.mips = true;
  options.normal_map = false;
  REQUIRE(build_texture({pixels.data(), pixels.size()}, 37, 21, 4, options, data, nullptr, &error));
  CHECK(data.normal_variance.empty());
}

// A copy of `file` with a section of an unknown kind inserted, the way the cluster container's
// test does it: one more record in the table, every payload shifted by a multiple of 16, and the
// unknown payload appended at the end.
std::string with_unknown_section(const std::string& file) {
  TextureFileHeader header;
  std::memcpy(&header, file.data(), sizeof(header));
  const u64 table_end =
      sizeof(TextureFileHeader) + sizeof(TextureFileSection) * header.section_count;
  Vector<TextureFileSection> sections(header.section_count);
  u64 first_payload = header.total_bytes;
  for (u32 i = 0; i < header.section_count; ++i) {
    std::memcpy(&sections[i],
                file.data() + sizeof(TextureFileHeader) + sizeof(TextureFileSection) * i,
                sizeof(TextureFileSection));
    if (sections[i].offset < first_payload) first_payload = sections[i].offset;
  }
  const u64 shift = (table_end + sizeof(TextureFileSection) + 15) / 16 * 16 - first_payload;
  std::string out;
  out.append(file, 0, sizeof(TextureFileHeader));
  for (TextureFileSection section : sections) {
    section.offset += shift;
    out.append(reinterpret_cast<const char*>(&section), sizeof(section));
  }
  TextureFileSection unknown;
  unknown.kind = 4242;
  unknown.element_size = 4;
  unknown.element_count = 4;
  const usize unknown_record_at = out.size();
  out.append(reinterpret_cast<const char*>(&unknown), sizeof(unknown));
  out.append(static_cast<usize>(first_payload + shift) - out.size(), '\0');
  out.append(file, static_cast<usize>(first_payload),
             static_cast<usize>(header.total_bytes - first_payload));
  while (out.size() % 16 != 0)
    out.push_back('\0');
  unknown.offset = out.size();
  out.append(16, static_cast<char>(0xab));
  patch(out, unknown_record_at, &unknown, sizeof(unknown));
  header.section_count += 1;
  header.total_bytes = out.size();
  std::memcpy(out.data(), &header, sizeof(header));
  rehash(out);
  return out;
}

}  // namespace

TEST_CASE("texture file: a built chain survives a round trip field by field") {
  const test::TempDir tmp("engine_texture_file");
  const TextureData data = make_fixture();
  CHECK(data.levels.size() == 6);  // 37x21, 18x10, 9x5, 4x2, 2x1, 1x1
  CHECK(data.levels[5].width == 1);
  CHECK(data.levels[5].height == 1);
  CHECK((data.flags & k_texture_has_alpha) != 0);
  const std::string path = tmp.file("fixture.tex");
  std::string error;
  REQUIRE_MESSAGE(write_texture_file(path, data, &error), error);

  TextureData read;
  REQUIRE_MESSAGE(read_texture_file(path, read, &error), error);
  check_equal(read, data);

  std::string bytes;
  REQUIRE(io::read_file(path, bytes) == io::Status::Ok);
  TextureData from_memory;
  REQUIRE_MESSAGE(read_texture_file_memory(view(bytes), from_memory, &error), error);
  check_equal(from_memory, data);
  CHECK(is_texture_file(view(bytes)));

  // The header's hash is the one computed in memory, every payload is aligned and inside the
  // file, and every level's range is aligned inside the data payload.
  TextureFileHeader header;
  Vector<TextureFileSection> sections;
  REQUIRE_MESSAGE(read_texture_file_table(view(bytes), header, sections, &error), error);
  CHECK(header.content_hash == texture_file_hash(data));
  CHECK(header.total_bytes == bytes.size());
  CHECK(sections.size() == 4);
  for (const TextureFileSection& section : sections) {
    CHECK(section.offset % k_texture_file_alignment == 0);
    CHECK(section.offset + u64{section.element_size} * section.element_count <= bytes.size());
  }
  for (const TextureFileLevel& level : data.levels)
    CHECK(level.offset % k_texture_file_alignment == 0);

  u64 source_hash = 0;
  u64 build_key = 0;
  REQUIRE_MESSAGE(read_texture_file_identity(path, source_hash, build_key, &error), error);
  CHECK(source_hash == data.source_hash);
  CHECK(build_key == data.build_key);
}

TEST_CASE("texture file: a section of an unknown kind is skipped") {
  const test::TempDir tmp("engine_texture_file");
  const TextureData data = make_fixture();
  const std::string path = tmp.file("forward.tex");
  std::string error;
  REQUIRE_MESSAGE(write_texture_file(path, data, &error), error);
  std::string file;
  REQUIRE(io::read_file(path, file) == io::Status::Ok);
  const std::string newer = with_unknown_section(file);
  CHECK(newer.size() > file.size());
  TextureData read;
  REQUIRE_MESSAGE(read_texture_file_memory(view(newer), read, &error), error);
  check_equal(read, data);
}

TEST_CASE("texture file: a texture with no identity reads it as zero, not as a failure") {
  const test::TempDir tmp("engine_texture_file");
  TextureData data = make_fixture();
  data.source_hash = 0;
  data.build_key = 0;
  const std::string path = tmp.file("anonymous.tex");
  std::string error;
  REQUIRE_MESSAGE(write_texture_file(path, data, &error), error);
  u64 source_hash = 1;
  u64 build_key = 1;
  REQUIRE_MESSAGE(read_texture_file_identity(path, source_hash, build_key, &error), error);
  CHECK(source_hash == 0);
  CHECK(build_key == 0);
}

TEST_CASE("texture file: the writer refuses a chain that does not validate") {
  const test::TempDir tmp("engine_texture_file");
  const std::string path = tmp.file("invalid.tex");
  std::string error;

  TextureData wrong_extent = make_fixture();
  wrong_extent.levels[1].width += 1;
  CHECK_FALSE(write_texture_file(path, wrong_extent, &error));
  CHECK_MESSAGE(error.find("mip chain makes it") != std::string::npos, error);

  TextureData wrong_bytes = make_fixture();
  wrong_bytes.levels[2].bytes -= 16;
  CHECK_FALSE(write_texture_file(path, wrong_bytes, &error));
  CHECK_MESSAGE(error.find("holds") != std::string::npos, error);

  TextureData srgb_bc5 = make_fixture();
  srgb_bc5.format = TextureFormat::bc5;
  srgb_bc5.color_space = ColorSpace::srgb;
  CHECK_FALSE(write_texture_file(path, srgb_bc5, &error));
  CHECK_MESSAGE(error.find("no sRGB form") != std::string::npos, error);

  // The level is copied out before the push: an argument to push_back must not refer into the
  // vector, whose old buffer is freed before the argument is read when the push grows it
  // (containers.md). Pushing `levels.back()` directly was the heap use after free the first
  // linux-clang-asan run found (2026-10-07, roadmap F14).
  TextureData too_long = make_fixture();
  const TextureFileLevel last_level = too_long.levels.back();
  too_long.levels.push_back(last_level);
  CHECK_FALSE(write_texture_file(path, too_long, &error));
  CHECK_MESSAGE(error.find("more than") != std::string::npos, error);
  CHECK_FALSE(io::exists(path));
}

TEST_CASE("texture file: broken files fail with distinct messages and an empty result") {
  const test::TempDir tmp("engine_texture_file");
  const TextureData data = make_fixture();
  const std::string path = tmp.file("broken.tex");
  std::string error;
  REQUIRE_MESSAGE(write_texture_file(path, data, &error), error);
  std::string good;
  REQUIRE(io::read_file(path, good) == io::Status::Ok);

  Vector<std::string> messages;
  auto refuses = [&](const std::string& file, const char* what) {
    TextureData read;
    std::string message;
    CHECK_FALSE(read_texture_file_memory(view(file), read, &message));
    CHECK_MESSAGE(message.find(what) != std::string::npos, message);
    CHECK(read.levels.empty());
    CHECK(read.data.empty());
    CHECK(read.width == 0);
    messages.push_back(message);
  };

  refuses(good.substr(0, good.size() / 2), "truncated");
  refuses(std::string(), "truncated");

  std::string bad_magic = good;
  bad_magic[0] = 'X';
  refuses(bad_magic, "magic");

  std::string bad_version = good;
  const u32 version = k_texture_file_version + 1;
  patch(bad_version, 4, &version, sizeof(version));
  refuses(bad_version, "version");

  std::string past_end = good;
  TextureFileHeader header;
  std::memcpy(&header, good.data(), sizeof(header));
  TextureFileSection section;
  std::memcpy(&section, good.data() + sizeof(header), sizeof(section));
  section.offset = header.total_bytes - 16;
  section.element_count = 64;
  section.element_size = 1;
  patch(past_end, sizeof(header), &section, sizeof(section));
  refuses(past_end, "past the end");

  std::string corrupt = good;
  corrupt[corrupt.size() - 1] = static_cast<char>(corrupt[corrupt.size() - 1] ^ 0x5a);
  refuses(corrupt, "hash mismatch");

  // A required section renamed to an unknown kind is missing, not silently empty.
  std::string no_levels = good;
  usize levels_at = 0;
  for (u32 i = 0; i < header.section_count; ++i) {
    const usize at = sizeof(header) + sizeof(TextureFileSection) * i;
    TextureFileSection s;
    std::memcpy(&s, good.data() + at, sizeof(s));
    if (s.kind == static_cast<u32>(TextureSection::Levels)) levels_at = at;
  }
  REQUIRE(levels_at != 0);
  TextureFileSection levels;
  std::memcpy(&levels, good.data() + levels_at, sizeof(levels));
  levels.kind = 7777;
  patch(no_levels, levels_at, &levels, sizeof(levels));
  rehash(no_levels);
  refuses(no_levels, "has no levels");

  // A format from a build that does not exist yet is refused by name, not decoded as garbage.
  std::string future_format = good;
  usize desc_at = 0;
  for (u32 i = 0; i < header.section_count; ++i) {
    const usize at = sizeof(header) + sizeof(TextureFileSection) * i;
    TextureFileSection s;
    std::memcpy(&s, good.data() + at, sizeof(s));
    if (s.kind == static_cast<u32>(TextureSection::Desc)) desc_at = static_cast<usize>(s.offset);
  }
  REQUIRE(desc_at != 0);
  const u32 format = 99;
  patch(future_format, desc_at, &format, sizeof(format));
  rehash(future_format);
  refuses(future_format, "is not one this build knows");

  for (u32 i = 0; i < messages.size(); ++i) {
    for (u32 j = i + 1; j < messages.size(); ++j) {
      if (i == 0 && j == 1) continue;  // both truncations, the same sentence with other numbers
      CHECK_MESSAGE(messages[i] != messages[j], messages[i]);
    }
  }
}

TEST_CASE("texture file: sizes, names and the chain arithmetic") {
  CHECK(texture_level_bytes(TextureFormat::bc7, 4, 4) == 16);
  CHECK(texture_level_bytes(TextureFormat::bc7, 5, 4) == 32);
  CHECK(texture_level_bytes(TextureFormat::bc1, 1, 1) == 8);
  CHECK(texture_level_bytes(TextureFormat::bc4, 2048, 2048) == 2048u * 2048u / 2u);
  CHECK(texture_level_bytes(TextureFormat::bc5, 2048, 2048) == 2048u * 2048u);
  CHECK(texture_level_bytes(TextureFormat::rgba8, 3, 5) == 60);
  CHECK(texture_full_level_count(1, 1) == 1);
  CHECK(texture_full_level_count(2048, 2048) == 12);
  CHECK(texture_full_level_count(300, 200) == 9);
  CHECK(texture_full_level_count(1, 7) == 3);
  CHECK(texture_level_extent(300, 3) == 37);
  CHECK(texture_level_extent(200, 8) == 1);
  CHECK(texture_level_extent(5, 40) == 1);
  for (u32 v = 1; v <= 6; ++v) {
    const TextureFormat f = static_cast<TextureFormat>(v);
    TextureFormat parsed = TextureFormat::rgba8;
    CHECK(parse_texture_format(texture_format_name(f), parsed));
    CHECK(parsed == f);
  }
  TextureFormat unchanged = TextureFormat::bc7;
  CHECK_FALSE(parse_texture_format("bc6h", unchanged));
  CHECK(unchanged == TextureFormat::bc7);
  CHECK(std::string(texture_section_name(3)) == "data");
  CHECK(std::string(texture_section_name(99)) == "unknown");
}

// The load's trust (texture.md, "Trusted, not read"; roadmap W75): the identity and the size from
// the header, the table and the identity section, without the payload — and a file that is not the
// size its header says, or not a texture file at all, refused with the reason.
TEST_CASE("texture file: a probe reads the identity and the size, and refuses a torn file") {
  const test::TempDir tmp("texture_probe");
  REQUIRE(tmp.ok());
  const TextureData data = make_fixture();
  const std::string path = tmp.file("probe.tex");
  std::string error;
  REQUIRE_MESSAGE(write_texture_file(path, data, &error), error);
  std::string bytes;
  REQUIRE(io::read_file(path, bytes) == io::Status::Ok);

  u64 source_hash = 0;
  u64 build_key = 0;
  u64 size = 0;
  REQUIRE_MESSAGE(probe_texture_file(path, source_hash, build_key, size, &error), error);
  CHECK(source_hash == data.source_hash);
  CHECK(build_key == data.build_key);
  CHECK(size == bytes.size());

  // One byte short: the write did not finish.
  REQUIRE(io::write_file(path, std::string_view(bytes.data(), bytes.size() - 1)) == io::Status::Ok);
  CHECK_FALSE(probe_texture_file(path, source_hash, build_key, size, &error));
  CHECK(error.find("header says") != std::string::npos);
  // One byte long: something appended to it.
  REQUIRE(io::write_file(path, bytes + "x") == io::Status::Ok);
  CHECK_FALSE(probe_texture_file(path, source_hash, build_key, size, &error));
  // Not a texture file, and no file.
  REQUIRE(io::write_file(path, std::string(64, 'q')) == io::Status::Ok);
  CHECK_FALSE(probe_texture_file(path, source_hash, build_key, size, &error));
  CHECK(error.find("TEXF") != std::string::npos);
  CHECK_FALSE(probe_texture_file(tmp.file("none.tex"), source_hash, build_key, size, &error));
  // A payload byte flipped is not the probe's to see — the upload's full read checks the content
  // hash — so the probe still answers the identity the header names.
  std::string flipped = bytes;
  // In the middle of the file: the level data, not the identity section the writer puts last.
  flipped[flipped.size() / 2] = static_cast<char>(flipped[flipped.size() / 2] ^ 0x55);
  REQUIRE(io::write_file(path, flipped) == io::Status::Ok);
  REQUIRE(probe_texture_file(path, source_hash, build_key, size, &error));
  CHECK(build_key == data.build_key);
  TextureData full;
  CHECK_FALSE(read_texture_file(path, full, &error));
}

// **A chain's tail, read by range** (R172 stage 1; texture.md, "Levels resident by what the frame
// samples"): from every level of a colour map and of a normal map with its variance chain, the
// tail read from the file is the tail cut from the whole read, field by field and byte by byte,
// its level 0 the chain's level `first` and its blocks that level's.
TEST_CASE("texture file: the tail from a level reads by range what the whole read holds") {
  const test::TempDir tmp("texture_tail");
  Vector<u8> pixels;
  test_fixtures::normal_image(37, 21, pixels);
  TextureBuildOptions normal_options;
  normal_options.normal_map = true;
  TextureData normal;
  std::string error;
  REQUIRE(build_texture({pixels.data(), pixels.size()}, 37, 21, 4, normal_options, normal, nullptr,
                        &error));
  REQUIRE(!normal.normal_variance.empty());
  for (const TextureData& whole : {make_fixture(), normal}) {
    const auto path = tmp.file("tail.tex");
    REQUIRE(write_texture_file(path, whole, &error));
    for (u32 first = 0; first < whole.levels.size(); ++first) {
      INFO("level " << first << " of " << whole.levels.size());
      TextureData cut;
      REQUIRE(texture_levels_from(whole, first, cut));
      TextureData read;
      REQUIRE_MESSAGE(read_texture_file_levels(path, first, read, &error), error);
      check_equal(cut, read);
      CHECK(read.width == texture_level_extent(whole.width, first));
      CHECK(read.height == texture_level_extent(whole.height, first));
      REQUIRE(read.levels.size() == whole.levels.size() - first);
      for (u32 l = 0; l < read.levels.size(); ++l) {
        const std::span<const u8> a = read.level_bytes(l);
        const std::span<const u8> b = whole.level_bytes(first + l);
        REQUIRE(a.size() == b.size());
        CHECK(std::memcmp(a.data(), b.data(), a.size()) == 0);
        const std::span<const u8> va = read.normal_variance_level_bytes(l);
        const std::span<const u8> vb = whole.normal_variance_level_bytes(first + l);
        REQUIRE(va.size() == vb.size());
        if (!va.empty()) CHECK(std::memcmp(va.data(), vb.data(), va.size()) == 0);
      }
    }
    TextureData past;
    CHECK_FALSE(texture_levels_from(whole, whole.levels.size(), past));
    CHECK_FALSE(read_texture_file_levels(path, whole.levels.size(), past, &error));
  }
}

// Hostile sizes (T190, docs/experiments/fuzzing-design.md): a chain whose every field agrees with
// its stated size, built by a function, so the only thing wrong is the size itself.
namespace hostile_texture {

// One BC4 level `width` x 4: valid as a container, 128 KiB at 65,536 wide.
TextureData strip(u32 width) {
  TextureData data;
  data.format = TextureFormat::bc4;
  data.width = width;
  data.height = 4;
  TextureFileLevel level;
  level.width = width;
  level.height = 4;
  level.bytes = texture_level_bytes(TextureFormat::bc4, width, 4);
  data.levels.push_back(level);
  data.data.resize(static_cast<u32>(level.bytes));
  return data;
}

}  // namespace hostile_texture

TEST_CASE("texture file hostile: a side past what the build writes is refused, not handed on") {
  std::string error;
  CHECK_MESSAGE(validate_texture(hostile_texture::strip(16384), &error), error);
  CHECK_FALSE(validate_texture(hostile_texture::strip(65536), &error));
  CHECK(error.find("65536x4, past the 16384 a side") != std::string::npos);
  CHECK_FALSE(validate_texture(hostile_texture::strip(16385), &error));
  // The reader validates what it read with the same function, so a file stating the size is
  // refused by the same sentence; the writer will not write one.
  const test::TempDir tmp("engine_texture_hostile");
  CHECK_FALSE(write_texture_file(tmp.file("wide.tex"), hostile_texture::strip(65536), &error));
}
