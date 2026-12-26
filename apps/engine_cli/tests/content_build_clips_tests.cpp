// End to end (T84; docs/subsystems/protocol.md, "The day-one operations"): **engine-host's
// `content.build` builds a manifest's "clips" as `engine-content build-all` does**: the same bytes
// under the same key, skipped when up to date, answered in the manifest's order at any job count,
// one bad clip failing alone, and every path of an entry admitted by the host's roots before
// anything at all is built. In a build without the audio capability both hosts build the meshes and
// say that the clips were not.
//
// The sound is a tone each case writes as a WAV into its own scratch directory, from integers, so
// nothing binary is committed and the bytes are the same everywhere. Each call is one engine-host
// answering one request. No case opens a GPU device.
#include <core/json/json.h>
#include <core/platform/process.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;

namespace {

struct Run {
  i32 exit_code = -1;
  std::string out;
};

Run run(const std::vector<std::string>& args, bool merge_stderr = false) {
  std::vector<std::string_view> argv(args.begin(), args.end());
  platform::Process p;
  std::string error;
  Run r;
  if (!p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error, merge_stderr)) {
    FAIL("cannot spawn " << args[0] << ": " << error);
    return r;
  }
  p.close_stdin();
  p.read_all(r.out);
  r.exit_code = p.wait();
  return r;
}

Run build_all(const std::string& manifest, bool merge_stderr = false) {
  return run({test::app_path(ENGINE_CONTENT_PATH), "build-all", manifest}, merge_stderr);
}

// The JSON objects a run printed, a line each.
std::vector<JsonValue> json_lines(const std::string& out) {
  std::vector<JsonValue> lines;
  usize begin = 0;
  while (begin < out.size()) {
    usize end = out.find('\n', begin);
    if (end == std::string::npos) end = out.size();
    JsonValue value;
    if (parse_json(std::string_view(out).substr(begin, end - begin), value).ok && value.is_object())
      lines.push_back(std::move(value));
    begin = end + 1;
  }
  return lines;
}

// `content.build` with `params` against one engine-host under `roots`, each a `--root` spec: the
// whole response, a result or an error.
JsonValue content_build(const std::vector<std::string>& roots, const std::string& params) {
  std::vector<std::string> args = {test::app_path(ENGINE_HOST_PATH)};
  for (const std::string& root : roots) {
    args.push_back("--root");
    args.push_back(root);
  }
  args.push_back("--request");
  args.push_back(R"({"jsonrpc":"2.0","id":1,"method":"content.build","params":)" + params + "}");
  const Run r = run(args);
  JsonValue response;
  REQUIRE_MESSAGE(parse_json(r.out, response).ok, r.out);
  return response;
}

const JsonValue& at(const JsonValue& o, std::string_view key) {
  const JsonValue* v = o.find(key);
  REQUIRE_MESSAGE(v != nullptr, "missing '" << std::string(key) << "'");
  return *v;
}

const JsonValue& result_of(const JsonValue& response) {
  REQUIRE_MESSAGE(response.find("result") != nullptr, write_json(response));
  return at(response, "result");
}

u64 number(const JsonValue& o, std::string_view key) {
  u64 out = 0;
  const JsonValue* v = o.find(key);
  return v != nullptr && v->get_u64(out) ? out : ~u64{0};
}

std::string text(const JsonValue& o, std::string_view key) {
  std::string_view out;
  const JsonValue* v = o.find(key);
  return v != nullptr && v->get_string(out) ? std::string(out) : std::string();
}

std::string json_string(const std::string& s) { return write_json(JsonValue(s)); }

bool write_text(const std::string& path, const std::string& body) {
  std::ofstream file(path, std::ios::binary);
  file << body;
  return file.good();
}

void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}

void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  put_u32(out, bits);
}

// A flat grid of 8 x 8 quads as `<dir>/grid.gltf` and `grid.bin`: positions, normals, UVs and
// 32-bit indices under one material (ops_tests.cpp's, with nothing a case here looks at).
bool write_grid(const std::string& dir) {
  constexpr u32 k_quads = 8;
  constexpr u32 k_side = k_quads + 1;
  std::vector<u8> bin;
  for (u32 j = 0; j < k_side; ++j) {
    for (u32 i = 0; i < k_side; ++i) {
      put_f32(bin, static_cast<f32>(i));
      put_f32(bin, 0.0f);
      put_f32(bin, static_cast<f32>(j));
    }
  }
  const u32 normals = static_cast<u32>(bin.size());
  for (u32 v = 0; v < k_side * k_side; ++v) {
    put_f32(bin, 0.0f);
    put_f32(bin, 1.0f);
    put_f32(bin, 0.0f);
  }
  const u32 uvs = static_cast<u32>(bin.size());
  for (u32 j = 0; j < k_side; ++j) {
    for (u32 i = 0; i < k_side; ++i) {
      put_f32(bin, static_cast<f32>(i) / static_cast<f32>(k_quads));
      put_f32(bin, static_cast<f32>(j) / static_cast<f32>(k_quads));
    }
  }
  const u32 indices = static_cast<u32>(bin.size());
  for (u32 j = 0; j < k_quads; ++j) {
    for (u32 i = 0; i < k_quads; ++i) {
      const u32 a = j * k_side + i;
      const u32 b = (j + 1) * k_side + i;
      for (const u32 v : {a, b, a + 1, a + 1, b, b + 1})
        put_u32(bin, v);
    }
  }
  const u32 total = static_cast<u32>(bin.size());
  const auto view = [](u32 offset, u32 length) {
    return "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) +
           ",\"byteLength\":" + std::to_string(length) + "}";
  };
  const std::string count = std::to_string(k_side * k_side);
  const std::string extent = std::to_string(k_quads);
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"buffers\":[{\"uri\":\"grid.bin\",\"byteLength\":" +
      std::to_string(total) + "}],\"bufferViews\":[" + view(0, normals) + "," +
      view(normals, uvs - normals) + "," + view(uvs, indices - uvs) + "," +
      view(indices, total - indices) +
      "],\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":" + count +
      ",\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[" + extent + ",0," + extent +
      "]},{\"bufferView\":1,\"componentType\":5126,\"count\":" + count +
      ",\"type\":\"VEC3\"},{\"bufferView\":2,\"componentType\":5126,\"count\":" + count +
      ",\"type\":\"VEC2\"},{\"bufferView\":3,\"componentType\":5125,\"count\":" +
      std::to_string(k_quads * k_quads * 6) +
      ",\"type\":\"SCALAR\"}],\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":"
      "[1,1,1,1]}}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,"
      "\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],\"nodes\":[{\"mesh\":0}],"
      "\"scenes\":[{\"nodes\":[0]}],\"scene\":0}";
  std::ofstream data(dir + "/grid.bin", std::ios::binary);
  data.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
  return data.good() && write_text(dir + "/grid.gltf", json);
}

// A tone as a mono 16-bit WAV at 48 kHz: a triangle wave of `period` frames, from integers.
std::string tone(u32 frames, u32 period) {
  std::string out;
  const auto u16le = [&out](u32 v) {
    out.push_back(static_cast<char>(v & 0xffu));
    out.push_back(static_cast<char>((v >> 8) & 0xffu));
  };
  const auto u32le = [&u16le](u32 v) {
    u16le(v & 0xffffu);
    u16le(v >> 16);
  };
  constexpr u32 k_rate = 48000;
  const u32 data_bytes = frames * 2;
  out += "RIFF";
  u32le(36 + data_bytes);
  out += "WAVEfmt ";
  u32le(16);
  u16le(1);  // PCM
  u16le(1);  // channels
  u32le(k_rate);
  u32le(k_rate * 2);
  u16le(2);
  u16le(16);
  out += "data";
  u32le(data_bytes);
  for (u32 i = 0; i < frames; ++i) {
    const u32 phase = i % period;
    const u32 height = phase * 2 < period ? phase : period - phase;
    u16le(height * 16000 / period);
  }
  return out;
}

}  // namespace

// The build's own word for "audio is here" (`TARGET engine::audio`), never the programs'. The step
// registers itself, so the one new way to lose it is a program that links the capability without
// the registration; a case that asked the program what it has, and skipped what it lacks, would
// pass then. These cases fail instead.
#if defined(ENGINE_CLI_TESTS_AUDIO)

namespace {

std::string read_bytes(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

i64 error_code(const JsonValue& response) {
  const JsonValue* error = response.find("error");
  if (error == nullptr) return 0;
  i64 value = -1;
  const JsonValue* code = error->find("code");
  return code != nullptr && code->get_i64(value) ? value : -1;
}

bool is_true(const JsonValue& o, std::string_view key) {
  bool out = false;
  const JsonValue* v = o.find(key);
  return v != nullptr && v->get_bool(out) && out;
}

constexpr i64 k_not_found = 1003;  // the roots' one answer, for a refused path and a missing one
constexpr i64 k_invalid_argument = 1004;

// Two directories a host is given, `in` to read and `out` to write, with a grid and a tone in `in`
// and a tone beside them that is under neither.
struct TwoRoots {
  test::TempDir tmp;
  std::string in;
  std::string out;
  std::vector<std::string> specs;

  explicit TwoRoots(std::string_view name) : tmp(name) {
    REQUIRE(tmp.ok());
    in = tmp.file("in");
    out = tmp.file("out");
    REQUIRE(std::filesystem::create_directories(in));
    REQUIRE(std::filesystem::create_directories(out));
    REQUIRE(write_grid(in));
    REQUIRE(write_text(in + "/tone.wav", tone(2400, 109)));
    REQUIRE(write_text(tmp.file("beyond.wav"), tone(2400, 90)));
    specs = {"in=" + in, "out=" + out + ":rw"};
  }

  // A manifest in `in` whose mesh and first clip are good, then `clip`; built with every output
  // named and no cache.
  JsonValue build(const std::string& clip) const {
    const std::string manifest = in + "/content.json";
    REQUIRE(write_text(manifest,
                       R"({"meshes":[{"source":"grid.gltf","output":"../out/grid.clusters"}],)"
                       R"("clips":[{"source":"tone.wav","output":"../out/tone.clip"})" +
                           (clip.empty() ? std::string() : "," + clip) + "]}"));
    return content_build(specs, "{\"manifest\":" + json_string(manifest) + ",\"stats\":false}");
  }
};

}  // namespace

TEST_CASE("content build clips: build-all and content.build give one manifest the same bytes") {
  const test::TempDir tmp("cli_content_clips");
  REQUIRE(tmp.ok());
  // One grid and one tone for both, each host's outputs in a directory of its own: a container
  // records its source's path. The tool records it as it was given and the host as the roots
  // resolved it, so the tool is given the directory resolved.
  const std::string dir = std::filesystem::canonical(tmp.native()).generic_string();
  REQUIRE(write_grid(dir));
  REQUIRE(write_text(dir + "/tone.wav", tone(4800, 109)));
  for (const char* name : {"cli", "host"}) {
    const std::string side(name);
    REQUIRE(std::filesystem::create_directories(dir + "/" + side));
    REQUIRE(write_text(dir + "/" + side + ".json",
                       R"({"meshes":[{"source":"grid.gltf","output":")" + side +
                           R"(/grid.clusters"}],"clips":[{"source":"tone.wav","output":")" + side +
                           R"(/tone.clip"}]})"));
  }
  const Run by_tool = build_all(dir + "/cli.json");
  REQUIRE_MESSAGE(by_tool.exit_code == 0, by_tool.out);
  const std::vector<JsonValue> lines = json_lines(by_tool.out);
  REQUIRE(lines.size() == 3);  // the mesh, the clip and the summary
  const JsonValue& tool_clip = lines[1];
  REQUIRE(text(tool_clip, "step") == "audio");
  // Present, so that no comparison below is between two keys that are both missing.
  for (const char* key : {"source_hash", "build_key", "bytes", "frames", "hash"}) {
    CAPTURE(std::string(key));
    REQUIRE(tool_clip.find(key) != nullptr);
  }

  const std::vector<std::string> roots = {test::scratch_root_spec()};
  const std::string named = "{\"manifest\":" + json_string(dir + "/host.json") + ",\"stats\":false";
  const JsonValue first = content_build(roots, named + "}");
  const JsonValue& built = result_of(first);
  CHECK(is_true(built, "ok"));
  CHECK(at(built, "warnings").size() == 0);
  CHECK(number(built, "built") == 1);  // the meshes' counts stay the meshes'
  CHECK(number(built, "derived_built") == 1);
  CHECK(number(built, "derived_failed") == 0);
  REQUIRE(at(built, "outputs").size() == 1);
  REQUIRE(at(built, "derived").size() == 1);
  const JsonValue& clip = at(built, "derived")[0];
  CHECK(text(clip, "step") == "audio");
  CHECK(text(clip, "status") == "built");
  CHECK(text(clip, "path").ends_with("/tone.clip"));
  // The source by a root's name and a path under it, as a mesh's is.
  CHECK(text(clip, "source").rfind("tests://", 0) == 0);
  CHECK(text(clip, "source").ends_with("/tone.wav"));
  CHECK(at(clip, "cached") == JsonValue(false));
  // The tool's line for the clip says the same of it.
  CHECK(number(clip, "source_hash") == number(tool_clip, "source_hash"));
  CHECK(number(clip, "build_key") == number(tool_clip, "build_key"));
  CHECK(number(clip, "bytes") == number(tool_clip, "bytes"));
  CHECK(number(at(clip, "report"), "frames") == number(tool_clip, "frames"));
  CHECK(number(at(clip, "report"), "hash") == number(tool_clip, "hash"));

  const std::string clip_bytes = read_bytes(tmp.file("host/tone.clip"));
  REQUIRE_FALSE(clip_bytes.empty());
  const bool same_clip = clip_bytes == read_bytes(tmp.file("cli/tone.clip"));
  CHECK_MESSAGE(same_clip, "the two hosts' clips differ");
  const std::string mesh_bytes = read_bytes(tmp.file("host/grid.clusters"));
  REQUIRE_FALSE(mesh_bytes.empty());
  const bool same_mesh = mesh_bytes == read_bytes(tmp.file("cli/grid.clusters"));
  CHECK_MESSAGE(same_mesh, "the two hosts' containers differ");

  // Again: both record this source and this build, so both are the answer already.
  const JsonValue second = content_build(roots, named + "}");
  const JsonValue& again = result_of(second);
  CHECK(is_true(again, "ok"));
  CHECK(number(again, "skipped") == 1);
  CHECK(number(again, "derived_skipped") == 1);
  CHECK(number(again, "derived_built") == 0);
  REQUIRE(at(again, "derived").size() == 1);
  const JsonValue& skipped = at(again, "derived")[0];
  CHECK(text(skipped, "status") == "skipped");
  CHECK(number(skipped, "build_key") == number(clip, "build_key"));
  CHECK(number(skipped, "bytes") == number(clip, "bytes"));
  CHECK(at(skipped, "report").is_null());

  // `force` builds both again, to the same bytes.
  const JsonValue third = content_build(roots, named + ",\"force\":true}");
  const JsonValue& forced = result_of(third);
  CHECK(number(forced, "built") == 1);
  CHECK(number(forced, "derived_built") == 1);
  const bool same_again = clip_bytes == read_bytes(tmp.file("host/tone.clip"));
  CHECK_MESSAGE(same_again, "a forced build changed the clip");
}

TEST_CASE("content build clips: a manifest of clips alone keeps its order at one job and eight") {
  const test::TempDir tmp("cli_content_clips_order");
  REQUIRE(tmp.ok());
  // The longest first, so that at eight jobs the entries finish in another order than they stand.
  constexpr u32 k_clips = 8;
  std::string entries;
  for (u32 i = 0; i < k_clips; ++i) {
    const std::string name = "tone" + std::to_string(i) + ".wav";
    REQUIRE(write_text(tmp.file(name), tone((k_clips - i) * 24000, 60 + i)));
    entries += (i > 0 ? ",{\"source\":\"" : "{\"source\":\"") + name + "\"}";
  }
  const std::string manifest = tmp.file("clips.json");
  REQUIRE(write_text(manifest, "{\"clips\":[" + entries + "]}"));
  std::vector<u64> keys;
  std::vector<u64> hashes;
  for (const u32 jobs : {1u, 8u}) {
    CAPTURE(jobs);
    const std::string ddc = tmp.file("ddc" + std::to_string(jobs));
    const JsonValue response = content_build(
        {test::scratch_root_spec()}, "{\"manifest\":" + json_string(manifest) +
                                         ",\"cache\":true,\"ddc\":" + json_string(ddc) +
                                         ",\"jobs\":" + std::to_string(jobs) + "}");
    const JsonValue& result = result_of(response);
    CHECK(is_true(result, "ok"));
    CHECK(at(result, "outputs").size() == 0);
    CHECK(number(result, "built") == 0);
    CHECK(number(result, "derived_built") == k_clips);
    const JsonValue& derived = at(result, "derived");
    REQUIRE(derived.size() == k_clips);
    for (u32 i = 0; i < k_clips; ++i) {
      CAPTURE(i);
      CHECK(text(derived[i], "source").ends_with("/tone" + std::to_string(i) + ".wav"));
      CHECK(text(derived[i], "status") == "built");
      CHECK(at(derived[i], "cached") == JsonValue(true));
      const std::string path = text(derived[i], "path");
      CHECK(path.find("/clips/") != std::string::npos);
      CHECK(std::filesystem::exists(path));
      // The key says which entry stands here, the file's own hash that its bytes are the same.
      // Both are there, or two that are missing would compare equal.
      REQUIRE(derived[i].find("build_key") != nullptr);
      const u64 key = number(derived[i], "build_key");
      REQUIRE(at(derived[i], "report").find("hash") != nullptr);
      const u64 hash = number(at(derived[i], "report"), "hash");
      if (keys.size() < k_clips) {
        keys.push_back(key);
        hashes.push_back(hash);
      } else {
        CHECK(key == keys[i]);
        CHECK(hash == hashes[i]);
      }
    }
  }
}

TEST_CASE("content build clips: a clip that fails is named and the others are built") {
  const test::TempDir tmp("cli_content_clips_bad");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("a.wav"), tone(2400, 109)));
  REQUIRE(write_text(tmp.file("junk.wav"), std::string(512, 'x')));
  REQUIRE(write_text(tmp.file("b.wav"), tone(2400, 90)));
  const std::string manifest = tmp.file("clips.json");
  REQUIRE(write_text(manifest, R"({"clips":[{"source":"a.wav","output":"a.clip"},)"
                               R"({"source":"junk.wav","output":"junk.clip"},)"
                               R"({"source":"missing.wav","output":"missing.clip"},)"
                               R"({"source":"b.wav","output":"b.clip"}]})"));
  const JsonValue response = content_build({test::scratch_root_spec()},
                                           "{\"manifest\":" + json_string(manifest) + "}");
  const JsonValue& result = result_of(response);  // a failed entry is a result, not an error
  CHECK(at(result, "ok") == JsonValue(false));
  CHECK(number(result, "failed") == 0);
  CHECK(number(result, "derived_built") == 2);
  CHECK(number(result, "derived_failed") == 2);
  const JsonValue& derived = at(result, "derived");
  REQUIRE(derived.size() == 4);
  CHECK(text(derived[0], "status") == "built");
  CHECK(text(derived[1], "status") == "failed");
  CHECK(text(derived[1], "source").ends_with("/junk.wav"));
  CHECK(text(derived[1], "rule") == "derived.build");
  const std::string why = text(derived[1], "error");
  CHECK_MESSAGE(why.find("the decoders refused it") != std::string::npos, why);
  CHECK_MESSAGE(why.find("tests://") != std::string::npos, why);  // no directory of the machine
  CHECK_MESSAGE(why.find(tmp.path()) == std::string::npos, why);
  CHECK(text(derived[2], "status") == "failed");
  CHECK(text(derived[2], "rule") == "source.unreadable");
  CHECK(text(derived[3], "status") == "built");
  CHECK(std::filesystem::exists(tmp.file("a.clip")));
  CHECK(std::filesystem::exists(tmp.file("b.clip")));
  CHECK_FALSE(std::filesystem::exists(tmp.file("junk.clip")));
}

TEST_CASE("content build clips: a clip's source outside the roots refuses the whole call") {
  const TwoRoots roots("cli_content_clips_source");
  const std::string beyond = roots.tmp.file("beyond.wav");
  for (const std::string& source : {std::string("../beyond.wav"), beyond}) {
    CAPTURE(source);
    const JsonValue refused =
        roots.build("{\"source\":" + json_string(source) + ",\"output\":\"../out/beyond.clip\"}");
    CHECK_MESSAGE(error_code(refused) == k_not_found, write_json(refused));
    CHECK(text(at(at(refused, "error"), "data"), "field") == "manifest.source");
    // Before anything is built: not the mesh and the clip that stand before it either.
    CHECK(std::filesystem::is_empty(roots.out));
  }
  // The same manifest without that entry builds, so the entry is what was refused.
  const JsonValue good = roots.build("");
  CHECK_MESSAGE(is_true(result_of(good), "ok"), write_json(good));
  CHECK(std::filesystem::exists(roots.out + "/grid.clusters"));
  CHECK(std::filesystem::exists(roots.out + "/tone.clip"));
}

TEST_CASE("content build clips: a clip's output in a read-only root refuses the whole call") {
  const TwoRoots roots("cli_content_clips_output");
  // Beside its source, in the root the host may only read; then under no root at all.
  for (const char* output : {"copy.clip", "../beyond.clip"}) {
    CAPTURE(std::string(output));
    const JsonValue refused =
        roots.build(std::string(R"({"source":"tone.wav","output":")") + output + "\"}");
    CHECK_MESSAGE(error_code(refused) == k_not_found, write_json(refused));
    CHECK(text(at(at(refused, "error"), "data"), "field") == "manifest.output");
    CHECK(std::filesystem::is_empty(roots.out));
  }
  CHECK_FALSE(std::filesystem::exists(roots.in + "/copy.clip"));
  CHECK_FALSE(std::filesystem::exists(roots.tmp.file("beyond.clip")));
}

TEST_CASE("content build clips: a clip with no output and no cache refuses the whole call") {
  const TwoRoots roots("cli_content_clips_nowhere");
  const JsonValue refused = roots.build(R"({"source":"tone.wav"})");
  CHECK_MESSAGE(error_code(refused) == k_invalid_argument, write_json(refused));
  const std::string why = text(at(refused, "error"), "message");
  CHECK_MESSAGE(why.find("has no \"output\" and cache was not asked for") != std::string::npos,
                why);
  CHECK(std::filesystem::is_empty(roots.out));
  // And the tool, which has no roots, refuses the manifest the host was given.
  CHECK(build_all(roots.in + "/content.json").exit_code == 1);
  CHECK(std::filesystem::is_empty(roots.out));
}

#else

TEST_CASE("content build clips: without audio both hosts build the meshes and say the clips not") {
  const test::TempDir tmp("cli_content_clips_absent");
  REQUIRE(tmp.ok());
  REQUIRE(write_grid(tmp.path()));
  REQUIRE(write_text(tmp.file("tone.wav"), tone(2400, 109)));
  const std::string manifest = tmp.file("content.json");
  REQUIRE(write_text(manifest, R"({"meshes":[{"source":"grid.gltf","output":"grid.clusters"}],)"
                               R"("clips":[{"source":"tone.wav","output":"tone.clip"}]})"));
  const JsonValue response = content_build({test::scratch_root_spec()},
                                           "{\"manifest\":" + json_string(manifest) + "}");
  const JsonValue& result = result_of(response);
  CHECK(number(result, "built") == 1);
  CHECK(at(result, "derived").size() == 0);
  REQUIRE(at(result, "warnings").size() == 1);
  const JsonValue& warning = at(result, "warnings")[0];
  CHECK(text(warning, "path") == "derived.step_not_built");
  const std::string why = text(warning, "message");
  CHECK_MESSAGE(why.find("\"clips\"") != std::string::npos, why);
  CHECK(std::filesystem::exists(tmp.file("grid.clusters")));
  CHECK_FALSE(std::filesystem::exists(tmp.file("tone.clip")));

  // The tool's warning is a log record on stderr; its lines on stdout and its exit are the meshes'.
  const Run tool = build_all(manifest, true);
  CHECK_MESSAGE(tool.exit_code == 0, tool.out);
  CHECK_MESSAGE(tool.out.find("derived.step_not_built") != std::string::npos, tool.out);
  const Run lines = build_all(manifest);
  CHECK_MESSAGE(lines.exit_code == 0, lines.out);
  CHECK_MESSAGE(lines.out.find("derived.step_not_built") == std::string::npos, lines.out);
  CHECK_MESSAGE(json_lines(lines.out).size() == 2, lines.out);  // the mesh and the summary

  // Clips alone leave nothing to build: both refuse, and say which array has no step here.
  const std::string alone = tmp.file("clips.json");
  REQUIRE(write_text(alone, R"({"clips":[{"source":"tone.wav","output":"tone.clip"}]})"));
  const JsonValue refused = content_build({test::scratch_root_spec()},
                                          "{\"manifest\":" + json_string(alone) + "}");
  REQUIRE_MESSAGE(refused.find("error") != nullptr, write_json(refused));
  const std::string said = text(at(refused, "error"), "message");
  CHECK_MESSAGE(said.find("\"clips\" are not built") != std::string::npos, said);
  const Run tool_refused = build_all(alone, true);
  CHECK(tool_refused.exit_code == 1);
  CHECK_MESSAGE(tool_refused.out.find("\"clips\" are not built") != std::string::npos,
                tool_refused.out);
}

#endif
