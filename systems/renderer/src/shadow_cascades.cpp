#include <systems/renderer/shadow_cascades.h>
#include <systems/renderer/view_set.h>

#include <cmath>

namespace engine::renderer {

namespace {

struct Dvec {
  f64 x = 0.0;
  f64 y = 0.0;
  f64 z = 0.0;
};

Dvec dvec(Vec3 v) noexcept {
  return {static_cast<f64>(v.x), static_cast<f64>(v.y), static_cast<f64>(v.z)};
}

// The largest squared distance from `centre` to any of `points`.
f64 farthest(const Dvec* points, u32 count, Dvec centre) noexcept {
  f64 worst = 0.0;
  for (u32 i = 0; i < count; ++i) {
    const f64 dx = points[i].x - centre.x;
    const f64 dy = points[i].y - centre.y;
    const f64 dz = points[i].z - centre.z;
    const f64 d = dx * dx + dy * dy + dz * dz;
    worst = d > worst ? d : worst;
  }
  return worst;
}

// Up to a 64th of the radius's power of two, so float noise in the corners cannot move a
// cascade's texel size from one frame to the next.
f32 quantize_radius(f32 r) noexcept {
  if (!(r > 0.0f)) return r;
  const f32 step = std::exp2(std::floor(std::log2(r)) - 6.0f);
  return std::ceil(r / step) * step;
}

// `gfx::shadow_snap` **in the world's light space, in f64** (renderer.md, "Cascaded shadow maps"):
// the centre `center` of the frame whose eye is `eye`, put back in the world and projected on the
// light's right and up, made whole multiples of `texel` there, and the move that took expressed in
// the frame again. The grid is the world's, so a texel is the same piece of the world for as long
// as the sun stands still, wherever the eye is and whichever cell it is in. In f64 because the
// coordinates are as large as the distance from the world's origin: 1e7 texels of a centimetre
// 100 km out, where f64 still has a hundred-millionth of a texel to spare (and a float32 had 3 cm).
Vec3 snap_in_world(const gfx::ShadowLight& light, Vec3 center, f32 texel, WorldPos eye) noexcept {
  if (!(texel > 0.0f)) return center;
  const DVec3 from = (eye - WorldPos::origin()) + DVec3{center};
  const DVec3 right{light.right};
  const DVec3 up{light.up};
  const f64 t = static_cast<f64>(texel);
  const f64 x = dot(from, right);
  const f64 y = dot(from, up);
  const f64 sx = std::round(x / t) * t;
  const f64 sy = std::round(y / t) * t;
  return narrow(DVec3{center} + right * (sx - x) + up * (sy - y));
}

}  // namespace

void fit_shadow_cascades(const ViewSet& views, const Camera& camera, Vec3 towards_sun,
                         WorldPos scene_center_world, f32 scene_radius, const ShadowFit& fit,
                         ShadowCascades& out) noexcept {
  out = ShadowCascades{};
  out.resolution = fit.resolution > 0 ? fit.resolution : 1u;
  out.light = gfx::shadow_light(towards_sun);
  const u32 wanted = fit.cascades < 1                            ? 1u
                     : fit.cascades > gfx::k_max_shadow_cascades ? gfx::k_max_shadow_cascades
                                                                 : fit.cascades;
  // The frame's space: the eye at the origin (ADR-0053). The scene's centre is measured from it in
  // f64 and rounded once; everything below is relative to the eye.
  const Vec3 eye{};
  const Vec3 forward = camera_forward(camera);
  const Vec3 scene_center = relative(scene_center_world, camera.position);
  const f32 to_center = length(scene_center - eye);
  const f32 far = fit.distance > 0.0f ? fit.distance : to_center + scene_radius;

  // Each view's frame and its frustum as tangents at unit distance, exactly as ViewSet::update
  // builds its matrices: the head's forward turned by the view's yaw about the head's up.
  const Vec3 world_up{0.0f, 1.0f, 0.0f};
  Vec3 head_right = normalize(cross(forward, world_up));
  Vec3 head_up = cross(head_right, forward);
  // A camera's roll (T239) turns the head frame about the line of sight, as ViewSet::update does.
  const bool rolled = camera.roll != 0.0f;
  if (rolled) {
    const f32 c = std::cos(camera.roll);
    const f32 s = std::sin(camera.roll);
    const Vec3 r0 = head_right;
    head_right = r0 * c - head_up * s;
    head_up = head_up * c + r0 * s;
  }
  struct ViewFrame {
    Vec3 forward, right, up;
    f32 left, right_tan, bottom, top;
  };
  ViewFrame frames[k_max_views];
  const u32 view_count = views.size() < k_max_views ? views.size() : k_max_views;
  for (u32 v = 0; v < view_count; ++v) {
    const View& view = views[v];
    ViewFrame& f = frames[v];
    f.forward = view.yaw == 0.0f
                    ? forward
                    : normalize(forward * std::cos(view.yaw) + head_right * std::sin(view.yaw));
    f.right = normalize(cross(f.forward, view.yaw == 0.0f && !rolled ? world_up : head_up));
    f.up = cross(f.right, f.forward);
    if (view.symmetric) {
      const f32 ty = std::tan(camera.fov_y * 0.5f);
      f.left = -ty * view.aspect;
      f.right_tan = ty * view.aspect;
      f.bottom = -ty;
      f.top = ty;
    } else {
      f.left = view.left;
      f.right_tan = view.right;
      f.bottom = view.bottom;
      f.top = view.top;
    }
  }

  // Where geometry can begin: the scene's near side, or the camera's near plane when the camera is
  // inside the bounds. The first slice starts there, and the splits are logarithmic from it —
  // but never from under a thousandth of the distance, which is what a camera standing inside a
  // terrain would otherwise spend its first cascade on.
  f32 first = to_center - scene_radius;
  first = first > camera.znear ? first : camera.znear;
  // Ground laid round the eye begins at its feet, however far off the scene's bounds are (R436).
  const f32 ground = fit.ground_reach_m;
  if (ground > 0.0f) first = camera.znear;
  // **Where the maps begin** (`ShadowFit::begin_distance`, the hybrid's ray distance): a point at
  // least that far from the eye is, in a view whose widest corner ray has secant s, at least
  // that distance over s deep along the view's axis; the smallest over the views is where the
  // first slice starts, so every receiver that reads the maps is in one.
  if (fit.begin_distance > 0.0f && view_count > 0) {
    f32 begin = fit.begin_distance;
    for (u32 v = 0; v < view_count; ++v) {
      const ViewFrame& f = frames[v];
      const f32 tx = std::fabs(f.left) > std::fabs(f.right_tan) ? f.left : f.right_tan;
      const f32 ty = std::fabs(f.bottom) > std::fabs(f.top) ? f.bottom : f.top;
      const f32 depth = fit.begin_distance / std::sqrt(1.0f + tx * tx + ty * ty);
      begin = depth < begin ? depth : begin;
    }
    first = begin > first ? begin : first;
  }
  if (!(first < far)) first = far * 0.5f;
  f32 near = first > far * k_shadow_near_ratio ? first : far * k_shadow_near_ratio;
  if (!(near < far)) near = far * 0.5f;
  out.splits[0] = first < near ? first : near;
  for (u32 i = 1; i <= wanted; ++i) {
    out.splits[i] = near * std::pow(far / near, static_cast<f32>(i) / static_cast<f32>(wanted));
  }
  out.splits[wanted] = far;

  const Dvec d_eye = dvec(eye);
  const Dvec d_forward = dvec(forward);
  for (u32 c = 0; c < wanted; ++c) {
    // The slice's corners in every view.
    Dvec corners[k_max_views * 8];
    u32 count = 0;
    for (u32 v = 0; v < view_count; ++v) {
      const ViewFrame& f = frames[v];
      for (u32 end = 0; end < 2; ++end) {
        const f32 d = out.splits[c + end];
        for (u32 k = 0; k < 4; ++k) {
          const f32 tx = (k & 1) != 0 ? f.right_tan : f.left;
          const f32 ty = (k & 2) != 0 ? f.top : f.bottom;
          corners[count++] = dvec(eye + f.forward * d + f.right * (tx * d) + f.up * (ty * d));
        }
      }
    }
    // The smallest sphere centred on the forward axis that holds them: the farthest corner's
    // distance is convex along the axis, so a ternary search over the corners' own span finds it.
    f64 lo = 1.0e300;
    f64 hi = -1.0e300;
    for (u32 i = 0; i < count; ++i) {
      const f64 t = (corners[i].x - d_eye.x) * d_forward.x +
                    (corners[i].y - d_eye.y) * d_forward.y + (corners[i].z - d_eye.z) * d_forward.z;
      lo = t < lo ? t : lo;
      hi = t > hi ? t : hi;
    }
    auto at = [&](f64 t) {
      return Dvec{d_eye.x + d_forward.x * t, d_eye.y + d_forward.y * t, d_eye.z + d_forward.z * t};
    };
    for (u32 iteration = 0; iteration < 80; ++iteration) {
      const f64 a = lo + (hi - lo) / 3.0;
      const f64 b = hi - (hi - lo) / 3.0;
      if (farthest(corners, count, at(a)) <= farthest(corners, count, at(b))) {
        hi = b;
      } else {
        lo = a;
      }
    }
    const f64 t = 0.5 * (lo + hi);
    const Dvec centre = at(t);
    Vec3 center{static_cast<f32>(centre.x), static_cast<f32>(centre.y), static_cast<f32>(centre.z)};
    f32 radius = quantize_radius(static_cast<f32>(std::sqrt(farthest(corners, count, centre))));
    // A sphere that would hold the whole scene is replaced by the scene's own bounds, which are
    // smaller and hold every receiver there is, so this cascade is the last one — unless ground is
    // drawn past those bounds, which they do not hold.
    const bool whole_scene = length(center - scene_center) + scene_radius <= radius &&
                             !(ground > 0.0f && to_center + ground > scene_radius);
    if (whole_scene) {
      center = scene_center;
      radius = quantize_radius(scene_radius);
    }
    if (!(radius > 0.0f)) radius = 1.0e-3f;  // a scene of one point still gets a cascade
    const f32 texel = 2.0f * radius / static_cast<f32>(out.resolution);
    center = snap_in_world(out.light, center, texel, camera.position);
    // Every caster between the light and the sphere: to the far side of the scene towards the
    // light, and at least the sphere's own radius. A thousandth more so that a caster exactly on
    // the bounds is inside the depth range rather than on its clipping edge.
    f32 beyond = dot(scene_center - center, out.light.direction) + scene_radius;
    if (ground > 0.0f) {
      // The far side of the ground's own ball about the eye, whichever is farther (R436).
      const f32 ground_far = dot(eye - center, out.light.direction) + ground;
      beyond = ground_far > beyond ? ground_far : beyond;
    }
    const f32 towards = (beyond > radius ? beyond : radius) * 1.001f;
    out.cascades[c] = gfx::make_shadow_cascade(out.light, center, radius, towards, out.resolution,
                                               k_shadow_bias_texels);
    out.centers[c] = center;
    out.radii[c] = radius;
    out.scene_bounds[c] = whole_scene;
    out.count = c + 1;
    if (whole_scene) {
      out.splits[c + 1] = far;
      break;
    }
  }
}

void shadow_map_params(const ShadowCascades& cascades, u32 texture, u32 tiles, u32 sampler,
                       gfx::ShadowMapParams& out) noexcept {
  out = gfx::ShadowMapParams{};
  for (u32 c = 0; c < cascades.count && c < gfx::k_max_shadow_cascades; ++c)
    out.cascades[c] = cascades.cascades[c];
  out.light_right = Vec4{cascades.light.right, 0.0f};
  out.light_up = Vec4{cascades.light.up, 0.0f};
  out.light_dir = Vec4{cascades.light.direction, 0.0f};
  out.cascade_count = cascades.count;
  out.resolution = cascades.resolution;
  out.texture = texture;
  out.sampler = sampler;
  out.max_slope = k_shadow_max_slope;
  out.normal_offset = k_shadow_normal_offset_texels;
  out.tiles = tiles > cascades.count ? tiles : cascades.count;
}

namespace {

// Every triangle of `cluster` with an area turns its counter-clockwise face above the horizon; a
// triangle with none (all three corners on a line) faces nowhere and is passed over.
bool triangles_face_sky(const geometry::ClusterMesh& mesh, const geometry::ClusterDesc& cluster) {
  if (u64{cluster.triangle_offset} + cluster.triangle_count > mesh.triangles.size()) return false;
  for (u32 t = 0; t < cluster.triangle_count; ++t) {
    const u32 packed = mesh.triangles[cluster.triangle_offset + t];
    const u32 local[3] = {packed & 0xffu, (packed >> 8) & 0xffu, (packed >> 16) & 0xffu};
    Dvec p[3];
    for (u32 k = 0; k < 3; ++k) {
      const u64 v = u64{cluster.vertex_offset} + local[k];
      if (local[k] >= cluster.vertex_count || v >= mesh.vertices.size()) return false;
      p[k] = dvec(mesh.vertices[static_cast<u32>(v)]);
    }
    const Dvec e1{p[1].x - p[0].x, p[1].y - p[0].y, p[1].z - p[0].z};
    const Dvec e2{p[2].x - p[0].x, p[2].y - p[0].y, p[2].z - p[0].z};
    const Dvec n{e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x};
    if (n.x == 0.0 && n.y == 0.0 && n.z == 0.0) continue;
    if (!(n.y > 0.0)) return false;
  }
  return true;
}

}  // namespace

u32 sky_facing_meshes(const geometry::ClusterMesh& mesh,
                      std::span<const geometry::ClusterMeshPart> parts, Vector<u32>& out) {
  out.clear();
  out.resize(static_cast<u32>(parts.size()), 0u);
  u32 count = 0;
  for (u32 m = 0; m < out.size(); ++m) {
    const geometry::ClusterMeshPart& part = parts[m];
    const u64 first = u64{part.first_cluster} + part.first_leaf_cluster;
    if (part.leaf_cluster_count == 0 || first + part.leaf_cluster_count > mesh.clusters.size())
      continue;
    bool sky = true;
    for (u32 i = 0; i < part.leaf_cluster_count && sky; ++i) {
      const geometry::ClusterDesc& cluster = mesh.clusters[static_cast<u32>(first) + i];
      // The cone first: within its half-angle of the axis is above the horizon everywhere when
      // a.y > c |a|, for c >= 0 a.y > 0 and a.y^2 > c^2 |a|^2, in f64 so the squares are exact for
      // snorm8 values. A cone says nothing when there is none (two-sided, too spread, a sliver the
      // grid turned over) and is a bound, not the answer, when it reaches past the horizon: then
      // the triangles themselves.
      const geometry::NormalCone cone = geometry::decode_cone(cluster.cone);
      const f64 x = static_cast<f64>(cone.axis.x);
      const f64 y = static_cast<f64>(cone.axis.y);
      const f64 z = static_cast<f64>(cone.axis.z);
      const f64 c = static_cast<f64>(cone.cutoff);
      sky = (cone.cutoff < 1.0f && y > 0.0 &&
             (c <= 0.0 || y * y > c * c * (x * x + y * y + z * z))) ||
            triangles_face_sky(mesh, cluster);
    }
    out[m] = sky ? 1u : 0u;
    count += sky ? 1u : 0u;
  }
  return count;
}

}  // namespace engine::renderer
