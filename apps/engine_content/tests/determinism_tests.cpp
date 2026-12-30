// The content build's output is a function of its input on every toolchain (ADR-0035,
// docs/subsystems/geometry.md "The same bytes from every toolchain"), end to end: a GLB whose every
// number is the same float on every compiler goes through `engine-content build` — the import with
// a rotated, scaled and translated node, so the node transform and the inverse-transpose normals
// are arithmetic the test sees, two primitives with a material each, the UV repair, the weld, the
// per-primitive DAGs and their merge, the pages — and `engine-content info` reports the hash of
// every section, which is compared with the table committed here. geometry's
// `determinism_tests.cpp` pins the builder alone; this pins what the import adds. Taken on MSVC;
// see that file's header for what a failure means and what it does not.
#include <core/json/json.h>
#include <core/platform/process.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace engine;

namespace {

void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}

void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  put_u32(out, bits);
}

// A 129 x 129 heightfield of integer bumps (every coordinate a quarter unit or a multiple of 2^-16,
// so exact), a normal of its own at every vertex, UVs of 1/128, and two primitives — the cells left
// of column 64 and the rest — over one vertex buffer, each with its own material. The node puts it
// through a rotation about +X (the quaternion 0.6, 0, 0, 0.8, which a C library parses to the same
// floats everywhere), a non-uniform scale and a translation.
bool write_fixture(const std::string& path) {
  constexpr u32 n = 129;
  constexpr i64 half = (n - 1) / 2;
  std::vector<u8> bin;
  for (u32 z = 0; z < n; ++z) {
    for (u32 x = 0; x < n; ++x) {
      const i64 u = static_cast<i64>(x) - half;
      const i64 v = static_cast<i64>(z) - half;
      const i64 d2 = (u - 4) * (u - 4) + (v + 3) * (v + 3);
      const i64 h = (d2 < 100 ? (100 - d2) * (100 - d2) : 0) + ((u * 5 + v * 11) % 7 + 7) % 7;
      put_f32(bin, static_cast<f32>(u) * 0.25f);
      put_f32(bin, static_cast<f32>(h) / 65536.0f);
      put_f32(bin, static_cast<f32>(v) * 0.25f);
    }
  }
  // A different normal at every vertex, none of them axis-aligned, so the inverse transpose
  // multiplies each by something other than zero and one and the import's renormalization rounds:
  // that is where a fused multiply-add shows, as a snorm16 step now and then. They are exact binary
  // fractions and not unit, which the import does not require: it normalizes after the transform.
  // (The narrow leak geometry.md describes — one fused copy of `dot` chosen by the linker — moved a
  // handful of normal components in three Khronos samples and none of this fixture's; what this
  // case guards is everything coarser, which is what contraction in the content build's own code
  // does: GCC's engine-content from before ADR-0035 fails it in thirteen sections.)
  const u32 normal_offset = static_cast<u32>(bin.size());
  for (u32 z = 0; z < n; ++z) {
    for (u32 x = 0; x < n; ++x) {
      put_f32(bin, (static_cast<f32>(x) - 64.0f) / 64.0f + 0.1875f);
      put_f32(bin, 1.0f);
      put_f32(bin, (static_cast<f32>(z) - 64.0f) / 128.0f - 0.09375f);
    }
  }
  const u32 uv_offset = static_cast<u32>(bin.size());
  for (u32 z = 0; z < n; ++z) {
    for (u32 x = 0; x < n; ++x) {
      put_f32(bin, static_cast<f32>(x) / 128.0f);
      put_f32(bin, static_cast<f32>(z) / 128.0f);
    }
  }
  const u32 index_offset = static_cast<u32>(bin.size());
  u32 counts[2] = {0, 0};
  for (u32 part = 0; part < 2; ++part) {
    for (u32 z = 0; z + 1 < n; ++z) {
      for (u32 x = 0; x + 1 < n; ++x) {
        if ((x < 64 ? 0u : 1u) != part) continue;
        const u32 a = z * n + x;
        for (const u32 i : {a, a + n, a + 1, a + 1, a + n, a + n + 1})
          put_u32(bin, i);
        counts[part] += 6;
      }
    }
  }
  auto num = [](u32 v) { return std::to_string(v); };
  const u32 vertex_bytes = n * n * 12;
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0,\"translation\":[2.5,-1,0.25],\"rotation\":[0.6,0,0,0.8],"
      "\"scale\":[1.5,0.75,1.25]}],"
      "\"meshes\":[{\"primitives\":["
      "{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}"
      ","
      "{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":4,\"material\":1}"
      "]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[1,0.5,0.25,1]}},"
      "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.25,0.5,1,1],\"roughnessFactor\":0.5}}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":" +
      num(n * n) +
      ",\"type\":\"VEC3\",\"min\":[-16,0,-16],\"max\":[16,1,16]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":" +
      num(n * n) +
      ",\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":" +
      num(n * n) +
      ",\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"byteOffset\":0,\"componentType\":5125,\"count\":" +
      num(counts[0]) +
      ",\"type\":\"SCALAR\"},"
      "{\"bufferView\":3,\"byteOffset\":" +
      num(counts[0] * 4) + ",\"componentType\":5125,\"count\":" + num(counts[1]) +
      ",\"type\":\"SCALAR\"}],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
      num(vertex_bytes) + "},{\"buffer\":0,\"byteOffset\":" + num(normal_offset) +
      ",\"byteLength\":" + num(vertex_bytes) + "},{\"buffer\":0,\"byteOffset\":" + num(uv_offset) +
      ",\"byteLength\":" + num(n * n * 8) + "},{\"buffer\":0,\"byteOffset\":" + num(index_offset) +
      ",\"byteLength\":" + num((counts[0] + counts[1]) * 4) +
      "}],\"buffers\":[{\"byteLength\":" + num(static_cast<u32>(bin.size())) + "}]}";
  while (json.size() % 4 != 0)
    json += ' ';
  std::vector<u8> glb;
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(json.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  glb.insert(glb.end(), json.begin(), json.end());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  std::ofstream f(path, std::ios::binary);
  if (!f.is_open()) return false;
  f.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return f.good();
}

struct Output {
  i32 exit_code = -1;
  std::string text;
};

Output run(std::vector<std::string> args) {
  static const std::string exe = test::app_path(ENGINE_APP_PATH);
  std::vector<std::string_view> argv;
  argv.push_back(exe);
  for (const std::string& a : args)
    argv.push_back(a);
  platform::Process p;
  std::string error;
  Output out;
  if (!p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error)) {
    FAIL("cannot spawn engine-content: " << error);
    return out;
  }
  p.close_stdin();
  p.read_all(out.text);
  out.exit_code = p.wait();
  return out;
}

struct SectionHash {
  u32 kind;
  u64 hash;
};

// The section the container keeps its source path in: the path as the build was given it, which
// is this test's scratch directory and different on every run, so it is left out of the table.
constexpr u32 k_source_path_kind = 14;

// Taken on MSVC 14.51, 2026-09-24, at k_cluster_cache_version 13 — which section 15 (the source
// hash and the build key over it) carries, so a version bump moves that row and only that row —
// and moved to 14 the same day, which moved row 15 and added row 32 (`textures`, empty: the
// fixture has no images), and to 15 the same day again, which moved row 15 and added row 33
// (`material_sampling`: one default record per material), and to 16 on 2026-10-10 for the zero-area
// repair, which moved row 15 alone (the fixture has no zero-area triangle); and on 2026-11-15 an
// import's build key took the loose-island rule (T147: `geometry::imported_lod_options`, no
// version moved), which moved row 15 alone again (the fixture is one connected surface, so the
// rule changes none of its triangles), and the same day its second leg renamed the rule in the
// key (a removed island's error is its covered size; coverage errors for a `MASK` part), which
// moved row 15 alone once more: the fixture has no island and no masked material, so no
// section 39 appears. 723 clusters. On 2026-12-28 it moved to 17 (G353) and the rule's constant in
// the key moved with it (G355), and row 15 alone moved again, here and in the two below; they were
// 0xd2c629572352cde7, 0xd53d63e31bcf7544 and 0xf8a9b0c2d896e8e4. The empty
// sections all hash to 0x9ca066f1a4ab2eea, `hash_bytes` of nothing.
constexpr SectionHash k_golden[] = {
    {1, 0xcf16170acf2289bdull},   // clusters
    {2, 0x490fb3784ad8b04eull},   // lod
    {3, 0x4078de21a7ff1cf2ull},   // vertices
    {4, 0xe91fb7caf7356d68ull},   // attributes
    {5, 0x3c84dda60b4858b4ull},   // triangles
    {6, 0x21aa9177d60a633bull},   // vertex_source
    {7, 0x12e205dad2935a73ull},   // level_cluster_counts
    {8, 0x919809e28cd5e273ull},   // cluster_material
    {9, 0xe1847fa60a0ef6c3ull},   // materials
    {10, 0x9ca066f1a4ab2eeaull},  // image_paths
    {11, 0x9ca066f1a4ab2eeaull},  // strings
    {12, 0xabbe4b9547eecfedull},  // scalars
    {13, 0x8de2d34a8650a3bcull},  // quantized
    {15, 0xecb7e2f68f011c32ull},  // source_hash: the source's hash and the build key
    {16, 0x4e5e346448e74edeull},  // pages
    {17, 0xcac3ebbc6dcebd3aull},  // page_children
    {18, 0x1d46f3ca5f069ef3ull},  // page_scalars
    {19, 0x9ca066f1a4ab2eeaull},  // skin
    {20, 0x1e3a02855f6b4e6bull},  // skin_scalars
    {21, 0x9ca066f1a4ab2eeaull},  // images
    {22, 0x9ca066f1a4ab2eeaull},  // image_bytes
    {23, 0x9ca066f1a4ab2eeaull},  // morph_channels
    {24, 0x9ca066f1a4ab2eeaull},  // morph_names
    {25, 0x9ca066f1a4ab2eeaull},  // morph_cluster_slices
    {26, 0x9ca066f1a4ab2eeaull},  // morph_slices
    {27, 0x9ca066f1a4ab2eeaull},  // morph_indices
    {28, 0x9ca066f1a4ab2eeaull},  // morph_deltas
    {29, 0x0893bb8449506c8bull},  // morph_scalars
    {30, 0x73c95020f80e9f79ull},  // vertex_ids
    {31, 0x89af6b25f28e6045ull},  // vertex_id_scalars
    {32, 0x9ca066f1a4ab2eeaull},  // textures: none, since the fixture has no images
    {33, 0x58857a9ce8175a5eull},  // material_sampling: the fixture's materials, at the defaults
};

// The rows the same fixture has of its own when the borders its parts share are held
// (`--part-borders`, G346, 2026-12-26, taken on MSVC): its two primitives share column 64, whose
// 129 points then stand at every level, so the coarse levels' sections differ, and row 15 with the
// build key. 729 clusters. Every other row is `k_golden`'s, `page_children` among them.
constexpr SectionHash k_golden_held[] = {
    {1, 0xb09f4a8e83eaf363ull},   // clusters
    {2, 0x3a69e5629a2102c1ull},   // lod
    {3, 0x41117847ac21f967ull},   // vertices
    {4, 0xad636632527f0fddull},   // attributes
    {5, 0x42e1fdb35f86f919ull},   // triangles
    {6, 0x0da110a36179a518ull},   // vertex_source
    {7, 0x6d201fb6f5fc0938ull},   // level_cluster_counts
    {8, 0xac91044106ad9272ull},   // cluster_material
    {12, 0xe4ecd440ccb432a8ull},  // scalars
    {13, 0xb1f6c1fd71befef8ull},  // quantized
    {15, 0x6ed3566be739e52aull},  // source_hash: the source's hash and the build key
    {16, 0xed02e5a0bcc3c24cull},  // pages
    {30, 0x2fe55811e957e7c3ull},  // vertex_ids
};

// The one row that is its own when its closed parts are bounded (`--bound-closed-parts`, G351,
// 2026-12-27, taken on MSVC): the fixture's surface is open, so there is nothing to bound and only
// the build key differs.
constexpr SectionHash k_golden_bound = {15, 0x36612f6f867d626eull};  // source_hash

// The positions a build says it held.
u64 positions_held(const Output& built) {
  JsonValue line;
  REQUIRE(parse_json(built.text, line).ok);
  const JsonValue* borders = line.find("part_borders");
  REQUIRE(borders != nullptr);
  u64 positions = 0;
  REQUIRE(borders->find("positions") != nullptr);
  REQUIRE(borders->find("positions")->get_u64(positions));
  return positions;
}

// Whether a build's summary counts what bounding closed parts did (G351): all five counts, which
// only a build that was asked has, or none, which is the summary from before the rule. The groups
// simplified to nothing (G353) are counted in every import's, and said here, because a fixture with
// none keeps its sections to the bit through a change of what such a group becomes.
void check_bound_counts(const Output& built, bool asked) {
  JsonValue line;
  REQUIRE(parse_json(built.text, line).ok);
  const JsonValue* loose = line.find("loose_islands");
  REQUIRE(loose != nullptr);
  REQUIRE(loose->find("groups") != nullptr);
  u64 emptied = 0;
  REQUIRE(loose->find("emptied") != nullptr);
  REQUIRE(loose->find("emptied")->get_u64(emptied));
  MESSAGE("groups simplified to nothing: " << emptied);
  // And in every import's, the levels' vertices outside their source's box (G355). None here: no
  // part of the fixture is loose, so nothing of it is ever grown.
  u64 outside = 0;
  REQUIRE(loose->find("outside") != nullptr);
  REQUIRE(loose->find("outside")->get_u64(outside));
  CHECK(outside == 0);
  f64 farthest = 0.0;
  REQUIRE(loose->find("outside_farthest_m") != nullptr);
  REQUIRE(loose->find("outside_farthest_m")->get_f64(farthest));
  CHECK(farthest == 0.0);
  // What that box left no room for (G355): nothing either.
  for (const char* key : {"pairs_left", "cut_short"}) {
    CAPTURE(std::string(key));
    u64 count = 1;
    REQUIRE(loose->find(key) != nullptr);
    REQUIRE(loose->find(key)->get_u64(count));
    CHECK(count == 0);
  }
  f64 area_lost = 1.0;
  REQUIRE(loose->find("area_lost_m2") != nullptr);
  REQUIRE(loose->find("area_lost_m2")->get_f64(area_lost));
  CHECK(area_lost == 0.0);
  // And how tightly the clusters hold their triangles (R546), over the finest level and over every
  // level, whose clusters are the summary's own two counts; each set of figures in its order.
  const JsonValue* shape = line.find("cluster_shape");
  REQUIRE(shape != nullptr);
  for (const char* set : {"level_0", "all_levels"}) {
    CAPTURE(std::string(set));
    const JsonValue* of = shape->find(set);
    REQUIRE(of != nullptr);
    u64 in_set = 0, in_mesh = 1;
    REQUIRE(of->find("clusters") != nullptr);
    REQUIRE(of->find("clusters")->get_u64(in_set));
    const bool finest = std::string(set) == "level_0";
    const JsonValue* counted = line.find(finest ? "leaf_clusters" : "clusters");
    REQUIRE(counted != nullptr);
    REQUIRE(counted->get_u64(in_mesh));
    CHECK(in_set == in_mesh);
    for (const char* key : {"degenerate", "many_pieces"}) {
      CAPTURE(std::string(key));
      CHECK(of->find(key) != nullptr);
    }
    for (const char* key : {"spread", "pieces"}) {
      CAPTURE(std::string(key));
      const JsonValue* figures = of->find(key);
      REQUIRE(figures != nullptr);
      f64 median = 0.0, p95 = 0.0, worst = 0.0;
      REQUIRE(figures->find("median") != nullptr);
      REQUIRE(figures->find("median")->get_f64(median));
      REQUIRE(figures->find("p95") != nullptr);
      REQUIRE(figures->find("p95")->get_f64(p95));
      REQUIRE(figures->find("worst") != nullptr);
      REQUIRE(figures->find("worst")->get_f64(worst));
      CHECK(median > 0.0);
      CHECK(median <= p95);
      CHECK(p95 <= worst);
    }
  }
  for (const char* key :
       {"closed_parts", "open_parts", "closed_grown", "closed_left", "open_short"}) {
    CAPTURE(std::string(key));
    CHECK((loose->find(key) != nullptr) == asked);
  }
}

void check_sections(const std::string& out, const std::vector<SectionHash>& golden) {
  const Output info = run({"info", out});
  REQUIRE_MESSAGE(info.exit_code == 0, info.text);
  JsonValue summary;
  REQUIRE(parse_json(info.text, summary).ok);
  const JsonValue* sections = summary.find("sections");
  REQUIRE(sections != nullptr);
  REQUIRE(sections->is_array());

  std::vector<SectionHash> got;
  for (usize i = 0; i < sections->size(); ++i) {
    const JsonValue& s = (*sections)[i];
    u64 kind = 0;
    u64 hash = 0;
    const JsonValue* k = s.find("kind");
    const JsonValue* h = s.find("hash");
    REQUIRE(k != nullptr);
    REQUIRE(h != nullptr);
    REQUIRE(k->get_u64(kind));
    REQUIRE(h->get_u64(hash));
    if (kind == k_source_path_kind) continue;
    got.push_back(SectionHash{static_cast<u32>(kind), hash});
  }
  u64 clusters = 0;
  REQUIRE(summary.find("clusters") != nullptr);
  REQUIRE(summary.find("clusters")->get_u64(clusters));
  MESSAGE("fixture: " << clusters << " clusters");

  bool same = got.size() == golden.size();
  for (usize i = 0; same && i < got.size(); ++i)
    same = got[i].kind == golden[i].kind && got[i].hash == golden[i].hash;
  if (!same) {
    std::string table = "this build's table:\n";
    for (const SectionHash& s : got) {
      bool known = false;
      for (const SectionHash& g : golden)
        known = known || (g.kind == s.kind && g.hash == s.hash);
      char line[96];
      std::snprintf(line, sizeof(line), "    {%u, 0x%016llxull},%s\n", s.kind,
                    static_cast<unsigned long long>(s.hash), known ? "" : "  // <-- differs");
      table += line;
    }
    FAIL_CHECK("the container does not match the committed hashes; " << table);
  }
}

}  // namespace

TEST_CASE("engine-content: a build writes the committed bytes on every toolchain") {
  const test::TempDir tmp("engine_content_determinism");
  const std::string mesh = tmp.file("fixture.glb");
  REQUIRE(write_fixture(mesh));
  std::vector<SectionHash> golden(std::begin(k_golden), std::end(k_golden));

  const std::string out = tmp.file("fixture.clusters");
  const Output built = run({"build", mesh, out, "--jobs", "2"});
  REQUIRE_MESSAGE(built.exit_code == 0, built.text);
  CHECK(positions_held(built) == 0);  // nothing is held that was not asked for
  check_bound_counts(built, false);
  check_sections(out, golden);

  std::vector<SectionHash> bound = golden;
  for (SectionHash& row : bound) {
    if (row.kind == k_golden_bound.kind) row.hash = k_golden_bound.hash;
  }
  const std::string bound_out = tmp.file("bound.clusters");
  const Output bounded = run({"build", mesh, bound_out, "--bound-closed-parts", "--jobs", "2"});
  REQUIRE_MESSAGE(bounded.exit_code == 0, bounded.text);
  check_bound_counts(bounded, true);
  check_sections(bound_out, bound);

  for (SectionHash& row : golden) {
    for (const SectionHash& held : k_golden_held) {
      if (held.kind == row.kind) row.hash = held.hash;
    }
  }
  const std::string held_out = tmp.file("held.clusters");
  const Output held = run({"build", mesh, held_out, "--part-borders", "--jobs", "2"});
  REQUIRE_MESSAGE(held.exit_code == 0, held.text);
  CHECK(positions_held(held) == 129);  // the column the two primitives share, end to end
  check_bound_counts(held, false);
  check_sections(held_out, golden);
}

#if ENGINE_CONTENT_RUINS
// The ruin assembler's row (docs/subsystems/ruins.md, "Invariants"): the
// synthetic kit of boxes, written by `ruins-kit`, and the 64 buildings world seed 2026 puts on the
// 16 x 16 tiles around the origin, assembled on two thread counts, must hash to the number pinned
// here. Every decision the assembler makes is integer arithmetic on centimetres and Q10 fractions
// and every draw is the engine's hash, so the only floats in the hash are the kit's metres parsed
// once and the positions written from integer centimetres — which is why the same number holds on
// MSVC, GCC and Clang, at v2 and v3. The ground is flat: a terrain's height is the caller's, and
// no decision reads it. A change to the grammar, the ruin rule or a draw's purpose moves it; say
// so in the commit and take the new number from a failing run's message.
//
// Taken on MSVC 14.51, 2026-09-25: 64 buildings, 5,726 instances. It moved from 0x3667b0bbaa0d803c
// (3,272 instances) when both representations began laying their rubble on one field
// (ruins.md, "The rubble rule"): the debris is now a heap of pieces a profile block large on each
// site, where it was a few pieces per loss by a count of the assembler's own.
//
// Moved on 2026-10-06 (MSVC 14.51), 64 buildings and 5,726 instances still, from
// 0xdc4bfc4a807b427b: the positions are hashed as the f64 a piece's place now is (ADR-0053; each
// the integer centimetres divided once, exact on every toolchain), where they were the float32
// `metres` of the same centimetres. No decision moved: the counts are the same, and the ruins' own
// tests, which hold every piece to the grammar's centimetres, pass unchanged.
//
// Moved on 2026-10-07 (MSVC 14.51), 5,726 instances still, from 0x0d29923a1f3c328f: a wall's sand
// drift's two ends are `WorldPos` now (ADR-0053; ruins.md, "Far from the origin") and are hashed as
// their three f64 — the centimetres divided once, y the building's base — where they were float32
// x and z. Nothing else in the hash moved; every piece and site is the same. Reproduced the same
// day by GCC 14.3.1 at linux-server (x86-64-v2) on the TITAN Xp server, with the blocks' below.
constexpr u64 k_ruins_golden = 0xdfb858d685ebff89ull;

TEST_CASE("engine-content: ruins assembles the committed buildings on every toolchain") {
  const test::TempDir tmp("engine_content_ruins_determinism");
  const Output kit = run({"ruins-kit", tmp.file("kit")});
  REQUIRE_MESSAGE(kit.exit_code == 0, kit.text);
  const std::string kit_path = tmp.file("kit") + "/kit.json";
  std::string hashes[2];
  u64 buildings = 0;
  u64 instances = 0;
  const char* jobs[2] = {"1", "3"};
  for (u32 t = 0; t < 2; ++t) {
    const Output made = run({"ruins", kit_path, "2026", "-", "--region", "-8,-8,7,7", "--count",
                             "64", "--wind", "30", "--no-write", "--jobs", jobs[t]});
    REQUIRE_MESSAGE(made.exit_code == 0, made.text);
    JsonValue summary;
    REQUIRE(parse_json(made.text, summary).ok);
    REQUIRE(summary.find("hash") != nullptr);
    hashes[t] = std::string(summary.find("hash")->as_string());
    REQUIRE(summary.find("buildings")->get_u64(buildings));
    REQUIRE(summary.find("instances")->get_u64(instances));
  }
  CHECK(buildings == 64);
  MESSAGE("ruins: 64 buildings, " << instances << " instances, hash " << hashes[0]);
  // One thread or three: the same buildings in the same order.
  CHECK(hashes[0] == hashes[1]);
  char golden[17];
  std::snprintf(golden, sizeof(golden), "%016llx", static_cast<unsigned long long>(k_ruins_golden));
  CHECK_MESSAGE(hashes[0] == std::string(golden),
                "the assembled ruins do not match the committed hash; this build's is 0x"
                    << hashes[0] << "ull");
}

// The block layer's row (docs/subsystems/ruins.md, "The block layer"): the same 64 buildings laid
// block by block from the synthetic block kit, written by `ruins-block-kit`, on two thread counts.
// The layer decides on the same integers the assembler does — centimetres along a wall, Q10
// fractions, the engine's hash, the Q14 turn — so the same number holds on every toolchain. A
// change to the layer's rules or draws moves it; say so in the commit and take the new number
// from a failing run's message.
//
// Taken on MSVC 14.51, 2026-09-25: 64 buildings, 25,454 blocks. It moved from 0x68ed0c002d78242f
// (44,876 blocks) with the assembler's, for the same reason: a fallen block now lies on each site
// of the building's rubble field, one a site, where every block that fell lay beside its wall
// (the block kit's `debris_kept`, which is no longer read). The standing blocks did not change.
//
// Moved on 2026-10-06 (MSVC 14.51), 25,454 blocks still, from 0x7f74b136cd3438e6, for the same
// reason as the assembler's: a block's place is hashed as its f64.
//
// Moved on 2026-10-07 (MSVC 14.51), 25,454 blocks still, from 0x42f769e8223c5041, with the
// assembler's: the drifts the layer carries over are hashed as their f64 ends.
constexpr u64 k_ruin_blocks_golden = 0x9a6d5806eaa41f7cull;

TEST_CASE("engine-content: ruins laid block by block are the committed blocks on every toolchain") {
  const test::TempDir tmp("engine_content_ruin_blocks_determinism");
  const Output kit = run({"ruins-kit", tmp.file("kit")});
  REQUIRE_MESSAGE(kit.exit_code == 0, kit.text);
  const Output blocks = run({"ruins-block-kit", tmp.file("blocks")});
  REQUIRE_MESSAGE(blocks.exit_code == 0, blocks.text);
  const std::string kit_path = tmp.file("kit") + "/kit.json";
  const std::string blocks_path = tmp.file("blocks") + "/block-kit.json";
  std::string hashes[2];
  u64 buildings = 0;
  u64 instances = 0;
  const char* jobs[2] = {"1", "3"};
  for (u32 t = 0; t < 2; ++t) {
    const Output made =
        run({"ruins", kit_path, "2026", "-", "--region", "-8,-8,7,7", "--count", "64", "--wind",
             "30", "--blocks", blocks_path, "--no-write", "--jobs", jobs[t]});
    REQUIRE_MESSAGE(made.exit_code == 0, made.text);
    JsonValue summary;
    REQUIRE(parse_json(made.text, summary).ok);
    REQUIRE(summary.find("hash") != nullptr);
    hashes[t] = std::string(summary.find("hash")->as_string());
    REQUIRE(summary.find("buildings")->get_u64(buildings));
    REQUIRE(summary.find("instances")->get_u64(instances));
  }
  CHECK(buildings == 64);
  MESSAGE("ruin blocks: 64 buildings, " << instances << " blocks, hash " << hashes[0]);
  CHECK(hashes[0] == hashes[1]);
  char golden[17];
  std::snprintf(golden, sizeof(golden), "%016llx",
                static_cast<unsigned long long>(k_ruin_blocks_golden));
  CHECK_MESSAGE(
      hashes[0] == std::string(golden),
      "the laid blocks do not match the committed hash; this build's is 0x" << hashes[0] << "ull");
}
#endif

#if ENGINE_CONTENT_CITY
// Island City's rows (docs/subsystems/city.md, "Determinism"): an island at seed 2026 with a 1.2 km
// radius planned on one thread and on three, a district's proxy fragment, and E18's yield over 70
// of its buildings on one thread and on three. The plan and the grammar decide on integers only —
// centimetres, Q16 fractions, the engine's hash, a 64-step Q14 turn table — so the same numbers
// hold on every toolchain. A change to the plan's or the grammar's rules or draws moves them; say
// so in the commit and take the new numbers from a failing run's messages.
//
// The plan's is city::k_generator_version 2's (roadmap P26), since hash_plan starts from the key
// that holds it: the same from MSVC (msvc-debug and msvc-release), Clang 18 (linux-clang-debug) and
// GCC 13 (linux-gcc-release) on 2026-12-28.
constexpr u64 k_city_plan_golden = 0x20c7773ad8f033d6ull;
// These two hash the proxies and the yield's counts, never the plan's key or the version. Taken on
// Clang 18 and reproduced by GCC 13 on 2026-09-25, and by MSVC (msvc-debug) on 2026-12-24.
constexpr u64 k_city_fragment_golden = 0x1c9ac28f0ac7f795ull;
constexpr u64 k_city_yield_golden = 0x84abd2d90209a7f4ull;

TEST_CASE("engine-content: city makes the committed plan, fragment and yield on every toolchain") {
  const test::TempDir tmp("engine_content_city_determinism");
  {
    std::ofstream params(tmp.file("island.json"), std::ios::binary);
    params << "{\"seed\": 2026, \"radius\": 1200}\n";
  }
  auto hash_of = [](const Output& o) {
    JsonValue summary;
    REQUIRE_MESSAGE(parse_json(o.text, summary).ok, o.text);
    REQUIRE(summary.find("hash") != nullptr);
    return std::string(summary.find("hash")->as_string());
  };
  auto golden = [](u64 v) {
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(v));
    return std::string(text);
  };
  const char* jobs[2] = {"1", "3"};
  std::string plans[2];
  for (u32 t = 0; t < 2; ++t) {
    const Output made = run(
        {"city", "plan", tmp.file("island.json"), "--out", tmp.file("plan"), "--jobs", jobs[t]});
    REQUIRE_MESSAGE(made.exit_code == 0, made.text);
    plans[t] = hash_of(made);
  }
  CHECK(plans[0] == plans[1]);
  CHECK_MESSAGE(
      plans[0] == golden(k_city_plan_golden),
      "the plan does not match the committed hash; this build's is 0x" << plans[0] << "ull");
  const Output fragment = run({"city", "fragment", "--plan", tmp.file("plan"), "--district", "1",
                               "--out", tmp.file("district.json"), "--jobs", "3"});
  REQUIRE_MESSAGE(fragment.exit_code == 0, fragment.text);
  const std::string frag = hash_of(fragment);
  CHECK_MESSAGE(
      frag == golden(k_city_fragment_golden),
      "the fragment does not match the committed hash; this build's is 0x" << frag << "ull");
  std::string yields[2];
  for (u32 t = 0; t < 2; ++t) {
    const Output y =
        run({"city", "yield", "--plan", tmp.file("plan"), "--buildings", "70", "--jobs", jobs[t]});
    REQUIRE_MESSAGE(y.exit_code == 0, y.text);
    yields[t] = hash_of(y);
  }
  CHECK(yields[0] == yields[1]);
  CHECK_MESSAGE(
      yields[0] == golden(k_city_yield_golden),
      "the yield does not match the committed hash; this build's is 0x" << yields[0] << "ull");
}
#endif

#if ENGINE_CONTENT_FLORA
// The allometric crowns' rows (docs/subsystems/flora.md, "Determinism", "Allometry"): the default
// broadleaf and an ancient tree on a 100,000 rung (its cards merged up the hierarchy, so the merge
// path is in the bytes; the default's full detail is pinned by the solver's own hash in
// domain/flora's species_tests.cpp) built into containers, every section but the source path
// folded into one number per tree. The solver is IEEE f64 with the deterministic sines and the
// cluster build is the content build's, so the same numbers hold on MSVC, GCC and Clang. A change
// to either species' solver moves its row; take the new number from a failing run's message, which
// also prints the section table.
//
// Taken on MSVC 14.51 (msvc-debug), 2026-10-21, when both trees gained their impostor chain (R89):
// the cards' and the star's levels, their baked atlases as embedded PNG and section 38 are in the
// bytes, so this is also the bake's cross-toolchain pin. They were 0x1f76b0e374bf4c0d and
// 0xcb5b0d40cec65a2f when the crowns became the recursion (G72), and 0xd992a4c576669847 and
// 0x659369f8410a30e9 until the chain nested per sub-tree and gained its coverage errors, section
// 39, its four-plane star and its alpha-tested leaves (R91, 2026-10-21; MSVC 14.51 and GCC 13 at v3
// agreed on the new pair the first time). 0x3fd6b14b95a983f7 and 0xc041558b0e881523 until the
// megaflora's habits (G79, 2026-10-22): the ancient tree's limbs fork, meander and are sized by
// their wood, and `k_flora_version` 5, which every flora container records, moved the broadleaf's
// row with no byte of its mesh moving.
// G85 (2026-10-23): supported irregular wood, the ancient crown's renewal and solver version 6.
// MSVC and Clang agree on both full-container folds, including the baked chain.
// G86: 0xd7eee5e66c8230e4 (broadleaf) and 0xeb792d4ab6ed71a1 (ancient) until
// solver version 7. Broadleaf geometry is unchanged; its generator identity moves. Ancient
// additionally seats continuation rings inside the parent tips, changing surfaces and bakes.
// G86 maple follow-up/version 8: both generator identities change, neither tree's geometry does.
// Version 7 folds were 0x7fd0e2e92e3ce1de and 0x8138cfd3401a1070 respectively.
// G87/version 9: volumetric group cards and sliced far trees; Ancient schema v5 adds scaffold
// controls.
// G88/version 10: broadleaf tip-crown geometry and its bakes change. Ancient's only changed
// section is SourceHash (15), from the solver-version identity; every mesh/bake section matches v9.
// G91/version 11: only SourceHash (15) changes for these two legacy fixtures.
// R97/texture cache version 2: the embedded impostor atlases' texture build keys (section 32)
// change with the version; geometry and baked image bytes do not. Previous folds:
// 0x341ebdc8af5aaca1 and 0xa082d1e2d4529b8f.
// G124: broadleaf branch-aware taper, swept seats, terminal twig and scoped shape salt (an earlier
// G129 prototype: 0xaa0c75b7f769b5d8). G133: the final taper and the leader fix; the ancient and
// pine containers beside it do not move.
// G201/version 12 (2026-11-12, MSVC 14.51): the trunk's skirt under each tree's stem moves its
// mesh, its grid, the star's box and bake, and the identity; the folds were 0x54124b62114c2f27
// (broadleaf), 0xc1db7f48a4fb3e3c (ancient) and 0x1d5da835900c331e (pine).
// G201 stage 2 (2026-11-13, MSVC 14.51): the seat (section 42, appended) and
// `k_flora_seat_version` in the identity (section 15); no mesh or bake section moves. The folds
// were 0x288b2862a2405a77, 0xd2d924bfdff56084 and 0xa8e54c1fb193731a.
// A45 (2026-11-15, MSVC 14.51): the broadleaf and the conifer write the structural table (section
// 37, appended) and `k_flora_structure_version` joins the identity (section 15); no mesh or bake
// section moves, and the ancient does not. The folds were 0x8b8915bc944c047d (broadleaf) and
// 0xc6f1032af64051fd (pine).
// A45's second leg (2026-11-15, MSVC 14.51): the parts leaf and needle cards ride are flagged
// foliage in section 37, and `k_flora_structure_version` 2 moves section 15; no mesh or bake
// section moves. The folds were 0xb7e58f0544dad18e (broadleaf) and 0x02983d79da59bddf (pine). A45's
// third leg (2026-11-15, MSVC 14.51): the trunk is flagged full sway in section 37, and
// `k_flora_structure_version` 3 moves section 15; nothing else moves, the ancient included. The
// folds were 0x5c5759895db85465 (broadleaf) and 0x7f0141b2949c7e9b (pine).
// G203 (2026-11-14, MSVC 14.51): a mask's texture key mixes `texture::k_alpha_mask_version` (2),
// so the build keys of the embedded alpha-tested atlases (section 32) move and nothing else does:
// main's `engine-content` against the branch's on these three recipes differ in section 32 alone,
// 38, 39 and 38 other sections identical. The folds were 0x8b8915bc944c047d (broadleaf),
// 0x308513fb082108d9 (ancient) and 0xc6f1032af64051fd (pine).
// Batch 65's stack (2026-11-15, MSVC 14.51): A45 and G203 were pinned apart, each against main.
// Together the broadleaf and the pine move by both (sections 15 and 37 by A45, section 32 by
// G203) and the ancient by G203 alone; A45 alone gave 0xfabf028f7d41943f (broadleaf) and
// 0x4a8e33064c1a9eb8 (pine), G203 alone 0x7a35ee118d2ee70d and 0xa8fafcd968ddbe28. The two below
// are the stacked tree's own run, in which every other pin of this file and of flora, geometry,
// texture, matgen, wetland and deadwood held; the two were not separated by section again.
// R164 (2026-11-17; MSVC 14.51, Clang 18 and GCC 13 agree): the leaves' and needles' foliage optics
// in the materials' alpha words, the far levels' too, and `k_flora_version` 13 in section 15; with
// the optics zeroed and the version 12 the three folds come back to 0xce11985a0f441baf (broadleaf),
// 0x222a6d4a9af0e6e6 (ancient) and 0xac0cb951cd8d4dc8 (pine), so these are the same bytes re-keyed.
// R164-3 (MSVC first): the optics folded into every flora key move section 15 again; R164's folds
// were 0x1e8c99414891bf84, 0x483b28ec33fa1f12 and 0x7a1d3d945d56c024.
// G121 (2026-11-18, MSVC alone): the broadleaf's levels are baked with the coverage kept and
// fitted, the conifer's rule (G120) now the broadleaf solver's, with `k_broadleaf_chain_version` in
// section 15, so its atlases and identity move (the bake's own comparison on the test oak: 1.32
// to 1.36 of the leaves' coverage plain, 1.00 to 1.06 kept); the ancient and the pine do not. It
// was 0xcf85a7f05a6fe432.
// R202's second step: the bakes' convention moved from the shape key into the container's key of
// a family that bakes a normal, after the shape key; the identity moved alone, and it was
// 0xdac73586f9b5fff7.
// G353 (2026-12-28, MSVC first): `k_cluster_cache_version` 17 moves section 15 alone in all three
// trees; this one was 0x53a925c8adaeab89.
constexpr u64 k_broadleaf_container_golden = 0xd796d3419dc811c6ull;
// sweep-P1 (2026-11-18, MSVC alone): the ancient tree's levels are baked with the coverage kept
// and fitted, the broadleaf's rule (G121) now its solver's, with `k_ancient_chain_version` in
// section 15, so its atlases and identity move (the 100 m tree's own comparison: 1.22 to 1.34 of
// its leaves' coverage plain, 1.00 to 1.10 kept); the broadleaf and the pine do not. It was
// 0x5b688161bda21d84.
// R202's second step, as the broadleaf's; it was 0x296290c2811d94b5.
// G353, as the broadleaf's; it was 0x41de59359a079c19.
constexpr u64 k_ancient_container_golden = 0x694736f80f453b39ull;
// G120 (2026-11-01, MSVC 14.51): a pine, the conifer solver's chain — one three-plane card group a
// live branch and the star, coverage-kept and fitted to the needles' coverage — at small tiles so
// a debug run builds it in seconds. Its section 15 carries `k_conifer_chain_version`.
// G203 (2026-11-16): the conifers' sprays are folded with leaning normals and
// `k_conifer_chain_version` is 2, so the pine's container moved (it was 0xcb41f869870c00cd); the
// broadleaf's and the ancient tree's did not. R164: the needles' optics and `k_flora_version` 13,
// as above; it was 0xac0cb951cd8d4dc8.
// R202's second step, as the broadleaf's; it was 0x72455eb7aef307c4.
// G353, as the broadleaf's; it was 0x988287efe5ef53e7.
constexpr u64 k_pine_container_golden = 0x709f9918272b6b1full;

TEST_CASE("engine-content: the allometric crowns build the committed bytes on every toolchain") {
  const test::TempDir tmp("engine_content_flora_determinism");
  const struct {
    const char* name;
    const char* recipe;
    u64 golden;
  } trees[] = {
      {"broadleaf", "{\"species\":\"broadleaf\"}", k_broadleaf_container_golden},
      {"ancient", "{\"species\":\"ancient\",\"ancient\":{\"triangle_budget\":100000}}",
       k_ancient_container_golden},
      {"pine",
       "{\"species\":\"pine\",\"tree\":{\"height_m\":10,\"triangle_budget\":20000,"
       "\"card_bake_px\":32,\"impostor_px\":64}}",
       k_pine_container_golden},
  };
  for (const auto& tree : trees) {
    CAPTURE(tree.name);
    const std::string recipe = tmp.file(std::string(tree.name) + ".flora.json");
    {
      std::ofstream out(recipe, std::ios::binary);
      out << tree.recipe;
    }
    const std::string container = tmp.file(std::string(tree.name) + ".clusters");
    const Output built = run({"flora", recipe, container, "--no-materials"});
    REQUIRE_MESSAGE(built.exit_code == 0, built.text);
    const Output info = run({"info", container});
    REQUIRE_MESSAGE(info.exit_code == 0, info.text);
    JsonValue summary;
    REQUIRE(parse_json(info.text, summary).ok);
    const JsonValue* sections = summary.find("sections");
    REQUIRE(sections != nullptr);
    u64 folded = 0xcbf29ce484222325ull;
    std::string table;
    for (usize i = 0; i < sections->size(); ++i) {
      const JsonValue& s = (*sections)[i];
      u64 kind = 0;
      u64 hash = 0;
      REQUIRE(s.find("kind") != nullptr);
      REQUIRE(s.find("hash") != nullptr);
      REQUIRE(s.find("kind")->get_u64(kind));
      REQUIRE(s.find("hash")->get_u64(hash));
      if (kind == k_source_path_kind) continue;
      folded = (folded ^ kind) * 0x100000001b3ull;
      folded = (folded ^ hash) * 0x100000001b3ull;
      char line[64];
      std::snprintf(line, sizeof(line), "    {%u, 0x%016llxull}\n", static_cast<u32>(kind),
                    static_cast<unsigned long long>(hash));
      table += line;
    }
    char hex[32];
    std::snprintf(hex, sizeof(hex), "0x%016llxull", static_cast<unsigned long long>(folded));
    CHECK_MESSAGE(folded == tree.golden, std::string(tree.name) << "'s container folds to " << hex
                                                                << "; its sections:\n"
                                                                << table);
  }
}
#endif
