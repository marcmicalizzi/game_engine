// The 192-bit integers every side is decided by.
#include "../src/cell.h"
#include "../src/wide.h"

#include <doctest/doctest.h>

using namespace engine;
using namespace engine::fracture;

namespace {

bool same(const Wide& a, const Wide& b) {
  return a.limb[0] == b.limb[0] && a.limb[1] == b.limb[1] && a.limb[2] == b.limb[2];
}

}  // namespace

TEST_CASE("fracture: a wide integer carries, borrows and signs across its limbs") {
  const Wide top = Wide{{~0ull, ~0ull, 0}};
  CHECK(same(top + to_wide(1), Wide{{0, 0, 1}}));
  CHECK(same(Wide{{0, 0, 1}} - to_wide(1), top));
  CHECK(same(to_wide(5) - to_wide(7), to_wide(-2)));
  CHECK(sign_of(to_wide(-1)) == -1);
  CHECK(sign_of(to_wide(0)) == 0);
  CHECK(sign_of(Wide{{0, 0, 1}}) == 1);
  CHECK(sign_of(Wide{{0, 1, 0}}) == 1);
  CHECK(same(negated(to_wide(0)), to_wide(0)));
}

TEST_CASE("fracture: a wide product is exact and signed") {
  constexpr i64 k_big = i64{1} << 40;
  CHECK(same(to_wide(k_big) * k_big, Wide{{0, 1ull << 16, 0}}));
  CHECK(same(to_wide(-k_big) * k_big, negated(Wide{{0, 1ull << 16, 0}})));
  CHECK(same(to_wide(-3) * -7, to_wide(21)));
  // (2^40 + 1)(2^40 - 1) = 2^80 - 1: the cross terms cancel, and only if they are exact.
  CHECK(same(to_wide(k_big + 1) * (k_big - 1), Wide{{0, 1ull << 16, 0}} - to_wide(1)));
  // Through all three limbs and back: 2^40 * 2^40 * 2^40 * 2^40 = 2^160.
  CHECK(same(to_wide(k_big) * k_big * k_big * k_big, Wide{{0, 0, 1ull << 32}}));
  CHECK(same(shifted_left(to_wide(1), 63), Wide{{1ull << 63, 0, 0}}));
  CHECK(same(shifted_left(Wide{{1ull << 63, 1ull << 63, 0}}, 1), Wide{{0, 1, 1}}));
  CHECK(to_f64(to_wide(k_big) * k_big) == 1208925819614629174706176.0);
  CHECK(to_f64(to_wide(-12)) == -12.0);
}

TEST_CASE("fracture: a determinant is the integer it should be") {
  CHECK(same(determinant(1, 0, 0, 0, 1, 0, 0, 0, 1), to_wide(1)));
  CHECK(same(determinant(2, -3, 1, 2, 0, -1, 1, 4, 5), to_wide(49)));
  CHECK(sign_of(determinant(1, 2, 3, 4, 5, 6, 7, 8, 9)) == 0);
}

TEST_CASE("fracture: a corner rounds to the nearest eighth, half up, whatever names it") {
  CHECK(round_eighths(to_wide(1), to_wide(8)) == 1);
  CHECK(round_eighths(to_wide(-1), to_wide(8)) == -1);
  CHECK(round_eighths(to_wide(1), to_wide(16)) == 1);   // a half goes up
  CHECK(round_eighths(to_wide(-1), to_wide(16)) == 0);  // and up is towards plus
  CHECK(round_eighths(to_wide(131072), to_wide(1)) == 1048576);
  CHECK(round_eighths(to_wide(-131072), to_wide(1)) == -1048576);
  // One third, by two names.
  const i32 third = round_eighths(to_wide(1), to_wide(3));
  CHECK(third == 3);  // 8 / 3 = 2.67
  const Wide one = to_wide(i64{1} << 50) * (i64{1} << 40);
  CHECK(round_eighths(one, one * 3) == third);
}

TEST_CASE("fracture: a cut keeps the near side, shares its corners and closes") {
  ConvexCell cell;
  CutScratch scratch;
  cell.reset_box();
  // One corner of the box off: a triangle for a cap, and three corners where there was one.
  // Named in full: core/math has an engine::Plane.
  const fracture::Plane off{1, 1, 1, 2 * k_grid_half};
  CHECK(cut_cell(cell, off, 7, scratch) == CutResult::cut);
  REQUIRE(cell.faces.size() == 7);
  CHECK(cell.corners.size() == 10);
  CHECK(cell.faces.back().label == 7);
  CHECK(cell.faces.back().count == 3);

  // A plane that only touches changes nothing; one that leaves nothing empties it.
  const fracture::Plane touching{-1, 0, 0, k_grid_half};
  CHECK(cut_cell(cell, touching, 8, scratch) == CutResult::untouched);
  const fracture::Plane nothing{1, 0, 0, -k_grid_half};
  CHECK(cut_cell(cell, nothing, 9, scratch) == CutResult::emptied);

  // Through corners that are already there: the diagonal of a box makes no new one.
  cell.reset_box();
  const fracture::Plane diagonal{1, 1, 0, 0};
  CHECK(cut_cell(cell, diagonal, 3, scratch) == CutResult::cut);
  CHECK(cell.corners.size() == 6);
  CHECK(cell.faces.size() == 5);
}
