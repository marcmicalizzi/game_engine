// Whether the leaves of the grass card's law (G305: one inclination, 73 degrees, for a canopy of
// chi 0.5) stand for the near form's own blades (roadmap G329;
// docs/experiments/grass-law-against-blades.md, which has the table and what it says). The strip of
// sward_steps_tests.cpp's third case, sixteen patches at 25 m from a walker's eye, is summed blade
// by blade on the CPU under the case's three suns and set beside the law for the same material, eye
// and sun, and both are carried to the L* the captures were read in.
//
// **No device**: the cook, the cut, the wind's pose, the picture, the sun's rays and the shading
// are all the CPU's. What is asserted is the tool: that the same summing code fed the law's own
// leaves gives the law, that the picture's pixel count is the captures', that hiding the sun adds
// no light, and that the flight's arithmetic fed this picture's own pixels gives back their sums.
// Every ratio is printed and none is asserted; the lines begin `G329 |`.
//
// The last case is the flight that settles what the CPU cannot. It wants a graphics card, is
// skipped unless asked for (`--no-skip`), and **has never been run**.

#include "shadow_fixture.h"
#include "sward_steps.h"

#include <doctest/doctest.h>

#if ENGINE_RENDERER_TESTS_FLORA
#include "grass_blades_sum.h"

#include <core/math/world.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/texture/texture_build.h>
#include <domain/texture/texture_file.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/shadow_cascades.h>
#include <systems/renderer/view_set.h>

#include <test_temp_dir.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;
using namespace engine::renderer::grass_blades;

namespace {

constexpr f64 k_pi_d = ref::k_pi;
constexpr u32 k_width = 1920, k_height = 1080;
constexpr f32 k_fov_y = 0.9599310886f;  // the renderer's 55 degrees
constexpr f64 k_eye_m = 1.7;
constexpr f64 k_law_degrees = 73.0;  // the law's one inclination: acos(k_sward_card_up)

struct Sun {
  const char* name;
  f64 azimuth, elevation;
  // The captures of G305 (grass-sward.md, "The card's law (G305)"), L*: the near form and the cards
  // under the law, by the rays and by the maps.
  f64 traced_near, traced_cards, maps_near, maps_cards;
};
constexpr Sun k_suns[] = {
    {"60 behind", 90.0, 60.0, 24.4794, 21.8190, 24.0906, 22.2730},
    {"10 behind", 90.0, 10.0, 25.9866, 24.5519, 25.4784, 25.4918},
    {"10 ahead", 270.0, 10.0, 18.5162, 15.5134, 18.4865, 16.6366},
};

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
std::string
text(const char* format, ...) {
  char line[1024];
  va_list args;
  va_start(args, format);
  std::vsnprintf(line, sizeof line, format, args);
  va_end(args);
  return line;
}
void say(const std::string& line) { MESSAGE("G329 | " << line); }

f64 seconds_since(std::chrono::steady_clock::time_point from) {
  return std::chrono::duration<f64>(std::chrono::steady_clock::now() - from).count();
}

std::string slashes(const std::filesystem::path& p) {
  std::string s = p.string();
  std::replace(s.begin(), s.end(), '\\', '/');
  return s;
}

f64 wide(f32 v) { return static_cast<f64>(v); }
Vec3 narrow(Dvec3 v) {
  return Vec3{static_cast<f32>(v.x), static_cast<f32>(v.y), static_cast<f32>(v.z)};
}

// The sward's patch: sward_steps_tests.cpp's `k_patch`. The ground is no mesh here: it is a plane
// to the picture, and the strip's instances are given the turns they have in that case.
bool write_patch(const std::string& path) {
  std::ofstream f(path, std::ios::binary);
  f << R"({"species":"sward","sward":{"species":"perennial_ryegrass","seed":8801}})";
  return f.good();
}

// The strip: 4 x 4 one-metre patches centred 25 m out along -z, each turned by the golden angle
// times its instance's index; the ground is instance 0, so they are 1 to 16.
void add_strip(Vector<SceneInstance>& out, u32 mesh) {
  for (u32 j = 0; j < 4; ++j) {
    for (u32 i = 0; i < 4; ++i) {
      SceneInstance p;
      p.mesh = mesh;
      p.transform.position = Vec3{static_cast<f32>(i) - 1.5f, 0.0f, static_cast<f32>(j) - 26.5f};
      const u32 k = j * 4 + i + 1;
      p.transform.rotation = quat_from_axis_angle(
          Vec3{0.0f, 1.0f, 0.0f}, static_cast<f32>(std::fmod(k * 2.39996, 2.0 * k_pi_d)));
      out.push_back(p);
    }
  }
}

// ---- the wind's pose (deform.slang, `field_vertex`; no shared function of it is on the CPU) -----

u32 field_hash(u32 x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  return x ^ (x >> 16);
}
u32 bits(f32 v) { return std::bit_cast<u32>(v); }

u32 field_seed(const gfx::InstanceDesc& i) {
  u32 h = field_hash((static_cast<u32>(i.cell.x) * 0x9e3779b9u) ^ bits(i.rows[0].w));
  h = field_hash(h ^ (static_cast<u32>(i.cell.z) * 0x85ebca6bu) ^ bits(i.rows[2].w));
  return field_hash(h ^ bits(i.rows[1].w));
}

// The blade's angle at its tip, radians about the axis across the wind.
f64 field_angle(const gfx::FloraFieldFrame& field, f64 compliance, u32 seed, Vec3 blade,
                Dvec3 root) {
  const u32 h =
      field_hash(field_hash((bits(blade.x) * 0x9e3779b9u) ^ bits(blade.z)) ^ bits(blade.y) ^ seed);
  const auto wave = [&](f32 weight, f32 phase, f32 x, f32 z) {
    return wide(weight) * std::sin(wide(phase) + wide(x) * root.x + wide(z) * root.z);
  };
  const f64 g = wave(field.weights.x, field.phases.x, field.waves[0].x, field.waves[0].y) +
                wave(field.weights.y, field.phases.y, field.waves[0].z, field.waves[0].w) +
                wave(field.weights.z, field.phases.z, field.waves[1].x, field.waves[1].y) +
                wave(field.weights.w, field.phases.w, field.waves[1].z, field.waves[1].w);
  const f64 gust = ref::clamp01(0.5 + 0.5 * g);
  const f64 phase = static_cast<f64>(h >> 8) * (2.0 * k_pi_d / 16777216.0);
  return compliance * wide(field.wind.z) *
         ((0.6 + 0.8 * gust) + (0.25 + 0.35 * gust) * std::sin(wide(field.wind.w) + phase));
}

Dvec3 turn(Dvec3 v, Dvec3 k, f64 angle) {
  const f64 c = std::cos(angle), s = std::sin(angle);
  return v * c + ref::cross(k, v) * s + k * (ref::dot(k, v) * (1.0 - c));
}

// The strip as one LOD threshold draws it, in the eye's frame: the clusters the cull's own rule
// selects for each instance, every corner posed at the wind's `strength` (0: at rest) at time 0.
struct Cut {
  Vector<Facet> facets;
  u32 by_level[4] = {};
  f64 angle_mean = 0.0, angle_most = 0.0;  // the tips' angles, radians
};
Cut cut_of(const SceneData& data, u32 mesh, f32 lod_px, f32 strength) {
  Cut out;
  const SourceMesh& source = data.sources[mesh];
  const geometry::ClusterMeshPart& part = data.parts[mesh];
  const geometry::ClusterMesh& m = data.lod.mesh;
  const WorldEye eye =
      to_eye(absolute(WorldPos::origin(), Vec3{0.0f, static_cast<f32>(k_eye_m), 0.0f}));
  FloraMesh flora;
  REQUIRE(flora_mesh(source.motion_parts, source.structural_parts, source.species, flora));
  REQUIRE(flora.field);
  gfx::FloraFieldFrame field;
  flora_field_frame(flora_wind_default().to, strength, 0.0, eye, FrameFlora{}, field);
  const Dvec3 axis{wide(field.wind.y), 0.0, -wide(field.wind.x)};  // cross(up, to)
  u32 blades = 0;
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const gfx::InstanceDesc& instance = data.instances[i];
    if (instance.mesh != mesh) continue;
    const Dvec3 rows[3] = {ref::dvec3(instance.rows[0]), ref::dvec3(instance.rows[1]),
                           ref::dvec3(instance.rows[2])};
    const Dvec3 origin = ref::dvec3(relative(
        WorldCell{instance.cell, Vec3{instance.rows[0].w, instance.rows[1].w, instance.rows[2].w}},
        eye));
    const auto turned = [&](Dvec3 v) {
      return Dvec3{ref::dot(rows[0], v), ref::dot(rows[1], v), ref::dot(rows[2], v)};
    };
    // A rotation, so its inverse is its transpose.
    const auto back = [&](Dvec3 v) { return rows[0] * v.x + rows[1] * v.y + rows[2] * v.z; };
    geometry::LodView view;
    const Dvec3 from = back(-origin);
    view.camera = narrow(from);
    view.proj_scale = static_cast<f32>(k_height) * 0.5f / std::tan(k_fov_y * 0.5f);
    view.threshold_px = lod_px;
    view.foliage_px = lod_px * geometry::k_default_foliage_px;  // the frame scales both
    const u32 seed = field_seed(instance);
    const Dvec3 k = back(axis);
    for (u32 c = 0; c < part.cluster_count; ++c) {
      const u32 g = part.first_cluster + c;
      const u32 cover =
          source.lod_coverage.empty() ? geometry::k_lod_no_coverage : source.lod_coverage[c];
      if (!geometry::lod_selects(data.lod.lod[g], view, cover)) continue;
      const geometry::ClusterDesc& cluster = m.clusters[g];
      const u32 level = std::min(data.lod.lod[g].level, 3u);
      out.by_level[level] += cluster.triangle_count;
      const i32 material = source.part_material[source.part_of_cluster[c]];
      REQUIRE(material >= 0);
      for (u32 t = 0; t < cluster.triangle_count; ++t) {
        const u32 packed = m.triangles[cluster.triangle_offset + t];
        const u32 local[3] = {packed & 0xffu, (packed >> 8) & 0xffu, (packed >> 16) & 0xffu};
        Dvec3 p[3], n[3];
        Vec2 uv[3];
        for (u32 v = 0; v < 3; ++v) {
          const u32 at = cluster.vertex_offset + local[v];
          Dvec3 q = ref::dvec3(m.vertices[at]);
          Dvec3 q_n = ref::dvec3(geometry::decode_normal_oct(m.attributes[at].normal_oct));
          uv[v] = geometry::decode_half2(m.attributes[at].uv_half2);
          const geometry::ClusterFileMotionVertex bend =
              source.motion_vertices[at - part.first_vertex];
          if (strength > 0.0f && bend.weight != 0) {
            const Vec3 pivot = source.motion_parts[bend.part].pivot;
            const f64 tip = field_angle(field, wide(flora.field_compliance), seed, pivot,
                                        origin + turned(ref::dvec3(pivot)));
            const f64 angle = tip * bend.weight / 65535.0;
            q = turn(q - ref::dvec3(pivot), k, angle) + ref::dvec3(pivot);
            q_n = turn(q_n, k, angle);
            out.angle_mean += tip;
            out.angle_most = std::max(out.angle_most, tip);
            ++blades;
          }
          p[v] = origin + turned(q);
          n[v] = turned(q_n);
        }
        Facet f = facet_of(p, n);
        for (u32 v = 0; v < 3; ++v)
          f.uv[v] = uv[v];
        f.instance = i;
        f.level = level;
        f.material = static_cast<u32>(material);
        out.facets.push_back(f);
      }
    }
  }
  if (blades > 0) out.angle_mean /= blades;
  return out;
}

// ---- the card's atlas ---------------------------------------------------------------------------

struct Texels {
  u32 width = 0, height = 0;
  Vector<u8> rgba;
};
struct Atlas {
  Vector<Texels> levels;
  f64 cutoff = 0.5;
  Dvec3 factor{1.0, 1.0, 1.0};

  // A trilinear tap at a level of detail.
  void sample(f64 lod, f64 u, f64 v, Dvec3& rgb, f64& a) const {
    const f64 l = std::clamp(lod, 0.0, static_cast<f64>(levels.size() - 1));
    const u32 low = static_cast<u32>(l), high = std::min(low + 1, levels.size() - 1);
    Dvec3 rgb_high;
    f64 a_high = 0.0;
    tap(low, u, v, rgb, a);
    tap(high, u, v, rgb_high, a_high);
    rgb = ref::lerp(rgb, rgb_high, l - low);
    a += (a_high - a) * (l - low);
  }

  // One bilinear tap of a level, rgb decoded before the filter as an sRGB image is.
  void tap(u32 level, f64 u, f64 v, Dvec3& rgb, f64& a) const {
    const Texels& l = levels[level];
    const f64 x = u * l.width - 0.5, y = v * l.height - 0.5;
    const f64 fx = std::floor(x), fy = std::floor(y);
    rgb = Dvec3{};
    a = 0.0;
    for (u32 k = 0; k < 4; ++k) {
      const i32 tx = std::clamp(static_cast<i32>(fx) + static_cast<i32>(k & 1u), 0,
                                static_cast<i32>(l.width) - 1);
      const i32 ty = std::clamp(static_cast<i32>(fy) + static_cast<i32>(k >> 1), 0,
                                static_cast<i32>(l.height) - 1);
      const f64 w =
          ((k & 1u) != 0 ? x - fx : 1.0 - (x - fx)) * ((k >> 1) != 0 ? y - fy : 1.0 - (y - fy));
      const u8* t = &l.rgba[(static_cast<u32>(ty) * l.width + static_cast<u32>(tx)) * 4];
      rgb = rgb +
            Dvec3{ref::srgb_to_linear(t[0]), ref::srgb_to_linear(t[1]), ref::srgb_to_linear(t[2])} *
                w;
      a += w * t[3] / 255.0;
    }
  }
};

// The base colour image of a material, from the derived data the load built.
bool read_atlas(const SourceMesh& source, u32 material, Atlas& out, std::string& why) {
  const assets::Material& m = source.data.materials[material];
  if (m.base_color_image < 0) {
    why = "the material has no image";
    return false;
  }
  const u32 image = static_cast<u32>(m.base_color_image);
  if (image >= source.textures.size() || source.textures[image].key == 0) {
    why = "the image has no built texture";
    return false;
  }
  texture::TextureData t;
  if (!texture::read_texture_file(
          texture::texture_cache_path(source.texture_ddc, source.textures[image].key), t, &why))
    return false;
  for (u32 l = 0; l < t.levels.size(); ++l) {
    Texels level;
    level.width = std::max(1u, t.width >> l);
    level.height = std::max(1u, t.height >> l);
    if (!texture::decode_level(t.format, t.level_bytes(l), level.width, level.height, level.rgba,
                               &why))
      return false;
    out.levels.push_back(std::move(level));
  }
  out.cutoff = wide(m.alpha_cutoff);
  out.factor = ref::dvec3(m.base_color);
  return !out.levels.empty();
}

Vec2 uv_at(const Facet& f, Dvec3 b) {
  return Vec2{
      static_cast<f32>(wide(f.uv[0].x) * b.x + wide(f.uv[1].x) * b.y + wide(f.uv[2].x) * b.z),
      static_cast<f32>(wide(f.uv[0].y) * b.x + wide(f.uv[1].y) * b.y + wide(f.uv[2].y) * b.z)};
}

// The pixel's two steps across the atlas, in level 0's texels: the neighbours' rays met with the
// triangle's plane.
struct Footprint {
  Vec2 across, down;
};
Footprint footprint(const Facet& f, const Pixel& p, const Eye& eye, const Texels& top) {
  Vec2 st[2];
  const Vec2 here = uv_at(f, p.b);
  const Dvec3 at = p.dir * p.t;
  const f64 pixel = 2.0 * eye.half / eye.height * ref::dot(at, eye.forward);
  for (u32 k = 0; k < 2; ++k) {
    const Dvec3 dir = ref::normalize(at + (k == 0 ? eye.right : -eye.up) * pixel);
    const f64 t = ref::dot(f.p[0], f.plane) / ref::dot(dir, f.plane);
    const Dvec3 q = dir * t - f.p[0], e1 = f.p[1] - f.p[0], e2 = f.p[2] - f.p[0];
    const f64 d11 = ref::dot(e1, e1), d12 = ref::dot(e1, e2), d22 = ref::dot(e2, e2);
    const f64 q1 = ref::dot(q, e1), q2 = ref::dot(q, e2), det = d11 * d22 - d12 * d12;
    const f64 u = (d22 * q1 - d12 * q2) / det, v = (d11 * q2 - d12 * q1) / det;
    const Vec2 there = uv_at(f, Dvec3{1.0 - u - v, u, v});
    st[k] = Vec2{(there.x - here.x) * static_cast<f32>(top.width),
                 (there.y - here.y) * static_cast<f32>(top.height)};
  }
  return Footprint{st[0], st[1]};
}
// An anisotropic sample as Vulkan's note has it: up to sixteen trilinear taps along the longer axis
// at the level of the longer over their number. A driver's own differs in the detail.
void anisotropic(const Atlas& atlas, Vec2 at, const Footprint& step, Dvec3& rgb, f64& a,
                 f64 coarser = 0.0) {
  const f64 lx = wide(length(step.across)), ly = wide(length(step.down));
  const Vec2 major = lx >= ly ? step.across : step.down;
  const f64 longer = std::max(lx, ly), shorter = std::max(std::min(lx, ly), 1e-6);
  const u32 taps = static_cast<u32>(std::ceil(std::min(longer / shorter, 16.0)));
  const f64 lod = std::log2(std::max(longer / taps, 1.0)) + coarser;
  rgb = Dvec3{};
  a = 0.0;
  for (u32 i = 0; i < taps; ++i) {
    const f64 along = (i + 1.0) / (taps + 1.0) - 0.5;
    Dvec3 one;
    f64 one_a = 0.0;
    atlas.sample(lod, wide(at.x) + along * wide(major.x) / atlas.levels[0].width,
                 wide(at.y) + along * wide(major.y) / atlas.levels[0].height, one, one_a);
    rgb = rgb + one * (1.0 / taps);
    a += one_a / taps;
  }
}
// The rasterizers' alpha test's own gradients (alpha_mask.slang, `mask_keeps`): the shorter step,
// or a sixteenth of the longer, and its right angle, measured in the image's unit square.
Footprint mask_footprint(const Footprint& step, const Texels& top) {
  const Vec2 size{static_cast<f32>(top.width), static_cast<f32>(top.height)};
  const Vec2 dx{step.across.x / size.x, step.across.y / size.y};
  const Vec2 dy{step.down.x / size.x, step.down.y / size.y};
  const f32 lx = length(dx), ly = length(dy);
  const f32 shorter = std::min(lx, ly), reach = std::max(shorter, std::max(lx, ly) / 16.0f);
  const Vec2 minor = lx <= ly ? dx : dy;
  const Vec2 along = shorter > 0.0f ? minor * (reach / shorter) : Vec2{reach, 0.0f};
  return Footprint{Vec2{along.x * size.x, along.y * size.y},
                   Vec2{-along.y * size.x, along.x * size.y}};
}

// ---- the sun through the cascaded maps, as far as the ground casts into them --------------------
//
// `cascade_visibility` (visibility_resolve.slang) with one caster, the ground's plane, whose depth
// at a texel is known without a map: a species of the sward's policy is drawn into the first
// cascade alone, and which cascade a point reads is the fit's to say (`which`).
f64 maps_lit(const ShadowCascades& maps, Dvec3 at, Dvec3 geometric, f64 ground_y, u32& which) {
  const Dvec3 towards = ref::dvec3(maps.light.direction), right = ref::dvec3(maps.light.right);
  const Dvec3 up = ref::dvec3(maps.light.up);
  const f64 n_d = ref::dot(geometric, towards), inv_n = 1.0 / std::max(n_d, 1e-4);
  const f64 most = wide(k_shadow_max_slope), res = maps.resolution;
  const f64 slope_r = std::clamp(-ref::dot(geometric, right) * inv_n, -most, most);
  const f64 slope_u = std::clamp(-ref::dot(geometric, up) * inv_n, -most, most);
  const f64 lift = wide(k_shadow_normal_offset_texels) * ref::clamp01(1.0 - n_d);
  for (which = 0; which < maps.count; ++which) {
    const gfx::ShadowCascade& cascade = maps.cascades[which];
    const f64 texel = wide(cascade.texel_world);
    const Dvec3 lifted = at + geometric * (lift * texel);
    const Vec4 clip =
        cascade.view_proj * Vec4{static_cast<f32>(lifted.x), static_cast<f32>(lifted.y),
                                 static_cast<f32>(lifted.z), 1.0f};
    if (clip.z < 0.0f || clip.z > 1.0f) continue;
    const f64 tx = (wide(clip.x) * 0.5 + 0.5) * res - 0.5,
              ty = (0.5 - wide(clip.y) * 0.5) * res - 0.5;
    const f64 bx = std::floor(tx), by = std::floor(ty);
    if (bx < 1.0 || by < 1.0 || bx > res - 3.0 || by > res - 3.0) continue;
    const f64 bias = wide(cascade.bias) * wide(cascade.depth_range);
    f64 lit = 0.0;
    for (i32 j = 0; j < 4; ++j) {
      for (i32 i = 0; i < 4; ++i) {
        // Metres from the point to the texel's centre, across the light; rows run down the tile.
        const f64 a = (bx - 1.0 + i - tx) * texel, b = -(by - 1.0 + j - ty) * texel;
        const f64 plane = slope_r * a + slope_u * b + bias;
        const f64 ground = (ground_y - lifted.y - a * right.y - b * up.y) / towards.y;
        const f64 wx = i == 0 ? 1.0 - (tx - bx) : (i == 3 ? tx - bx : 1.0);
        const f64 wy = j == 0 ? 1.0 - (ty - by) : (j == 3 ? ty - by : 1.0);
        if (ground <= plane) lit += wx * wy / 9.0;
      }
    }
    return lit;
  }
  return 1.0;
}
ShadowCascades cascades_of(Dvec3 sun) {
  Camera camera;
  camera.position = absolute(WorldPos::origin(), Vec3{0.0f, static_cast<f32>(k_eye_m), 0.0f});
  camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, -30.0f});
  ViewSet views;
  std::string error;
  REQUIRE_MESSAGE(views.build(ViewSetDesc{}, k_width, k_height, &error), error);
  views.update(camera);
  const RenderSettings settings;
  ShadowFit fit;
  fit.cascades = settings.shadow_cascades;
  fit.resolution = settings.shadow_map;
  fit.distance = settings.shadow_distance;
  ShadowCascades out;
  // The captures' ground is an 800 m square, whose bounds are the scene's.
  fit_shadow_cascades(views, camera, narrow(sun), WorldPos::origin(), 565.7f, fit, out);
  return out;
}

// ---- a pixel, whole -----------------------------------------------------------------------------

ref::Surface surface_of(const SourceMesh& source, u32 material) {
  const assets::Material& m = source.data.materials[material];
  ref::Surface s;
  s.albedo = ref::dvec3(m.base_color);
  s.roughness = wide(m.roughness);
  s.metallic = wide(m.metallic);
  return s;
}

// The two halves of the scene's hemisphere with no sky named, as `ref::shade` makes them.
struct Hemisphere {
  Dvec3 sky, ground;
  Dvec3 along(f64 normal_y) const { return ref::hemisphere_ambient(sky, ground, normal_y); }
};
Hemisphere hemisphere_of(const SceneData& data, Dvec3 sun) {
  const Dvec3 sky = ref::dvec3(k_sky);
  return {ref::sky_radiance(sky),
          ref::ground_radiance(ref::dvec3(data.ground_albedo), sun, 1.0, sky)};
}

Dvec3 ambient_of(const ref::Surface& s, Dvec3 light, f64 n_dot_v) {
  const f64 n_v = std::max(0.0, n_dot_v);
  return light * (ref::env_albedo(s, n_v) * (1.0 - s.metallic) + ref::env_specular_of(s, n_v));
}

// The mean of a range of pixels as `measure_step` reads a capture: each one encoded by the
// display's 1/2.2 curve and decoded by sRGB's, then the mean colour's L*. The scene names no sky,
// so the frame has no air, no exposure and no shoulder; the dither is left out.
struct Colour {
  Dvec3 linear, seen;
  u32 pixels = 0;
  void add(Dvec3 radiance) {
    linear = linear + radiance;
    const auto carried = [](f64 v) {
      const f64 e = std::pow(ref::clamp01(v), 1.0 / 2.2);
      return e <= 0.04045 ? e / 12.92 : std::pow((e + 0.055) / 1.055, 2.4);
    };
    seen = seen + Dvec3{carried(radiance.x), carried(radiance.y), carried(radiance.z)};
    ++pixels;
  }
  f64 luminance() const { return pixels > 0 ? ref::luminance(linear) / pixels : 0.0; }
  f64 l() const {
    if (pixels == 0) return 0.0;
    const f64 k = 1.0 / pixels;
    return sward_steps::lab_of_linear(seen.x * k, seen.y * k, seen.z * k).l;
  }
};

// What the flight makes of one pixel of its captures: the ambient, and the albedo it is of. The
// flight and the case that holds its arithmetic with no device both call this. `albedo_view` is
// `ResolveMode::Albedo`, which visibility_resolve.slang returns through `display_encode`, x^(1/2.2)
// whatever the target's encoding; `normal_view` is `ResolveMode::Normals`, the interpolated normal
// before the resolve turns it to its triangle's side of the eye. A card under the law reads neither
// its plane nor its normal.
struct Apart {
  Dvec3 albedo, ambient;
  bool turned = false;
};
Apart apart_of(bool card, Dvec3 albedo_view, Dvec3 normal_view, Dvec3 view,
               const Hemisphere& hemisphere) {
  const auto decoded = [](f64 v) { return std::pow(std::max(v, 0.0), 2.2); };
  Apart out;
  ref::Surface s;
  s.roughness = 0.7;
  s.albedo = Dvec3{decoded(albedo_view.x), decoded(albedo_view.y), decoded(albedo_view.z)};
  s.view = view;
  out.albedo = s.albedo;
  if (card) {
    const gfx::SwardCard facing = gfx::sward_card_of(Vec3{0.0f, 1.0f, 0.0f}, narrow(view));
    const f64 share = wide(facing.facing), n_y = wide(facing.normal.y);
    const Dvec3 round =
        (hemisphere.along(n_y) * (1.0 + share) + hemisphere.along(-n_y) * (1.0 - share)) * 0.5;
    out.ambient = ambient_of(s, round, wide(facing.n_dot_v));
    return out;
  }
  Dvec3 n = ref::normalize(normal_view * 2.0 - ref::splat(1.0));
  // The resolve turns it by the triangle's plane, which no view holds; the eye's side is the same
  // answer on every pixel of the strip, which the case with no device checks.
  out.turned = ref::dot(n, view) < 0.0;
  if (out.turned) n = -n;
  out.ambient = ambient_of(s, hemisphere.along(n.y), ref::dot(n, view));
  return out;
}

// The two views as the resolve writes them, for that case.
Dvec3 encoded(Dvec3 v) {
  return Dvec3{std::pow(v.x, 1.0 / 2.2), std::pow(v.y, 1.0 / 2.2), std::pow(v.z, 1.0 / 2.2)};
}
Dvec3 normal_view_of(const Facet& f, Dvec3 b) {
  return ref::normalize(f.n[0] * b.x + f.n[1] * b.y + f.n[2] * b.z) * 0.5 + ref::splat(0.5);
}

f64 inclination(Dvec3 n) { return std::acos(std::min(1.0, std::fabs(n.y))) * 180.0 / k_pi_d; }

// The parameter in [from, to] where `value` crosses `target`, by a walk and a bisection: every
// crossing named, or none and the range the walk covered.
template <class F>
std::string crossings(F&& value, f64 target, f64 from, f64 to, u32 steps) {
  std::string out;
  f64 at = from, was = value(from), least = was, most = was;
  for (u32 i = 1; i <= steps; ++i) {
    const f64 next = from + (to - from) * i / steps, is = value(next);
    least = std::min(least, is);
    most = std::max(most, is);
    if ((was - target) * (is - target) <= 0.0) {
      f64 lo = at, hi = next, f_lo = was;
      for (u32 b = 0; b < 12; ++b) {
        const f64 mid = 0.5 * (lo + hi), f_mid = value(mid);
        if ((f_lo - target) * (f_mid - target) <= 0.0) {
          hi = mid;
        } else {
          lo = mid;
          f_lo = f_mid;
        }
      }
      out += (out.empty() ? "" : " and ") + text("%.2f", 0.5 * (lo + hi));
    }
    at = next;
    was = is;
  }
  if (out.empty())
    out = text("none (it gives %.3f to %.3f of the blades')", least / target, most / target);
  return out;
}

}  // namespace

TEST_CASE("sward blades: the summing fed the law's own leaves gives the law") {
  // Leaves of the law's one inclination at evenly spaced azimuths, each a small triangle of one
  // area, seen from infinity: `sum_facets` weighs them by their area toward the eye, which is what
  // the law's integral does. The closed form is the diffuse half; the lobe is taken at the law's
  // own six azimuths, so both halves of the summing are held to it.
  const auto leaves_of = [](u32 count, f64 first) {
    Vector<Facet> out;
    const f64 up = wide(gfx::k_sward_card_up), across = std::sqrt(1.0 - up * up);
    for (u32 i = 0; i < count; ++i) {
      const f64 a = (i + first) * 2.0 * k_pi_d / count;
      // From the eye's side of the axis: the eye stands on +z of the strip.
      const Dvec3 n{across * std::sin(a), up, across * std::cos(a)};
      const Dvec3 u = ref::normalize(ref::cross(Dvec3{0.0, 1.0, 0.0}, n)), v = ref::cross(n, u);
      const Dvec3 at{0.0, 0.0, -25.0};
      const Dvec3 p[3] = {at, at + u * 0.01, at + v * 0.01};
      const Dvec3 normals[3] = {n, n, n};
      out.push_back(facet_of(p, normals));
    }
    return out;
  };
  const Vector<Facet> many = leaves_of(14400, 0.5), six = leaves_of(6, 0.0);
  ref::Surface s;
  s.albedo = Dvec3{0.055, 0.12, 0.035};
  s.roughness = 0.7;
  const Dvec3 up{0.0, 1.0, 0.0};
  s.view = ref::normalize(Dvec3{0.0, k_eye_m, 25.0});
  const Dvec3 far = s.view;
  for (const Sun& sun : k_suns) {
    CAPTURE(sun.name);
    const Dvec3 light = ref::dvec3(sun_direction(sun.azimuth, sun.elevation));
    const Sent law = law_of(s, up, light);
    const Sum turn = sum_facets(many, s, light, false, &far);
    const Dvec3 summed = turn.diffuse * (1.0 / turn.weight);
    const Sum lobe = sum_facets(six, s, light, false, &far);
    // The same leaves by the reference's own loop, in double: every sun to a millionth of itself.
    const leaves::Sums loop =
        leaves::leaves(s, up, light, wide(gfx::k_sward_card_up), 14400, 0.5, true, false);
    const f64 y = ref::luminance(summed), y_loop = ref::luminance(loop.light) / loop.area;
    const f64 y_law = ref::luminance(law.diffuse), y_lobe = ref::luminance(lobe.lobe) / lobe.weight;
    const f64 y_law_lobe = ref::luminance(law.lobe);
    say(
        text("self-check %s | diffuse: summed %.6e, the reference's loop %.6e, the closed form "
             "%.6e | lobe at six leaves: summed %.6e, the law %.6e",
             sun.name, y, y_loop, y_law, y_lobe, y_law_lobe));
    CHECK(std::fabs(y - y_loop) <= 1e-6 * y_loop);
    // The closed form is f32 and, with the sun ahead, a small difference of terms near 1: it is
    // held to a millionth of what a leaf square to the sun would send, and there to no more.
    const f64 square = ref::luminance(s.albedo) / k_pi_d;
    CHECK(std::fabs(y - y_law) <= 1e-6 * square);
    CHECK(std::fabs(y_lobe - y_law_lobe) <= 1e-6 * square);
  }
}

TEST_CASE("sward blades: the near form's own blades summed beside the card's law") {
  const auto begun = std::chrono::steady_clock::now();
  const test::TempDir tmp("renderer_sward_blades_law");
  REQUIRE(tmp.ok());
  const std::string patch = slashes(tmp.file("patch.flora.json"));
  REQUIRE(write_patch(patch));
  SceneDesc desc;
  desc.meshes.push_back(patch);
  desc.ddc = slashes(tmp.file("ddc"));
  desc.cache = true;
  add_strip(desc.instances, 0);
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  const SourceMesh& source = data.sources[0];
  say(text("the scene is loaded with no device in %.1f s", seconds_since(begun)));

  const Eye eye = eye_of(Dvec3{0.0, -k_eye_m, -30.0}, wide(k_fov_y), k_width, k_height);
  const Dvec3 up{0.0, 1.0, 0.0};
  const auto all = [](const Facet&, const Pixel&) { return true; };

  struct Variant {
    const char* name;
    f32 lod_px, wind;
  };
  // The captures' near form is what `lod_px` 0.5 draws at 25 m, bent by the default wind; beside it
  // the same at rest, and the finest level alone.
  const f32 wind = flora_wind_default().strength;
  const Eye finer = eye_of(Dvec3{0.0, -k_eye_m, -30.0}, wide(k_fov_y), k_width * 4, k_height * 4);
  const Variant variants[] = {
      {"captured", 0.5f, wind}, {"at rest", 0.5f, 0.0f}, {"finest", 0.0f, wind}};
  for (const Variant& variant : variants) {
    const std::string pose = variant.name;
    const Cut near_form = cut_of(data, 0, variant.lod_px, variant.wind);
    REQUIRE(near_form.facets.size() > 0);
    const u32 material = near_form.facets[0].material;
    const ref::Surface blade = surface_of(source, material);
    // The near and the coarse level each have a material record; they have to say the same blade.
    for (const Facet& f : near_form.facets) {
      const ref::Surface other = surface_of(source, f.material);
      const Dvec3 apart = other.albedo - blade.albedo;
      REQUIRE(source.data.materials[f.material].base_color_image < 0);
      REQUIRE(ref::dot(apart, apart) + std::fabs(other.roughness - blade.roughness) +
                  std::fabs(other.metallic - blade.metallic) ==
              0.0);
    }
    const Vector<Pixel> seen = picture(near_form.facets, eye, -k_eye_m, all);
    REQUIRE(seen.size() > 0);
    // The captures' own form has the whole table; the other two what tells them from it.
    const bool whole_table = &variant == &variants[0];
    Vector<Pixel> seen_finer;
    if (whole_table) seen_finer = picture(near_form.facets, finer, -k_eye_m, all);
    say(
        text("%s | near form at lod_px %.1f: %u triangles (levels %u/%u/%u), %u pixels; tips bent "
             "%.1f deg in the mean, %.1f the most",
             pose.c_str(), wide(variant.lod_px), near_form.facets.size(), near_form.by_level[0],
             near_form.by_level[1], near_form.by_level[2], seen.size(),
             near_form.angle_mean * 180.0 / k_pi_d, near_form.angle_most * 180.0 / k_pi_d));
    say(
        text("%s | blade material: albedo %.4f %.4f %.4f, roughness %.3f, metallic %.1f, "
             "transmission %.2f",
             pose.c_str(), blade.albedo.x, blade.albedo.y, blade.albedo.z, blade.roughness,
             blade.metallic, static_cast<f64>(source.data.materials[material].transmission)));

    // What of the blades the eye sees: their inclination, their height, and the whole strip's.
    f64 bins[9] = {}, all_bins[9] = {}, all_weight = 0.0, mean = 0.0, plane = 0.0, height = 0.0;
    f64 mean_all = 0.0, height_all = 0.0;
    for (const Facet& f : near_form.facets) {
      const Dvec3 at = (f.p[0] + f.p[1] + f.p[2]) * (1.0 / 3.0);
      const f64 d2 = ref::dot(at, at);
      const Dvec3 view = at * (-1.0 / std::sqrt(d2));
      const f64 w = f.area * std::fabs(ref::dot(f.plane, view)) / d2;
      const f64 t = inclination(shading_normal(f, ref::splat(1.0 / 3.0), view));
      all_bins[std::min(8, static_cast<i32>(t / 10.0))] += w;
      all_weight += w;
      mean_all += w * t;
      height_all += w * (at.y + k_eye_m);
    }
    for (const Pixel& p : seen) {
      const Facet& f = near_form.facets[p.facet];
      const f64 t = inclination(shading_normal(f, p.b, -p.dir));
      bins[std::min(8, static_cast<i32>(t / 10.0))] += 1.0 / seen.size();
      mean += t / seen.size();
      plane += inclination(f.plane) / seen.size();
      height += (p.dir.y * p.t + k_eye_m) / seen.size();
    }
    std::string row_seen, row_all;
    for (u32 b = 0; b < 9; ++b) {
      row_seen += text(" %.3f", bins[b]);
      row_all += text(" %.3f", all_bins[b] / all_weight);
    }
    say(
        text("%s | inclinations by 10 deg, what the eye sees:%s | mean %.1f (the triangles' own "
             "planes %.1f) against the law's %.0f",
             pose.c_str(), row_seen.c_str(), mean, plane, k_law_degrees));
    say(text("%s | inclinations by 10 deg, every blade:      %s | mean %.1f", pose.c_str(),
             row_all.c_str(), mean_all / all_weight));
    say(text("%s | height over the ground: seen %.3f m, every blade %.3f m", pose.c_str(), height,
             height_all / all_weight));

    for (const Sun& sun : k_suns) {
      CAPTURE(sun.name);
      const Dvec3 light = ref::dvec3(sun_direction(sun.azimuth, sun.elevation));
      const Hemisphere hemisphere = hemisphere_of(data, light);
      const SunGrid grid(near_form.facets, light);
      const ShadowCascades maps = cascades_of(light);
      u32 in_cascade[5] = {};
      f64 maps_share = 0.0;
      const Sum every = sum_facets(near_form.facets, blade, light);
      Sum eye_sees, lit, flat, turned, law, law_dense, fine, fine_lit;
      Colour whole, whole_lit, whole_maps, law_whole, dense_whole, near_ambient, law_ambient, flown;
      u32 lit_pixels = 0, sunward = 0, turned_round = 0;
      for (const Pixel& p : seen) {
        const Facet& f = near_form.facets[p.facet];
        ref::Surface s = blade;
        s.view = -p.dir;
        s.normal = shading_normal(f, p.b, s.view);
        const Sent sent = sent_of(s, light);
        eye_sees.add(sent, 1.0);
        sunward += ref::dot(s.normal, light) > 0.0 ? 1u : 0u;
        const bool blocked = grid.blocked(p.dir * p.t, p.facet, 1e-4);
        lit.add(blocked ? Sent{} : sent, 1.0);
        lit_pixels += blocked ? 0u : 1u;
        const Dvec3 ambient =
            ambient_of(s, hemisphere.along(s.normal.y), ref::dot(s.normal, s.view));
        whole.add(sent.diffuse + sent.lobe + ambient);
        whole_lit.add(blocked ? ambient : sent.diffuse + sent.lobe + ambient);
        near_ambient.add(ambient);
        const Apart apart =
            apart_of(false, encoded(s.albedo), normal_view_of(f, p.b), s.view, hemisphere);
        flown.add(apart.ambient);
        turned_round += apart.turned ? 1u : 0u;
        // The engine's own two answers for the sun: the rays meet no sward, and the maps hold the
        // ground alone where the strip reads them.
        u32 which = 0;
        const Dvec3 seen_plane = shading_normal(f, p.b, s.view, true);
        f64 by_maps = 1.0;
        if (ref::dot(s.normal, light) > 0.0) {  // only a face turned to the sun asks
          by_maps = maps_lit(maps, p.dir * p.t, seen_plane, -k_eye_m, which);
          ++in_cascade[std::min(which, 4u)];
          maps_share += by_maps;
        }
        whole_maps.add((sent.diffuse + sent.lobe) * by_maps + ambient);
        // The same pixel on its triangle's plane, and the same inclination at every azimuth as the
        // law spreads it: what the interpolated normal and what the eye's choice of blades do.
        ref::Surface on_plane = s;
        on_plane.normal = shading_normal(f, p.b, s.view, true);
        flat.add(sent_of(on_plane, light), 1.0);
        const leaves::Sums round =
            leaves::leaves(s, up, light, std::fabs(s.normal.y), 72, 0.5, true, true);
        turned.add(Sent{round.light * (1.0 / round.area), Dvec3{}}, 1.0);
        const Sent card = law_of(s, up, light);
        law.add(card, 1.0);
        const gfx::SwardCard facing = gfx::sward_card_of(Vec3{0.0f, 1.0f, 0.0f}, narrow(s.view));
        const f64 share = wide(facing.facing), n_y = wide(facing.normal.y);
        const Dvec3 card_ambient = ambient_of(
            s,
            (hemisphere.along(n_y) * (1.0 + share) + hemisphere.along(-n_y) * (1.0 - share)) * 0.5,
            wide(facing.n_dot_v));
        law_whole.add(card.diffuse + card.lobe + card_ambient);
        // The law with its lobe summed round the whole turn rather than at six leaves.
        const leaves::Sums dense =
            leaves::leaves(s, up, light, wide(gfx::k_sward_card_up), 180, 0.5, false, true);
        const Dvec3 dense_lobe = dense.light * (1.0 / dense.area);
        law_dense.add(Sent{card.diffuse, dense_lobe}, 1.0);
        dense_whole.add(card.diffuse + dense_lobe + card_ambient);
        law_ambient.add(card_ambient);
      }
      for (const Pixel& p : seen_finer) {
        const Facet& f = near_form.facets[p.facet];
        ref::Surface s = blade;
        s.view = -p.dir;
        s.normal = shading_normal(f, p.b, s.view);
        const Sent sent = sent_of(s, light);
        fine.add(sent, 1.0);
        fine_lit.add(grid.blocked(p.dir * p.t, p.facet, 1e-4) ? Sent{} : sent, 1.0);
      }
      const f64 y_a = ref::luminance(every.mean()), y_b = ref::luminance(eye_sees.mean());
      const f64 y_c = ref::luminance(lit.mean()), y_law = ref::luminance(law.mean());
      say(text(
          "%s | sun %s | sun's share, luminance: (a) every blade %.5f (b) seen %.5f (c) seen "
          "and lit %.5f | law %.5f | law over blades (a) %.3f (b) %.3f (c) %.3f | lit %.3f, "
          "faces turned to the sun %.3f",
          pose.c_str(), sun.name, y_a, y_b, y_c, y_law, y_law / y_a, y_law / y_b, y_law / y_c,
          static_cast<f64>(lit_pixels) / seen.size(), static_cast<f64>(sunward) / seen.size()));
      const f64 y_fine = ref::luminance(fine.mean()), y_fine_c = ref::luminance(fine_lit.mean());
      CHECK(y_fine_c <= y_fine);
      if (whole_table) {
        say(
            text("%s | sun %s | at four times the rows (%u pixels): (b) %.5f (c) %.5f | law over "
                 "blades (b) %.3f (c) %.3f",
                 pose.c_str(), sun.name, seen_finer.size(), y_fine, y_fine_c, y_law / y_fine,
                 y_law / y_fine_c));
      }
      const f64 one = 1.0 / seen.size();
      say(text(
          "%s | sun %s | halves, luminance: diffuse blades %.5f law %.5f, lobe blades %.5f law "
          "%.5f, the law's lobe round the whole turn %.5f (law over blades (b) with it %.3f)",
          pose.c_str(), sun.name, ref::luminance(eye_sees.diffuse) * one,
          ref::luminance(law.diffuse) * one, ref::luminance(eye_sees.lobe) * one,
          ref::luminance(law.lobe) * one, ref::luminance(law_dense.lobe) * one,
          ref::luminance(law_dense.mean()) / y_b));
      say(
          text("%s | sun %s | of (b): on the triangles' planes %.3f; its inclinations at every "
               "azimuth %.3f",
               pose.c_str(), sun.name, ref::luminance(flat.mean()) / y_b,
               ref::luminance(turned.mean()) / y_b));
      say(text(
          "%s | sun %s | by the maps with the ground their only caster: lit %.3f, whole pixel L* "
          "%.2f | captured %.2f | pixels by the cascade read %u/%u/%u/%u, texels %.3f/%.3f/%.3f"
          "/%.3f m",
          pose.c_str(), sun.name, maps_share / std::max(1u, sunward), whole_maps.l(), sun.maps_near,
          in_cascade[0], in_cascade[1], in_cascade[2], in_cascade[3],
          wide(maps.cascades[0].texel_world), wide(maps.cascades[1].texel_world),
          wide(maps.cascades[2].texel_world), wide(maps.cascades[3].texel_world)));
      if (whole_table) {
        // The flight's arithmetic on this picture's own pixels, against the sums above.
        const f64 left = whole.luminance() - flown.luminance();
        say(
            text("%s | sun %s | the flight's arithmetic on this picture: ambient %.5f of %.5f, sun "
                 "%.5f of %.5f, %u normals turned of %u",
                 pose.c_str(), sun.name, flown.luminance(), near_ambient.luminance(), left, y_b,
                 turned_round, seen.size()));
        CHECK(std::fabs(flown.luminance() - near_ambient.luminance()) <=
              1e-6 * near_ambient.luminance());
        CHECK(std::fabs(left - y_b) <= 1e-6 * near_ambient.luminance());
        ref::Surface middle = blade;
        middle.view = ref::normalize(Dvec3{0.0, k_eye_m, 25.0});
        const auto tilted_to = [&](f64 degrees) {
          const leaves::Sums tilted = leaves::leaves(
              middle, up, light, std::cos(degrees * k_pi_d / 180.0), 180, 0.5, true, true);
          return ref::luminance(tilted.light) / tilted.area;
        };
        const auto spread_at = [&](f64 chi) {
          return ref::luminance(leaves::near_form_direct(middle, up, light, chi));
        };
        say(
            text("%s | sun %s | the one inclination that gives (b): %s deg at four times the rows, "
                 "%s at the captures' | the chi: %s, %s",
                 pose.c_str(), sun.name, crossings(tilted_to, y_fine, 0.0, 90.0, 45).c_str(),
                 crossings(tilted_to, y_b, 0.0, 90.0, 45).c_str(),
                 crossings(spread_at, y_fine, 0.1, 4.0, 20).c_str(),
                 crossings(spread_at, y_b, 0.1, 4.0, 20).c_str()));
        f64 spread[3];
        for (u32 k = 0; k < 3; ++k)
          spread[k] = spread_at(0.5 + 0.25 * k) / y_fine;
        say(text(
            "%s | sun %s | the whole spread over blades (b at four times the rows): chi 0.50 %.3f, "
            "0.75 %.3f, 1.00 %.3f",
            pose.c_str(), sun.name, spread[0], spread[1], spread[2]));
      }
      say(
          text("%s | sun %s | ambient, luminance: blades %.5f, law %.5f, law over blades %.3f | "
               "whole pixel L*: blades lit %.2f, blades shadowed %.2f, law on the blade's albedo "
               "%.2f, with its lobe round the whole turn %.2f | captured near form %.2f by rays, "
               "%.2f by maps",
               pose.c_str(), sun.name, near_ambient.luminance(), law_ambient.luminance(),
               law_ambient.luminance() / near_ambient.luminance(), whole.l(), whole_lit.l(),
               law_whole.l(), dense_whole.l(), sun.traced_near, sun.maps_near));
      CHECK(y_c <= y_b);
    }
  }

  // ---- the cards: the count the captures give, and the atlas ------------------------------------
  const Cut cards = cut_of(data, 0, 1000.0f, wind);
  REQUIRE(cards.facets.size() > 0);
  CHECK(cards.by_level[0] + cards.by_level[1] == 0);
  const u32 material = cards.facets[0].material;
  const ref::Surface card = surface_of(source, material);
  Atlas atlas;
  std::string why;
  REQUIRE_MESSAGE(read_atlas(source, material, atlas, why), why);
  // The ray path's alpha test, a tap of level 0, and the rasterizers', one at the level of the
  // footprint's shorter axis (alpha_mask.slang).
  const auto by_rays = [&](const Facet& f, const Pixel& p) {
    const Vec2 uv = uv_at(f, p.b);
    Dvec3 rgb;
    f64 a = 0.0;
    atlas.tap(0, wide(uv.x), wide(uv.y), rgb, a);
    return a >= atlas.cutoff;
  };
  const auto by_raster = [&](const Facet& f, const Pixel& p) {
    Dvec3 rgb;
    f64 a = 0.0;
    anisotropic(atlas, uv_at(f, p.b),
                mask_footprint(footprint(f, p, eye, atlas.levels[0]), atlas.levels[0]), rgb, a);
    return a >= atlas.cutoff;
  };
  // Whether a level of the driver's own choosing gives the captures' count by maps.
  std::string by_shift;
  for (i32 shift = -2; shift <= 2; ++shift) {
    const auto shifted = [&](const Facet& f, const Pixel& p) {
      Dvec3 rgb;
      f64 a = 0.0;
      anisotropic(atlas, uv_at(f, p.b),
                  mask_footprint(footprint(f, p, eye, atlas.levels[0]), atlas.levels[0]), rgb, a,
                  shift);
      return a >= atlas.cutoff;
    };
    by_shift += text(" %u", picture(cards.facets, eye, -k_eye_m, shifted).size());
  }
  const Vector<Pixel> kept[2] = {picture(cards.facets, eye, -k_eye_m, by_rays),
                                 picture(cards.facets, eye, -k_eye_m, by_raster)};
  say(text(
      "cards | %u triangles; %u pixels by the rays' alpha test against 904 captured, %u by the "
      "rasterizers' against 237; atlas %u x %u, roughness %.3f",
      cards.facets.size(), kept[0].size(), kept[1].size(), atlas.levels[0].width,
      atlas.levels[0].height, card.roughness));
  CHECK(std::fabs(kept[0].size() / 904.0 - 1.0) < 0.05);
  say(text("cards | pixels by the rasterizers' alpha test read -2 to +2 levels coarser:%s",
           by_shift.c_str()));
  // The atlas's covered texels and the rest, then what the strip's pixels read of it filtered.
  Dvec3 covered, bare;
  u32 texels = 0;
  const Texels& top = atlas.levels[0];
  for (u32 i = 0; i < top.width * top.height; ++i) {
    const Dvec3 rgb{ref::srgb_to_linear(top.rgba[i * 4]), ref::srgb_to_linear(top.rgba[i * 4 + 1]),
                    ref::srgb_to_linear(top.rgba[i * 4 + 2])};
    if (top.rgba[i * 4 + 3] < atlas.cutoff * 255.0) {
      bare = bare + rgb;
      continue;
    }
    covered = covered + rgb;
    ++texels;
  }
  REQUIRE(texels > 0);
  bare = bare * (1.0 / std::max(1u, top.width * top.height - texels)) * atlas.factor;
  covered = covered * (1.0 / texels) * atlas.factor;
  const u32 blade_material = cut_of(data, 0, 0.0f, 0.0f).facets[0].material;
  const Dvec3 blade_albedo = surface_of(source, blade_material).albedo;
  const f64 y_blade = ref::luminance(blade_albedo);
  say(
      text("atlas | albedo: covered texels %.4f %.4f %.4f (%.3f of the atlas), the texels behind "
           "them %.4f %.4f %.4f, the blade %.4f %.4f %.4f | luminance, covered over blade %.3f",
           covered.x, covered.y, covered.z, static_cast<f64>(texels) / (top.width * top.height),
           bare.x, bare.y, bare.z, blade_albedo.x, blade_albedo.y, blade_albedo.z,
           ref::luminance(covered) / y_blade));
  // The last is no path of the engine's: the rays' pixels with the colour read three quarters of a
  // level coarser, to say how much of what is left a sampler's own choice of level could be.
  struct Reading {
    const char* name;
    u32 path;
    f64 coarser;
  };
  for (const Reading& reading : {Reading{"by rays", 0, 0.0}, Reading{"by maps", 1, 0.0},
                                 Reading{"by rays, 0.75 of a level coarser", 0, 0.75}}) {
    const u32 path = reading.path;
    const char* name = reading.name;
    Vector<Dvec3> albedo;
    Dvec3 sampled;
    for (const Pixel& p : kept[path]) {
      const Facet& f = cards.facets[p.facet];
      Dvec3 rgb;
      f64 a = 0.0;
      anisotropic(atlas, uv_at(f, p.b), footprint(f, p, eye, top), rgb, a, reading.coarser);
      albedo.push_back(rgb * atlas.factor);
      sampled = sampled + rgb * atlas.factor;
    }
    sampled = sampled * (1.0 / std::max(1u, albedo.size()));
    say(text("atlas | %s, the strip's pixels read %.4f %.4f %.4f, luminance over the blade's %.3f",
             name, sampled.x, sampled.y, sampled.z, ref::luminance(sampled) / y_blade));
    for (const Sun& sun : k_suns) {
      const Dvec3 light = ref::dvec3(sun_direction(sun.azimuth, sun.elevation));
      const Hemisphere hemisphere = hemisphere_of(data, light);
      const ShadowCascades maps = cascades_of(light);
      f64 lit_share = 0.0;
      Colour whole, of_blade, card_ambient, flown;
      for (u32 i = 0; i < kept[path].size(); ++i) {
        ref::Surface s = card;
        s.view = -kept[path][i].dir;
        const gfx::SwardCard facing = gfx::sward_card_of(Vec3{0.0f, 1.0f, 0.0f}, narrow(s.view));
        const f64 share = wide(facing.facing), n_y = wide(facing.normal.y);
        const Dvec3 ambient =
            (hemisphere.along(n_y) * (1.0 + share) + hemisphere.along(-n_y) * (1.0 - share)) * 0.5;
        f64 lit = 1.0;
        if (path == 1) {
          const Pixel& hit = kept[path][i];
          // Under the law the lookup leaves a card on the side the sun is on.
          const Dvec3 card_plane = cards.facets[hit.facet].plane;
          u32 which = 0;
          lit = maps_lit(maps, hit.dir * hit.t,
                         ref::dot(card_plane, light) < 0.0 ? -card_plane : card_plane, -k_eye_m,
                         which);
        }
        lit_share += lit / kept[path].size();
        for (u32 k = 0; k < 2; ++k) {
          s.albedo = k == 0 ? albedo[i] : blade_albedo;
          const Sent sent = law_of(s, up, light);
          (k == 0 ? whole : of_blade)
              .add((sent.diffuse + sent.lobe) * lit + ambient_of(s, ambient, wide(facing.n_dot_v)));
          if (k == 0) card_ambient.add(ambient_of(s, ambient, wide(facing.n_dot_v)));
        }
        flown.add(apart_of(true, encoded(albedo[i]), Dvec3{}, s.view, hemisphere).ambient);
      }
      CHECK(std::fabs(flown.luminance() - card_ambient.luminance()) <=
            1e-6 * card_ambient.luminance());
      say(
          text("cards | sun %s | %s, whole pixel L* under the law: %.2f with the atlas, %.2f with "
               "the blade's albedo, lit %.3f | captured %.2f",
               sun.name, name, whole.l(), of_blade.l(), lit_share,
               path == 0 ? sun.traced_cards : sun.maps_cards));
    }
  }

  say(text("the case took %.1f s", seconds_since(begun)));
}

// **The flight. NOT RUN on a graphics card.** It takes the strip apart on
// a card, near form and cards under the law, for the three suns by rays and by maps: the pixels,
// the linear picture (`DisplayEncoding::Linear`), the sun's shadow alone and the albedo alone. The
// ambient is worked out from the captured normal and albedo by `apart_of`, which the case above
// holds to its own sums, and the sun's share is what is left. Skipped by the suites; `--no-skip
// -tc="sward blades: the flight*"` runs it.
TEST_CASE("sward blades: the flight that takes sun, shadow, ambient and albedo apart" *
          doctest::skip()) {
  using engine::renderer::shadow_fixture::Gpu;
  const test::TempDir tmp("renderer_sward_blades_flight");
  REQUIRE(tmp.ok());
  const std::string patch = slashes(tmp.file("patch.flora.json"));
  const std::string ground = slashes(tmp.file("ground.gltf"));
  REQUIRE(write_patch(patch));
  {
    // sward_steps_tests.cpp's ground: 800 m square at y = 0, a brown of roughness 0.9.
    const f32 h = 400.0f;
    const f32 corners[24] = {-h, 0, -h, -h, 0, h, h, 0, h, h, 0, -h,
                             0,  1, 0,  0,  1, 0, 0, 1, 0, 0, 1, 0};
    const u16 indices[6] = {0, 1, 2, 0, 2, 3};
    std::ofstream bin(tmp.file("ground.bin"), std::ios::binary);
    bin.write(reinterpret_cast<const char*>(corners), sizeof corners);
    bin.write(reinterpret_cast<const char*>(indices), sizeof indices);
    std::ofstream f(ground, std::ios::binary);
    f << R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
      << R"("materials":[{"pbrMetallicRoughness":{"baseColorFactor":[0.11,0.085,0.05,1],)"
      << R"("metallicFactor":0,"roughnessFactor":0.9}}],"meshes":[{"primitives":[{"attributes":)"
      << R"({"POSITION":0,"NORMAL":1},"indices":2,"material":0}]}],"accessors":[)"
      << R"({"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[-400,0,-400],)"
      << R"("max":[400,0,400]},{"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},)"
      << R"({"bufferView":2,"componentType":5123,"count":6,"type":"SCALAR"}],"bufferViews":[)"
      << R"({"buffer":0,"byteOffset":0,"byteLength":48},{"buffer":0,"byteOffset":48,)"
      << R"("byteLength":48},{"buffer":0,"byteOffset":96,"byteLength":12}],)"
      << R"("buffers":[{"byteLength":108,"uri":"ground.bin"}]})";
    REQUIRE(bin.good());
    REQUIRE(f.good());
  }
  struct Law {  // `renderer.sward.card_law`, read at the load and when the renderer is made
    tunables::Tunable* tunable = tunables::find("renderer.sward.card_law");
    std::string previous;
    Law() {
      REQUIRE(tunable != nullptr);
      tunable->append_value(previous);
      REQUIRE(tunable->set_from_text("true"));
    }
    ~Law() {
      if (tunable != nullptr) (void)tunable->set_from_text(previous);
    }
  } const law;
  SceneDesc desc;
  desc.meshes.push_back(ground);
  desc.meshes.push_back(patch);
  desc.ddc = slashes(tmp.file("ddc"));
  desc.cache = true;
  desc.instances.push_back(SceneInstance{});  // the ground, so the patches are 1 to 16
  add_strip(desc.instances, 1);
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  const Eye eye = eye_of(Dvec3{0.0, -k_eye_m, -30.0}, wide(k_fov_y), k_width, k_height);
  // Below the cook: a device open here holds the card's lock, and nothing above asks for one.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  // What the device can draw is asked before anything is drawn, so a flight that measured half of
  // it fails and says so: by the maps wherever the fixture opens, by rays where it can trace.
  u32 tiers = 0;
  std::string by, lacking;
  for (const bool traced : {true, false}) {
    RenderSettings settings;
    settings.raster = traced ? RasterMode::RayTrace : RasterMode::Hardware;
    settings.shadows = traced ? ShadowMode::RayTraced : ShadowMode::Cascaded;
    ResolvedSettings resolved;
    resolve_settings(settings, gpu.device.features(), &data, resolved);
    const RenderAvailability here = check_availability(resolved, gpu.device.features());
    if (here != RenderAvailability::Ok) {
      lacking += std::string("; not ") + (traced ? "rays: " : "maps: ") +
                 unavailable_reason(here, gpu.device);
      continue;
    }
    by += std::string(tiers > 0 ? " and " : "") + (traced ? "rays" : "maps");
    ++tiers;
  }
  const u32 expected = tiers * static_cast<u32>(std::size(k_suns));
  say(text("flight | expect %u FLIGHT lines: by %s, three suns, near form and cards%s",
           expected * 2, tiers > 0 ? by.c_str() : "nothing", lacking.c_str()));
  constexpr gfx::ResolveMode k_modes[4] = {gfx::ResolveMode::Shaded, gfx::ResolveMode::Shadow,
                                           gfx::ResolveMode::Albedo, gfx::ResolveMode::Normals};
  u32 measured = 0;
  for (const bool traced : {true, false}) {
    for (const Sun& sun : k_suns) {
      CAPTURE(sun.name);
      CapturedFrame shots[2][4];  // near form, cards; one a mode
      bool drawn = true;
      for (u32 mode = 0; mode < 4 && drawn; ++mode) {
        RenderSettings settings;
        settings.raster = traced ? RasterMode::RayTrace : RasterMode::Hardware;
        settings.shadows = traced ? ShadowMode::RayTraced : ShadowMode::Cascaded;
        settings.lights = false;
        settings.lod_fade = 0.0f;
        settings.dither = false;
        settings.view_mode = static_cast<u32>(k_modes[mode]);
        settings.sun_azimuth_deg = static_cast<f32>(sun.azimuth);
        settings.sun_elevation_deg = static_cast<f32>(sun.elevation);
        ResolvedSettings resolved;
        resolve_settings(settings, gpu.device.features(), &data, resolved);
        if (check_availability(resolved, gpu.device.features()) != RenderAvailability::Ok ||
            !resolved.flora_motion) {
          MESSAGE(std::string(sun.name) << ": not on this device");
          drawn = false;
          break;
        }
        GpuScene scene;
        REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
        SceneRenderer renderer;
        SceneRenderer::Desc rd;
        rd.width = k_width;
        rd.height = k_height;
        rd.color_format = gfx::Format::R16G16B16A16Sfloat;
        rd.display = gfx::DisplayEncoding::Linear;
        REQUIRE_MESSAGE(renderer.create(gpu.device, scene, resolved, rd, &error), error);
        FrameDesc frame;
        frame.camera.position =
            absolute(WorldPos::origin(), Vec3{0.0f, static_cast<f32>(k_eye_m), 0.0f});
        frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, -30.0f});
        CaptureChannels channels;
        channels.color = false;
        channels.light = true;
        channels.ids = true;
        for (u32 form = 0; form < 2; ++form) {
          frame.lod_px = form == 0 ? 0.5f : 1000.0f;
          REQUIRE_MESSAGE(renderer.capture(frame, channels, shots[form][mode], &error), error);
          REQUIRE_MESSAGE(renderer.capture(frame, channels, shots[form][mode], &error), error);
        }
        renderer.destroy();
        scene.destroy();
      }
      if (!drawn) continue;
      const Hemisphere hemisphere =
          hemisphere_of(data, ref::dvec3(sun_direction(sun.azimuth, sun.elevation)));
      for (u32 form = 0; form < 2; ++form) {
        Colour whole, ambient, base;
        f64 lit = 0.0;
        u32 asked = 0;
        const Vector<u32>& ids = shots[form][0].ids;
        for (u32 px = 0; px < k_width * k_height; ++px) {
          const u32 instance = ids[px * k_id_words];
          if (instance < 1 || instance > 16) continue;
          const auto read = [&](u32 mode) {
            const Vector<f32>& light = shots[form][mode].light;
            return Dvec3{wide(light[px * 3]), wide(light[px * 3 + 1]), wide(light[px * 3 + 2])};
          };
          const Dvec3 view = -eye.ray(px % k_width + 0.5, px / k_width + 0.5);
          const Apart apart = apart_of(form == 1, read(2), read(3), view, hemisphere);
          whole.add(read(0));
          ambient.add(apart.ambient);
          base.add(apart.albedo);
          // Mid grey is a face turned from the sun, which asks nothing.
          const f64 shadow = read(1).x;
          if (std::fabs(shadow - 0.5) > 1e-3 || form == 1) {
            lit += shadow;
            ++asked;
          }
        }
        REQUIRE(whole.pixels > 0);
        say(text(
            "FLIGHT | %s | sun %s | %s | %u pixels | luminance whole %.5f = ambient %.5f + sun "
            "%.5f | the sun reaches %.3f of %u asked | albedo %.4f %.4f %.4f | L* %.2f",
            traced ? "rays" : "maps", sun.name, form == 0 ? "near form" : "cards", whole.pixels,
            whole.luminance(), ambient.luminance(), whole.luminance() - ambient.luminance(),
            lit / std::max(1u, asked), asked, base.linear.x / base.pixels,
            base.linear.y / base.pixels, base.linear.z / base.pixels, whole.l()));
      }
      ++measured;
    }
  }
  CHECK(measured > 0);
  CHECK_MESSAGE(measured == expected, "G329 | flight | by " << by << ": " << measured
                                                            << " configurations measured of "
                                                            << expected << lacking);
}

#endif  // ENGINE_RENDERER_TESTS_FLORA
