// The opacity micromaps' store on the CPU (roadmap R207, R208; micromap_cache.h; renderer.md, "The
// bake is read back"): the generation and a part's key pinned (the engine's own arithmetic, so
// every toolchain must give the same words), every input a part's key covers moving it, a pack's
// bytes pinned, a pack refused by its header and by its tables before anything is copied, the
// assembly the same micromap whichever parts were stored, a bake with no store shared by its bytes
// (R212), a pack read by the parts a load holds, its cap decided before any states are read, a pack
// of the layout before still read, packs merged (R211), the folder's pruning, and the superseded
// packs removed by hand (R432). No device: the read back itself and the picture are
// alpha_mask_tests.cpp's.

#include "../src/micromap_assembly.h"

#include <core/hash/hash.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/micromap_cache.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

struct KeyFixture {
  u32 locals[3] = {0, 4, 9};
  u32 counts[3] = {124, 2, 37};
  u64 materials[3] = {0xfeedfacecafebeefull, 0xfeedfacecafebeefull, 0x0badf00d00000001ull};
  u64 digests[3] = {0x1111222233334444ull, 0x5555666677778888ull, 0x99990000aaaabbbbull};
  MicromapPartKeyInput input() const {
    MicromapPartKeyInput in;
    in.generation = 0x0123456789abcdefull;
    in.level_cap = 6;
    in.target_texels = 4.0f;
    in.locals = locals;
    in.triangle_counts = counts;
    in.materials = materials;
    in.digests = digests;
    return in;
  }
};

std::string hex(u64 v) {
  char text[24];
  std::snprintf(text, sizeof(text), "0x%016llx", static_cast<unsigned long long>(v));
  return text;
}

// Two parts' sections as one pack: part 0 has three triangles (an entry at level 1 twice, one
// special), part 1 two (the level-1 entry's words again under another entry, and a level-2 entry).
struct PackFixture {
  MicromapPackPart parts[2];
  i32 indices[5] = {0, gfx::k_micromap_fully_opaque, 0, 1, 2};
  gfx::MicromapTriangle triangles[3] = {{0, 1, static_cast<u16>(gfx::k_micromap_format_4state)},
                                        {4, 1, static_cast<u16>(gfx::k_micromap_format_4state)},
                                        {8, 2, static_cast<u16>(gfx::k_micromap_format_4state)}};
  u32 data[3] = {0x000000e4u, 0x000000e4u, 0xa5a5ffffu};
  PackFixture() {
    parts[0].key = 0xaaaa000000000001ull;
    parts[0].triangle_count = 3;
    parts[0].wanted[1] = 2;
    parts[0].wanted[3] = 1;
    parts[1].key = 0xbbbb000000000002ull;
    parts[1].triangle_count = 2;
    parts[1].wanted[2] = 2;
  }
  MicromapPackView view() const {
    MicromapPackView v;
    v.parts = parts;
    v.indices = indices;
    v.triangles = triangles;
    v.data = data;
    return v;
  }
};

std::string read_all(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void write_all(const std::string& path, const std::string& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

}  // namespace

TEST_CASE("micromap cache: the keys are the engine's own arithmetic, the same on every toolchain") {
  u8 device[28];
  for (u32 i = 0; i < 28; ++i)
    device[i] = static_cast<u8>(i * 7 + 1);
  const u64 generation = micromap_generation(device, 0x0123456789abcdefull);
  const KeyFixture fx;
  const u64 part = micromap_part_key(fx.input());
  MESSAGE("generation " << hex(generation) << ", part " << hex(part));
  // Pinned on MSVC (R208); GCC and Clang must give the same words.
  CHECK(hex(generation) == "0xbe95f623e8515e87");
  CHECK(hex(part) == "0xf880eaf05d66dfb8");
  CHECK(micromap_generation_dir("ddc", generation) == "ddc/micromaps/" + hex(generation).substr(2));
}

TEST_CASE(
    "micromap cache: every input a part's key covers moves it, and nothing of the load does") {
  const KeyFixture fx;
  const u64 base = micromap_part_key(fx.input());
  auto moved = [&](auto change) {
    KeyFixture other;
    MicromapPartKeyInput in = other.input();
    change(in, other);
    return micromap_part_key(in) != base;
  };
  CHECK(moved([](MicromapPartKeyInput& in, KeyFixture&) { in.generation ^= 1; }));
  CHECK(moved([](MicromapPartKeyInput& in, KeyFixture&) { in.level_cap = 5; }));
  CHECK(moved([](MicromapPartKeyInput& in, KeyFixture&) { in.target_texels = 4.5f; }));
  CHECK(moved([](MicromapPartKeyInput& in, KeyFixture& f) {
    f.locals[1] = 5;  // another cluster of the part
    in.locals = f.locals;
  }));
  CHECK(moved([](MicromapPartKeyInput& in, KeyFixture& f) {
    f.counts[2] = 36;
    in.triangle_counts = f.counts;
  }));
  CHECK(moved([](MicromapPartKeyInput& in, KeyFixture& f) {
    f.materials[1] ^= 1;  // another material for a cluster
    in.materials = f.materials;
  }));
  CHECK(moved([](MicromapPartKeyInput& in, KeyFixture& f) {
    f.digests[0] ^= 1;  // another UV word
    in.digests = f.digests;
  }));
  CHECK(moved([](MicromapPartKeyInput& in, KeyFixture& f) {
    in.locals = std::span<const u32>(f.locals, 2);  // a cluster fewer
    in.triangle_counts = std::span<const u32>(f.counts, 2);
    in.materials = std::span<const u64>(f.materials, 2);
    in.digests = std::span<const u64>(f.digests, 2);
  }));
  // The generation moves with the device, the driver, the shader and nothing else.
  u8 device[28] = {};
  const u64 g = micromap_generation(device, 7);
  device[8] ^= 1;  // the driver's version
  CHECK(micromap_generation(device, 7) != g);
  device[8] ^= 1;
  device[27] ^= 1;  // the pipeline cache's UUID
  CHECK(micromap_generation(device, 7) != g);
  device[27] ^= 1;
  CHECK(micromap_generation(device, 8) != g);
  CHECK(micromap_generation(device, 7) == g);
  CHECK_FALSE(moved([](MicromapPartKeyInput&, KeyFixture&) {}));
}

TEST_CASE("micromap cache: a material's digest is of what the bake reads, never of a slot") {
  MicromapMaterialWords a;
  a.record.albedo_texture = 7;
  a.record.sampler = 3;
  a.record.uv_offset = Vec4{0.0f, 0.0f, 0.5f, 1.0f};
  a.albedo_identity = 0xabcdef;
  a.sampler_identity = (u64{1} << 32) | 5;
  const u64 base = micromap_material_digest(a);
  MicromapMaterialWords b = a;
  b.record.albedo_texture = 12;  // the same texture in another slot
  b.record.sampler = 9;
  b.record.normal_texture = 4;  // a slot the bake never reads
  CHECK(micromap_material_digest(b) == base);
  auto moved = [&](auto change) {
    MicromapMaterialWords m = a;
    change(m);
    return micromap_material_digest(m) != base;
  };
  CHECK(moved([](MicromapMaterialWords& m) { m.albedo_identity ^= 1; }));
  CHECK(moved([](MicromapMaterialWords& m) { m.sampler_identity ^= 1; }));
  CHECK(moved([](MicromapMaterialWords& m) { m.record.uv_offset.z = 0.4f; }));  // cutoff
  CHECK(moved([](MicromapMaterialWords& m) { m.record.uv_offset.w = 0.9f; }));  // factor
  CHECK(moved([](MicromapMaterialWords& m) { m.record.uv_transform.y = 0.1f; }));
  CHECK(moved([](MicromapMaterialWords& m) { m.record.flags ^= gfx::k_material_uv_transform; }));
  CHECK(moved([](MicromapMaterialWords& m) {
    m.record.albedo_texture = gfx::k_no_texture;
    m.albedo_identity = 0;
  }));
}

TEST_CASE("micromap cache: a pack's bytes are the engine's own layout") {
  const PackFixture fx;
  const MicromapPackView view = fx.view();
  const u64 generation = 0x00c0ffee00c0ffeeull;
  const std::string header = micromap_pack_header(generation, view);
  CHECK(header.size() == k_micromap_pack_fixed_bytes + 2 * k_micromap_part_record_bytes);
  CHECK(static_cast<u8>(header[0]) == 0x45);  // "EOMM"
  CHECK(static_cast<u8>(header[3]) == 0x4d);
  CHECK(static_cast<u8>(header[4]) == k_micromap_layout_parts);
  const u64 hashed = hash_bytes(header.data(), header.size());
  MESSAGE("header " << header.size() << " bytes, hash " << hex(hashed));
  // Pinned on MSVC (R211's layout) and reproduced by GCC and Clang (2026-12-23): the header, whose
  // words hold every part's content hash.
  CHECK(hex(hashed) == "0xbd5c3ec3e00833e9");

  test::TempDir dir{"omm_pack"};
  const std::string path = micromap_pack_path(dir.path(), generation, view.parts);
  std::string error;
  REQUIRE_MESSAGE(write_micromap_pack(path, generation, view, &error), error);
  const std::string bytes = read_all(path);
  CHECK(bytes.size() == header.size() + sizeof(fx.indices) + 3 * k_micromap_entry_table_bytes +
                            sizeof(fx.data));
  CHECK(bytes.compare(0, header.size(), header) == 0);
  // And it reads back as it was written.
  MicromapPackIndex index;
  REQUIRE_MESSAGE(read_micromap_pack_index(path, generation, index), index.refused);
  REQUIRE(index.parts.size() == 2);
  CHECK(index.parts[0].key == fx.parts[0].key);
  CHECK(index.parts[1].wanted[2] == 2);
  // Part 0 is the first to name the level-1 words, once however often it names them; part 1's
  // entry of the same words is not another (one hash), so its own is the level-2 entry.
  CHECK(index.parts[0].own_entries == 1);
  CHECK(index.parts[0].own_bytes == 4);
  CHECK(index.parts[1].own_entries == 1);
  CHECK(index.parts[1].own_bytes == 4);
  CHECK(index.parts[0].content != index.parts[1].content);
  MicromapPackData data;
  std::string refused;
  REQUIRE_MESSAGE(read_micromap_pack(index, data, &refused), refused);
  CHECK(data.first_triangle[1] == 3);
  CHECK(std::memcmp(data.indices.data(), fx.indices, sizeof(fx.indices)) == 0);
  CHECK(std::memcmp(data.data.data(), fx.data, sizeof(fx.data)) == 0);
}

// A pack is refused by its header before any section is read, and by its content and its tables
// before anything of it is copied: another generation, another version, not a pack at all, a
// header or length its counts do not add up to, a changed byte, an index past its entries, a record
// past its states. Each refusal is named.
TEST_CASE("micromap cache: a pack is refused by its header, its bytes and its tables") {
  test::TempDir dir{"omm_refuse"};
  const u64 generation = 0x1234;
  const std::string path = dir.path() + "/pack.omm";
  auto refusal = [&](const PackFixture& fx, auto spoil, u64 asked) {
    std::string error;
    REQUIRE_MESSAGE(write_micromap_pack(path, generation, fx.view(), &error), error);
    std::string bytes = read_all(path);
    spoil(bytes);
    write_all(path, bytes);
    // Every spoil below is of the bytes, read whole: damaged, and removed at the next store
    // (R208-L7); a pack that does not open is not (below).
    MicromapPackIndex index;
    if (!read_micromap_pack_index(path, asked, index)) {
      CHECK(index.damaged);
      return index.refused;
    }
    CHECK_FALSE(index.damaged);
    MicromapPackData data;
    std::string refused;
    bool damaged = false;
    CHECK_FALSE(read_micromap_pack(index, data, &refused, &damaged));
    CHECK(damaged);
    CHECK(data.indices.empty());
    return refused;
  };
  const PackFixture good;
  auto none = [](std::string&) {};
  CHECK(refusal(good, none, generation + 1).find("another generation") != std::string::npos);
  CHECK(refusal(
            good, [](std::string& b) { b[4] = static_cast<char>(b[4] + 1); }, generation)
            .find("version") != std::string::npos);
  CHECK(refusal(
            good, [](std::string& b) { b[0] = 'X'; }, generation)
            .find("not a stored bake") != std::string::npos);
  CHECK(refusal(
            good, [](std::string& b) { b.resize(b.size() - 4); }, generation)
            .find("length") != std::string::npos);
  CHECK(refusal(
            good, [](std::string& b) { b.resize(20); }, generation)
            .find("shorter") != std::string::npos);
  CHECK(refusal(
            good, [](std::string& b) { b[28] = static_cast<char>(b[28] + 1); }, generation)
            .find("header's length") != std::string::npos);  // one part more than its records
  CHECK(refusal(
            good, [](std::string& b) { b[b.size() - 1] ^= 0x01; }, generation)
            .find("an entry's content hash") != std::string::npos);
  CHECK(refusal(
            good, [](std::string& b) { b[k_micromap_pack_fixed_bytes] ^= 0x01; }, generation)
            .find("its header's content hash") != std::string::npos);  // a part's key
  CHECK(refusal(
            good,
            [](std::string& b) {
              // Triangle 0 names entry 2 where it named entry 0: an index in range, and wrong.
              b[k_micromap_pack_fixed_bytes + 2 * k_micromap_part_record_bytes] = 2;
            },
            generation)
            .find("a part's content hash") != std::string::npos);
  {
    PackFixture fx;
    fx.indices[3] = 3;  // past the three entries
    CHECK(refusal(fx, none, generation).find("an index names no stored entry (triangle 3") !=
          std::string::npos);
  }
  {
    PackFixture fx;
    fx.indices[1] = -5;  // below the special indices
    CHECK(refusal(fx, none, generation).find("an index names no stored entry (triangle 1") !=
          std::string::npos);
  }
  {
    PackFixture fx;
    fx.triangles[2].data_offset = 12;  // a level-2 entry's 4 bytes at 12 of 12
    CHECK(refusal(fx, none, generation).find("a triangle record names states") !=
          std::string::npos);
  }
  // A pack that is not there opens nothing, and is not damaged: it may be another process's
  // replace under way, and a load leaves it alone.
  MicromapPackIndex missing;
  CHECK_FALSE(read_micromap_pack_index(dir.path() + "/none.omm", generation, missing));
  CHECK_FALSE(missing.damaged);
  // A pack whose index was read and which is gone (or replaced by another length) before its
  // sections are: a miss, not damage.
  {
    std::string error;
    REQUIRE_MESSAGE(write_micromap_pack(path, generation, good.view(), &error), error);
    MicromapPackIndex index;
    REQUIRE_MESSAGE(read_micromap_pack_index(path, generation, index), index.refused);
    std::string bytes = read_all(path);
    write_all(path, bytes + "more");
    MicromapPackData data;
    std::string refused;
    bool damaged = true;
    CHECK_FALSE(read_micromap_pack(index, data, &refused, &damaged));
    CHECK(refused.find("length changed") != std::string::npos);
    CHECK_FALSE(damaged);
    std::filesystem::remove(std::filesystem::path(path));
    damaged = true;
    CHECK_FALSE(read_micromap_pack(index, data, &refused, &damaged));
    CHECK(refused.find("did not open") != std::string::npos);
    CHECK_FALSE(damaged);
  }
  // And one replaced by a sound pack of the same length: a miss for this load, never damage.
  {
    PackFixture other;
    other.data[2] = 0x5a5affffu;
    std::string error;
    REQUIRE_MESSAGE(write_micromap_pack(path, generation, good.view(), &error), error);
    MicromapPackIndex index;
    REQUIRE_MESSAGE(read_micromap_pack_index(path, generation, index), index.refused);
    REQUIRE_MESSAGE(write_micromap_pack(path, generation, other.view(), &error), error);
    MicromapPackData data;
    std::string refused;
    bool damaged = true;
    CHECK_FALSE(read_micromap_pack(index, data, &refused, &damaged));
    CHECK(refused.find("replaced") != std::string::npos);
    CHECK_FALSE(damaged);
  }
}

// **A publish over a held pack** (roadmap F30): a reader that denies deletion — a scanner opening
// the file just written, a reader of another build — makes a rename over the pack fail on Windows.
// A pack's name is a hash of its parts' keys, so the same pack there is the same answer: the
// publish succeeds and leaves it. Another pack there is retried briefly and then refused by name.
// Either way no temporary file is left. Held here as MSVC's runtime opens a file (an `ifstream`
// shares reading and writing, never deletion), which is what stops the rename; on POSIX a held
// file stops no rename, and both publishes replace it.
TEST_CASE("micromap cache: a publish over a held pack keeps the same pack and leaves no temp") {
  test::TempDir dir{"omm_held"};
  namespace fs = std::filesystem;
  const u64 generation = 0x5678;
  const PackFixture good;
  PackFixture other;
  other.data[2] = 0x5a5affffu;  // the same parts, so the same path, and other states
  const std::string path = micromap_pack_path(dir.path(), generation, good.view().parts);
  REQUIRE(micromap_pack_path(dir.path(), generation, other.view().parts) == path);
  auto temps = [&] {
    u32 n = 0;
    for (const fs::directory_entry& e : fs::directory_iterator(fs::path(path).parent_path()))
      if (e.path().extension() == ".tmp") ++n;
    return n;
  };
  std::string error;
  REQUIRE_MESSAGE(write_micromap_pack(path, generation, good.view(), &error), error);
  const std::string first = read_all(path);
  bool replaced = false;
  {
    std::ifstream holder(path, std::ios::binary);
    REQUIRE(holder.is_open());
    error.clear();
    CHECK_MESSAGE(write_micromap_pack(path, generation, good.view(), &error), error);
    CHECK(temps() == 0);
    error.clear();
    replaced = write_micromap_pack(path, generation, other.view(), &error);
#if defined(_WIN32)
    CHECK_FALSE(replaced);
    CHECK(error.find("the file there is in use") != std::string::npos);
#else
    CHECK_MESSAGE(replaced, error);
#endif
    CHECK(temps() == 0);
  }
  CHECK((read_all(path) == first) == !replaced);
  // Released, the other pack replaces it on every platform.
  REQUIRE_MESSAGE(write_micromap_pack(path, generation, other.view(), &error), error);
  CHECK(read_all(path) != first);
  CHECK(temps() == 0);
}

// **The micromap is a function of the triangles' states, not of where they were stored** (R208):
// the scene's five triangles assembled from one pack, and from two packs that hold its parts
// apart (one of them storing the shared words under an entry of its own), give the same indices,
// records and states; the shared words are one entry, and a 64-bit proposal the words refuse
// costs an entry and never a wrong state.
TEST_CASE("micromap cache: the assembly is the same micromap whichever parts were stored") {
  const PackFixture whole;
  // Part 0 alone, and part 1 alone with its entries renumbered from zero.
  MicromapPackPart first_part[1] = {whole.parts[0]};
  const i32 first_indices[3] = {0, gfx::k_micromap_fully_opaque, 0};
  const gfx::MicromapTriangle first_records[1] = {whole.triangles[0]};
  const u32 first_data[1] = {whole.data[0]};
  MicromapPackPart second_part[1] = {whole.parts[1]};
  const i32 second_indices[2] = {0, 1};
  const gfx::MicromapTriangle second_records[2] = {
      {0, 1, static_cast<u16>(gfx::k_micromap_format_4state)},
      {4, 2, static_cast<u16>(gfx::k_micromap_format_4state)}};
  const u32 second_data[2] = {whole.data[1], whole.data[2]};
  MicromapPackView split[2];
  split[0] = MicromapPackView{first_part, first_indices, first_records, first_data};
  split[1] = MicromapPackView{second_part, second_indices, second_records, second_data};
  const MicromapPackView one[1] = {whole.view()};
  const MicromapRun one_runs[2] = {{0, 0, 3, whole.parts[0].wanted},
                                   {0, 3, 2, whole.parts[1].wanted}};
  const MicromapRun split_runs[2] = {{0, 0, 3, whole.parts[0].wanted},
                                     {1, 0, 2, whole.parts[1].wanted}};
  MicromapAssembly a;
  MicromapAssembly b;
  REQUIRE(assemble_micromaps(one, one_runs, a));
  REQUIRE(assemble_micromaps(split, split_runs, b));
  // A run past its source's indices, or naming a source there is not, assembles nothing (R208-M2:
  // the bound holds whatever a part's key says).
  {
    const MicromapRun past[1] = {{1, 0, 3, nullptr}};  // split[1] holds two
    const MicromapRun nowhere[1] = {{2, 0, 1, nullptr}};
    MicromapAssembly refused;
    CHECK_FALSE(assemble_micromaps(split, past, refused));
    CHECK(refused.indices.empty());
    CHECK_FALSE(assemble_micromaps(split, nowhere, refused));
  }
  // Entries 0 and 1 of the pack are the same words at the same level: one entry.
  CHECK(a.triangles.size() == 2);
  CHECK(a.stats.unique_entries == 2);
  CHECK(a.stats.dedup_mismatches == 0);
  CHECK(a.stats.triangles == 5);
  CHECK(a.stats.special_opaque == 1);
  CHECK(a.stats.entries_per_level[1] == 3);
  CHECK(a.stats.wanted_per_level[2] == 2);
  // Level 1's words 0xe4 are its four states 0, 1, 2, 3: one transparent, one opaque, two unknown,
  // named three times; level 2's sixteen states of 0xa5a5ffff are 8 unknown-opaque, 4 unknown-
  // transparent and 4 opaque... counted by the states, once per triangle naming them.
  CHECK(a.stats.micro_transparent == 3 * 1 + 0);
  CHECK(a.stats.micro_opaque == 3 * 1 + 4);
  CHECK(a.stats.micro_unknown == 3 * 2 + 12);
  REQUIRE(a.indices.size() == b.indices.size());
  CHECK(std::memcmp(a.indices.data(), b.indices.data(), a.indices.size() * sizeof(i32)) == 0);
  REQUIRE(a.triangles.size() == b.triangles.size());
  CHECK(std::memcmp(a.triangles.data(), b.triangles.data(),
                    a.triangles.size() * sizeof(gfx::MicromapTriangle)) == 0);
  CHECK(a.total_bytes == b.total_bytes);
  for (u32 e = 0; e < a.triangles.size(); ++e) {
    const MicromapPackView& sa = one[a.entry_source[e]];
    const MicromapPackView& sb = split[b.entry_source[e]];
    CHECK(sa.data[sa.triangles[a.entry_index[e]].data_offset / 4] ==
          sb.data[sb.triangles[b.entry_index[e]].data_offset / 4]);
  }
}

// **A bake with no store, shared by its bytes** (R212; micromap_cache.h,
// `share_micromap_sections`). A bake's own sections as its sink is handed them: six entries over
// eight triangles, two of which are the same bytes under two entries (the same card under two
// material indices), one the same word at another level, one a byte apart from another in its
// last word. The bytes alike share; the word alike at another level and the entries a byte apart
// stay apart; the bake's own measures come through; the hashing is counted; and the micromap is
// the one an assembly of the same triangles from two sources gives whichever source is listed
// first — numbered by the scene's order, never by which bake handed its sections over first.
TEST_CASE("micromap cache: a bake with no store shares its entries by their bytes alone") {
  constexpr auto k_4state = static_cast<u16>(gfx::k_micromap_format_4state);
  // e0, e1: level 1, the same word. e2: that word at level 2 (its sixteen states, not four).
  // e3, e5: level 3, the same four words. e4: e3 with one byte of its last word changed.
  const gfx::MicromapTriangle records[6] = {{0, 1, k_4state},  {4, 1, k_4state},
                                            {8, 2, k_4state},  {12, 3, k_4state},
                                            {28, 3, k_4state}, {44, 3, k_4state}};
  const u32 data[15] = {0x000000e4u, 0x000000e4u, 0x000000e4u, 0xffffffffu, 0x55555555u,
                        0xaaaaaaaau, 0x000000e4u, 0xffffffffu, 0x55555555u, 0xaaaaaaaau,
                        0x010000e4u, 0xffffffffu, 0x55555555u, 0xaaaaaaaau, 0x000000e4u};
  const i32 indices[8] = {0, 1, gfx::k_micromap_fully_opaque, 2, 3, 4, 5, 1};
  gfx::MicromapStats baked;
  baked.wanted_per_level[3] = 5;
  baked.wanted_per_level[5] = 3;
  baked.micro_unknown_filter = 7;
  baked.dedup_mismatches = 1;
  baked.level_cap = 3;
  baked.levels_dropped = 1;
  baked.bake_ms = 2.5;
  gfx::MicromapSections sections;
  sections.indices = indices;
  sections.triangles = records;
  sections.data = data;
  sections.stats = &baked;
  MicromapShared shared;
  REQUIRE(share_micromap_sections(sections, shared));
  const MicromapAssembly& a = shared.assembly;
  // e1 is e0's bytes and e5 is e3's: four entries of six. e2 (e0's word at level 2) and e4 (a
  // byte apart from e3) are entries of their own.
  CHECK(shared.bake_entries == 6);
  CHECK(a.stats.unique_entries == 4);
  CHECK(a.triangles.size() == 4);
  const i32 expect[8] = {0, 0, gfx::k_micromap_fully_opaque, 1, 2, 3, 2, 0};
  REQUIRE(a.indices.size() == 8);
  CHECK(std::memcmp(a.indices.data(), expect, sizeof(expect)) == 0);
  CHECK(a.triangles[1].level == 2);
  CHECK(a.triangles[2].level == 3);
  CHECK(a.triangles[3].level == 3);
  CHECK(a.stats.data_bytes == 4 + 4 + 16 + 16);
  CHECK(a.stats.unique_per_level[1] == 1);
  CHECK(a.stats.unique_per_level[2] == 1);
  CHECK(a.stats.unique_per_level[3] == 2);
  CHECK(a.stats.entries_per_level[1] == 3);
  CHECK(a.stats.entries_per_level[2] == 1);
  CHECK(a.stats.entries_per_level[3] == 3);
  CHECK(a.stats.special_opaque == 1);
  // Every entry a triangle names hashed once: 4 + 4 + 4 + 16 + 16 + 16 bytes.
  CHECK(shared.hashed_bytes == 60);
  // What the budget is held to under `renderer.rt.micromap_share_budget` (R385) and under the
  // bake's own rule: eight indices, and 40 bytes of states in four entries against 60 in six. At
  // a budget between them the bake's own are over it and the shared are not.
  const u64 own_bytes = sizeof(data) + sizeof(indices) + 6 * u64{gfx::k_micromap_triangle_bytes};
  CHECK(own_bytes == 60 + 32 + 48);
  CHECK(a.total_bytes == 40 + 32 + 32);
  for (const u64 budget : {a.total_bytes, own_bytes - 1}) {
    CHECK(micromap_over_budget(own_bytes, budget, a.stats.level_cap));
    CHECK_FALSE(micromap_over_budget(a.total_bytes, budget, a.stats.level_cap));
  }
  CHECK(micromap_over_budget(a.total_bytes, a.total_bytes - 1, a.stats.level_cap));
  // What the states cannot say is the bake's; a refused proposal of either is an entry.
  CHECK(a.stats.wanted_per_level[3] == 5);
  CHECK(a.stats.wanted_per_level[5] == 3);
  CHECK(a.stats.micro_unknown_filter == 7);
  CHECK(a.stats.dedup_mismatches == 1);
  CHECK(a.stats.level_cap == 3);
  CHECK(a.stats.levels_dropped == 1);
  // The same triangles as two bakes' sections, listed in either order: the same micromap.
  const gfx::MicromapTriangle first_records[3] = {
      {0, 1, k_4state}, {4, 1, k_4state}, {8, 2, k_4state}};
  const u32 first_data[3] = {0x000000e4u, 0x000000e4u, 0x000000e4u};
  const i32 first_indices[4] = {0, 1, gfx::k_micromap_fully_opaque, 2};
  const gfx::MicromapTriangle second_records[4] = {
      {0, 3, k_4state}, {16, 3, k_4state}, {32, 3, k_4state}, {48, 1, k_4state}};
  const u32 second_data[13] = {0xffffffffu, 0x55555555u, 0xaaaaaaaau, 0x000000e4u, 0xffffffffu,
                               0x55555555u, 0xaaaaaaaau, 0x010000e4u, 0xffffffffu, 0x55555555u,
                               0xaaaaaaaau, 0x000000e4u, 0x000000e4u};
  const i32 second_indices[4] = {0, 1, 2, 3};
  const MicromapPackView first{{}, first_indices, first_records, first_data};
  const MicromapPackView second{{}, second_indices, second_records, second_data};
  const MicromapPackView in_order[2] = {first, second};
  const MicromapPackView reversed[2] = {second, first};
  const MicromapRun in_order_runs[2] = {{0, 0, 4, nullptr}, {1, 0, 4, nullptr}};
  const MicromapRun reversed_runs[2] = {{1, 0, 4, nullptr}, {0, 0, 4, nullptr}};
  for (const bool swap : {false, true}) {
    INFO(std::string(swap ? "the second bake's sections listed first" : "in order"));
    const std::span<const MicromapPackView> sources(swap ? reversed : in_order, 2);
    const std::span<const MicromapRun> runs(swap ? reversed_runs : in_order_runs, 2);
    MicromapAssembly b;
    REQUIRE(assemble_micromaps(sources, runs, b));
    REQUIRE(b.indices.size() == a.indices.size());
    CHECK(std::memcmp(b.indices.data(), a.indices.data(), sizeof(expect)) == 0);
    REQUIRE(b.triangles.size() == a.triangles.size());
    CHECK(std::memcmp(b.triangles.data(), a.triangles.data(),
                      a.triangles.size() * sizeof(gfx::MicromapTriangle)) == 0);
    for (u32 e = 0; e < a.triangles.size(); ++e) {
      const MicromapPackView& sa = shared.source;
      const MicromapPackView& sb = sources[b.entry_source[e]];
      const gfx::MicromapTriangle& ra = sa.triangles[a.entry_index[e]];
      const gfx::MicromapTriangle& rb = sb.triangles[b.entry_index[e]];
      REQUIRE(ra.level == rb.level);
      CHECK(std::memcmp(sa.data.data() + ra.data_offset / 4, sb.data.data() + rb.data_offset / 4,
                        static_cast<usize>(gfx::micromap_entry_bytes(ra.level))) == 0);
    }
  }
  // A bake's index past its entries, or a record past its states, shares nothing.
  {
    const i32 past[2] = {0, 6};
    gfx::MicromapSections bad = sections;
    bad.indices = past;
    MicromapShared refused;
    CHECK_FALSE(share_micromap_sections(bad, refused));
    CHECK(refused.assembly.indices.empty());
    const gfx::MicromapTriangle beyond[1] = {{12, 3, k_4state}};
    const i32 one[1] = {0};
    bad.indices = one;
    bad.triangles = beyond;
    bad.data = std::span<const u32>(data, 6);  // 24 bytes; the record wants 12 + 16
    CHECK_FALSE(share_micromap_sections(bad, refused));
  }
  // No measures handed over: the histogram is the per-triangle levels' (R208's `wanted`).
  {
    const u8 wanted[8] = {3, 3, 3, 3, 3, 5, 5, 5};
    gfx::MicromapSections bare = sections;
    bare.stats = nullptr;
    bare.wanted = wanted;
    MicromapShared from_levels;
    REQUIRE(share_micromap_sections(bare, from_levels));
    CHECK(from_levels.assembly.stats.wanted_per_level[3] == 5);
    CHECK(from_levels.assembly.stats.wanted_per_level[5] == 3);
    CHECK(from_levels.assembly.stats.micro_unknown_filter == 0);
  }
}

namespace {

// Every proposal the same hash: each entry after the first collides with it.
u64 colliding_hash(const void*, usize, u64) noexcept { return 1; }

}  // namespace

// **A hash proposes, the level and the words decide** (R212; micromap_assembly.h). With a hash
// that proposes the first entry for every later one, an entry is shared only when its level and
// every word are the first's: e1 is e0's bytes and shares it; e2 is e0's word at another level and
// e3 a byte apart at e0's level, and each stays an entry of its own; e4 is e3's bytes, but a
// refused entry is never what the hash proposes, so it is refused by e0 and takes an entry too (a
// cost, never a wrong state). Every triangle reads its own states through whatever entry it was
// given.
TEST_CASE("micromap cache: entries whose hashes collide are shared only when their bytes match") {
  constexpr auto k_4state = static_cast<u16>(gfx::k_micromap_format_4state);
  const gfx::MicromapTriangle records[5] = {
      {0, 1, k_4state}, {4, 1, k_4state}, {8, 2, k_4state}, {12, 1, k_4state}, {16, 1, k_4state}};
  const u32 data[5] = {0x000000e4u, 0x000000e4u, 0x000000e4u, 0x000000e5u, 0x000000e5u};
  const i32 indices[6] = {0, 1, 2, 3, 4, 0};
  const MicromapPackView pack{{}, indices, records, data};
  const MicromapRun run{0, 0, 6, nullptr};
  MicromapAssembly a;
  REQUIRE(assemble_micromaps_hashed(std::span<const MicromapPackView>(&pack, 1),
                                    std::span<const MicromapRun>(&run, 1), a, &colliding_hash));
  REQUIRE(a.indices.size() == 6);
  const i32 expect[6] = {0, 0, 1, 2, 3, 0};
  CHECK(std::memcmp(a.indices.data(), expect, sizeof(expect)) == 0);
  CHECK(a.stats.unique_entries == 4);
  CHECK(a.stats.dedup_mismatches == 3);
  // Each triangle's entry holds its own level and states, word for word.
  for (u32 t = 0; t < 6; ++t) {
    INFO("triangle " << t);
    const gfx::MicromapTriangle& own = records[indices[t]];
    const u32 e = static_cast<u32>(a.indices[t]);
    const gfx::MicromapTriangle& held = records[a.entry_index[e]];
    CHECK(a.triangles[e].level == own.level);
    CHECK(held.level == own.level);
    CHECK(std::memcmp(data + held.data_offset / 4, data + own.data_offset / 4,
                      static_cast<usize>(gfx::micromap_entry_bytes(own.level))) == 0);
  }
  // The real hash shares e3 and e4 by their bytes and refuses nothing.
  MicromapAssembly real;
  REQUIRE(assemble_micromaps(std::span<const MicromapPackView>(&pack, 1),
                             std::span<const MicromapRun>(&run, 1), real));
  CHECK(real.stats.unique_entries == 3);
  CHECK(real.stats.dedup_mismatches == 0);
}

namespace {

// **Made-up parts** (R211): part `n` is a hundred triangles, a function of `n` alone — ten fully
// opaque, ten naming level-3 states every part shares, eighty naming level-6 states of its own —
// so a part is about 80 KiB of states and any set of parts has one right micromap.
constexpr u32 k_made_triangles = 100;
u64 made_key(u32 n) { return 0x1000u + u64{n}; }

// The parts as one pack, in the order given: what a load of those parts bakes and stores, and,
// apart from its header, the micromap a scene of those parts in that order builds.
MicromapPackData made_pack(const Vector<u32>& numbers) {
  Vector<i32> indices;
  Vector<gfx::MicromapTriangle> records;
  Vector<u32> words;
  Vector<MicromapPackPart> parts;
  Vector<MicromapRun> runs;
  for (const u32 n : numbers) {
    MicromapPackPart part;
    part.key = made_key(n);
    part.triangle_count = k_made_triangles;
    part.wanted[6] = k_made_triangles;
    parts.push_back(part);
    runs.push_back(MicromapRun{0, static_cast<u32>(indices.size()), k_made_triangles, nullptr});
    for (u32 t = 0; t < k_made_triangles; ++t) {
      if (t % 10 == 0) {
        indices.push_back(gfx::k_micromap_fully_opaque);
        continue;
      }
      const bool shared = t % 10 == 1;
      gfx::MicromapTriangle r;
      r.data_offset = static_cast<u32>(words.size() * sizeof(u32));
      r.level = static_cast<u16>(shared ? 3 : 6);
      indices.push_back(static_cast<i32>(records.size()));
      records.push_back(r);
      const u32 count = static_cast<u32>(gfx::micromap_entry_bytes(r.level) / sizeof(u32));
      for (u32 w = 0; w < count; ++w)
        words.push_back(static_cast<u32>(
            hash_combine(shared ? u64{0} : u64{n} + 1, (u64{t} << 32) | w) & 0xffffffffu));
    }
  }
  MicromapPackView raw;
  raw.indices = std::span<const i32>(indices.data(), indices.size());
  raw.triangles = std::span<const gfx::MicromapTriangle>(records.data(), records.size());
  raw.data = std::span<const u32>(words.data(), words.size());
  MicromapPackData out;
  REQUIRE(compact_micromaps(std::span<const MicromapPackView>(&raw, 1),
                            std::span<const MicromapRun>(runs.data(), runs.size()), out));
  out.parts = std::move(parts);
  return out;
}

std::string store_made(const std::string& root, u64 generation, const Vector<u32>& numbers) {
  const MicromapPackData pack = made_pack(numbers);
  const std::string path = micromap_pack_path(root, generation, pack.view().parts);
  std::string error;
  REQUIRE_MESSAGE(write_micromap_pack(path, generation, pack.view(), &error), error);
  return path;
}

// What the micromap of `pack`'s triangles takes: the figure the budget is held to.
u64 made_bytes(const MicromapPackData& pack) {
  return pack.states_bytes() + u64{pack.indices.size()} * sizeof(i32) +
         u64{pack.triangles.size()} * gfx::k_micromap_triangle_bytes;
}

bool same_micromap(const MicromapPackData& a, const MicromapPackData& b) {
  return a.indices == b.indices && a.data == b.data && a.triangles.size() == b.triangles.size() &&
         std::memcmp(a.triangles.data(), b.triangles.data(),
                     a.triangles.size() * sizeof(gfx::MicromapTriangle)) == 0;
}

struct StoreLoad {
  MicromapStoreRead read;
  MicromapCacheReport report;
  Vector<std::string> damaged;
  u32 found = 0;
  MicromapPackData micromap;  // when every part was found
};
// A scene of the parts in that order, read from the store as a load reads it.
StoreLoad load_made(MicromapStore& store, const Vector<u32>& numbers, u64 budget = 0) {
  StoreLoad out;
  Vector<MicromapWant> wants;
  for (const u32 n : numbers)
    wants.push_back(MicromapWant{made_key(n), k_made_triangles});
  read_micromap_store(store, std::span<const MicromapWant>(wants.data(), wants.size()), budget,
                      out.read, out.report, out.damaged);
  Vector<MicromapPackView> sources;
  for (const MicromapPackData& pack : out.read.packs)
    sources.push_back(pack.view());
  Vector<MicromapRun> runs;
  for (u32 w = 0; w < wants.size(); ++w) {
    const u32 s = out.read.source[w];
    if (s == k_micromap_not_stored) continue;
    ++out.found;
    runs.push_back(MicromapRun{s, out.read.packs[s].first_triangle[out.read.part[w]],
                               k_made_triangles, nullptr});
  }
  if (out.found == wants.size()) {
    REQUIRE(compact_micromaps(std::span<const MicromapPackView>(sources.data(), sources.size()),
                              std::span<const MicromapRun>(runs.data(), runs.size()),
                              out.micromap));
  }
  return out;
}

MicromapStore open_made(const std::string& root, u64 generation) {
  MicromapStore store;
  MicromapCacheReport report;
  Vector<std::string> damaged;
  open_micromap_store(root, generation, store, report, damaged);
  CHECK(damaged.empty());
  return store;
}

// A pack as R208 wrote it: the magic, 2, the generation, one hash over everything after the
// prefix, the header's length, the counts, each part's key, triangles and histogram, then the
// indices, the records and the states. Written out here and not by the engine, which reads this
// layout and never writes it.
std::string whole_layout(u64 generation, const MicromapPackView& pack,
                         std::string* header = nullptr) {
  std::string out;
  auto put = [&](u64 v, u32 bytes) {
    for (u32 i = 0; i < bytes; ++i)
      out.push_back(static_cast<char>((v >> (8 * i)) & 0xffu));
  };
  put(k_micromap_file_magic, 4);
  put(2, 4);
  put(generation, 8);
  put(0, 8);
  put(48 + (12 + sizeof(MicromapPackPart::wanted)) * pack.parts.size(), 4);
  put(pack.parts.size(), 4);
  put(pack.indices.size(), 4);
  put(pack.triangles.size(), 4);
  put(pack.data.size() * sizeof(u32), 8);
  for (const MicromapPackPart& part : pack.parts) {
    put(part.key, 8);
    put(part.triangle_count, 4);
    for (const u32 wanted : part.wanted)
      put(wanted, 4);
  }
  // Each section here is under the 4 MiB pieces the layout hashes by: one piece each.
  u64 h = hash_bytes(out.data() + 28, out.size() - 28);
  const std::span<const std::byte> sections[3] = {
      std::as_bytes(pack.indices), std::as_bytes(pack.triangles), std::as_bytes(pack.data)};
  for (const std::span<const std::byte>& section : sections) {
    REQUIRE(section.size() <= 4194304);
    if (!section.empty()) h = hash_bytes(section.data(), section.size(), h);
  }
  for (u32 i = 0; i < 8; ++i)
    out[16 + i] = static_cast<char>((h >> (8 * i)) & 0xffu);
  if (header != nullptr) *header = out;
  for (const std::span<const std::byte>& section : sections)
    out.append(reinterpret_cast<const char*>(section.data()), section.size());
  return out;
}

}  // namespace

// **A load reads of a pack the parts it holds** (R211): two parts of twelve, in the scene's order
// and not the pack's, give the micromap a bake of those two gives, for less than half the file's
// bytes read and held; a part asked for twice is read once; a changed byte in a part nobody asked
// for refuses nothing, and refuses the load that asks for it.
TEST_CASE("micromap cache: a load reads the parts it holds and builds the same micromap") {
  test::TempDir dir{"omm_need"};
  const u64 generation = 0x2110;
  Vector<u32> all;
  for (u32 n = 0; n < 12; ++n)
    all.push_back(n);
  const std::string path = store_made(dir.path(), generation, all);
  const u64 file = read_all(path).size();
  MicromapStore store = open_made(dir.path(), generation);
  REQUIRE(store.packs.size() == 1);
  const StoreLoad two = load_made(store, {6, 1});
  REQUIRE(two.found == 2);
  CHECK(same_micromap(two.micromap, made_pack({6, 1})));
  MESSAGE("two parts of twelve: " << two.report.read_bytes << " bytes read and "
                                  << two.report.held_bytes << " held of a file of " << file);
  CHECK(two.report.whole_bytes == file);
  CHECK(two.report.read_bytes > 0);
  CHECK(two.report.read_bytes * 2 < file);
  CHECK(two.report.held_bytes * 2 < file);
  CHECK(two.report.packs_read == 1);
  const StoreLoad twice = load_made(store, {1, 6, 1});
  REQUIRE(twice.found == 3);
  CHECK(same_micromap(twice.micromap, made_pack({1, 6, 1})));
  CHECK(twice.report.read_bytes == two.report.read_bytes);
  // The whole of it is the pack, byte for byte.
  const StoreLoad whole = load_made(store, all);
  REQUIRE(whole.found == 12);
  CHECK(same_micromap(whole.micromap, made_pack(all)));

  // The last byte is part 11's last states.
  std::string bytes = read_all(path);
  bytes[bytes.size() - 1] ^= 0x01;
  write_all(path, bytes);
  store = open_made(dir.path(), generation);
  const StoreLoad beside = load_made(store, {6, 1});
  REQUIRE(beside.found == 2);
  CHECK(beside.report.packs_refused == 0);
  CHECK(same_micromap(beside.micromap, made_pack({6, 1})));
  const StoreLoad named = load_made(store, {6, 11});
  CHECK(named.found == 0);
  CHECK(named.report.packs_refused == 1);
  CHECK(named.report.refused.find("content hash") != std::string::npos);
  REQUIRE(named.damaged.size() == 1);
  CHECK(named.damaged[0] == path);
  // Once refused, the load asks it for nothing more.
  CHECK(load_made(store, {6, 1}).found == 0);
}

// **A cap over its budget is found before any states are read** (R211), and never one that is not:
// at the micromap's own bytes the cap stands, and a byte under them it does not. A scene in one
// pack is told by the header, no section read; one in two packs, whose shared entries the headers
// cannot see, by the tables; a part not stored only leaves the figure lower.
TEST_CASE("micromap cache: a cap over the budget is told by headers and tables, never wrongly") {
  test::TempDir dir{"omm_cap"};
  const u64 generation = 0x2111;
  store_made(dir.path(), generation, {1, 2, 3});
  store_made(dir.path(), generation, {4, 5, 6});
  MicromapStore store = open_made(dir.path(), generation);
  REQUIRE(store.packs.size() == 2);
  {
    const u64 bytes = made_bytes(made_pack({1, 2, 3}));
    const StoreLoad fits = load_made(store, {1, 2, 3}, bytes);
    CHECK_FALSE(fits.read.over_budget);
    CHECK(fits.found == 3);
    CHECK(fits.report.caps_from_headers == 0);
    const StoreLoad over = load_made(store, {1, 2, 3}, bytes - 1);
    CHECK(over.read.over_budget);
    CHECK(over.found == 0);
    CHECK(over.report.caps_from_headers == 1);
    CHECK(over.report.read_bytes == 0);
    CHECK(over.report.held_bytes == 0);
    CHECK(over.report.packs_read == 0);
  }
  {
    const Vector<u32> both = {1, 2, 3, 4, 5, 6};
    const u64 bytes = made_bytes(made_pack(both));
    const StoreLoad fits = load_made(store, both, bytes);
    CHECK_FALSE(fits.read.over_budget);
    REQUIRE(fits.found == 6);
    CHECK(same_micromap(fits.micromap, made_pack(both)));
    const StoreLoad over = load_made(store, both, bytes - 1);
    CHECK(over.read.over_budget);
    CHECK(over.report.caps_from_headers == 0);
    CHECK(over.report.caps_from_tables == 1);
    CHECK(over.report.packs_read == 0);
    // The tables and not the states.
    CHECK(over.report.read_bytes > 0);
    CHECK(over.report.read_bytes * 10 < over.report.whole_bytes);
  }
  {
    // Part 9 is not stored: its indices count and its states are unknown, so what is known decides
    // only when it alone is over.
    const u64 known = made_bytes(made_pack({1, 2, 3})) + k_made_triangles * sizeof(i32);
    CHECK(load_made(store, {1, 2, 3, 9}, known - 1).read.over_budget);
    const StoreLoad unknown = load_made(store, {1, 2, 3, 9}, known);
    CHECK_FALSE(unknown.read.over_budget);
    CHECK(unknown.found == 3);
    CHECK(unknown.read.source[3] == k_micromap_not_stored);
  }
  CHECK_FALSE(micromap_over_budget(10, 10, 6));
  CHECK(micromap_over_budget(11, 10, 1));
  CHECK_FALSE(micromap_over_budget(11, 10, 0));
  CHECK_FALSE(micromap_over_budget(11, 0, 6));
}

// **A pack of the layout before bakes nothing again** (R211). The bytes R208 wrote, held to the pin
// its own case had for this fixture's header, are listed and read: whole, to be checked, and then
// the parts a scene holds and no more, into the micromap the new layout gives. A budget is held by
// what it holds, never by its silent header; a changed byte anywhere in it refuses it whole; the
// same parts stored again are read from the new layout; and a merge takes it in.
TEST_CASE("micromap cache: a pack of the layout before is read and nothing is baked again") {
  {
    const PackFixture fx;
    std::string header;
    (void)whole_layout(0x00c0ffee00c0ffeeull, fx.view(), &header);
    CHECK(hex(hash_bytes(header.data(), header.size())) == "0x86b48845e0660e5b");  // R208's pin
  }
  test::TempDir dir{"omm_whole"};
  const u64 generation = 0x2114;
  const std::string folder = micromap_generation_dir(dir.path(), generation);
  std::filesystem::create_directories(std::filesystem::path(folder));
  const std::string old_path = folder + "/00000000000000aa.omm";
  const MicromapPackData old_pack = made_pack({1, 2, 3, 4});
  const std::string old_bytes = whole_layout(generation, old_pack.view());
  write_all(old_path, old_bytes);

  MicromapStore store = open_made(dir.path(), generation);
  REQUIRE(store.packs.size() == 1);
  CHECK(store.packs[0].layout == k_micromap_layout_whole);
  const StoreLoad some = load_made(store, {4, 2});
  REQUIRE(some.found == 2);
  CHECK(same_micromap(some.micromap, made_pack({4, 2})));
  CHECK(some.report.read_bytes == old_bytes.size());
  CHECK(some.report.held_bytes >= old_bytes.size());  // whole, for a moment
  REQUIRE(some.read.packs.size() == 1);
  CHECK(some.read.packs[0].held_bytes() < old_bytes.size());
  const StoreLoad all = load_made(store, {1, 2, 3, 4});
  REQUIRE(all.found == 4);
  CHECK(same_micromap(all.micromap, made_pack({1, 2, 3, 4})));

  // The budget at two parts' own bytes stands, and a byte under them it does not: the two parts
  // not asked for are not counted.
  const u64 two = made_bytes(made_pack({4, 2}));
  CHECK_FALSE(load_made(store, {4, 2}, two).read.over_budget);
  const StoreLoad over = load_made(store, {4, 2}, two - 1);
  CHECK(over.read.over_budget);
  CHECK(over.report.caps_from_headers == 0);
  CHECK(over.report.caps_from_tables == 1);

  // Merged with packs of the new layout: the parts are the same.
  store_made(dir.path(), generation, {7, 8});
  store = open_made(dir.path(), generation);
  REQUIRE(store.packs.size() == 2);
  const u32 both[2] = {0, 1};
  MicromapMergeReport merged;
  REQUIRE_MESSAGE(merge_micromap_packs(dir.path(), store, both, merged), merged.error);
  CHECK(merged.error.empty());
  CHECK(read_all(old_path) == old_bytes);  // left as it was
  store = open_made(dir.path(), generation);
  REQUIRE(store.packs.size() == 3);
  CHECK(store.packs[0].path == merged.path);
  CHECK(store.packs[0].layout == k_micromap_layout_parts);
  const StoreLoad across = load_made(store, {8, 3});
  REQUIRE(across.found == 2);
  CHECK(across.report.packs_read == 1);
  CHECK(same_micromap(across.micromap, made_pack({8, 3})));

  // In a folder that holds the same parts in both layouts, the new one is read.
  test::TempDir twice{"omm_whole_twice"};
  const std::string beside = store_made(twice.path(), generation, {1, 2, 3, 4});
  write_all(micromap_generation_dir(twice.path(), generation) + "/00000000000000aa.omm", old_bytes);
  MicromapStore pair = open_made(twice.path(), generation);
  REQUIRE(pair.packs.size() == 2);
  CHECK(pair.packs[0].path == beside);
  CHECK(pair.superseded[1] == 1);

  // A changed byte in a part the scene does not hold: there is one hash, so the pack is refused.
  test::TempDir spoiled{"omm_whole_spoiled"};
  const std::string bad = micromap_generation_dir(spoiled.path(), generation) + "/bad.omm";
  std::filesystem::create_directories(std::filesystem::path(bad).parent_path());
  std::string bytes = old_bytes;
  bytes[bytes.size() - 1] ^= 0x01;
  write_all(bad, bytes);
  store = open_made(spoiled.path(), generation);
  const StoreLoad refused = load_made(store, {1});
  CHECK(refused.found == 0);
  CHECK(refused.report.refused.find("content hash") != std::string::npos);
  REQUIRE(refused.damaged.size() == 1);
  CHECK(refused.damaged[0] == bad);
}

// **Packs that pile up are merged, and none is removed** (R211). Sixteen packs are left alone; with
// a seventeenth the smallest are merged into one, whose bytes and name do not depend on which
// process does it or in what order the packs were stored. Every scene builds the micromap it built
// before: read from the packs by a load that listed the folder before the merge, however long ago,
// and from the merged pack, alone, after it.
TEST_CASE("micromap cache: packs that pile up are merged and every scene's micromap is the same") {
  test::TempDir dir{"omm_merge"};
  test::TempDir elsewhere{"omm_merge_other"};
  const u64 generation = 0x2112;
  constexpr u32 k_packs = k_micromap_packs_max + 1;
  Vector<u32> plan;
  Vector<std::string> paths;
  for (u32 i = 0; i < k_packs; ++i) {
    if (i + 1 == k_packs) {
      plan_micromap_merge(open_made(dir.path(), generation), plan);
      CHECK(plan.empty());  // the most a folder may hold
    }
    paths.push_back(store_made(dir.path(), generation, {2 * i, 2 * i + 1}));
    const u32 back = k_packs - 1 - i;
    store_made(elsewhere.path(), generation, {2 * back, 2 * back + 1});
  }
  const Vector<u32> scene = {2 * k_packs - 1, 4, 17, 0};
  const MicromapPackData expected = made_pack(scene);
  MicromapStore before = open_made(dir.path(), generation);
  plan_micromap_merge(before, plan);
  REQUIRE(plan.size() == k_packs);
  MicromapMergeReport merged;
  REQUIRE_MESSAGE(merge_micromap_packs(dir.path(), before,
                                       std::span<const u32>(plan.data(), plan.size()), merged),
                  merged.error);
  CHECK(merged.packs == k_packs);
  CHECK(merged.bytes == read_all(merged.path).size());

  // Another process, whose packs were stored the other way about: the same name, the same bytes.
  MicromapStore theirs = open_made(elsewhere.path(), generation);
  plan_micromap_merge(theirs, plan);
  MicromapMergeReport again;
  REQUIRE_MESSAGE(merge_micromap_packs(elsewhere.path(), theirs,
                                       std::span<const u32>(plan.data(), plan.size()), again),
                  again.error);
  CHECK(std::filesystem::path(again.path).filename() ==
        std::filesystem::path(merged.path).filename());
  CHECK(read_all(again.path) == read_all(merged.path));

  // The load that listed the folder before the merge still reads what it listed: every pack is
  // where it was.
  for (const std::string& path : paths)
    CHECK(std::filesystem::exists(std::filesystem::path(path)));
  const StoreLoad old_list = load_made(before, scene);
  REQUIRE(old_list.found == scene.size());
  CHECK(old_list.report.packs_refused == 0);
  CHECK(same_micromap(old_list.micromap, expected));

  MicromapStore after = open_made(dir.path(), generation);
  REQUIRE(after.packs.size() == k_packs + 1);
  CHECK(after.packs[0].path == merged.path);
  u32 superseded = 0;
  for (const u8 s : after.superseded)
    superseded += s;
  CHECK(superseded == k_packs);
  CHECK(after.superseded[0] == 0);
  plan_micromap_merge(after, plan);
  CHECK(plan.empty());
  const StoreLoad from_one = load_made(after, scene);
  REQUIRE(from_one.found == scene.size());
  CHECK(from_one.report.packs_read == 1);
  CHECK(same_micromap(from_one.micromap, expected));

  // A pack someone else takes away under a listing (another generation's prune, a hand) is a miss,
  // baked, and never damage.
  for (const std::string& path : paths)
    std::filesystem::remove(std::filesystem::path(path));
  const StoreLoad gone = load_made(before, scene);
  CHECK(gone.found == 0);
  CHECK(gone.report.packs_refused > 0);
  CHECK(gone.damaged.empty());
}

// **What a merge will not do** (R211): take a pack that does not read, take more than its bytes, or
// write for fewer than eight packs. And of two packs of the same parts one alone is superseded,
// whichever process asks.
TEST_CASE("micromap cache: a merge takes only sound packs, the smallest, up to its bytes") {
  test::TempDir dir{"omm_merge_refused"};
  const u64 generation = 0x2113;
  store_made(dir.path(), generation, {1, 2});
  const std::string spoiled = store_made(dir.path(), generation, {3, 4});
  std::string bytes = read_all(spoiled);
  bytes[bytes.size() - 1] ^= 0x01;
  write_all(spoiled, bytes);
  MicromapStore store = open_made(dir.path(), generation);
  REQUIRE(store.packs.size() == 2);
  const u32 both[2] = {0, 1};
  MicromapMergeReport refused;
  CHECK_FALSE(merge_micromap_packs(dir.path(), store, both, refused));
  CHECK(refused.error.find("content hash") != std::string::npos);
  CHECK(open_made(dir.path(), generation).packs.size() == 2);
  // The same parts in another order are another name and the same answer.
  store_made(dir.path(), generation, {2, 1});
  store = open_made(dir.path(), generation);
  REQUIRE(store.packs.size() == 3);
  u32 superseded = 0;
  for (const u8 s : store.superseded)
    superseded += s;
  CHECK(superseded == 1);
  // With two sound packs beside it the spoiled one is passed over, named, and left where it is.
  store_made(dir.path(), generation, {5, 6, 7});
  store = open_made(dir.path(), generation);
  REQUIRE(store.packs.size() == 4);
  const u32 every[4] = {0, 1, 2, 3};
  MicromapMergeReport passed;
  REQUIRE_MESSAGE(merge_micromap_packs(dir.path(), store, every, passed), passed.error);
  CHECK(passed.packs == 3);
  CHECK(passed.error.find("content hash") != std::string::npos);
  CHECK(std::filesystem::exists(std::filesystem::path(spoiled)));
  store = open_made(dir.path(), generation);
  CHECK(store.packs[0].path == passed.path);
  CHECK(store.packs[0].parts.size() == 5);

  // The plan reads headers alone: made-up lengths.
  auto listed = [](u32 count, u64 file_bytes, u32 large) {
    MicromapStore made;
    for (u32 i = 0; i < count; ++i) {
      MicromapPackIndex index;
      index.path = std::to_string(100 + i);
      index.file_bytes = i < large ? k_micromap_merge_bytes + 1 : file_bytes;
      made.packs.push_back(std::move(index));
    }
    made.superseded.assign(count, u8{0});
    made.refused.assign(count, u8{0});
    return made;
  };
  Vector<u32> plan;
  constexpr u32 k_packs = k_micromap_packs_max + 2;
  plan_micromap_merge(listed(k_packs, u64{1} << 20, 1), plan);
  CHECK(plan.size() == k_packs - 1);  // every one but the large
  if (!plan.empty()) CHECK(plan[0] == 1);
  plan_micromap_merge(listed(k_packs, k_micromap_merge_bytes / 10, 0), plan);
  CHECK(plan.size() == 10);  // as many as the bytes allow
  plan_micromap_merge(listed(k_packs, k_micromap_merge_bytes / k_micromap_merge_least, 0), plan);
  CHECK(plan.size() == k_micromap_merge_least);
  // Fewer than the least fit, so a folder of large packs is not written again at every store.
  plan_micromap_merge(listed(k_packs, k_micromap_merge_bytes / (k_micromap_merge_least - 1), 0),
                      plan);
  CHECK(plan.empty());
  plan_micromap_merge(listed(k_packs, u64{1} << 20, k_packs - k_micromap_merge_least + 1), plan);
  CHECK(plan.empty());
}

// **What bounds the folder** (R208): a store keeps its own generation and the most recently used
// other, removes every pack of the rest and R207's whole-scene files, removes the packs a read
// refused, and sweeps a temporary file a store that died left once it is a minute old — never a
// younger one, which may be another process's store under way, and never a file a store did not
// write.
TEST_CASE("micromap cache: a store keeps two generations and leaves no dead store's temp") {
  test::TempDir dir{"omm_prune"};
  namespace fs = std::filesystem;
  const std::string root = dir.path();
  const u64 current = 0x1111;
  const u64 recent = 0x2222;
  const u64 old = 0x3333;
  const u64 older = 0x4444;
  auto make = [](const std::string& path) { write_all(path, "x"); };
  auto age = [](const std::string& path, std::chrono::minutes ago) {
    fs::last_write_time(fs::path(path), fs::file_time_type::clock::now() - ago);
  };
  for (const u64 g : {current, recent, old, older}) {
    const std::string gen = micromap_generation_dir(root, g);
    fs::create_directories(gen);
    make(gen + "/a.omm");
    make(gen + "/used");
  }
  age(micromap_generation_dir(root, recent) + "/used", std::chrono::minutes(10));
  age(micromap_generation_dir(root, old) + "/used", std::chrono::minutes(100));
  age(micromap_generation_dir(root, older) + "/used", std::chrono::minutes(1000));
  make(micromap_generation_dir(root, old) + "/c.omp");        // a pack of the newer layout
  make(micromap_generation_dir(root, older) + "/notes.txt");  // not a store's: the folder stays
  const std::string here = micromap_generation_dir(root, current);
  make(here + "/b.omm");
  make(here + "/dead.omm.1.ff.tmp");
  age(here + "/dead.omm.1.ff.tmp", std::chrono::minutes(5));
  make(here + "/live.omm.2.ee.tmp");               // a store under way
  make(root + "/micromaps/00c0ffee00c0ffee.omm");  // R207's whole-scene file
  // R207's temporaries at the root by the same age rule (R208-L4): a binary of that format may be
  // storing into this root now.
  make(root + "/micromaps/00c0ffee00c0ffee.omm.3.dd.tmp");
  age(root + "/micromaps/00c0ffee00c0ffee.omm.3.dd.tmp", std::chrono::minutes(5));
  make(root + "/micromaps/00c0ffee00c0ffee.omm.4.cc.tmp");
  // The kept other generation's dead store's temporary is swept too (R208-L6), a live one kept.
  const std::string kept = micromap_generation_dir(root, recent);
  make(kept + "/dead.omm.5.bb.tmp");
  age(kept + "/dead.omm.5.bb.tmp", std::chrono::minutes(5));
  make(kept + "/live.omm.6.aa.tmp");
  const std::string damaged[1] = {here + "/b.omm"};
  MicromapPruneReport report;
  const i64 now = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::system_clock::now().time_since_epoch())
                      .count();
  prune_micromap_store(root, current, damaged, now, report);
  MESSAGE("swept " << report.swept << ", packs " << report.packs << ", generations "
                   << report.generations);
  CHECK(fs::exists(here + "/a.omm"));
  CHECK_FALSE(fs::exists(here + "/b.omm"));
  CHECK_FALSE(fs::exists(here + "/dead.omm.1.ff.tmp"));
  CHECK(fs::exists(here + "/live.omm.2.ee.tmp"));
  CHECK(fs::exists(micromap_generation_dir(root, recent) + "/a.omm"));
  CHECK_FALSE(fs::exists(micromap_generation_dir(root, old)));
  CHECK_FALSE(fs::exists(micromap_generation_dir(root, older) + "/a.omm"));
  CHECK(fs::exists(micromap_generation_dir(root, older) + "/notes.txt"));
  CHECK_FALSE(fs::exists(root + "/micromaps/00c0ffee00c0ffee.omm"));
  CHECK_FALSE(fs::exists(root + "/micromaps/00c0ffee00c0ffee.omm.3.dd.tmp"));
  CHECK(fs::exists(root + "/micromaps/00c0ffee00c0ffee.omm.4.cc.tmp"));
  CHECK_FALSE(fs::exists(kept + "/dead.omm.5.bb.tmp"));
  CHECK(fs::exists(kept + "/live.omm.6.aa.tmp"));
  CHECK(report.swept == 3);
  CHECK(report.packs == 5);  // the damaged pack, old's two, older's and R207's file
  CHECK(report.generations == 1);
}

namespace {

// Every file under `root`, by its path, its length and when it was last written: what a command
// that touched nothing leaves the same.
Vector<std::string> files_under(const std::string& root) {
  namespace fs = std::filesystem;
  Vector<std::string> out;
  for (const fs::directory_entry& e : fs::recursive_directory_iterator(fs::path(root))) {
    if (!e.is_regular_file()) continue;
    const auto written = std::chrono::duration_cast<std::chrono::microseconds>(
        e.last_write_time().time_since_epoch());
    out.push_back(fs::relative(e.path(), fs::path(root)).generic_string() + " " +
                  std::to_string(e.file_size()) + " " + std::to_string(written.count()));
  }
  std::sort(out.begin(), out.end());
  return out;
}

// "<generation>/<file>", as the report names a pack: two generations may hold the same file name.
std::string note_of(const std::string& path) {
  const std::filesystem::path p(path);
  return p.parent_path().filename().string() + "/" + p.filename().string();
}

}  // namespace

// **The packs a merge left behind, removed by hand** (R432): the ones the store marks superseded in
// every generation's folder and no other file; a dry run names the same ones and touches nothing;
// and a load after it reads the same parts from the same pack into the same micromap, with nothing
// left to bake and no superseded header to read.
TEST_CASE("micromap cache: superseded packs are removed by hand and nothing is baked again") {
  test::TempDir dir{"omm_superseded"};
  namespace fs = std::filesystem;
  const std::string& root = dir.path();
  const u64 generation = 0x4321;
  const u64 second = 0x4322;
  constexpr u32 k_packs = k_micromap_packs_max + 1;
  Vector<std::string> gone;
  for (u32 i = 0; i < k_packs; ++i)
    gone.push_back(store_made(root, generation, {2 * i, 2 * i + 1}));
  Vector<u32> plan;
  const MicromapStore piled = open_made(root, generation);
  plan_micromap_merge(piled, plan);
  REQUIRE(plan.size() == k_packs);
  MicromapMergeReport merged;
  REQUIRE_MESSAGE(merge_micromap_packs(root, piled, std::span<const u32>(plan.data(), plan.size()),
                                       merged),
                  merged.error);
  // A pack stored after the merge, whose part is in no other.
  const std::string later = store_made(root, generation, {2 * k_packs});
  // Another generation's folder is judged by its own packs: parts 0 and 1 are in the merged pack
  // above, and that supersedes nothing here. Its copy in the older layout is superseded, here.
  const std::string alone = store_made(root, second, {0, 1});
  const std::string older = micromap_generation_dir(root, second) + "/0123456789abcdef.omm";
  write_all(older, whole_layout(second, made_pack({0, 1}).view()));
  gone.push_back(older);
  // What is no pack of a generation's folder is not this command's.
  touch_micromap_generation(root, generation);
  write_all(later + ".1.ff.tmp", "x");
  write_all(root + "/micromaps/00c0ffee00c0ffee.omm", "x");
  fs::create_directories(root + "/micromaps/notes");
  fs::copy_file(fs::path(gone[0]), fs::path(root + "/micromaps/notes/a.omp"));

  const Vector<u32> scene = {2 * k_packs, 2 * k_packs - 1, 4, 17, 0};
  MicromapStore before = open_made(root, generation);
  const StoreLoad had = load_made(before, scene);
  REQUIRE(had.found == scene.size());
  u64 bytes = 0;
  for (const std::string& path : gone)
    bytes += fs::file_size(fs::path(path));

  const Vector<std::string> files = files_under(root);
  MicromapSupersededReport dry;
  std::string error;
  REQUIRE_MESSAGE(remove_superseded_micromaps(root, true, dry, &error), error);
  CHECK((files_under(root) == files));
  CHECK(dry.generations == 2);
  CHECK(dry.kept == 3);  // the merged pack, the later one and the second generation's
  CHECK(dry.removed.size() == gone.size());
  CHECK(dry.left.empty());
  CHECK(dry.bytes == bytes);

  MicromapSupersededReport wet;
  REQUIRE_MESSAGE(remove_superseded_micromaps(root, false, wet, &error), error);
  CHECK(wet.kept == dry.kept);
  CHECK(wet.bytes == bytes);
  CHECK(wet.left.empty());
  CHECK(wet.failed == 0);
  REQUIRE(wet.removed.size() == dry.removed.size());
  for (u32 i = 0; i < wet.removed.size(); ++i)
    CHECK(wet.removed[i].pack == dry.removed[i].pack);
  // Exactly those files are gone, and every other is as it was.
  Vector<std::string> rest;
  for (const std::string& file : files) {
    bool taken = false;
    for (const std::string& path : gone)
      taken = taken || file.find("micromaps/" + note_of(path) + " ") != std::string::npos;
    if (!taken) rest.push_back(file);
  }
  CHECK(rest.size() + gone.size() == files.size());
  CHECK((files_under(root) == rest));
  CHECK(fs::exists(fs::path(alone)));

  MicromapStore after = open_made(root, generation);
  REQUIRE(after.packs.size() == 2);
  CHECK(after.packs[0].path == merged.path);
  CHECK(after.superseded[0] == 0);
  CHECK(after.superseded[1] == 0);
  CHECK(after.parts.size() == before.parts.size());
  const StoreLoad has = load_made(after, scene);
  REQUIRE(has.found == scene.size());
  CHECK(has.report.packs_refused == 0);
  CHECK(has.report.packs_read == had.report.packs_read);
  CHECK(has.report.read_bytes == had.report.read_bytes);
  CHECK(same_micromap(has.micromap, had.micromap));
  CHECK(same_micromap(has.micromap, made_pack(scene)));

  MicromapSupersededReport again;
  REQUIRE_MESSAGE(remove_superseded_micromaps(root, false, again, &error), error);
  CHECK(again.removed.empty());
  CHECK(again.bytes == 0);
  CHECK(again.kept == dry.kept);
}

// **What it leaves** (R432): a pack that does not read, and the superseded pack whose parts that
// one holds. A header can be sound over spoiled sections, and then the store's mark would take the
// only good copy: the load that finds the damage removes the spoiled pack, and the next reads the
// copy that stayed.
TEST_CASE("micromap cache: a superseded pack is left while the pack holding its parts is spoiled") {
  test::TempDir dir{"omm_superseded_left"};
  namespace fs = std::filesystem;
  const std::string& root = dir.path();
  const u64 generation = 0x4323;
  const std::string spoiled = store_made(root, generation, {1, 2, 3});
  const std::string good = store_made(root, generation, {1, 2});
  store_made(root, generation, {4, 5});
  const std::string copy = store_made(root, generation, {5});
  std::string bytes = read_all(spoiled);
  bytes[bytes.size() - 1] ^= 0x01;  // a state: its header still reads
  write_all(spoiled, bytes);
  const std::string junk = micromap_generation_dir(root, generation) + "/junk.omp";
  write_all(junk, "x");

  MicromapSupersededReport dry;
  MicromapSupersededReport report;
  std::string error;
  REQUIRE_MESSAGE(remove_superseded_micromaps(root, true, dry, &error), error);
  CHECK(fs::exists(fs::path(copy)));
  REQUIRE_MESSAGE(remove_superseded_micromaps(root, false, report, &error), error);
  // The dry run named the same packs, and left the same ones for the same reasons.
  CHECK(dry.kept == report.kept);
  CHECK(dry.bytes == report.bytes);
  REQUIRE(dry.removed.size() == report.removed.size());
  for (u32 i = 0; i < dry.removed.size(); ++i)
    CHECK(dry.removed[i].pack == report.removed[i].pack);
  REQUIRE(dry.left.size() == report.left.size());
  for (u32 i = 0; i < dry.left.size(); ++i) {
    CHECK(dry.left[i].pack == report.left[i].pack);
    CHECK(dry.left[i].why == report.left[i].why);
  }
  CHECK(report.kept == 1);
  CHECK(report.failed == 0);  // nothing the system refused
  REQUIRE(report.removed.size() == 1);
  CHECK(report.removed[0].pack == note_of(copy));
  CHECK_FALSE(fs::exists(fs::path(copy)));
  REQUIRE(report.left.size() == 3);
  CHECK(report.left[0].pack == "0000000000004323/junk.omp");
  CHECK(report.left[0].why.find("shorter than a pack's header") != std::string::npos);
  CHECK(report.left[1].pack == note_of(spoiled));
  CHECK(report.left[1].why.find("content hash") != std::string::npos);
  CHECK(report.left[2].pack == note_of(good));
  CHECK(report.left[2].why.find("superseded") != std::string::npos);
  for (const std::string& path : {spoiled, good, junk})
    CHECK(fs::exists(fs::path(path)));

  // The load that asks for the damage, at its store: the spoiled pack goes, and the copy is read.
  const std::string damaged[2] = {spoiled, junk};
  MicromapPruneReport pruned;
  prune_micromap_store(root, generation, damaged, 0, pruned);
  CHECK(pruned.packs == 2);
  MicromapStore store = open_made(root, generation);
  const Vector<u32> scene = {2, 1};
  const StoreLoad load = load_made(store, scene);
  REQUIRE(load.found == scene.size());
  CHECK(same_micromap(load.micromap, made_pack(scene)));
}

// **A pack another process has open** (R432). The engine's own reader shares deletion, so the file
// leaves the folder and the reader's handle reads on to its end; a holder that shares none (MSVC's
// `ifstream`, as F30's case has it) stops the removal on Windows, which is said and not retried,
// and the other superseded packs still go.
TEST_CASE("micromap cache: a superseded pack in use is read to its end, or left and said") {
  test::TempDir dir{"omm_superseded_held"};
  namespace fs = std::filesystem;
  const std::string& root = dir.path();
  const u64 generation = 0x4324;
  store_made(root, generation, {1, 2, 3});
  MicromapSupersededReport report;
  std::string error;
  {
    const std::string copy = store_made(root, generation, {1});
    const std::string bytes = read_all(copy);
    io::FileHandle reader;
    REQUIRE(reader.open(copy) == io::Status::Ok);
    REQUIRE_MESSAGE(remove_superseded_micromaps(root, false, report, &error), error);
    CHECK(report.removed.size() == 1);
    CHECK(report.failed == 0);
    std::string still(bytes.size(), '\0');
    u64 read = 0;
    CHECK(reader.read_at(0, still.data(), still.size(), read) == io::Status::Ok);
    CHECK(read == bytes.size());
    CHECK(still == bytes);
    reader.close();
    CHECK_FALSE(fs::exists(fs::path(copy)));
  }
  const std::string held = store_made(root, generation, {2});
  const std::string loose = store_made(root, generation, {3});
  const u64 loose_bytes = fs::file_size(fs::path(loose));
  {
    std::ifstream holder(held, std::ios::binary);
    REQUIRE(holder.is_open());
    REQUIRE_MESSAGE(remove_superseded_micromaps(root, false, report, &error), error);
#if defined(_WIN32)
    CHECK(report.failed == 1);
    REQUIRE(report.removed.size() == 1);
    CHECK(report.removed[0].pack == note_of(loose));
    CHECK(report.bytes == loose_bytes);
    REQUIRE(report.left.size() == 1);
    CHECK(report.left[0].pack == note_of(held));
    CHECK(report.left[0].why.find("not removed") != std::string::npos);
    CHECK(fs::exists(fs::path(held)));
#else
    CHECK(report.failed == 0);
    CHECK(report.removed.size() == 2);
    CHECK(report.bytes > loose_bytes);
#endif
    CHECK_FALSE(fs::exists(fs::path(loose)));
  }
  REQUIRE_MESSAGE(remove_superseded_micromaps(root, false, report, &error), error);
  CHECK(report.failed == 0);
  CHECK(report.left.empty());
  CHECK(report.kept == 1);
  CHECK_FALSE(fs::exists(fs::path(held)));
}

// **Nothing outside the root it was given** (R432): a generation's folder that is a link is left
// and said, a store's folder that is one is refused, a pack that is one neither goes nor stands for
// the copy under this root, and a root with no store is a report of zeros.
TEST_CASE("micromap cache: removing superseded packs follows no link out of its root") {
  test::TempDir dir{"omm_superseded_links"};
  namespace fs = std::filesystem;
  const u64 generation = 0x4325;
  const std::string elsewhere = dir.file("elsewhere");
  const std::string both = store_made(elsewhere, generation, {1, 2});
  const std::string copy = store_made(elsewhere, generation, {1});
  const std::string root = dir.file("ddc");
  MicromapSupersededReport report;
  std::string error;
  CHECK_FALSE(remove_superseded_micromaps(root, false, report, &error));
  CHECK(error.find("not a directory") != std::string::npos);
  fs::create_directories(fs::path(root));
  REQUIRE_MESSAGE(remove_superseded_micromaps(root, false, report, &error), error);
  CHECK(report.generations == 0);
  CHECK(report.kept == 0);

  std::error_code ec;
  fs::create_directory_symlink(fs::path(elsewhere + "/micromaps"), fs::path(root + "/micromaps"),
                               ec);
  if (ec) {
    MESSAGE("no link was made, so none was tested: " << ec.message());
    return;
  }
  CHECK_FALSE(remove_superseded_micromaps(root, false, report, &error));
  CHECK(error.find("link") != std::string::npos);
  CHECK(fs::exists(fs::path(copy)));
  fs::remove(fs::path(root + "/micromaps"));
  fs::create_directories(fs::path(root + "/micromaps"));
  fs::create_directory_symlink(fs::path(micromap_generation_dir(elsewhere, generation)),
                               fs::path(micromap_generation_dir(root, generation)), ec);
  REQUIRE_MESSAGE(!ec, ec.message());
  REQUIRE_MESSAGE(remove_superseded_micromaps(root, false, report, &error), error);
  CHECK(report.generations == 0);
  CHECK(report.removed.empty());
  REQUIRE(report.left.size() == 1);
  CHECK(report.left[0].pack == "0000000000004325");
  CHECK(fs::exists(fs::path(copy)));

  // Packs that are links, in a folder that is none: the store's mark says the pack here is
  // superseded by the first link's, and its bytes are the only ones under this root.
  const std::string mixed = dir.file("mixed");
  const std::string here = store_made(mixed, generation, {1});
  const std::string folder = micromap_generation_dir(mixed, generation);
  fs::create_symlink(fs::path(both), fs::path(folder + "/x_both.omp"), ec);
  REQUIRE_MESSAGE(!ec, ec.message());
  fs::create_symlink(fs::path(copy), fs::path(folder + "/y_copy.omp"), ec);
  REQUIRE_MESSAGE(!ec, ec.message());
  REQUIRE(open_made(mixed, generation).packs.size() == 3);
  REQUIRE_MESSAGE(remove_superseded_micromaps(mixed, false, report, &error), error);
  CHECK(report.generations == 1);
  CHECK(report.kept == 0);
  CHECK(report.failed == 0);
  CHECK(report.removed.empty());
  REQUIRE(report.left.size() == 3);
  CHECK(report.left[0].pack == "0000000000004325/x_both.omp");
  CHECK(report.left[1].pack == note_of(here));
  CHECK(report.left[2].pack == "0000000000004325/y_copy.omp");
  for (const MicromapPackNote& note : report.left)
    CHECK(note.why.find("link") != std::string::npos);
  CHECK(fs::exists(fs::path(here)));
  CHECK(fs::is_symlink(fs::path(folder + "/y_copy.omp")));
  CHECK(fs::exists(fs::path(both)));
  CHECK(fs::exists(fs::path(copy)));
}
