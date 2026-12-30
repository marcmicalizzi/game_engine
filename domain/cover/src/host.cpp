// The host-surface foundation (host.h): the host over geometry's surface, and the exposure terms.
#include <core/math/deterministic.h>
#include <domain/cover/host.h>

#include <span>

namespace engine::cover {

namespace {

constexpr f64 k_pi = 3.14159265358979323846;

}  // namespace

bool make_host_surface(const assets::GeneratorHostMesh& host, HostSurface& out,
                       std::string& error) {
  out = HostSurface{};
  if (!geometry::make_mesh_surface(
          std::span<const Vec3>(host.positions.data(), host.positions.size()),
          std::span<const u32>(host.indices.data(), host.indices.size()), "the host", out, error))
    return false;
  const u32 triangles = out.triangle_count();
  out.roughness.resize(triangles, 1.0f);
  out.holds.resize(triangles, 1u);
  for (u32 t = 0; t < triangles; ++t) {
    if (t < host.roughness.size()) out.roughness[t] = host.roughness[t];
    if (t < host.holds.size()) out.holds[t] = host.holds[t];
  }
  return true;
}

void HostBvh::build(const HostSurface& surface) {
  surface_ = &surface;
  bvh_.build(surface);
}

bool HostBvh::closest(P3 p, f64 max_distance, bool holding_only, HostHit& out) const {
  if (surface_ == nullptr) return false;
  std::span<const u8> allowed;
  if (holding_only)
    allowed = std::span<const u8>(surface_->holds.data(), surface_->holds.size());
  return bvh_.closest(p, max_distance, allowed, out);
}

SiteFrame site_frame(const HostSite& site) {
  // The world's north is -z and east +x (sky.md); the host's instance is turned by `yaw_deg` about
  // +y, so a world direction w is R(-yaw) w in the host's frame.
  const f64 yaw = static_cast<f64>(site.yaw_deg) * (k_pi / 180.0);
  const f64 cy = det::cos(yaw);
  const f64 sy = det::sin(yaw);
  const auto to_host = [&](P3 w) { return P3{w.x * cy - w.z * sy, w.y, w.x * sy + w.z * cy}; };
  const f64 az = static_cast<f64>(site.light_azimuth_deg) * (k_pi / 180.0);
  const f64 el = static_cast<f64>(site.light_elevation_deg) * (k_pi / 180.0);
  const P3 light_world{det::sin(az) * det::cos(el), det::sin(el), -det::cos(az) * det::cos(el)};
  SiteFrame frame;
  frame.north = normalized(to_host(P3{0.0, 0.0, -1.0}));
  frame.light = normalized(to_host(light_world));
  return frame;
}

void host_exposure(const HostSurface& surface, const HostBvh& bvh, const HostSite& site,
                   f64 crevice_radius, u32 sky_rays, Vector<Exposure>& out) {
  const u32 triangles = surface.triangle_count();
  out.clear();
  out.resize(triangles);
  const SiteFrame frame = site_frame(site);
  // The sky's fixed directions and its share, geometry's (mesh_surface.h, "openness").
  Vector<P3> directions;
  geometry::openness_directions(sky_rays, directions);
  const std::span<const P3> sky(directions.data(), directions.size());
  const f64 extent = length_of(surface.hi - surface.lo);
  const f64 sun_reach = extent * 2.0 + 1.0;
  const f64 eps = geometry::openness_lift(surface);
  const f64 ground = static_cast<f64>(site.ground_y_m);
  const f64 shade = static_cast<f64>(site.canopy_shade);
  for (u32 t = 0; t < triangles; ++t) {
    const P3 n = surface.face_normal[t];
    const P3 o = surface.centroid(t) + n * eps;
    Exposure& e = out[t];
    e.up = static_cast<f32>(n.y);
    e.north = static_cast<f32>(dot(n, frame.north));
    e.height = static_cast<f32>(o.y - ground > 0.0 ? o.y - ground : 0.0);
    e.water = site.water_distance_m;
    const f64 facing = dot(n, frame.light);
    f64 sun = 0.0;
    if (facing > 0.0 && !bvh.occluded(o, frame.light, sun_reach)) sun = facing;
    e.sun = static_cast<f32>(sun * (1.0 - shade));
    e.sky = static_cast<f32>(
        geometry::openness_at(bvh.surface_bvh(), sky, o, n, crevice_radius, ground));
  }
}

}  // namespace engine::cover
