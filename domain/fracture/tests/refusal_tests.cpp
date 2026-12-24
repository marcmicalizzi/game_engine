// Every way a solid or a law is refused, by name, with nothing left in the result.
#include "solids.h"

#include <cstring>
#include <limits>
#include <utility>

using namespace engine;
using namespace engine::fracture;
using namespace engine::fracture::test;

namespace {

Refusal attempt(const SolidSource& source, const FractureLaw& law,
                const FractureOptions& options = {}, FractureReport* report = nullptr) {
  Fracture out;
  out.positions.push_back(Vec3{});  // what a caller left there does not outlive a refusal
  const Refusal refusal = fracture_solid(source, law, options, out, report);
  if (refusal != Refusal::none) {
    CHECK(out.positions.empty());
    CHECK(out.chunks.empty());
    CHECK(out.faces.empty());
  }
  return refusal;
}

}  // namespace

TEST_CASE("fracture: a mesh that is no solid is refused") {
  const TestSolid box = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
  const FractureLaw law = blocks(0.5f, 0);
  REQUIRE(attempt(box.source(), law) == Refusal::none);

  CHECK(attempt(SolidSource{}, law) == Refusal::empty_mesh);
  SolidSource short_normals = box.source();
  short_normals.normals = short_normals.normals.first(3);
  CHECK(attempt(short_normals, law) == Refusal::empty_mesh);

  TestSolid s = box;
  s.indices[4] = 1000;
  CHECK(attempt(s.source(), law) == Refusal::bad_index);

  s = box;
  s.positions[2].y = std::numeric_limits<f32>::quiet_NaN();
  CHECK(attempt(s.source(), law) == Refusal::not_finite);

  s = box;
  for (u32 k = 0; k < 3; ++k)
    s.indices.pop_back();
  s.materials.pop_back();
  CHECK(attempt(s.source(), law) == Refusal::open_mesh);

  s = box;
  for (u32 t = 0; t < s.indices.size(); t += 3)
    std::swap(s.indices[t], s.indices[t + 1]);
  CHECK(attempt(s.source(), law) == Refusal::inside_out);
}

TEST_CASE("fracture: a solid that is not convex is refused, never filled in") {
  const FractureLaw law = blocks(0.5f, 0);
  SUBCASE("an L") {
    TestSolid s;
    // The outline in x and y, counter-clockwise; its two ends as three convex pieces each.
    const Vec2 o[6] = {{0.0f, 0.0f}, {2.0f, 0.0f}, {2.0f, 1.0f},
                       {1.0f, 1.0f}, {1.0f, 2.0f}, {0.0f, 2.0f}};
    const auto lift = [&](u32 i, f32 z) { return Vec3{o[i].x, o[i].y, z}; };
    for (u32 i = 0; i < 6; ++i) {
      const u32 j = (i + 1) % 6;
      const Vec3 side[4] = {lift(i, 0.0f), lift(j, 0.0f), lift(j, 1.0f), lift(i, 1.0f)};
      s.face(side, 0);
    }
    constexpr u32 k_ends[4][3] = {{0, 1, 2}, {0, 2, 3}, {0, 3, 4}, {0, 4, 5}};
    for (const auto& t : k_ends) {
      const Vec3 front[3] = {lift(t[0], 1.0f), lift(t[1], 1.0f), lift(t[2], 1.0f)};
      const Vec3 back[3] = {lift(t[0], 0.0f), lift(t[2], 0.0f), lift(t[1], 0.0f)};
      s.face(front, 1);
      s.face(back, 2);
    }
    CHECK(attempt(s.bare(), law) == Refusal::not_convex);
  }
  SUBCASE("two boxes in one mesh") {
    TestSolid s = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
    const TestSolid other = make_box({2.0f, 0.0f, 0.0f}, {3.0f, 1.0f, 1.0f});
    const u32 base = s.positions.size();
    for (const Vec3& p : other.positions)
      s.positions.push_back(p);
    for (const u32 i : other.indices)
      s.indices.push_back(base + i);
    CHECK(attempt(s.bare(), law) == Refusal::not_convex);
  }
}

TEST_CASE("fracture: what a flat face carries has to be one map") {
  const FractureLaw law = blocks(0.5f, 0);
  TestSolid s = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
  SUBCASE("two materials") { s.materials[1] = 7; }
  SUBCASE("a sheared UV") { s.uvs[3].x += 0.1f; }
  SUBCASE("a bent normal") { s.normals[3] = Vec3{0.6f, 0.8f, 0.0f}; }
  CHECK(attempt(s.source(), law) == Refusal::split_attributes);
  CHECK(attempt(s.bare(), law) == Refusal::none);
}

TEST_CASE("fracture: a solid the grid or the ceilings cannot hold is refused with its count") {
  const FractureLaw law = blocks(0.25f, 0);
  const TestSolid away = make_box({4096.0f, 0.0f, 0.0f}, {4097.0f, 1.0f, 1.0f});
  CHECK(attempt(away.source(), law) == Refusal::far_from_origin);

  const TestSolid box = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
  FractureOptions options;
  FractureReport report;
  options.max_facets = 5;
  CHECK(attempt(box.source(), law, options) == Refusal::too_many_facets);
  options = FractureOptions{};
  options.max_chunks = 63;
  CHECK(attempt(box.source(), law, options, &report) == Refusal::too_many_chunks);
  CHECK(report.refusal == Refusal::too_many_chunks);
  CHECK(report.sites_expected >= 64.0);
  // The kernel's own ceiling holds whatever the caller asks for.
  options.max_chunks = 0xffffffffu;
  CHECK(attempt(box.source(), blocks(0.01f, 0), options) == Refusal::too_many_chunks);

  const TestSolid foil = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 0.0009765625f, 1.0f});
  CHECK(attempt(foil.source(), law) == Refusal::too_thin);

  const Vec2 profile[2] = {{1.0f, 0.0f}, {1.0f, 1.0f}};
  const TestSolid column = make_drum(160, profile);
  CHECK(attempt(column.source(), blocks(8.0f, 0)) == Refusal::chunk_too_detailed);
}

TEST_CASE("fracture: a law short of a number, out of range or not brittle is refused") {
  const TestSolid box = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
  const SolidSource source = box.source();
  CHECK(attempt(source, law_of(FractureMaterial::ungrounded)) == Refusal::law_incomplete);
  CHECK(attempt(source, law_of(FractureMaterial::stone)) == Refusal::law_incomplete);
  CHECK(attempt(source, law_of(FractureMaterial::annealed_glass)) == Refusal::law_incomplete);
  CHECK(attempt(source, law_of(FractureMaterial::metal)) == Refusal::not_brittle);
  FractureLaw timber = law_of(FractureMaterial::timber);
  timber.top_size_m = 0.5f;
  CHECK(attempt(source, timber) == Refusal::law_incomplete);

  FractureLaw law = blocks(0.5f, 1);
  law.grain_stretch = 20.0f;
  CHECK(attempt(source, law) == Refusal::bad_law);
  law = blocks(0.5f, 1);
  law.dimension = std::numeric_limits<f32>::quiet_NaN();
  CHECK(attempt(source, law) == Refusal::bad_law);
  law = blocks(0.5f, 1);
  law.up = law.along;
  CHECK(attempt(source, law) == Refusal::bad_law);
  law = law_of(FractureMaterial::brickwork);
  law.course_shift = 2;
  CHECK(attempt(source, law) == Refusal::bad_law);

  law = law_of(FractureMaterial::annealed_glass);
  law.sectors = 8;
  law.first_ring_m = 0.1f;
  law.ring_growth = 1.5f;
  law.centre_m = Vec3{2.0f, 0.5f, 0.5f};
  CHECK(attempt(source, law) == Refusal::centre_outside);
  law.centre_m = Vec3{1.0f, 0.5f, 0.5f};  // on a face, where the grid still reaches
  CHECK(attempt(source, law) == Refusal::centre_outside);
  law.centre_m = Vec3{0.5f, 0.5f, 0.5f};
  CHECK(attempt(source, law) == Refusal::none);
}

TEST_CASE("fracture: every refusal says something of its own") {
  constexpr u32 k_count = static_cast<u32>(Refusal::inconsistent) + 1;
  for (u32 i = 0; i < k_count; ++i) {
    const char* const text = refusal_text(static_cast<Refusal>(i));
    CHECK(std::strcmp(text, "unknown") != 0);
    for (u32 j = 0; j < i; ++j)
      CHECK(std::strcmp(text, refusal_text(static_cast<Refusal>(j))) != 0);
  }
}
