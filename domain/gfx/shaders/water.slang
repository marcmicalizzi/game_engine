// The resolve's water branch (docs/subsystems/water.md, "Shading"; roadmap S63): a pixel of a
// material with `k_material_water` (gfx::set_water_material) is not shaded by the BSDF but by
// this, at the pixel, with no second pass — what the eye sees of a shallow pool is
//
//   - the sky's radiance along the view reflected off a wave-perturbed normal, by Fresnel (Schlick,
//     the water's index 1.33),
//   - the sun's glitter: the GGX lobe of the resolve's own BSDF (brdf.slang) on that normal at the
//     body's roughness, shadowed as the surface is,
//   - and the bottom: the body's shallow colour fading to its deep colour by the depth under the
//     pixel — sampled from the body's depth map (below), or the mesh's vertex depth (UV.y) for a
//     body with none — lit as a level surface by the sun and the sky's ambient,
//     darkened by the water's absorption along the slant of the refracted view,
//
// the reflection and the glitter faded in from the edge over `shore` (UV.x, the distance from the
// edge), so the very edge is the bottom alone: wet ground. The resolve applies the aerial
// perspective and the exposure after it, as to every surface.
//
// **Waves.** A sum of four directional sines over the body-local point (x, z) — the surface point
// less the instance's own place in the frame, so the waves are a function of where on the body a
// pixel is, never of the eye or a world coordinate (ADR-0053) — each a fixed fraction of the
// body's wavelength and amplitude, turned from the main direction by the chop, at a phase drawn
// from the body's seed and travelling at the deep-water speed sqrt(g k) **rounded to a whole
// number of cycles per `k_water_period_s`**, so the frame's clock may wrap at the period with no
// jump and a replay draws the same water (`ResolveParams::water_time_s`). Only the slope is
// evaluated (the mesh stays flat); a wave shorter than twice the pixel's footprint is faded out
// rather than aliased into sparkle, and every wave dies over the last quarter metre of depth.
//
// Mirrored in double by domain/gfx/tests/water_reference.h; change one and the other in the same
// commit, and say by how much the shading test still holds them together.
#ifndef ENGINE_WATER_SLANG
#define ENGINE_WATER_SLANG

#include "brdf.slang"
#include "material.slang"
#include "wet_ground.slang"  // S99: the ground's wet response, which the shore hands its saturation
// The height function (S100), and the waves' constants, the hash, the value noise and the swash's
// shape it shares with this branch.
#include "water_waves.slang"

static const float k_water_ior = 1.33;
// ((1.33 - 1) / (1.33 + 1))^2: what water reflects face on.
static const float k_water_f0 = 0.020059312;
// The depth over which the waves die at the shore, metres.
static const float k_water_calm_depth = 0.25;

// A water material's numbers (gfx::set_water_material's packing).
struct WaterParams {
  float3 shallow;
  float3 deep;
  float roughness;
  float depth_fade;
  float amplitude;
  float wavelength;
  float chop;
  float shore;
  float2 direction;
  uint seed;
  uint gust_word;  // W338 stage 2: with `k_material_water_gusts`, and `chop` is then 0; 0 without
};

// The flags word's classes (gfx::k_material_common_flags and its neighbours, visibility_resolve.h;
// R141): no water bit may be a bit a reader that never asks the class tests (the alpha mask's, 32,
// was the volume tier's until 2026-11-09). The water bits are defined below this point (Slang's
// constants are order-free); the terrain root's (512), the stochastic one (131072) and the terrain
// class's are written by value, since their names exist only in the modules built with
// MATERIAL_TERRAIN or MATERIAL_STOCHASTIC. The check runs wherever a water material is unpacked.
static const uint k_material_common_flags_mirror =
    k_material_mipped | k_material_normal_rg | k_material_uv_transform | k_material_ground_detail |
    k_material_water | k_material_masked | 512u | k_material_normal_variance | 131072u;
// map 1024, height 2048, stochastic 4096, snow 16384, sand 32768, beach 65536, formation 262144
static const uint k_material_terrain_flags_mirror =
    1024u | 2048u | 4096u | 16384u | 32768u | 65536u | 262144u;
static const uint k_material_water_flags_mirror =
    k_material_water_depth_map | k_material_water_open | k_material_water_spectrum |
    k_material_water_shore | k_material_water_channel | k_material_water_plunge |
    k_material_water_volume | k_material_water_live | k_material_water_relief |
    k_material_water_capillary | k_material_water_gusts;
// gfx::k_material_water_live (1 << 18; R265): a body the pool lifted to a live state's surface.
static const uint k_material_water_live = 262144u;
// gfx::k_material_water_capillary (1 << 11; W338 stage 1): the table was drawn with the ripples.
static const uint k_material_water_capillary = 2048u;
// gfx::k_material_water_gusts (1 << 12; W338 stage 2): the body draws cat's paws, and the chop's
// slot holds its gust word's bits (gfx::set_water_gusts).
static const uint k_material_water_gusts = 4096u;
void material_flag_classes_are_apart() {
  static_assert(0u == (k_material_water_flags_mirror & k_material_common_flags_mirror),
                "a water flag is a common flag's bit (gfx::k_material_water_flags)");
  static_assert(0u == (k_material_terrain_flags_mirror & k_material_common_flags_mirror),
                "a terrain flag is a common flag's bit (gfx::k_material_terrain_flags)");
}

WaterParams water_of(ResolveMaterial m) {
  material_flag_classes_are_apart();
  WaterParams w;
  w.shallow = m.albedo.rgb;
  w.roughness = m.albedo.w;
  w.deep = m.uv_transform.rgb;
  w.depth_fade = m.uv_transform.w;
  w.amplitude = m.uv_offset.x;
  w.wavelength = m.uv_offset.y;
  // One slot, two meanings, by the bit: the gust word's bits, never read as a number, or the chop.
  w.chop = 0.0;
  w.gust_word = 0u;
  if ((m.flags & k_material_water_gusts) != 0)
    w.gust_word = asuint(m.uv_offset.z);
  else
    w.chop = m.uv_offset.z;
  w.shore = m.uv_offset.w;
  w.direction = float2(m.normal_scale, m.occlusion_strength);
  w.seed = m.sampler;
  return w;
}


// The surface's normal at body-local (x, z) at the clock `time`, seconds in [0, period): the four
// waves' slopes, each faded by the pixel's `footprint` (metres) and all by the `depth`.
float3 water_normal(WaterParams w, float2 p, float time, float footprint, float depth) {
  float2 slope = float2(0.0, 0.0);
  const float calm = clamp(depth / k_water_calm_depth, 0.0, 1.0);
  for (uint i = 0; i < 4; ++i) {
    const float lambda = w.wavelength * k_water_length[i];
    const float a = w.amplitude * k_water_amplitude[i] * calm;
    const float turn = w.chop * k_water_turn[i] * (0.5 * 3.14159265358979);
    const float c = cos(turn);
    const float s = sin(turn);
    const float2 d = float2(w.direction.x * c - w.direction.y * s,
                            w.direction.x * s + w.direction.y * c);
    const float k = k_water_two_pi / lambda;
    // Whole cycles per period: the deep-water frequency sqrt(g k), rounded.
    const float cycles = floor(sqrt(k_water_g * k) * (k_water_period_s / k_water_two_pi) + 0.5);
    // The phase in cycles, each term reduced before it is added, so the angle cos sees is small.
    const float along = dot(d, p) / lambda;
    const float travel = frac(cycles * (time / k_water_period_s));
    const float cyc = frac(frac(along) - travel + water_phase(w.seed, i));
    // A wave shorter than twice the footprint is gone, and whole at four times it.
    const float keep = footprint > 0.0 ? clamp(lambda / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
    slope += d * (a * k * keep * cos(k_water_two_pi * cyc));
  }
  return normalize(float3(-slope.x, 1.0, -slope.y));
}

// The radiance leaving the water towards the eye along `v` (unit, towards the eye), before the air
// between them: `n` the waves' normal, `uv` the mesh's (distance from the edge, depth), `sun_dir`
// towards the sun and `sun` its irradiance as it arrives (its shadow included; zero when it is
// down), `ambient` the light a level surface takes from the sky, `sky` the sky's radiance along
// the reflected view.
float3 water_radiance(WaterParams w, float3 n, float3 v, float2 uv, float3 sun_dir, float3 sun,
                      float3 ambient, float3 sky) {
  const float shore = w.shore > 0.0 ? clamp(uv.x / w.shore, 0.0, 1.0) : 1.0;
  const float n_dot_v = max(dot(n, v), k_min_n_dot_v);
  const float fresnel = brdf_f_schlick(float3(k_water_f0), n_dot_v).x;
  // The bottom, lit as a level surface, seen through the slant of the refracted view.
  const float3 body = lerp(w.shallow, w.deep, clamp(uv.y / w.depth_fade, 0.0, 1.0));
  const float3 lit = sun * (max(sun_dir.y, 0.0) / k_brdf_pi) + ambient;
  const float sin2_t = (1.0 - n_dot_v * n_dot_v) / (k_water_ior * k_water_ior);
  const float cos_t = sqrt(max(1.0 - sin2_t, 1e-4));
  const float slant = uv.y * (1.0 / cos_t - 1.0);
  const float absorb = exp(-slant * (3.0 / w.depth_fade));
  const float3 under = body * lit * absorb;
  // The sun's glitter: the BSDF's specular lobe at water's reflectance.
  float3 glitter = float3(0.0);
  const float n_dot_l = dot(n, sun_dir);
  if (n_dot_l > 0.0) {
    const float3 half_sum = sun_dir + v;
    const float3 h = dot(half_sum, half_sum) > 1e-12 ? normalize(half_sum) : n;
    const float alpha = brdf_alpha(w.roughness);
    const float n_dot_h = clamp(dot(n, h), 0.0, 1.0);
    const float v_dot_h = clamp(dot(v, h), 0.0, 1.0);
    const float f = brdf_f_schlick(float3(k_water_f0), v_dot_h).x;
    glitter = sun * (f * brdf_d_ggx(n_dot_h, alpha) * brdf_v_smith(n_dot_v, n_dot_l, alpha) *
                     n_dot_l);
  }
  return under * (1.0 - fresnel * shore) + (sky * fresnel + glitter) * shore;
}

// **Open water** (gfx::k_material_water_open; docs/subsystems/water.md, "To the horizon"): the
// body's outline is the near shore of a sea, and the resolve draws the same water past it as a
// plane at the level. Its sides that face the sea are not a shore, so an open body's shore fades
// by **depth**, over the depth the waves calm in, rather than by the distance from the outline:
// `water_edge` is what `water_radiance`'s uv.x (and the volume's) is given — the mesh's distance
// from the outline for a closed body, unchanged, and for an open one `shore` times the share of
// `k_water_calm_depth` the water has, so the fade is whole where the waves are.
static const uint k_material_water_open = 128u;  // gfx::k_material_water_open
// The depth the plane takes where nothing is under it (past the depth map's square, a pixel with
// no surface behind the sea): the bottom gone.
static const float k_water_open_deep = 1000.0;

float water_edge(WaterParams w, uint flags, float edge, float depth) {
  if ((flags & k_material_water_open) == 0) return edge;
  return w.shore * clamp(depth / k_water_calm_depth, 0.0, 1.0);
}

// **An open sea's waves from a spectrum** (gfx::k_material_water_spectrum, water_spectrum.h;
// docs/subsystems/water.md, "The spectrum"): in place of the four sines, the sum of
// `k_water_waves` Gerstner waves drawn from JONSWAP at the scene's wind and the body's fetch with
// Donelan-Banner spreading, made on the CPU at load and packed raw into the five material entries
// after the water material's next one. Each wave's phase is reduced to a fraction of a cycle term by
// term as the four sines' is, its frequency a whole number of cycles a period, its share faded by
// the footprint and the shore's calm alike; the Gerstner crest sharpens the normal by its
// steepness (Q k a). The silhouette stays flat: only the normal is evaluated.
static const uint k_material_water_spectrum = 256u;  // gfx::k_material_water_spectrum
static const uint k_water_waves = 16;  // gfx::k_water_waves; the entries are scene.slang's 128 bytes


// The table of the water material at `index` of the table at `materials` (an address).
WaterWave* water_waves(uint64_t materials, uint index) {
  return (WaterWave*)(materials + uint64_t(index + 2u) * uint64_t(k_resolve_material_bytes));
}

// `dropped` is the mean square slope the footprint left out of the normal (S100 stage B), which
// `water_roughness` gives to the lobe; under the gusts it holds what no band shows as well.
float3 water_normal_spectrum(WaterWave* waves, float2 p, float time, float footprint, float depth,
                             bool capillary, WaterGust gust, out float dropped) {
  WaterSum sum = (WaterSum)0;
  const float calm = clamp(depth / k_water_calm_depth, 0.0, 1.0);
  // W338: the capillary bit is tested once here, not once a wave (`water_wave_add`).
  if (gust.on != 0) {
    float drawn = 0.0;
    for (uint i = 0; i < k_water_waves; ++i)
      water_wave_add_gust(waves[i], p, time, footprint, calm, 0.0, gust, drawn, sum);
    sum.dropped += max(calm * calm * gust.slope2 - drawn, 0.0);
  } else if (capillary) {
    for (uint i = 0; i < k_water_waves; ++i)
      water_wave_add<1>(waves[i], p, time, footprint, calm, 0.0, sum);
  } else {
    for (uint i = 0; i < k_water_waves; ++i)
      water_wave_add<0>(waves[i], p, time, footprint, calm, 0.0, sum);
  }
  dropped = sum.dropped;
  return normalize(float3(-sum.grad.x, 1.0 - min(sum.lift, k_water_max_lift), -sum.grad.y));
}

// **The normal of a body with a surface** (S100): the gradient of the height the pool lifted the
// mesh by (`water_height`, water_waves.slang) — every wave of it, where the lift took only what the
// mesh carries — the Gerstner crests' sharpening with it, faded flat over the swash's band (the
// sheet over the bank is a few centimetres on the ground's slope); in from an open body's outline
// it is handed to the plane's by the weight the lift fades by (below, W190).
//
// **And the height itself** (S102, second pass): `height` is the same function's value at the
// pixel, the tide and the setup in it — what the pool lifted the mesh to, with every wave — and
// `bank` the share of the swash's band here, where the surface is the sheet's and the mesh's own
// height is the one to take. The water's depth over its bottom is taken from these and not from
// the mesh's interpolated height: the mesh carries a crest on rings whose spacing along a ring is
// metres, so a crest that crosses the rings is a row of flat facets, and a colour that goes with
// the depth under each facet drew the surf from above as dark shards with the mesh's straight
// edges (in main too: "dark triangles beyond the surf").
//
// **The open fade is the caller's to join** (W190, 2026-12-13): `outline` is the weight an open
// body's displacement fades by in from its outline (`water_outline_fade`, 1 for every other body),
// and the normal and `dropped` here are the surface's whole, not faded by it. Until W190 they were
// faded flat with the height, so a lifted open body's mesh drew a mirror band `fade_m` wide along
// its outline beside a plane whose waves are whole: the line seen from 900 m. The resolve now
// joins this normal to the plane's by `outline` (`water_open_join`), so the mesh's shading meets
// the plane's where its surface does.
//
// `gust` is the pixel's paws (W338 stage 2; `water_gust_of`), or none.
float3 water_surface_normal(WaterSurface* s, float2 p, float edge, float time, float tide_phase,
                            float footprint, WaterGust gust, out float dropped, out float height,
                            out float bank, out float outline) {
  const WaterField f = water_field_at(s, p);
  const WaterHeight w = water_height<1>(s, p, f, time, footprint, float2(0.0, 0.0), gust);
  const float fade = water_outline_fade(s, f, edge);
  outline = fade;
  height = (water_surface_tide(s, tide_phase) + f.setup + w.height) * fade;
  float share = 0.0;
  if (s->field != 0) {
    const float band = 0.2 * water_place_run_up(s, f) + 0.05;
    share = 1.0 - smoothstep(0.0, band, f.depth + water_surface_tide(s, tide_phase) +
                                            water_place_level(s, f));
  }
  bank = share;
  const float k = 1.0 - share;
  dropped = w.dropped * k * k;
  return normalize(
      float3(-w.grad.x * k, 1.0 - min(w.lift, k_water_max_lift) * k, -w.grad.y * k));
}

// **A pixel's paws** (W338 stage 2; `water_gust_at`, water_waves.slang) from the word `water_of`
// took out of the material behind its bit.
WaterGust water_gust_of(WaterParams w, uint flags, float2 p, float time, float footprint) {
  if ((flags & k_material_water_gusts) == 0) return (WaterGust)0;
  return water_gust_at(w.gust_word, w.direction, w.seed, p, time, footprint);
}

// The waves' normal for a water material: the spectrum's where it has one, the four sines'
// otherwise.
float3 water_normal_of(WaterParams w, uint flags, uint64_t materials, uint index, float2 p,
                       float time, float footprint, float depth, out float dropped) {
  dropped = 0.0;
  if ((flags & k_material_water_spectrum) != 0)
    return water_normal_spectrum(water_waves(materials, index), p, time, footprint, depth,
                                 (flags & k_material_water_capillary) != 0,
                                 water_gust_of(w, flags, p, time, footprint), dropped);
  return water_normal(w, p, time, footprint, depth);
}

// **A lifted open body's mesh joined to its plane** (W190, 2026-12-13; water.md, "To the
// horizon"): `outline` is the weight the mesh's displacement fades by in from the outline
// (`water_surface_normal`'s), `surface` and `surface_dropped` the surface's own normal and the slope
// variance its footprint left out, `plane` and `plane_dropped` what the plane past the outline is
// shaded by at the same point (`water_normal_of`). The mesh's shading is the plane's where its
// surface is the plane's (weight 0, at an outline in deep water) and the surface's where it is
// whole (weight 1), so the two meet as the surface does. Mirrored by water_reference.h's
// `open_join`.
float3 water_open_join(float3 plane, float plane_dropped, float3 surface, float surface_dropped,
                       float outline, out float dropped) {
  const float k = clamp(outline, 0.0, 1.0);
  dropped = lerp(plane_dropped, surface_dropped, k);
  return normalize(lerp(plane, surface, k));
}

// **The lobe's roughness with the waves a pixel cannot hold** (S100 stage B; water.md, "The
// spectrum"): a wave shorter than the pixel is out of the normal, and its facets are still there —
// the sun's glitter off a far lake is as wide as the wavelets are steep. The slope variance the
// footprint left out joins the GGX lobe's: alpha^2 is a Beckmann surface's mean square slope, so
// alpha'^2 = alpha^2 + dropped, and the roughness is alpha's square root.
float water_roughness(float roughness, float dropped) {
  const float alpha = brdf_alpha(roughness);
  return min(sqrt(sqrt(alpha * alpha + max(dropped, 0.0))), 1.0);
}

// **The wavelets a pixel cannot hold, drawn at the pixel's own scale** (S100 stage B, after the
// first forest captures: with the short bands out of the normal a windy lake thirty metres off was
// a mirror with the far shore's trees in it, and a sea a grey sheet — the footprint is taken on
// the level surface, where real waves turn their faces to the eye). `k_water_micro_share` of the
// slope variance the footprint left out comes back as a band-limited ripple three footprints
// long — two octaves of the envelope's own lattice, cross-faded as the footprint grows, travelling
// down the wind at a wave of that length's speed on a lattice periodic in the clock — so far water
// is rough at the scale the picture can show, in streaks along the view as foreshortened wavelets
// are, and never a mirror under a wind; the rest stays in the lobe. It is detail at the wrong
// wavelength with the right slope: the facets a pixel averages are not resolvable, their
// statistics are.
static const float k_water_micro_share = 0.7;
float3 water_micro_normal(float3 n, float2 p, float time, float footprint, float dropped,
                          float2 wind) {
  if (!(dropped > 1e-6) || !(footprint > 0.0)) return n;
  const float level = log2(3.0 * footprint);
  const float base = floor(level);
  const float blend = level - base;
  const float2 across = float2(-wind.y, wind.x);
  const float clock = time / k_water_period_s;
  float2 slope = float2(0.0, 0.0);
  for (uint o = 0; o < 2; ++o) {
    const float cell = exp2(base + float(o));
    const float cells = max(1.0, floor(sqrt(k_water_g * cell / k_water_two_pi) *
                                           (k_water_period_s / cell) + 0.5));
    const WaterEnvelope e = water_envelope(dot(wind, p) / cell - cells * clock,
                                           dot(across, p) / cell, cells, 0x51ed270bu + o);
    slope += e.e * (o == 0 ? 1.0 - blend : blend);
  }
  slope *= sqrt(k_water_micro_share * dropped /
                ((1.0 - blend) * (1.0 - blend) + blend * blend));
  const float2 g = float2(-n.x, -n.z) / max(n.y, 1e-3) + wind * slope.x + across * slope.y;
  return normalize(float3(-g.x, 1.0, -g.y));
}

// The direction the reflected view leaves the surface along, kept above the horizon: a steep wave
// that sends it down sends it into the water, which under the sky the mirror of the sky stands in.
float3 water_reflected(float3 n, float3 v) {
  float3 r = reflect(-v, n);
  r.y = abs(r.y);
  return normalize(r);
}

// ---- the volume tier (RenderSettings::water_quality "high"; water.md, "Translucent by volume") ---
//
// A water material with `k_material_water_volume` is followed in the table by its **optics**
// (gfx::set_water_optics): the water's extinction and scattering per metre, its transmission, and
// the ground under it — the material the terrain draws with and where the body stands in that
// material's UV frame. The visibility buffer holds the surface and nothing beneath it, so the
// bottom is found analytically: the view refracted at the wave normal is marched down to the
// ground the body's depth map holds (`water_path_map`), or, for a body with no map, run to the
// plane the mesh's depth attribute says the ground is (the triangle's own depth and slope), the ground's
// colour is read there from the terrain's own maps, lit by the sun refracted into the water
// (shadowed where its ray leaves the surface) and the sky's light, and dimmed by Beer–Lambert
// along both paths; the water itself adds the light it scatters towards the eye on the way, which
// is what the deep tends to. Without the flag the branch is `water_radiance` above, unchanged.
static const uint k_material_water_volume = 8388608u;  // gfx::k_material_water_volume (1 << 23)
static const uint k_water_no_ground = 0xffffffffu;
// The sky's light comes down through the water along paths 1.25 times the depth on average (a
// diffuse light's mean cosine of 0.8 under a level surface).
static const float k_water_diffuse_path = 1.25;
static const float k_water_four_pi = 12.566370614359172;

struct WaterOptics {
  float3 extinction;  // absorption plus scattering, per metre
  float transmission;  // the share of the bottom's light that reaches the surface beyond that
  float3 scattering;  // per metre, the turbidity's sediment included
  float2 ground_uv;   // the ground material's UV at the body's centre
  float ground_uv_per_m;
  uint ground;  // the ground's material index, or k_water_no_ground
};

WaterOptics water_optics_of(ResolveMaterial m) {
  WaterOptics o;
  o.extinction = m.albedo.rgb;
  o.transmission = m.albedo.w;
  o.scattering = m.emissive.rgb;
  o.ground_uv = m.uv_transform.xy;
  o.ground_uv_per_m = m.uv_transform.z;
  o.ground = m.sampler;
  return o;
}

// The refracted view under the surface: its direction (unit, downwards), the metres it runs to the
// bottom, and the bottom's depth where it lands.
struct WaterPath {
  float3 t;
  float length;
  float depth;
};

// `v` towards the eye, `n` the waves' normal, `depth` the bottom's depth under this point and
// `slope` its change per metre of body-local (x, z). Snell at 1.33 on the wave normal, written out
// rather than `refract` so the clamp on n.v is the Fresnel term's. The bottom is the plane through
// the depth with the triangle's slope, depth(x) = depth + slope.(x - here); the ray's own depth
// after s metres is s * down, so it lands at s = depth / (down - slope.t_xz) — kept no longer than
// four times the flat answer, where the bottom falls away about as fast as the ray does.
WaterPath water_path(float3 n, float3 v, float depth, float2 slope) {
  const float cos_i = max(dot(n, v), k_min_n_dot_v);
  const float eta = 1.0 / k_water_ior;
  const float cos_t = sqrt(max(1.0 - eta * eta * (1.0 - cos_i * cos_i), 0.0));
  WaterPath p;
  p.t = normalize(-v * eta + n * (eta * cos_i - cos_t));
  const float down = max(-p.t.y, 1e-3);
  const float den = max(down - dot(slope, p.t.xz), 0.25 * down);
  p.length = max(depth, 0.0) / den;
  p.depth = p.length * down;
  return p;
}

// ---- the depth map (gfx::set_water_depth_map; water.md, "The depth map") ---------------------
//
// With `k_material_water_depth_map` the entry after the water material names the body's depth map:
// the ground under the body on a square grid at a quarter of the mesh's spacing, a 16-bit depth
// in an RGBA8 image's red (high byte) and green (low byte). It is sampled bilinearly at the
// body-local point — the UV clamped half a texel inside the map, which is clamp-to-edge whatever
// the sampler's address mode — so the bottom the branch shades is the ground, not the water
// mesh's rings and fan of vertex depths, whose facets the eye saw through the surface.
static const uint k_material_water_depth_map = 64u;  // gfx::k_material_water_depth_map

struct WaterDepthMap {
  uint texture;
  uint sampler;
  float2 uv_origin;  // the map's UV at the body's centre
  float uv_per_m;
  float half_texel;  // in UV
  float depth_max;   // the range a texel of 65535 spans: the deepest plus the bank (S94)
  float bank;        // the signed map's bank: a texel of 0 is this high above the level
  // The surface's height over the level the map was made at, metres (R265): 0 but for a body drawn
  // from a live state, whose surface the pool lifted to the state's, so every reader of the map —
  // the depth at a pixel, the march, the refraction — measures the ground from that surface.
  float lift;
};

WaterDepthMap water_depth_map_of(ResolveMaterial m) {
  WaterDepthMap d;
  d.texture = m.albedo_texture;
  d.sampler = m.samplers_mr_normal;
  d.uv_origin = m.uv_offset.xy;
  d.uv_per_m = m.uv_offset.z;
  d.depth_max = m.uv_offset.w;
  d.half_texel = m.uv_transform.w;
  d.bank = m.emissive.w;
  d.lift = 0.0;
  return d;
}

// The **signed** depth at body-local (x, z) (version 2 of the map, S94): red and green are the
// 16-bit value's two bytes over [-bank, deepest], linear in both, so the filtered pair is the
// filtered depth; on the bank it is the ground's height above the level, negated.
float water_depth_signed(WaterDepthMap d, float2 p) {
  const float2 uv = clamp(d.uv_origin + p * d.uv_per_m, d.half_texel, 1.0 - d.half_texel);
  const float4 t = g_textures[NonUniformResourceIndex(d.texture)]
                       .SampleLevel(g_samplers[NonUniformResourceIndex(d.sampler)], uv, 0);
  return (t.r * (65280.0 / 65535.0) + t.g * (255.0 / 65535.0)) * d.depth_max - d.bank + d.lift;
}

// The depth at body-local (x, z), never below zero: what the bottom, the march and the calm read,
// as they did with the map clamped at zero (a map with no bank is that map, to the bit).
float water_depth_sample(WaterDepthMap d, float2 p) {
  const float signed_depth = water_depth_signed(d, p);
  return d.bank > 0.0 ? max(signed_depth, 0.0) : signed_depth;
}

// **The open plane's depth, and where the map hands it to the ray's ground** (W190, 2026-12-13;
// water.md, "To the horizon"): at body-local `p`, `ground_depth` the level less the height of the
// surface the pixel would otherwise show, or `k_water_open_deep` where it shows none (the caller's,
// as it was before W190). `in_map` is the map's UV in [0, 1], the test it always was. **Past the
// square the depth is `ground_depth` and nothing of the map is read.** Within it the map answers,
// as the mesh reads it, out to its outermost texel centres; between those and the square's edge —
// the half texel `set_water_depth_map`'s UV adds round them (`half_texel`) — it goes over to
// `ground_depth`, smoothly in the distance past the centres and in the log of the depth (less
// nothing past `k_water_calm_depth`, so a bottom metres deep and a kilometre's bottomless water
// meet as a ramp and not a step). The band is no tuned width: `build_depth_map` squares the
// bounding box of the mesh's outermost ring (the rim's first, a lattice's every vertex), so its
// texel centres span that box exactly, and no vertex of the mesh reaches past them; the lift fades
// to nothing at an open body's outline, so a lifted mesh reaches no further. The band is the
// margin every map keeps, half a texel on the axis the outline spans and more on the other, and
// inside it the two sides are the map's own ground and the ray's under the same pixel, which differ
// by the ray's slant and the drawn ground's LOD (and by the whole of the deep where no ground is
// drawn, which the map's side still reads as the map's border). Until W190 the depth stepped from
// the one to the other at the square's edge. Mirrored by water_reference.h's `open_depth`.
float water_open_depth(WaterDepthMap d, float2 p, float ground_depth, out bool in_map) {
  const float2 uv = d.uv_origin + p * d.uv_per_m;
  in_map = all(uv >= float2(0.0, 0.0)) && all(uv <= float2(1.0, 1.0));
  if (!in_map) return ground_depth;
  const float map_depth = water_depth_sample(d, p);
  const float h = d.half_texel;
  const float2 past = max(uv - (1.0 - h), float2(0.0, 0.0)) + max(h - uv, float2(0.0, 0.0));
  const float share = smoothstep(0.0, h, max(past.x, past.y));
  if (!(share > 0.0)) return map_depth;
  if (!(share < 1.0)) return ground_depth;
  const float c = k_water_calm_depth;
  return exp(lerp(log(max(map_depth, 0.0) + c), log(max(ground_depth, 0.0) + c), share)) - c;
}

// The refracted view run down to the ground as a **height field**: `k_water_march_steps` fixed
// steps along the ray out to `k_water_march_reach` times the flat answer (the depth here over the
// ray's descent), the first step that passes under the sampled ground bracketing the hit, and one
// secant between that step's two ends. A level bottom lands exactly (the secant of a straight
// line); a bank that rises under the ray is met sooner and a bottom that falls away later, as the
// ground goes, never as the triangle under the pixel says. A ray that is still above the ground at
// the end of its reach stops there — the cap the plane had. `bottom_normal` is the map's slope at
// the hit, one texel's forward differences: the ground's normal there, (d', 1, d') normalized.
static const uint k_water_march_steps = 6;
static const float k_water_march_reach = 3.0;

WaterPath water_path_map(WaterDepthMap d, float2 here, float3 n, float3 v, float depth,
                         out float3 bottom_normal) {
  const float cos_i = max(dot(n, v), k_min_n_dot_v);
  const float eta = 1.0 / k_water_ior;
  const float cos_t = sqrt(max(1.0 - eta * eta * (1.0 - cos_i * cos_i), 0.0));
  WaterPath p;
  p.t = normalize(-v * eta + n * (eta * cos_i - cos_t));
  const float down = max(-p.t.y, 1e-3);
  const float step = k_water_march_reach * max(depth, 0.0) / down / float(k_water_march_steps);
  // f(s) = ground depth less the ray's depth: positive while the ray is in the water.
  float s_a = 0.0;
  float f_a = max(depth, 0.0);
  float s = step * float(k_water_march_steps);
  for (uint i = 1; i <= k_water_march_steps; ++i) {
    const float s_b = step * float(i);
    const float f_b = water_depth_sample(d, here + p.t.xz * s_b) - s_b * down;
    if (f_b <= 0.0) {
      s = f_a - f_b > 1e-9 ? s_a + (s_b - s_a) * (f_a / (f_a - f_b)) : s_b;
      break;
    }
    s_a = s_b;
    f_a = f_b;
  }
  p.length = s;
  p.depth = s * down;
  const float2 at = here + p.t.xz * s;
  const float texel_m = 2.0 * d.half_texel / d.uv_per_m;
  const float d0 = water_depth_sample(d, at);
  const float dx = water_depth_sample(d, at + float2(texel_m, 0.0)) - d0;
  const float dz = water_depth_sample(d, at + float2(0.0, texel_m)) - d0;
  bottom_normal = normalize(float3(dx / texel_m, 1.0, dz / texel_m));
  return p;
}

// (1 - e^(-a s)) / a, which is s where a is nothing: what a segment of length s through a medium
// of extinction a gathers of a source along it.
float water_gather(float a, float s) { return a > 1e-5 ? (1.0 - exp(-a * s)) / a : s; }
float3 water_gather3(float3 a, float s) {
  return float3(water_gather(a.x, s), water_gather(a.y, s), water_gather(a.z, s));
}

// The sun's direction under a level surface, towards it, and the cosine it makes with the vertical
// (unit: its horizontal part is the sun's over 1.33, Snell's law, and the rest is `cos_l`).
float3 water_sun_under(float3 sun_dir, out float cos_l) {
  const float up = max(sun_dir.y, 0.0);
  const float eta = 1.0 / k_water_ior;
  cos_l = sqrt(max(1.0 - eta * eta * (1.0 - up * up), 1e-4));
  return float3(sun_dir.x * eta, cos_l, sun_dir.z * eta);
}

// **The sun's beam as it enters the water** (R277, 2026-11-30): its irradiance normal to the beam
// under a level surface. `sun` is the sun's normal to the beam above it (`sky_light_at`'s), so a
// square metre of level surface takes `sun` sin e, lets (1 - F) of it through, and the refracted
// beam crosses that metre at cos θl: sun sin e (1 - F) / cos θl, which lights a level bed with
// sun sin e (1 - F). The level surface's normal, not the pixel's rippled one: the refraction
// (`water_sun_under`) and the Fresnel are taken there too, and averaged over the ripples the power
// through the surface is the level surface's (where the ripples send it is the caustics this model
// does not draw). Mirrored by water_reference.h's `sun_in`.
float3 water_sun_in(float3 sun_dir, float3 sun, float cos_l) {
  const float up = max(sun_dir.y, 0.0);
  return sun * ((1.0 - brdf_f_schlick(float3(k_water_f0), up).x) * (up / cos_l));
}

// The radiance coming up out of the water along the refracted view, before the surface's Fresnel
// split: the bottom (`albedo`, its normal `n_b`) lit by the sun through the water — `sun` the
// irradiance arriving at the surface, normal to the beam (`water_sun_in` foreshortens it at the
// level surface), `sun_bottom` the share of it its shadow lets through where
// the ray to the bottom leaves the surface — and by the sky's light `ambient` (a level surface's,
// as the opaque path takes it), both dimmed on the way down, then dimmed again on the way up and
// passed by the transmission; plus the light the water scatters towards the eye along the path,
// isotropically, from the sun's beam (`sun_surface`, its shadow at the pixel) and the sky's light
// as they come down. Deep water is the second term alone: a colour the light makes, not one painted.
// **`top`** (W164; water.md, "One count of the top"): the share of the pixel whose top this tier
// draws, the shore's fade. In that share the bottom's light comes in through the top. In the rest
// the bed's own albedo carries the top (`wet_ground_bed`), with the diffuse way in, (1 - r_e), that
// every light shares: there the sky comes in whole and the sun's beam by its own way in over the
// diffuse one, (1 - F(sun)) / (1 - r_e), so both meet the tier's at any share. 0 is a bared bottom,
// ground in air under a film. The light the water scatters is the water's, through the top.
float3 water_volume(WaterOptics o, WaterPath p, float3 n_b, float3 albedo, float3 sun_dir,
                    float3 sun, float sun_surface, float sun_bottom, float3 ambient,
                    float top = 1.0) {
  float cos_l;
  const float3 l = water_sun_under(sun_dir, cos_l);
  // What the surface lets into the water: the sun's beam foreshortened at the level surface and
  // Schlick's share of it at the sun's angle (`water_sun_in`), and the sky's light, diffuse, at the
  // top's hemispherical transmission 1 - r_e (W164: it was 1 - F0, normal incidence, which a sky
  // spread over the hemisphere is not; wet-ground-grounding.md, "The count of the top").
  const float3 sun_in = water_sun_in(sun_dir, sun, cos_l);
  const float3 sky_in = ambient * k_wet_diffuse_in;
  // The bottom's: the same in the top's share; in the rest the sky whole and the beam over the
  // diffuse way in the bed's albedo holds.
  const float3 sun_bed = sun_in * lerp(1.0 / k_wet_diffuse_in, 1.0, saturate(top));
  const float3 sky_bed = ambient * lerp(1.0, k_wet_diffuse_in, saturate(top));
  const float3 down_sun = exp(-o.extinction * (p.depth / cos_l));
  const float3 down_sky = exp(-o.extinction * (p.depth * k_water_diffuse_path));
  const float3 lit = sun_bed * (sun_bottom * max(dot(n_b, l), 0.0) / k_brdf_pi) * down_sun +
                     sky_bed * down_sky;
  const float3 bottom = albedo * lit * exp(-o.extinction * p.length) * o.transmission;
  // The view path from the surface (s = 0) to the bottom: at s the water is s * mu deep, the sun's
  // beam has come s * mu / cos_l through it and the sky's light s * mu * 1.25, and what is
  // scattered there comes back s through it. Isotropic: the sun's beam scatters a 4 pi-th of
  // itself per steradian, and the sky's light — `ambient` is a level surface's radiance, pi times
  // it its irradiance — a quarter of itself.
  const float mu = p.length > 0.0 ? p.depth / p.length : 1.0;
  const float3 a_sun = o.extinction * (1.0 + mu / cos_l);
  const float3 a_sky = o.extinction * (1.0 + mu * k_water_diffuse_path);
  const float3 scattered = o.scattering * (sun_in * (sun_surface / k_water_four_pi) *
                                               water_gather3(a_sun, p.length) +
                                           sky_in * 0.25 * water_gather3(a_sky, p.length));
  return bottom + scattered;
}

// `water_radiance` with the volume's light in place of the painted bottom: the same Fresnel, the
// same glitter, the same shore fade.
float3 water_radiance_volume(WaterParams w, float3 n, float3 v, float2 uv, float3 sun_dir,
                             float3 sun, float3 sky, float3 under) {
  const float shore = w.shore > 0.0 ? clamp(uv.x / w.shore, 0.0, 1.0) : 1.0;
  const float n_dot_v = max(dot(n, v), k_min_n_dot_v);
  const float fresnel = brdf_f_schlick(float3(k_water_f0), n_dot_v).x;
  float3 glitter = float3(0.0);
  const float n_dot_l = dot(n, sun_dir);
  if (n_dot_l > 0.0) {
    const float3 half_sum = sun_dir + v;
    const float3 h = dot(half_sum, half_sum) > 1e-12 ? normalize(half_sum) : n;
    const float alpha = brdf_alpha(w.roughness);
    const float n_dot_h = clamp(dot(n, h), 0.0, 1.0);
    const float v_dot_h = clamp(dot(v, h), 0.0, 1.0);
    const float f = brdf_f_schlick(float3(k_water_f0), v_dot_h).x;
    glitter = sun * (f * brdf_d_ggx(n_dot_h, alpha) * brdf_v_smith(n_dot_v, n_dot_l, alpha) *
                     n_dot_l);
  }
  return under * (1.0 - fresnel * shore) + (sky * fresnel + glitter) * shore;
}

// The ground's colour at `uv` of its material: the base colour times its map, at the level the
// UV's derivatives select where the map is the content build's mipmapped one.
float3 water_ground_albedo(ResolveMaterial g, float2 uv, float2 duv_dx, float2 duv_dy) {
  float3 albedo = g.albedo.rgb;
  if (g.albedo_texture == k_no_texture) return albedo;
  const float2 at = material_uv(g, uv * g.uv_scale);
  if ((g.flags & k_material_mipped) != 0) {
    albedo *= g_textures[NonUniformResourceIndex(g.albedo_texture)]
                  .SampleGrad(g_samplers[NonUniformResourceIndex(g.sampler)], at,
                              material_duv(g, duv_dx * g.uv_scale),
                              material_duv(g, duv_dy * g.uv_scale))
                  .rgb;
  } else {
    albedo *= g_textures[NonUniformResourceIndex(g.albedo_texture)]
                  .SampleLevel(g_samplers[NonUniformResourceIndex(g.sampler)], at, 0)
                  .rgb;
  }
  return albedo;
}

// ---- the shore (gfx::k_material_water_shore; docs/subsystems/water.md, "The shore"; roadmap S97;
// the grounding, docs/experiments/shore.md) -------------------------------------------------------
// Not mirrored by water_reference.h: the shading test's blocks carry no shore flag, and draw the
// branch they always did; the shore is held by the scene tests' counts instead (shore_scene_tests).
static const uint k_material_water_shore = 1048576u;  // gfx::k_material_water_shore
// Fresh, dense foam's reflectance in the visible: about 55% for a fresh whitecap (Koepke 1984,
// whose effective 22% is that times the coverage of a whitecap's life), the measurements since
// Whitlock, Bartlett and Gurganus 1982 averaging about 40% over whole whitecaps (Dierssen 2019).
// A swash's foam line is fresh foam; lit as a Lambertian surface.
static const float k_water_foam_albedo = 0.55;
// The wave amplitude at which the foam line is whole: the pond's default 2 cm.
static const float k_water_foam_full_amplitude = 0.02;
// Lekner and Dorf's darkening is wet_ground.slang's (S99), which the ground's material applies.
// The materials the wet band darkens: a terrain's (k_material_ground_detail, and terrain_material.
// slang's k_material_terrain_layers and k_material_terrain_map). 1024 is also a water material's
// k_material_water_relief (W172): this mask means a terrain's bits only after the class is asked,
// and every caller asks k_material_water first.
static const uint k_water_wet_materials = 8u | 512u | 1024u;

// Mirrors gfx::WaterShore (96 bytes since S99's channel stretches, 112 since S100's surface).
struct WaterShore {
  uint instance;
  float wet_m;
  float2 lo;
  float2 hi;
  uint terrain_mesh;  // the scene's terrain mesh, or 0xffffffff
  uint material;      // the body's water material's index in the table (S94)
  float run_up_m;     // Stockdon's R2 over the foreshore slope; 0: no swash
  float period_s;     // the wave's period, rounded onto the water's clock
  float drain_s;      // the sand's drying time
  float slope;        // the foreshore slope at the waterline
  float tide_m;       // an open body's tide (M2)
  float height_m;     // the wind's significant wave height
  float foam_m;
  float shore_m;
  float4 stretch_a;   // S99: a channel stretch's upstream point (x, z, surface y, half width); w 0: a body's
  float4 stretch_b;   // and its downstream one
  uint64_t surface;  // the body's WaterSurface (S100: the wave as height), or 0
  uint pad0;
  uint pad1;
};

// **Where the level meets the ground, per pixel**: the distance in from the waterline, metres, as
// the depth here over the depth map's slope — the larger of the one-sided differences either way
// along x and along z, so at the waterline, where the map is clamped at zero on the bank, the
// water's side gives the slope. 0 where the map's depth is zero (the ground at or above the level),
// which is where the surface's own terms end; far from any bank the slope is nothing and the
// distance is large. A function of the map alone, so the waterline is where the ground says, not
// where the mesh's outline ends.
float water_shore_distance(WaterDepthMap d, float2 p, float depth) {
  if (!(depth > 0.0)) return 0.0;
  const float h = 2.0 * d.half_texel / d.uv_per_m;
  // Since the signed map (S94) the bank's side gives its own slope too.
  const float px = water_depth_signed(d, p + float2(h, 0.0));
  const float mx = water_depth_signed(d, p - float2(h, 0.0));
  const float pz = water_depth_signed(d, p + float2(0.0, h));
  const float mz = water_depth_signed(d, p - float2(0.0, h));
  const float gx = max(abs(px - depth), abs(depth - mx)) / h;
  const float gz = max(abs(pz - depth), abs(depth - mz)) / h;
  const float g = sqrt(gx * gx + gz * gz);
  return g > 1e-4 ? depth / g : 1e6;
}


// **The foam line**: the share of the pixel that is foam, `edge` metres in from the waterline. A
// line `0.1 foam_m` wide runs up and back between 0.3 and 1 of `foam_m` with the largest wave's
// phase at the pixel (its swash: the run-up of Stockdon et al. 2006, a lake's being some tens of
// centimetres), a thinner trail of what the backwash leaves lies between it and the waterline, and
// both are broken by value noise at a quarter of `foam_m` that drifts with the wave. Its strength
// is the waves' amplitude over `k_water_foam_full_amplitude` (a mirror has none), and it fades to
// nothing at `foam_m`. A line narrower than the pixel's footprint is widened to it and dimmed by
// the same share, so a far shore keeps its foam's mean and does not alias into a dotted line.
float water_foam(WaterParams w, float foam_m, float2 p, float edge, float time, float footprint) {
  if (!(foam_m > 0.0) || !(w.amplitude > 0.0) || !(edge < foam_m)) return 0.0;
  const float strength = clamp(w.amplitude / k_water_foam_full_amplitude, 0.0, 1.0);
  const float lambda = w.wavelength;
  const float k = k_water_two_pi / lambda;
  const float cycles = floor(sqrt(k_water_g * k) * (k_water_period_s / k_water_two_pi) + 0.5);
  const float travel = frac(cycles * (time / k_water_period_s));
  const float cyc = frac(frac(dot(w.direction, p) / lambda) - travel + water_phase(w.seed, 0u));
  const float swash = 0.5 + 0.5 * cos(k_water_two_pi * cyc);
  const float reach = foam_m * (0.3 + 0.7 * swash);
  const float thin = 0.1 * foam_m;
  const float width = max(thin, footprint);
  const float x = (edge - reach) / width;
  const float line = exp(-x * x) * (thin / width);
  const float trail = 0.35 * clamp(1.0 - edge / reach, 0.0, 1.0);
  const float breakup = water_value_noise(p * (4.0 / foam_m) + w.direction * (2.0 * swash));
  const float fade = clamp((foam_m - edge) / (0.25 * foam_m), 0.0, 1.0);
  return strength * fade * clamp((line + trail) * (0.3 + 1.1 * breakup), 0.0, 1.0);
}

// The foam over the water's radiance `c`: foam's albedo lit as a level surface by the sun's
// irradiance as it arrives (`sun`, its shadow included) and the sky's light.
float3 water_foam_over(float3 c, float foam, float3 sun, float3 sun_dir, float3 ambient) {
  if (!(foam > 0.0)) return c;
  const float3 lit = sun * (max(sun_dir.y, 0.0) / k_brdf_pi) + ambient;
  return lerp(c, k_water_foam_albedo * lit, foam);
}

// **The wet band** (S97, a material since S99): the saturation of a terrain pixel `height` metres
// above a body's level, within its `wet_m`: 1 at the waterline easing to none at `wet_m` (the
// capillary fringe drying upwards, wet_ground.slang's smoothstep), handed to the ground's material
// before the lighting (wet_ground.slang), never a factor on the shaded colour.
float water_wet_saturation(float height, float wet_m) {
  if (!(wet_m > 0.0) || !(height >= 0.0) || !(height < wet_m)) return 0.0;
  return wet_ground_fringe(height, wet_m);
}

// What the water stage hands the ground's material (S99): the saturation, the film's weight, and
// the foam riding the swash's front (laid over the lit pixel, as S94's was).
struct WaterWetGround {
  float s;
  float film;
  float foam;
  // **The sheet** (S102, second pass; water.md, "One sheet"): the share of the pixel a lifted
  // body's swash covers with water — 1 under the front, draining with the film behind it — and
  // that body's water material's place in the table, so the ground can be drawn there as the same
  // thin water the body's mesh is (`water_sheet_over_ground`). 0: none.
  float sheet;
  uint body;
  // The sheet's surface (W152, `water_sheet_surface`): its ripples' slope, how far its film is the
  // water's own surface, and the ripples' variance its lobe takes (`water_sheet_roughness`).
  float2 sheet_slope;
  float sheet_smooth;
  float sheet_dropped;
  // **The bed the swash has planed** (W152-2; water.md, "The sheet's surface"): 1 under the
  // place's highest reach, fading over its top fifth, 0 above. The wind's ripples on the sand
  // (ground_detail.slang) are drawn by `1 - planed`: every sheet's sheet flow levels the beach
  // face it runs over, which is the planar lamination of a foreshore (recalled, not read), and
  // the ripples a dune scene steers along its contours, kept there, stood under the swash's film
  // as nested rings over every dome of the ground — the owner's fingerprints in the sheets.
  float planed;
};

// **The swash's sheet over ground is the water the mesh draws** (S102, second pass; water.md, "One
// sheet"). The sheet's last metre is the ground's own pixels and its body the mesh's, and until
// this pass the two were two materials: sand under the mesh's thin water was drawn dry (the
// volume's bottom took no wetness) and seen through a level mirror, sand beside it wet-darkened
// under a film that mirrored along the sand's own shading normal by the BSDF's environment fit —
// so the mesh's edge stood inside the sheet as a straight line between a dark band and a bright
// one. Here the ground under a whole sheet is exactly what `water_pixel_volume` draws at no depth:
// the same two functions, a zero-length path, the level surface the mesh's normal is over the bank
// (`water_surface_normal`'s share), the body's own roughness and optics; the inputs are the
// ground's own — its wet albedo `albedo`, its shading normal `n_b`, its sun `sun` and the share
// `sun_visibility` its shadow lets through, a level surface's `ambient`, and the radiance
// `reflected` along `water_reflected(up, view)`.
// Since W152 the surface is the sheet's own (`water_sheet_surface`): `n` its rippled normal, whose
// mirrored view `reflected` is along, and `w.roughness` its lobe, as the mesh's water over the bank
// takes them.
float3 water_sheet_over_ground(WaterParams w, WaterOptics o, float3 view, float3 n, float3 n_b,
                               float3 albedo, float3 sun_dir, float3 sun, float sun_visibility,
                               float3 ambient, float3 reflected) {
  WaterPath none;
  none.t = float3(0.0, -1.0, 0.0);
  none.length = 0.0;
  none.depth = 0.0;
  const float3 under = water_volume(o, none, n_b, albedo, sun_dir, sun, sun_visibility,
                                    sun_visibility, ambient);
  return water_radiance_volume(w, n, view, float2(max(w.shore, 1.0), 0.0), sun_dir,
                               sun * sun_visibility, reflected, under);
}

// ---- the swash (S94; docs/subsystems/water.md, "The shore"; docs/experiments/shore.md, "The
// swash"; mirrored in double by domain/gfx/water_swash.h, which the tests hold against a brute-force
// scan) ------------------------------------------------------------------------------------------
// The waterline runs up the shore and back with every wave and the sand it leaves dries with time,
// with no history: every quantity is a function of the clock and the place.
// k_swash_group, k_swash_uprush and k_swash_rundown, and the group's and the profile's shapes, are
// water_waves.slang's (the pool's water stage parks and lifts the bank's vertices by them).
static const float k_swash_never = 1e9;        // gfx::k_swash_never
// The water film the sheet leaves on sand drains into it in seconds (swash infiltration of the
// order of 1e-3 m/s, Turner and Masselink 1998, through a film of a few millimetres): the band's
// gloss, which goes long before its darkness (`drain_s`).
static const float k_swash_film_s = 3.0;
// The capillary fringe under a swash: the surface of sand above the swash is damp, not filmed; the
// fringe darkens it to half of Lekner and Dorf's saturated factor (shore.md, "The swash").
static const float k_swash_fringe = 0.5;
// The along-shore scale of the front's raggedness and phase drift: the larger of this and three
// swash widths (R over the slope).
static const float k_swash_raggedness_m = 4.0;
// The share of the place's highest reach over which the sheets' mark thins to none (W152): the
// tips of the largest sheets, a stated shape, not a fit.
static const float k_swash_top_share = 0.2;

struct WaterSwashPlace {
  float run_up;  // the place's own R (S102: its stretch of shore's slope gives it)
  float period;
  float phase;   // cycles
  float jitter;  // the reach's factor here
  float slope;   // the foreshore slope of the place's stretch of shore
  float level;   // the setup at the place's shore (S102, second pass): the swash stands on it
  // The ground's height over the still level as the body's field has it (second pass; 0 with no
  // surface): the ground the pool placed the mesh's sheet on. A water pixel decides whether its
  // own front has reached its ground against **this** ground, not the depth map's texture: the two
  // are the same samples read two ways (a spline, a bilinear tap), centimetres apart on a slope,
  // and the mesh's margin inside the pixel's front is centimetres — read against the texture, the
  // mesh's last pixels were bared (the bottom alone, matte) beside ground under the whole sheet.
  float ground;
  // Up the beach, the way the sheet runs up and drains back (W157): the body's field's depth
  // falling, a unit vector; zero with no surface, where the swash's lace is not streaked.
  float2 up;
};

bool water_swash_on(WaterShore s) { return s.run_up_m > 0.0 && s.period_s > 0.0; }

// The place's phase and reach. **With the body's surface (S100) the phase is the train's**: the
// wave whose crest reached the shoreline nearest the place last, by the arrival field (flat across
// the bank, so a place on the beach takes its shoreline's), and the reach varies smoothly along the
// shore (`water_reach_variation`) and with the shore's facing — one front, in sequence along the
// beach. Without one (a tide alone; S94's records before S100) the phase offset is 1.5 cycles of
// drift over the raggedness scale and the reach jitter [0.7, 1.3], value noise of the body-local
// point.
WaterSwashPlace water_swash_place(WaterShore s, float2 p) {
  WaterSwashPlace w;
  w.run_up = s.run_up_m;
  w.period = s.period_s;
  w.slope = s.slope;
  w.level = 0.0;
  w.ground = 0.0;
  w.up = float2(0.0, 0.0);
  if (s.surface != 0) {
    WaterSurface* surface = (WaterSurface*)s.surface;
    const WaterField f = water_field_at(surface, p);
    // t / T + phase is the train's cycles, (t - tau) / T, reduced as the front's are.
    const float ca = f.arrival / s.period_s;
    const float group = float(k_swash_group);
    w.phase = -(ca - group * floor(ca / group));
    float sure = 0.0;
    const float2 q = water_lobe_point(surface, f, p, sure);
    w.jitter = water_reach_variation(surface, p, true, q, sure) * water_shelter(f);
    // The place's own stretch of shore (S102): its slope, and the run-up that slope and the
    // height the flux left it give, over the setup its surf raises (second pass).
    w.run_up = water_place_run_up(surface, f);
    w.slope = water_place_slope(surface, f);
    w.level = water_place_level(surface, f);
    w.ground = -f.depth;
    const float fall = length(f.depth_grad);
    if (fall > 1e-4) w.up = -f.depth_grad / fall;
    return w;
  }
  const float scale = max(k_swash_raggedness_m, 3.0 * s.run_up_m / max(s.slope, 1e-3));
  w.phase = 1.5 * water_value_noise(p / scale);
  w.jitter = 0.7 + 0.6 * water_value_noise(p * (2.0 / scale) + float2(17.3, 5.1));
  return w;
}

// The wave index k is never negative: the clock and the phase are.
float water_swash_reach(WaterSwashPlace w, int wave) {
  const uint j = uint(wave + int(k_swash_group) * 64) % k_swash_group;
  return w.run_up * water_swash_group(j) * w.jitter;
}

// The front's height above the still level at time t, and whether it is running up: the highest of
// the sheets on the beach (S102: a sheet lasts as long as the slope keeps it, and on a gentle
// beach the next bore arrives over the backwash; `water_swash_front_at`, water_waves.slang).
float water_swash_front(WaterSwashPlace w, float t, out bool uprush) {
  return water_swash_front_at(w.run_up, w.jitter, w.slope, w.period, t / w.period + w.phase,
                              uprush);
}

// Seconds since the front last stood at or above h: 0 under the sheet, `k_swash_never` where no
// wave of the group reaches (gfx::swash_age, step for step). With sheets that overlap (S102) a
// wave's interval over h is [u1, u2] of its own span and the front left h last at the latest end
// among the waves that have reached it; a wave j back cannot give an age under (j - span_max)
// periods, which ends the search.
float water_swash_age(WaterSwashPlace w, float t, float h) {
  const float z_lo = -k_swash_rundown * w.run_up;
  if (h <= z_lo) return 0.0;
  const float c = t / w.period + w.phase;
  const float kf = floor(c);
  const int k = int(kf);
  const float u = c - kf;
  const float q = k_swash_uprush;
  float best = k_swash_never;
  for (uint j = 0; j < k_swash_group + k_swash_overlap; ++j) {
    if ((float(j) - k_swash_span_max) * w.period >= best) break;
    const float a = water_swash_reach(w, k - int(j));
    const float ck = (h - z_lo) / (a - z_lo);
    if (!(ck <= 1.0)) continue;
    const float span = water_swash_span(a, w.run_up, w.slope, w.period);
    const float r = sqrt(max(0.0, 1.0 - ck));
    const float u1 = (1.0 - r) * q * span;
    const float u2 = (q + r * (1.0 - q)) * span;
    const float now = u + float(j);
    if (now < u1) continue;
    if (now <= u2) return 0.0;
    best = min(best, (now - u2) * w.period);
  }
  return best;
}

// An open body's tide at the frame's phase of M2, metres above the level.
float water_swash_tide(WaterShore s, float tide_phase) {
  return s.tide_m > 0.0 ? s.tide_m * sin(k_water_two_pi * tide_phase) : 0.0;
}

// The wetness of ground `h` metres above the still level (the tide's): 1 under the sheet, the
// sheet's mark decaying by `drain_s` since the front last left, over the capillary fringe's damp
// floor; and the film's gloss, which drains in seconds.
float water_swash_wetness(WaterShore s, WaterSwashPlace w, float t, float h, out float film) {
  const float age = water_swash_age(w, t, h);
  // **The top of the swash is wetted thinly** (W152): the sheets that reach the highest are the
  // group's largest at their tips, millimetres deep and draining into the sand as they climb, so
  // the band's upper share is wetted less the nearer it is to the place's highest reach; until
  // W152 every height any sheet reached was marked whole, and the band ended at the reach in a hard
  // dark edge, with the lower reach of a stretch beside it a dry patch inside the wet zone.
  const float top = w.run_up * w.jitter;
  const float mark = exp(-age / max(s.drain_s, 1e-3)) *
                     smoothstep(0.0, k_swash_top_share * max(top, 1e-3), top - h);
  film = exp(-age / k_swash_film_s);
  float fringe = 0.0;
  if (s.wet_m > 0.0 && h >= 0.0 && h < s.wet_m) fringe = k_swash_fringe * (1.0 - smoothstep(0.0, s.wet_m, h));
  else if (s.wet_m > 0.0 && h < 0.0) fringe = k_swash_fringe;
  return fringe + (1.0 - fringe) * mark;
}

// Lekner and Dorf's factor on an albedo at a wetness in [0, 1] (the low tier's bared bottom, whose
// colour is the body's shallow tint and not a material's).
float3 water_wet_darkening(float3 albedo, float wet) {
  return lerp(float3(1.0), wet_ground_darkening(albedo), clamp(wet, 0.0, 1.0));
}

// ---- the sheet's surface (W152; water.md, "The sheet's surface"; shore-mechanics.md, "The sheet
// as a film") ------------------------------------------------------------------------------------
// Until W152 the swash's sheet was a level mirror at the body's roughness on both sides of the
// mesh's edge, whole up to its front: a run-up drew as a flat glassy slab with a hard straight edge
// and the hills in it. A swash sheet is a thin turbulent film: a few centimetres deep behind its
// front and thinning to nothing at it, its surface broken by the bore that launched it and smooth
// only once the flow calms, and where it is thinner than the sand's grains are high its surface is
// the grains' and not a mirror. These are the three things this block gives the sheet, as a
// function of the place and the clock (nothing kept), read alike by the ground's pixels under the
// sheet (`water_swash_saturation`) and the mesh's water over the bank (`water_pixel`), so the
// mesh's edge inside the sheet stays one surface.
//
// A film thinner than the sand's relief (medium sand, 0.25 to 0.5 mm grains: Wentworth) takes the
// grains' roughness; one of a few millimetres is the water's own surface.
static const float k_sheet_rough_film_m = 0.0005;
static const float k_sheet_smooth_film_m = 0.004;
// The roughness of sand under a film thinner than its grains: wet sand's gloss, not a mirror.
static const float k_sheet_sand_roughness = 0.35;
// The sheet's cover thins to nothing over its last millimetres of depth: at its tip the film is the
// grains' (a swash tip a few millimetres deep and a sheet of centimetres behind it is the field
// literature's picture; the 3 mm is the engine's choice, no measured tip depth having been read:
// shore-mechanics.md, "The front heals at a wavelength").
static const float k_sheet_edge_m = 0.003;
// The sheet's rms surface slope: a calm sheet's (the backwash's smooth supercritical flow, glassy
// to the eye: a hundredth and a half) and a bore's front's (a broken, aerated surface, a quarter),
// the one decaying into the other behind the front over a share of the swash's excursion.
static const float k_sheet_calm_slope = 0.015;
static const float k_sheet_bore_slope = 0.25;
static const float k_sheet_bore_share = 0.35;
// The ripples' two cells, metres, and their cross-fade's cycle (a divisor of the water's 1,024 s
// clock, so the clock's wrap is no jump).
static const float k_sheet_cell_m = 0.30;
static const float k_sheet_fine_m = 0.09;
static const float k_sheet_cycle_s = 4.0;

struct WaterSheetSurface {
  float2 slope;    // the sheet's surface slope (d height / d x, d z), body-local, over its mean
  float smooth;    // 0: the film is the grains' (sand's roughness), 1: the water's own surface
  float dropped;   // the ripples' slope variance the footprint could not hold (to the lobe)
  float cover;     // the share of the place the sheet's water covers: 0 at its front
};

// The sheet over ground `hh` metres above the swash's level, its front `front` (climbing when
// `uprush`), a breaker of `strength` (water_foam_strength: 0 for a surge, whose sheet is glassy),
// `film` the drained film's weight behind the front.
WaterSheetSurface water_sheet_surface(WaterSwashPlace w, float2 p, float hh, float front,
                                      bool uprush, float t, float strength, float footprint,
                                      float film) {
  WaterSheetSurface o;
  // Its depth: the pool's rule under the front (half the front's height over the ground, to a
  // quarter of the run-up and 2 cm), a drained film's millimetre behind it.
  const float under = clamp(0.5 * (front - hh), 0.0, 0.25 * w.run_up + 0.02);
  const float d = front > hh ? under : k_sheet_rough_film_m * clamp(film, 0.0, 1.0);
  o.cover = front > hh ? smoothstep(0.0, k_sheet_edge_m, under) : 1.0;
  // How broken its surface is: the bore's front while it climbs, decaying behind it over a share
  // of the swash's excursion (R / beta); the backwash is the calm sheet's.
  const float x = max(front - hh, 0.0) / max(w.slope, 1e-3);
  const float reach_m = clamp(k_sheet_bore_share * w.run_up / max(w.slope, 1e-3), 0.3, 3.0);
  const float bore = uprush && front > hh ? strength * exp(-x / reach_m) : 0.0;
  const float sigma = k_sheet_calm_slope + (k_sheet_bore_slope - k_sheet_calm_slope) * bore;
  // The ripples: two octaves of gradient noise, cross-faded along a drift so they boil and are
  // continuous in the clock; the slope the footprint cannot hold goes to the lobe.
  const float cycle = t / k_sheet_cycle_s;
  float2 g = float2(0.0, 0.0);
  float kept = 0.0;
  for (uint k = 0; k < 2; ++k) {
    const float ph = frac(cycle + 0.5 * float(k));
    const float weight = 1.0 - abs(2.0 * ph - 1.0);
    const float2 drift = float2(0.6, 0.8) * (ph * 2.0) + float2(13.7 * float(k), 5.3 * float(k));
    const float keep = footprint > 0.0 ? clamp(k_sheet_cell_m / (2.0 * footprint) - 1.0, 0.0, 1.0)
                                       : 1.0;
    const float keep_fine =
        footprint > 0.0 ? clamp(k_sheet_fine_m / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
    const float3 a = water_channel_noise(p / k_sheet_cell_m + drift, 0x5a17u + 7u * k);
    const float3 b = water_channel_noise(p / k_sheet_fine_m - drift, 0x5a29u + 7u * k);
    g += weight * (0.8 * keep * a.yz + 0.6 * keep_fine * b.yz);
    kept += weight * (0.64 * keep * keep + 0.36 * keep_fine * keep_fine);
  }
  // The two phases' weights sum to 1 and the gradient's rms is about 1 a unit cell, so the slope's
  // rms is about sigma where both octaves are held.
  o.slope = sigma * g;
  o.dropped = sigma * sigma * max(1.0 - kept, 0.0);
  o.smooth = smoothstep(k_sheet_rough_film_m, k_sheet_smooth_film_m, d);
  return o;
}

// The sheet's lobe over a body of roughness `body`: the grains' under a film thinner than they
// are high, the water's own over a deeper one, widened by the ripples the pixel could not hold.
float water_sheet_roughness(float smooth, float dropped, float body) {
  return water_roughness(lerp(k_sheet_sand_roughness, body, smooth), dropped);
}

// A normal `n` with the sheet's ripples `slope` added at the share `share` of the place the sheet's
// band is.
float3 water_sheet_normal(float3 n, float2 slope, float share) {
  const float2 g = float2(-n.x, -n.z) / max(n.y, 1e-3) + share * slope;
  return normalize(float3(-g.x, 1.0, -g.y));
}

// ---- the foam of a wave that breaks (S100 stage B; docs/experiments/shore.md, "The break and the
// foam"; water.md, "The swash") -------------------------------------------------------------------
// Foam is born where a wave of the train breaks and nowhere else, rides in on the bore's face, is
// left on the water behind it and on the sheet up the beach, and decays — **a function of the clock
// and the place, with nothing kept**: the train is periodic in its group of seven, so "which waves
// passed here broken, and how long ago" is a sum over the last few waves, each a closed form.
//
// The decay: an e-folding of 4 s (Callaghan, Deane, Stokes and Ward 2012: individual whitecaps'
// foam decays in 0.2 to 10.4 s, area-weighted 1.4 to 4.8 s; shore.md).
static const float k_water_foam_decay_s = 4.0;
// No air is entrained by a wave under about 2 cm, and the foam is whole from 6 cm: whitecaps start
// with the first breaking wavelets, Beaufort 3 (shore.md, "The break and the foam").
static const float k_water_foam_min_height = 0.02;
static const float k_water_foam_full_height = 0.06;
// A wave whose surf similarity (Iribarren) number is past 3.3 surges up the beach without breaking
// (Battjes 1974): no foam; whole under 2.
static const float k_water_surging_lo = 2.0;
static const float k_water_surging_hi = 3.3;
// The waves a place's foam is summed back over: three periods of a sea's 5.6 s is e^-4 of a wave's
// foam; a lake's second-long waves overlap, and the older ones are under the newer.
static const uint k_water_foam_waves = 3;

// How much a wave of height `h` at period `period_s` foams on a foreshore of `slope`: nothing when
// it is too small to entrain air or surges without breaking.
float water_foam_strength(float h, float period_s, float slope) {
  if (!(h > k_water_foam_min_height)) return 0.0;
  const float l0 = k_water_g * period_s * period_s / k_water_two_pi;
  const float xi = slope / sqrt(max(h, 1e-4) / max(l0, 1e-3));
  return smoothstep(k_water_foam_min_height, k_water_foam_full_height, h) *
         (1.0 - smoothstep(k_water_surging_lo, k_water_surging_hi, xi));
}

// The raft's cell: 0.6 of the wave's height, 6 to 60 cm.
float water_foam_cell(float h) { return clamp(0.6 * h, 0.06, 0.6); }

// **The lace's cell follows the water under it** (W157-2; water.md, "The swash's lace"): a
// decimetre on a sheet a few centimetres thin (the reels' cells of a decimetre or two, whatever the
// wave), growing by one and a half times the water's depth to the wave's raft (`water_foam_cell`) where the surf is
// deep enough to carry it — one function of the depth on both sides of the still waterline, the
// sheet's own (`water_lace_depth`) on the sand and the still water's offshore. Until W157-2 the
// cell was 15 cm on the sheet and the raft's 30 to 60 cm on the water, and the lace's zone of large
// threads ended on the still waterline, a ruled line across the picture (the coordinator's capture
// of the forest's eastern sea); the bubbles' cells are set by the turbulence that made them, whose
// eddies scale with the depth, so they grow seaward, not at a line (the 1.5 metres a metre is the
// engine's choice: no measured cell size against depth was read).
static const float k_lace_cell_min_m = 0.1;
static const float k_lace_cell_per_depth = 1.5;
float water_lace_cell(float depth_m, float h) {
  const float top = max(water_foam_cell(h), k_lace_cell_min_m);
  return clamp(k_lace_cell_min_m + k_lace_cell_per_depth * max(depth_m, 0.0), k_lace_cell_min_m,
               top);
}
// The water's depth the lace's cell is read from, at ground `hh` over the still level with the
// sheet's front at `front`: the sheet's (half the front's height over the ground, to a quarter of
// the run-up and 2 cm: the pool's rule, `water_sheet_surface`'s) or the still water's, the deeper,
// so the two meet at the still waterline.
float water_lace_depth(float hh, float front, float run_up) {
  return max(clamp(0.5 * (front - hh), 0.0, 0.25 * run_up + 0.02), -hh);
}

// (W152's `water_foam_mass`, the islands of two octaves of gradient noise over a threshold the
// density set, went with W157: the shore's foam is `water_lace`, below. Its threshold's ridges, the
// value noise's contour lines W152 removed, were rings because they were several levels of one
// field; the lace is the one zero line of its field, so it draws no rings, and a density changes
// how wide its threads are, never where they run.)

// **The shore's foam is a lace** (W157, W157-2; water.md, "The swash's lace"). What a swash carries
// (the reels `foamy-swash`, `foam-spots-wet-sand`) is a network of thin threads of bubbles round
// open holes of many sizes, densest along the bore's front and thinning behind it, the holes
// drawn out into streaks along the way the sheet runs up and drains back, and broken into lengths
// where the bubbles have burst. Here: the zero line of a field of three octaves of gradient noise
// a factor of two apart, the cell's octave whole and the finer at `k_lace_fine_share` of it (so
// small holes open inside the large ones: W157's one octave drew a labyrinth of even width, all
// closed loops), cross-faded by the cell's place between two octaves, so a cell that changes
// across the beach changes the pattern's scale continuously and never multiplies the place by a
// varying number (which, a kilometre from the body's origin, is a pattern sliding by hundreds of
// cells a metre); each octave the mean of two taps `k_lace_tap` of its cells either side along
// `up`, which takes out variation along the run and none across it (holes drawn out along it),
// further apart by `stretch`, how far the sheet has drawn its surface out since the bore laid the
// foam (`water_sheet_spread`'s inverse). A thread is the pixels within a half-width of that line,
// measured in metres as the field's value over its gradient's length; the half-width grows with
// the density (slowly to a fifth of a cell at the beach lace's cap, then fast to 0.78 of one,
// where the threads close into the bore's whole white front), thickens and thins along a thread by
// the finest octave and goes to nothing over a tenth of its length, where a thread breaks. **The
// pixel's share is the thread's coverage of the pixel** (a box the footprint wide across the
// thread), which keeps its mean as the pixel grows past the thread, where until W157-2 the edge's
// smoothstep widened with the footprint and a thread under a pixel drew as a pale band twice its
// width; and past the pattern's resolution the share is the pattern's mean, `water_lace_mean`
// (0.46 d + 1.2 d^5 through 1 - e^-x, fit within 0.02 to the pattern measured over 400 m^2 at each
// density: the W157-2 log's `lace4.py`; W157's 1 - e^(-2.8 w) was the one octave's). The density
// comes in with its streaks (`water_foam_streaks`), which a pixel resolves from far further away
// than the lace. `shift` metres along `up` is how far the water under the place has carried the
// lace since it was laid (the caller's). Six noise lookups a pixel.
static const float k_lace_base_m = 0.05;     // the lace's octaves: 5 cm times a power of two
static const float k_lace_fine_share = 0.35;  // the finer octave's weight against the cell's
static const float k_lace_tap = 0.3;          // the taps' offset, the octave's cells
float water_lace_mean(float d) {
  const float d2 = d * d;
  return 1.0 - exp(-(0.46 * d + 1.2 * d2 * d2 * d));
}
float3 water_lace_octave(float2 x, float2 o, uint seed) {
  return 0.5 * (water_channel_noise(x - o, seed) + water_channel_noise(x + o, seed));
}
float water_lace(float2 p, float2 up, float shift, float stretch, float cell, uint wave,
                 float density, float footprint) {
  const float d = clamp(density, 0.0, 1.0);
  if (!(d > 0.0)) return 0.0;
  const float opacity = 1.0 - exp(-3.0 * d);
  const float keep = footprint > 0.0 ? clamp(cell / (4.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
  if (!(keep > 0.0)) return water_lace_mean(d) * opacity;
  const uint seed = 0x3c1bu + 977u * (wave % 4093u);
  // The octave the cell is in, and its place between it and the next.
  const float level = log2(max(cell, k_lace_base_m) / k_lace_base_m);
  const float lo = floor(level);
  const float a = level - lo;
  const uint octave = uint(lo);
  const float c = k_lace_base_m * exp2(lo);
  const float2 q = p - up * shift;
  const float2 o = up * (k_lace_tap * clamp(stretch, 1.0, 2.5));
  // Each octave's seed is its own (an octave keeps its pattern as the cell moves through it).
  const float3 n0 = water_lace_octave(q * (2.0 / c), o, seed + 61u * (octave + 1u));
  const float3 n1 = water_lace_octave(q / c, o, seed + 61u * (octave + 2u));
  const float3 n2 = water_lace_octave(q * (0.5 / c), o, seed + 61u * (octave + 3u));
  const float w0 = k_lace_fine_share * (1.0 - a);
  const float w1 = k_lace_fine_share + (1.0 - k_lace_fine_share) * (1.0 - a);
  const float w2 = a;
  const float value = w0 * n0.x + w1 * n1.x + w2 * n2.x;
  const float2 grad = (2.0 * w0 * n0.yz + w1 * n1.yz + 0.5 * w2 * n2.yz) / c;  // per metre
  const float dist = abs(value) / max(length(grad), 1e-3 / c);  // metres to the zero line
  const float dp = d;
  const float dp3 = dp * dp * dp;
  const float wp = 0.18 * dp + 0.6 * dp3 * dp3;
  // Thicker and thinner along a thread by the finest octave, and broken where it is thinnest.
  const float bead = clamp(0.5 + n0.x / (4.0 * k_channel_noise_rms), 0.0, 1.0);
  const float half_width = cell * wp * max(2.2 * bead - 0.35, 0.0);
  const float e = max(footprint, 0.1 * cell);
  const float thread =
      clamp((min(dist + 0.5 * e, half_width) - max(dist - 0.5 * e, -half_width)) / e, 0.0, 1.0);
  return lerp(water_lace_mean(d), thread, keep) * opacity;
}

// **Foam lies in streaks** (W157-2; water.md, "The swash's lace"): the flow that carries a bore's
// foam gathers its bubbles into lines where the water converges, drawn out along the way it runs,
// with thinner lace between — which is what a pixel sees of a lace from a height, where the lace
// itself is under it (the reels `foamy-swash`, `backwash-foam-spots`; until W157-2 the density was
// one number over a whole sheet and, the lace under a pixel, the sheet one pale tone: the
// coordinator's plate). The factor the lace's density takes: a quarter between the lines and up to
// 1.75 on them, the lines the zero line of a gradient noise a metre and a half across smoothed by
// three taps one of it apart along `up` (so they run up and down the slope), 9 to 27 cm wide and
// broken into lengths by a field twice their scale (an unbroken network was a labyrinth from 24 m:
// this leg's second flight), widened and dimmed together past a pixel's footprint so a line far
// off keeps its share and does not sparkle. Not on a bore's own front, which is whole along its
// crest. A field thresholded into patches (the first try of this leg) drew soft white smudges from
// 5 m, a mottle again; lines do not. Four noise lookups a pixel. (The scale, width and contrast are the engine's choices.)
static const float k_foam_streak_m = 1.5;
static const float k_foam_streak_width_m = 0.18;
float water_foam_streaks(float2 p, float2 up, float shift, uint wave, float footprint) {
  const uint seed = 0x51d3u + 977u * (wave % 4093u);
  const float2 x = (p - up * shift) / k_foam_streak_m;
  const float2 o = up * 1.0;
  const float3 n = 0.25 * water_channel_noise(x - o, seed) + 0.5 * water_channel_noise(x, seed) +
                   0.25 * water_channel_noise(x + o, seed);
  const float dist = abs(n.x) / max(length(n.yz), 1e-3) * k_foam_streak_m;  // metres to the line
  // The lines come and go over twice their scale, and are wider where they are whole.
  const float g = water_channel_noise(x * 0.5, seed + 7u).x / k_channel_noise_rms;
  const float present = smoothstep(-0.4, 0.6, g);
  const float line = k_foam_streak_width_m * (0.5 + present);
  const float width = sqrt(line * line + footprint * footprint);
  const float y = dist / width;
  return 0.25 + 1.5 * present * (line / width) * exp(-y * y);
}
// **The sheet draws its surface out as it runs** (W157-2; water.md, "The swash's lace"): the
// share of the foam a bore laid at a place that still covers it, the sheet's surface having
// stretched since. A swash is the dam-break flow of a collapsed bore on a slope (Shen and Meyer
// 1963; Peregrine and Williams 2001: Ritter's solution in a frame that decelerates with the
// slope), whose velocity is linear along the sheet with gradient 2 / (3 t), t the time since the
// collapse — so every length along the sheet grows as t^(2/3) and a foam carried with the water
// covers (t1 / t)^(2/3) of what it covered when the front laid it at t1 (the two papers not
// opened; the sheet's speed along the slope read as Hu and others 2015 restate Shen and Meyer's
// solution, and the stretch follows from it: water.md). Foam laid low on the beach, early, is
// spread thin by the time the front stops; foam laid near the top, late, hardly; so the lace is
// densest just behind the bore and thins behind it, and the band between the still waterline and
// the front is mostly the wet sheet — where until W157-2 every place the front passed kept the
// lace's cap (0.7) less its bubbles' bursting, and from above, the lace under a pixel, the band
// read as a pale plate (the coordinator's capture). `laid` and `now` are in periods since the
// sheet set off; the stretch stops when the sheet has drained (`span`); `k_swash_spread_t0` is the
// bore's collapse, a few hundredths of a period (the engine's choice), so the first metre is not
// infinitely thinned. Its inverse is how far the lace's holes are drawn out (`water_lace`'s
// `stretch`).
static const float k_swash_spread_t0 = 0.03;
float water_sheet_spread(float laid, float now, float span) {
  const float t1 = max(laid, 0.0) + k_swash_spread_t0;
  const float t = max(min(now, span), laid) + k_swash_spread_t0;
  return pow(t1 / t, 2.0 / 3.0);
}
// **How much foam a wave of height `h` makes, and how long it lasts.** A breaker's foam is the air
// it entrains, which goes with the energy it loses: a decimetre wavelet spilling on a lake's shore
// leaves flecks, a metre of surf a raft. The density a wave leaves is h / 0.5 m, whole from half a
// metre, and its e-folding is the 4 s of an open-sea whitecap times sqrt(h / 1 m), within [0.25,
// 1] of it: Callaghan et al.'s decay times grow with the breaker's scale (a small plume's bubbles
// are shallow and gone in a second). Both are stated shapes between the measurements' ends, not
// fits (shore.md, "The break and the foam").
float water_foam_amount(float h) { return clamp(h / 0.5, 0.0, 1.0); }
float water_foam_decay(float h) { return k_water_foam_decay_s * clamp(sqrt(max(h, 0.0)), 0.25, 1.0); }

// ---- the beach's white at the top tier (W139; docs/experiments/white-water.md, "Beaches") --------
// The low tier lays the lace (`water_lace` since W157, `water_foam_lace` until W152) at a density that is whole from a half-metre
// wave, so any surf drew the bore and its sheet as one flat white sheet (the wind row's gale: the
// swash flooding the beach white). What a beach shows instead (the reels `foamy-swash`,
// `swash-coral-sand`, `sunset-lace-shorebreak`, `backwash-foam-spots`, `foam-spots-wet-sand`):
// **the bore's front** a thin bright band of tumbling white, ragged along the shore; **behind it a
// lace** of threads round larger dark cells that never closes into a sheet, thinning as the sheet
// spreads and as its bubbles burst; and **spots left on the sand** as the sheet drains back from
// under them, fading over seconds. Every height it reads is `water_white_sea`'s.
//
// **The sea's numbers, read in one place** (the seam with the wind row, white-water.md, "The wind,
// read in one place"): the shore record's height and period are `water_swash_numbers`' at the
// load (gpu_scene.cpp; the scene's wind and swell train, W136); a body's surface's are rewritten
// from the wind's `sea_state` as it moves, by `water_wind_frame` (scene_wind.cpp, W136-2), so the
// white on a surface follows the sea now. Every top-tier white below reads it through this call.
struct WaterWhiteSea {
  float height_m;  // the significant wave height the beach breaks
  float period_s;
};
WaterWhiteSea water_white_sea(WaterShore s) {
  WaterWhiteSea o;
  o.height_m = s.height_m;
  o.period_s = s.period_s;
  return o;
}
WaterWhiteSea water_white_sea_of(WaterSurface* s) {
  WaterWhiteSea o;
  o.height_m = s->height_m;
  o.period_s = s->period_s;
  return o;
}

// (The white the wind raises offshore, away from any shore, is water_whitecaps.slang's; its cover by
// the wind is a law worked out on the CPU, `gfx::water_whitecap_cover`: W133.)

// **A sheet's foam thins to nothing at the top of its own reach** (W152-2; water.md, "The foam's
// pattern"). Each sheet of the group climbs to its own height and leaves its foam behind it, and
// until W152-2 that foam was 0.4 of its density right up to the line the sheet reached, where it
// stopped: a hard edge at every sheet's top, the edges of the three or four sheets on the beach at
// once a stack of lines along the shore and, over a dome of the ground, nested rings — the
// owner's fingerprints in the sheets, which by elimination were not the arrival's (W152-2's
// proof: healed, the arrival left them where they were). The tip of a sheet is millimetres deep
// and carries what bubbles the bore pushed up, thinning to none (shore-mechanics.md, "The sheet as
// a film"), so the density goes as the sheet's own depth there: `r` is sqrt(1 - the share of the
// sheet's excursion the place stands at), 0 at its top, and the foam is whole from 0.6 of it
// down (the top third of the excursion by height: the engine's choice).
float water_sheet_top_taper(float r) { return (1.0 - 0.6 * (1.0 - r)) * smoothstep(0.0, 0.6, r); }
// The densest a sheet's lace may be: past it the cells would close into a sheet.
static const float k_beach_lace_max = 0.7;
// The bore's band: its width over the wave's height, within these metres.
static const float k_beach_band_per_h = 0.35;
static const float k_beach_band_min_m = 0.06;
static const float k_beach_band_max_m = 0.7;

// **The foam on the sheet at the top tier** (`water_uprush_foam`'s): as the low tier's, wave by
// wave, with the band and the capped lace, stranded on the sand as the backwash bares it (W152).
float water_uprush_foam_top(WaterShore s, WaterSwashPlace w, float2 p, float hh, float t,
                            float footprint) {
  const WaterWhiteSea sea = water_white_sea(s);
  const float h = sea.height_m * min(w.jitter, 1.0);
  const float strength = water_foam_strength(h, sea.period_s, w.slope);
  if (!(strength > 0.0)) return 0.0;
  const float z_lo = -k_swash_rundown * w.run_up;
  const float c = t / w.period + w.phase;
  const float kf = floor(c);
  const float u = c - kf;
  const float q = k_swash_uprush;
  const float amount = water_foam_amount(h);
  const float decay = water_foam_decay(h);
  const float band = clamp(k_beach_band_per_h * h, k_beach_band_min_m, k_beach_band_max_m);
  // The front is ragged along the shore at the band's and the lace's scales.
  const float rag = band * (1.2 * water_value_noise(p / (4.0 * band)) +
                            0.5 * water_value_noise(p / band + float2(5.3, 1.7)) - 0.85);
  // The lace of the sheet whose foam is densest here (W157): one pattern a pixel, carried up the
  // beach and back by the water under it, `shift` metres.
  float best = 0.0;
  uint best_wave = 0u;
  float best_shift = 0.0;
  float best_stretch = 1.0;
  float best_front = hh;
  float best_dense = 0.0;  // W157-2: the bore's own front, which takes no streaks
  for (uint back = 0; back < k_water_foam_waves + k_swash_overlap - 1u; ++back) {
    const int wave = int(kf) - int(back);
    const float a = water_swash_reach(w, wave);
    const float ck = max((hh - z_lo) / (a - z_lo), 0.0);
    if (!(ck <= 1.0)) continue;
    const float span = water_swash_span(a, w.run_up, w.slope, w.period);
    const float r = sqrt(1.0 - ck);
    const float u1 = (1.0 - r) * q * span;
    const float since = u + float(back) - u1;  // periods since its front arrived here
    if (since < 0.0) continue;
    const float vv = (u + float(back)) / span;  // the sheet's own phase
    const uint j = uint(wave + int(k_swash_group) * 64) % k_swash_group;
    // W157-2: what is left of the foam the front laid here, its bubbles burst and the sheet's
    // surface drawn out since.
    const float spread = water_sheet_spread(u1, u + float(back), span);
    const float life = exp(-since * w.period / decay) * spread;
    // The front's height now: past it (the backwash has bared the place) the sheet's lace is
    // stranded on the sand.
    const float front = vv < 1.0 ? z_lo + (a - z_lo) * water_swash_shape(vv) : z_lo;
    if (front < hh) {
      // Bared (W152): the sheet's lace is stranded on the sand as it was on the water — the same
      // pattern at the same density, decaying as it did — so nothing switches as the backwash
      // passes. Until W152 the backwash's passing swapped the lace for a field of 5 cm spots of
      // value noise at a hard threshold, which flashed on and off as squares with every sheet.
      const float stranded = min(amount * water_sheet_top_taper(r), k_beach_lace_max) * life;
      if (stranded > best) {
        best = stranded;
        best_wave = j;
        best_shift = 0.0;
        best_stretch = 1.0 / spread;
        best_front = front;
        best_dense = 0.0;
      }
      continue;
    }
    // Behind the front: the bore's band, dense and ragged, opening into the lace.
    float dense = 0.0;
    if (vv < q) {
      const float x = max(front - hh, 0.0) / max(w.slope, 1e-3) + rag;
      dense = sqrt(amount) * exp(-max(x, 0.0) / band) * smoothstep(-0.3 * band, 0.0, x) *
              sqrt(1.0 - vv / q);
    }
    const float lace = min(amount * water_sheet_top_taper(r), k_beach_lace_max) * life;
    const float density = max(dense, lace);
    if (density > best) {
      best = density;
      best_wave = j;
      // The water under the place has run up behind the front: half the front's way past the
      // place along the slope (a sheet's water moves slower than its tip, which is fastest:
      // shore-mechanics.md, "The sheet as a film"), and back as the front drains past it.
      best_shift = 0.5 * (front - hh) / max(w.slope, 1e-3);
      best_stretch = 1.0 / spread;
      best_front = front;
      best_dense = dense;
    }
  }
  if (!(best > 0.02)) return 0.0;
  // The lace behind the front lies in streaks; the front's band is whole.
  const float laced = best * water_foam_streaks(p, w.up, best_shift, best_wave, footprint);
  const float density = max(best_dense, best_dense < best ? laced : 0.0);
  if (!(density > 0.02)) return 0.0;
  const float cell = water_lace_cell(water_lace_depth(hh, best_front, w.run_up), h);
  return strength *
         water_lace(p, w.up, best_shift, best_stretch, cell, best_wave, density, footprint);
}

// **The foam on the water at the top tier** (`water_bore_foam`'s): the roller on the face as the low
// tier's, and the foam left behind it capped at the lace's density, so the surf zone is a raft of
// cells and threads over dark water and not a white sheet.

// **Whether a wave of the group is breaking here, and how hard** (W152; water.md, "The surf"). A
// wave whose height the flux left it, `ratio` of the limit gamma d at the group's shape `group`
// (plus the second train's elevation under its crest, `second` times the cosine `cross` of the
// two's phase), stands at the limit, and that its height with nothing broken, `unbroken`, would
// be over it, is breaking: inside the surf zone Battjes and Janssen's dissipation holds the wave
// at the limit and every wave the limit holds is a bore with a roller. Until W152 the foam was
// whole only from 1.5 of the limit on the height the flux left — which breaking holds at about 1 —
// so the saturated surf drew almost none, only short dashes where the two trains' crests met: the
// owner's "nothing is seen to break". A wave the bar broke and the trough lets reform is under the
// limit there, `ratio` below `k_water_breaking_from`, and makes none until the depth asks again.
// The onset thickens over a quarter of the limit past it, so a breaking stretch still grows from
// its ends.
static const float k_water_breaking_from = 0.85;
// **A crest is not one height along its length** (W157; water.md, "Where a crest breaks"): `crest`
// is the wave's height here over its crest's mean (`water_crest_height`), so a crest stands over the
// limit first at its highest point and the white starts there and spreads along it as the wave
// shoals (the peel), and a breaking stretch ends where the crest under it is lower, its white
// thinning to nothing over the stretch the share takes to fall — where until W157 a crest broke
// along its whole length at once and its stretch ended on the straight line the two trains' crests
// meet on, at its whole width and whiteness: the owner's slabs with square ends.
//
// **A break the second train starts grows from its point** (W157): a wave too low to break alone
// breaks where the second train's crest lifts it, a stretch round the point the two crests meet,
// and that point runs along the crest (about c / tan 26 deg, twice the wave's speed, for the second
// train's 26 degrees). The roller takes some of a period to grow from the lip's first spill to the
// bore (the engine's choice: 0.3 of one; the transition's length was not read), so its white grows
// over about 0.6 of a wavelength along the crest from the stretch's end — over which the second
// train's term changes by about 1.2 times its height (0.6 L sin 26 deg of its 2 pi L phase, 1.65
// rad, at its steepest). So the share of such a break rises over `k_water_peel_develop` times the
// second train's height past the onset, where a wave the limit holds by itself (`own`) is whole as
// before. Until W157 both rose over 0.15 of the limit, a couple of metres of the crest.
static const float k_water_peel_develop = 1.2;
float water_broken(float ratio, float unbroken, float second, float group, float cross,
                   float crest) {
  const float own = ratio * group * crest;
  const float held = (ratio * group + second * cross) * crest;
  const float own_free = unbroken * group * crest;
  const float free = (unbroken * group + second * cross) * crest;
  // Both tests, the height the flux left and the height with nothing broken (the outer break
  // line's), grow so: at the outer line the stretch's ends are where `free` crosses.
  const float grown =
      max(smoothstep(k_water_breaking_from, 1.0, own),
          smoothstep(k_water_breaking_from, 1.0 + k_water_peel_develop * second, held));
  const float begun = max(smoothstep(1.0, 1.25, own_free),
                          smoothstep(1.0, 1.25 + k_water_peel_develop * second, free));
  return grown * begun;
}

// **The height along a crest** (W157; water.md, "Where a crest breaks"). A sea is short-crested: a
// wave's height varies along its crest as it does along its group, over the crest's length, which
// the directional spread sets: the along-crest wavenumbers spread over k sin(theta), which Snell's
// law keeps from deep water to the shore (k sin(theta) is constant along a ray), so the length is
// about 1 / (k0 sigma_theta) wherever the wave is — refraction lengthens a crest against the local
// wavelength, not in metres (Longuet-Higgins 1956). With a sea's spread of about 0.3 rad that is
// half a deep-water wavelength, `k_water_crest_wavelengths`, the noise's cell (the engine's choice
// of spread: the numbers of the sources were not read, water.md). Two independent fields of
// gradient noise at that cell (rms 1) are mixed at an angle each wave of the group turns by the
// golden angle, so each wave of the seven has a field of its own (about independent of its
// neighbours', the mix of two Gaussian fields being one) for the price of two lookups a pixel; the
// factor is 1 plus `k_water_crest_spread` times it — 0.2, a little under the group's own swing
// about its mean (0.775 +- 0.225) — clamped at two and a half deviations.
static const float k_water_crest_wavelengths = 0.5;
static const float k_water_crest_spread = 0.2;
float2 water_crest_fields(WaterSurface* s, float2 p) {
  const float length_m = k_water_crest_wavelengths * k_water_two_pi / max(s->k0, 1e-4);
  return float2(water_channel_noise(p / length_m, 0x7e11u).x,
                water_channel_noise(p / length_m, 0x7e2fu).x) /
         k_channel_noise_rms;
}
float water_crest_height(float2 fields, uint j) {
  const float angle = 2.39996323 * float(j);
  const float v = cos(angle) * fields.x + sin(angle) * fields.y;
  return 1.0 + k_water_crest_spread * clamp(v, -2.5, 2.5);
}

// **The foam on the water** at body-local p, still depth d (the tide's in), clock t. Wave k - j
// passed here (u + j) periods ago; it had broken by here if its shoaled height had reached the
// breaker index, G(k - j) H Ks(d) >= 0.78 d — the same limit the pool's lift caps the train's
// height by — so the foam starts at each wave's own break line, further out for the group's larger
// waves, and there is none seaward of the largest's. The wave coming in carries a roller on its
// face.
float water_bore_foam(WaterSurface* s, float2 p, WaterField f, float d, float t, float footprint,
                      uint tier) {
  const WaterWhiteSea sea = water_white_sea_of(s);  // the one read of the sea's state (W133)
  if (!(sea.height_m > 0.0) || !(sea.period_s > 0.0) || !(d > 0.0)) return 0.0;
  // The height the place's wave has: the lee's, and what refraction brought here (S102, second
  // pass: the energy-flux field's `incident`; a point gathers surf, its lee is quiet).
  const float shelter = water_shelter(f) * f.incident;
  const float h = sea.height_m * shelter;
  // By the slope of the place's own stretch of shore (S102): a wave that surges up a steep rock
  // whole leaves no foam there while the same train spills on the beach beside it.
  const float strength = water_foam_strength(h, sea.period_s, water_place_slope(s, f));
  if (!(strength > 0.0)) return 0.0;
  // **Foam is born where the flux is being lost** (second pass; water.md, "The surf"): a wave of
  // the group has broken here where the height the flux left it — `kept` of the unbroken one, so a
  // wave that broke on a bar is under the limit across the trough behind — reaches gamma d; and
  // with a second train, where its crest and the second's coincide first: the second's elevation
  // under this wave's crest, at the phase the two arrivals and the wave's number give, is added,
  // so the break starts on a stretch of the crest and runs along it.
  const float limit = k_water_breaking_gamma * d;
  const float first = s->train_m > 0.0 ? s->train_m : sea.height_m;
  const float ratio =
      first * shelter * f.kept * water_shoaling(water_wavenumber(s->k0, d), d) / limit;
  // The same wave had nothing broken it on its way in (W152): over the limit, it is breaking here.
  const float unbroken = f.kept > 1e-3 ? ratio / f.kept : ratio;
  float second = 0.0;
  float cross_phase = 0.0;
  float cross_step = 0.0;
  if (s->cross_m > 0.0 && s->cross_period_s > 0.0) {
    second = s->cross_m * shelter * f.kept *
             water_shoaling(water_wavenumber(s->cross_k0, d), d) / limit;
    cross_phase = frac((f.arrival - f.arrival2) / s->cross_period_s);
    cross_step = sea.period_s / s->cross_period_s;
  }
  // The group's largest has not broken, at the highest a crest stands along its length (W157).
  if (!((ratio + second) * (1.0 + 2.5 * k_water_crest_spread) > k_water_breaking_from)) return 0.0;
  // At the top tier (W139) the bore's front is ragged along the crest at the lace's scale and the
  // foam it leaves is a lace whose cells stay open (`k_beach_lace_max`), not a sheet.
  const float rag = tier != 0u
                        ? 0.03 * (water_value_noise(p / (2.0 * water_foam_cell(h))) - 0.5)
                        : 0.0;
  const float lace_max = tier != 0u ? k_beach_lace_max : 1.0;
  const float c = water_train_cycles(s, t, f.arrival) + rag;
  const float k = floor(c);
  const float u = c - k;
  const float cell = water_lace_cell(d, h);  // W157-2: the depth's, meeting the sheet's
  const float amount = water_foam_amount(h);
  const float decay = water_foam_decay(h);
  const uint next = uint(int(k) + 1 + int(k_swash_group) * 64) % k_swash_group;
  // **Where the white starts on the face** (W152-2; water.md, "The breaker's face"): the crest
  // stands where the leaning train puts it, beta / 2 pi of a period early (`water_train_lean`), and
  // the white is born by the breaker's type, from the surf similarity parameter at the break,
  // xi_b = tan(slope) / sqrt(H_b / L0) (Battjes 1974): a spilling breaker (xi_b under 0.4) whitens
  // at its crest and spills down the face; a plunging one (0.4 to 2) throws its lip ahead and its
  // white starts where the lip lands, about a height ahead of the crest (the engine's choice: the
  // jet's reach was not read), and is denser (the engine's choice: Kana 1978 found an order more
  // under a plunging breaker than a spilling one as high, but of suspended sand and not of foam). A
  // heightfield carries the lean and where the white starts; the lip's overhang and the tube under
  // it need geometry it does not have.
  const float local_k = water_wavenumber(s->k0, d);
  const float drawn = min(ratio, 1.0) * limit;
  const float lean = water_train_lean(drawn, local_k, d);
  const float l0 = k_water_g * sea.period_s * sea.period_s / k_water_two_pi;
  const float xi = water_place_slope(s, f) / sqrt(max(limit, 1e-3) / l0);
  const float plunge = smoothstep(0.3, 0.5, xi) * (1.0 - smoothstep(1.8, 2.2, xi));
  const float crest_u = 1.0 - lean / k_water_two_pi;
  const float ahead = plunge * drawn * local_k / k_water_two_pi;  // a height ahead, in periods
  const float face_hi = crest_u - 0.03 - ahead;
  // How much of its foam a crest makes: `water_broken` (W152; until then a ramp from 0.9 to 1.5 of
  // the limit on the height breaking had already held at 1). **A breaking stretch's ends taper**
  // (W152-2): a break starts at a point of the crest and peels along it, its roller growing from
  // nothing at the break point, so the white's width on the face and the roller's behind the crest
  // go with how far the crest is into its break (`water_broken`'s share), not only its density —
  // a stretch ends in a wedge, where it ended at its whole width in a straight cut along the line
  // the two trains' crests meet on.
  const float2 crest_fields = water_crest_fields(s, p);  // W157: the height along each crest
  const float broke_next =
      water_broken(ratio, unbroken, second, water_swash_group(next),
                   cos(k_water_two_pi * frac(cross_phase + float(next) * cross_step)),
                   water_crest_height(crest_fields, next));
  const float face =
      smoothstep(face_hi - 0.09 * (1.0 - 0.5 * lean) * broke_next - 1e-3, face_hi, u) *
      (1.0 + 0.5 * plunge);
  // The roller on the face of the wave coming in: a raft where the wave is big, flecks where not.
  // W157: the densest of it and the foam the waves before left is drawn once, as `water_lace`.
  float best = amount * broke_next * min(face, 1.0);
  uint best_wave = next;
  float best_roller = 1.0;  // W157-2: the share of the best that is a roller's, which takes no streaks
  for (uint back = 0; back < k_water_foam_waves; ++back) {
    const uint j = uint(int(k) - int(back) + int(k_swash_group) * 64) % k_swash_group;
    const float broke =
        water_broken(ratio, unbroken, second, water_swash_group(j),
                     cos(k_water_two_pi * frac(cross_phase + float(j) * cross_step)),
                     water_crest_height(crest_fields, j));
    // The bore's own white for its roller behind the crest, then the lace. **The roller is as long
    // as the bore is high** (W152): 1.5 H on the face, the engine's choice inside the 1 to 3 H the
    // literature gives (Svendsen 1984's area 0.9 H^2 over Duncan 1981's face is 2.9 H, an upper
    // bound by Martins et al. 2018: shore-mechanics.md, "The front heals at a wavelength"), which at
    // the bore's speed sqrt(g d) is a few hundredths of a period; until W152 it was a fifth of one,
    // 2.8 m of whole white behind a metre's bore on the beach scene, drawn now that the saturated
    // surf breaks as slabs with straight ends.
    const float roller =
        clamp(1.5 * min(ratio, 1.0) * k_water_breaking_gamma * d /
                  (sqrt(k_water_g * d) * sea.period_s),
              0.02, 0.2) * broke;
    const float cap = lerp(1.0, lace_max, smoothstep(0.0, max(roller, 1e-3), u + float(back)));
    const float density = min(amount * broke, cap) * exp(-(u + float(back)) * sea.period_s / decay);
    if (density > best) {
      best = density;
      best_wave = j;
      best_roller = 1.0 - smoothstep(0.0, max(roller, 1e-3), u + float(back));
    }
  }
  if (!(best > 0.02)) return 0.0;
  // Drawn out along the way the waves run (the arrival's gradient), as the swash's along its slope,
  // and behind the roller in streaks.
  const float run = length(f.arrival_grad);
  const float2 along = run > 1e-6 ? f.arrival_grad / run : float2(0.0, 0.0);
  const float density = best * lerp(water_foam_streaks(p, along, 0.0, best_wave, footprint), 1.0, best_roller);
  return strength * water_lace(p, along, 0.0, 1.0, cell, best_wave, density, footprint);
}

// **The foam on the sheet** over ground `hh` metres above the instant's still level: the bore that
// collapsed at the shoreline carries its foam up the beach as the front's thin line — a few
// centimetres, strongest as it sets off and gone as the front stalls at its top, never on the way
// back — and leaves it behind on the sheet, where it decays from the moment the front passed
// (`u1`, the same crossing the wet sand's age is taken from), less of it the higher it was left.
float water_uprush_foam(WaterShore s, WaterSwashPlace w, float2 p, float hh, float t,
                        float footprint, uint tier) {
  if (!water_swash_on(s)) return 0.0;
  if (tier != 0u) return water_uprush_foam_top(s, w, p, hh, t, footprint);
  const WaterWhiteSea sea = water_white_sea(s);  // the one read of the sea's state (W133)
  const float h = sea.height_m * min(w.jitter, 1.0);
  const float strength = water_foam_strength(h, sea.period_s, w.slope);
  if (!(strength > 0.0)) return 0.0;
  const float z_lo = -k_swash_rundown * w.run_up;
  const float c = t / w.period + w.phase;
  const float kf = floor(c);
  const float u = c - kf;
  const float q = k_swash_uprush;
  const float amount = water_foam_amount(h);
  const float decay = water_foam_decay(h);
  float foam = 0.0;
  float best = 0.0;  // the densest sheet's lace (W157), drawn once
  uint best_wave = 0u;
  float best_shift = 0.0;
  float best_stretch = 1.0;
  float best_front = hh;
  // Every sheet that can still be on the beach, and the waves whose foam has not decayed (S102: a
  // sheet's phase runs over its own span, so a wave back may still be climbing).
  for (uint back = 0; back < k_water_foam_waves + k_swash_overlap - 1u; ++back) {
    const int wave = int(kf) - int(back);
    const float a = water_swash_reach(w, wave);
    const float ck = max((hh - z_lo) / (a - z_lo), 0.0);
    if (!(ck <= 1.0)) continue;  // this wave never came this high
    const float span = water_swash_span(a, w.run_up, w.slope, w.period);
    const float r = sqrt(1.0 - ck);
    const float u1 = (1.0 - r) * q * span;
    const float since = u + float(back) - u1;  // periods since its front arrived here
    if (since < 0.0) continue;
    const float v = (u + float(back)) / span;  // the sheet's own phase
    if (v < q) {
      // The front's line, `x` metres behind it along the slope.
      const float front = z_lo + (a - z_lo) * water_swash_shape(v);
      const float x = max(front - hh, 0.0) / max(w.slope, 1e-3);
      const float thin = clamp(0.5 * h, 0.03, 0.25);
      const float width = max(thin, footprint);
      const float y = x / width;
      foam = max(foam, sqrt(amount) * exp(-y * y) * (thin / width) * sqrt(1.0 - v / q));
    }
    const uint j = uint(wave + int(k_swash_group) * 64) % k_swash_group;
    const float spread = water_sheet_spread(u1, u + float(back), span);  // W157-2, as the top's
    const float density =
        amount * water_sheet_top_taper(r) * exp(-since * w.period / decay) * spread;
    if (density > best) {
      best = density;
      best_wave = j;
      // As the top tier's (W157): the lace rides up with the water behind the front, and back.
      const float now = v < 1.0 ? z_lo + (a - z_lo) * water_swash_shape(v) : z_lo;
      best_shift = 0.5 * max(now - hh, 0.0) / max(w.slope, 1e-3);
      best_stretch = 1.0 / spread;
      best_front = now;
    }
  }
  if (best > 0.02) {
    const float cell = water_lace_cell(water_lace_depth(hh, best_front, w.run_up), h);
    const float density = best * water_foam_streaks(p, w.up, best_shift, best_wave, footprint);
    foam = max(foam, water_lace(p, w.up, best_shift, best_stretch, cell, best_wave, density,
                                footprint));
  }
  return strength * foam;
}

// **The foam over a lifted body's water at the shore** (W157-2; water.md, "The swash's lace"): the
// surf's (`water_bore_foam`) seaward of the still waterline and the sheet's (`water_uprush_foam`)
// over the bank, cross-faded over a metre and a half of the slope either side of the line. The
// two are clocked by different things (the train's crests offshore, the sheets' fronts on the
// sand) and laid by different waves' seeds, so where until W157-2 one stopped and the other began
// at the line, the lace's threads ended along it and its density stepped: a ruled seam along the
// still waterline, which nothing in nature marks. Inside the band the surf's is taken at a depth
// of at least a quarter of it, so it does not end on the line either.
float water_shore_foam(WaterShore s, WaterSwashPlace w, float2 p, float hh, float t,
                       float footprint, uint tier) {
  if (s.surface == 0) return water_uprush_foam(s, w, p, hh, t, footprint, tier);
  WaterSurface* surface = (WaterSurface*)s.surface;
  if (!water_swash_on(s)) {
    return hh < 0.0 ? water_bore_foam(surface, p, water_field_at(surface, p), -hh, t, footprint,
                                      tier)
                    : 0.0;
  }
  const float band = clamp(1.5 * w.slope, 0.004, 0.1);
  const float k = smoothstep(-band, band, hh);
  float foam = 0.0;
  if (k < 1.0) {
    foam = water_bore_foam(surface, p, water_field_at(surface, p), max(-hh, 0.25 * band), t,
                           footprint, tier);
  }
  if (k > 0.0) foam = lerp(foam, water_uprush_foam(s, w, p, hh, t, footprint, tier), k);
  return foam;
}
// **A ground pixel in the swash** (the resolve's water stage, before the material; S99 moved the
// darkening, the sheet's and the film's gloss into the ground's material, wet_ground.slang): `h`
// its height above the body's level. Under the sheet (h below the front and the tide) the ground
// is saturated under a whole film — the sheet's water; above it the sand is as wet as the clock
// says (`water_swash_wetness`) and its film lasts `k_swash_film_s`; the foam rides the front and
// is laid over the lit pixel by the caller.
WaterWetGround water_swash_saturation(WaterShore s, float2 p, float h, float t, float tide_phase,
                                      float footprint, uint tier) {
  WaterWetGround g;
  g.foam = 0.0;
  g.sheet = 0.0;
  g.body = s.material;
  g.sheet_slope = float2(0.0, 0.0);
  g.sheet_smooth = 1.0;
  g.sheet_dropped = 0.0;
  float front = 0.0;
  bool uprush = false;
  WaterSwashPlace w = {};
  if (water_swash_on(s)) w = water_swash_place(s, p);
  // The level the swash stands on: the tide's, and the setup of the place's own shore (S102,
  // second pass).
  const float hh = h - water_swash_tide(s, tide_phase) - w.level;
  // The bed the swash planes (W152-2): under the place's highest reach (the tide's level alone
  // without a swash), fading over the reach's top fifth — a function of the place, not the clock,
  // so the ripples do not come and go with the sheets.
  const float reach = water_swash_on(s) ? w.run_up * w.jitter : 0.0;
  g.planed = 1.0 - smoothstep(0.8 * reach, max(reach, 1e-3), hh);
  if (water_swash_on(s)) {
    // Above every sheet this stretch of shore can send (S102: the record's band is the steepest
    // stretch's, most ground in it is over its own): the fringe's damp alone, which is what the
    // age's search would find with no wave reaching — and nothing else is asked.
    if (hh >= w.run_up * w.jitter) {
      g.film = 0.0;
      g.s = s.wet_m > 0.0 && hh >= 0.0 && hh < s.wet_m
                ? k_swash_fringe * (1.0 - smoothstep(0.0, s.wet_m, hh))
                : 0.0;
      return g;
    }
    front = water_swash_front(w, t, uprush);
    g.s = water_swash_wetness(s, w, t, hh, g.film);
  } else {
    // A tide alone: the waterline is the tide's level, and the sand above it the fringe's.
    g.film = hh < 0.0 ? 1.0 : 0.0;
    g.s = hh < 0.0 ? 1.0 : (s.wet_m > 0.0 && hh < s.wet_m ? wet_ground_fringe(hh, s.wet_m) : 0.0);
  }
  // (hh under the front: the ground is under the sheet.) Since W152 the sheet thins to nothing at
  // its front (`water_sheet_surface`'s cover), so the ground under its last millimetres is as wet
  // as the sheet is deep there and no more: each front was a step from the film the sheet before
  // left to a whole one, drawn as a hard line — and where several sheets stand on the sand, as the
  // owner's stacked sheets and, round a place the train reaches last, rings.
  if (front > hh && water_swash_on(s)) {
    const float cover = s.surface != 0
                            ? smoothstep(0.0, k_sheet_edge_m,
                                         min(0.5 * (front - hh), 0.25 * w.run_up + 0.02))
                            : 1.0;
    g.s = max(g.s, cover);
    g.film = max(g.film, cover);
  }
  if (water_swash_on(s)) g.foam = water_uprush_foam(s, w, p, hh, t, footprint, tier);
  // A lifted body's sheet, and the film it leaves as it drains, is that body's water (S102, second
  // pass): the ground under it is drawn as the mesh's thin water is. Since W152 that water is the
  // sheet's own surface — thinning to nothing at its front, broken behind a bore, the grains'
  // where it is thinner than they are — as `water_pixel` draws the mesh's water over the bank.
  if (s.surface != 0 && water_swash_on(s)) {
    g.sheet = g.film;
    if (g.sheet > 0.0) {
      const WaterWhiteSea sea = water_white_sea(s);
      const float strength =
          water_foam_strength(sea.height_m * min(w.jitter, 1.0), sea.period_s, w.slope);
      const WaterSheetSurface sheet =
          water_sheet_surface(w, p, hh, front, uprush, t, strength, footprint, g.film);

      g.sheet_slope = sheet.slope;
      g.sheet_smooth = sheet.smooth;
      g.sheet_dropped = sheet.dropped;
    }
  }
  return g;
}

// ---- thin live water on the ground (R273; water-shading.md, "Thin live water on the ground";
// docs/experiments/live-water-surface-grounding.md, "What each reader of a live body reads") ------
// A live body's grid as the resolve reads it (gfx::WaterLiveGrid, water_live_grid.h: the 64 bytes
// deform.slang's `WaterLiveGrid` mirrors for the pool, its last four words named here): `state` the
// depths (`nx * ny` f32, cell (x, z) at `z * nx + x`), `bed` the bed's heights over the datum, the
// cells' square side, the datum less the body's level, cell (0, 0)'s low corner in the body's frame,
// and the body's instance, its water material's place in the table and the scene's terrain mesh.
struct WaterLiveRecord {
  uint64_t state;
  uint64_t bed;
  uint nx;
  uint ny;
  float cell_m;
  float level_offset;
  float origin_x;
  float origin_z;
  float dry_depth_m;
  float park_m;
  uint instance;
  uint material;
  uint terrain_mesh;
  float manning_n;  // the area's Manning's n, s m^-1/3; 0: none (R273, 2026-12-16)
};
// The depth at which the ground under a live film is saturated: a tenth of a millimetre (the
// engine's choice, to be measured against a capture; the one road sensor's paper read gives 0.1 mm
// as its accuracy and no threshold, and the solver's dry depth of 1e-9 m is a numerical floor, not
// a wetness).
static const float k_live_wet_m = 1.0e-4;
// The depth at which the film is whole and the body's sheet is drawn on the ground's own pixels:
// the depth that drowns the bed's roughness, one to three times its random roughness, a smooth
// soil's 2 mm (the grounding's §1; no terrain layer carries a roughness yet).
static const float k_live_film_m = 2.0e-3;
// The film's weight at a depth: nothing at `k_live_wet_m`, whole at `k_live_film_m`. The ground's
// pixels draw the body's sheet by it and the body's own pixels its surface, so the mesh's edge
// inside the film is no edge.
float water_live_film(float depth) {
  return saturate((depth - k_live_wet_m) / (k_live_film_m - k_live_wet_m));
}
// **Which still water fades its top in from the waterline** (W373, `renderer.water.shore_fade`;
// water.md, "The shore"): 0 `baked`, the default, a baked body over its `shore_m` and a live one not
// at all; 1 `both`; 2 `neither`; 3 `mirror` (W375), both whole from the film's 2 mm by
// `water_live_film` (visibility_resolve.slang, `water_pixel`). Set only off the default.
[vk::constant_id(373)] const uint k_water_shore_fade = 0u;  // gfx::k_spec_water_shore_fade
// **The film by the ground's relief** (R273, 2026-12-16, behind `renderer.water.live_relief_mm`,
// off; water-shading.md, "Thin live water on the ground"): the same weight with its knee at the
// depth `knee` that drowns the ground's own relief, the layer's word where one is carried. Whole
// at the knee, so a film thinner than the grains stand is wet ground and not yet the sheet.
float water_live_film_to(float depth, float knee) {
  return saturate((depth - k_live_wet_m) / (knee - k_live_wet_m));
}

// **The lobe of running water, until R274 draws the flow's own surface** (R273, 2026-12-16; the
// owner's answer of 2026-12-14, the run's regime's option B: docs/experiments/
// live-water-track-regime.md, §5 step 3). Water running over rough ground is broken below a cell,
// and its slopes' variance is folded into the lobe as the swash folds its sheet's ripples
// (`water_roughness`: alpha'^2 = alpha^2 + sigma^2): a broken, blurred mirror over the bed with no
// pattern, and still water the lobe it had. The flow's speed is Manning's from the level's slope
// and the state's depth, U = |S|^(1/2) h^(2/3) / n, and its Froude number U / sqrt(g h).
// **The rms slope by the Froude number is a judgement call** (no slope statistics of a
// supercritical sheet were reached; W365 is to ground it), kept in this one function so a grounded
// policy replaces it whole: nothing at rest, rising linearly to the swash's calm sheet's slope at
// Fr 1 and on to a bore's broken front's at Fr 2, held there.
static const float k_live_calm_slope = k_sheet_calm_slope;    // a calm supercritical sheet
static const float k_live_broken_slope = k_sheet_bore_slope;  // a bore's broken front
static const float k_live_calm_froude = 1.0;
static const float k_live_broken_froude = 2.0;
float water_live_slope_rms(float froude) {
  if (!(froude > 0.0)) return 0.0;
  if (froude <= k_live_calm_froude) return k_live_calm_slope * (froude / k_live_calm_froude);
  return lerp(k_live_calm_slope, k_live_broken_slope,
              saturate((froude - k_live_calm_froude) / (k_live_broken_froude - k_live_calm_froude)));
}
// **The same slope from a flume's runs** (W365, 2026-12-22, `renderer.water.live_flume_slope`, off;
// water-shading.md, "The lobe by a flume's runs"; docs/experiments/live-water-surface-grounding.md,
// "How steep a flowing surface is: a flume's runs"). False unless a pipeline sets it, so off is
// R273's policy above and none of what follows.
[vk::constant_id(365)] const bool k_water_live_flume = false;  // gfx::k_spec_water_live_flume
// **Derived from the source, never measured as a slope**: 0.048 is the mean over twelve runs of the
// surface's height (its standard deviation) times its stationary wave's wavenumber, 0.045, times
// what the shorter waves add (1.03 to 1.09, by the companion paper's model spectrum): the root mean
// square of the gradient's length, both axes, as `water_roughness` takes it. By run it is 0.031 to
// 0.088, with no trend in the Froude number. Dolcetti, Horoshenkov, Krynkin and Tait 2016, Phys.
// Fluids 28, 105105, CC BY 4.0, Table II: surface Froude numbers 0.41 to 0.68, depths 40 to 101 mm,
// one bed. Their speed is the **surface's**; the state gives the depth's mean.
// **It is the whole of the slope's variance**, all of it the lobe's while nothing draws the
// ripples: what R274 draws, it subtracts here.
static const float k_live_flume_slope = 0.048;
// The surface over the mean: the baked channel's 7/6 (`k_channel_surface_factor`, the 1/6 power law
// that goes with Manning's). The flume's own profiles, exponents 1/3.5 to 1/2.8, say 1.29 to 1.36.
static const float k_live_surface_factor = 7.0 / 6.0;
// The slowest speed a gravity-capillary wave has, 0.23 m/s: no wave stands on a slower surface (the
// same paper). Under it the pattern is the turbulence's, carried: 0.007 at the one run that slow,
// 0.19 m/s (its height is measured; that its pattern is a depth long is this engine's assumption).
static const float k_live_wave_speed = 0.23;
static const float k_live_carried_speed = 0.19;
static const float k_live_carried_slope = 0.007;
// **From here on the engine's own choices, of no source**: how each value joins the next. By speed
// the waves come in from 0.23 m/s to 0.30, the slowest run that had them; by the surface's Froude
// number from 0.30, the run that had none, to 0.41, the lowest that had them; the carried slope
// goes as the speed's square and is held from 0.23 m/s; 0.048 is held from 0.68 to where the mean's
// Froude number is 1, and from there rises to R273's 0.25 at 2, held past it, the judgement call it
// was; and water shallower than the flume's 4 cm goes back to R273's policy, whole at 2 cm.
static const float k_live_wave_whole_speed = 0.30;
static const float k_live_wave_froude = 0.30;
static const float k_live_wave_whole_froude = 0.41;
static const float k_live_film_policy_m = 0.02;
static const float k_live_flume_policy_m = 0.04;
// The rms slope by the depth's mean speed and the depth: 0 at rest and on a dry sample, continuous
// in both, and never falling as the flow quickens.
float water_live_flume_rms(float speed, float depth) {
  if (!(speed > 0.0) || !(depth > 0.0)) return 0.0;
  const float froude = speed / sqrt(9.81 * depth);
  const float surface = k_live_surface_factor * speed;
  const float slow = min(surface, k_live_wave_speed) / k_live_carried_speed;
  const float carried = k_live_carried_slope * slow * slow;
  const float stands =
      saturate((surface - k_live_wave_speed) / (k_live_wave_whole_speed - k_live_wave_speed)) *
      saturate((k_live_surface_factor * froude - k_live_wave_froude) /
               (k_live_wave_whole_froude - k_live_wave_froude));
  const float tranquil = lerp(carried, k_live_flume_slope, stands);
  const float flume =
      lerp(tranquil, k_live_broken_slope,
           saturate((froude - k_live_calm_froude) / (k_live_broken_froude - k_live_calm_froude)));
  return lerp(water_live_slope_rms(froude), flume,
              saturate((depth - k_live_film_policy_m) /
                       (k_live_flume_policy_m - k_live_film_policy_m)));
}
// The flow's slope variance (sigma^2) at a sample of depth `depth` and level slope `slope`: 0 at
// rest, on a dry sample and where the grid names no Manning's n.
float water_live_dropped(WaterLiveRecord g, float depth, float2 slope) {
  if (!(g.manning_n > 0.0) || !(depth > 0.0)) return 0.0;
  const float speed = sqrt(length(slope)) * pow(depth, 2.0 / 3.0) / g.manning_n;
  if (k_water_live_flume) {
    const float rms = water_live_flume_rms(speed, depth);
    return rms * rms;
  }
  const float sigma = water_live_slope_rms(speed / sqrt(9.81 * depth));
  return sigma * sigma;
}

// **The flow's own surface, drawn** (R274, 2026-12-22, `renderer.water.live_detail`, off;
// water-shading.md, "The flow's own surface"): with it the lobe's variance is the law's at the
// **state's** speed and not Manning's, and water_live_detail.slang draws a part of it as ripples
// and takes that part out of the lobe. False unless a pipeline sets it, so off is the lobe above
// and no load of a momentum.
[vk::constant_id(274)] const bool k_water_live_detail = false;  // gfx::k_spec_water_live_detail
// The state's flow at a point: the depth's mean velocity along the body's x and z, m/s, and the
// wet corners' mean depth, metres; all 0 where there is none.
struct WaterLiveFlow {
  float2 velocity;
  float depth;
};
// The flow the last `water_live_wetness` that laid a sheet read, for the caller that draws its
// ripples: read there once, twelve loads. Written with `k_water_live_detail` alone.
static WaterLiveFlow g_live_flow;
// **The velocity is the momenta's mean over the depths' mean**, sum(w hu) / sum(w h) over the four
// cells' centres round `p`, w the bilinear weight and 0 at a dry cell. That is a mean of the wet
// corners' own velocities by w h, so it is never faster than the fastest of them, a corner nearly
// dry (whose hu / h is a small number over a smaller one) hardly counts, and no depth is divided by
// that is not the sum of the wet ones; 0 where no corner is wet. One field across the lines through
// the centres, as the slope is. A grid that names no Manning's n is no live area's: nothing says
// its state has the momenta's planes, and none is read (gfx::WaterLiveGrid::state).
WaterLiveFlow water_live_flow(WaterLiveRecord g, float2 p) {
  WaterLiveFlow o;
  o.velocity = float2(0.0, 0.0);
  o.depth = 0.0;
  if (!(g.manning_n > 0.0)) return o;
  const float2 f = (p - float2(g.origin_x, g.origin_z)) / g.cell_m;
  if (!(all(f >= float2(0.0, 0.0)) && all(f <= float2(float(g.nx), float(g.ny))))) return o;
  const float2 c = clamp(f - 0.5, float2(0.0, 0.0), float2(float(g.nx - 1u), float(g.ny - 1u)));
  const uint2 i0 = min(uint2(c), uint2(g.nx - 2u, g.ny - 2u));
  const float2 t = c - float2(i0);
  const uint k = i0.y * g.nx + i0.x;
  const uint plane = g.nx * g.ny;
  float* s = (float*)g.state;
  const float4 h = float4(s[k], s[k + 1u], s[k + g.nx], s[k + g.nx + 1u]);
  const float4 bw =
      float4((1.0 - t.x) * (1.0 - t.y), t.x * (1.0 - t.y), (1.0 - t.x) * t.y, t.x * t.y);
  const float4 w = bw * float4(h.x > g.dry_depth_m ? 1.0 : 0.0, h.y > g.dry_depth_m ? 1.0 : 0.0,
                               h.z > g.dry_depth_m ? 1.0 : 0.0, h.w > g.dry_depth_m ? 1.0 : 0.0);
  const float water = dot(w, h);
  if (!(water > 0.0)) return o;
  const uint u = k + plane;       // hu: along the body's x
  const uint v = k + 2u * plane;  // hv: along the body's z
  const float4 hu = float4(s[u], s[u + 1u], s[u + g.nx], s[u + g.nx + 1u]);
  const float4 hv = float4(s[v], s[v + 1u], s[v + g.nx], s[v + g.nx + 1u]);
  o.velocity = float2(dot(w, hu), dot(w, hv)) / water;
  o.depth = water / (w.x + w.y + w.z + w.w);
  return o;
}
// **The one budget of slope variance** (R274): the law in force, R273's or W365's, at the state's
// own speed and depth; exactly 0 at no speed. What the ripples draw of it comes out of the lobe.
float water_live_total(WaterLiveFlow f) {
  if (!(f.depth > 0.0)) return 0.0;
  const float speed = length(f.velocity);
  const float rms = k_water_live_flume ? water_live_flume_rms(speed, f.depth)
                                       : water_live_slope_rms(speed / sqrt(9.81 * f.depth));
  return rms * rms;
}

// The state at a point `p` of the body's frame: **the water's surface from wet cells only** (R273,
// 2026-12-10; docs/experiments/live-water-track-regime.md, §4 and §5 step 1). The four cells'
// centres round `p` (the body's mesh stands a vertex on each) carry their levels, bed plus depth; a
// cell at or under the solver's dry depth holds no water and carries no level of its own, but the
// one its wet neighbours among the four carry to it (`water_live_carried`), so the surface is the
// water's and never the bank's: a dry cell's bed taken into the surface drew the sheet on the
// ground past the waterline, up to a cell wide and ending on the dry cells' centres (2026-12-09's
// grey patch and bright line on the hollow, both the ground's own pixels by the ids capture of
// 2026-12-10). `surface` is that patch, bilinear; `slope` the level's slope at the four centres,
// interpolated (2026-12-11: one field across the cells, below); `depth` the surface over the
// state's bed, bilinear, never
// below nothing. `wet` false where none of the four holds water (nothing else is then read);
// `inside` false off the grid's rectangle, where nothing is read. `bed` the state's bed there,
// bilinear, in the body's frame, and `share` the bilinear weight of the four that hold water (1
// where all four do, 0 at a dry centre), which `water_live_wetness` reads (W374, 2026-12-20).
struct WaterLiveSample {
  float depth;
  float2 slope;
  float surface;  // the water's surface in the body's frame (the level's offset added)
  float bed;      // the state's bed in the body's frame (the level's offset added)
  float share;    // the wet corners' bilinear weight
  bool wet;
  bool inside;
};
// The level a dry corner of the four takes from its wet neighbours among them, given its own bed
// `bed`, its two edge neighbours' levels `a` and `b` and the diagonal's `d`, each with whether it
// is wet: the plane through the three where all three are; the mean of its wet edge neighbours
// otherwise; the diagonal's where it is the one wet. **A level standing over the dry corner's bed**
// is a front over a dry floor, where the state holds no water: the corner stands as far under its
// bed as the level would stand over it, the park at most (W242's rule for the mesh's dry vertex),
// so the surface meets the bed half-way between the centres and never at a dry centre's grid line.
// A level at or under the bed (a bank) is kept, and the waterline is where it meets the drawn
// ground.
float water_live_carried(float bed, float park, float a, bool wa, float b, bool wb, float d,
                         bool wd) {
  const float level = wa && wb ? (wd ? a + b - d : 0.5 * (a + b)) : (wa ? a : (wb ? b : d));
  return level > bed ? bed - min(level - bed, park) : level;
}
// A cell's level, bed plus depth, and whether it holds water, at cell (x, z) of the grid; a cell off
// the grid is dry and nothing is read for it.
float water_live_level_at(WaterLiveRecord g, int x, int z, out bool wet) {
  wet = false;
  if (x < 0 || z < 0 || x >= int(g.nx) || z >= int(g.ny)) return 0.0;
  const uint k = uint(z) * g.nx + uint(x);
  const float h = ((float*)g.state)[k];
  wet = h > g.dry_depth_m;
  return ((float*)g.bed)[k] + h;
}
// **The level's slope at a cell's centre along one axis** (R273, 2026-12-11), from the centre's
// level `c` and its two neighbours' on the axis, `l` and `r`, each with whether it holds water: the
// central difference where both neighbours are wet, one-sided from the centre where it and one
// neighbour are, level where the centre alone is. `.y` is 1 where the centre has a slope and 0
// where it has none, a dry centre without two wet neighbours on the axis: such a centre takes no
// part in the pixel's mean, so a dry centre carries its wet neighbours' slope and never a level
// one. A centre's slope is its own neighbourhood's alone, never the stencil's it is read from, so
// the field the pixel interpolates is one field across the lines through the centres, where the
// stencil moves to the next pair of cells.
float2 water_live_centre_slope(float l, bool wl, float c, bool wc, float r, bool wr, float cell) {
  if (wl && wr) return float2((r - l) / (2.0 * cell), 1.0);
  if (wc && wr) return float2((r - c) / cell, 1.0);
  if (wc && wl) return float2((c - l) / cell, 1.0);
  return float2(0.0, wc ? 1.0 : 0.0);
}
// The four corners' slopes on one axis (`v`, in the order 00, 10, 01, 11; `has` 1 where a corner
// has one) weighed by `b`, the bilinear weights: their weighted mean over the corners that have
// one, or `fallback` where none of the four has.
float water_live_mean_slope(float4 v, float4 has, float4 b, float fallback) {
  const float4 m = b * has;
  const float sum = m.x + m.y + m.z + m.w;
  return sum > 0.0 ? dot(m, v) / sum : fallback;
}
WaterLiveSample water_live_sample(WaterLiveRecord g, float2 p) {
  WaterLiveSample o;
  o.depth = 0.0;
  o.slope = float2(0.0, 0.0);
  o.wet = false;
  o.inside = false;
  o.surface = 0.0;
  o.bed = 0.0;
  o.share = 0.0;
  const float2 f = (p - float2(g.origin_x, g.origin_z)) / g.cell_m;
  if (!(all(f >= float2(0.0, 0.0)) && all(f <= float2(float(g.nx), float(g.ny))))) return o;
  o.inside = true;
  const float2 c = clamp(f - 0.5, float2(0.0, 0.0), float2(float(g.nx - 1u), float(g.ny - 1u)));
  const uint2 i0 = min(uint2(c), uint2(g.nx - 2u, g.ny - 2u));
  const float2 t = c - float2(i0);
  const uint k = i0.y * g.nx + i0.x;
  float* h = (float*)g.state;
  const float4 raw = float4(h[k], h[k + 1u], h[k + g.nx], h[k + g.nx + 1u]);
  // A cell at or under the solver's dry depth holds no water.
  const bool w00 = raw.x > g.dry_depth_m;
  const bool w10 = raw.y > g.dry_depth_m;
  const bool w01 = raw.z > g.dry_depth_m;
  const bool w11 = raw.w > g.dry_depth_m;
  if (!(w00 || w10 || w01 || w11)) return o;
  o.wet = true;
  float* b = (float*)g.bed;
  const float4 bed = float4(b[k], b[k + 1u], b[k + g.nx], b[k + g.nx + 1u]);
  const float4 wet_e = bed + raw;
  float e00 = wet_e.x;
  float e10 = wet_e.y;
  float e01 = wet_e.z;
  float e11 = wet_e.w;
  if (!w00) e00 = water_live_carried(bed.x, g.park_m, wet_e.y, w10, wet_e.z, w01, wet_e.w, w11);
  if (!w10) e10 = water_live_carried(bed.y, g.park_m, wet_e.x, w00, wet_e.w, w11, wet_e.z, w01);
  if (!w01) e01 = water_live_carried(bed.z, g.park_m, wet_e.x, w00, wet_e.w, w11, wet_e.y, w10);
  if (!w11) e11 = water_live_carried(bed.w, g.park_m, wet_e.y, w10, wet_e.z, w01, wet_e.x, w00);
  // **The slope, continuous across cells** (R273, 2026-12-11): the patch's own derivative is
  // constant from one centre to the next along an axis and steps on every line through the
  // centres, where the stencil moves on, which drew the hollow's run in flat bands a cell wide. The
  // slope is the four centres' own slopes (`water_live_centre_slope`, from each centre's neighbours
  // on the axis: the 4 x 4 block less its corners, 8 cells more than the four read above, paid on
  // every pixel at least one of whose four cells holds water), interpolated by the bilinear weights
  // over the centres that have one; the patch's derivative only where none of the four has, which
  // a wet corner never lacks, so only in the grid's outer half-cell band (where `t` is clamped to 0
  // or 1) and on lines of no weight. The ground's sheet and the live arm read the slope here; the
  // traced hit reads the same depth and draws no sheet, so it reads no slope.
  const int2 j = int2(i0);
  bool wa, wb, wc, wd, we, wf, wg, wh;
  const float ea = water_live_level_at(g, j.x - 1, j.y, wa);      // x - 1 of row 0
  const float eb = water_live_level_at(g, j.x - 1, j.y + 1, wb);  // x - 1 of row 1
  const float ec = water_live_level_at(g, j.x + 2, j.y, wc);      // x + 2 of row 0
  const float ed = water_live_level_at(g, j.x + 2, j.y + 1, wd);  // x + 2 of row 1
  const float ee = water_live_level_at(g, j.x, j.y - 1, we);      // z - 1 of column 0
  const float ef = water_live_level_at(g, j.x + 1, j.y - 1, wf);  // z - 1 of column 1
  const float eg = water_live_level_at(g, j.x, j.y + 2, wg);      // z + 2 of column 0
  const float eh = water_live_level_at(g, j.x + 1, j.y + 2, wh);  // z + 2 of column 1
  const float cm = g.cell_m;
  const float2 x00 = water_live_centre_slope(ea, wa, wet_e.x, w00, wet_e.y, w10, cm);
  const float2 x10 = water_live_centre_slope(wet_e.x, w00, wet_e.y, w10, ec, wc, cm);
  const float2 x01 = water_live_centre_slope(eb, wb, wet_e.z, w01, wet_e.w, w11, cm);
  const float2 x11 = water_live_centre_slope(wet_e.z, w01, wet_e.w, w11, ed, wd, cm);
  const float2 z00 = water_live_centre_slope(ee, we, wet_e.x, w00, wet_e.z, w01, cm);
  const float2 z10 = water_live_centre_slope(ef, wf, wet_e.y, w10, wet_e.w, w11, cm);
  const float2 z01 = water_live_centre_slope(wet_e.x, w00, wet_e.z, w01, eg, wg, cm);
  const float2 z11 = water_live_centre_slope(wet_e.y, w10, wet_e.w, w11, eh, wh, cm);
  const float4 bw =
      float4((1.0 - t.x) * (1.0 - t.y), t.x * (1.0 - t.y), (1.0 - t.x) * t.y, t.x * t.y);
  const float2 facet =
      float2(lerp(e10 - e00, e11 - e01, t.y), lerp(e01 - e00, e11 - e10, t.x)) / cm;
  o.slope = float2(
      water_live_mean_slope(float4(x00.x, x10.x, x01.x, x11.x), float4(x00.y, x10.y, x01.y, x11.y),
                            bw, facet.x),
      water_live_mean_slope(float4(z00.x, z10.x, z01.x, z11.x), float4(z00.y, z10.y, z01.y, z11.y),
                            bw, facet.y));
  const float level = lerp(lerp(e00, e10, t.x), lerp(e01, e11, t.x), t.y);
  const float under = lerp(lerp(bed.x, bed.y, t.x), lerp(bed.z, bed.w, t.x), t.y);
  o.surface = g.level_offset + level;
  o.depth = max(level - under, 0.0);
  o.bed = g.level_offset + under;
  o.share = dot(bw, float4(w00 ? 1.0 : 0.0, w10 ? 1.0 : 0.0, w01 ? 1.0 : 0.0, w11 ? 1.0 : 0.0));
  return o;
}

// **A ground point under a live body's thin water** (R273): what the state's depth there hands the
// ground's material, as the swash hands it the sheet's — the saturation, whole at `k_live_wet_m`;
// the film's weight, rising from there to whole at `k_live_film_m`; and with the film the body's
// sheet drawn on the ground's own pixels (`water_sheet_over_ground`), its surface the state's slope
// and its lobe the body's roughness. The wettest of `g` and this, as the shore's records combine.
// `p` is the ground point in the body's frame. Its depth is the water's surface over the point's
// own height (`water_live_sample`, the surface from wet cells only), so a bank pixel above the
// water beside it reads none and the waterline is where the water's level meets the drawn ground,
// curved as the ground is. A grid that names no water material wets the ground and draws no sheet.
// The sheet's lobe is widened by the flow (`water_live_dropped`, from the state's own depth at the
// sample and not the pixel's, since the flow is the cells'), as the live arm's is. `relief` is the
// ground's relief carried by its layers (R273, 2026-12-16, behind `renderer.water.live_relief_mm`;
// 0, the default, where none is): the film's knee is the larger of it and `k_live_film_m`.
// **The drawn ground is not the bed** (W374, 2026-12-20; water-shading.md, "Thin live water on the
// ground"): the ground's triangles stand off the state's bed by the drawing's error (a quarter of
// a drawn cell's twist, 15 mm on the forest's overflow), which under a sheet a few millimetres deep
// cut it into dry stripes a cell wide. So the pixel is lowered (or raised) toward the bed by an
// offset of its height over the bed, d, weighed by the wet corners' share: with k
// `k_live_drawn_m`, the offset is sign(d) max(min(|d|, 2k - |d|), 0) (written as a clamp of d to
// that reach), so the height read is the bed's for |d| <= k, climbs twice as steeply from k to 2k,
// and is the pixel's own past 2k: continuous, never falling as the ground rises. Where all four
// cells hold water, ground within k of the bed reads the state's own depth, the live arm's, and so
// relief the bed does not have (a bed coarser than the drawn ground, raised by boxes) draws under
// the sheet there: the cost of the mend. From k to 2k the lowering fades; ground past 2k is relief
// the water stops at, read at its own height as R273 read it. At a dry centre the share is 0 and
// the depth is the surface over the pixel's own height, R273's waterline; between, neither steps.
static const float k_live_drawn_m = 0.05;
WaterWetGround water_live_wetness(WaterLiveRecord r, float3 p, WaterWetGround g,
                                  float relief = 0.0) {
  const WaterLiveSample a = water_live_sample(r, p.xz);
  if (!a.wet) return g;
  const float rise = p.y - a.bed;
  const float reach = max(min(abs(rise), 2.0 * k_live_drawn_m - abs(rise)), 0.0);
  const float drawn = a.share * clamp(rise, -reach, reach);
  const float depth = max(a.surface - (p.y - drawn), 0.0);
  if (!(depth > 0.0)) return g;
  const float film = relief > k_live_film_m ? water_live_film_to(depth, relief)
                                            : water_live_film(depth);
  g.s = max(g.s, saturate(depth / k_live_wet_m));
  g.film = max(g.film, film);
  // W373 `both`: the body's top fades in from the waterline, so the ground's pixels inside the film
  // keep their own film's mirror, which the body's pixels beside them draw in the share they draw no
  // top, rather than the body's whole sheet.
  if (film > g.sheet && r.material != 0xffffffffu && k_water_shore_fade != 1u) {
    g.sheet = film;
    g.body = r.material;
    g.sheet_slope = a.slope;
    g.sheet_smooth = 1.0;
    // R274: the whole budget at the state's speed, so a reader that draws no ripple (one with no
    // pixel's footprint: a traced hit, the path tracer) keeps all of it in the lobe; the resolve
    // takes what it draws out of it (`water_live_detail`).
    if (k_water_live_detail) {
      g_live_flow = water_live_flow(r, p.xz);
      g.sheet_dropped = water_live_total(g_live_flow);
    } else {
      g.sheet_dropped = water_live_dropped(r, a.depth, a.slope);
    }
  }
  return g;
}

// ---- the channels' banks (S99; water.md, "Channels"; gfx::WaterShore's stretch fields) ---------
// A channel stretch's record: `stretch_a` and `stretch_b` its two points (x, z, the surface's
// height, the half width), instance-local; `wet_m` its bank's fringe (the spray band's included).
// A record of the banks' tree (a stretch, w > 0, or a node, w = -1; gfx::build_bank_tree).
bool water_shore_channel(WaterShore s) { return s.stretch_a.w != 0.0; }

// The saturation of a ground point `local` (instance-local) by a channel stretch: its height over
// the surface at its nearest place on the stretch, through the fringe; 0 off the stretch's reach
// (the half width and the fringe's run up a 1:25 bank — exactly where the run alone dries the
// ground, so the reach and the record's square end there and no further) and more than two metres
// under the surface (a fall's foot, below its lip).
//
// A bank is damp, not flooded: the fringe is held below the film's threshold (`k_wet_film_from`),
// so no bank carries standing water (the film is the swash's, and the channel's own surface is
// water), and the height a point is taken at is never less than its run from the wetted edge on
// the 1:25 the reach uses, so ground at or below the stage beside the channel (a floodplain, a
// cut's floor) dries over the reach instead of reading as saturated to its end. Without the two,
// v35's stream drew a standing film with a sun glint on every pebble out to 26 m (S99's captures,
// 2026-11-08).
static const float k_bank_run = 25.0;  // the bank's run per metre of rise: the reach's own
float water_channel_saturation(WaterShore s, float3 local) {
  const float2 a = s.stretch_a.xy;
  const float2 d = s.stretch_b.xy - a;
  const float len2 = dot(d, d);
  const float u = len2 > 0.0 ? saturate(dot(local.xz - a, d) / len2) : 0.0;
  const float half_width = lerp(s.stretch_a.w, s.stretch_b.w, u);
  const float across = length(local.xz - (a + d * u));
  if (!(across < half_width + k_bank_run * s.wet_m)) return 0.0;
  const float h = local.y - lerp(s.stretch_a.z, s.stretch_b.z, u);
  if (!(h > -2.0)) return 0.0;
  const float run = max(across - half_width, 0.0) / k_bank_run;
  return min(wet_ground_fringe(max(h, run), s.wet_m), k_wet_film_from);
}

// ---- channels of flowing water (gfx::k_material_water_channel; water.md, "Channels"; S96, S98) --
//
// A channel's mesh carries the **flow phase** in UV.x: the travel time from the channel's head,
// seconds, tau = integral ds / v, constant across a section and wrapped every
// `k_channel_period_s` (systems/water's channel.h). The speed and the direction are the phase's
// gradient over the triangle — its inverse length and its direction — taken from the three corners
// (`water_channel_flow`), so a channel needs no vertex attribute of its own.
//
// What a channel's surface is made of (S98; the grounding is docs/experiments/flowing-water.md):
//
//   - **Advected detail that never resets** (`water_channel_detail`): gradient noise in three
//     octaves over the body-local point, carried downstream by the flow-map technique (Vlachos 2010,
//     "Water flow in Portal 2"): two copies of the world-anchored pattern, each displaced by
//     `v t_k` along the flow with `t_k` running over a cycle of `k_channel_flow_cycle_s`, half a
//     cycle apart, cross-faded by a triangle wave, and each copy restarting at a place drawn from
//     its cycle's number, so nothing repeats until the clock wraps (1024 s). The largest octave is
//     of the order of the depth and the surface's height is Brocchini and Peregrine's q^2 / 2g with
//     q the shear velocity, falling as l^(2/3) to the smaller ones; an octave finer than twice the
//     pixel's footprint is faded out and its slope's variance goes into the roughness.
//   - **Long trains**: two sines carried by the phase as S96's ripples were, weak.
//   - **Standing waves** (`water_channel_standing`) where the Froude number is near 1: stationary
//     in the channel's frame (a function of the phase alone, never of the clock) at Kennedy's
//     wavelength 2 pi v^2 / g, as the two whole numbers of cycles a period either side of it,
//     cross-faded, so the wrap stays seamless.
//   - **The solve, read** (S106): UV.y is the section's hydraulic depth A / T, so the section's
//     Froude number is the phase's speed over sqrt(g UV.y), which is the solved one; nothing is
//     fitted to the bed. The speed at a pixel is the section's mean times the surface factor 7/6
//     (the 1/6 power law down a vertical) times its vertical's share of the mean, kappa (d /
//     D)^(2/3) with d the depth map's depth under the pixel (Manning's flow a vertical at one
//     friction slope; systems/water's channel.h has the derivation and kappa).
//   - **Aeration** from the critical Froude number and a speed of a metre a second (Chanson): foam
//     as advected noise blurred along the flow into streaks, densest in the thalweg.
//   - **A fall** (a triangle with a corner whose UV.y is negative: less the nappe's thickness): a
//     glassy sheet from the lip that turns white where it has fallen the break-up length of its
//     unit discharge (`k_channel_breakup_scale`), streaked down the face.
static const uint k_material_water_channel = 2097152u;  // gfx::k_material_water_channel (1 << 21; S97 took 20 the same night)
static const float k_channel_period_s = 8.0;  // water::k_channel_phase_period_s
// Froude: aeration starts at the critical flow and covers most of the surface at twice it.
static const float k_channel_foam_froude = 1.0;
static const float k_channel_foam_full = 2.0;
// The hydraulic depth is never read under this, metres (water::k_channel_depth_min_m; the mesh
// writes none smaller, and a vertex pulled by the simplifier may).
static const float k_channel_depth_min = 0.001;
// From the section's mean to the surface, and across the section (water::k_channel_surface_factor,
// k_channel_conveyance, k_channel_profile_max).
static const float k_channel_surface_factor = 7.0 / 6.0;
static const float k_channel_conveyance = 0.9;
static const float k_channel_profile_max = 1.5;
// The flow map's cycle, seconds: each copy is carried this long before it fades out. A divisor
// of the clock's 1024 s, so the clock's wrap falls where both copies restart.
static const float k_channel_flow_cycle_s = 1.0;
// The bed's roughness the shear velocity is taken with (Manning's n; the description's own does
// not reach the shader: flowing-water.md says so). Chow's gravel bed, normal.
static const float k_channel_manning_n = 0.04;
// Self-aeration from about a metre a second, the engine's choice: a plunging round jet takes air in
// from 0.73 to 1.58 m/s (Chanson, Aoki and Hoque 2004). The foam fades in over [0.8, 1.2] m/s.
static const float k_channel_aeration_speed = 1.0;  // water::k_channel_aeration_speed
// Standing waves: the Froude band they stand in (the engine's choice about the critical 1;
// Kennedy's own was not found, his 1963 paper not opened) and their steepness ka at its peak (a
// choice: a quarter of the Stokes limit), never above a quarter of the depth.
static const float k_channel_wave_froude_lo = 0.8;
static const float k_channel_wave_froude_hi = 1.6;
static const float k_channel_wave_steepness = 0.12;
// A fall's sheet is glassy until it has fallen a break-up length for its unit discharge q,
// 5.89 q^0.319 m (water::nappe_breakup_m: credited to Horeni 1956, not opened, and the two numbers
// in no source read), and whitens over the last of it (water::k_channel_breakup_from).
static const float k_channel_breakup_scale = 5.89;
static const float k_channel_breakup_power = 0.319;
static const float k_channel_breakup_from = 0.6;
// The fall's strands (S108): cells this wide across the face, metres, and this many cells of the
// phase a period down it (a quarter second of travel: a metre at 4 m/s).
static const float k_channel_strand_m = 0.12;
static const int k_channel_strand_cells = 32;
// A nappe's white needs water: none in a sheet thinner than the first, whole by the second, metres
// (a choice: a film of 2 mm over rock shows the rock; a centimetre of broken water is opaque).
static const float k_channel_veil_from_m = 0.0015;
static const float k_channel_veil_full_m = 0.010;
// A channel's shore fades over this much depth, metres (S108; visibility_resolve.slang,
// `water_channel_pixel`): the meniscus's centimetres, not a body's calm quarter metre.
static const float k_channel_shore_depth = 0.03;
// **Broken water on a steep bed** (W130; steep-streams.md, "What a small flow on a steep bed looks
// like"; water::channel_broken_share mirrors it). A stream on a bed steeper than a few per cent is
// a flight of steps and pools (Montgomery and Buffington 1997: step-pool from about 3 %, cascade
// from about 8 % to about 30 %), and at a small flow its water is white wherever it tumbles over a
// step or a clast; a reach-averaged solve gives such a reach a subcritical mean (the torrent's
// Froude numbers 0.3 to 0.9 down a 35 % bed), so the Froude rule alone drew it as clear glass. The
// share of the surface broken white rises with the sheet's own slope over [from, full] to `white`
// (a choice: a cascade's surface at low flow is mostly white, with dark water between), needs the
// energy to entrain air — g S V over [0.02, 0.2] m^2/s^3, the break between the bubble-free and the
// bubbly regimes of Ulseth et al. (2019) at its lower end — and needs water: none in a film, whole
// by a centimetre (the veil's two depths). Its cells are a clast's size, a choice: the steps' height
// is set by the clasts (Chin 1999), a few decimetres in a steep small stream.
static const float k_channel_steep_from = 0.03;
static const float k_channel_steep_full = 0.30;
static const float k_channel_steep_white = 0.6;
static const float k_channel_dissipation_from = 0.02;
static const float k_channel_dissipation_full = 0.2;
static const float k_channel_clast_m = 0.25;
// The section's Froude number over which the broken water comes in: none in a pool's 0.25, whole
// by 0.6, where the torrent's steep reaches run (a choice, the pools' and the reaches' own numbers);
// and the most a thread of white hides the water under it (a choice: aerated water a few
// centimetres deep still shows the bed dimly).
static const float k_channel_broken_froude_lo = 0.25;
static const float k_channel_broken_froude_hi = 0.6;
static const float k_channel_broken_opacity = 0.9;

// **White needs a section of water, not a film** (W139; water::channel_white_depth_gate): none
// where the section's hydraulic depth is under the first, metres, whole by the second.
static const float k_channel_white_depth_from = 0.01;
static const float k_channel_white_depth_full = 0.03;
// **The section's Froude number rides on each vertex** (W139; water::pack_channel_hydraulic): a
// reach vertex's UV.y is a half whose lowest five bits hold q = round(31 sqrt(Fr / 4)) and whose
// others the hydraulic depth. From one corner's half (its bits): float2(the hydraulic depth, the
// Froude number); a nappe's corner (negative) is itself and 0.
static const uint k_channel_froude_low = 31u;
static const float k_channel_froude_max = 4.0;  // water::k_channel_froude_max
float2 water_channel_unpack(uint half_bits) {
  const uint h = half_bits & 0xffffu;
  if ((h & 0x8000u) != 0u || h == 0u) return float2(f16tof32(h), 0.0);
  const float q = float(h & k_channel_froude_low) / float(k_channel_froude_low);
  return float2(f16tof32(h & ~k_channel_froude_low), k_channel_froude_max * q * q);
}

// The share of a channel's surface broken white by a steep bed (above): `slope` the sheet's own fall
// along the flow (rise over run), `speed` the section's mean, `depth` the water under the pixel.
float water_channel_broken_share(float slope, float speed, float depth) {
  return k_channel_steep_white *
         smoothstep(k_channel_steep_from, k_channel_steep_full, slope) *
         smoothstep(k_channel_dissipation_from, k_channel_dissipation_full,
                    k_water_g * slope * speed) *
         smoothstep(k_channel_veil_from_m, k_channel_veil_full_m, depth);
}
// **What the surface's pattern travels at** (W137; water::channel_travel_speed mirrors it;
// stream-speed.md, "What the eye reads: the threads, not the mean"): on a steep sheet the eye follows the jets over the
// steps and the white they carry, which have fallen a step's height H, sqrt(v^2 + 2 g H); the
// pattern is carried at sqrt(surface^2 + 2 g H w), w the step-pool's weight over the sheet's own
// slope (the broken share's), H a choice on the clasts' scale. Nothing but the pattern's travel
// reads it.
static const float k_channel_jet_m = 0.25;  // water::k_channel_jet_m
float water_channel_travel_speed(float surface_speed, float slope) {
  const float v = max(surface_speed, 0.0);
  return sqrt(v * v + 2.0 * k_water_g * k_channel_jet_m *
                          smoothstep(k_channel_steep_from, k_channel_steep_full, slope));
}
// The long trains: cycles of the phase a period, a static spatial frequency (cycles a metre).
static const float k_channel_train_cycles[2] = {17.0, 29.0};
static const float2 k_channel_train_space[2] = {float2(0.23, -0.31), float2(-0.37, 0.19)};
// The gradient noise's eight gradients, and the rms of its value (which the heights divide by,
// so an octave's rms height is the one asked for).
static const float2 k_channel_gradients[8] = {
    float2(1.0, 0.0),        float2(0.70710678, 0.70710678),   float2(0.0, 1.0),
    float2(-0.70710678, 0.70710678), float2(-1.0, 0.0),         float2(-0.70710678, -0.70710678),
    float2(0.0, -1.0),       float2(0.70710678, -0.70710678)};
static const float k_channel_noise_rms = 0.22;

// The flow over one triangle of a channel: the phase's gradient (seconds a metre, in the frame's
// space), the speed (m/s, its inverse length) and the direction downstream (unit).
struct WaterChannelFlow {
  float3 gradient;
  float speed;
  float3 direction;
};

// From the triangle's corners `p0..p2` (any common frame) and their phases `t0..t2`: the gradient
// g in the triangle's plane with g.(p1 - p0) = t1 - t0 and g.(p2 - p0) = t2 - t0.
WaterChannelFlow water_channel_flow(float3 p0, float3 p1, float3 p2, float t0, float t1,
                                    float t2) {
  const float3 e1 = p1 - p0;
  const float3 e2 = p2 - p0;
  const float d1 = t1 - t0;
  const float d2 = t2 - t0;
  const float a11 = dot(e1, e1);
  const float a12 = dot(e1, e2);
  const float a22 = dot(e2, e2);
  const float det = a11 * a22 - a12 * a12;
  WaterChannelFlow f;
  f.gradient = float3(0.0);
  if (abs(det) > 1e-12) {
    const float a = (d1 * a22 - d2 * a12) / det;
    const float b = (d2 * a11 - d1 * a12) / det;
    f.gradient = e1 * a + e2 * b;
  }
  const float g = length(f.gradient);
  f.speed = g > 1e-6 ? 1.0 / g : 0.0;
  f.direction = g > 1e-6 ? f.gradient / g : float3(0.0);
  return f;
}

// One phase in cycles, each term reduced before it is added: `cycles` a period of the phase,
// carried by `tau - time` (both seconds), plus a static part.
float water_channel_cycle(float cycles, float tau, float time, float fixed) {
  const float carried = frac(cycles * (tau / k_channel_period_s));
  const float clock = frac(cycles * (frac(time / k_channel_period_s)));
  return frac(carried - clock + frac(fixed));
}

// Gradient noise over the plane (quintic, eight gradients from `water_hash2`), its value and its
// gradient: float3(value, d/dx, d/dy). `seed` moves the lattice.
//
// It follows the code of Inigo Quilez's article "Gradient noise derivatives"
// (iquilezles.org/articles/gradientnoise): MIT License, which the site's index of articles gives
// its technical snippets; read at iquilezles.org on 2026-12-24. third_party/LICENSES.md, "Routines
// that follow a source", keeps the notice.
// engine-credit: Gradient noise derivatives
float3 water_channel_noise(float2 x, uint seed) {
  const float2 i = floor(x);
  const float2 f = x - i;
  const float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
  const float2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
  const int2 c = int2(i) + int2(int(seed % 4093u), int((seed / 4093u) % 4093u));
  const float2 ga = k_channel_gradients[(water_hash2(c) >> 13) & 7u];
  const float2 gb = k_channel_gradients[(water_hash2(c + int2(1, 0)) >> 13) & 7u];
  const float2 gc = k_channel_gradients[(water_hash2(c + int2(0, 1)) >> 13) & 7u];
  const float2 gd = k_channel_gradients[(water_hash2(c + int2(1, 1)) >> 13) & 7u];
  const float va = dot(ga, f);
  const float vb = dot(gb, f - float2(1.0, 0.0));
  const float vc = dot(gc, f - float2(0.0, 1.0));
  const float vd = dot(gd, f - float2(1.0, 1.0));
  const float k4 = va - vb - vc + vd;
  const float value = va + u.x * (vb - va) + u.y * (vc - va) + u.x * u.y * k4;
  const float2 d = ga + u.x * (gb - ga) + u.y * (gc - ga) + u.x * u.y * (ga - gb - gc + gd) +
                   du * (float2(vb - va, vc - va) + u.yx * k4);
  return float3(value, d);
}

// The same noise's value, **periodic in y** with period `wrap` cells, over twice its rms (so about
// [-1, 1] with an rms of a half): what a pattern carried by the wrapped phase is drawn with (a
// fall's strands, S108), since a lattice that repeats every `wrap` cells is the same either side
// of the phase's wrap.
// Its value is Quilez's too: the credit is at `water_channel_noise`.
// engine-credit: Gradient noise derivatives
float water_channel_noise_wrapped(float2 x, int wrap, uint seed) {
  const float2 i = floor(x);
  const float2 f = x - i;
  const float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
  const int cx = int(i.x) + int(seed % 4093u);
  const int y0 = ((int(i.y) % wrap) + wrap) % wrap;
  const int y1 = (y0 + 1) % wrap;
  const int row = int((seed / 4093u) % 4093u);
  const float2 ga = k_channel_gradients[(water_hash2(int2(cx, y0 + row)) >> 13) & 7u];
  const float2 gb = k_channel_gradients[(water_hash2(int2(cx + 1, y0 + row)) >> 13) & 7u];
  const float2 gc = k_channel_gradients[(water_hash2(int2(cx, y1 + row)) >> 13) & 7u];
  const float2 gd = k_channel_gradients[(water_hash2(int2(cx + 1, y1 + row)) >> 13) & 7u];
  const float va = dot(ga, f);
  const float vb = dot(gb, f - float2(1.0, 0.0));
  const float vc = dot(gc, f - float2(0.0, 1.0));
  const float vd = dot(gd, f - float2(1.0, 1.0));
  const float value = va + u.x * (vb - va) + u.y * (vc - va) + u.x * u.y * (va - vb - vc + vd);
  return value / (2.0 * k_channel_noise_rms);
}

// **The flow map's two copies** (Vlachos 2010): copy k's place is `velocity t_k` downstream of
// where its pattern is anchored (sample the pattern at p - offset), t_k the time into its cycle,
// the copies half a cycle apart and weighted by a triangle wave, so each fades out as it resets.
// Each restarts at a jump drawn from its cycle's number (within 37 m), so the pattern a place
// shows is never the same twice before the clock wraps.
struct WaterChannelPhases {
  float2 offset[2];
  float weight[2];
  float norm;  // 1 / sqrt(w0^2 + w1^2): the blend keeps the pattern's contrast
};

WaterChannelPhases water_channel_phases(float2 velocity, float time, uint seed) {
  WaterChannelPhases ph;
  for (uint k = 0; k < 2; ++k) {
    const float s = time / k_channel_flow_cycle_s + 0.5 * float(k);
    const float cycle = floor(s);
    const float t = s - cycle;
    const uint h = water_hash2(int2(int(cycle), int(k) + int(seed & 0xffffu) * 2));
    const float2 jump = float2(float(h & 0xffffu), float(h >> 16)) * (37.0 / 65536.0);
    ph.offset[k] = velocity * (t * k_channel_flow_cycle_s) + jump;
    ph.weight[k] = 1.0 - abs(2.0 * t - 1.0);
  }
  ph.norm = rsqrt(max(ph.weight[0] * ph.weight[0] + ph.weight[1] * ph.weight[1], 1e-4));
  return ph;
}

// The advected surface: the slope (d height / d x, d height / d z) of three octaves of noise, the
// largest `lambda0` metres with rms height `height` metres, each smaller by 0.47 with height
// falling as l^(2/3); `lost` the slope variance faded out by the footprint.
struct WaterChannelDetail {
  float2 slope;
  float lost;
};

WaterChannelDetail water_channel_detail(float2 p, WaterChannelPhases ph, float lambda0,
                                        float height, float footprint, uint seed) {
  WaterChannelDetail d;
  d.slope = float2(0.0, 0.0);
  d.lost = 0.0;
  float l = lambda0;
  float a = height;
  for (uint o = 0; o < 3; ++o) {
    const float keep = footprint > 0.0 ? clamp(l / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
    const float scale = a / (k_channel_noise_rms * l);  // noise gradient to slope
    float2 s = float2(0.0, 0.0);
    if (keep > 0.0) {
      for (uint k = 0; k < 2; ++k) {
        const float2 x = (p - ph.offset[k]) / l + float2(17.31, 41.73) * float(o);
        s += ph.weight[k] * water_channel_noise(x, seed + 101u * o).yz;
      }
    }
    d.slope += s * (scale * ph.norm * keep);
    // The faded part's rms slope, about the noise gradient's rms of one.
    const float gone = scale * k_channel_noise_rms * (1.0 - keep);
    d.lost += gone * gone;
    l *= 0.47;
    a *= 0.6045;  // 0.47^(2/3)
  }
  return d;
}

// The foam's pattern: noise of cells `l` metres, blurred along the flow (`along`, unit, x z) over
// three taps `stretch` cells apart into streaks, advected by the two copies; about [-1, 1].
float water_channel_streaks(float2 p, WaterChannelPhases ph, float2 along, float l, float stretch,
                            uint seed) {
  float v = 0.0;
  for (uint k = 0; k < 2; ++k) {
    float s = 0.0;
    for (int j = -1; j <= 1; ++j) {
      const float2 x = (p - ph.offset[k] + along * (float(j) * stretch * l)) / l;
      s += water_channel_noise(x, seed + 7u).x;
    }
    v += ph.weight[k] * s;
  }
  // Three taps of rms 0.22 averaged as a sum: rms about 0.22 sqrt(3) when the taps are apart.
  return v * ph.norm / (k_channel_noise_rms * 1.7320508);
}

// **Standing waves**: their slope at the phase `tau` over a triangle whose phase gradient is
// `gradient` (s/m) and section speed `speed`, of Froude number `froude`, over a centreline depth
// `dc`. Kennedy's wavelength 2 pi v^2 / g is g / (2 pi v) cycles a second of travel; the two whole
// numbers of cycles a period either side of it are cross-faded by where it lies between them, so a
// pattern of the phase alone stays seamless at the wrap and moves nowhere.
// Where they stand, by the section's Froude number: in, through 1, and out (also the share the
// waves over the clasts give way to them, W172: they are the same wave, drawn once).
float water_channel_standing_window(float froude) {
  return smoothstep(k_channel_wave_froude_lo, 1.0, froude) *
         (1.0 - smoothstep(1.3, k_channel_wave_froude_hi, froude));
}

float2 water_channel_standing(float3 gradient, float speed, float tau, float froude, float dc,
                              float footprint, uint seed) {
  const float window = water_channel_standing_window(froude);
  if (!(window > 0.0) || !(speed > 1e-3)) return float2(0.0, 0.0);
  const float wanted = k_channel_period_s * k_water_g / (k_water_two_pi * speed);
  const float lo = floor(wanted);
  const float share = wanted - lo;
  const float gl = length(gradient.xz);
  if (!(gl > 1e-6)) return float2(0.0, 0.0);
  const float2 along = gradient.xz / gl;
  float2 slope = float2(0.0, 0.0);
  for (uint i = 0; i < 2; ++i) {
    const float n = lo + float(i);
    const float w = i == 0 ? 1.0 - share : share;
    if (!(n >= 1.0) || !(w > 0.0)) continue;
    const float k = gl * n / k_channel_period_s;  // cycles a metre along the flow
    const float lambda = 1.0 / k;
    const float keep = footprint > 0.0 ? clamp(lambda / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
    const float amp = min(k_channel_wave_steepness * lambda / k_water_two_pi, 0.25 * dc);
    const float cyc = frac(n * frac(tau / k_channel_period_s) + water_phase(seed, 20u + i));
    slope += along * (w * keep * amp * k_water_two_pi * k * cos(k_water_two_pi * cyc));
  }
  return slope * window;
}

// **The top tier's white** (W139; docs/experiments/white-water.md, "Streams first";
// `ResolveParams::water_white_tier` 1, `renderer.water.white_tier`). White where the air goes in and
// gone where it comes out, lit as a layer of bubbly water and not as paint. The low tier (0) is the
// Froude rule and W130's broken rule below, as they were.
//
// - **Steps**: on a bed past the step-pool onset the white stands in bands across the flow. The
//   description carries no steps yet (the step-pool form is roadmap W132), so a band's place is the
//   travel time: about one every `k_white_step_s` of the surface's travel, each band's place in its
//   cell, strength and drop drawn from its number, so the spacing runs from a fifth of the mean to
//   nearly twice it and some steps barely break. Each is a source that clears as its bubbles rise (a
//   plume as deep as the step is high, at `k_white_rise_mps`: e^(-t u_r / d)), summed over the
//   three bands whose white can reach the pixel, so no band ends at a line. A band is a function of
//   the phase alone, so it stands still in the channel's frame as a step's white does, and a whole
//   number of bands a period keeps the phase's wrap seamless.
// - **Its front is the bubbles'**, not a cut: the place a band's water strikes is moved along the
//   flow by noise at the step's scale (the lip is not straight), the boils' and the bubbles', and
//   the white rises over `k_white_onset_m` of travel. **Along the lip** a band is strong in some
//   places and glassy in others, read at the place the pixel's water crossed it (the point
//   upstream by its travel since), so a strong part of a lip trails its own tongue of white down
//   the flow. A slow variation over the reach (metres) breaks the period's repeat.
// - **Stones**: in fast water shallower than a stone is tall, a wake behind each stone the bed
//   would have (sparse blobs of stationary noise on the clasts' scale), summed over taps upstream
//   along the flow with the same clearing (need 147). Not the bed's own clasts: they are placed
//   with the plan, which the water's generator does not read (the white field, white-water.md).
// - **The texture**: a mass (two octaves carried through the standing field by the flow map) whose
//   threshold falls as the air rises, so a dense source is a lumpy mass with holes, and threads
//   (the ridges of a pattern drawn out along the flow, longer the older the white) that are what is
//   left as it thins: lace and single streaks before it clears.
// - **Its relief**: the mass stands up to `k_white_relief_m` proud where it is thick, given to the
//   white's own normal (its lumps lit and shaded) and to the surface's glint; its hollows are
//   shaded.
// - **The light**: the layer's optical thickness tau = sigma A h (sigma = 3 alpha / 2 r for a
//   quarter of air, Valle and Pasternack's mean in natural jumps, in millimetre bubbles; h the water
//   under the pixel, at most the plume's, thinner where the white is thin), and its reflectance the
//   two-stream slab's tau (1 - g) / (2 + tau (1 - g)) with bubbles' g = 0.85, which the white's 0.8
//   albedo scales; what it does not reflect is the water under it, so thin white is a veil.
static const float k_white_step_s = 2.0;     // a band every 2 s of travel on the mean: 4 a period
static const uint k_white_step_bands = 4u;   // k_channel_period_s / k_white_step_s
// A millimetre bubble's rise: inside the 0.2 to 0.3 m/s of two papers read (Chanson, Aoki and
// Maruyama 2002; Chanson, Aoki and Hoque 2004). Clift, Grace and Weber's book was not opened.
static const float k_white_rise_mps = 0.25;
static const float k_white_plume_min_m = 0.03;
static const float k_white_plume_max_m = 0.40;
static const float k_white_sigma = 375.0;  // 3 x 0.25 / (2 x 1 mm), per metre
static const float k_white_g = 0.85;
static const float k_white_stone_m = 0.35;
static const uint k_white_stone_taps = 6u;
static const float k_white_onset_m = 0.05;   // the front's rise: a few bubble clusters
static const float k_white_relief_m = 0.03;  // the thickest white's height over the water

struct WaterWhiteTop {
  float cover;   // the share of the pixel the white hides (its reflectance as a slab)
  float shade;   // its brightness, about 1
  float2 slope;  // its relief's slope (d height / d x, d height / d z), body-local
};

// The top tier's white at a reach's pixel. `p` body-local (x z), `ph` the flow map's copies,
// `along` the flow (x z, unit), `tau` the phase, `slope` the solved fall along the flow, `speed` the
// surface's at the pixel, `section_speed` and `section_froude` the section's, `depth` the water
// under the pixel, `dc` the hydraulic depth, `thalweg` the vertical's share of the section's flow
// (at most 1).
WaterWhiteTop water_channel_white_top(float2 p, WaterChannelPhases ph, float2 along, float tau,
                                      float slope, float speed, float section_speed,
                                      float section_froude, float depth, float dc, float thalweg,
                                      float footprint, uint seed) {
  WaterWhiteTop o;
  o.cover = 0.0;
  o.shade = 1.0;
  o.slope = float2(0.0, 0.0);
  const float water_for_white =
      smoothstep(k_channel_white_depth_from, k_channel_white_depth_full, dc);
  if (!(water_for_white > 0.0) || !(depth > 0.0)) return o;
  const float h = min(depth, k_white_plume_max_m);
  const float v = max(section_speed, 0.1);
  float air = 0.0;
  float age = 1.0;  // the strongest source's time since, over its clearing
  // Steps: bands standing in the channel's frame.
  const float steep = water_channel_broken_share(slope, section_speed, depth) /
                      k_channel_steep_white *
                      smoothstep(k_channel_broken_froude_lo, k_channel_broken_froude_hi,
                                 section_froude);
  if (steep > 0.0) {
    // The lip's line, metres along the flow: the step's own bend, the boils', the bubbles'.
    const float fine = footprint > 0.0 ? clamp(0.07 / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
    const float front_m = (0.30 * water_channel_noise(p / 2.5, seed + 211u).x +
                           0.06 * water_channel_noise(p / 0.3, seed + 223u).x +
                           0.02 * fine * water_channel_noise(p / 0.07, seed + 227u).x) /
                          k_channel_noise_rms;
    const float x = float(k_white_step_bands) * frac(tau / k_channel_period_s) -
                    front_m / (v * k_white_step_s);
    const float cell = floor(x);
    // The reach's own slow variation, metres: no two periods of the phase alike.
    const float reach_var =
        0.75 + 0.25 * clamp(water_channel_noise(p / 7.0, seed + 229u).x / k_channel_noise_rms,
                            -1.0, 1.0);
    for (uint j = 0; j < 3; ++j) {
      const int b = int(cell) - int(j);
      const int bw = ((b % int(k_white_step_bands)) + int(k_white_step_bands)) %
                     int(k_white_step_bands);
      const uint hb = water_hash2(int2(bw, int(seed & 0xffffu) + 7919));
      const float place = 0.8 * float(hb & 0xffu) / 255.0;
      const float since = (x - (float(b) + place)) * k_white_step_s;
      if (!(since > 0.0)) continue;
      const float strength = 0.35 + 0.65 * sqrt(float((hb >> 8) & 0xffu) / 255.0);
      const float drop = 0.5 + float((hb >> 16) & 0xffu) / 255.0;
      // The step under this band is the reach's fall over the bands' spacing, its plume as deep as
      // the step is high (a jet plunges about its drop): on the torrent's 35 % at 0.5 m/s, 35 cm,
      // clear in 1.4 s, 0.7 m behind the step.
      const float plume = clamp(max(h, drop * slope * v * k_white_step_s), k_white_plume_min_m,
                                k_white_plume_max_m);
      const float clear_s = plume / k_white_rise_mps;
      if (since > 4.0 * clear_s) continue;
      // Where this water crossed the lip, and how hard the lip broke it there.
      const float2 at_lip = p - along * (since * v);
      const float lip = smoothstep(
          -1.2, 0.3,
          water_channel_noise(at_lip / 0.45, seed + 241u + 13u * uint(bw)).x / k_channel_noise_rms);
      const float onset = smoothstep(0.0, k_white_onset_m / v, since);
      // At the strike the white is whole wherever the lip breaks it hard (the reels' opaque band).
      const float a = min(1.6 * steep * strength * lip, 1.0) * onset * exp(-since / clear_s);
      if (a > air) age = since / clear_s;
      air = 1.0 - (1.0 - air) * (1.0 - a);
    }
    air *= reach_var;
  }
  // Stones: wakes where the water is fast enough to plunge round a stone and shallower than it.
  const float fast =
      smoothstep(0.8 * k_channel_aeration_speed, 1.2 * k_channel_aeration_speed, speed);
  const float shallow = 1.0 - smoothstep(0.5 * k_white_stone_m, 1.5 * k_white_stone_m, depth);
  if (fast * shallow > 0.0) {
    const float clear_s =
        clamp(h, k_white_plume_min_m, k_white_plume_max_m) / k_white_rise_mps;
    const float reach = max(speed, 0.1) * clear_s;  // metres a wake stays white
    const float step = reach / float(k_white_stone_taps);
    float wake = 0.0;
    for (uint j = 0; j < k_white_stone_taps; ++j) {
      const float back = float(j) * step;
      const float stone = smoothstep(
          0.45, 0.8,
          water_channel_noise((p - along * back) / k_white_stone_m, seed + 307u).x /
              (2.0 * k_channel_noise_rms));
      wake = max(wake, stone * exp(-back / reach));
    }
    const float a = fast * shallow * wake;
    if (a > air) age = 0.5;
    air = 1.0 - (1.0 - air) * (1.0 - a);
  }
  air *= water_for_white * min(1.5 * thalweg, 1.0);
  if (!(air > 1e-3)) return o;
  // The mass, carried through the standing field, with its gradient for the relief.
  const float keep = footprint > 0.0 ? clamp(0.25 / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
  const float keep_fine = footprint > 0.0 ? clamp(0.08 / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
  float3 m = float3(0.0);
  for (uint k = 0; k < 2; ++k) {
    const float2 xk = p - ph.offset[k];
    const float3 big = water_channel_noise(xk / 0.25, seed + 401u);
    const float3 small = water_channel_noise(xk / 0.08, seed + 433u);
    m += ph.weight[k] * (0.65 * float3(big.x, big.yz / 0.25) +
                         0.35 * keep_fine * float3(small.x, small.yz / 0.08));
  }
  m *= ph.norm / k_channel_noise_rms;  // value about [-2, 2], gradient per metre
  const float threshold = lerp(1.6, -1.4, air);
  const float mass = smoothstep(threshold - 0.5, threshold + 0.5, m.x);
  // The threads: the zero lines of a pattern smeared along the flow (two taps, the older the
  // farther apart), kept where they run along it, so the white thins to streaks and dashes drawn
  // out by the current and not to loops.
  const float stretch = 1.0 + 2.5 * clamp(age, 0.0, 1.0);
  float3 r = float3(0.0);
  for (uint k = 0; k < 2; ++k) {
    const float2 xk = (p - ph.offset[k]) / 0.12;
    r += ph.weight[k] * (water_channel_noise(xk, seed + 457u) +
                         water_channel_noise(xk + along * stretch, seed + 457u));
  }
  r *= ph.norm / (2.0 * k_channel_noise_rms);
  const float gr = length(r.yz);
  const float runs = gr > 1e-4 ? 1.0 - abs(dot(r.yz / gr, along)) : 0.0;
  const float width = 0.1 + 0.3 * air;
  const float lace = smoothstep(1.0 - width, 1.0 - 0.4 * width, 1.0 - abs(r.x)) *
                     smoothstep(0.5, 0.85, runs) * smoothstep(0.02, 0.3, air);
  const float pattern = max(mass, lace);
  // Far away the pattern averages to the air.
  const float cover = lerp(air, pattern * min(2.0 * air + 0.3, 1.0), keep);
  // The layer as a slab of bubbly water, thinner where the white is thin.
  const float t =
      k_white_sigma * cover * max(h, 0.01) * (0.3 + 0.7 * air) * (1.0 - k_white_g);
  o.cover = t / (2.0 + t);
  // Its relief: the mass's own height where it is thick, its hollows shaded.
  o.slope = (k_white_relief_m * 0.5 * keep * mass) * m.yz;
  o.shade = (0.78 + 0.22 * smoothstep(-1.5, 1.5, m.x)) * (0.92 + 0.08 * lace);
  return o;
}

// **The surface over the clasts** (W172; water.md, "The surface over the clasts";
// water::channel_clast_response and channel_clast_amplitude_m mirror it in double). A current over a
// bed of clasts stands still waves over them: in linear potential flow a bed of height
// zeta e^(ikx) under depth h and surface speed U lifts the surface by
//   eta / zeta = 1 / (cosh kh - (G / (k U^2)) sinh kh),   G = g + (sigma / rho) k^2,
// which is F^2 / (F^2 - 1) in the long-wave limit, nothing in still water and nothing under deep
// water (cosh kh), and whose pole is the stationary gravity-capillary wave of the current
// (Kennedy 1963's antidunes; the minimum phase speed 0.23 m/s below which no such wave stands). So
// a riffle's few centimetres over gravel carry relief and a pool's metre does not. Off (no
// `k_material_water_relief`) the channel's surface is the one it was.
static const uint k_material_water_relief = 1024u;  // gfx::k_material_water_relief (1 << 10)
// sigma / rho of water at 20 C, m^3 / s^2: 0.0728 N/m over 998.2 kg/m^3
// (water::k_water_surface_tension, k_water_density).
static const float k_channel_tension = 7.2931276e-5;
// The relief never steeper than the standing waves' ka (k_channel_wave_steepness, a quarter of the
// Stokes limit: the pole is a resonance the linear theory has no bound for) and never more than a
// quarter of the depth (the theory asks zeta << h; the standing waves' own bound).
static const float k_channel_relief_depth_share = 0.25;

// |eta / zeta| for wavenumber `k` (rad/m) under `depth` metres at surface speed `speed` (m/s).
float water_channel_clast_response(float k, float depth, float speed) {
  const float kh = min(k * max(depth, k_channel_depth_min), 20.0);
  const float g_eff = k_water_g + k_channel_tension * k * k;
  const float u2k = max(speed * speed * k, 1e-6);
  const float e = exp(kh);
  const float ch = 0.5 * (e + 1.0 / e);
  const float sh = 0.5 * (e - 1.0 / e);
  const float den = ch - (g_eff / u2k) * sh;
  return 1.0 / max(abs(den), 1e-6);
}

// **The wave that stands** (rad/m): the gravity root of U^2 k = (g + T k^2) tanh(k h), T the
// tension over the density — the wave whose phase speed against a current `speed` (the
// vertical's mean, m/s) over `depth` is the current's, so it stands still over the bed. 0 where
// none stands along the flow: under the minimum phase speed (U^4 < 4 g T, about 0.23 m/s: a slow
// pool) and at or past a Froude number of 1 (tanh(kh) / kh < 1 leaves no root; the waves there
// stand oblique, at the Mach angle, and are not drawn here). The second root, U^2 / T less this
// one, is the capillary ripple a millimetre long ahead of a stone, under every pixel, and is not
// drawn. Newton's method, four steps from the deep-water root 2 g / (U^2 + sqrt(U^4 - 4 g T)),
// which lies above the root: within 0.1 % up to a Froude number of 0.96, where the standing
// waves' window (`water_channel_standing_window`) has taken over. water::channel_stationary_k.
float water_channel_stationary_k(float speed, float depth) {
  const float h = max(depth, k_channel_depth_min);
  const float u2 = speed * speed;
  const float disc = u2 * u2 - 4.0 * k_water_g * k_channel_tension;
  if (!(disc > 0.0) || !(u2 < k_water_g * h)) return 0.0;
  float k = 2.0 * k_water_g / (u2 + sqrt(disc));
  for (uint i = 0; i < 4; ++i) {
    const float t = tanh(k * h);
    const float g_eff = k_water_g + k_channel_tension * k * k;
    const float f = u2 * k - g_eff * t;
    const float df = u2 - 2.0 * k_channel_tension * k * t - g_eff * h * (1.0 - t * t);
    k -= f / df;
  }
  return k;
}

// **The bed's relief in the octave about `k`** (metres, rms): a bed of rms `sigma` whose heights
// decorrelate exponentially over the grain `grain` (a choice: a gravel bed's structure function
// saturates near the grain's scale) has the one-sided spectrum (2 / pi) sigma^2 l / (1 + k^2 l^2),
// whose share between k / sqrt 2 and k sqrt 2 is (2 / pi)(atan(sqrt2 k l) - atan(k l / sqrt2)):
// 0.21 of the variance where k l is near 1. water::channel_clast_band_m.
float water_channel_clast_band(float k, float sigma, float grain) {
  const float x = k * grain;
  return sigma * sqrt(max(0.63661977 * (atan(1.4142136 * x) - atan(0.70710678 * x)), 0.0));
}

// **The amplitude, metres, of the wave that stands at `k`** over that band. At `k` the response
// is its pole (the wave stands, and linear theory grows it without bound), so the gain is the
// response at the octave's two edges, averaged — a choice, standing in for the damping and the
// breaking that hold a real one — and the resonance is held by the two bounds: never steeper than
// ka 0.12 and never more than a quarter of the depth. water::channel_clast_amplitude_m.
float water_channel_clast_amplitude(float k, float sigma, float grain, float depth, float speed) {
  const float gain = 0.5 * (water_channel_clast_response(0.70710678 * k, depth, speed) +
                            water_channel_clast_response(1.4142136 * k, depth, speed));
  const float a = gain * water_channel_clast_band(k, sigma, grain);
  return min(min(a, k_channel_wave_steepness / k), k_channel_relief_depth_share * max(depth, 0.0));
}

// The kinematic viscosity of water at 20 C, m^2 / s (1.0e-6; water::k_channel_viscosity).
static const float k_channel_viscosity = 1.0e-6;
// **Where the waves fade in above the cut** (W172), [0, 1] by the mean speed `speed` alone. At
// the minimum phase speed the gravity root meets the capillary one, k_g k_c = g / T, and their
// separation r = sqrt(1 - (c_min / U)^4) = (k_c - k_g) / (k_c + k_g) is 0. Two things follow, both
// of the waves and not of a chosen speed. (1) The drawn octave about k_g reaches k_g sqrt 2, and
// while the capillary root lies within it (k_c / k_g < sqrt 2, r < 0.172) the octave's edge
// response is the other pole's and the height means nothing; the wave is faded in from there to
// where k_c is two octaves clear (k_c / k_g = 4, r = 0.6): smoothstep(0.172, 0.6, r), 0.233 to
// 0.259 m/s. (2) A train standing behind a stone carries its energy away from it at the group
// speed less the current, U r / 2 in deep water (c_g / c = (g + 3 T k^2) / (2 (g + T k^2)) at
// U = c), and viscosity takes 2 nu k^2 of its amplitude a second, so over one wavelength it keeps
// exp(-8 pi nu k / (U r)): 0 at the cut, where the energy never leaves the stone, 0.82 where (1)
// begins, 0.9995 in a riffle. The deep-water root stands for k here, so the fade is a function of
// the speed alone. water::channel_clast_fade.
float water_channel_clast_fade(float speed) {
  const float u2 = speed * speed;
  const float disc = u2 * u2 - 4.0 * k_water_g * k_channel_tension;
  if (!(disc > 0.0)) return 0.0;
  const float root = sqrt(disc);
  const float r = root / u2;
  const float k = 2.0 * k_water_g / (u2 + root);
  return smoothstep(0.17157288, 0.6, r) *
         exp(-8.0 * 3.14159265 * k_channel_viscosity * k / (speed * r));
}

// The height drawn: the amplitude, faded in above the cut. water::channel_clast_height_m.
float water_channel_clast_height(float k, float sigma, float grain, float depth, float speed) {
  return water_channel_clast_amplitude(k, sigma, grain, depth, speed) *
         water_channel_clast_fade(speed);
}

// **The wave that stands, held to a flume's table** (W387, `renderer.water.channel_flume`, off;
// docs/experiments/stream-stationary-wave.md has the thirteen runs, the sources and what is the
// engine's own; water::channel_wave_speed, channel_flume_share, channel_flume_height_m and
// channel_flume_lobe mirror the four functions in double). Read by `water_channel_clast_relief` and
// by the lobe's fold after it, and by nothing while it is false.
[vk::constant_id(387)] const bool k_water_channel_flume = false;  // gfx::k_spec_water_channel_flume
// The measured waves stand at 0.95 of the speed the surface runs at.
static const float k_channel_flume_current = 0.95;
// The surface's Froude number the table ends at, over the surface's factor: a mean's.
static const float k_channel_flume_froude_end = 0.68 / k_channel_surface_factor;
// The surface's Froude numbers between which the waves appear: none at 0.30, whole at 0.41.
static const float k_channel_flume_froude_from = 0.30;
static const float k_channel_flume_froude_full = 0.41;
// The surface's whole rms slope, and the share of its variance drawn standing: what lies within 30
// degrees of straight up the flow, an angle that is the engine's choice (the page).
static const float k_channel_flume_slope = 0.048;
static const float k_channel_flume_standing = 0.47;

// The uniform current whose stationary wave is the one drawn, from the vertical's mean `mean`: 0.95
// of the surface's speed up to the end of the table, easing to the mean itself by the Froude number
// the standing waves' window opens at. So a wave short against the depth takes its length from the
// water it runs in, a long one from the whole column's, and the pole stays at a mean Froude number
// of 1 (W172). It rises with the mean everywhere.
float water_channel_wave_speed(float mean, float depth) {
  const float froude = mean / sqrt(k_water_g * max(depth, k_channel_depth_min));
  const float t = saturate((froude - k_channel_flume_froude_end) /
                           (k_channel_wave_froude_lo - k_channel_flume_froude_end));
  return mean * lerp(k_channel_flume_current * k_channel_surface_factor, 1.0, t);
}

// How much of the flume's slope stands at this vertical, [0, 1]: nothing where no wave stands (the
// fade over the cut, at the wave's own current), rising between the two Froude numbers.
float water_channel_flume_share(float mean, float depth) {
  const float froude = k_channel_surface_factor * mean /
                       sqrt(k_water_g * max(depth, k_channel_depth_min));
  return saturate((froude - k_channel_flume_froude_from) /
                  (k_channel_flume_froude_full - k_channel_flume_froude_from)) *
         water_channel_clast_fade(water_channel_wave_speed(mean, depth));
}

// The height drawn at `k`, metres: the bed's own wave, and never less than the flume's standing
// part, whose cause is not known. The larger and not the sum, since the flume's surface was
// measured over a bed of its own.
float water_channel_flume_height(float k, float sigma, float grain, float depth, float mean) {
  const float bed =
      water_channel_clast_height(k, sigma, grain, depth, water_channel_wave_speed(mean, depth));
  const float peak = k_channel_flume_slope * sqrt(2.0 * k_channel_flume_standing) *
                     water_channel_flume_share(mean, depth);
  return max(bed, min(peak / k, k_channel_relief_depth_share * max(depth, 0.0)));
}

// The slope variance the lobe takes beside that wave: what the flume's surface has and the wave
// drawn, (a k)^2 / 2, does not. The moving part, which is not drawn moving; none where the bed's
// own wave is the steeper.
float water_channel_flume_lobe(float k, float height, float depth, float mean) {
  const float rms = k_channel_flume_slope * water_channel_flume_share(mean, depth);
  const float peak = height * k;
  return max(rms * rms - 0.5 * peak * peak, 0.0);
}

// One lattice of the crests' envelope: the gradient noise at cells 2^level metres, its seed and
// offset functions of the level, so the coarse lattice of one octave is the fine lattice of the
// next and the envelope is continuous where three wavelengths cross a power of two.
float water_channel_clast_lattice(float2 p, float level, uint seed) {
  const uint l = uint(int(level) + 64);
  const float2 offset = float2(53.17, 29.41) * float(l % 7u + 1u);
  return water_channel_noise(p * exp2(-level) + offset, seed + 347u + 97u * l).x;
}

// The relief's slope (d height / d x, d height / d z): the wave that stands, **its crests across
// the flow and its phase carried along the channel**. Its length follows the depth and the speed
// at the pixel, so it is never read as k times a position (a length that changes along the stream
// would swim and tear): it is drawn, as the standing waves are, from the phase `tau` (seconds of
// travel at the section's speed `section_speed`, wrapped at the period), at the two whole numbers
// of cycles a period either side of the stationary k, cross-faded, each a function of the phase
// alone. **The count comes from the section's speed and the pixel's root, never from the phase's
// gradient**, which is one value a triangle (W139): a count from it would jump at every edge, and
// a corner across a bend's wedge gives a gradient near 0. The gradient (`gradient`, s/m) gives the
// flow's direction alone, and where its size is not the section's (|gl v - 1| past 0.25: such a
// corner) the term fades out by 0.5. The crests run about three wavelengths (an envelope of the
// gradient noise standing in the body's frame, at the two lattices either side of three
// wavelengths, cross-faded, each lattice's seed its level's: the two evaluations a pixel), so they
// lie in a band of directions within atan(1/3) of square to the flow. Each part's mean square is
// the wave's, (a k)^2 / 2: the layers are weighted for an incoherent sum and the envelope divided
// by its own rms. A layer finer than twice the footprint fades by `keep` and 1 - keep^2 of its
// mean square is added to `lost`, which the roughness takes, so far water carries the near
// relief's slope variance. With W387's switch on, `lost` also takes the flume's variance the drawn
// wave does not have (`water_channel_flume_lobe`), at every distance. `weight` scales it all.
float2 water_channel_clast_relief(float2 p, float3 gradient, float tau, float bed_sigma,
                                  float bed_grain, float depth, float speed, float section_speed,
                                  float weight, float footprint, uint seed, inout float lost) {
  float current = speed;  // W387: the flume's current in place of the mean, behind its switch
  if (k_water_channel_flume) current = water_channel_wave_speed(speed, depth);
  const float k0 = water_channel_stationary_k(current, depth);
  const float gl = length(gradient.xz);
  if (!(k0 > 0.0) || !(gl > 1e-6) || !(section_speed > 1e-3) || !(weight > 0.0))
    return float2(0.0, 0.0);
  const float agree = 1.0 - smoothstep(0.25, 0.5, abs(gl * section_speed - 1.0));
  float height = 0.0;
  if (k_water_channel_flume)
    height = water_channel_flume_height(k0, bed_sigma, bed_grain, depth, speed);
  else
    height = water_channel_clast_height(k0, bed_sigma, bed_grain, depth, speed);
  const float a = height * agree;
  if (!(a > 0.0)) return float2(0.0, 0.0);
  if (k_water_channel_flume)
    lost += water_channel_flume_lobe(k0, height, depth, speed) * (agree * agree * weight * weight);
  const float2 along = gradient.xz / gl;
  // The envelope: z of rms sqrt((1 - w)^2 + w^2) in the noise's own rms, e = 0.5 + 0.3 z.
  const float j = log2(3.0 * k_water_two_pi / k0);
  const float jl = floor(j);
  const float wj = j - jl;
  const float z = ((1.0 - wj) * water_channel_clast_lattice(p, jl, seed) +
                   wj * water_channel_clast_lattice(p, jl + 1.0, seed)) /
                  k_channel_noise_rms;
  const float spread = (1.0 - wj) * (1.0 - wj) + wj * wj;
  const float e = clamp(0.5 + 0.3 * z, 0.0, 1.0) * rsqrt(0.25 + 0.09 * spread);
  // The cycles a period the stationary k asks for (k v / 2 pi cycles a second of travel), and the
  // two whole numbers either side.
  const float wanted = k0 * k_channel_period_s * section_speed / k_water_two_pi;
  const float lo = floor(wanted);
  const float share = wanted - lo;
  const float incoherent = rsqrt((1.0 - share) * (1.0 - share) + share * share);
  float2 slope = float2(0.0, 0.0);
  for (uint i = 0; i < 2; ++i) {
    const float n = lo + float(i);
    const float w = i == 0 ? 1.0 - share : share;
    if (!(n >= 1.0) || !(w > 0.0)) continue;
    const float kn = k_water_two_pi * n / (k_channel_period_s * section_speed);  // rad/m
    const float keep = footprint > 0.0
        ? clamp(k_water_two_pi / (kn * 2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
    const float peak = a * kn * w * incoherent * weight;  // the layer's peak slope
    const float cyc = frac(n * frac(tau / k_channel_period_s) + water_phase(seed, 24u + i));
    slope += along * (peak * keep * e * cos(k_water_two_pi * cyc));
    lost += 0.5 * peak * peak * (1.0 - keep * keep);
  }
  return slope;
}

struct WaterChannelSurface {
  float3 normal;
  float roughness;
  float foam;        // the white share, [0, 1]
  float foam_shade;  // the foam's brightness, about 1
  float froude;      // at the pixel: its vertical's mean speed over the section's sqrt(g D)
  float speed;       // at the pixel, m/s: the surface's
  // The white's own relief (W139, the top tier): its slope, d height / d x and / d z; zero below.
  float2 foam_slope;
};

// The channel's surface at the body-local point `p` (metres from its instance), its phase `tau`,
// the clock `time`, the pixel's `footprint` (metres), the `depth` under it (the depth map's; the
// hydraulic depth where there is no map), the section's `hydraulic` depth (UV.y), the surface's
// plane `geometric` (unit, facing out of the water: its vertices' normals interpolated, a reach's
// as a nappe's since W161) and its flow `f`. `nappe` > 0: the
// triangle is a fall's, and that is the sheet's thickness, metres. Off a nappe (W139):
// `section_froude` the section's Froude number and `solved_slope` the solved level's fall along
// the flow, both interpolated from the vertices, so the white's every input is one smooth field
// and no triangle's edge shows in it; the section's speed is Fr sqrt(g D), and the phase's gradient
// gives the flow its direction alone. `tier`: the white's (`ResolveParams::water_white_tier`), 0 the
// low tier's two rules, 1 the top tier's `water_channel_white_top`. `bed_sigma` and `bed_grain`:
// the bed's clasts a scene names (W172, `water_channel_clast_relief`), 0 for none, which draws
// what was drawn before them.
WaterChannelSurface water_channel_surface(WaterChannelFlow f, float3 p, float3 geometric,
                                          float tau, float time, float footprint, float depth,
                                          float hydraulic, float nappe, float roughness,
                                          float section_froude, float solved_slope,
                                          float bed_sigma, float bed_grain, uint tier,
                                          uint seed) {
  WaterChannelSurface c;
  c.foam_slope = float2(0.0, 0.0);
  // The sheet's own fall along the flow: a nappe's is its face's; a reach's is the solve's, which
  // its vertices' normals carry (until W139 the triangle's plane, one slope a triangle).
  const float surface_slope =
      nappe > 0.0 ? length(geometric.xz) / max(geometric.y, 0.05) : solved_slope;
  const float steep = smoothstep(k_channel_steep_from, k_channel_steep_full, surface_slope);
  // A body's calm quarter metre stills a shallow channel's ripples and foam; on a steep bed the
  // surface is broken by the clasts and steps, not by the depth over them, so it does not.
  const float calm = max(clamp(depth / k_water_calm_depth, 0.0, 1.0), steep);
  if (nappe > 0.0) {
    // A fall: a glassy sheet from the lip (the brink's roll, bright by Fresnel on its steepening
    // face) turning white where it breaks up, streaked across the face and carried down it. Across
    // is the face's own horizontal, from its plane alone: the phase's gradient differs a little
    // from triangle to triangle, and times a body-local point tens of metres out that would shift
    // the streaks at every edge. The phase runs at the nappe's horizontal speed, so the speed in
    // the face's plane is the projectile's own, and the height it has fallen is its vertical
    // part's, v^2 (1 - n_y^2) / 2g; its unit discharge is its speed times its thickness.
    float3 across = cross(float3(0.0, 1.0, 0.0), geometric);
    const float la = length(across);
    across = la > 1e-6 ? across / la : normalize(cross(float3(0.0, 1.0, 0.0), f.direction + float3(1e-6, 0.0, 0.0)));
    const float u = dot(p, across);
    // **The strands** (S108; in place of S96's three sines across the face, which drew ruled
    // stripes): gradient noise in cells `k_channel_strand_m` across the face and a
    // `k_channel_strand_cells`-th of the phase's period down it, in two octaves, carried down by
    // the phase — a whole number of cells a period, the noise wrapped at it, so the phase's wrap
    // is seamless — which at a fall's speed are cells several times longer than wide.
    const float carried =
        frac(frac(tau / k_channel_period_s) - frac(time / k_channel_period_s) + 1.0);
    const float cells = float(k_channel_strand_cells);
    const float keep = clamp(k_channel_strand_m / (2.0 * max(footprint, 1e-4)) - 1.0, 0.0, 1.0);
    float strands = 0.0;
    if (keep > 0.0) {
      strands = 0.7 * water_channel_noise_wrapped(float2(u / k_channel_strand_m, carried * cells),
                                                  k_channel_strand_cells, seed + 31u) +
                0.3 * water_channel_noise_wrapped(
                          float2(2.0 * u / k_channel_strand_m, 2.0 * carried * cells),
                          2 * k_channel_strand_cells, seed + 67u);
      strands *= keep;
    }
    c.speed = f.speed;
    c.froude = f.speed / sqrt(k_water_g * max(nappe, k_channel_depth_min));
    c.normal = normalize(geometric + across * (0.10 * strands));
    c.roughness = 0.12;
    const float fallen =
        f.speed * f.speed * (1.0 - geometric.y * geometric.y) / (2.0 * k_water_g);
    const float breakup =
        k_channel_breakup_scale * pow(max(f.speed * nappe, 1e-6), k_channel_breakup_power);
    // **White by how far the sheet has broken up and by how much water there is** (S108): a film
    // of a millimetre or two has no white in it however far it has fallen, a sheet of a
    // centimetre all of it, so a thin veil over a step is the rock seen through water with white
    // strands in it, and the sheet's sides — where the mesh thins it to nothing — have no white
    // and no straight edge. Where it is partly white it is white **in strands**: the pattern's
    // threshold falls as the share rises, from a few strands to all but a few dark gaps; far
    // away the strands average to their share.
    const float share = smoothstep(k_channel_breakup_from * breakup, breakup, fallen) *
                        smoothstep(k_channel_veil_from_m, k_channel_veil_full_m, nappe);
    const float threshold = lerp(0.9, -0.9, share);
    c.foam = share > 0.0
                 ? lerp(share, smoothstep(threshold - 0.35, threshold + 0.35, strands), keep)
                 : 0.0;
    c.foam_shade = 0.85 + 0.15 * clamp(strands, -1.0, 1.0);
    return c;
  }
  // The flow along the surface, x z, and across it.
  const float gl = length(f.direction.xz);
  const float2 along = gl > 1e-6 ? f.direction.xz / gl : float2(1.0, 0.0);
  // The solve, read: the section's hydraulic depth and with it the section's Froude number; the
  // pixel's vertical carries kappa (d / D)^(2/3) of the section's mean speed, and its surface runs
  // at 7/6 of that.
  const float dc = max(hydraulic, k_channel_depth_min);
  const float dl = max(depth, k_channel_depth_min);
  const float profile = depth > 0.0
      ? min(k_channel_conveyance * pow(dl / dc, 2.0 / 3.0), k_channel_profile_max) : 0.0;
  // The section's speed from its Froude number and hydraulic depth (W139), not the triangle's phase.
  const float section_speed = section_froude * sqrt(k_water_g * dc);
  const float mean = section_speed * profile;
  c.speed = mean * k_channel_surface_factor;
  c.froude = section_froude * profile;
  // Neither rule whitens a film (W139, need 140).
  const float water_for_white =
      smoothstep(k_channel_white_depth_from, k_channel_white_depth_full, dc);
  // Brocchini and Peregrine's surface: height q^2 / 2g with q the shear velocity at the pixel,
  // u* = v n sqrt(g) / d^(1/6) (Manning's), the largest eddies 1.5 depths across.
  const float ustar = mean * k_channel_manning_n * sqrt(k_water_g) / pow(dl, 1.0 / 6.0);
  const float height = ustar * ustar / (2.0 * k_water_g) * calm;
  const float lambda0 = clamp(1.5 * dl, 0.2, 4.0);
  // The pattern (the advected detail and the broken water's threads, which ride the same two
  // copies) travels at the jets' speed where the sheet tumbles (W137), at the surface's elsewhere.
  const WaterChannelPhases ph =
      water_channel_phases(along * water_channel_travel_speed(c.speed, surface_slope), time, seed);
  const WaterChannelDetail detail =
      water_channel_detail(p.xz, ph, lambda0, height, footprint, seed);
  float2 slope = detail.slope;
  float lost = detail.lost;
  // The long trains, carried by the phase.
  for (uint i = 0; i < 2; ++i) {
    const float3 space = float3(k_channel_train_space[i].x, 0.0, k_channel_train_space[i].y);
    float3 k = f.gradient * (k_channel_train_cycles[i] / k_channel_period_s) + space;
    k -= geometric * dot(k, geometric);
    const float kl = length(k);
    if (!(kl > 1e-6)) continue;
    const float lambda = 1.0 / kl;
    const float keep =
        footprint > 0.0 ? clamp(lambda / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
    const float amp = 0.5 * height;
    const float cyc = water_channel_cycle(k_channel_train_cycles[i], tau, time,
                                          dot(k_channel_train_space[i], p.xz) +
                                              water_phase(seed, 16u + i));
    slope += (k.xz / kl) * (amp * k_water_two_pi * kl * keep * cos(k_water_two_pi * cyc));
    const float gone = amp * k_water_two_pi * kl * (1.0 - keep) * 0.70710678;
    lost += gone * gone;
  }
  // The standing waves of a near-critical reach, strongest in the thalweg.
  slope += water_channel_standing(f.gradient, section_speed, tau, section_froude, dc, footprint, seed) *
           (calm * min(profile, 1.0));
  // The waves standing over the bed's clasts, where a scene names them (W172): at the pixel's own
  // depth and its vertical's mean speed (the theory's current is uniform; the mean is what a long
  // wave feels and puts the pole at the vertical's Froude number of 1), so a riffle is broken and
  // a pool and still water are not; giving way to the standing waves where their window is open.
  const float detail_lost = lost;
  if (bed_sigma > 0.0 && bed_grain > 0.0)
    slope += water_channel_clast_relief(p.xz, f.gradient, tau, bed_sigma, bed_grain, dl, mean,
                                        section_speed,
                                        1.0 - water_channel_standing_window(section_froude),
                                        footprint, seed, lost);
  // W387, behind its switch: the relief's part of `lost` is the lobe's as a variance
  // (`water_roughness`, alpha'^2 = alpha^2 + sigma^2), so the wave drawn, the wave faded and the
  // moving part share the flume's one. The detail's part keeps the rule below, which adds an rms
  // slope to a roughness whose square is the lobe's.
  float relief_lost = 0.0;
  if (k_water_channel_flume) {
    relief_lost = max(lost - detail_lost, 0.0);
    lost = detail_lost;
  }
  c.normal = normalize(geometric - float3(slope.x, 0.0, slope.y));
  // The faded detail as roughness (its slope's rms), and the rapids' roughness.
  c.roughness = min(roughness + sqrt(lost) + 0.25 * calm * clamp(c.froude / 2.0, 0.0, 1.0), 1.0);
  if (k_water_channel_flume && relief_lost > 0.0)
    c.roughness = water_roughness(c.roughness, relief_lost);
  // **The top tier** (W139): white where the air goes in, a layer lit as bubbly water, in place of
  // both rules below (which are the low tier's).
  if (tier != 0u) {
    const WaterWhiteTop top = water_channel_white_top(
        p.xz, ph, along, tau, surface_slope, c.speed, section_speed, section_froude, depth, dc,
        min(profile / k_channel_conveyance, 1.0), footprint, seed);
    c.foam = top.cover;
    c.foam_shade = top.shade;
    c.foam_slope = top.slope;
    // The water over and between the white is broken: rougher, still glinting off its lumps.
    c.roughness = min(c.roughness + 0.3 * top.cover, 1.0);
    c.normal = normalize(c.normal - float3(top.slope.x, 0.0, top.slope.y));
    return c;
  }
  // Aeration: from the critical flow at a metre a second, most of the surface by Froude 2, in
  // streaks along the flow as long as the turbulence's turnover carries them (v d / u*, cells
  // of half a depth stretched up to six times).
  const float rough = clamp((c.froude - k_channel_foam_froude) /
                                (k_channel_foam_full - k_channel_foam_froude),
                            0.0, 1.0) *
                      smoothstep(0.8 * k_channel_aeration_speed, 1.2 * k_channel_aeration_speed,
                                 c.speed) *
                      calm * water_for_white;
  c.foam = 0.0;
  c.foam_shade = 1.0;
  if (rough > 0.0) {
    const float cell = clamp(0.5 * dc, 0.1, 1.5);
    const float stretch = clamp(c.speed / max(ustar, 1e-3) / 6.0, 0.3, 1.0);
    const float keep = footprint > 0.0 ? clamp(cell / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
    const float n = water_channel_streaks(p.xz, ph, along, cell, stretch, seed) * keep;
    const float threshold = lerp(0.9, -0.9, rough);
    // Far away the streaks average to their share: smoothstep of the mean, not a pattern.
    c.foam = rough * smoothstep(threshold, threshold + 0.6, n);
    c.foam_shade = 0.9 + 0.1 * clamp(n, -1.0, 1.0);
  }
  // **Broken water on a steep bed** (W130): white in the share the slope, the energy and the water
  // give, and the section's Froude number (a pool's 0.2 to 0.4 stays clear water); densest in the
  // thalweg (the vertical's share of the section's flow, so the margins are dark water), in threads
  // drawn out along the flow as far as the water's speed carries them, on the clasts' scale and a
  // third of it, carried at the surface's speed; between them the water is still water. Where both
  // rules whiten a pixel the larger share wins. A level pool and a gentle reach have none.
  const float thalweg = min(profile / k_channel_conveyance, 1.0);
  const float broken = water_channel_broken_share(surface_slope, section_speed, depth) *
                       smoothstep(k_channel_broken_froude_lo, k_channel_broken_froude_hi,
                                  section_froude) *
                       thalweg * sqrt(thalweg) * water_for_white;
  if (broken > 0.0) {
    const float keep =
        footprint > 0.0 ? clamp(k_channel_clast_m / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
    const float fine_keep =
        footprint > 0.0
            ? clamp(k_channel_clast_m / (6.0 * max(footprint, 1e-4)) - 1.0, 0.0, 1.0) : 1.0;
    // The threads: noise of the clasts' cells (and a third of them) summed over five taps along the
    // flow, so a thread is a cell across and a cell and a half plus the distance the surface
    // travels in half a second along, at most six cells. The noise is never turned into the flow's
    // frame: a body-local point is metres from the origin, and the phase's direction, constant on a
    // triangle, would shift a turned pattern by that many metres times its angle at every edge;
    // the taps are offsets of at most three cells, so an edge moves them by little.
    const float drawn = clamp(1.5 + 0.5 * c.speed / k_channel_clast_m, 1.5, 6.0);
    float n = 0.0;
    for (uint k = 0; k < 2; ++k) {
      float coarse = 0.0;
      float fine = 0.0;
      for (int j = -2; j <= 2; ++j) {
        const float2 q = p.xz - ph.offset[k] + along * (0.25 * float(j) * drawn * k_channel_clast_m);
        coarse += water_channel_noise(q / k_channel_clast_m, seed + 101u).x;
        fine += water_channel_noise(q * (3.0 / k_channel_clast_m), seed + 151u).x;
      }
      n += ph.weight[k] * (0.7 * coarse + 0.45 * fine_keep * fine);
    }
    // Five taps apart sum to about sqrt(5) of one tap's rms.
    n *= ph.norm * keep / (k_channel_noise_rms * 2.2360680);
    // The threshold falls as the share rises, so the share is how much of the surface the threads
    // cover; a soft edge, so the white thins into the water between rather than ending in a line,
    // never quite opaque, and its brightness follows how dense it is there. Far away the threads
    // average to the share.
    const float threshold = lerp(1.4, -0.6, broken);
    const float cover = smoothstep(threshold - 0.5, threshold + 0.9, n);
    const float white = lerp(broken, k_channel_broken_opacity * cover, keep);
    if (white > c.foam) {
      c.foam = white;
      c.foam_shade = lerp(0.85, 0.5 + 0.5 * cover, keep);
    }
    // The water between the white is broken too: rougher, glinting, but still water that mirrors
    // the sky where it is open.
    c.roughness = min(c.roughness + 0.2 * broken, 1.0);
  }
  return c;
}

// ---- the plunge (gfx::k_material_water_plunge; water.md, "Channels", "The plunge"; S98) -------
//
// A body that a channel's fall lands in (the foot inside its depth map, within a metre of its
// level; for a body drawn from a live state, a disc that reaches its grid, W360) carries the
// falls' feet in the entry after its next one (after the spectrum's five where
// it has a spectrum): up to `k_water_plunges` 16-byte records, a radius of 0 ending the list.
// Each draws a disc of white water at the foot, `radius` the fall's height over four, broken by
// noise carried outwards from the foot by the two-copy flow map at a tenth of the impact speed.
static const uint k_material_water_plunge = 4194304u;  // gfx::k_material_water_plunge (1 << 22)
static const uint k_water_plunges = 7;                 // gfx::k_water_plunges
static const uint k_water_wave_entries_shader = 5;     // gfx::k_water_wave_entries

// Mirrors gfx::WaterPlunge (16 bytes).
struct WaterPlunge {
  float2 at;     // body-local x z, metres
  float radius;  // metres; 0 ends the list
  float speed;   // the jet's speed at the foot, m/s
};

float water_plunge_foam(uint64_t materials, uint index, uint flags, float2 p, float time,
                        float footprint, uint seed) {
  if ((flags & k_material_water_plunge) == 0) return 0.0;
  const uint entry =
      index + 2u + ((flags & k_material_water_spectrum) != 0 ? k_water_wave_entries_shader : 0u);
  WaterPlunge* plunges =
      (WaterPlunge*)(materials + uint64_t(entry) * uint64_t(k_resolve_material_bytes));
  float foam = 0.0;
  for (uint i = 0; i < k_water_plunges; ++i) {
    const WaterPlunge pl = plunges[i];
    if (!(pl.radius > 0.0)) break;
    const float2 d = p - pl.at;
    const float r = length(d);
    if (r >= pl.radius) continue;
    const float2 out = r > 1e-4 ? d / r : float2(1.0, 0.0);
    const WaterChannelPhases ph =
        water_channel_phases(out * min(0.1 * pl.speed, 1.5), time, seed + 31u * (i + 1u));
    const float cell = clamp(0.12 * pl.radius, 0.15, 1.0);
    const float keep = footprint > 0.0 ? clamp(cell / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
    const float n = water_channel_streaks(p, ph, out, cell, 0.5, seed + 17u * i) * keep;
    const float core = 1.0 - smoothstep(0.25, 1.0, r / pl.radius);
    foam = max(foam, clamp(core * (1.2 + 0.6 * n) - 0.15 * (1.0 - core), 0.0, 1.0));
  }
  return foam;
}

#include "water_live_detail.slang"  // R274: a live body's ripples, over the noise and flow above

#endif  // ENGINE_WATER_SLANG
