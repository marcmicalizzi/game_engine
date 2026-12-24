#pragma once

// A 192-bit two's complement integer: just enough to decide, without rounding, on which side of a
// plane a corner of a chunk lies (docs/subsystems/fracture.md, "Exact by integers").
//
// Portable on purpose: no compiler's 128-bit type and no intrinsic, so MSVC, GCC and Clang run the
// same operations. The bit budget is the reason for the width. With coordinates of at most 2^17
// units and a metric of at most 2^12:
//
//   a facet's plane    |a|,|b|,|c| <= 2^36, |d| <= 2^54   (a unit normal scaled to 2^36)
//   a bisector's       |a|,|b|,|c| <= 2^31, |d| <= 2^48
//   a corner           |w| < 2^111, |x|,|y|,|z| < 2^129   (Cramer's rule on three planes)
//   a side             a*x + b*y + c*z - d*w  < 2^167     (the largest thing ever formed)
//
// so 192 bits hold every value with 24 to spare. `core/math` has no such type because nothing else
// asks for one; it moves there with the second reader.

#include <core/base/types.h>

namespace engine::fracture {

struct Wide {
  u64 limb[3] = {0, 0, 0};  // least significant first
};

namespace wide_detail {

// 64 x 64 -> 128 by halves.
constexpr void mul_64(u64 a, u64 b, u64& lo, u64& hi) noexcept {
  const u64 a0 = a & 0xffffffffull;
  const u64 a1 = a >> 32;
  const u64 b0 = b & 0xffffffffull;
  const u64 b1 = b >> 32;
  const u64 p00 = a0 * b0;
  const u64 p01 = a0 * b1;
  const u64 p10 = a1 * b0;
  const u64 p11 = a1 * b1;
  const u64 mid = (p00 >> 32) + (p01 & 0xffffffffull) + (p10 & 0xffffffffull);
  lo = (p00 & 0xffffffffull) | (mid << 32);
  hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

}  // namespace wide_detail

constexpr Wide to_wide(i64 v) noexcept {
  const u64 fill = v < 0 ? ~0ull : 0ull;
  return Wide{{static_cast<u64>(v), fill, fill}};
}

constexpr Wide operator+(const Wide& a, const Wide& b) noexcept {
  Wide r;
  u64 carry = 0;
  for (u32 i = 0; i < 3; ++i) {
    const u64 s = a.limb[i] + b.limb[i];
    const u64 t = s + carry;
    carry = (s < a.limb[i] || t < s) ? 1u : 0u;
    r.limb[i] = t;
  }
  return r;
}

constexpr Wide negated(const Wide& a) noexcept {
  return Wide{{~a.limb[0], ~a.limb[1], ~a.limb[2]}} + Wide{{1, 0, 0}};
}

constexpr Wide operator-(const Wide& a, const Wide& b) noexcept { return a + negated(b); }

// Modulo 2^192, which is the signed product whenever that fits (the budget above).
constexpr Wide operator*(const Wide& a, i64 b) noexcept {
  const u64 m = b < 0 ? 0ull - static_cast<u64>(b) : static_cast<u64>(b);
  Wide r;
  u64 carry = 0;
  for (u32 i = 0; i < 3; ++i) {
    u64 lo = 0;
    u64 hi = 0;
    wide_detail::mul_64(a.limb[i], m, lo, hi);
    const u64 s = lo + carry;
    r.limb[i] = s;
    carry = hi + (s < lo ? 1u : 0u);
  }
  return b < 0 ? negated(r) : r;
}

constexpr Wide shifted_left(const Wide& a, u32 bits) noexcept {  // bits < 64
  if (bits == 0) return a;
  return Wide{{a.limb[0] << bits, (a.limb[1] << bits) | (a.limb[0] >> (64 - bits)),
               (a.limb[2] << bits) | (a.limb[1] >> (64 - bits))}};
}

constexpr i32 sign_of(const Wide& a) noexcept {
  if ((a.limb[2] >> 63) != 0) return -1;
  return (a.limb[0] | a.limb[1] | a.limb[2]) != 0 ? 1 : 0;
}

// Within a few units of the last place; used for filters and for volumes, never for a side.
constexpr f64 to_f64(const Wide& a) noexcept {
  constexpr f64 k_two_64 = 18446744073709551616.0;
  const bool minus = sign_of(a) < 0;
  const Wide m = minus ? negated(a) : a;
  const f64 v = (static_cast<f64>(m.limb[2]) * k_two_64 + static_cast<f64>(m.limb[1])) * k_two_64 +
                static_cast<f64>(m.limb[0]);
  return minus ? -v : v;
}

// a1 (b2 c3 - b3 c2) - b1 (a2 c3 - a3 c2) + c1 (a2 b3 - a3 b2).
constexpr Wide determinant(i64 a1, i64 b1, i64 c1, i64 a2, i64 b2, i64 c2, i64 a3, i64 b3,
                           i64 c3) noexcept {
  const Wide m1 = to_wide(b2) * c3 - to_wide(b3) * c2;
  const Wide m2 = to_wide(a2) * c3 - to_wide(a3) * c2;
  const Wide m3 = to_wide(a2) * b3 - to_wide(a3) * b2;
  return m1 * a1 - m2 * b1 + m3 * c1;
}

// floor(n * 8 / w + 1/2), for w > 0 and |n / w| <= 2^18: a coordinate on the eighth-unit lattice,
// rounded half up. The quotient is a function of the rational n / w and of nothing else, so two
// chunks that reach one corner through different planes round it to the same integer.
constexpr i32 round_eighths(const Wide& n, const Wide& w) noexcept {
  constexpr u32 k_bias_bits = 22;
  const Wide divisor = shifted_left(w, 1);
  Wide rest = shifted_left(n, 4) + w + shifted_left(divisor, k_bias_bits);  // now not negative
  u32 q = 0;
  for (u32 bit = k_bias_bits + 1; bit != 0xffffffffu; --bit) {
    const Wide next = rest - shifted_left(divisor, bit);
    if (sign_of(next) >= 0) {
      rest = next;
      q |= 1u << bit;
    }
  }
  return static_cast<i32>(q) - (1 << k_bias_bits);
}

}  // namespace engine::fracture
