#include <domain/gfx/view_ray.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/view_set.h>

#include <cmath>
#include <renderer_log.h>

namespace engine::renderer {

f32 orbit_rise(f32 pitch) noexcept {
  // sin and cos by their Taylor series, eleven terms each: at 85 degrees (1.48 rad) the first term
  // left out is under 1e-17 of the sum, so the quotient is tan to double precision and the one
  // rounding to float is the only one that shows. Every operation is a plain IEEE one, which is
  // the point (view_set.h).
  const f64 x = static_cast<f64>(pitch);
  const f64 x2 = x * x;
  f64 sin_term = x;
  f64 cos_term = 1.0;
  f64 sine = 0.0;
  f64 cosine = 0.0;
  for (u32 k = 0; k < 11; ++k) {
    sine += sin_term;
    cosine += cos_term;
    const f64 n = static_cast<f64>(2 * k + 1);
    sin_term *= -x2 / ((n + 1.0) * (n + 2.0));
    cos_term *= -x2 / (n * (n + 1.0));
  }
  return static_cast<f32>(sine / cosine);
}

Camera orbit_camera(const WorldPos& center, f32 radius, f32 distance, u64 frame) noexcept {
  const f32 angle = static_cast<f32>(frame) * 0.006f;
  const f32 d =
      (distance > 0.0f ? distance : 22.0f + 14.0f * std::sin(static_cast<f32>(frame) * 0.004f)) *
      (radius / 10.0f);
  Camera camera;
  // The rise of the protocol's default pitch, as `orbit_camera_at` works it out: what makes
  // `--orbit 22` and `orbit {distance: 22}` one camera (view_set.h, `k_orbit_pitch`).
  camera.position =
      center + DVec3{Vec3{std::cos(angle) * d, orbit_rise(k_orbit_pitch) * d, std::sin(angle) * d}};
  camera.target = center;
  camera.fov_y = radians(55.0f);
  camera.znear = 0.01f * radius;  // reversed-Z: 0.1 for the heightfield, 0.2 mm for a 2 cm mesh
  return camera;
}

Camera orbit_camera_at(const WorldPos& center, f32 radius, f32 distance, f32 yaw,
                       f32 pitch) noexcept {
  const f32 d = (distance > 0.0f ? distance : 22.0f) * (radius / 10.0f);
  // `pitch` is the elevation above the orbit circle of radius d; at the default, `k_orbit_pitch`,
  // this is `orbit_camera`'s camera to the bit. Clamped short of the pole, where the tangent and
  // the up vector both stop meaning anything.
  const f32 limit = radians(85.0f);
  const f32 clamped = pitch < -limit ? -limit : (pitch > limit ? limit : pitch);
  Camera camera;
  camera.position =
      center + DVec3{Vec3{std::cos(yaw) * d, orbit_rise(clamped) * d, std::sin(yaw) * d}};
  camera.target = center;
  camera.fov_y = radians(55.0f);
  camera.znear = 0.01f * radius;
  return camera;
}

Camera fly_camera(const WorldPos& center, f32 radius, f32 from, f32 to, u32 step,
                  u32 steps) noexcept {
  const f32 a = from > 0.0f ? from : 1.0f;
  const f32 b = to > 0.0f ? to : a;
  // exp(lerp(log a, log b, t)): equal steps in log distance, which are equal steps in projected
  // error. `steps - 1` so that step 0 is exactly `from` and the last step exactly `to`.
  const f32 t =
      steps > 1 ? static_cast<f32>(step < steps ? step : steps - 1) / static_cast<f32>(steps - 1)
                : 0.0f;
  const f32 radii = std::exp(std::log(a) + (std::log(b) - std::log(a)) * t);
  // `orbit_camera`'s own turn rate against the step index, so the same path is the same camera
  // whatever produced it, and `--orbit` and `--fly` differ only in the distance.
  const f32 angle = static_cast<f32>(step) * 0.006f;
  const f32 d = radii * radius;
  Camera camera;
  camera.position =
      center + DVec3{Vec3{std::cos(angle) * d, orbit_rise(k_orbit_pitch) * d, std::sin(angle) * d}};
  camera.target = center;
  camera.fov_y = radians(55.0f);
  camera.znear = 0.01f * radius;
  return camera;
}

Mat4 off_center_reversed_z(f32 left, f32 right, f32 bottom, f32 top, f32 near) noexcept {
  Mat4 m;
  m.at(0, 0) = 2.0f * near / (right - left);
  m.at(0, 2) = (right + left) / (right - left);
  m.at(1, 1) = 2.0f * near / (top - bottom);
  m.at(1, 2) = (top + bottom) / (top - bottom);
  m.at(2, 2) = 0.0f;  // infinite far plane, as perspective_reversed_z's default
  m.at(2, 3) = near;
  m.at(3, 2) = -1.0f;
  m.at(3, 3) = 0.0f;
  return m;
}

u32 view_count_of(ViewLayout layout) noexcept { return layout == ViewLayout::Surround3 ? 3u : 1u; }

bool ViewSet::build(const ViewSetDesc& desc, u32 width, u32 height, std::string* error) {
  *this = ViewSet{};
  desc_ = desc;
  width_ = width;
  height_ = height;
  if (width == 0 || height == 0) {
    if (error != nullptr) *error = "a view set needs a target with a positive extent";
    return false;
  }
  fov_y_ = desc.fov_y;
  const f32 tan_half_y = std::tan(desc.fov_y * 0.5f);

  switch (desc.layout) {
    case ViewLayout::Single: {
      count_ = 1;
      views_[0].rect = ViewRect{0, 0, width, height};
      views_[0].source_width = width;
      views_[0].source_height = height;
      views_[0].symmetric = true;
      views_[0].aspect = static_cast<f32>(width) / static_cast<f32>(height);
      break;
    }
    case ViewLayout::Surround3: {
      // Three monitors side by side, no gap in pixels: a driver-surround surface has none.
      const u32 monitor_w =
          desc.surround.monitor_width != 0 ? desc.surround.monitor_width : width / 3;
      const u32 monitor_h =
          desc.surround.monitor_height != 0 ? desc.surround.monitor_height : height;
      if (monitor_w == 0 || monitor_h == 0 || monitor_w * 3 > width || monitor_h > height) {
        if (error != nullptr) {
          *error =
              "surround3 needs three monitors that fit the target; pass a width divisible by "
              "three or set Surround3::monitor_width";
        }
        return false;
      }
      count_ = 3;
      monitor_width_ = monitor_w;
      monitor_height_ = monitor_h;
      for (u32 v = 0; v < 3; ++v) {
        View& view = views_[v];
        view.rect = ViewRect{v * monitor_w, 0, monitor_w, monitor_h};
        view.source_width = monitor_w;
        view.source_height = monitor_h;
        // The centre monitor is never turned and never moved by the bezel, so its frustum is
        // centred whatever the arrangement — and a centred frustum is the symmetric projection.
        // Taking it rather than the off-axis one is not an optimization: it makes the centre view
        // of a flat surround **bit-for-bit** the single view of one monitor, which is the identity
        // the multi-view cull is tested against.
        view.symmetric = v == 1;
        if (v == 1) {
          view.aspect = static_cast<f32>(monitor_w) / static_cast<f32>(monitor_h);
        } else {
          view.quality.lod_scale = desc.peripheral_lod;
          // A coarser shading rate for the periphery is what §4.6 asks for next; nothing reads it.
          view.quality.shading_rate = desc.peripheral_lod > 1.0f ? 2u : 1u;
        }
      }
      lay_out_surround(desc.fov_y);
      break;
    }
    case ViewLayout::Panini: {
      count_ = 1;
      // The picture holds exactly the field of view the single rectilinear picture would have, so
      // the two are comparable; the source is the same frustum at a wider resolution.
      const f32 half_fov_x =
          std::atan(tan_half_y * static_cast<f32>(width) / static_cast<f32>(height));
      source_half_width_ = std::tan(half_fov_x);
      panini_half_width_ = gfx::panini_abscissa(desc.panini_d, half_fov_x);
      oversample_ = gfx::panini_oversample(desc.panini_d, half_fov_x);
      if (!(oversample_ >= 1.0f) || oversample_ > k_max_oversample) {
        if (error != nullptr) {
          *error =
              "a Panini view at this field of view and d would need a rectilinear source "
              "more than four times the target's width; lower d or narrow the view";
        }
        return false;
      }
      const u32 source_w = static_cast<u32>(static_cast<f32>(width) * oversample_ + 0.5f);  // round
      views_[0].rect = ViewRect{0, 0, width, height};
      views_[0].source_width = source_w > width ? source_w : width;
      views_[0].source_height = height;
      views_[0].symmetric = true;
      views_[0].aspect = static_cast<f32>(width) / static_cast<f32>(height);
      resample_ = true;
      break;
    }
  }

  source_width_ = 0;
  source_height_ = 0;
  source_pixels_ = 0;
  for (u32 v = 0; v < count_; ++v) {
    source_width_ = views_[v].source_width > source_width_ ? views_[v].source_width : source_width_;
    source_height_ =
        views_[v].source_height > source_height_ ? views_[v].source_height : source_height_;
    source_pixels_ += u64{views_[v].source_width} * views_[v].source_height;
  }
  ENGINE_LOG_INFO(log_renderer, "view set", log::field("layout", view_layout_name(desc.layout)),
                  log::field("views", count_), log::field("width", width),
                  log::field("height", height), log::field("source_width", source_width_),
                  log::field("source_pixels", source_pixels_),
                  log::field("oversample", static_cast<f64>(oversample_)),
                  log::field("side_yaw_deg", static_cast<f64>(degrees(desc.surround.side_yaw))),
                  log::field("peripheral_lod", static_cast<f64>(desc.peripheral_lod)));
  return true;
}

void ViewSet::lay_out_surround(f32 fov_y) noexcept {
  fov_y_ = fov_y;
  // The eye distance that makes one monitor subtend the vertical field of view, in the same pixel
  // units the monitor geometry is in. Everything below is a similar triangle.
  const f32 eye_distance = (static_cast<f32>(monitor_height_) * 0.5f) / std::tan(fov_y * 0.5f);
  const f32 half_w = static_cast<f32>(monitor_width_) * 0.5f;
  const f32 half_h = static_cast<f32>(monitor_height_) * 0.5f;
  const f32 hinge = half_w + static_cast<f32>(desc_.surround.bezel);
  const f32 yaw = desc_.surround.side_yaw;
  const f32 cos_yaw = std::cos(yaw);
  const f32 sin_yaw = std::sin(yaw);
  // A side monitor is perpendicular to its own view axis by construction, so every point on it is
  // the same distance along that axis and the frustum is one rectangle at that distance.
  const f32 side_distance = eye_distance * cos_yaw + hinge * sin_yaw;
  const f32 side_x0 = hinge * cos_yaw - eye_distance * sin_yaw;
  for (u32 v = 0; v < 3; ++v) {
    View& view = views_[v];
    if (v == 1) {
      // The centre's tangents, for whoever reads them; its projection is the symmetric one from the
      // camera's own field of view, which is this one after `update`.
      view.yaw = 0.0f;
      view.left = -half_w / eye_distance;
      view.right = half_w / eye_distance;
      view.top = half_h / eye_distance;
      view.bottom = -view.top;
    } else {
      const f32 side = v == 0 ? -1.0f : 1.0f;
      view.yaw = side * yaw;
      const f32 inner = side_x0 / side_distance;
      const f32 outer = (side_x0 + static_cast<f32>(monitor_width_)) / side_distance;
      view.left = side > 0.0f ? inner : -outer;
      view.right = side > 0.0f ? outer : -inner;
      view.top = half_h / side_distance;
      view.bottom = -view.top;
    }
  }
}

// The same inverse the resolve does, in double precision on the CPU. Kept beside the projection
// it inverts rather than beside its caller, because the shader's copy and this one have to agree
// and the test that says so compares them here.
bool panini_source_pixel(const ViewSet& set, const View& view, u32 x, u32 y, u32& source_x,
                         u32& source_y) noexcept {
  const f32 ndc_x =
      ((static_cast<f32>(x) + 0.5f) / static_cast<f32>(view.rect.width)) * 2.0f - 1.0f;
  const f32 ndc_y =
      1.0f - ((static_cast<f32>(y) + 0.5f) / static_cast<f32>(view.rect.height)) * 2.0f;
  const f32 d = set.panini_d();
  const f32 k = ndc_x * set.panini_half_width() / (d + 1.0f);
  const f32 root = std::sqrt(1.0f + k * k);
  const f32 ratio = k * d / root;
  const f32 theta = std::atan(k) + std::asin(ratio < -1.0f ? -1.0f : (ratio > 1.0f ? 1.0f : ratio));
  const f32 cos_theta = std::cos(theta);
  const f32 s = (d + 1.0f) / (d + cos_theta);
  const f32 src_ndc_x = std::tan(theta) / set.source_half_width();
  const f32 src_ndc_y = ndc_y / (s * cos_theta);
  const f32 px = (src_ndc_x * 0.5f + 0.5f) * static_cast<f32>(view.source_width);
  const f32 py = (0.5f - src_ndc_y * 0.5f) * static_cast<f32>(view.source_height);
  if (!(px >= 0.0f) || !(py >= 0.0f)) return false;
  source_x = static_cast<u32>(px);
  source_y = static_cast<u32>(py);
  return source_x < view.source_width && source_y < view.source_height;
}

SeenPoint seen_point(const View& view, u32 x, u32 y, f32 depth) noexcept {
  // The pixel's centre in clip space, as ray_visibility.slang and the rasterizers' viewport have
  // it; the frame's sub-pixel offset is in `clip_to_ray` already.
  const f64 ndc_x = (static_cast<f64>(x) + 0.5) / static_cast<f64>(view.source_width) * 2.0 - 1.0;
  const f64 ndc_y = 1.0 - (static_cast<f64>(y) + 0.5) / static_cast<f64>(view.source_height) * 2.0;
  // `clip_to_ray * (ndc, 0, 1)`: depth 0 is the point at infinity, so xyz is the direction
  // (view_ray.slang), of no particular length.
  const auto ray = [&](usize row) noexcept {
    return static_cast<f64>(view.clip_to_ray.at(row, 0)) * ndc_x +
           static_cast<f64>(view.clip_to_ray.at(row, 1)) * ndc_y +
           static_cast<f64>(view.clip_to_ray.at(row, 3));
  };
  const f64 rx = ray(0);
  const f64 ry = ray(1);
  const f64 rz = ray(2);
  // Row 2 of the view-projection is (0, 0, 0, znear) and row 3 the view's axis with no constant:
  // the projection has no far plane and the eye is the origin. A shear for the offset touches
  // neither.
  const f64 w = static_cast<f64>(view.view_proj.at(2, 3)) / static_cast<f64>(depth);
  const f64 along = static_cast<f64>(view.view_proj.at(3, 0)) * rx +
                    static_cast<f64>(view.view_proj.at(3, 1)) * ry +
                    static_cast<f64>(view.view_proj.at(3, 2)) * rz;
  const f64 reach = w / along;
  SeenPoint out;
  out.depth_m = static_cast<f32>(w);
  out.from_eye = narrow(DVec3{rx * reach, ry * reach, rz * reach});
  return out;
}

Vec3 camera_forward(const Camera& camera) noexcept {
  const DVec3 d = camera.target - camera.position;
  const f64 n = length(d);
  return n > 0.0 ? narrow(d / n) : Vec3{0.0f, 0.0f, -1.0f};
}

void ViewSet::update(const Camera& camera, f32 offset_x, f32 offset_y) noexcept {
  // **The frame's eye is the origin of every matrix made here** (ADR-0053; renderer.md, "The
  // frame's origin"): the views look from (0, 0, 0) along the camera's direction, which is the f64
  // difference of its two points normalized in f64, so a camera anywhere in the world gives the
  // same matrices as the same camera by the origin — and a camera moved by whole cells the same
  // bits. The head frame: the frame camera's own forward, right, and up. A view's yaw turns the
  // forward direction about the head's up, which is what a monitor standing beside another one
  // does.
  // **A surround follows the camera's field of view** (renderer.md, "Multi-view"): the centre
  // monitor's projection is the camera's, so the side monitors' frusta are laid out again from it
  // whenever it is not the one they were laid out from — a frame or a path that changes it, or a
  // host whose camera is not at the layout's. Nothing the surround sized depends on it (the
  // rectangles are the monitors'), and a field of view that does not make a frustum keeps the last
  // one. A single view and a Panini view read the camera's in their projection below, as always.
  if (desc_.layout == ViewLayout::Surround3 && camera.fov_y != fov_y_ && camera.fov_y > 0.0f &&
      camera.fov_y < 3.14159265f) {
    lay_out_surround(camera.fov_y);
  }
  eye_ = camera.position;
  const Vec3 forward = camera_forward(camera);
  Vec3 right = normalize(cross(forward, Vec3{0.0f, 1.0f, 0.0f}));
  Vec3 up = cross(right, forward);
  // **A camera's roll** (T239) turns the head frame about the line of sight: up towards right by
  // the angle, right away from up. Behind the test for zero, so an unrolled camera's matrices are
  // the bytes they were (the world's up handed to `look_at`, as before).
  const bool rolled = camera.roll != 0.0f;
  if (rolled) {
    const f32 c = std::cos(camera.roll);
    const f32 s = std::sin(camera.roll);
    const Vec3 r0 = right;
    right = r0 * c - up * s;
    up = up * c + r0 * s;
  }
  const Vec3 eye{};
  for (u32 v = 0; v < count_; ++v) {
    View& view = views_[v];
    const Mat4 view_matrix =
        view.yaw == 0.0f
            ? look_at(eye, forward, rolled ? up : Vec3{0.0f, 1.0f, 0.0f})
            : look_at(eye, forward * std::cos(view.yaw) + right * std::sin(view.yaw), up);
    const Mat4 projection =
        view.symmetric ? perspective_reversed_z(camera.fov_y, view.aspect, camera.znear)
                       : off_center_reversed_z(view.left * camera.znear, view.right * camera.znear,
                                               view.bottom * camera.znear, view.top * camera.znear,
                                               camera.znear);
    view.view_proj = projection * view_matrix;
    view.clip_to_ray = gfx::clip_to_ray(projection, view_matrix);
    view.proj_scale = projection.at(1, 1) * static_cast<f32>(view.source_height) * 0.5f;
    view.view_proj_center = view.view_proj;
    view.offset_x = offset_x;
    view.offset_y = offset_y;
    if (offset_x != 0.0f || offset_y != 0.0f) {
      // **The frame's sub-pixel offset** (view_set.h; ADR-0064): a sample `(jx, jy)` pixels from
      // each pixel's centre is the picture's content moved by `(-jx, -jy)` pixels, which in clip
      // space is `x += shift_x * w` and `y += shift_y * w` with shift = (-2 jx / W, +2 jy / H), y
      // up. The projection's `w` is `-z` (its row 3 is (0, 0, -1, 0)), so the shift goes into the
      // third column with its sign turned. Only here, behind the test for zero, so a frame with no
      // offset computes exactly what it always did.
      Mat4 sheared = projection;
      sheared.at(0, 2) -= -2.0f * offset_x / static_cast<f32>(view.source_width);
      sheared.at(1, 2) -= 2.0f * offset_y / static_cast<f32>(view.source_height);
      view.view_proj = sheared * view_matrix;
      view.clip_to_ray = gfx::clip_to_ray(sheared, view_matrix);
    }
  }
}

void sample_offset(u32 phase, f32& x, f32& y) noexcept {
  // The radical inverse of `index` in base 2 and in base 3: the sum of digit / base^k, in plain
  // float operations, so every compiler gives the same bits.
  const auto radical = [](u32 index, u32 base) noexcept {
    f32 result = 0.0f;
    f32 scale = 1.0f / static_cast<f32>(base);
    while (index > 0) {
      result += static_cast<f32>(index % base) * scale;
      index /= base;
      scale /= static_cast<f32>(base);
    }
    return result;
  };
  x = radical(phase + 1, 2) - 0.5f;
  y = radical(phase + 1, 3) - 0.5f;
}

}  // namespace engine::renderer
