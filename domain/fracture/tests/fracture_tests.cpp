// What a break keeps, whatever the solid and the law; then what each law makes.
#include "solids.h"

using namespace engine;
using namespace engine::fracture;
using namespace engine::fracture::test;

namespace {

Fracture broken(const SolidSource& source, const FractureLaw& law, const FractureOptions& options,
                FractureReport& report) {
  Fracture out;
  const Refusal refusal = fracture_solid(source, law, options, out, &report);
  INFO(refusal_text(refusal));
  REQUIRE(refusal == Refusal::none);
  return out;
}

}  // namespace

TEST_CASE("fracture: a box in blocks keeps every promise, and its volume exactly") {
  const TestSolid box = make_box({-1.0f, 0.0f, -0.5f}, {1.0f, 1.0f, 0.5f});
  const FractureLaw law = blocks(0.5f, 2);
  FractureOptions options;
  FractureReport report;
  const Fracture f = broken(box.source(), law, options, report);
  CHECK(f.chunks.size() > 100);
  CHECK(report.facets == 6);
  CHECK(report.solid_volume_m3 == 2.0);
  CHECK(report.chunks_volume_m3 == doctest::Approx(2.0).epsilon(1.0e-12));
  check_promises(box.source(), law, options, f, report);
}

TEST_CASE("fracture: a box turned off every axis keeps them within the grid") {
  const TestSolid box = make_turned_box({-1.0f, 0.0f, -0.5f}, {1.0f, 1.0f, 0.5f});
  const FractureLaw law = blocks(0.5f, 1);
  FractureOptions options;
  FractureReport report;
  const Fracture f = broken(box.source(), law, options, report);
  CHECK(report.facets == 6);
  CHECK(report.solid_volume_m3 == doctest::Approx(2.0).epsilon(1.0e-4));
  check_promises(box.source(), law, options, f, report);
}

TEST_CASE("fracture: a barrel of seventy-four faces, and a wedge, keep them too") {
  FractureOptions options;
  SUBCASE("barrel") {
    const TestSolid barrel = make_barrel();
    const FractureLaw law = blocks(0.75f, 1);
    FractureReport report;
    const Fracture f = broken(barrel.source(), law, options, report);
    CHECK(report.facets == 24 * 3 + 2);
    check_promises(barrel.source(), law, options, f, report);
  }
  SUBCASE("wedge") {
    const Vec2 profile[2] = {{1.0f, 0.0f}, {1.0f, 0.75f}};
    const TestSolid wedge = make_drum(3, profile);
    const FractureLaw law = blocks(0.4f, 1);
    FractureReport report;
    const Fracture f = broken(wedge.source(), law, options, report);
    CHECK(report.facets == 5);
    check_promises(wedge.source(), law, options, f, report);
  }
}

TEST_CASE("fracture: a solid smaller than one block comes back whole") {
  const TestSolid box = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 0.5f, 0.25f});
  const FractureLaw law = blocks(8.0f, 0);
  FractureOptions options;
  FractureReport report;
  const Fracture f = broken(box.source(), law, options, report);
  REQUIRE(f.chunks.size() == 1);
  CHECK(f.chunks[0].face_count == 6);
  REQUIRE(f.chunks[0].vertex_count == 8);
  CHECK(f.chunks[0].volume_m3 == 0.125f);
  CHECK(f.chunks[0].centroid_m.x == doctest::Approx(0.5f));
  CHECK(f.chunks[0].centroid_m.y == doctest::Approx(0.25f));
  CHECK(f.chunks[0].centroid_m.z == doctest::Approx(0.125f));
  // Its corners are the source's own floats, bit for bit.
  for (const Vec3& p : f.positions) {
    CHECK((p.x == 0.0f || p.x == 1.0f));
    CHECK((p.y == 0.0f || p.y == 0.5f));
    CHECK((p.z == 0.0f || p.z == 0.25f));
  }
  for (const ChunkFace& face : f.faces)
    CHECK(face.flags == 0);
}

TEST_CASE("fracture: the graded law halves every block when nothing stops it") {
  // D = 3 is a chance of one: every top block becomes eight, and the formula says so exactly.
  FractureLaw law = blocks(0.5f, 1);
  law.dimension = 3.0f;
  const TestSolid box = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
  FractureOptions options;
  FractureReport report;
  const Fracture f = broken(box.source(), law, options, report);
  CHECK(report.sites_expected == 64.0);
  CHECK(report.sites_placed <= 64);
  CHECK(report.sites_placed >= 60);  // a site drawn onto the very surface is not inside
  CHECK(f.chunks.size() == report.sites_placed - report.sites_left_out);
  u32 units = 0;
  for (const Chunk& chunk : f.chunks)
    units |= 1u << chunk.unit;
  CHECK(units == 0xffu);
}

TEST_CASE("fracture: a slab breaks in its plane, not through its thickness") {
  FractureLaw law = blocks(0.5f, 1);
  law.dimension = 3.0f;
  const TestSolid slab = make_box({0.0f, 0.0f, 0.0f}, {2.0f, 0.125f, 2.0f});
  FractureOptions options;
  FractureReport report;
  const Fracture f = broken(slab.source(), law, options, report);
  CHECK(report.sites_expected == 64.0);  // sixteen blocks in four, not in eight
  check_promises(slab.source(), law, options, f, report);
}

TEST_CASE("fracture: a wall in units is boxes in running bond, joints and halves told apart") {
  const TestSolid wall = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 0.5f, 0.125f});
  FractureLaw law = law_of(FractureMaterial::brickwork);
  law.unit_m = Vec3{0.25f, 0.125f, 0.125f};
  FractureOptions options;
  FractureReport report;
  const Fracture f = broken(wall.source(), law, options, report);
  REQUIRE(f.chunks.size() == 32);  // four units long, two halves each, four courses
  CHECK(report.sites_expected == 32.0);
  CHECK(report.sites_left_out == 0);
  u32 joints = 0;
  u32 halves = 0;
  for (const Chunk& chunk : f.chunks) {
    CHECK(chunk.face_count == 6);
    CHECK(chunk.vertex_count == 8);
    CHECK(chunk.volume_m3 == 0.125f * 0.125f * 0.125f);
    CHECK(chunk.inner_radius_m == 0.0625f);
  }
  for (const ChunkFace& face : f.faces) {
    if ((face.flags & k_face_interior) == 0) continue;
    if ((face.flags & k_face_between_units) != 0) {
      ++joints;
    } else {
      ++halves;
      CHECK(f.chunks[face.other].unit == f.chunks[f.faces[face.twin].other].unit);
    }
  }
  // Up the wall 24 bed joints; along it 3 head joints in a course that starts whole and 4 in one
  // that starts with a half. A pair of faces each.
  CHECK(joints == 2 * (24 + 2 * (3 + 4)));
  CHECK(halves == 2 * (2 * (4 + 3)));
  check_promises(wall.source(), law, options, f, report);
}

TEST_CASE("fracture: a wall whose size is no multiple of its brick still fills") {
  const TestSolid wall = make_box({-1.1f, 0.0f, -0.05f}, {1.1f, 0.9f, 0.05f});
  const FractureLaw law = law_of(FractureMaterial::brickwork);
  FractureOptions options;
  FractureReport report;
  const Fracture f = broken(wall.source(), law, options, report);
  CHECK(f.chunks.size() == 22 * 13);  // 2.2 / 0.1016 and 0.9 / 0.0677, to the nearest
  check_promises(wall.source(), law, options, f, report);
}

TEST_CASE("fracture: a pane breaks in spokes and rings that run straight through it") {
  const TestSolid pane = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 0.75f, 0.0078125f});
  FractureLaw law = law_of(FractureMaterial::annealed_glass);
  law.centre_m = Vec3{0.375f, 0.5f, 0.00390625f};
  law.sectors = 12;
  law.first_ring_m = 0.05f;
  law.ring_growth = 1.6f;
  law.radial_jitter = 0.5f;
  FractureOptions options;
  FractureReport report;
  const Fracture f = broken(pane.source(), law, options, report);
  CHECK(f.chunks.size() > 24);
  CHECK(static_cast<f64>(f.chunks.size()) <= report.sites_expected);
  CHECK(f.chunks[0].unit == 0);  // the piece at the centre
  i32 lowest = 0;
  i32 highest = 0;
  for (const Vec3i& p : f.lattice) {
    lowest = std::min(lowest, p.y);
    highest = std::max(highest, p.y);
  }
  u32 inside_the_glass = 0;
  for (const Vec3i& p : f.lattice)
    if (p.y != lowest && p.y != highest) ++inside_the_glass;
  CHECK(inside_the_glass == 0);
  // A wall between two sites at one height stands square to the glass; a leaning one can still have
  // every corner on its two sides.
  u32 leaning = 0;
  for (const Vec3i& p : f.sites)
    if (p.y != f.sites[0].y) ++leaning;
  CHECK(leaning == 0);
  check_promises(pane.source(), law, options, f, report);
}

TEST_CASE("fracture: a beam splits along its grain") {
  const TestSolid beam = make_box({-0.25f, -0.25f, 0.0f}, {0.25f, 0.25f, 8.0f});
  FractureLaw law = law_of(FractureMaterial::timber);
  law.along = Vec3{0.0f, 0.0f, 1.0f};
  law.top_size_m = 0.25f;
  law.dimension = 2.5f;
  law.levels = 1;
  law.grain_stretch = 8.0f;
  FractureOptions options;
  FractureReport report;
  const Fracture f = broken(beam.source(), law, options, report);
  CHECK(f.metric[0] == 64);
  CHECK(f.metric[1] == 4096);
  f64 along = 0.0;
  f64 across = 0.0;
  for (const Chunk& chunk : f.chunks) {
    Vec3i lo = f.lattice[f.chunk_vertices[chunk.first_vertex]];
    Vec3i hi = lo;
    for (u32 k = 1; k < chunk.vertex_count; ++k) {
      const Vec3i& p = f.lattice[f.chunk_vertices[chunk.first_vertex + k]];
      lo = Vec3i{std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
      hi = Vec3i{std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    along += static_cast<f64>(hi.x - lo.x);  // the lattice stands in the law's frame
    across += 0.5 * (static_cast<f64>(hi.y - lo.y) + static_cast<f64>(hi.z - lo.z));
  }
  MESSAGE("length over width, mean: ", along / across);
  CHECK(along > 4.0 * across);
  check_promises(beam.source(), law, options, f, report);
}

TEST_CASE("fracture: a site without room is left out and counted, and the rest still fill") {
  const TestSolid box = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
  const FractureLaw law = blocks(0.25f, 1);
  FractureOptions options;
  options.min_half_thickness_m = 0.04f;
  FractureReport report;
  const Fracture f = broken(box.source(), law, options, report);
  CHECK(report.sites_left_out > 0);
  CHECK(f.chunks.size() == report.sites_placed - report.sites_left_out);
  check_promises(box.source(), law, options, f, report);
}
