#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/water_reflect.h>

namespace engine::renderer {

namespace {

tunables::Int water_reflect{
    "renderer.water.reflect", 1, 0, 3,
    "The water reflects the scene through one ray a water pixel where the device traces: 0 off "
    "(the sky alone), 1 on, 2 on in even frames and off in odd ones, 3 a cycle of four frames: "
    "off, on with no shadow "
    "ray, at half rate, at every pixel - to measure them from one flight (water.md, Shading; "
    "R129)"};
tunables::Bool water_reflect_volume{
    "renderer.water.reflect_volume", true,
    "Build what the camera reflected in the water's plane sees into the frame's structures as "
    "casters, so the water reflects what no view holds (water.md, Shading; R129)"};
tunables::Int water_reflect_shadow{
    "renderer.water.reflect_shadow", 1, 0, 3,
    "The reflected surface's sun shadow: 0 none, 1 one ray at half rate (a checkerboard of each "
    "2x2 block), 2 one ray every pixel; 3 the diagnostic, each water pixel a colour saying what "
    "its rays met: red the rippled ray met nothing, green it met a surface, blue added where the "
    "flat mirror's ray met one (water.md, Reflections of the scene; R129)"};
// R329: the shortcut by halves. The choices `false` and `true` keep R325's two values; `ambient`
// and `root` draw one half each, so the owner can judge each by eye.
enum class WaterReflectLite : u32 { Off, Both, Ambient, Root };
constexpr const char* k_water_reflect_lite_choices[] = {"false", "true", "ambient", "root"};
tunables::Enum<WaterReflectLite> water_reflect_lite{
    "renderer.water.reflect_lite", WaterReflectLite::Off, k_water_reflect_lite_choices,
    "A shortcut, off until the owner has judged its picture by eye, and read when the renderer "
    "is made (on is a second resolve pipeline): what a water pixel's reflection meets is shaded "
    "by fewer terms. true: both halves, R325's; ambient: the sky's harmonics without the bounce's "
    "cache; root: the ground's root material without its layers or the shore's wet band "
    "(resolve-in-passes.md, The water's own rays; R325, R329)"};
tunables::Float water_live_relief{
    "renderer.water.live_relief_mm", 0.0, 0.0, 50.0,
    "A look, off until the owner has judged it: a ground relief in millimetres packed into every "
    "terrain layer's entry at the load, which thin live water's film takes as the depth it is "
    "whole at in place of 2 mm, so a film thinner than the grains stand draws wet ground and not "
    "yet the sheet; 0 packs none (water-shading.md, Thin live water on the ground; R273)"};
// W373 and W375: the four answers in the order of `gfx::k_water_shore_fade_*`, so a choice's index
// is the specialization constant's value.
enum class WaterShoreFade : u32 { Baked, Both, Neither, Mirror };
constexpr const char* k_water_shore_fade_choices[] = {"baked", "both", "neither", "mirror"};
tunables::Enum<WaterShoreFade> water_shore_fade{
    "renderer.water.shore_fade", WaterShoreFade::Baked, k_water_shore_fade_choices,
    "Which still water fades its top in from the waterline, looks the owner judges on "
    "pictures, set before the renderer is made (a value off the default is its own resolve "
    "pipelines): baked, the default, fades a baked body's reflection in over its shore_m and a "
    "live body's not at all; both fades a live body's too, from the state's waterline; neither "
    "fades no still body's, its top whole past the last 3 cm of depth; mirror keeps the level "
    "reflection of both whole from 2 mm of depth, what is under it thinning in by the water's own "
    "absorption and scattering (water.md, The shore; W373, W375)"};
tunables::Bool water_reflect_pass{
    "renderer.water.reflect_pass", false,
    "An instrument, set before the renderer is made: the water's reflection rays and the shading "
    "of what they meet in a compute pass of its own, whose radiance the resolve reads in place of "
    "tracing; the picture is meant to be the same bytes. On makes one more pipeline, resolve "
    "pipelines of their own and 24 bytes a pixel of buffer; refused where the device does not "
    "trace the shadows, the scene has no water or the picture is resampled (resolve-in-passes.md, "
    "The water's reflection in a pass; R380)"};

}  // namespace

bool fit_water_reflect_volume(const Mat4& view_proj, f32 level, f32 reach,
                              const CasterBounds& bounds, CasterVolume& out) noexcept {
  out = CasterVolume{};
  // The eye is the frame's origin: under the plane it sees no reflection of what stands above.
  if (!(level < 0.0f)) return false;
  Plane frustum[6];
  if (!closed_frustum(view_proj, bounds, frustum)) return false;
  // A point q is in the mirrored frustum when its mirror p = (q.x, 2 level - q.y, q.z) is in the
  // frustum: n.p + d = (n.x, -n.y, n.z).q + (d + 2 level n.y).
  for (u32 i = 0; i < 6; ++i) {
    const Plane& p = frustum[i];
    out.planes[i] =
        Plane{Vec3{p.normal.x, -p.normal.y, p.normal.z}, p.d + 2.0f * level * p.normal.y};
  }
  // Only what stands above the water is in it.
  out.planes[6] = Plane{Vec3{0.0f, 1.0f, 0.0f}, -level};
  out.plane_count = 7;
  if (reach > 0.0f) out.reach = Vec4{0.0f, 0.0f, 0.0f, reach};
  return true;
}

bool water_reflect_tunable(u64 frame_index) noexcept {
  switch (water_reflect.get()) {
    case 0: return false;
    case 2: return (frame_index & 1u) == 0u;
    case 3: return (frame_index & 3u) != 0u;
    default: return true;
  }
}

bool water_reflect_volume_tunable() noexcept { return water_reflect_volume.get(); }

u32 water_reflect_lite_word() noexcept {
  switch (water_reflect_lite.get()) {
    case WaterReflectLite::Off: return 0u;
    case WaterReflectLite::Both: return gfx::k_resolve_diagnose_water_reflect_lite;
    case WaterReflectLite::Ambient: return gfx::k_resolve_diagnose_water_reflect_lite_ambient;
    case WaterReflectLite::Root: return gfx::k_resolve_diagnose_water_reflect_lite_root;
  }
  return 0u;
}

u32 water_shore_fade_tunable() noexcept {
  static_assert(static_cast<u32>(WaterShoreFade::Both) == gfx::k_water_shore_fade_both);
  static_assert(static_cast<u32>(WaterShoreFade::Neither) == gfx::k_water_shore_fade_neither);
  static_assert(static_cast<u32>(WaterShoreFade::Mirror) == gfx::k_water_shore_fade_mirror);
  return static_cast<u32>(water_shore_fade.get());
}

void water_shore_fade_specialize(gfx::Specialization& spec, bool water) noexcept {
  const u32 value = water_shore_fade_tunable();
  if (water && value != gfx::k_water_shore_fade_baked)
    spec.set(gfx::k_spec_water_shore_fade, value);
}

void water_shore_fade_specialize_class(gfx::Specialization& spec, u32 resolve_class) noexcept {
  water_shore_fade_specialize(spec, (gfx::k_resolve_class_water_mask & (1u << resolve_class)) != 0);
}

bool water_reflect_pass_tunable() noexcept { return water_reflect_pass.get(); }

void water_reflect_pass_specialize(gfx::Specialization& spec, bool on) noexcept {
  if (on) spec.set(gfx::k_spec_water_reflect_pass, true);
}

void water_reflect_pass_specialize_class(gfx::Specialization& spec, bool on,
                                         u32 resolve_class) noexcept {
  water_reflect_pass_specialize(
      spec, on && (gfx::k_resolve_class_water_mask & (1u << resolve_class)) != 0);
}

const char* water_reflect_pass_module(bool terrain, bool stochastic) noexcept {
  if (terrain)
    return stochastic ? "water_reflect_pass_terrain_stochastic" : "water_reflect_pass_terrain";
  return stochastic ? "water_reflect_pass_stochastic" : "water_reflect_pass";
}

f32 water_live_relief_tunable_m() noexcept {
  return static_cast<f32>(water_live_relief.get() * 0.001);
}

u32 water_reflect_shadow_flags(u64 frame_index) noexcept {
  const i64 rate = water_reflect.get() == 3 ? static_cast<i64>(frame_index & 3u) - 1
                                            : static_cast<i64>(water_reflect_shadow.get());
  switch (rate) {
    case 0: return gfx::k_shadow_water_reflect_unshadowed;
    case 2: return gfx::k_shadow_water_reflect_full;
    // Both rate bits, which no rate sets: the shader's diagnostic (water_reflect.slang).
    case 3: return gfx::k_shadow_water_reflect_full | gfx::k_shadow_water_reflect_unshadowed;
    default: return 0u;
  }
}

}  // namespace engine::renderer
