#pragma once

// What a sward's near form sends the eye, summed blade by blade on the CPU (roadmap G329;
// docs/experiments/grass-law-against-blades.md), beside what the card's law (G305,
// gfx/sward_card.h) says of the same leaves. A tool of the tests' own, no GPU: a triangle's light
// by brdf_reference.h's `eval`, with the normal the resolve gives it; a picture of the triangles
// from an eye, a pixel the triangle its centre's ray meets first; and the sun's rays against the
// same triangles. Everything is in the frame of the eye, metres.

#include "brdf_reference.h"
#include "sward_card_reference.h"

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/sward_card.h>

#include <algorithm>
#include <cmath>

namespace engine::renderer::grass_blades {

namespace ref = engine::brdf_ref;
namespace leaves = engine::gfx::sward_card_reference;
using ref::Dvec3;

// One drawn triangle: its corners less the eye, its corners' normals as the vertices carry them
// (posed and placed, not flipped), and its own plane's.
struct Facet {
  Dvec3 p[3];
  Dvec3 n[3];
  Dvec3 plane;  // unit, either side
  f64 area = 0.0;
  Vec2 uv[3];
  u32 instance = 0;
  u32 level = 0;
  u32 material = 0;
};

inline Facet facet_of(const Dvec3* p, const Dvec3* n) {
  Facet f;
  for (u32 k = 0; k < 3; ++k) {
    f.p[k] = p[k];
    f.n[k] = n[k];
  }
  const Dvec3 c = ref::cross(p[1] - p[0], p[2] - p[0]);
  const f64 twice = std::sqrt(ref::dot(c, c));
  f.area = 0.5 * twice;
  f.plane = twice > 0.0 ? c * (1.0 / twice) : Dvec3{0.0, 1.0, 0.0};
  return f;
}

// **The normal the resolve shades a two-sided triangle with** (visibility_resolve.slang, "A shading
// normal that ended up behind the surface"): the corners' normals interpolated, turned over only
// where they lie behind the triangle's own plane as the eye sees it. One that leans away from the
// eye on the eye's side of the plane is left, and `eval` clamps its n.v.
inline Dvec3 shading_normal(const Facet& f, Dvec3 b, Dvec3 view, bool flat = false) {
  const Dvec3 plane = ref::dot(f.plane, view) < 0.0 ? -f.plane : f.plane;
  if (flat) return plane;
  const Dvec3 n = ref::normalize(f.n[0] * b.x + f.n[1] * b.y + f.n[2] * b.z);
  return ref::dot(n, plane) < 0.0 ? -n : n;
}

// What a surface sends the eye of a sun of one, its diffuse and its specular lobe apart (a
// dielectric: the lobe's Fresnel does not read the albedo).
struct Sent {
  Dvec3 diffuse, lobe;
};
inline Sent sent_of(const ref::Surface& s, Dvec3 sun) {
  const f64 n_dot_l = ref::dot(s.normal, sun);
  if (n_dot_l <= 0.0) return {};
  ref::Surface dark = s;
  dark.albedo = Dvec3{};
  const Dvec3 lobe = ref::eval(dark, sun) * n_dot_l;
  return {ref::eval(s, sun) * n_dot_l - lobe, lobe};
}

// A weighted sum of it.
struct Sum {
  Dvec3 diffuse, lobe;
  f64 weight = 0.0;
  void add(const Sent& s, f64 w) {
    diffuse = diffuse + s.diffuse * w;
    lobe = lobe + s.lobe * w;
    weight += w;
  }
  Dvec3 mean() const { return weight > 0.0 ? (diffuse + lobe) * (1.0 / weight) : Dvec3{}; }
};

// Three points of a triangle (the edges' middles: exact for a quadratic), each a third.
inline constexpr f64 k_middles[3][3] = {{0.5, 0.5, 0.0}, {0.0, 0.5, 0.5}, {0.5, 0.0, 0.5}};

// **Every triangle, none hiding another**: each weighted by its area toward the eye over the square
// of its distance, the solid angle it fills. `far` is the eye at infinity along `view` instead.
inline Sum sum_facets(const Vector<Facet>& facets, ref::Surface s, Dvec3 sun, bool flat = false,
                      const Dvec3* far = nullptr) {
  Sum sum;
  for (const Facet& f : facets) {
    for (const auto& m : k_middles) {
      const Dvec3 at = f.p[0] * m[0] + f.p[1] * m[1] + f.p[2] * m[2];
      const f64 d2 = far != nullptr ? 1.0 : ref::dot(at, at);
      s.view = far != nullptr ? *far : at * (-1.0 / std::sqrt(d2));
      const f64 w = f.area * std::fabs(ref::dot(f.plane, s.view)) / (3.0 * d2);
      if (!(w > 0.0)) continue;
      s.normal = shading_normal(f, Dvec3{m[0], m[1], m[2]}, s.view, flat);
      sum.add(sent_of(s, sun), w);
    }
  }
  return sum;
}

// `sward_card_direct` for a sun of one, opaque: the closed form's cosine and the lobe at its six
// leaves (sward_card.slang; the reference's `leaves` takes the same six from azimuth 0).
inline Sent law_of(const ref::Surface& s, Dvec3 up, Dvec3 sun) {
  const auto f32x3 = [](Dvec3 v) {
    return Vec3{static_cast<f32>(v.x), static_cast<f32>(v.y), static_cast<f32>(v.z)};
  };
  const gfx::SwardCard card = gfx::sward_card_of(f32x3(up), f32x3(s.view));
  const gfx::SwardCardCosines cosines = gfx::sward_card_cosines(card, f32x3(sun));
  const Dvec3 half = ref::normalize(sun + s.view);
  const f64 v_dot_h = ref::clamp01(ref::dot(s.view, half));
  const Dvec3 f = ref::diffuse_fresnel(s, ref::fresnel_of(s, v_dot_h), v_dot_h);
  Sent out;
  out.diffuse = (ref::splat(1.0) - f) * s.albedo *
                ((1.0 - s.metallic) / ref::k_pi * static_cast<f64>(cosines.reflected));
  const leaves::Sums six = leaves::leaves(s, up, sun, static_cast<f64>(gfx::k_sward_card_up),
                                          leaves::k_lobe_azimuths, 0.0, false, true);
  out.lobe = six.light * (1.0 / six.area);
  return out;
}

// ---- the picture --------------------------------------------------------------------------------

struct Pixel {
  u32 facet = ~0u;
  f64 t = 0.0;  // metres along `dir`
  Dvec3 b;      // barycentrics
  Dvec3 dir;    // unit, from the eye
};

// A pinhole at the origin: the engine's look_at and vertical field of view, a pixel's centre at
// 0.5.
struct Eye {
  Dvec3 forward, right, up;
  f64 half = 0.0;  // tan(fov_y / 2)
  u32 width = 0, height = 0;
  Dvec3 ray(f64 x, f64 y) const {
    const f64 aspect = static_cast<f64>(width) / height;
    const f64 u = (2.0 * x / width - 1.0) * half * aspect, v = (1.0 - 2.0 * y / height) * half;
    return ref::normalize(forward + right * u + up * v);
  }
};
inline Eye eye_of(Dvec3 toward, f64 fov_y, u32 width, u32 height) {
  Eye e;
  e.forward = ref::normalize(toward);
  e.right = ref::normalize(ref::cross(e.forward, Dvec3{0.0, 1.0, 0.0}));
  e.up = ref::cross(e.right, e.forward);
  e.half = std::tan(0.5 * fov_y);
  e.width = width;
  e.height = height;
  return e;
}

// The ray from `from` along `dir` against a triangle: the distance and the barycentrics, two-sided.
inline bool meet(const Facet& f, Dvec3 from, Dvec3 dir, f64& t, Dvec3& b) {
  const Dvec3 e1 = f.p[1] - f.p[0], e2 = f.p[2] - f.p[0];
  const Dvec3 h = ref::cross(dir, e2);
  const f64 det = ref::dot(e1, h);
  if (std::fabs(det) < 1e-18) return false;
  const Dvec3 s = from - f.p[0];
  const f64 u = ref::dot(s, h) / det;
  if (u < 0.0 || u > 1.0) return false;
  const Dvec3 q = ref::cross(s, e1);
  const f64 v = ref::dot(dir, q) / det;
  if (v < 0.0 || u + v > 1.0) return false;
  t = ref::dot(e2, q) / det;
  b = Dvec3{1.0 - u - v, u, v};
  return true;
}

// The pixels a facet may cover, both ends in: its corners' box a pixel wide, cut to the frame. None
// when a corner is behind the eye (no patch of the strip is there) or the box misses the frame.
struct Box {
  i32 left = 0, right = -1, top = 0, bottom = -1;
  bool none() const { return left > right || top > bottom; }
};
inline Box box_of(const Facet& f, const Eye& eye) {
  const f64 aspect = static_cast<f64>(eye.width) / eye.height;
  f64 x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
  for (const Dvec3& p : f.p) {
    const f64 z = ref::dot(p, eye.forward);
    if (z < 0.1) return {};
    const f64 x = (ref::dot(p, eye.right) / (z * eye.half * aspect) * 0.5 + 0.5) * eye.width;
    const f64 y = (0.5 - ref::dot(p, eye.up) / (z * eye.half) * 0.5) * eye.height;
    x0 = std::min(x0, x);
    x1 = std::max(x1, x);
    y0 = std::min(y0, y);
    y1 = std::max(y1, y);
  }
  Box box;
  box.left = std::max(0, static_cast<i32>(std::floor(x0 - 0.5)));
  box.right = std::min(static_cast<i32>(eye.width) - 1, static_cast<i32>(std::ceil(x1)));
  box.top = std::max(0, static_cast<i32>(std::floor(y0 - 0.5)));
  box.bottom = std::min(static_cast<i32>(eye.height) - 1, static_cast<i32>(std::ceil(y1)));
  return box;
}

// The first facet each pixel's ray meets before the ground (`ground_y`, the eye's frame), `keeps`
// the alpha test of a hit. Only the pixels that meet one come back, in row order.
//
// What is held is the union of the facets' boxes and not the frame: a strip 25 m off is a sliver of
// it, and at four times the rows the frame's pixels would be 2 GB. The walk below visits the very
// boxes the union is of, so no pixel it writes can lie outside.
template <class Keeps>
Vector<Pixel> picture(const Vector<Facet>& facets, const Eye& eye, f64 ground_y, Keeps&& keeps) {
  Vector<Pixel> out;
  Vector<Box> boxes;
  Box held_box;
  for (const Facet& f : facets) {
    const Box box = box_of(f, eye);
    boxes.push_back(box);
    if (box.none()) continue;
    if (held_box.none()) {
      held_box = box;
      continue;
    }
    held_box.left = std::min(held_box.left, box.left);
    held_box.right = std::max(held_box.right, box.right);
    held_box.top = std::min(held_box.top, box.top);
    held_box.bottom = std::max(held_box.bottom, box.bottom);
  }
  if (held_box.none()) return out;
  const u32 across = static_cast<u32>(held_box.right - held_box.left + 1);
  Vector<Pixel> window;
  window.resize(across * static_cast<u32>(held_box.bottom - held_box.top + 1));
  for (u32 i = 0; i < facets.size(); ++i) {
    const Box& box = boxes[i];
    for (i32 y = box.top; y <= box.bottom; ++y) {
      for (i32 x = box.left; x <= box.right; ++x) {
        Pixel hit;
        hit.dir = eye.ray(x + 0.5, y + 0.5);
        if (!meet(facets[i], Dvec3{}, hit.dir, hit.t, hit.b)) continue;
        if (hit.dir.y < 0.0 && hit.t > ground_y / hit.dir.y) continue;  // under the ground
        Pixel& held = window[static_cast<u32>(y - held_box.top) * across +
                             static_cast<u32>(x - held_box.left)];
        if (held.facet != ~0u && held.t <= hit.t) continue;
        if (!keeps(facets[i], hit)) continue;
        hit.facet = i;
        held = hit;
      }
    }
  }
  for (const Pixel& p : window)
    if (p.facet != ~0u) out.push_back(p);
  return out;
}

// ---- the sun's rays -----------------------------------------------------------------------------

// The facets binned on a uniform grid across the sun: every ray toward it is one point of that
// plane, so a ray asks one cell.
class SunGrid {
 public:
  SunGrid(const Vector<Facet>& facets, Dvec3 sun, f64 cell = 0.02)
      : facets_(facets), sun_(sun), cell_(cell) {
    u_ = ref::normalize(
        ref::cross(std::fabs(sun.y) < 0.9 ? Dvec3{0.0, 1.0, 0.0} : Dvec3{1.0, 0.0, 0.0}, sun));
    v_ = ref::cross(sun, u_);
    f64 hi[2] = {-1e30, -1e30};
    for (const Facet& f : facets) {
      for (const Dvec3& p : f.p) {
        lo_[0] = std::min(lo_[0], ref::dot(p, u_));
        lo_[1] = std::min(lo_[1], ref::dot(p, v_));
        hi[0] = std::max(hi[0], ref::dot(p, u_));
        hi[1] = std::max(hi[1], ref::dot(p, v_));
      }
    }
    nx_ = static_cast<u32>((hi[0] - lo_[0]) / cell_) + 1;
    ny_ = static_cast<u32>((hi[1] - lo_[1]) / cell_) + 1;
    first_.resize(nx_ * ny_ + 1, 0u);
    // Two passes: the counts, then the places.
    each([&](u32 c, u32) { ++first_[c + 1]; });
    for (u32 c = 0; c < nx_ * ny_; ++c)
      first_[c + 1] += first_[c];
    Vector<u32> at;
    for (u32 c = 0; c < nx_ * ny_; ++c)
      at.push_back(first_[c]);
    items_.resize(first_[nx_ * ny_], 0u);
    each([&](u32 c, u32 i) { items_[at[c]++] = i; });
  }

  // Whether a blade stands between `from` and the sun, past `least` metres.
  bool blocked(Dvec3 from, u32 self, f64 least) const {
    const f64 x = (ref::dot(from, u_) - lo_[0]) / cell_, y = (ref::dot(from, v_) - lo_[1]) / cell_;
    if (x < 0.0 || y < 0.0 || x >= nx_ || y >= ny_) return false;
    const u32 c = static_cast<u32>(y) * nx_ + static_cast<u32>(x);
    for (u32 k = first_[c]; k < first_[c + 1]; ++k) {
      f64 t = 0.0;
      Dvec3 b;
      if (items_[k] != self && meet(facets_[items_[k]], from, sun_, t, b) && t > least) return true;
    }
    return false;
  }

 private:
  template <class Do>
  void each(Do&& act) const {
    for (u32 i = 0; i < facets_.size(); ++i) {
      f64 a[2] = {1e30, 1e30}, z[2] = {-1e30, -1e30};
      for (const Dvec3& p : facets_[i].p) {
        const f64 at[2] = {ref::dot(p, u_), ref::dot(p, v_)};
        for (u32 k = 0; k < 2; ++k) {
          a[k] = std::min(a[k], at[k]);
          z[k] = std::max(z[k], at[k]);
        }
      }
      const u32 x1 = std::min(nx_ - 1, static_cast<u32>((z[0] - lo_[0]) / cell_));
      const u32 y1 = std::min(ny_ - 1, static_cast<u32>((z[1] - lo_[1]) / cell_));
      for (u32 y = static_cast<u32>((a[1] - lo_[1]) / cell_); y <= y1; ++y)
        for (u32 x = static_cast<u32>((a[0] - lo_[0]) / cell_); x <= x1; ++x)
          act(y * nx_ + x, i);
    }
  }

  const Vector<Facet>& facets_;
  Dvec3 sun_, u_, v_;
  f64 cell_ = 0.02;
  f64 lo_[2] = {1e30, 1e30};
  u32 nx_ = 0, ny_ = 0;
  Vector<u32> first_, items_;
};

}  // namespace engine::renderer::grass_blades
