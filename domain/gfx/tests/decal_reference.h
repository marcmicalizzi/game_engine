#pragma once

// The CPU mirror of domain/gfx/shaders/decal.slang in double precision (roadmap R467;
// docs/subsystems/renderer.md, "Projected decals"): where a point is in a decal's box, the fade by
// the surface's facing, the frame its normal map stands in, and the blend of one decal over a
// surface. The renderer's cases write a material with the product this gives and hold the picture
// of the decal to the picture of that material, so the blend is pinned by a second implementation.
// Changing decal.slang means changing this file in the same commit.

#include "brdf_reference.h"

#include <cmath>

namespace engine::decal_ref {

using brdf_ref::Dvec3;

// A decal's box: its centre, its unit axes, its whole extents, and the two angles its fade runs
// between, from its +y.
struct Box {
  Dvec3 centre;
  Dvec3 axis[3] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
  Dvec3 size{1.0, 1.0, 1.0};
  double opacity = 1.0;
  double fade_start_deg = 60.0;
  double fade_end_deg = 80.0;
};

// What the decal's material gives at the point: the image's alpha is its shape (1 with no image),
// and `normal` the normal its map gives in `frame_of`, read only with `has_normal`.
struct Layer {
  Dvec3 albedo;
  double roughness = 1.0;
  double metallic = 0.0;
  double alpha = 1.0;
  bool has_normal = false;
  Dvec3 normal;
};

struct Surface {
  Dvec3 albedo;
  double roughness = 1.0;
  double metallic = 0.0;
  Dvec3 normal;
  double normal_filter = 0.0;  // the share of the geometric roughness filter it takes
};

// The point in the box, whose faces are at -0.5 and 0.5.
inline Dvec3 in_box(const Box& box, Dvec3 p) {
  const Dvec3 d = p - box.centre;
  return {brdf_ref::dot(box.axis[0], d) / box.size.x, brdf_ref::dot(box.axis[1], d) / box.size.y,
          brdf_ref::dot(box.axis[2], d) / box.size.z};
}
inline bool inside(Dvec3 q) {
  return std::fabs(q.x) <= 0.5 && std::fabs(q.y) <= 0.5 && std::fabs(q.z) <= 0.5;
}

// 1 for a surface facing the box's +y within the start angle, 0 past the end one, a smooth step of
// the cosine between.
inline double facing_fade(const Box& box, Dvec3 facing) {
  const double to_rad = brdf_ref::k_pi / 180.0;
  const double full = std::cos(box.fade_start_deg * to_rad);
  const double none = std::cos(box.fade_end_deg * to_rad);
  const double t = brdf_ref::clamp01((brdf_ref::dot(facing, box.axis[1]) - none) / (full - none));
  return t * t * (3.0 - 2.0 * t);
}

// The frame a decal's normal map stands in on a surface facing `facing`: the tangent the box's +x
// laid in the surface's plane, the bitangent the way up the image. False where the surface stands
// across the image's width and there is none.
inline bool frame_of(const Box& box, Dvec3 facing, Dvec3& tangent, Dvec3& bitangent) {
  const Dvec3 along = box.axis[0] - facing * brdf_ref::dot(facing, box.axis[0]);
  if (brdf_ref::dot(along, along) <= 1e-6) return false;
  tangent = brdf_ref::normalize(along);
  bitangent = brdf_ref::cross(facing, tangent);
  return true;
}

// `box` with `layer` over `s` at `p`, on a surface facing `facing`: `s` unchanged outside the box.
inline Surface over(const Box& box, const Layer& layer, bool layer_filter, Dvec3 p, Dvec3 facing,
                    Surface s) {
  if (!inside(in_box(box, p))) return s;
  const double cover = brdf_ref::clamp01(layer.alpha * box.opacity * facing_fade(box, facing));
  if (cover <= 0.0) return s;
  s.albedo = brdf_ref::lerp(s.albedo, layer.albedo, cover);
  s.roughness += (layer.roughness - s.roughness) * cover;
  s.metallic += (layer.metallic - s.metallic) * cover;
  s.normal_filter += ((layer_filter ? 1.0 : 0.0) - s.normal_filter) * cover;
  if (layer.has_normal)
    s.normal = brdf_ref::normalize(brdf_ref::lerp(s.normal, layer.normal, cover));
  return s;
}

}  // namespace engine::decal_ref
