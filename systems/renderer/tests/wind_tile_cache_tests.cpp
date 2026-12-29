// A wind field's built tiles kept under the derived-data root and read back (wind_tile_cache.h,
// wind_places.h; docs/subsystems/wind_field.md, "A built tile kept and read back"; W216): a miss
// builds and writes, a hit reads and builds nothing, a file that is not its key's answer is built
// again, and nothing of it can fail a load. Everything is counted, never timed. No device. The
// builder's own key is wind_field's to hold (tile_builder_tests.cpp).
#include <core/hash/hash.h>
#include <core/log/log.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/wind_places.h>
#include <systems/renderer/wind_tile_cache.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <thread>

using namespace engine;
using namespace engine::renderer;

namespace {

// **The stand-in**: a tile that is a function of its desc alone (a pattern of the cell and the
// corner), whose builds are counted, which asks the desc's stop once a build as a solve would, and
// whose key is a hash of the same desc and of a version the cases move. `solved` 0 makes it a build
// that solved nothing, `gives_up` one that fails, `off_mm` one whose tile's corner is that far from
// the one its desc asked for.
struct Kept {
  std::atomic<u32> builds{0};
  std::atomic<u32> version{1};
  std::atomic<u64> solved{1000};
  std::atomic<bool> gives_up{false};
  std::atomic<i64> off_mm{0};
};
Kept& kept() {
  static Kept k;
  return k;
}
void kept_reset() {
  kept().builds.store(0);
  kept().version.store(1);
  kept().solved.store(1000);
  kept().gives_up.store(false);
  kept().off_mm.store(0);
}
bool kept_build(const gfx::WindFieldBuildDesc& d, gfx::WindFieldTile& out,
                gfx::WindFieldBuildReport* report, std::string* error) {
  Kept& k = kept();
  k.builds.fetch_add(1u);
  out = gfx::WindFieldTile{};
  if (k.gives_up.load() || (d.stop != nullptr && d.stop(d.stop_context))) {
    if (error != nullptr) *error = "the stand-in gave up";
    return false;
  }
  out.corner_x_mm = d.corner_x_mm + k.off_mm.load();
  out.corner_z_mm = d.corner_z_mm;
  out.nx = d.nx;
  out.nz = d.nz;
  out.cell_m = static_cast<f32>(d.cell_m);
  out.ground_y = static_cast<f32>(d.ground_y);
  for (const f64 layer : d.layers_m)
    out.layers_m.push_back(static_cast<f32>(layer));
  if (out.layers_m.empty()) out.layers_m.push_back(2.0f);
  const u32 ground = d.nx * d.nz;
  const u32 seed = static_cast<u32>(d.corner_x_mm / 1000 * 3 + d.corner_z_mm / 1000 * 5);
  out.cells.resize(ground * out.layers_m.size() * gfx::k_wind_place_sectors, gfx::WindCell{});
  for (u32 c = 0; c < out.cells.size(); ++c) {
    const u32 at = c + seed;
    out.cells[c].along = static_cast<i8>(static_cast<i32>(at * 7u % 200u) - 100);
    out.cells[c].across = static_cast<i8>(static_cast<i32>(at * 5u % 33u) - 16);
    out.cells[c].up = static_cast<i8>(static_cast<i32>(at * 3u % 9u) - 4);
    out.cells[c].turbulence = static_cast<u8>(at * 11u % 256u);
  }
  out.blend_m.resize(ground, u8{0});
  for (u32 c = 0; c < ground; ++c)
    out.blend_m[c] = static_cast<u8>((c + seed) % 251u);
  if (report != nullptr) {
    *report = gfx::WindFieldBuildReport{};
    report->cells_solved = k.solved.load();
    report->clamped = 3;
    report->capped = 1;
  }
  return true;
}
gfx::WindFieldTileKey kept_key(const gfx::WindFieldBuildDesc& d) {
  const u32 version = kept().version.load();
  u64 h = hash_combine(k_hash_seed, version);
  for (const u64 v : {static_cast<u64>(d.corner_x_mm), static_cast<u64>(d.corner_z_mm), u64{d.nx},
                      u64{d.nz}, u64{d.boxes.size()}})
    h = hash_combine(h, v);
  return gfx::WindFieldTileKey{h, version};
}
// The same build with no key: a builder that never said what its tiles are kept under.
const bool k_kept_registered =
    gfx::add_wind_field_builder(gfx::WindFieldBuilder{"kept", &kept_build, nullptr, &kept_key});
const bool k_keyless_registered =
    gfx::add_wind_field_builder(gfx::WindFieldBuilder{"keyless", &kept_build, nullptr, nullptr});

// One box 16 by 16 by 8 m at the origin.
SceneData one_box() {
  SceneData data;
  PropCollider box;
  box.shape = PropShape::box;
  box.half_extents = Vec3{8.0f, 4.0f, 8.0f};
  box.center = Vec3{0.0f, 4.0f, 0.0f};
  data.colliders.push_back(box);
  data.instances.push_back(gfx::InstanceDesc{});
  data.instance_colliders.push_back(u16{1});
  return data;
}
// One tile round the box: two or three cells a side of 8 m, no margin.
WindFieldOptIn one_tile(const char* builder) {
  WindFieldOptIn opt_in;
  opt_in.builder = builder;
  opt_in.cell_m = 8.0;
  opt_in.margin_m = 0.0;
  return opt_in;
}
// Four tiles of 512 m round the origin's quarter.
WindFieldOptIn four_tiles(const char* builder) {
  WindFieldOptIn opt_in;
  opt_in.builder = builder;
  opt_in.cell_m = 8.0;
  opt_in.area_m = {0.0, 0.0, 1024.0, 1024.0};
  return opt_in;
}

// Every value of two tiles, to the bit.
bool same_bytes(const gfx::WindFieldTile& a, const gfx::WindFieldTile& b) {
  if (a.corner_x_mm != b.corner_x_mm || a.corner_z_mm != b.corner_z_mm || a.nx != b.nx ||
      a.nz != b.nz || a.cell_m != b.cell_m || a.ground_y != b.ground_y ||
      a.layers_m.size() != b.layers_m.size() || a.cells.size() != b.cells.size() ||
      a.blend_m.size() != b.blend_m.size() || a.layers_m.empty() || a.cells.empty() ||
      a.blend_m.empty())
    return false;
  return std::memcmp(a.layers_m.data(), b.layers_m.data(),
                     usize{a.layers_m.size()} * sizeof(f32)) == 0 &&
         std::memcmp(a.cells.data(), b.cells.data(),
                     usize{a.cells.size()} * sizeof(gfx::WindCell)) == 0 &&
         std::memcmp(a.blend_m.data(), b.blend_m.data(), usize{a.blend_m.size()}) == 0;
}

// What one start of a field did, its tiles by plan index once every one is there.
struct Ran {
  bool started = false;
  bool failed = false;
  u32 finished = 0;
  u32 read = 0;
  u32 refused = 0;
  u32 written = 0;
  u32 unwritten = 0;
  u32 warnings = 0;
  u64 stop_asks = 0;
  gfx::WindFieldBuildReport report;
  Vector<gfx::WindFieldTile> tiles;
};
Ran run_field(const SceneData& data, const WindFieldOptIn& opt_in, const std::string& root,
              u32 workers = 1) {
  Ran out;
  WindPlaces places;
  WindPlacesConfig config;
  config.workers = workers;
  config.ddc_root = root;
  std::string error;
  out.started = places.start(data, opt_in, &error, config);
  if (!out.started) return out;
  // A field that failed says so in a frame, so each look is one.
  while (places.tiles_built() < places.tiles() && !places.failed()) {
    (void)places.frame(0.0, 0.0);
    std::this_thread::yield();
  }
  (void)places.frame(1.0, 0.0);
  out.failed = places.failed();
  out.finished = places.tiles_built();
  out.read = places.tiles_read();
  out.refused = places.tiles_refused();
  out.written = places.tiles_written();
  out.unwritten = places.tiles_unwritten();
  out.warnings = places.warnings();
  out.stop_asks = places.stop_asks();
  out.report = places.report();
  out.tiles.resize(places.tiles());
  for (u32 v = 0; v < places.resident(); ++v)
    out.tiles[places.visible_tile(v)] = places.view().tiles[v];
  return out;
}

// The names in the root's wind folder, none where there is no folder.
Vector<std::string> kept_files(const std::string& root) {
  Vector<io::DirEntry> entries;
  Vector<std::string> names;
  if (io::list_directory(wind_tile_dir(root), entries) != io::Status::Ok) return names;
  for (const io::DirEntry& entry : entries)
    names.push_back(entry.name);
  return names;
}

// A small tile made by hand and the desc it answers: 3 by 2 cells of 4 m, two slices.
constexpr f64 k_hand_layers[2] = {2.0, 6.0};
gfx::WindFieldBuildDesc hand_desc() {
  gfx::WindFieldBuildDesc d;
  d.corner_x_mm = -256000;
  d.corner_z_mm = 512000;
  d.nx = 3;
  d.nz = 2;
  d.cell_m = 4.0;
  d.ground_y = 1.5;
  d.layers_m = std::span<const f64>(k_hand_layers, 2);
  return d;
}
constexpr gfx::WindFieldTileKey k_hand_key{0x0123456789abcdefull, 7};
constexpr u32 k_hand_sections = 5;
gfx::WindFieldTile hand_tile() {
  gfx::WindFieldTile tile;
  (void)kept_build(hand_desc(), tile, nullptr, nullptr);
  return tile;
}
std::string hand_file() {
  std::string bytes;
  encode_wind_tile(hand_tile(), WindTileAccount{3, 1}, k_hand_key, bytes);
  return bytes;
}

void set_number(std::string& bytes, usize at, u64 v, u32 count) {
  for (u32 i = 0; i < count; ++i)
    bytes[at + i] = static_cast<char>((v >> (8 * i)) & 0xffu);
}
u64 number_at(const std::string& bytes, usize at, u32 count) {
  u64 v = 0;
  for (u32 i = 0; i < count; ++i)
    v |= u64{static_cast<u8>(bytes[at + i])} << (8 * i);
  return v;
}
// A changed file made whole again, its length and its content hash true: what a wrong writer would
// leave, so that what refuses it is the check under test and not the hash.
void seal(std::string& bytes) {
  set_number(bytes, 16, bytes.size(), 8);
  set_number(bytes, 24, wind_tile_content_hash(bytes), 8);
}
// Where section `s` of the table has its record.
constexpr usize record_at(u32 s) {
  return usize{k_wind_tile_header_bytes} + usize{s} * k_wind_tile_section_bytes;
}
// The hand file with `n` records more in its table, each of a kind this reader has never heard of
// and of no elements, every section moved on by the records' bytes, and sealed.
std::string with_unknown(u32 n) {
  const std::string whole = hand_file();
  const usize table_end = record_at(k_hand_sections);
  const usize moved = usize{n} * k_wind_tile_section_bytes;
  std::string more = whole.substr(0, table_end);
  for (u32 s = 0; s < k_hand_sections; ++s)
    set_number(more, record_at(s) + 8, number_at(whole, record_at(s) + 8, 8) + moved, 8);
  more.append(moved, '\0');
  for (u32 s = k_hand_sections; s < k_hand_sections + n; ++s) {
    set_number(more, record_at(s), 900u + s, 4);                  // the kind
    set_number(more, record_at(s) + 4, 1, 4);                     // its element
    set_number(more, record_at(s) + 8, whole.size() + moved, 8);  // at the file's end
  }
  more += whole.substr(table_end);
  set_number(more, 36, k_hand_sections + n, 4);
  seal(more);
  return more;
}

// The process's log while it stands: a runner's lines are in it before its tile is counted built.
struct CaptureLog {
  log::RingSink sink{256};
  CaptureLog() { log::add_sink(&sink); }
  ~CaptureLog() { log::remove_sink(&sink); }
};
// How many records of one message there were, and the last one's level and text field of a name.
struct Said {
  u32 times = 0;
  log::Level level = log::Level::Off;
  std::string text;
};
Said said(const CaptureLog& capture, std::string_view message, std::string_view key) {
  Said out;
  capture.sink.for_each(0, [&](const log::RingSink::Entry& entry) {
    if (entry.message != message) return;
    ++out.times;
    out.level = entry.level;
    for (const log::Field& field : entry.fields)
      if (field.key == key && field.kind == log::Field::Kind::String) out.text = field.string();
  });
  return out;
}
// How many warnings or worse the renderer said, whatever their words.
u32 warned(const CaptureLog& capture) {
  u32 n = 0;
  capture.sink.for_each(0, [&n](const log::RingSink::Entry& entry) {
    if (entry.level >= log::Level::Warn && std::string_view(entry.category->name()) == "renderer")
      ++n;
  });
  return n;
}
constexpr std::string_view k_unkept_line =
    "a built wind tile could not be kept, the next load builds it";
constexpr std::string_view k_refused_line = "a kept wind tile is not its key's, and is built again";

}  // namespace

TEST_CASE("wind tiles kept: the stand-ins this file reads are in the registry") {
  CHECK(k_kept_registered);
  CHECK(k_keyless_registered);
}

// **The second load builds nothing** (W216's point): four tiles are missed, built and kept; the
// next field over the same root reads all four, its builder never called and no solve asking a
// stop, and what it hands the frame is the built tiles' bytes, with what their builds clamped and
// capped still said.
TEST_CASE("wind tiles kept: a miss builds and writes, the next load reads and builds none") {
  REQUIRE(k_kept_registered);
  kept_reset();
  const test::TempDir tmp("engine_renderer_wind_tiles");
  const std::string root = tmp.file("ddc");
  const SceneData data = one_box();
  const Ran first = run_field(data, four_tiles("kept"), root, 2);
  REQUIRE(first.started);
  REQUIRE_FALSE(first.failed);
  REQUIRE(first.finished == 4u);
  CHECK(kept().builds.load() == 4u);
  CHECK(first.read == 0u);
  CHECK(first.refused == 0u);
  CHECK(first.written == 4u);
  CHECK(first.unwritten == 0u);
  CHECK(first.stop_asks == 4u);
  CHECK(first.report.cells_solved == 4000u);
  CHECK(kept_files(root).size() == 4u);

  const Ran second = run_field(data, four_tiles("kept"), root, 2);
  REQUIRE(second.started);
  REQUIRE(second.finished == 4u);
  CHECK(kept().builds.load() == 4u);  // not one more
  CHECK(second.read == 4u);
  CHECK(second.written == 0u);
  CHECK(second.stop_asks == 0u);
  CHECK(second.report.cells_solved == 0u);
  CHECK(second.report.clamped == first.report.clamped);
  CHECK(second.report.capped == first.report.capped);
  CHECK(second.report.capped == 4u);
  for (u32 t = 0; t < 4; ++t) {
    INFO("tile ", t);
    CHECK(same_bytes(first.tiles[t], second.tiles[t]));
  }
  // Another version of the builder is another key: built, and kept beside the old one.
  kept().version.store(2);
  const Ran moved = run_field(data, four_tiles("kept"), root);
  CHECK(moved.read == 0u);
  CHECK(moved.refused == 0u);
  CHECK(moved.written == 4u);
  CHECK(kept().builds.load() == 8u);
  CHECK(kept_files(root).size() == 8u);
}

#if ENGINE_WIND_PLACES_TESTS_FIELD
// The same through the capability's own builder and its own key: a real tile, solved once and read
// once, is the bytes a field that keeps nothing builds.
TEST_CASE("wind tiles kept: the wind field's own tile is the same bytes built, kept and read") {
  const gfx::WindFieldBuilder* field = gfx::find_wind_field_builder("field");
  REQUIRE(field != nullptr);
  REQUIRE(field->tile_key != nullptr);
  const test::TempDir tmp("engine_renderer_wind_tiles");
  const std::string root = tmp.file("ddc");
  const SceneData data = one_box();
  const Ran plain = run_field(data, one_tile("field"), std::string());
  const Ran built = run_field(data, one_tile("field"), root);
  const Ran read = run_field(data, one_tile("field"), root);
  REQUIRE(plain.finished == 1u);
  REQUIRE(built.finished == 1u);
  REQUIRE(read.finished == 1u);
  CHECK(plain.report.cells_solved > 0u);
  CHECK(built.report.cells_solved == plain.report.cells_solved);
  CHECK(built.written == 1u);
  CHECK(built.stop_asks > 0u);
  CHECK(read.read == 1u);
  CHECK(read.report.cells_solved == 0u);
  CHECK(read.stop_asks == 0u);  // no sweep was made
  CHECK(same_bytes(plain.tiles[0], built.tiles[0]));
  CHECK(same_bytes(plain.tiles[0], read.tiles[0]));
}
#endif

// **The file's bytes, pinned**: the same from every toolchain, since a root is shared between them.
// The length is the layout's by hand: 40 of header, five records of 24, then 32 of place, 8 of
// slices, 3 x 2 x 2 x 16 cells of 4, 6 heights and 2 of padding, 16 of account. The hash was
// taken on MSVC 14.51 (msvc-debug) and reproduced by GCC 13 (linux-gcc-release) and Clang 18
// (linux-clang-debug), 2026-12-28; a change of it without a change of `k_wind_tile_layout` is a
// change of the format.
TEST_CASE("wind tiles kept: a file's bytes are the format's, on every toolchain") {
  const std::string bytes = hand_file();
  CHECK(bytes.size() == 40u + 5u * 24u + 32u + 8u + 768u + 8u + 16u);
  CHECK(number_at(bytes, 0, 4) == u64{k_wind_tile_magic});
  CHECK(bytes.substr(0, 4) == "WNTF");
  CHECK(number_at(bytes, 4, 4) == 1u);
  CHECK(number_at(bytes, 8, 8) == k_hand_key.key);
  CHECK(number_at(bytes, 16, 8) == bytes.size());
  CHECK(number_at(bytes, 24, 8) == wind_tile_content_hash(bytes));
  CHECK(number_at(bytes, 32, 4) == 7u);
  CHECK(number_at(bytes, 36, 4) == k_hand_sections);
  CHECK(hand_file() == bytes);
  // The first value, W216's: layout 1 as MSVC 14.51 wrote it (msvc-debug, 2026-12-28).
  constexpr u64 k_file_pin = 0xfd3486a54c6d39c4ull;
  const u64 hash = hash_bytes(bytes.data(), bytes.size());
  CHECK_MESSAGE(hash == k_file_pin, "the file's hash is ", hash);
  CHECK(wind_tile_path("ddc", k_hand_key.key) == "ddc/wind/0123456789abcdef.wind");
  CHECK(wind_tile_path("D:/repo/ddc", 0) == "D:/repo/ddc/wind/0000000000000000.wind");
}

// **A file is evidence, not truth**: whatever is wrong with one is said, and none is asserted on.
// Each spoiled file that could have been a writer's own is sealed again, so the check named is the
// one that refused it.
TEST_CASE("wind tiles kept: a file that is not its key's answer is refused with its reason") {
  const std::string whole = hand_file();
  const gfx::WindFieldTile tile = hand_tile();
  const auto why_of = [](const std::string& bytes, const gfx::WindFieldBuildDesc& desc) {
    gfx::WindFieldTile out;
    WindTileAccount account;
    std::string why;
    if (decode_wind_tile(bytes, k_hand_key, desc, out, account, why)) return std::string("read");
    CHECK(out.cells.empty());
    CHECK_FALSE(why.empty());
    return why;
  };
  const gfx::WindFieldBuildDesc desc = hand_desc();
  {
    gfx::WindFieldTile out;
    WindTileAccount account;
    std::string why;
    REQUIRE(decode_wind_tile(whole, k_hand_key, desc, out, account, why));
    CHECK(same_bytes(out, tile));
    CHECK(account.clamped == 3u);
    CHECK(account.capped == 1u);
  }
  // Cut at every length: never read, whatever the length.
  u32 taken = 0;
  for (usize n = 0; n < whole.size(); ++n)
    taken += why_of(whole.substr(0, n), desc) == "read" ? 1u : 0u;
  CHECK(taken == 0u);
  CHECK(why_of(std::string(), desc) == "it is shorter than its header");
  CHECK(why_of(whole.substr(0, whole.size() - 1), desc) == "it is not the length it says");
  CHECK(why_of(whole + '\0', desc) == "it is not the length it says");
  // Any one byte turned over.
  for (usize n = 0; n < whole.size(); ++n) {
    std::string bad = whole;
    bad[n] = static_cast<char>(bad[n] ^ 0x10);
    taken += why_of(bad, desc) == "read" ? 1u : 0u;
  }
  CHECK(taken == 0u);
  const auto spoiled = [&whole](usize at, u64 v, u32 count) {
    std::string bad = whole;
    set_number(bad, at, v, count);
    seal(bad);
    return bad;
  };
  CHECK(why_of(spoiled(0, 0x12345678u, 4), desc) == "it is not a wind tile's file");
  CHECK(why_of(spoiled(4, k_wind_tile_layout + 1u, 4), desc) == "its layout is another version");
  CHECK(why_of(spoiled(8, k_hand_key.key + 1u, 8), desc) == "it was built for another key");
  CHECK(why_of(spoiled(32, k_hand_key.version + 1u, 4), desc) == "its builder is another version");
  // A table that does not fit, and counts no file could hold: refused before anything is made of
  // their size.
  CHECK(why_of(spoiled(36, 0xffffffffu, 4), desc) == "its section table does not fit it");
  CHECK(why_of(spoiled(36, k_wind_tile_max_sections, 4), desc) ==
        "its section table does not fit it");
  CHECK(why_of(spoiled(36, k_hand_sections - 1u, 4), desc) == "a section is missing");
  CHECK(why_of(spoiled(record_at(2) + 16, ~u64{0}, 8), desc) == "a section runs past its end");
  CHECK(why_of(spoiled(record_at(2) + 8, ~u64{0} - 3u, 8), desc) == "a section runs past its end");
  CHECK(why_of(spoiled(record_at(2) + 4, 8, 4), desc) == "a section's element is another size");
  CHECK(why_of(spoiled(record_at(2), 3, 4), desc) == "read");  // the cells' own kind again
  CHECK(why_of(spoiled(record_at(3), 2, 4), desc) == "it has one section twice");
  CHECK(why_of(spoiled(record_at(0) + 16, 0, 8), desc) ==
        "a section of one element has another count");
  CHECK(why_of(spoiled(record_at(2) + 16, 16, 8), desc) == "it is a tile of another size");
  // The right key over another tile: what two descs of one hash would be.
  gfx::WindFieldBuildDesc other = desc;
  other.nx = 2;
  other.nz = 3;
  CHECK(why_of(whole, other) == "it is a tile of another place");
  other = desc;
  other.nx = 4;
  CHECK(why_of(whole, other) == "it is a tile of another size");
  other = desc;
  other.corner_x_mm += 1;
  CHECK(why_of(whole, other) == "it is a tile of another place");
  other = desc;
  other.ground_y = 2.5;
  CHECK(why_of(whole, other) == "it is a tile of another place");
  constexpr f64 k_other_layers[2] = {2.0, 8.0};
  other = desc;
  other.layers_m = std::span<const f64>(k_other_layers, 2);
  CHECK(why_of(whole, other) == "it is a tile of another place");
}

// **Append-only**: a file with a kind this reader has never heard of, as a later build would write,
// reads as the same tile.
TEST_CASE("wind tiles kept: a section of a kind it does not know is passed over") {
  const std::string whole = hand_file();
  const usize table_end = record_at(k_hand_sections);
  // One record more moves every section on by its 24 bytes, which keeps them on eight.
  std::string more = whole.substr(0, table_end);
  for (u32 s = 0; s < k_hand_sections; ++s)
    set_number(more, record_at(s) + 8,
               number_at(whole, record_at(s) + 8, 8) + k_wind_tile_section_bytes, 8);
  more.append(k_wind_tile_section_bytes, '\0');
  set_number(more, table_end, 900, 4);    // the kind
  set_number(more, table_end + 4, 1, 4);  // its element
  set_number(more, table_end + 8, whole.size() + k_wind_tile_section_bytes, 8);
  set_number(more, table_end + 16, 5, 8);
  more += whole.substr(table_end);
  more += "later";
  set_number(more, 36, k_hand_sections + 1u, 4);
  seal(more);
  gfx::WindFieldTile out;
  WindTileAccount account;
  std::string why;
  CHECK_MESSAGE(decode_wind_tile(more, k_hand_key, hand_desc(), out, account, why), why);
  CHECK(same_bytes(out, hand_tile()));
  CHECK(account.clamped == 3u);
}

// **A bad file costs a build and nothing else**: each is counted refused, its tile built, and the
// file replaced by a whole one that the next load reads.
TEST_CASE("wind tiles kept: a bad file is built again and replaced") {
  REQUIRE(k_kept_registered);
  kept_reset();
  const test::TempDir tmp("engine_renderer_wind_tiles");
  const std::string root = tmp.file("ddc");
  const SceneData data = one_box();
  const Ran first = run_field(data, one_tile("kept"), root);
  REQUIRE(first.written == 1u);
  const Vector<std::string> names = kept_files(root);
  REQUIRE(names.size() == 1u);
  const std::string path = io::join_path(wind_tile_dir(root), names[0]);
  std::string whole;
  REQUIRE(io::read_file(path, whole) == io::Status::Ok);
  struct Bad {
    const char* what;
    std::string bytes;
  };
  Vector<Bad> bad;
  bad.push_back(Bad{"empty", std::string()});
  bad.push_back(Bad{"cut in its header", whole.substr(0, 20)});
  bad.push_back(Bad{"cut in half", whole.substr(0, whole.size() / 2)});
  bad.push_back(Bad{"a byte too many", whole + 'x'});
  bad.push_back(Bad{"another tile's, whole", hand_file()});
  std::string turned = whole;
  turned[turned.size() / 2] = static_cast<char>(turned[turned.size() / 2] ^ 1);
  bad.push_back(Bad{"a cell turned over", turned});
  std::string older = whole;
  set_number(older, 32, 0, 4);
  seal(older);
  bad.push_back(Bad{"another version's, whole", older});
  u32 builds = kept().builds.load();
  for (const Bad& b : bad) {
    INFO(b.what);
    REQUIRE(io::write_file(path, b.bytes) == io::Status::Ok);
    const Ran again = run_field(data, one_tile("kept"), root);
    CHECK_FALSE(again.failed);
    CHECK(again.warnings == 0u);
    CHECK(again.refused == 1u);
    CHECK(again.read == 0u);
    CHECK(again.written == 1u);
    CHECK(kept().builds.load() == builds + 1u);
    builds = kept().builds.load();
    REQUIRE(again.tiles.size() == 1u);
    CHECK(same_bytes(again.tiles[0], first.tiles[0]));
    std::string now;
    REQUIRE(io::read_file(path, now) == io::Status::Ok);
    CHECK(now == whole);
    CHECK(kept_files(root).size() == 1u);
  }
  const Ran last = run_field(data, one_tile("kept"), root);
  CHECK(last.read == 1u);
  CHECK(kept().builds.load() == builds);
}

// **What is not kept**: a field with no root, a builder that names no key, a tile whose build
// solved nothing (a fill, as cheap as its read) and a build that gave up.
TEST_CASE("wind tiles kept: no root, no key, nothing solved or a build given up keeps no file") {
  REQUIRE(k_kept_registered);
  REQUIRE(k_keyless_registered);
  kept_reset();
  const test::TempDir tmp("engine_renderer_wind_tiles");
  const std::string root = tmp.file("ddc");
  const SceneData data = one_box();
  const Ran rootless = run_field(data, one_tile("kept"), std::string());
  CHECK(rootless.finished == 1u);
  CHECK(rootless.written + rootless.unwritten + rootless.read == 0u);
  const Ran keyless = run_field(data, one_tile("keyless"), root);
  CHECK(keyless.finished == 1u);
  CHECK(keyless.written + keyless.unwritten + keyless.read == 0u);
  kept().solved.store(0);
  const Ran open = run_field(data, one_tile("kept"), root);
  CHECK(open.finished == 1u);
  CHECK(open.written + open.unwritten + open.read == 0u);
  kept().solved.store(1000);
  kept().gives_up.store(true);
  const Ran gave_up = run_field(data, one_tile("kept"), root);
  CHECK(gave_up.failed);
  CHECK(gave_up.finished == 0u);
  CHECK(gave_up.written + gave_up.unwritten + gave_up.read == 0u);
  CHECK(kept_files(root).empty());
  kept_reset();
}

// **A root that takes no file fails no load**: with a plain file where the root's folder would be,
// every tile is built and handed over as it is with no root, and the write that failed is counted.
TEST_CASE("wind tiles kept: a root that cannot be written costs the load nothing") {
  REQUIRE(k_kept_registered);
  kept_reset();
  const test::TempDir tmp("engine_renderer_wind_tiles");
  const std::string blocked = tmp.file("plain");
  REQUIRE(io::write_file(blocked, "a file, not a folder") == io::Status::Ok);
  const SceneData data = one_box();
  const Ran plain = run_field(data, one_tile("kept"), std::string());
  const Ran ran = run_field(data, one_tile("kept"), io::join_path(blocked, "ddc"));
  CHECK(ran.started);
  CHECK_FALSE(ran.failed);
  CHECK(ran.warnings == 0u);
  CHECK(ran.finished == 1u);
  CHECK(ran.written == 0u);
  CHECK(ran.unwritten == 1u);
  REQUIRE(ran.tiles.size() == 1u);
  CHECK(same_bytes(ran.tiles[0], plain.tiles[0]));
}

// **A tile given back comes back by a read** (W277's bound): one tile kept in the view, the eye at
// the first tile, then the last, then the first again: two builds and one read, the same bytes.
TEST_CASE("wind tiles kept: a tile given back past the bound is read when the eye returns") {
  REQUIRE(k_kept_registered);
  kept_reset();
  const test::TempDir tmp("engine_renderer_wind_tiles");
  const SceneData data = one_box();
  WindPlaces places;
  WindPlacesConfig config;
  config.keep = 1;
  config.await_eye = true;
  config.ddc_root = tmp.file("ddc");
  std::string error;
  REQUIRE(places.start(data, four_tiles("kept"), &error, config));
  REQUIRE(places.tiles() == 4u);
  const WorldPos at0{256.0, 0.0, 256.0}, at3{768.0, 0.0, 768.0};
  const auto wait_for = [&places](u32 n) {
    while (places.tiles_built() < n && !places.failed())
      std::this_thread::yield();
  };
  (void)places.frame(0.0, 0.0, &at0);
  wait_for(1);
  REQUIRE(places.frame(1.0, 0.0, &at0));
  REQUIRE(places.visible_tile(0) == 0u);
  const gfx::WindFieldTile first = places.view().tiles[0];
  (void)places.frame(2.0, 0.0, &at3);
  wait_for(2);
  REQUIRE(places.frame(3.0, 0.0, &at3));
  REQUIRE(places.evictions() == 1u);
  (void)places.frame(4.0, 0.0, &at0);
  wait_for(3);
  REQUIRE(places.frame(5.0, 0.0, &at0));
  REQUIRE(places.resident() == 1u);
  REQUIRE(places.visible_tile(0) == 0u);
  CHECK(places.tiles_read() == 1u);
  CHECK(places.tiles_written() == 2u);
  CHECK(kept().builds.load() == 2u);
  CHECK(same_bytes(places.view().tiles[0], first));
}

// **Two writers of one key leave one whole file, and a reader beside them never sees half of one**,
// as three processes on one root do: each write is a temporary of its own and a rename. The reader
// finds no file, the whole tile, or a file the system will not open that moment; a file read and
// refused for its bytes is a torn write. What another program does to the folder is not judged: a
// scanner holding a temporary may cost a first write or leave that temporary beside the entry
// (`io::publish_file`), so the writes kept are said and only one is asked for, and a temporary's
// name is passed over.
TEST_CASE("wind tiles kept: two writers of one key leave one whole file") {
  const test::TempDir tmp("engine_renderer_wind_tiles");
  const std::string root = tmp.file("ddc");
  const gfx::WindFieldTile tile = hand_tile();
  constexpr u32 k_writes = 16;
  std::atomic<u32> ready{0};
  std::atomic<u32> writing{2};
  std::atomic<u32> kept_ok{0};
  const auto together = [&ready] {
    ready.fetch_add(1u);
    while (ready.load() < 3u)
      std::this_thread::yield();
  };
  const auto writer = [&] {
    together();
    for (u32 n = 0; n < k_writes; ++n)
      if (write_wind_tile(root, k_hand_key, tile, WindTileAccount{3, 1}) == io::Status::Ok)
        kept_ok.fetch_add(1u);
    writing.fetch_sub(1u);
  };
  // The reader's own, looked at once it is joined.
  u32 hits = 0, absent = 0, unopened = 0, torn = 0, other_tile = 0;
  std::string torn_why;
  std::thread reader([&] {
    together();
    while (writing.load() > 0u) {
      gfx::WindFieldTile seen;
      WindTileAccount seen_account;
      std::string seen_why;
      switch (read_wind_tile(root, k_hand_key, hand_desc(), seen, seen_account, seen_why)) {
        case WindTileRead::hit:
          ++hits;
          if (!same_bytes(seen, tile)) ++other_tile;
          break;
        case WindTileRead::absent: ++absent; break;
        case WindTileRead::refused:
          if (seen_why.starts_with("it cannot be read")) {
            ++unopened;
          } else {
            ++torn;
            torn_why = seen_why;
          }
          break;
      }
    }
  });
  std::thread second(writer);
  writer();
  second.join();
  reader.join();
  MESSAGE("of ", 2u * k_writes, " writes ", kept_ok.load(), " kept; the reader beside them: ", hits,
          " whole, ", absent, " absent, ", unopened, " not opened");
  CHECK_MESSAGE(torn == 0u, "a file was read and refused: ", torn_why);
  CHECK(other_tile == 0u);
  CHECK(kept_ok.load() > 0u);
  u32 entries = 0;
  for (const std::string& name : kept_files(root)) {
    INFO(name);
    if (name.ends_with(".tmp")) continue;
    CHECK(name == "0123456789abcdef.wind");
    ++entries;
  }
  CHECK(entries == 1u);
  gfx::WindFieldTile out;
  WindTileAccount account;
  std::string why;
  CHECK(read_wind_tile(root, k_hand_key, hand_desc(), out, account, why) == WindTileRead::hit);
  CHECK(same_bytes(out, tile));
  CHECK(read_wind_tile(root, gfx::WindFieldTileKey{1, 7}, hand_desc(), out, account, why) ==
        WindTileRead::absent);
}

// A killed writer's temporary is swept by the next field that keeps its tiles, by its age alone: a
// fresh one may be another process's write under way.
TEST_CASE("wind tiles kept: a stale temporary is swept and a fresh one left") {
  REQUIRE(k_kept_registered);
  kept_reset();
  const test::TempDir tmp("engine_renderer_wind_tiles");
  const std::string root = tmp.file("ddc");
  REQUIRE(io::make_directories(wind_tile_dir(root)) == io::Status::Ok);
  const std::string stale = io::join_path(wind_tile_dir(root), "00000000000000aa.wind.12.3.tmp");
  const std::string fresh = io::join_path(wind_tile_dir(root), "00000000000000bb.wind.12.4.tmp");
  REQUIRE(io::write_file(stale, "half") == io::Status::Ok);
  REQUIRE(io::write_file(fresh, "half") == io::Status::Ok);
  namespace fs = std::filesystem;
  std::error_code error;
  fs::last_write_time(fs::path(stale), fs::file_time_type::clock::now() - std::chrono::hours(1),
                      error);
  REQUIRE_FALSE(error);
  const Ran ran = run_field(one_box(), one_tile("kept"), root);
  CHECK(ran.written == 1u);
  CHECK_FALSE(io::exists(stale));
  CHECK(io::exists(fresh));
}

// **A write never goes into the entry** (W456): a second name of the first entry's file (a hard
// link) still holds the first bytes once the entry holds the second's, so the entry's name was
// given to another file. A write into the entry would have changed both, and a reader beside it
// could have seen half of one. (An entry removed first and written again would pass here: that the
// new file comes by a rename is `io::publish_file`'s doing and is not seen by this case.) The
// scratch directory's file system has to make hard links, as NTFS, ext4, overlayfs and tmpfs do.
// Where one does not, the case fails and says so: passed over, it would be green with nothing held.
TEST_CASE("wind tiles kept: a second write is another file at the entry's name and never into it") {
  const test::TempDir tmp("engine_renderer_wind_tiles");
  const std::string root = tmp.file("ddc");
  const std::string path = wind_tile_path(root, k_hand_key.key);
  const std::string link = tmp.file("the first entry");
  REQUIRE(write_wind_tile(root, k_hand_key, hand_tile(), WindTileAccount{3, 1}) == io::Status::Ok);
  std::error_code error;
  std::filesystem::create_hard_link(std::filesystem::path(path), std::filesystem::path(link),
                                    error);
  REQUIRE_MESSAGE(!error, "no hard link in the scratch directory: ", error.message());
  REQUIRE(write_wind_tile(root, k_hand_key, hand_tile(), WindTileAccount{4, 2}) == io::Status::Ok);
  std::string second;
  encode_wind_tile(hand_tile(), WindTileAccount{4, 2}, k_hand_key, second);
  REQUIRE(second != hand_file());
  std::string at_entry, at_link;
  REQUIRE(io::read_file(path, at_entry) == io::Status::Ok);
  REQUIRE(io::read_file(link, at_link) == io::Status::Ok);
  CHECK(at_entry == second);
  CHECK(at_link == hand_file());
  CHECK(kept_files(root).size() == 1u);
}

// **A rename that is refused is one warning and a count, never a failed load** (W456). A directory
// with a file in it stands at one tile's name, so the temporary is written beside it and the rename
// of a file onto a directory is what fails. Both systems refuse that by the call's own rule: POSIX
// `rename` answers EISDIR, and Windows' `MoveFileExW`, asked to replace, refuses a directory as
// access denied, which `io::publish_file` takes for a held file and tries to its bound (160 ms of
// waits a refusal) before it fails. The status therefore differs, and is held to the one a publish
// onto the same name gets here. The names are taken from a root that keeps all four tiles, since a
// key does not depend on its root.
TEST_CASE("wind tiles kept: a refused rename is one warning and a count and never a failed load") {
  REQUIRE(k_kept_registered);
  kept_reset();
  const test::TempDir tmp("engine_renderer_wind_tiles");
  const SceneData data = one_box();
  const std::string clear_root = tmp.file("clear");
  const Ran plain = run_field(data, four_tiles("kept"), clear_root);
  REQUIRE(plain.written == 4u);
  const Vector<std::string> names = kept_files(clear_root);
  REQUIRE(names.size() == 4u);
  const auto block = [&names](const std::string& root, u32 n) {
    const std::string path = io::join_path(wind_tile_dir(root), names[n]);
    REQUIRE(io::make_directories(path) == io::Status::Ok);
    REQUIRE(io::write_file(io::join_path(path, "inside"), "untouched") == io::Status::Ok);
    return path;
  };
  const auto same_tiles = [&plain](const Ran& ran) {
    u32 same = 0;
    for (u32 t = 0; t < ran.tiles.size() && t < plain.tiles.size(); ++t)
      same += same_bytes(ran.tiles[t], plain.tiles[t]) ? 1u : 0u;
    return same;
  };

  const std::string root = tmp.file("ddc");
  const std::string blocked = block(root, 0);
  // The premise: a publish there writes its temporary and is refused at the rename.
  io::PublishReport report;
  const io::Status refusal = io::publish_file(blocked, "a tile", &report);
  REQUIRE(refusal != io::Status::Ok);
  REQUIRE(report.renames >= 1u);
  // The first load builds four and keeps three. The next reads the three, builds the fourth again
  // and says so once more.
  for (const u32 load : {1u, 2u}) {
    INFO("load ", load);
    const u32 builds = kept().builds.load();
    const CaptureLog capture;
    const Ran ran = run_field(data, four_tiles("kept"), root);
    REQUIRE(ran.started);
    CHECK_FALSE(ran.failed);
    CHECK(ran.warnings == 0u);  // the field's own, which say that it is not there
    CHECK(ran.finished == 4u);
    CHECK(same_tiles(ran) == 4u);
    CHECK(ran.unwritten == 1u);
    CHECK(ran.written == (load == 1u ? 3u : 0u));
    CHECK(ran.read == (load == 1u ? 0u : 3u));
    CHECK(kept().builds.load() - builds == (load == 1u ? 4u : 1u));
    const Said where = said(capture, k_unkept_line, "path");
    CHECK(where.times == 1u);
    CHECK(warned(capture) == 1u);  // and no other, in any words
    CHECK(where.level == log::Level::Warn);
    CHECK(where.text == blocked);
    CHECK(said(capture, k_unkept_line, "status").text == io::status_name(refusal));
    // No temporary is left beside the entries, and what stood in the way still stands.
    CHECK(kept_files(root) == names);
    std::string inside;
    CHECK(io::read_file(io::join_path(blocked, "inside"), inside) == io::Status::Ok);
    CHECK(inside == "untouched");
  }

  // Two refusals in one load are a count of two and still one warning.
  const std::string twice = tmp.file("twice");
  (void)block(twice, 1);
  (void)block(twice, 2);
  const CaptureLog capture;
  const Ran ran = run_field(data, four_tiles("kept"), twice);
  CHECK_FALSE(ran.failed);
  CHECK(ran.finished == 4u);
  CHECK(same_tiles(ran) == 4u);
  CHECK(ran.written == 2u);
  CHECK(ran.unwritten == 2u);
  CHECK(said(capture, k_unkept_line, "path").times == 1u);
  CHECK(warned(capture) == 1u);
}

// **A file longer than any tile is refused by its length** (W456): the largest tile a scene may ask
// for, 512 by 512 cells of four slices, its heights and a mebibyte are 68,419,584 bytes. Each file
// here is a good tile's, lengthened by the file system (`resize_file`, which writes none of the
// zeros it adds), so its length alone is wrong: at the bound it is read and refused by the length
// its header says, a byte past it by the bound. The reader asks for no byte of that one, which is
// not seen here: only which check refused it is.
TEST_CASE("wind tiles kept: a file longer than any tile is refused by its length and built again") {
  REQUIRE(k_kept_registered);
  kept_reset();
  constexpr u64 k_bound = u64{k_wind_place_max_cells} * k_wind_place_max_cells *
                              (u64{k_wind_place_max_layers} * gfx::k_wind_place_sectors *
                                   sizeof(gfx::WindCell) +
                               1u) +
                          (u64{1} << 20);
  CHECK(k_bound == 68419584u);
  const test::TempDir tmp("engine_renderer_wind_tiles");
  const auto lengthen = [](const std::string& path, u64 bytes) {
    std::error_code error;
    std::filesystem::resize_file(std::filesystem::path(path), bytes, error);
    REQUIRE_MESSAGE(!error, "the file cannot be lengthened: ", error.message());
    io::FileInfo info;
    REQUIRE(io::stat_file(path, info) == io::Status::Ok);
    REQUIRE(info.size == bytes);
  };
  const std::string by_hand = tmp.file("by hand");
  REQUIRE(write_wind_tile(by_hand, k_hand_key, hand_tile(), WindTileAccount{3, 1}) ==
          io::Status::Ok);
  const auto why_at = [&](u64 bytes) {
    lengthen(wind_tile_path(by_hand, k_hand_key.key), bytes);
    gfx::WindFieldTile out;
    WindTileAccount account;
    std::string why;
    CHECK(read_wind_tile(by_hand, k_hand_key, hand_desc(), out, account, why) ==
          WindTileRead::refused);
    CHECK(out.cells.empty());
    return why;
  };
  CHECK(why_at(k_bound) == "it is not the length it says");
  CHECK(why_at(k_bound + 1u) == "it is larger than any wind tile");

  // Through a field: counted refused, solved and not loaded, and the file replaced.
  const std::string root = tmp.file("ddc");
  const SceneData data = one_box();
  const Ran first = run_field(data, one_tile("kept"), root);
  REQUIRE(first.written == 1u);
  const Vector<std::string> names = kept_files(root);
  REQUIRE(names.size() == 1u);
  const std::string path = io::join_path(wind_tile_dir(root), names[0]);
  std::string whole;
  REQUIRE(io::read_file(path, whole) == io::Status::Ok);
  lengthen(path, k_bound + 1u);
  const u32 builds = kept().builds.load();
  const CaptureLog capture;
  const Ran again = run_field(data, one_tile("kept"), root);
  CHECK_FALSE(again.failed);
  CHECK(again.warnings == 0u);
  CHECK(again.refused == 1u);
  CHECK(again.read == 0u);
  CHECK(again.written == 1u);
  CHECK(kept().builds.load() == builds + 1u);
  const Said why = said(capture, k_refused_line, "why");
  CHECK(why.times == 1u);
  CHECK(why.level == log::Level::Info);
  CHECK(why.text == "it is larger than any wind tile");
  REQUIRE(again.tiles.size() == 1u);
  REQUIRE(first.tiles.size() == 1u);
  CHECK(same_bytes(again.tiles[0], first.tiles[0]));
  std::string now;
  REQUIRE(io::read_file(path, now) == io::Status::Ok);
  CHECK(now == whole);
}

// **Whether a tile is its desc's is asked before it is kept** (W456). Each part of the question is
// answered on its own by a tile wrong in that part alone. Then a builder whose tile lies a
// millimetre off: its tile is handed over as built and no file is written, so the next load finds
// none and builds; kept, it would be a file every load refused, built again and wrote again. The
// same builder put right is kept and read.
TEST_CASE("wind tiles kept: a tile its desc did not ask for is handed over and not kept") {
  REQUIRE(k_kept_registered);
  kept_reset();
  {
    const gfx::WindFieldTile tile = hand_tile();
    gfx::WindFieldBuildDesc desc = hand_desc();
    const auto is_with = [&](auto change) {
      gfx::WindFieldTile changed = tile;
      change(changed);
      return wind_tile_is(changed, desc);
    };
    CHECK(is_with([](gfx::WindFieldTile&) {}));
    CHECK_FALSE(is_with([](gfx::WindFieldTile& t) { t.corner_x_mm += 1; }));
    CHECK_FALSE(is_with([](gfx::WindFieldTile& t) { t.corner_z_mm += 1; }));
    // As many cells the other way round, so no array's size tells.
    CHECK_FALSE(is_with([](gfx::WindFieldTile& t) {
      t.nx = 2;
      t.nz = 3;
    }));
    CHECK_FALSE(is_with([](gfx::WindFieldTile& t) { t.cell_m = 5.0f; }));
    CHECK_FALSE(is_with([](gfx::WindFieldTile& t) { t.ground_y = 2.5f; }));
    CHECK_FALSE(is_with([](gfx::WindFieldTile& t) { t.layers_m[1] = 7.0f; }));
    CHECK_FALSE(is_with([](gfx::WindFieldTile& t) { t.blend_m.pop_back(); }));
    CHECK_FALSE(is_with([](gfx::WindFieldTile& t) { t.cells.pop_back(); }));
    // A third slice with its cells, whole but for the desc's asking for two.
    const auto third_slice = [](gfx::WindFieldTile& t) {
      t.layers_m.push_back(9.0f);
      t.cells.resize(3u * 2u * 3u * gfx::k_wind_place_sectors, gfx::WindCell{});
    };
    CHECK_FALSE(is_with(third_slice));
    // A desc that names no slices takes the builder's own, but not none.
    desc.layers_m = std::span<const f64>();
    CHECK(is_with(third_slice));
    CHECK_FALSE(is_with([](gfx::WindFieldTile& t) {
      t.layers_m.clear();
      t.cells.clear();
    }));
  }

  const test::TempDir tmp("engine_renderer_wind_tiles");
  const std::string root = tmp.file("ddc");
  const SceneData data = one_box();
  kept_reset();
  kept().off_mm.store(1);
  for (const u32 load : {1u, 2u}) {
    INFO("load ", load);
    const CaptureLog capture;
    const Ran ran = run_field(data, one_tile("kept"), root);
    CHECK_FALSE(ran.failed);
    CHECK(ran.finished == 1u);
    CHECK(ran.written == 0u);
    CHECK(ran.unwritten == 0u);
    CHECK(ran.refused == 0u);
    CHECK(ran.read == 0u);
    CHECK(kept().builds.load() == load);
    CHECK(said(capture, k_unkept_line, "path").times == 0u);
    CHECK(kept_files(root).empty());
  }
  kept().off_mm.store(0);
  const Ran right = run_field(data, one_tile("kept"), root);
  CHECK(right.written == 1u);
  CHECK(kept().builds.load() == 3u);
  const Ran last = run_field(data, one_tile("kept"), root);
  CHECK(last.read == 1u);
  CHECK(kept().builds.load() == 3u);
}

// **A table has a most** (W456): `k_wind_tile_max_sections` records are walked and those of unknown
// kinds passed over; one more is refused before the walk, though the file is long enough to hold
// it.
TEST_CASE("wind tiles kept: a table past the most sections is refused though it fits its file") {
  gfx::WindFieldTile out;
  WindTileAccount account;
  std::string why;
  const u32 room = k_wind_tile_max_sections - k_hand_sections;
  CHECK_MESSAGE(decode_wind_tile(with_unknown(room), k_hand_key, hand_desc(), out, account, why),
                why);
  CHECK(same_bytes(out, hand_tile()));
  const std::string past = with_unknown(room + 1u);
  REQUIRE(number_at(past, 36, 4) == u64{k_wind_tile_max_sections} + 1u);
  REQUIRE(past.size() > record_at(k_wind_tile_max_sections + 1u));
  CHECK_FALSE(decode_wind_tile(past, k_hand_key, hand_desc(), out, account, why));
  CHECK(why == "its section table does not fit it");
}
