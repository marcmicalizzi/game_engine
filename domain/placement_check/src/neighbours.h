#pragma once

// Every pair of upright bounds that meet, each once, at a cost bounded by the bounds and the pairs
// (docs/subsystems/placement_check.md, "The search for neighbours"; roadmap G319).
//
// The bounds are halved again and again by where they begin, along the axis that parts them best,
// and across each cut the two halves are matched one axis at a time. It is a tree walked while it
// is built and never kept: a check asks it once. The bounds are moved about in the caller's own
// array, and nothing is allocated.

#include <core/base/types.h>

#include <algorithm>
#include <initializer_list>
#include <type_traits>

namespace engine::placement_check {

// A box's upright bounds and whose they are. What a caller lets two bounds be apart and still meet
// is in `hi` already. `lo` is never past `hi` and all six are finite. 56 bytes, 8-aligned
// (tests/size_table.cpp).
struct UprightBounds {
  f64 lo[3]{};
  f64 hi[3]{};
  u32 solid = 0;
};

// What a search cost. A function of the bounds alone, whatever order they came in.
struct NeighbourCost {
  u64 swept = 0;  // pairs brought together: compared, or known to meet without it
  u64 met = 0;    // those of them that meet, each handed over once
};

// Bounds that touch meet.
inline bool meet(const UprightBounds& a, const UprightBounds& b) noexcept {
  return a.lo[0] <= b.hi[0] && b.lo[0] <= a.hi[0] && a.lo[1] <= b.hi[1] && b.lo[1] <= a.hi[1] &&
         a.lo[2] <= b.hi[2] && b.lo[2] <= a.hi[2];
}

// So few bounds, or so few on one side of a match, are compared each with each, since a cut of them
// would cost more than it spares. A choice among near equals: half and twice as many cost within a
// fifth of it, and four times as many up to four tenths more (placement_check.md, "Performance
// notes"). The pinned counts of pairs move with it.
inline constexpr usize k_few_bounds = 16;

template <class Visit>
class NeighbourSearch {
 public:
  explicit NeighbourSearch(Visit& visit) noexcept : visit_(visit) {}

  // Hands `visit(a, b)` the `solid`s of every pair of [first, last) that meets, once, in no order a
  // caller may rely on, and leaves the bounds in another order.
  NeighbourCost run(UprightBounds* first, UprightBounds* last) {
    cost_ = NeighbourCost{};
    among(Range{first, last});
    return cost_;
  }

 private:
  static constexpr u32 k_no_axis = 3;

  struct Range {
    UprightBounds* first = nullptr;
    UprightBounds* last = nullptr;
    bool empty() const noexcept { return first == last; }
    usize count() const noexcept { return static_cast<usize>(last - first); }
  };

  struct Span {
    f64 least = 0.0;
    f64 most = 0.0;
  };

  // Where the first and the last of them begin. There is one at the least.
  static Span begins(Range set, u32 axis) noexcept {
    Span span{set.first->lo[axis], set.first->lo[axis]};
    for (const UprightBounds* it = set.first; it != set.last; ++it) {
      span.least = std::min(span.least, it->lo[axis]);
      span.most = std::max(span.most, it->lo[axis]);
    }
    return span;
  }

  // The axis they begin along the furthest for the longest of them, which a cut parts them along
  // with the fewest reaching over it; `k_no_axis` where all begin at one place. The longest and not
  // the mean, because a sum of floats depends on the order it is taken in and the cost must not.
  static u32 axis_to_cut(Range set) noexcept {
    u32 best = k_no_axis;
    f64 best_spread = 0.0;
    f64 best_longest = 0.0;
    for (const u32 axis : {0u, 2u, 1u}) {
      const Span span = begins(set, axis);
      const f64 spread = span.most - span.least;
      if (!(spread > 0.0)) continue;
      f64 longest = 0.0;
      for (const UprightBounds* it = set.first; it != set.last; ++it)
        longest = std::max(longest, it->hi[axis] - it->lo[axis]);
      if (best == k_no_axis || spread * best_longest > best_spread * longest) {
        best = axis;
        best_spread = spread;
        best_longest = longest;
      }
    }
    return best;
  }

  // Cuts them by where they begin: every one before the cut begins before every one from it on, and
  // there is one on either side at the least. They must not all begin at one place. The cut is at
  // the middle one's place, or, when nothing begins before that, just past it. So a side that holds
  // more than half of them has lost the crowd that shared the middle's place, or is that crowd,
  // which no cut along this axis meets again: the depth stays within a few of the logarithm.
  static UprightBounds* cut(Range set, u32 axis) noexcept {
    UprightBounds* middle = set.first + set.count() / 2u;
    std::nth_element(
        set.first, middle, set.last,
        [axis](const UprightBounds& a, const UprightBounds& b) { return a.lo[axis] < b.lo[axis]; });
    const f64 at = middle->lo[axis];
    UprightBounds* above = std::partition(
        set.first, middle, [axis, at](const UprightBounds& b) { return b.lo[axis] < at; });
    if (above != set.first) return above;
    return std::partition(middle, set.last,
                          [axis, at](const UprightBounds& b) { return b.lo[axis] <= at; });
  }

  void hand_over(const UprightBounds& a, const UprightBounds& b) {
    ++cost_.met;
    visit_(a.solid, b.solid);
  }

  // Every pair within a set.
  void among(Range set) {
    while (set.count() > k_few_bounds) {
      const u32 axis = axis_to_cut(set);
      if (axis == k_no_axis) break;  // all begin at one place, so all of them meet there
      UprightBounds* const at = cut(set, axis);
      const Range below{set.first, at};
      const Range above{at, set.last};
      match<false>(below, above, axis, 2u);
      // Into the smaller and on with the larger, so that the calls are never deeper than a
      // logarithm.
      const bool below_is_smaller = below.count() < above.count();
      among(below_is_smaller ? below : above);
      set = below_is_smaller ? above : below;
    }
    for (const UprightBounds* a = set.first; a != set.last; ++a) {
      for (const UprightBounds* b = a + 1; b != set.last; ++b) {
        ++cost_.swept;
        if (meet(*a, *b)) hand_over(*a, *b);
      }
    }
  }

  // Whether `b` has begun at `place` along an axis. `Past`: before it, and not at it.
  template <bool Past>
  static bool has_begun(const UprightBounds& b, u32 axis, f64 place) noexcept {
    if constexpr (Past) {
      return b.lo[axis] < place;
    } else {
      return b.lo[axis] <= place;
    }
  }

  template <bool Past>
  static bool holds(const UprightBounds& b, u32 axis, f64 place) noexcept {
    return has_begun<Past>(b, axis, place) && place <= b.hi[axis];
  }

  // Every pair of an `a` and a `b` that meets and whose `b` begins within `a` along `axis`. `after`
  // is how many axes come after this one; along the ones before it every pair here is known to
  // meet. Two that meet along an axis are one of two things and never both: the second begins
  // within the first, or the first begins within the second and past its beginning. So a match
  // along the next axis is this one asked both ways, and no pair is met twice.
  template <bool Past>
  void match(Range a, Range b, u32 axis, u32 after) {
    while (!a.empty() && !b.empty()) {
      // The ones of `a` that reach where any of `b` begins, then the ones of `b` that begin where
      // any of those is.
      const Span begun = begins(b, axis);
      a.last = std::partition(a.first, a.last, [axis, begun](const UprightBounds& one) {
        return begun.least <= one.hi[axis] && has_begun<Past>(one, axis, begun.most);
      });
      if (a.empty()) return;
      f64 from = a.first->lo[axis];
      f64 to = a.first->hi[axis];
      for (const UprightBounds* it = a.first; it != a.last; ++it) {
        from = std::min(from, it->lo[axis]);
        to = std::max(to, it->hi[axis]);
      }
      b.last = std::partition(b.first, b.last, [axis, from, to](const UprightBounds& one) {
        return from <= one.lo[axis] && one.lo[axis] <= to;
      });
      if (b.empty()) return;

      if (std::min(a.count(), b.count()) <= k_few_bounds) {
        cost_.swept += static_cast<u64>(a.count()) * b.count();
        for (const UprightBounds* one = a.first; one != a.last; ++one) {
          for (const UprightBounds* two = b.first; two != b.last; ++two) {
            if (holds<Past>(*one, axis, two->lo[axis]) && meet(*one, *two)) hand_over(*one, *two);
          }
        }
        return;
      }

      // The ones of `a` that hold every beginning left in `b` are done with this axis. Each of the
      // others ends or begins among them, which it does on two sides of a cut at the most: that is
      // what bounds the whole.
      const Span left = begins(b, axis);
      UprightBounds* const held =
          std::partition(a.first, a.last, [axis, left](const UprightBounds& one) {
            return holds<Past>(one, axis, left.least) && holds<Past>(one, axis, left.most);
          });
      match_next(Range{a.first, held}, b, axis, after);
      // Where `b` begins at one place, an `a` that does not hold it holds none.
      if (!(left.least < left.most)) return;
      a.first = held;
      if (a.empty()) return;
      UprightBounds* const at = cut(b, axis);
      match<Past>(a, Range{b.first, at}, axis, after);
      b.first = at;
    }
  }

  // Every pair of an `a` and a `b` that meets, where all of them are known to along the axes up to
  // `axis`.
  void match_next(Range a, Range b, u32 axis, u32 after) {
    if (a.empty() || b.empty()) return;
    if (after == 0u) {
      cost_.swept += static_cast<u64>(a.count()) * b.count();
      for (const UprightBounds* one = a.first; one != a.last; ++one) {
        for (const UprightBounds* two = b.first; two != b.last; ++two)
          hand_over(*one, *two);
      }
      return;
    }
    const u32 next = (axis + 1u) % 3u;
    match<false>(a, b, next, after - 1u);
    match<true>(b, a, next, after - 1u);
  }

  Visit& visit_;
  NeighbourCost cost_{};
};

// Hands `visit(a, b)` every pair of [first, last) that meets, once. The bounds are left in another
// order.
template <class Visit>
NeighbourCost meeting_pairs(UprightBounds* first, UprightBounds* last, Visit&& visit) {
  NeighbourSearch<std::remove_reference_t<Visit>> search(visit);
  return search.run(first, last);
}

}  // namespace engine::placement_check
