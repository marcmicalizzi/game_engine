// A streamed page's section 41 records against the whole scene's (G313; page_sward.h; renderer.md,
// "A page carries its vertices' shade"), with no device: which record a page stages for each of its
// vertices, what a pool slot holds after any order of arrivals and evictions, and that a vertex
// reads the same record in a scene held whole and in the same scene streamed. The copies onto a
// card and the pictures are `streaming_tests.cpp`'s.
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/cluster_pages.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/page_sward.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <span>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::renderer;

namespace {

using Record = geometry::ClusterFileSwardVertex;

constexpr u32 k_neutral = 0x008080ffu;  // gfx::k_sward_shade_neutral, spelled out

u32 word_of(const Record& record) { return std::bit_cast<u32>(record); }

// A record that names its vertex: the low 16 bits of it, and a hue no neutral record has.
Record record_of(u32 vertex) {
  Record record;
  record.ao = static_cast<u8>(vertex & 255u);
  record.thickness = static_cast<u8>((vertex >> 8) & 255u);
  record.hue = static_cast<u8>(1u + ((vertex >> 16) & 63u));
  record.age = 9;
  return record;
}

Vector<Record> numbered(u32 count) {
  Vector<Record> out;
  for (u32 v = 0; v < count; ++v)
    out.push_back(record_of(v));
  return out;
}

void copy_range(const Vector<geometry::ClusterMeshPart>& parts, const Vector<SourceMesh>& sources,
                u32 first, u32 count, Vector<Record>& out) {
  // Bytes no record of these tests has, so that a vertex left unwritten is seen.
  Record unwritten;
  unwritten.ao = unwritten.thickness = unwritten.hue = unwritten.age = 0xAB;
  out.assign(count + 1u, unwritten);
  copy_sward_records(std::span<const geometry::ClusterMeshPart>(parts.data(), parts.size()),
                     std::span<const SourceMesh>(sources.data(), sources.size()), first, count,
                     out.data());
  CHECK(word_of(out[count]) == 0xABABABABu);  // and nothing past the count is written
}

// The stream `GpuScene::create_sward_shade` uploads for a scene held whole, by its own loop, as
// long as the scene's vertices: past its end the resolve reads neutral, which is what this holds.
Vector<Record> whole_stream(const SceneData& data) {
  Vector<Record> stream(data.lod.mesh.vertices.size(), Record{});
  for (u32 m = 0; m < data.sources.size() && m < data.parts.size(); ++m) {
    const Vector<Record>& shades = data.sources[m].sward_vertices;
    for (u32 v = 0; v < shades.size(); ++v)
      stream[data.parts[m].first_vertex + v] = shades[v];
  }
  return stream;
}

// The procedural grid as a container, with a record a vertex or with none; laid out in pages with
// their table, or as it was built and with no table, as the sward's cook writes its far cards.
void write_grid(const std::string& path, u32 grid, bool records, bool paged = true) {
  std::string error;
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = grid;
  desc.cache = false;
  desc.stream = paged;
  desc.page_bytes = 16 * 1024;
  SceneData made;
  REQUIRE_MESSAGE(load_scene(desc, made, error), error);
  REQUIRE(made.paged() == paged);
  geometry::ClusterFileData file;
  file.mesh = std::move(made.lod);
  file.pages = std::move(made.pages);
  if (records) file.sward_vertices = numbered(file.mesh.mesh.vertices.size());
  REQUIRE_MESSAGE(geometry::write_cluster_file(path, file, &error), error);
}

// `renderer.sward.card_law` on for a scope: either switch has the load keep the records.
struct ScopedCardLaw {
  ScopedCardLaw() { REQUIRE(tunables::apply_overrides("renderer.sward.card_law=true")); }
  ~ScopedCardLaw() { (void)tunables::apply_overrides("renderer.sward.card_law=false"); }
  ScopedCardLaw(const ScopedCardLaw&) = delete;
  ScopedCardLaw& operator=(const ScopedCardLaw&) = delete;
};

// A bare grid, a grid with a record a vertex, and a bare grid, as one scene of three meshes.
struct Grids {
  test::TempDir tmp{"renderer_page_sward"};
  Grids() {
    REQUIRE(tmp.ok());
    write_grid(tmp.file("before.clusters"), 33, false);
    write_grid(tmp.file("sward.clusters"), 65, true);
    write_grid(tmp.file("after.clusters"), 33, false);
  }
  void load(bool stream, SceneData& out) const {
    SceneDesc desc;
    for (const char* name : {"before.clusters", "sward.clusters", "after.clusters"})
      desc.meshes.push_back(tmp.file(name));
    // The first alone is placed: the cases read the meshes' records and draw nothing.
    desc.instances.push_back(SceneInstance{0, Transform3::identity()});
    desc.cache = false;
    desc.stream = stream;
    std::string error;
    REQUIRE_MESSAGE(load_scene(desc, out, error), error);
    REQUIRE(out.parts.size() == 3u);
    REQUIRE(out.sources.size() == 3u);
  }
};

}  // namespace

TEST_CASE("page sward: a vertex takes its own mesh's record, and neutral where there is none") {
  // Vertices 0 to 9 of a mesh with records for all ten; a mesh of no vertices at 10; 10 to 19 of a
  // mesh with none; 20 to 29 of a mesh whose records stop at its sixth vertex.
  Vector<geometry::ClusterMeshPart> parts(4);
  parts[0].first_vertex = 0;
  parts[1].first_vertex = 10;
  parts[2].first_vertex = 10;
  parts[3].first_vertex = 20;
  Vector<SourceMesh> sources(4);
  const std::span<const SourceMesh> kept(sources.data(), sources.size());
  CHECK_FALSE(has_sward_records(kept));
  sources[0].sward_vertices = numbered(10);
  sources[3].sward_vertices = numbered(6);
  CHECK(has_sward_records(kept));

  const auto expected = [](u32 vertex) {
    if (vertex < 10) return word_of(record_of(vertex));
    if (vertex >= 20 && vertex < 26) return word_of(record_of(vertex - 20));
    return k_neutral;
  };
  REQUIRE(word_of(Record{}) == k_neutral);
  // Every range there is, those that cross a mesh's end and those past the last vertex too.
  Vector<Record> out;
  u32 wrong = 0;
  for (u32 first = 0; first < 34; ++first) {
    for (u32 count = 0; first + count <= 34; ++count) {
      copy_range(parts, sources, first, count, out);
      for (u32 v = 0; v < count; ++v)
        wrong += word_of(out[v]) == expected(first + v) ? 0u : 1u;
    }
  }
  CHECK(wrong == 0u);

  // A scene of no meshes, and one whose first mesh starts past the range: neutral, all of it.
  Vector<geometry::ClusterMeshPart> none;
  Vector<SourceMesh> nothing;
  copy_range(none, nothing, 3, 5, out);
  for (u32 v = 0; v < 5; ++v)
    CHECK(word_of(out[v]) == k_neutral);
}

TEST_CASE("page sward: a page's block is its own vertices' records and nothing past them") {
  const Grids grids;
  const ScopedCardLaw on;
  SceneData data;
  grids.load(true, data);
  REQUIRE(data.paged());
  const Vector<Record> whole = whole_stream(data);
  constexpr u32 k_at = 32;  // a block's place in the page's region: any but 0, on a 16-byte step
  Vector<u8> region;
  u32 wrong = 0;
  for (u32 p = 0; p < data.pages.pages.size(); ++p) {
    const geometry::ClusterPageDesc& desc = data.pages.pages[p];
    const u32 bytes = desc.vertex_count * 4u;
    region.assign(k_at + bytes + 16u, u8{0xCD});
    stage_page_sward(data, p, 0, region.data());  // 0 is no block: nothing is written
    CHECK(region[0] == 0xCDu);
    stage_page_sward(data, p, k_at, region.data());
    const Record* const own = whole.data() + desc.first_vertex;
    wrong += std::memcmp(region.data() + k_at, own, bytes) == 0 ? 0u : 1u;
    for (u32 b = 0; b < k_at; ++b)
      wrong += region[b] == 0xCDu ? 0u : 1u;
    for (u32 b = k_at + bytes; b < region.size(); ++b)
      wrong += region[b] == 0xCDu ? 0u : 1u;
  }
  CHECK(wrong == 0u);
}

TEST_CASE("page sward: the pages of a streamed scene hold the records the whole scene uploads") {
  const Grids grids;
  {
    // Neither switch: the load keeps no record, so a streamed scene has no block and no tail.
    SceneData off;
    grids.load(true, off);
    CHECK_FALSE(has_sward_records(
        std::span<const SourceMesh>(off.sources.data(), off.sources.size())));
  }
  const ScopedCardLaw on;
  SceneData whole;
  grids.load(false, whole);
  SceneData paged;
  grids.load(true, paged);
  REQUIRE_FALSE(whole.paged());
  REQUIRE(paged.paged());
  // One vertex order in both, so that a vertex's number names the same vertex.
  const Vector<Vec3>& a = whole.lod.mesh.vertices;
  const Vector<Vec3>& b = paged.lod.mesh.vertices;
  REQUIRE(a.size() == b.size());
  REQUIRE(std::memcmp(a.data(), b.data(), u64{a.size()} * sizeof(Vec3)) == 0);

  const Vector<Record> uploaded = whole_stream(whole);
  Record unwritten;
  unwritten.ao = unwritten.thickness = unwritten.hue = unwritten.age = 0xAB;
  Vector<Record> from_pages(b.size(), unwritten);
  for (const geometry::ClusterPageDesc& desc : paged.pages.pages) {
    Vector<Record> page;
    copy_range(paged.parts, paged.sources, desc.first_vertex, desc.vertex_count, page);
    for (u32 v = 0; v < desc.vertex_count; ++v)
      from_pages[desc.first_vertex + v] = page[v];
  }
  CHECK(std::memcmp(uploaded.data(), from_pages.data(), u64{b.size()} * sizeof(Record)) == 0);
  // The middle mesh's are its own and the two beside it have none: the comparison is of records.
  u32 records = 0;
  for (const Record& r : from_pages)
    records += word_of(r) != k_neutral ? 1u : 0u;
  CHECK(records == paged.sources[1].sward_vertices.size());
  CHECK(records > 1000u);
}

TEST_CASE("page sward: a container with no page table keeps its records when the load pages it") {
  // A sward's far cards (`distance.clusters`): the cook writes no page table, so a streamed load
  // lays the mesh out itself and its vertices move. A record names the vertex it was written for,
  // so each is held to that vertex of the file: its place in space, and that each is there once.
  const test::TempDir tmp("renderer_page_sward_bare");
  REQUIRE(tmp.ok());
  const std::string path = tmp.file("distance.clusters");
  write_grid(path, 65, true, false);
  geometry::ClusterFileData file;
  std::string error;
  REQUIRE_MESSAGE(geometry::read_cluster_file(path, file, &error), error);
  REQUIRE(file.pages.pages.empty());
  const Vector<Vec3>& written = file.mesh.mesh.vertices;
  REQUIRE(file.sward_vertices.size() == written.size());

  const ScopedCardLaw on;
  SceneDesc desc;
  desc.meshes.push_back(path);
  desc.cache = false;
  desc.stream = true;
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  REQUIRE(data.paged());
  const Vector<Vec3>& laid_out = data.lod.mesh.vertices;
  REQUIRE(laid_out.size() == written.size());
  REQUIRE(data.sources.size() == 1u);
  REQUIRE(data.sources[0].sward_vertices.size() == written.size());

  Vector<u8> seen(written.size(), u8{0});
  u32 moved = 0;
  u32 wrong = 0;
  for (const geometry::ClusterPageDesc& page : data.pages.pages) {
    Vector<Record> records;
    copy_range(data.parts, data.sources, page.first_vertex, page.vertex_count, records);
    for (u32 v = 0; v < page.vertex_count; ++v) {
      const Record& r = records[v];
      const u32 from = u32{r.ao} | (u32{r.thickness} << 8) | ((u32{r.hue} - 1u) << 16);
      if (from >= written.size() || word_of(r) != word_of(record_of(from)) || seen[from] != 0) {
        ++wrong;
        continue;
      }
      seen[from] = 1;
      moved += from != page.first_vertex + v ? 1u : 0u;
      wrong += std::memcmp(&laid_out[page.first_vertex + v], &written[from], sizeof(Vec3)) == 0
                   ? 0u
                   : 1u;
    }
  }
  CHECK(wrong == 0u);
  CHECK(moved > 0u);  // or the layout moved nothing, and records left in place would pass too
}

TEST_CASE("page sward: a slot holds its page's records whatever it held before") {
  // A pool of three slots, filled and refilled in two orders that go to and fro between the first
  // pages and the last, with nothing cleared between: after each arrival every cluster of the page,
  // through the offset the streamer patches it to, reads the records the whole scene would give it.
  const Grids grids;
  const ScopedCardLaw on;
  SceneData data;
  grids.load(true, data);
  REQUIRE(data.paged());
  const Vector<Record> whole = whole_stream(data);
  const u32 pages = data.pages.pages.size();
  constexpr u32 k_slots = 3;
  REQUIRE(pages > 2u * k_slots);
  u32 slot_vertices = 0;
  for (const geometry::ClusterPageDesc& desc : data.pages.pages)
    slot_vertices = std::max(slot_vertices, desc.vertex_count);

  u32 wrong = 0;
  u32 bare_over_sward = 0;
  u32 sward_over_bare = 0;
  for (const bool reversed : {false, true}) {
    Vector<Record> pool(k_slots * slot_vertices, Record{});
    u32 held[k_slots] = {~0u, ~0u, ~0u};
    const auto is_sward = [&](u32 page) {
      const u32 first = data.pages.pages[page].first_vertex;
      return first >= data.parts[1].first_vertex && first < data.parts[2].first_vertex;
    };
    for (u32 i = 0; i < pages; ++i) {
      const u32 step = reversed ? pages - 1u - i : i;
      const u32 page = step % 2u == 0u ? step / 2u : pages - 1u - step / 2u;
      const u32 slot = i % k_slots;
      if (held[slot] != ~0u) {
        bare_over_sward += is_sward(held[slot]) && !is_sward(page) ? 1u : 0u;
        sward_over_bare += !is_sward(held[slot]) && is_sward(page) ? 1u : 0u;
      }
      held[slot] = page;
      const geometry::ClusterPageDesc& desc = data.pages.pages[page];
      const u32 base = slot * slot_vertices;
      copy_sward_records(
          std::span<const geometry::ClusterMeshPart>(data.parts.data(), data.parts.size()),
          std::span<const SourceMesh>(data.sources.data(), data.sources.size()), desc.first_vertex,
          desc.vertex_count, pool.data() + base);
      for (u32 c = 0; c < desc.cluster_count; ++c) {
        const geometry::ClusterDesc& cluster = data.lod.mesh.clusters[desc.first_cluster + c];
        const u32 patched = base + (cluster.vertex_offset - desc.first_vertex);
        for (u32 v = 0; v < cluster.vertex_count; ++v) {
          const u32 got = word_of(pool[patched + v]);
          wrong += got == word_of(whole[cluster.vertex_offset + v]) ? 0u : 1u;
        }
      }
    }
  }
  CHECK(wrong == 0u);
  // Both ways round happened, or the case would say nothing of a slot's last page.
  CHECK(bare_over_sward > 0u);
  CHECK(sward_over_bare > 0u);
}
