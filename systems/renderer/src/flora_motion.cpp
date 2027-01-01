// The flora stage's CPU half (flora_motion.h; renderer.md, "The flora stage").
#include <domain/geometry/flora_species.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/gi_cache.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/flora_water.h>
#include <systems/renderer/scene.h>

#include <bit>
#include <cmath>

namespace engine::renderer {
namespace {

tunables::Bool flora_motion{"renderer.flora.motion", true,
                            "Sway the generated trees in the wind and bend them away from the "
                            "walker (renderer.md, \"The flora stage\"); false draws them rigid"};
tunables::Float flora_wind_strength{
    "renderer.flora.wind_strength", 1.0, 0.0, static_cast<f64>(k_flora_max_wind),
    "The wind's strength over its record's mean for the trees of a scene whose ground says no wind "
    "(0 calm, 1 a mean day of 5 m/s, 8.4 the 42 m/s the sway holds at)"};
// **The storm the trees are built for** (flora.md, "Motion in a storm"; W154): the strength over
// the mean day the sway is held at and every swaying instance's spheres are padded for, read when
// a tree's motion contract is read (a load, a tile). The default is the whole of the law, 42 m/s;
// the padding it takes is the page's cost, and 2 is main's before W154 (10 m/s) for an operator
// who wants that padding back and will not see a storm.
tunables::Float flora_storm_strength{
    "renderer.flora.storm_strength", static_cast<f64>(k_flora_max_wind), 0.0,
    static_cast<f64>(k_flora_max_wind),
    "The wind's strength over the 5 m/s mean day the trees' sway is held at and their bounds are "
    "padded for (W154; 8.4, 42 m/s, the whole storm; 2, the 10 m/s held before it); read at the "
    "load"};
// **A step of the padding ladder** (W154-2; renderer.md, "What a storm costs"): how many swaying
// instances' records a step rewrites in one frame. A step rewrites every swaying instance's record
// once; past this many it is spread over frames, the sway held at the lower rung until the last is
// written. 16,384 records is 1.5 MB of the frame's record upload.
tunables::Int flora_padding_records{"renderer.flora.padding_records", 16384, 1, 1 << 24,
                                    "Swaying instances' records a step of the trees' padding "
                                    "ladder rewrites in one frame (W154-2); "
                                    "a step past it is spread over frames"};
tunables::Float flora_wind_deg{"renderer.flora.wind_deg", 0.0, -360.0, 360.0,
                               "Where that wind blows to: degrees in the ground plane from +x "
                               "towards +z"};
// **The streamed trees** (renderer.md, "Streamed trees sway"; roadmap W74). A tree a streamed world
// hands over with its tile sways as a loaded one does; `tail` false draws the tail rigid, as before
// W74, for a before-and-after. `sway_m` is the farthest ring floor whose distance form still sways;
// 0, the default, sways the inner ring's full meshes alone. The second ring's sway is visible (at
// 48 m a 0.24 m frond tip is five pixels at 900 lines), but in the v8 forest that ring holds 5,122
// swaying plants at the hardwoods view against the first ring's 261, and took the frame from 8.2
// to 9.3 ms of GPU (renderer.md, "Streamed trees sway", the costs): an operator's choice, not a
// default. At 100 m a 0.1 m flutter is about a pixel, so past that no ring should sway at all.
tunables::Bool flora_tail{"renderer.flora.tail", true,
                          "Sway the trees a streamed world hands over with their tiles, as the "
                          "loaded ones do; false draws the tail rigid (renderer.md, \"Streamed "
                          "trees sway\")"};
tunables::Float flora_sway_m{"renderer.flora.sway_m", 0.0, 0.0, 100'000.0,
                             "Metres: a ring's distance form of a tree sways when the ring's tiles "
                             "come nearer the camera than this, and is drawn rigid past it"};

// **The sward's hand-off by distance** (renderer.md, "The hand-off by distance"; G136): where a
// patch placed as its near form and its card hands over, the band's centre and width. Read when an
// instance is placed (a tile written, a scene loaded), so a change reaches the tiles written after
// it. Defaults judged on the owner's v36 view: the near form's blades read as blades to about 25 m
// at 4K and 70 degrees, and an 8 m band is wide enough that its thinning is not seen as a line.
tunables::Float sward_near_m{"renderer.flora.sward_near_m", 25.0, 0.0, 600.0,
                             "Metres: the centre of the band over which a sward patch's near form "
                             "thins out and its card thickens in (G136)"};
// The width rides in ten bits of 2 cm steps of the record's band word beside G272's density share
// and G278's edge (`gfx::k_band_width_mask`, 20.46 m), so the tunable refuses more than the word
// holds; an odd centimetre of width is the step below it.
tunables::Float sward_fade_m{"renderer.flora.sward_fade_m", 8.0, 0.0, 20.46,
                             "Metres: the width of the sward's hand-off band, at most 20.46 (the "
                             "record's word holds it in 2 cm steps); 0 switches at the centre"};
// **G249's candidates, each off** (docs/experiments/grass-shadows-g249.md): the sward's blades
// traced as casters inside a radius, and a contact shadow marched in screen space towards the sun.
tunables::Float sward_caster_m{
    "renderer.sward.caster_m", 0.0, 0.0, 200.0,
    "Metres: a field-kind instance (a {false, 1, true} species: the sward, the meadow, litter, "
    "the wetland and water plants, the alpine mats) whose origin is nearer the eye "
    "than this is met by the lights' rays where the ray path builds it (--raster rt); 0, the "
    "default, keeps the caster policy's never (G249 candidate d)"};
// **The first cut of what they cost** (G268; grass-shadows-g249.md, "8. What the sward's shadows
// cost"), a shortcut off until the owner has walked it: the near blades shadow the sun's light and
// not the bounce's.
tunables::Bool sward_caster_sun_only{
    "renderer.sward.caster_sun_only", false,
    "With renderer.sward.caster_m, the near blades are met by the sun's rays only: the bounce's "
    "rays pass them, as with the radius 0 (G268, a shortcut); false, the default, meets them with "
    "every light's"};
// **A coarser caster for the near blades** (G269; grass-shadows-g249.md, section 9), a shortcut off
// until the owner has walked it: the near field's own caster records at a cut of this world error,
// and its drawn blades met by no light's ray.
tunables::Float sward_caster_error_m{
    "renderer.sward.caster_error_m", 0.0, 0.0, 1000.0,
    "Metres: with renderer.sward.caster_m and renderer.rt.caster_instances on the ray path, a "
    "field-kind instance inside the radius "
    "is met by the lights' rays through a caster cut of its own whose world error may reach this "
    "(the coarse ribbons from about 0.012 m, the cards from 0.1 m), not through the drawn blades "
    "(G269, a shortcut); 0, the default, casts the drawn blades"};
tunables::Float sward_contact_m{
    "renderer.sward.contact_m", 0.0, 0.0, 4.0,
    "Metres: the length of the sun's contact shadow marched through the visibility buffer from a "
    "field-kind pixel and the ground near the eye; 0, the default, is off (G249 candidate c)"};
tunables::Int sward_contact_steps{"renderer.sward.contact_steps", 16, 1, 64,
                                  "The contact shadow's samples along its length (G249)"};
tunables::Float sward_contact_thickness_m{
    "renderer.sward.contact_thickness_m", 0.03, 0.001, 1.0,
    "Metres: how deep behind its visible surface an occluder is taken to be by the contact "
    "shadow (G249)"};
tunables::Float sward_contact_reach_m{
    "renderer.sward.contact_reach_m", 30.0, 0.0, 600.0,
    "Metres from the eye inside which the contact shadow is marched (G249)"};
// **The canopy's own attenuation** (G250; docs/experiments/grass-shadows-g249.md, "12. The canopy's
// own attenuation (G250)"), off until the owner has walked it. The range is the grassland survey's
// (Scurlock, Asner and Gower 2001: 0.29 to 5.0) with room past it; the sward's forms carry 1.5 to 4
// (flora.md, "Near and far").
tunables::Float sward_canopy_leaf_area{
    "renderer.sward.canopy_lai", 0.0, 0.0, 8.0,
    "The leaf area index of the canopy a field-kind patch (the sward, the meadow) stands for: a "
    "pixel of it takes the sun through the gap law for the leaf area above its height in its "
    "blade, so the base darkens at a low sun as a real sward's does (G250; 1.5 to 4 for the "
    "sward's forms); a mesh that states its own leaf area takes that and only the switch from here "
    "(G304); 0, the default, is off"};
// **Light through a blade** (G237; docs/experiments/grass-kinds.md, "7. Light through a blade"):
// off until the owner has walked it.
tunables::Bool sward_transmission{
    "renderer.sward.transmission", false,
    "A sward's blades transmit a grass leaf's share of what they reflect, so a blade lit from "
    "behind glows (G237); read at the load. false, the default, draws them as sheets lit from the "
    "front alone"};
// **A sward vertex's own shade** (G245; docs/experiments/grass-kinds.md, "The vertex's own shade"):
// off until the owner has walked it.
tunables::Bool sward_vertex_shade{
    "renderer.sward.vertex_shade", false,
    "A mesh's vertices that carry a sward's shade (the container's section 41) draw it: the base "
    "takes less of the sky's and the bounce's light, fading out by the start of the hand-off to "
    "the cards, and a blade its own green or its straw (G245); read at the load and when the "
    "renderer is made. false, the default, keeps no record and draws one tone a kind"};
// **A sward's card shaded as its blades** (G305; docs/experiments/grass-sward.md, "The card's law
// (G305)"): off until the owner has walked it.
tunables::Bool sward_card_law{
    "renderer.sward.card_law", false,
    "A sward's distant cards take the sun, the lights and the sky as the mean of the blades they "
    "stand for, turned every way about the patch's up axis, so a card's brightness does not move "
    "as its patch turns and meets the blades' at the hand-off (G305); read at the load and when "
    "the renderer is made. false, the default, shades a card as the plane it is"};

// **The trees' shadows stop swaying past a distance** (renderer.md, "The caster policy"; R95):
// a cascade's texel past a few tens of metres is larger than a twig's travel, so a tree there can
// cast its rest pose and spare the pool pass its cascade blocks. Off by default: the measured
// option at the v8 hardwoods view is in renderer.md.
tunables::Float flora_rest_pose_cascades_m{
    "renderer.flora.rest_pose_cascades_m", 0.0, 0.0, 100'000.0,
    "Metres: a swaying instance farther than this from the eye casts its rest pose into the "
    "cascaded shadow maps (0: off; grass casts at rest by its species' policy whatever this says)"};

// **The far field at rest** (renderer.md, "The far field at rest"; R152). The owner's vantage over
// the forest wanted 618,793 cluster structures of a budget of 338,072, and nine tenths of what a
// frame builds there is the sward, every pair of it rebuilt every frame because it sways. Past
// this distance it stands still, takes no pool block and references its mesh's resident
// structures. The default is where the sway stops being a pixel's worth at 3840 x 2160 (the
// page has the measure); 0 sways the field at every distance, as before.
tunables::Float flora_field_rest_m{
    "renderer.flora.field_rest_m", 120.0, 0.0, 100'000.0,
    "Metres from the eye past which a field's blades (the sward) take no wind, so an instance "
    "wholly past it is drawn at rest with no pool block and references the ray tracing chain's "
    "resident structures (0: off; renderer.md, \"The far field at rest\")"};
tunables::Float flora_field_rest_fade_m{
    "renderer.flora.field_rest_fade_m", 40.0, 0.0, 10'000.0,
    "Metres: the band before renderer.flora.field_rest_m over which a field's sway falls to "
    "nothing, so no blade stops in one frame"};
// **The flutter eased where a blade is under a pixel** (G366; renderer.md, "The flutter eased with
// a blade's size"): off until the owner has walked it.
tunables::Float flora_flutter_ease{
    "renderer.flora.flutter_ease", 0.0, 0.0, 1.0,
    "The most of a sward blade's own flutter taken away where the blade is about a pixel wide or "
    "less on the screen (G366; 0.3 is the value it was judged at); read when the renderer is made. "
    "0, the default, eases none"};

constexpr f32 k_tau = 6.28318530717958647692f;

// A 32-bit integer hash (the "lowbias32" finalizer): the seed's phases, nothing that needs more.
// lowbias32 (Chris Wellons, hash-prospector, The Unlicense): the credit is at `hex_hash` in
// domain/gfx/shaders/hex_lattice.slang.
// engine-credit: hash-prospector
u32 hash32(u32 x) noexcept {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}
f32 unit_of(u32 h) noexcept { return static_cast<f32>(h >> 8) * (1.0f / 16777216.0f); }

struct Frame {
  Vec3 r[3];  // rows of the rotation
  Vec3 t;
};

Frame frame_of(const gfx::FloraPartPose& pose) noexcept {
  Frame f;
  for (u32 i = 0; i < 3; ++i) {
    f.r[i] = pose.rows[i].xyz();
  }
  f.t = Vec3{pose.rows[0].w, pose.rows[1].w, pose.rows[2].w};
  return f;
}

// Rodrigues as a matrix, rows: c I + s [k]x + (1 - c) k k^T.
void rotation_rows(Vec3 k, f32 angle, Vec3 (&r)[3]) noexcept {
  const f32 c = std::cos(angle);
  const f32 s = std::sin(angle);
  const f32 t = 1.0f - c;
  r[0] = Vec3{c + t * k.x * k.x, t * k.x * k.y - s * k.z, t * k.x * k.z + s * k.y};
  r[1] = Vec3{t * k.y * k.x + s * k.z, c + t * k.y * k.y, t * k.y * k.z - s * k.x};
  r[2] = Vec3{t * k.z * k.x - s * k.y, t * k.z * k.y + s * k.x, c + t * k.z * k.z};
}

Vec3 row_times(const Vec3 (&r)[3], Vec3 v) noexcept {
  return Vec3{dot(r[0], v), dot(r[1], v), dot(r[2], v)};
}

f32 clamp01(f32 v) noexcept { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

// The closest points of segments [p0, p1] and [q0, q1]: the parameters along each.
void closest_on_segments(Vec3 p0, Vec3 p1, Vec3 q0, Vec3 q1, f32& s, f32& t) noexcept {
  const Vec3 d1 = p1 - p0;
  const Vec3 d2 = q1 - q0;
  const Vec3 r = p0 - q0;
  const f32 a = dot(d1, d1);
  const f32 e = dot(d2, d2);
  const f32 f = dot(d2, r);
  if (a <= 1.0e-12f && e <= 1.0e-12f) {
    s = t = 0.0f;
    return;
  }
  if (a <= 1.0e-12f) {
    s = 0.0f;
    t = clamp01(f / e);
    return;
  }
  const f32 c = dot(d1, r);
  if (e <= 1.0e-12f) {
    t = 0.0f;
    s = clamp01(-c / a);
    return;
  }
  const f32 b = dot(d1, d2);
  const f32 denom = a * e - b * b;
  s = denom > 1.0e-12f ? clamp01((b * f - c * e) / denom) : 0.0f;
  t = (b * s + f) / e;
  if (t < 0.0f) {
    t = 0.0f;
    s = clamp01(-c / a);
  } else if (t > 1.0f) {
    t = 1.0f;
    s = clamp01((b - c) / a);
  }
}

}  // namespace

bool flora_motion_tunable() noexcept { return flora_motion.get(); }
bool flora_tail_tunable() noexcept { return flora_tail.get(); }
f32 flora_sway_m_tunable() noexcept { return static_cast<f32>(flora_sway_m.get()); }
u32 sward_handoff_band_tunable() noexcept {
  const f32 near = static_cast<f32>(sward_near_m.get());
  const f32 half = 0.5f * static_cast<f32>(sward_fade_m.get());
  return gfx::pack_handoff_band(near - half > 0.0f ? near - half : 0.0f, near + half);
}
f32 sward_caster_m_tunable() noexcept { return static_cast<f32>(sward_caster_m.get()); }
f32 sward_caster_error_m_tunable() noexcept {
  return static_cast<f32>(sward_caster_error_m.get());
}
namespace {
// G269's two words, or zeros: a radius, an error, and the frame able to keep the cut's records.
Vec2 sward_coarse(bool own_records) noexcept {
  const f32 radius = sward_caster_m_tunable();
  const f32 error = sward_caster_error_m_tunable();
  return own_records && radius > 0.0f && error > 0.0f ? Vec2{radius, error} : Vec2{};
}
}  // namespace
void sward_casters(gfx::TlasReferenceParams& references, bool own_records) noexcept {
  references.field_caster_m = sward_caster_m_tunable();
  references.field_caster_flags = references.field_caster_m > 0.0f && sward_caster_sun_only.get()
                                      ? gfx::k_field_caster_sun_only
                                      : 0u;
  if (sward_coarse(own_records).x > 0.0f)
    references.field_caster_flags |= gfx::k_field_caster_coarse;
}
Vec4 sward_cull_raster(f32 sw_px, f32 raster_mode, bool own_records) noexcept {
  const Vec2 coarse = sward_coarse(own_records);
  return Vec4{sw_px, raster_mode, coarse.x, coarse.y};
}
u32 caster_rung_meshes(std::span<const geometry::ClusterLodDesc> lod,
                       std::span<const geometry::ClusterMeshPart> parts, Vector<f32>& out) {
  out.clear();
  out.resize(static_cast<u32>(parts.size()), 0.0f);
  u32 count = 0;
  for (u32 m = 0; m < out.size(); ++m) {
    const geometry::ClusterMeshPart& part = parts[m];
    const u64 end = u64{part.first_cluster} + part.cluster_count;
    if (end > lod.size()) continue;
    for (u32 c = part.first_cluster; c < static_cast<u32>(end); ++c) {
      if (!geometry::lod_caster_only(lod[c])) continue;
      out[m] = lod[c].own_error;  // make_caster_rung gives every cluster of a rung the same one
      ++count;
      break;
    }
  }
  return count;
}
void set_sward_caster_rungs(gfx::CullParams& cull, u64 address, u32 count) noexcept {
  const bool on = cull.raster.z > 0.0f && address != 0 && count > 0;
  cull.caster_rungs = on ? address : 0;
  cull.caster_rung_count = on ? count : 0u;
}
u32 sward_gi_step_flags(const gfx::TlasReferenceParams& references) noexcept {
  return references.field_caster_m > 0.0f &&
                 (references.field_caster_flags & gfx::k_field_caster_sun_only) != 0u
             ? gfx::k_gi_step_bounce_mask
             : 0u;
}
SwardContact sward_contact_tunables() noexcept {
  SwardContact out;
  out.length_m = static_cast<f32>(sward_contact_m.get());
  out.steps = static_cast<u32>(sward_contact_steps.get());
  out.thickness_m = static_cast<f32>(sward_contact_thickness_m.get());
  out.reach_m = static_cast<f32>(sward_contact_reach_m.get());
  return out;
}
f32 sward_canopy_lai_tunable() noexcept {
  return static_cast<f32>(sward_canopy_leaf_area.get());
}
f32 sward_canopy_lai() noexcept {
  const bool casters = sward_caster_m_tunable() > 0.0f || sward_contact_tunables().length_m > 0.0f;
  return casters ? 0.0f : sward_canopy_lai_tunable();
}
u32 canopy_area_meshes(std::span<const SourceMesh> sources, Vector<gfx::CanopyArea>& out) {
  out.clear();
  out.resize(static_cast<u32>(sources.size()), gfx::CanopyArea{});
  u32 count = 0;
  for (u32 m = 0; m < out.size(); ++m) {
    const geometry::ClusterFileLeafArea& leaf = sources[m].leaf_area;
    if (leaf.canopy_centi == 0) continue;
    out[m] = gfx::canopy_area(static_cast<f64>(leaf.drawn_centi) / 100.0,
                              static_cast<f64>(leaf.canopy_centi) / 100.0);
    ++count;
  }
  return count;
}
bool sward_canopy_term() noexcept {
  return sward_canopy_lai_tunable() > 0.0f && !(sward_contact_tunables().length_m > 0.0f);
}
void set_sward_canopy(gfx::ResolveParams& resolve, u64 motion, u32 records, u64 areas, u32 count,
                      bool rays) noexcept {
  const f32 lai = sward_canopy_lai();  // the scene's one number, 0 beside the near casters: refused
  const bool table = sward_canopy_term() && areas != 0 && count > 0;
  const bool canopy = motion != 0 && (lai > 0.0f || table);
  resolve.sward_motion = canopy ? motion : 0;
  resolve.canopy_lai_over_d =
      canopy ? static_cast<f32>(static_cast<f64>(gfx::k_canopy_clumping) * static_cast<f64>(lai) /
                                gfx::canopy_denominator(static_cast<f64>(gfx::k_canopy_chi)))
             : 0.0f;
  resolve.sward_motion_vertices = canopy ? records : 0u;
  resolve.canopy_areas = canopy && table ? areas : 0;
  resolve.canopy_area_count = canopy && table ? count : 0u;
  resolve.canopy_caster_m = canopy && table && rays ? sward_caster_m_tunable() : 0.0f;
}
bool sward_transmission_tunable() noexcept { return sward_transmission.get(); }
bool sward_vertex_shade_tunable() noexcept { return sward_vertex_shade.get(); }
void sward_shade_specialize(gfx::Specialization& spec) noexcept {
  if (!sward_vertex_shade_tunable()) return;
  const f32 end_m = gfx::handoff_from_m(sward_handoff_band_tunable());
  spec.set(gfx::k_spec_sward_shade, gfx::pack_sward_shade_fade(end_m));
}
bool sward_card_law_tunable() noexcept { return sward_card_law.get(); }
void sward_card_law_specialize(gfx::Specialization& spec) noexcept {
  if (sward_card_law_tunable()) spec.set(gfx::k_spec_sward_card_law, 1u);
}
f32 flora_flutter_ease_tunable() noexcept { return static_cast<f32>(flora_flutter_ease.get()); }
void flora_flutter_ease_specialize(gfx::Specialization& spec) noexcept {
  const f32 ease = flora_flutter_ease_tunable();
  if (ease > 0.0f) spec.set(gfx::k_spec_flora_flutter_ease, std::bit_cast<u32>(ease));
}
f32 flora_flutter_pixel_scale(f32 proj_scale) noexcept {
  return flora_flutter_ease_tunable() > 0.0f && proj_scale > 0.0f ? proj_scale : 0.0f;
}
u32 flora_blade_width_word(std::span<const SceneMeshInfo> info, u32 mesh) noexcept {
  if (mesh >= info.size() || !(info[mesh].leaf_width_m > 0.0f)) return 0u;
  return std::bit_cast<u32>(info[mesh].leaf_width_m);
}
f32 flora_rest_pose_cascades_m_tunable() noexcept {
  return static_cast<f32>(flora_rest_pose_cascades_m.get());
}
FloraWindDefault flora_wind_default() noexcept {
  const f64 a = flora_wind_deg.get() * (3.14159265358979323846 / 180.0);
  return FloraWindDefault{Vec2{static_cast<f32>(std::cos(a)), static_cast<f32>(std::sin(a))},
                          static_cast<f32>(flora_wind_strength.get())};
}

u32 flora_padding_records_tunable() noexcept {
  const i64 v = flora_padding_records.get();
  return v < 1 ? 1u : static_cast<u32>(v);
}

f32 flora_rung_load(u32 rung, f32 top) noexcept {
  f32 load = k_flora_calm_load;
  for (u32 r = 0; r < rung && r + 1 < k_flora_rungs_max; ++r)
    load *= k_flora_rung_ratio;
  // The last rung is the top itself: nothing past what the scene's meshes can take.
  return top > k_flora_calm_load && load > top ? top : load;
}

u32 flora_rung_count(f32 top) noexcept {
  u32 n = 1;
  while (n < k_flora_rungs_max && flora_rung_load(n - 1, top) < top)
    ++n;
  return n;
}

f32 flora_rung_padding(f32 calm, bool field, f32 load) noexcept {
  if (!(load > k_flora_calm_load)) return calm;
  const f32 held = field && load > k_flora_field_most_load ? k_flora_field_most_load : load;
  return calm * (held / k_flora_calm_load) * (1.0f + 1.0e-6f);
}

u32 flora_rung_choose(FloraLadder& ladder, f32 demand, f64 time_s, f32 top) noexcept {
  const u32 count = flora_rung_count(top);
  // The rung that serves the ceiling: the lowest whose load holds it (rung 0 with its slack).
  u32 want = 0;
  while (want + 1 < count &&
         demand > flora_rung_load(want, top) * (want == 0 ? k_flora_calm_slack : 1.0f))
    ++want;
  if (want >= ladder.target) {
    ladder.below_since_s = -1.0;
    ladder.target = want;
    return ladder.target;
  }
  // Under the target: down one rung once the ceiling has stood under the rung below for the time.
  if (ladder.below_since_s < 0.0 || time_s < ladder.below_since_s) ladder.below_since_s = time_s;
  if (time_s - ladder.below_since_s >= k_flora_rung_down_s) {
    --ladder.target;
    ladder.below_since_s = ladder.target > want ? time_s : -1.0;
  }
  return ladder.target;
}

f32 flora_storm_hold_tunable() noexcept {
  const f32 v = static_cast<f32>(flora_storm_strength.get());
  return v < 0.0f ? 0.0f : (v > k_flora_max_wind ? k_flora_max_wind : v);
}

f32 flora_storm_load(f32 strength, f32 exponent, f32 hold) noexcept {
  const f32 most = hold < k_flora_max_wind ? (hold > 0.0f ? hold : 0.0f) : k_flora_max_wind;
  const f32 s = strength < 0.0f ? 0.0f : (strength > most ? most : strength);
  if (s <= 1.0f) return s;
  // s^b as exp(b ln s): one library call either way; the same float on every toolchain is not
  // promised by either (libm's pow and exp differ in the last bit across C libraries), and the sway
  // is presentation: nothing of it enters a hash or a container.
  return std::pow(s, exponent);
}

f32 flora_streamline_exponent(std::string_view species) noexcept {
  const auto* info = geometry::flora_species_info(species);
  if (info == nullptr) return 1.0f;
  // flora.md, "Motion in a storm": the midpoint of the two readings of the wind tunnels' crowns (a
  // drag in proportion to mass times U, b = 1; and the frontal area each kind keeps at 20 m/s,
  // b = 1.20 for hardwoods, 1.64 for conifers), and Alben et al.'s flexible fibre for a blade.
  if (info->motion == geometry::FloraMotionKind::field) return 4.0f / 3.0f;
  switch (info->id) {
    case geometry::FloraSpecies::conifer:
    case geometry::FloraSpecies::pine:
    case geometry::FloraSpecies::spruce:
    case geometry::FloraSpecies::cedar:
    case geometry::FloraSpecies::juniper:
    case geometry::FloraSpecies::fir:
    case geometry::FloraSpecies::hemlock: return 1.32f;
    default: return 1.1f;
  }
}

f32 flora_bend_cap(f32 raw, f32 most) noexcept {
  const f32 knee = 0.5f * most;
  if (!(raw > knee)) return raw;
  const f32 room = most - knee;
  return knee + room * std::tanh((raw - knee) / room);
}

f32 flora_field_load(f32 strength, f32 hold) noexcept {
  return flora_bend_cap(flora_storm_load(strength, 4.0f / 3.0f, hold), k_flora_field_most_load);
}

FloraStiffness flora_stiffness(std::string_view species) noexcept {
  const auto* info = geometry::flora_species_info(species);
  if (info == nullptr) return FloraStiffness{0, 0, 0, 0};
  return FloraStiffness{info->compliance[0], info->compliance[1], info->compliance[2],
                        info->compliance[3]};
}

bool flora_part_collides(std::span<const geometry::ClusterFileStructuralPart> structure, u32 part,
                         geometry::FloraMotionKind kind) noexcept {
  if (kind != geometry::FloraMotionKind::parts) return false;
  // Old trees without section 37 still name their trunk as part zero. A present table is
  // authoritative for every part, including zero: a flagless root is no trunk (G90).
  if (structure.empty()) return part == 0;
  if (part >= structure.size()) return false;
  // A load-bearing limb, or a part flagged a collider: a shrub's stem stout enough to stop a
  // walker (flora.md, "The shrub").
  return (structure[part].flags &
          (geometry::k_structural_load_bearing | geometry::k_structural_collider)) != 0;
}

bool flora_mesh(std::span<const geometry::ClusterFileMotionPart> parts,
                std::span<const geometry::ClusterFileStructuralPart> structure,
                std::string_view species, FloraMesh& out, std::span<const u32> ids) {
  out = FloraMesh{};
  if (parts.empty() || parts.size() > 65536u) return false;
  out.phase_id.resize(static_cast<u32>(parts.size()));
  for (u32 p = 0; p < parts.size(); ++p)
    out.phase_id[p] = ids.size() == parts.size() ? ids[p] : p;
  if (geometry::flora_species_info(species) == nullptr) return false;
  const FloraStiffness stiffness = flora_stiffness(species);
  const geometry::FloraSpeciesInfo& info = *geometry::flora_species_info(species);
  if (info.motion == geometry::FloraMotionKind::none) return false;  // it never moves
  out.field = info.motion == geometry::FloraMotionKind::field;
  out.field_compliance = stiffness.leaf;
  out.streamline = flora_streamline_exponent(species);
  out.hold = flora_storm_hold_tunable();
  const bool structured = structure.size() == parts.size();
  const u32 n = static_cast<u32>(parts.size());
  out.parts.resize(n);
  out.compliance.resize(n, 0.0f);
  out.attach.resize(n, 0.0f);
  out.reach.resize(n, 0.0f);
  out.pushable.resize(n, u8{0});
  Vector<u32> depth(n, 0u);
  for (u32 p = 0; p < n; ++p) {
    const geometry::ClusterFileMotionPart& part = parts[p];
    out.parts[p] = part;
    const bool root = part.parent == geometry::k_motion_no_parent;
    if (!root && part.parent >= p) return false;  // parents first, or the frames cannot compose
    depth[p] = root ? 0u : depth[part.parent] + 1u;
    const bool load_bearing =
        structured && (structure[p].flags & geometry::k_structural_load_bearing) != 0;
    const bool wooden = !structured || structure[p].base_radius > 0.0f;
    f32 c = depth[p] == 0 ? stiffness.trunk : depth[p] == 1 ? stiffness.limb : stiffness.twig;
    if (!wooden) c = stiffness.leaf;
    // A load-bearing part is held nearly still unless the table says it sways as its class does
    // (`k_structural_full_sway`, A45): carrying load and being held still are separate claims.
    const bool full_sway =
        structured && (structure[p].flags & geometry::k_structural_full_sway) != 0;
    if (load_bearing && !full_sway) c *= k_flora_load_bearing;
    out.compliance[p] = c;
    if (!root) {
      const geometry::ClusterFileMotionPart& parent = parts[part.parent];
      out.attach[p] =
          parent.length > 0.0f
              ? clamp01(dot(part.pivot - parent.pivot, parent.direction) / parent.length)
              : 0.0f;
    }
    const f32 wood =
        structured ? std::fmax(structure[p].base_radius, structure[p].tip_radius) : 0.0f;
    // A part with wood is reached within its wood, unless leaves or needles ride it (the table's
    // foliage flag, A45): then as far as they stand out, the reach a part with no table has.
    const f32 leaves = k_flora_leaf_reach * part.length;
    const bool foliage = structured && (structure[p].flags & geometry::k_structural_foliage) != 0;
    out.reach[p] = wood > 0.0f ? (foliage ? std::fmax(wood, leaves) : wood) : leaves;
    // A part that collides is never pushed: the walker stops at it rather than bending it.
    const bool collider = structured && (structure[p].flags & geometry::k_structural_collider) != 0;
    // Sward's contract is one parentless non-woody part per blade, including part zero.
    const bool blade = species == "sward" && structured && !wooden;
    out.pushable[p] = ((blade || (!root && p != 0)) && !load_bearing && !collider) ? u8{1} : u8{0};
  }
  return true;
}

void flora_field_frame(Vec2 to, f32 strength, f64 time_s, const WorldEye& eye,
                       const FrameFlora& frame, gfx::FloraFieldFrame& out, f32 hold,
                       f32 max_load) noexcept {
  out = gfx::FloraFieldFrame{};
  out.eye = gfx::frame_eye(eye);
  // The blades' load (W154): the strength to a mean day, the fibre's law past it, held short of
  // laying a blade on the ground, and at the load the frame's padding holds (W154-2).
  const f32 law = flora_field_load(strength, hold);
  const f32 s = law > max_load ? max_load : law;
  const f64 tau = 6.28318530717958647692;
  const auto reduce = [tau](f64 phase) {
    const f64 r = std::fmod(phase, tau);
    return static_cast<f32>(r < 0.0 ? r + tau : r);
  };
  out.wind =
      Vec4{to.x, to.y, s, reduce(time_s * (tau * static_cast<f64>(k_flora_field_flutter_hz)))};
  // The eye in the world, in double: the cell's corner plus its offset and what rounding left.
  const f64 ex = static_cast<f64>(eye.cell.x) * k_world_cell_m + static_cast<f64>(eye.local.x) +
                 static_cast<f64>(eye.residual.x);
  const f64 ez = static_cast<f64>(eye.cell.z) * k_world_cell_m + static_cast<f64>(eye.local.z) +
                 static_cast<f64>(eye.residual.z);
  const f64 base = std::atan2(static_cast<f64>(to.y), static_cast<f64>(to.x));
  const f64 lengths[2] = {static_cast<f64>(k_flora_field_honami_m),
                          static_cast<f64>(k_flora_field_sweep_m)};
  const f64 speeds[2] = {static_cast<f64>(k_flora_field_honami_mps),
                         static_cast<f64>(k_flora_field_sweep_mps)};
  f32 k[8];
  f32 phase[4];
  for (u32 j = 0; j < 4; ++j) {
    const u32 scale = j / 2;
    const f64 angle = base + (j % 2 == 0 ? 1.0 : -1.0) * static_cast<f64>(k_flora_field_spread_rad);
    const f64 number = tau / lengths[scale];
    const f64 kx = std::cos(angle) * number;
    const f64 kz = std::sin(angle) * number;
    k[2 * j] = static_cast<f32>(kx);
    k[2 * j + 1] = static_cast<f32>(kz);
    // A crest travels downwind: phase = k . x - omega t, with omega = |k| times the speed. The
    // phase seeds of the four waves keep their crests from lining up at the world's origin.
    phase[j] = reduce(kx * ex + kz * ez - number * speeds[scale] * time_s +
                      static_cast<f64>(j) * 2.39996322972865332);
  }
  out.waves[0] = Vec4{k[0], k[1], k[2], k[3]};
  out.waves[1] = Vec4{k[4], k[5], k[6], k[7]};
  out.phases = Vec4{phase[0], phase[1], phase[2], phase[3]};
  out.weights = Vec4{k_flora_field_weights[0], k_flora_field_weights[1], k_flora_field_weights[2],
                     k_flora_field_weights[3]};
  if (frame.walker) {
    const f64 ey = static_cast<f64>(eye.cell.y) * k_world_cell_m + static_cast<f64>(eye.local.y) +
                   static_cast<f64>(eye.residual.y);
    const Vec3 feet = relative(frame.walker_feet, WorldPos{ex, ey, ez});
    out.walker = Vec4{feet, frame.walker_radius > 0.0f ? frame.walker_radius : 0.0f};
    out.push = Vec4{frame.walker_height, k_flora_push_max, k_flora_push_margin, 0.0f};
  }
}

f32 flora_field_rest_m_tunable() noexcept { return static_cast<f32>(flora_field_rest_m.get()); }
f32 flora_field_rest_fade_m_tunable() noexcept {
  return static_cast<f32>(flora_field_rest_fade_m.get());
}

FloraFieldRest flora_field_rest_of(std::span<const FloraMesh> meshes,
                                   std::span<const u32> records) noexcept {
  FloraFieldRest out;
  u32 last = 0;
  f32 reach2 = 0.0f;
  for (u32 m = 0; m < meshes.size() && m < records.size(); ++m) {
    if (records[m] == ~0u) continue;
    if (out.count == 0 || records[m] < out.first) out.first = records[m];
    if (out.count == 0 || records[m] > last) last = records[m];
    ++out.count;
    out.hold = std::fmin(out.hold, meshes[m].hold);
    for (const geometry::ClusterFileMotionPart& part : meshes[m].parts) {
      reach2 = std::fmax(reach2, dot(part.pivot, part.pivot));
      out.blade_max = std::fmax(out.blade_max, part.length);
    }
  }
  out.root_reach = std::sqrt(reach2);
  // The shaders know a field instance by its record's place in one run. The records are made
  // together at load; were they ever not, the rule is off rather than wrong.
  if (out.count != 0 && last - out.first + 1 != out.count) {
    const f32 hold = out.hold;  // the fields' padding was built for it, the rule on or off
    out = FloraFieldRest{};
    out.hold = hold;
  }
  return out;
}

void flora_field_rest(const FloraFieldRest& scene, const FrameFlora& frame,
                      gfx::FloraFieldFrame& out) noexcept {
  out.field_first = scene.first;
  out.field_count = scene.count;
  out.rest = Vec4{};
  const f32 rest_m = flora_field_rest_m_tunable();
  if (scene.count == 0 || !(rest_m > gfx::k_field_rest_margin_m)) return;
  // The band lies inside the distance, and never reaches the eye: a blade underfoot sways whole.
  const f32 room = rest_m - gfx::k_field_rest_margin_m;
  f32 fade = flora_field_rest_fade_m_tunable();
  if (fade > room) fade = room;
  if (fade < 0.01f) fade = 0.01f;
  const f32 walker = frame.walker && frame.walker_radius > 0.0f
                         ? frame.walker_radius + k_flora_push_margin + scene.blade_max
                         : 0.0f;
  out.rest = Vec4{rest_m, 1.0f / fade, scene.root_reach, walker};
}

f32 flora_gust(f64 time_s, u32 seed) noexcept {
  // Two incommensurate sines, 7.7 s and 3.2 s, phases from the seed: a gust that rises and falls
  // over seconds and never repeats in step across a grove.
  const f32 a = unit_of(hash32(seed ^ 0x9e3779b9u)) * k_tau;
  const f32 b = unit_of(hash32(seed ^ 0x85ebca6bu)) * k_tau;
  const f64 t = time_s;
  const f64 tau = static_cast<f64>(k_tau);
  const f32 g = 0.6f * static_cast<f32>(std::sin(t * (tau * 0.13) + static_cast<f64>(a))) +
                0.4f * static_cast<f32>(std::sin(t * (tau * 0.31) + static_cast<f64>(b)));
  return clamp01(0.5f + 0.5f * g);
}

void flora_part_poses(const FloraMesh& mesh, const FloraWind& wind, f64 time_s, u32 seed,
                      const FloraPush& push, u32 ticks, std::span<FloraPartState> state,
                      std::span<gfx::FloraPartPose> out, const FloraWaterAt* water) noexcept {
  const u32 n = mesh.part_count();
  if (state.size() < n || out.size() < n) return;
  // The load (W154): the strength to a mean day, the species' streamlining law past it, held at
  // the load the frame's padding was written for (W154-2).
  const f32 law = flora_storm_load(wind.strength, mesh.streamline, mesh.hold);
  const f32 s = law > wind.max_load ? wind.max_load : law;
  const f32 gust = s > 0.0f ? flora_gust(time_s, seed) : 0.0f;
  const f32 to_len = length(wind.to);
  const f32 lean = s * (0.6f + 0.8f * gust);
  const f32 flutter = s * (0.25f + 0.35f * gust);
  const f32 seed_phase = unit_of(hash32(seed));
  const f32 step = static_cast<f32>(ticks) / static_cast<f32>(k_flora_push_ease_ticks);
  const Vec3 up{0.0f, 1.0f, 0.0f};
  const Vec3 a0 = push.feet + up * push.radius;
  const Vec3 a1 =
      push.feet + up * (push.height > 2.0f * push.radius ? push.height - push.radius : push.radius);
  for (u32 p = 0; p < n; ++p) {
    const geometry::ClusterFileMotionPart& part = mesh.parts[p];
    const Vec3 d = part.direction;
    // ---- the wind's rotation vector
    Vec3 omega{};
    if (s > 0.0f && mesh.compliance[p] > 0.0f) {
      Vec3 perp = wind.to - d * dot(d, wind.to);
      if (dot(perp, perp) < 0.04f) perp = up - d * dot(d, up);  // along the wind: a flutter up
      const f32 pl = length(perp);
      if (pl > 1.0e-4f) {
        const Vec3 k = cross(d, perp * (1.0f / pl));
        const f32 kl = length(k);
        if (kl > 1.0e-4f) {
          const f32 phase =
              k_tau * (seed_phase + 0.37f * part.pivot.x + 0.11f * part.pivot.y +
                       0.53f * part.pivot.z + 0.618034f * static_cast<f32>(mesh.phase_id[p]));
          const f32 hz = k_flora_flutter_hz / std::sqrt(part.length > 0.25f ? part.length : 0.25f);
          const f32 sway = static_cast<f32>(
              std::sin(time_s * static_cast<f64>(k_tau * hz) + static_cast<f64>(phase)));
          f32 angle = mesh.compliance[p] * (lean + flutter * sway);
          // Past the floor's knee a part may be near streamed along the wind: held short of
          // turning past it (`flora_bend_cap`). Under it nothing is computed, so a mean day's
          // poses are the model's own to the bit.
          if (angle > 0.5f * k_flora_bend_floor) {
            const f32 c = to_len > 0.0f ? dot(d, wind.to) / to_len : 0.0f;
            const f32 phi = std::acos(c < -1.0f ? -1.0f : (c > 1.0f ? 1.0f : c));
            angle = flora_bend_cap(angle, phi > k_flora_bend_floor ? phi : k_flora_bend_floor);
          }
          omega = k * (angle / kl);
        }
      }
    }
    // ---- the water's (W182; flora_water.h): the wet share of the part's length takes the water's
    // turn and the rest the wind's. A dry part, or no water, leaves the wind's rotation as it was.
    if (water != nullptr && water->wet && mesh.compliance[p] > 0.0f) {
      const f32 share = flora_wet_share(*water, part.pivot, d, part.length);
      if (share > 0.0f) {
        const Vec3 turn = flora_water_turn(*water, d, part.length, mesh.compliance[p],
                                           mesh.streamline, mesh.hold, wind.max_load, time_s);
        omega = omega * (1.0f - share) + turn * share;
      }
    }
    // ---- the walker's push, eased
    FloraPartState& st = state[p];
    if (mesh.pushable[p] != 0 && (push.active || st.ease > 0.0f)) {
      bool contact = false;
      if (push.active && part.length > 0.0f) {
        f32 sa = 0.0f;
        f32 sb = 0.0f;
        const Vec3 b1 = part.pivot + d * part.length;
        closest_on_segments(a0, a1, part.pivot, b1, sa, sb);
        const Vec3 pa = a0 + (a1 - a0) * sa;
        const Vec3 pb = part.pivot + d * (part.length * sb);
        const f32 reach = push.radius + mesh.reach[p] + k_flora_push_margin;
        Vec3 away = pb - pa;
        const f32 dist = length(away);
        if (dist < reach && sb * part.length > 0.05f) {
          away = away - d * dot(away, d);
          if (dot(away, away) < 1.0e-8f) {
            away = Vec3{pb.x - push.feet.x, 0.0f, pb.z - push.feet.z};
            if (dot(away, away) < 1.0e-8f) away = Vec3{1.0f, 0.0f, 0.0f};
          }
          away = away * (1.0f / length(away));
          const Vec3 k = cross(d, away);
          const f32 kl = length(k);
          if (kl > 1.0e-4f) {
            const f32 arc = std::fmax(sb * part.length, 0.25f * part.length);
            const f32 needed = (reach - dist) / arc;
            const f32 angle = needed < k_flora_push_max ? needed : k_flora_push_max;
            st.push = k * (angle / kl);
            contact = true;
          }
        }
      }
      st.ease = contact ? (st.ease + step < 1.0f ? st.ease + step : 1.0f)
                        : (st.ease - step > 0.0f ? st.ease - step : 0.0f);
      const f32 e = st.ease * st.ease * (3.0f - 2.0f * st.ease);
      omega = omega + st.push * e;
      if (st.ease == 0.0f) st.push = Vec3{};
    }
    // ---- the pose: the parent's frame times the parent's own bend where this part leaves it
    gfx::FloraPartPose pose{};
    bool moving = false;
    if (part.parent != geometry::k_motion_no_parent) {
      const gfx::FloraPartPose& parent = out[part.parent];
      if (parent.axis.w != 0.0f) {
        moving = true;
        const f32 bend = parent.pivot_angle.w * mesh.attach[p];
        if (bend == 0.0f) {
          for (u32 r = 0; r < 3; ++r)
            pose.rows[r] = parent.rows[r];
        } else {
          Vec3 b[3];
          rotation_rows(parent.axis.xyz(), bend, b);
          const Vec3 pivot = parent.pivot_angle.xyz();
          const Vec3 bt = pivot - row_times(b, pivot);
          const Frame f = frame_of(parent);
          // F * B: rows of the product, and F's rotation of B's translation plus F's own.
          const Vec3 cols[3] = {Vec3{b[0].x, b[1].x, b[2].x}, Vec3{b[0].y, b[1].y, b[2].y},
                                Vec3{b[0].z, b[1].z, b[2].z}};
          const Vec3 t = row_times(f.r, bt) + f.t;
          for (u32 r = 0; r < 3; ++r) {
            pose.rows[r] = Vec4{dot(f.r[r], cols[0]), dot(f.r[r], cols[1]), dot(f.r[r], cols[2]),
                                r == 0 ? t.x : (r == 1 ? t.y : t.z)};
          }
        }
      }
    }
    const f32 angle = length(omega);
    pose.pivot_angle = Vec4{part.pivot, angle};
    if (angle > 0.0f) {
      pose.axis = Vec4{omega * (1.0f / angle), 1.0f};
    } else {
      pose.axis = Vec4{0.0f, 0.0f, 1.0f, moving ? 1.0f : 0.0f};
    }
    out[p] = pose;
  }
}

f32 flora_padding_at_angle(const FloraMesh& mesh, std::span<const Vec3> vertices,
                           std::span<const geometry::ClusterFileMotionVertex> motion,
                           f32 angle) noexcept {
  // `flora_bounds_padding`'s sum with every part's most turn `angle`: a rotation by a about a
  // pivot moves a point at r from it at most a r, and a chain's bends compose.
  const u32 n = mesh.part_count();
  if (n == 0 || vertices.size() != motion.size() || !(angle > 0.0f)) return 0.0f;
  f32 worst = 0.0f;
  for (u32 v = 0; v < vertices.size(); ++v) {
    u32 p = motion[v].part;
    if (p >= n) continue;
    const Vec3 at = vertices[v];
    f32 bound = angle * (static_cast<f32>(motion[v].weight) * (1.0f / 65535.0f)) *
                length(at - mesh.parts[p].pivot);
    for (u32 guard = 0; guard < 64 && mesh.parts[p].parent != geometry::k_motion_no_parent;
         ++guard) {
      p = mesh.parts[p].parent;
      bound += angle * length(at - mesh.parts[p].pivot);
    }
    worst = bound > worst ? bound : worst;
  }
  return worst * (1.0f + 1.0e-6f);
}

f32 flora_bounds_padding(const FloraMesh& mesh, std::span<const Vec3> vertices,
                         std::span<const geometry::ClusterFileMotionVertex> motion,
                         f32 strength) noexcept {
  // The most any part turns: its lean and flutter at their peaks under the strongest wind. A
  // rotation of a about a pivot moves a point at r from it at most a r, and the bends of a vertex's
  // chain compose, so the sum over the chain bounds the vertex. **The push is not in it**: a pushed
  // part is within a metre of the walker, whose eye is the camera, and it turns away from it — and
  // its 0.9 rad over a 4 m frond would pad every sphere of every palm by 3.6 m at any distance,
  // which the cut pays for in finer clusters everywhere (renderer.md, "The flora stage").
  const u32 n = mesh.part_count();
  if (n == 0 || vertices.size() != motion.size()) return 0.0f;
  Vector<f32> most(n, 0.0f);
  // The load at its peak (the gust at 1: lean 1.4, flutter 0.6), the law's at `strength` (W154).
  // A tree's part is held by the cap at its widest `most` (pi); a field's blade by its load's cap,
  // which `flora_field_load` applies before the GPU's linear bend.
  const f32 load = mesh.field ? flora_field_load(strength, mesh.hold)
                              : flora_storm_load(strength, mesh.streamline, mesh.hold);
  for (u32 p = 0; p < n; ++p) {
    const f32 raw = mesh.compliance[p] * load * (0.6f + 0.8f + 0.25f + 0.35f);
    most[p] = mesh.field ? raw : flora_bend_cap(raw, k_pi);
  }
  f32 worst = 0.0f;
  for (u32 v = 0; v < vertices.size(); ++v) {
    u32 p = motion[v].part;
    if (p >= n) continue;
    const Vec3 at = vertices[v];
    f32 bound = most[p] * (static_cast<f32>(motion[v].weight) * (1.0f / 65535.0f)) *
                length(at - mesh.parts[p].pivot);
    for (u32 guard = 0; guard < 64 && mesh.parts[p].parent != geometry::k_motion_no_parent;
         ++guard) {
      p = mesh.parts[p].parent;
      bound += most[p] * length(at - mesh.parts[p].pivot);
    }
    worst = bound > worst ? bound : worst;
  }
  return worst;
}

f32 flora_mean_lean(const FloraMesh& mesh, std::span<const Vec3> vertices,
                    std::span<const geometry::ClusterFileMotionVertex> motion) noexcept {
  const u32 n = mesh.part_count();
  if (n == 0 || mesh.field || vertices.size() != motion.size()) return 0.0f;
  f64 num = 0.0;
  f64 den = 0.0;
  const Vec3 up{0.0f, 1.0f, 0.0f};
  for (u32 w = 0; w < 4; ++w) {
    const f32 a = 1.5707963f * static_cast<f32>(w);
    const Vec3 to{std::cos(a), 0.0f, std::sin(a)};
    // Each part's mean turn's rotation vector: about the axis that turns its rest direction
    // towards the wind (`flora_part_poses`' own), by its compliance at the gust's mean lean.
    Vector<Vec3> omega(n, Vec3{});
    for (u32 p = 0; p < n; ++p) {
      const Vec3 d = mesh.parts[p].direction;
      Vec3 perp = to - d * dot(d, to);
      if (dot(perp, perp) < 0.04f) perp = up - d * dot(d, up);
      const f32 pl = length(perp);
      if (pl <= 1.0e-4f) continue;
      const Vec3 k = cross(d, perp * (1.0f / pl));
      const f32 kl = length(k);
      if (kl <= 1.0e-4f) continue;
      omega[p] = k * (mesh.compliance[p] * 1.0f / kl);
    }
    for (u32 v = 0; v < vertices.size(); v += 4) {
      u32 p = motion[v].part;
      if (p >= n || !(vertices[v].y > 0.0f)) continue;
      const Vec3 at = vertices[v];
      f32 along = dot(cross(omega[p], at - mesh.parts[p].pivot), to) *
                  (static_cast<f32>(motion[v].weight) * (1.0f / 65535.0f));
      for (u32 guard = 0; guard < 64 && mesh.parts[p].parent != geometry::k_motion_no_parent;
           ++guard) {
        p = mesh.parts[p].parent;
        along += dot(cross(omega[p], at - mesh.parts[p].pivot), to);
      }
      num += static_cast<f64>(along) * static_cast<f64>(at.y);
      den += static_cast<f64>(at.y) * static_cast<f64>(at.y);
    }
  }
  return den > 0.0 && num > 0.0 ? static_cast<f32>(num / den) : 0.0f;
}

gfx::InstanceDesc still_lean_record(const gfx::InstanceDesc& rest, Vec2 lean) noexcept {
  if (lean.x == 0.0f && lean.y == 0.0f) return rest;
  gfx::InstanceDesc out = rest;
  // rows = (I + lean e_y^T) rows_rest on the 3x3; the translation column (the cell's local) stays.
  const Vec4& up = rest.rows[1];
  out.rows[0] = Vec4{rest.rows[0].x + lean.x * up.x, rest.rows[0].y + lean.x * up.y,
                     rest.rows[0].z + lean.x * up.z, rest.rows[0].w};
  out.rows[2] = Vec4{rest.rows[2].x + lean.y * up.x, rest.rows[2].y + lean.y * up.y,
                     rest.rows[2].z + lean.y * up.z, rest.rows[2].w};
  // ||I + l e_y^T|| = (|l| + sqrt(|l|^2 + 4)) / 2 <= 1 + |l|, and the product's norm is at most the
  // two norms': the largest axis scale times that bounds every radius.
  const f32 l = std::sqrt(lean.x * lean.x + lean.y * lean.y);
  out.scale_max = rest.scale_max * (1.0f + l);
  out.flags &= ~gfx::k_instance_uniform_scale;
  return out;
}

gfx::InstanceDesc far_lean_record(const gfx::InstanceDesc& rest, Vec2 lean, f32 pivot_y) noexcept {
  if (lean.x == 0.0f && lean.y == 0.0f) return rest;
  gfx::InstanceDesc out = still_lean_record(rest, lean);
  // p' = p + lean (p - pivot).y: the 3x3 as about the origin, and the origin moved by the lean of
  // its height under the pivot, which is the pivot's height over it, (R (0, pivot_y, 0)).y.
  const f32 below = rest.rows[1].y * pivot_y;
  out.rows[0].w = rest.rows[0].w - lean.x * below;
  out.rows[2].w = rest.rows[2].w - lean.y * below;
  return out;
}

f32 flora_lean_curve_strength(u32 point) noexcept {
  // 0.5 to 0.5 * 1.5^7 = 8.5: a mean day's half to past the law's top (k_flora_max_wind, 42 m/s).
  f32 s = 0.5f;
  for (u32 i = 0; i < point; ++i)
    s *= 1.5f;
  return s;
}

void flora_lean_curve(const FloraMesh& mesh, std::span<const Vec3> vertices,
                      std::span<const geometry::ClusterFileMotionVertex> motion,
                      std::span<f32> out) noexcept {
  for (f32& v : out)
    v = 0.0f;
  const u32 n = mesh.part_count();
  if (n == 0 || mesh.field || vertices.size() != motion.size()) return;
  // **The posed mean** (W158): the mesh posed by `flora_part_poses` — the law, the gust, the
  // flutter, the parts' hold and their chain composed as the GPU composes it (`gfx::flora_bend`) —
  // at 12 moments 0.83 s apart (no multiple of a flutter's period) under a wind along +x and one
  // along +z, and each vertex's displacement along the wind fit as one shear over its height, as
  // `flora_mean_lean` fits its small-angle model, over at most about 1,024 vertices evenly taken:
  // a forest's trees are measured at every load, and every eighth vertex at 24 moments cost the
  // forest staging's load 16 s.
  constexpr u32 k_moments = 12;
  const u32 stride = static_cast<u32>(vertices.size() / 1024 + 1);
  Vector<FloraPartState> state(n, FloraPartState{});
  Vector<gfx::FloraPartPose> poses(n, gfx::FloraPartPose{});
  const u32 points = static_cast<u32>(std::min<usize>(out.size(), k_flora_lean_curve_points));
  for (u32 point = 0; point < points; ++point) {
    FloraWind wind;
    wind.strength = flora_lean_curve_strength(point);
    f64 num = 0.0;
    f64 den = 0.0;
    for (u32 w = 0; w < 2; ++w) {
      wind.to = w == 0 ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
      for (u32 m = 0; m < k_moments; ++m) {
        flora_part_poses(mesh, wind, 0.83 * static_cast<f64>(m), 0u, FloraPush{}, 0u, state, poses);
        for (u32 v = 0; v < vertices.size(); v += stride) {
          const u32 p = motion[v].part;
          if (p >= n || !(vertices[v].y > 0.0f)) continue;
          Vec3 at;
          Vec3 normal;
          gfx::flora_bend(poses[p], static_cast<f32>(motion[v].weight) * (1.0f / 65535.0f),
                          vertices[v], Vec3{0.0f, 1.0f, 0.0f}, at, normal);
          num += static_cast<f64>(dot(at - vertices[v], wind.to)) * static_cast<f64>(vertices[v].y);
          den += static_cast<f64>(vertices[v].y) * static_cast<f64>(vertices[v].y);
        }
      }
    }
    // Held at `k_flora_lean_most`: a shrub or a fern whose fronds stream flat fits a shear past 1
    // (1.7 on the forest staging at force 12), and a shear that far stretches the form by
    // sqrt(1 + l^2) and slides its crown past its own height — a bend no rigid form can show.
    const f32 fit = den > 0.0 && num > 0.0 ? static_cast<f32>(num / den) : 0.0f;
    out[point] = fit < k_flora_lean_most ? fit : k_flora_lean_most;
  }
}

f32 flora_lean_on_curve(std::span<const f32> curve, f32 strength) noexcept {
  if (curve.empty() || !(strength > 0.0f)) return 0.0f;
  const f32 first = flora_lean_curve_strength(0);
  if (strength <= first)
    return curve[0] * (strength / first);  // the law is linear under a mean day
  f32 lo = first;
  for (u32 i = 1; i < curve.size(); ++i) {
    const f32 hi = lo * 1.5f;
    if (strength <= hi)
      return curve[i - 1] + (curve[i] - curve[i - 1]) * ((strength - lo) / (hi - lo));
    lo = hi;
  }
  return curve.back();  // past the last point: the law is held there
}
f32 flora_padding_at_load(const FloraMesh& mesh, std::span<const Vec3> vertices,
                          std::span<const geometry::ClusterFileMotionVertex> motion,
                          f32 load) noexcept {
  // `flora_bounds_padding` before W154, with `k_flora_max_wind` (then 2) become `load`: at the
  // calm load the same operations in the same order, so the same float.
  const u32 n = mesh.part_count();
  if (n == 0 || vertices.size() != motion.size()) return 0.0f;
  const f32 held = mesh.field && load > k_flora_field_most_load ? k_flora_field_most_load : load;
  Vector<f32> most(n, 0.0f);
  for (u32 p = 0; p < n; ++p)
    most[p] = mesh.compliance[p] * held * (0.6f + 0.8f + 0.25f + 0.35f);
  f32 worst = 0.0f;
  for (u32 v = 0; v < vertices.size(); ++v) {
    u32 p = motion[v].part;
    if (p >= n) continue;
    const Vec3 at = vertices[v];
    f32 bound = most[p] * (static_cast<f32>(motion[v].weight) * (1.0f / 65535.0f)) *
                length(at - mesh.parts[p].pivot);
    for (u32 guard = 0; guard < 64 && mesh.parts[p].parent != geometry::k_motion_no_parent;
         ++guard) {
      p = mesh.parts[p].parent;
      bound += most[p] * length(at - mesh.parts[p].pivot);
    }
    worst = bound > worst ? bound : worst;
  }
  return worst;
}

void paint_pool_words(std::span<const scene_gen::PaintBlock> blocks, u32 instance_count,
                      Vector<u32>& out) {
  out.clear();
  if (blocks.empty() || instance_count == 0) return;
  out.assign(1u + instance_count, 0u);
  out[0] = instance_count;
  for (const scene_gen::PaintBlock& block : blocks) {
    if (block.instance >= instance_count || out[1u + block.instance] != 0) continue;
    if (block.side < 2 || block.side > scene_gen::k_paint_block_max_side) continue;
    out[1u + block.instance] = out.size();
    out.push_back(block.side);
    out.push_back(std::bit_cast<u32>(block.half_m));
    const u32 texels = block.side * block.side;
    for (u32 t = 0; t < texels; t += 4) {
      u32 word = 0;
      for (u32 k = 0; k < 4 && t + k < texels; ++k)
        word |= static_cast<u32>(block.share[t + k]) << (8u * k);
      out.push_back(word);
    }
  }
  static_assert(gfx::k_paint_block_header_words == 2, "the header is the side and the half-extent");
}

}  // namespace engine::renderer
