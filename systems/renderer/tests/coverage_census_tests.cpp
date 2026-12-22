// What the frame's ray tracing chain builds for what owns no pixel (R417; coverage_census.h):
// the count as a pure function over a made visible list and a made id image. No device.
#include <core/json/json_value.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/coverage_census.h>

#include <doctest/doctest.h>

#include <span>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

// A made frame: entries as {instance, cluster}, an id image of `pixels` pixels with nothing in it,
// four instances of chain kinds 0, 1, 2, 3 at ranks 0, 1, 2, 5, and eight clusters of 10 to 17
// triangles.
struct Made {
  std::vector<u32> drawn;
  std::vector<u32> casters;
  std::vector<u32> ids;
  std::vector<u8> kinds{0, 1, 2, 3};
  std::vector<u8> ranks{0, 1, 2, 5};
  std::vector<u32> triangles{10, 11, 12, 13, 14, 15, 16, 17};

  explicit Made(u32 pixels) : ids(static_cast<usize>(pixels) * k_id_words, k_no_id) {}
  void draw(u32 instance, u32 cluster) {
    drawn.push_back(instance);
    drawn.push_back(cluster);
  }
  void cast(u32 instance, u32 cluster) {
    casters.push_back(instance);
    casters.push_back(cluster);
  }
  void name(u32 pixel, u32 instance, u32 cluster) {
    ids[static_cast<usize>(pixel) * k_id_words + 0] = instance;
    ids[static_cast<usize>(pixel) * k_id_words + 1] = cluster;
    ids[static_cast<usize>(pixel) * k_id_words + 2] = 0;
  }
  CoverageFrame frame() const {
    CoverageFrame f;
    f.drawn = std::span<const u32>(drawn.data(), drawn.size());
    f.casters = std::span<const u32>(casters.data(), casters.size());
    f.ids = std::span<const u32>(ids.data(), ids.size());
    f.instance_kind = std::span<const u8>(kinds.data(), kinds.size());
    f.instance_rank = std::span<const u8>(ranks.data(), ranks.size());
    f.cluster_triangles = std::span<const u32>(triangles.data(), triangles.size());
    return f;
  }
};

CoverageCell sum_all(const CoverageTally& t) {
  CoverageCell s;
  for (const CoverageCell& c : t.cells) {
    s.entries += c.entries;
    s.triangles += c.triangles;
  }
  return s;
}

}  // namespace

TEST_CASE("coverage census: the classes partition the list, its entries and its triangles") {
  Made m(16);
  m.draw(0, 0);  // seen: pixels 0 and 1 name it
  m.draw(0, 1);  // its instance seen, the pair not
  m.draw(1, 2);  // instance 1 owns no pixel
  m.draw(2, 3);
  m.cast(0, 4);  // a caster of a seen instance
  m.cast(3, 5);  // a caster of an unseen one
  m.cast(7, 6);  // an instance past the scene's table: kind unknown, still counted
  m.name(0, 0, 0);
  m.name(1, 0, 0);
  m.name(5, 2, 3);  // instance 2 seen through its one pair
  CoverageCounter counter;
  CoverageTally t;
  counter.count(m.frame(), t);
  const CoverageCell all = sum_all(t);
  CHECK(all.entries == (m.drawn.size() + m.casters.size()) / 2);
  u64 triangles = 0;
  for (usize e = 1; e < m.drawn.size(); e += 2)
    triangles += m.triangles[m.drawn[e]];
  for (usize e = 1; e < m.casters.size(); e += 2)
    triangles += m.triangles[m.casters[e]];
  CHECK(all.triangles == triangles);
  CHECK(t.total(0, k_coverage_pair_seen).entries == 2);  // (0, 0) and (2, 3)
  CHECK(t.total(0, k_coverage_pair_seen).triangles == 10 + 13);
  CHECK(t.total(0, k_coverage_pair_unseen).entries == 1);  // (0, 1)
  CHECK(t.total(0, k_coverage_instance_unseen).entries == 1);  // (1, 2)
  CHECK(t.total(1, k_coverage_pair_unseen).entries == 1);      // (0, 4)
  CHECK(t.total(1, k_coverage_instance_unseen).entries == 2);  // (3, 5) and (7, 6)
  // Kind and rank as the tables say: (1, 2) is kind 1 at rank 1; (7, 6) the unknown kind, rank 0.
  CHECK(t.cells[CoverageTally::cell(0, k_coverage_instance_unseen, 1, 1)].entries == 1);
  CHECK(t.cells[CoverageTally::cell(1, k_coverage_instance_unseen, 0, k_coverage_kind_unknown)]
            .entries == 1);
  // Rank 5 is the last rank: instance 3's caster.
  CHECK(t.cells[CoverageTally::cell(1, k_coverage_instance_unseen, 5, 3)].entries == 1);
  CHECK(t.pixels == 16);
  CHECK(t.pixels_covered == 3);
  CHECK(t.instances_seen == 2);
  CHECK(t.instances_listed == 5);  // 0, 1, 2, 3 and 7
  CHECK(t.unknown_cluster_entries == 0);
}

TEST_CASE("coverage census: a pair seen marks its instance seen, its other pairs unseen in it") {
  Made m(4);
  for (u32 c = 0; c < 6; ++c)
    m.draw(1, c);
  m.name(2, 1, 4);  // one pixel of one pair
  CoverageCounter counter;
  CoverageTally t;
  counter.count(m.frame(), t);
  CHECK(counter.instance_seen(1));
  CHECK_FALSE(counter.instance_seen(0));
  CHECK(t.total(0, k_coverage_pair_seen).entries == 1);
  CHECK(t.total(0, k_coverage_pair_unseen).entries == 5);
  CHECK(t.total(0, k_coverage_instance_unseen).entries == 0);
}

TEST_CASE("coverage census: a caster is never pair seen, and one an id names is counted apart") {
  Made m(4);
  m.draw(0, 0);
  m.cast(0, 1);
  m.name(0, 0, 0);
  m.name(1, 0, 1);  // an id names the caster's pair: not a picture's pair, so counted apart
  CoverageCounter counter;
  CoverageTally t;
  counter.count(m.frame(), t);
  CHECK(t.total(1, k_coverage_pair_seen).entries == 0);
  CHECK(t.total(1, k_coverage_pair_unseen).entries == 1);
  CHECK(t.casters_named == 1);
  // The caster's pair is in no drawn run either, so the id is also an unlisted pair.
  CHECK(t.unlisted_pairs == 1);
}

TEST_CASE("coverage census: an id naming a pair the list does not hold is counted and named") {
  Made m(8);
  m.draw(0, 0);
  m.name(0, 0, 0);
  m.name(1, 2, 7);  // a run of three pixels of a pair no entry holds
  m.name(2, 2, 7);
  m.name(3, 2, 7);
  m.name(6, 3, 6);  // and another, alone
  CoverageCounter counter;
  CoverageTally t;
  counter.count(m.frame(), t);
  CHECK(t.unlisted_pairs == 2);
  CHECK(t.unlisted_pixels == 4);
  REQUIRE(t.unlisted_named_count == 2);
  CHECK(t.unlisted_named[0] == (u64{2} << 32 | 7u));  // sorted by pair
  CHECK(t.unlisted_named[1] == (u64{3} << 32 | 6u));
  // Nothing of the list is dropped for it: the one entry is seen.
  CHECK(t.total(0, k_coverage_pair_seen).entries == 1);
  const JsonValue block = coverage_summary(t, 1);
  const JsonValue* unlisted = block.find("unlisted");
  REQUIRE(unlisted != nullptr);
  const JsonValue* named = unlisted->find("named");
  REQUIRE(named != nullptr);
  CHECK(named->size() == 2);
}

TEST_CASE("coverage census: the instances seen now and not at the last counted frame") {
  CoverageCounter counter;
  CoverageTally t;
  Made first(4);
  first.draw(0, 0);
  first.draw(1, 1);
  first.draw(1, 2);
  first.name(0, 0, 0);  // instance 0 seen, 1 not
  counter.count(first.frame(), t);
  CHECK(t.frames_compared == 0);
  CHECK(t.newly_seen_instances == 0);  // nothing to compare the first frame with
  Made second(4);
  second.draw(0, 0);
  second.draw(1, 1);
  second.draw(1, 2);
  second.name(0, 0, 0);
  second.name(1, 1, 2);  // instance 1 seen now
  counter.count(second.frame(), t);
  CHECK(t.frames_compared == 1);
  CHECK(t.newly_seen_instances == 1);
  CHECK(t.newly_seen_entries == 2);  // both of instance 1's entries
  CHECK(t.newly_seen_triangles == 11 + 12);
  // A third frame like the second: nothing is new.
  counter.count(second.frame(), t);
  CHECK(t.newly_seen_instances == 1);
  // After a restart the next frame is compared with none.
  counter.restart();
  counter.count(second.frame(), t);
  CHECK(t.newly_seen_instances == 1);
  CHECK(t.frames_compared == 2);
}

TEST_CASE("coverage census: a cluster the table does not hold is counted with no triangles") {
  Made m(2);
  m.draw(0, 99);
  CoverageCounter counter;
  CoverageTally t;
  counter.count(m.frame(), t);
  CHECK(sum_all(t).entries == 1);
  CHECK(sum_all(t).triangles == 0);
  CHECK(t.unknown_cluster_entries == 1);
}

TEST_CASE("coverage census: no frame counted is no block; a counted one has its classes") {
  CoverageTally none;
  CHECK(coverage_summary(none, 1).is_null());
  Made m(2);
  m.draw(0, 0);
  m.name(0, 0, 0);
  CoverageCounter counter;
  CoverageTally t;
  counter.count(m.frame(), t);
  const JsonValue block = coverage_summary(t, 1);
  REQUIRE(block.find("drawn") != nullptr);
  const JsonValue* seen = block.find("drawn")->find("pair_seen");
  REQUIRE(seen != nullptr);
  u64 entries = 0;
  REQUIRE(seen->find("entries") != nullptr);
  CHECK(seen->find("entries")->get_u64(entries));
  CHECK(entries == 1);
  REQUIRE(block.find("rows") != nullptr);
  CHECK(block.find("rows")->size() == 1);
}
