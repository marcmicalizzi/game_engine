#pragma once

// The host-surface foundation (docs/subsystems/cover.md, "The host"): what both solvers — the vine
// (vine.h) and the cover (cover.h) — read of the mesh they grow over. From the host's triangles
// (`assets::GeneratorHostMesh`: a container's finest level, a glTF's import) it builds
//
//   a BVH       for the closest point on the surface, its normal and its triangle (the vine's
//               adhesion, the cover's seeding), and for occlusion rays (the crevice term, the
//               sun's self-shadow)
//   a weld      vertices at the same position are one, so the mask is smoothed across the seams a
//               cluster build or a part boundary leaves
//   exposure    per triangle and per welded vertex: up-ness, north-ness, the sun's direct light
//               with the host's own shadow and the canopy's shade, the sky the surface sees (an
//               ambient-occlusion proxy over `crevice_radius`: its complement is crevice-ness),
//               the height above the ground and the distance to water
//
// The weld, the BVH and the sky's share are `geometry`'s (domain/geometry/mesh_surface.h), which
// the shape masks read too (G335); what is the cover's own is here: which triangles hold a
// climber, their roughness, the site and the terms it adds.
//
// **Deterministic**: f64 arithmetic with IEEE `+ - * /` and `sqrt` and the deterministic sines,
// the BVH split by a total order (centroid, then index), every query visiting children in a fixed
// order and breaking ties by the lower triangle, so the same host gives the same bytes on every
// toolchain. The host is read, never written.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/assets/mesh_generator.h>
#include <domain/geometry/mesh_surface.h>

#include <schemas/cover.h>
#include <string>

namespace engine::cover {

using geometry::cross;
using geometry::dot;
using geometry::length_of;
using geometry::normalized;
using geometry::P3;
using HostHit = geometry::SurfaceHit;

// The host, welded and measured, with what the cover asks of each triangle.
struct HostSurface : geometry::MeshSurface {
  Vector<f32> roughness;  // per triangle
  Vector<u8> holds;       // per triangle
};

// False, with a sentence, for a host with no triangles or an index past its vertices.
bool make_host_surface(const assets::GeneratorHostMesh& host, HostSurface& out, std::string& error);

class HostBvh {
 public:
  void build(const HostSurface& surface);

  // The closest point of the surface to `p` within `max_distance` (strictly closer), over every
  // triangle or, with `holding_only`, over the triangles that hold a climber (read from the
  // surface at the call). False when none is that close.
  bool closest(P3 p, f64 max_distance, bool holding_only, HostHit& out) const;
  // Whether the segment from `origin` along the unit `direction` for `length` hits a triangle.
  bool occluded(P3 origin, P3 direction, f64 length) const {
    return bvh_.occluded(origin, direction, length);
  }

  u32 node_count() const noexcept { return bvh_.node_count(); }
  const geometry::SurfaceBvh& surface_bvh() const noexcept { return bvh_; }

 private:
  const HostSurface* surface_ = nullptr;
  geometry::SurfaceBvh bvh_;
};

// The exposure terms, per triangle (cover.md, "The exposure terms").
struct Exposure {
  f32 up = 0.0f;      // the normal's y, -1 (an overhang) to 1 (a top)
  f32 north = 0.0f;   // the normal along the world's north, -1 to 1
  f32 sun = 0.0f;     // direct light: max(0, n.L), 0 in the host's shadow, times 1 - canopy shade
  f32 sky = 0.0f;     // the cosine-weighted share of the hemisphere no surface hides within the
                      // crevice radius (the ground counts): 1 open, 0 a deep crevice
  f32 height = 0.0f;  // above the site's ground, metres, never below 0
  f32 water = 0.0f;   // metres to water
};

// The site's directions in the host's frame: north (unit, horizontal) and towards the light.
struct SiteFrame {
  P3 north;
  P3 light;
};
SiteFrame site_frame(const HostSite& site);

// The terms for every triangle, over a crevice radius (`CoverGrowth::crevice_radius_m`), with
// `sky_rays` directions of a fixed set. Deterministic.
void host_exposure(const HostSurface& surface, const HostBvh& bvh, const HostSite& site,
                   f64 crevice_radius, u32 sky_rays, Vector<Exposure>& out);

}  // namespace engine::cover
