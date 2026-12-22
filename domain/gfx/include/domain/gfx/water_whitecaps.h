#pragma once

// **Whitecaps and wind streaks on open water** (roadmap W133; docs/subsystems/water.md, "Whitecaps
// and wind streaks"; docs/experiments/white-water.md, "Whitecaps and streaks, as built";
// `renderer.water.whitecaps`, off). An open body whose waves come from a wind's table shows white
// where that table's own surface folds. The table is a sum of Gerstner waves, whose horizontal
// motion has the divergence `lift` = sum of steepness times carrier (water_waves.slang's
// `WaterSum::lift`), so the surface's Jacobian is 1 - lift to first order and the most folded water
// is where `lift` is largest. The cover the wind asks for is a published law
// (`water_whitecap_cover`); the threshold on `lift` that leaves exactly that much of the sea above
// it is a closed form of the table (`whitecap_threshold`), so no area is ever counted at run time.
//
// Two stages, as the cover's law sums them: the crest folding now, and the foam that crests left at
// two earlier times, carried down the wind, drawn out along it and fading. Every number that does
// not depend on the pixel is made here, on the CPU, when a table is written, and rides behind the
// table's waves in the material table's entries, so the mesh's pixel and the open plane's read one
// record. Mirrored by water_whitecaps.slang and, in double, by domain/gfx/tests/water_reference.h:
// change the three in one commit.
//
// **Where this stands beside a live body's foam** (ADR-0080, decision 6): inside an awake tile foam
// is made only by the energy the state loses. The open sea has no state, since no grid holds a sea,
// so its foam is that same balance in the mean: a sea that has stopped growing breaks away what the
// wind puts in, which is why cover can be a law of the wind at all. A body drawn from a live state
// carries no record (`renderer::water_whitecaps_on`), and the shader refuses its bit besides.
//
// SOURCE-OWED, below, marks a number whose own paper was not read: what stands beside the mark is
// where the number was read (white-water.md, "Whitecaps and streaks, as built").

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/water_spectrum.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::gfx {

// The specialization constant water_whitecaps.slang's `k_water_whitecaps` is: 1 where the scene
// holds a record (`renderer.water.whitecaps` was on at its load and an open body draws a wind's
// table), on the water modules' pipelines; unset, 0, and the branch folds away.
inline constexpr u32 k_spec_water_whitecaps = 133u;

// The cover's law (Callaghan, de Leeuw, Cohen and O'Dowd 2008, Geophys. Res. Lett. 35, photographs of
// the north-east Atlantic at 3.7 to 23.09 m/s): two cubics of U, the wind 10 m up in m/s, as shares
// of the sea, W = 3.18e-5 (U - 3.70)^3 and 4.82e-6 (U + 1.98)^3. The paper's ranges overlap from 9.25
// to 11.25 m/s; the lesser of the two is the first until they cross at 10.19 and the second past it,
// with no step. Nothing at and under 3.70, the law's own threshold; held at the wind its data end at
// (the engine's choice). SOURCE-OWED: constants and ranges as Albert et al. 2016 (Atmos. Chem. Phys.
// 16) quote them.
inline constexpr f64 k_whitecap_onset_m_s = 3.70;
inline constexpr f64 k_whitecap_low_scale = 3.18e-5;
inline constexpr f64 k_whitecap_high_scale = 4.82e-6;
inline constexpr f64 k_whitecap_high_shift_m_s = 1.98;
inline constexpr f64 k_whitecap_cover_max_wind = 23.09;
// Stage A's share of the cover, the crests breaking now. SOURCE-OWED: 0.06 to 0.13 of the law above
// at 7 to 20 m/s by the active cover 2.92e-7 U^3.204 (Monahan and others, 1986 or 1988, as Dulov et
// al. 2023 quote it).
inline constexpr f64 k_whitecap_active_share = 0.1;

// The foam left behind: each patch lives `k_whitecap_life_s`, a divisor of the water's 1024 s
// period, so ages are whole lives at the clock's wrap. Its lace's density falls with this e-folding,
// which makes the white's own (`whitecap_lace_mean` of the density) about 3.4 s. SOURCE-OWED:
// Callaghan, Deane, Stokes and Ward 2012 by its abstract, 1.4 to 4.8 s in the area's mean and 0.2 to
// 10.4 s an event; the birth is a fifth to a quarter of a whitecap's 5.3 s (Callaghan 2013, the same).
inline constexpr f64 k_whitecap_life_s = 8.0;
inline constexpr f64 k_whitecap_decay_s = 7.0;
inline constexpr f64 k_whitecap_birth_s = 1.0;   // a patch comes in under its crest over this
inline constexpr f64 k_whitecap_last = 0.75;     // of its life; from here it fades to nothing
inline constexpr u32 k_whitecap_echoes = 2;      // earlier times a pixel looks at
inline constexpr f64 k_whitecap_cell_m = 24.0;   // patches of one cell share their age
inline constexpr f64 k_whitecap_cell_edge = 0.15;  // the share of a cell its patches thin over
inline constexpr f64 k_whitecap_cell_wander = 0.35;
// The surface's drift under the wind, a share of it. SOURCE-OWED: slicks of oil drift at about 3 %
// (Stolzenbach et al. 1977 and Rasmussen 1985, as Wagner et al. 2022 quote them); foam not measured.
inline constexpr f64 k_whitecap_drift = 0.03;
// The streaks: none at the first wind, whole at the second. Foam begins to blow in streaks at force 7
// (14.4 to 17.0 m/s) and lies in dense ones at force 9 (21.1 to 24.2), in the Beaufort scale's words
// (the Hong Kong Observatory's table, read). SOURCE-OWED: the 13, streaks' first wind in a paper that
// Wang et al. 2018 cite.
inline constexpr f64 k_whitecap_streak_from_m_s = 13.0;
inline constexpr f64 k_whitecap_streak_full_m_s = 22.0;
// How far apart they lie: two thirds of the sea's dominant wavelength (`whitecap_streak_spacing`), no
// closer and no wider than has been seen. SOURCE-OWED: Smith 1992 (J. Geophys. Res. 97) by its
// abstract, rows 16 m apart when they form.
inline constexpr f64 k_whitecap_streak_of_wave = 2.0 / 3.0;
inline constexpr f64 k_whitecap_streak_least_m = 2.0;
inline constexpr f64 k_whitecap_streak_most_m = 256.0;
// How much of the left foam the streaks move at full, the engine's choice until a picture is judged:
// the cells that make the rows turn at a tenth of a metre a second or so, and a patch of a few
// seconds' life is not carried far across them, so the water between the rows is never bare.
inline constexpr f64 k_whitecap_streak_depth = 0.5;
inline constexpr f64 k_whitecap_draw_out = 3.0;  // a patch ends its life this much longer, at full
// The cells above, the drawing out and the two numbers below have no source: the engine's choices.
// The fold is taken of the waves an eighth of the peak's length and longer, whole from a quarter: a
// breaking crest is metres across, and the table's shortest bands would speckle it.
inline constexpr f64 k_whitecap_grain = 1.0 / 16.0;
// Half the width of a patch's edge in the fold, in the threshold's own e-folding (sigma / z): the
// area it adds is sinh(x) / x at x about this, 1.5 %.
inline constexpr f64 k_whitecap_edge = 0.3;

// One body's whitecaps (64 bytes), at `k_water_whitecaps_offset` of its wave table.
struct WaterWhitecaps {
  Vec2 wind{1.0f, 0.0f};  // unit, the way the wind blows
  f32 cover = 0.0f;       // the share of the sea under foam; 0: none, and nothing below is read
  f32 active = 0.0f;      // the share folding now
  f32 left = 0.0f;        // the share each echo's threshold takes where the streaks' factor is 1
  f32 sigma = 0.0f;       // the fold's rms
  f32 excess = 0.0f;      // its excess kurtosis over 24
  f32 grain_m = 0.0f;     // the footprint the fold is summed at
  f32 cap_m = 0.0f;       // a cap's mean chord: past half of it the pixel takes the mean
  f32 k0 = 0.0f;          // the wind sea's peak wavenumber, for the weight against the shore's train
  f32 streak = 0.0f;      // how far the streaks have come in, 0 to 1
  f32 spacing_m = 0.0f;   // between streaks
  f32 drift_m_s = 0.0f;   // the foam's speed down the wind
  f32 tone = 0.0f;        // how white the left foam is in the mean, fresh foam 1
  f32 pad1 = 0.0f;
  f32 pad2 = 0.0f;
};
static_assert(sizeof(WaterWhitecaps) == 64);

// The record's place: right after the sixteen waves, in the fifth of the table's five entries, whose
// bytes were the material default and read by nothing until W133.
inline constexpr usize k_water_whitecaps_offset = sizeof(WaterWave) * k_water_waves;
static_assert(k_water_whitecaps_offset + sizeof(WaterWhitecaps) <=
              sizeof(ResolveMaterial) * k_water_wave_entries);

inline f64 whitecap_smoothstep(f64 a, f64 b, f64 v) noexcept {
  const f64 x = std::clamp((v - a) / (b - a), 0.0, 1.0);
  return x * x * (3.0 - 2.0 * x);
}

// The cover at a wind of `u10` m/s: the share of the sea under foam, crests and what they left.
inline f64 water_whitecap_cover(f64 u10) noexcept {
  const f64 u = std::min(u10, k_whitecap_cover_max_wind);
  const f64 low = u - k_whitecap_onset_m_s;
  if (!(low > 0.0)) return 0.0;
  const f64 high = u + k_whitecap_high_shift_m_s;
  return std::min(k_whitecap_low_scale * low * low * low,
                  k_whitecap_high_scale * high * high * high);
}

// The distance between streaks over a sea whose peak wavenumber is `k0`, metres: two thirds of the
// peak's length, taken to the nearest power of the square root of two. A pattern scaled by a length
// that follows a growing sea would sweep over the water as the sea grows, the faster the further from
// the body's centre; in steps it stands still, and changes at once where the sea passes a step.
inline f64 whitecap_streak_spacing(f64 k0) noexcept {
  const f64 want = k_whitecap_streak_of_wave * 6.283185307179586 / k0;
  return std::clamp(std::exp2(0.5 * std::floor(2.0 * std::log2(want) + 0.5)),
                    k_whitecap_streak_least_m, k_whitecap_streak_most_m);
}

// The standard normal's upper quantile, P(Z > z) = p: Abramowitz and Stegun 26.2.23, a rational fit
// within 4.5e-4 (SOURCE-OWED: the handbook's own page; its six constants and its bound were compared
// with two later works that quote them, and whitecap_tests.cpp holds it to `erfc`).
inline f64 whitecap_quantile(f64 p) noexcept {
  const f64 q = std::max(std::min(p, 1.0 - p), 1e-9);
  const f64 t = std::sqrt(-2.0 * std::log(q));
  const f64 z = t - (2.515517 + t * (0.802853 + t * 0.010328)) /
                        (1.0 + t * (1.432788 + t * (0.189269 + t * 0.001308)));
  return p <= 0.5 ? z : -z;
}

// **The fold's distribution, from the table alone.** Each wave's carrier is e.x sin + e.y cos under
// an envelope of smoothed lattice noise; over the sea its variance is 1/2 (the envelope's gain is
// chosen for it) and its fourth cumulant `k_whitecap_carrier_k4` = 3/8 E|e|^4 - 3/4, the turning
// phase averaged. The two components each mix four lattice values, by the same four weights, so they
// are not independent: with A the sum of the weights' squares and B of their fourth powers, uniform values
// in [-1, 1] give E|e|^4 = gain^4 (8/9 E A^2 - 4/15 E B), and the smoothstep interpolant's moments
// (E s^2 = 13/35, E s^3 = 43/140, E s^4 = 0.267133) E A^2 = 0.339672 and E B = 0.285438. Sixteen
// independent waves add their cumulants, so the sum is a normal variable a little short in its
// tails, and Cornish and Fisher's expansion gives its quantile.
inline constexpr f64 k_whitecap_carrier_k4 = -0.124328;

// `lift` over the threshold covers `area` of the sea.
inline f64 whitecap_threshold(f64 sigma, f64 excess, f64 area) noexcept {
  const f64 z = whitecap_quantile(area);
  return sigma * (z + (z * z * z - 3.0 * z) * excess);
}

// The lace's own mean at a density, past the pattern's resolution: water.slang's `water_lace_mean`
// and `water_lace`'s opacity. The near white of a patch is this in the mean, so the far tone meets
// it.
inline f64 whitecap_lace_mean(f64 density) noexcept {
  const f64 d = std::clamp(density, 0.0, 1.0);
  const f64 d5 = d * d * d * d * d;
  return (1.0 - std::exp(-(0.46 * d + 1.2 * d5))) * (1.0 - std::exp(-3.0 * d));
}
// How present a patch `age` seconds old is, besides its lace: in over its birth, out at its end.
inline f64 whitecap_presence(f64 age) noexcept {
  return whitecap_smoothstep(0.0, k_whitecap_birth_s, age) *
         (1.0 - whitecap_smoothstep(k_whitecap_last * k_whitecap_life_s, k_whitecap_life_s, age));
}
inline f64 whitecap_density(f64 age) noexcept { return std::exp(-age / k_whitecap_decay_s); }
// The presence averaged over a life: half the birth and half the going are missing from it.
inline constexpr f64 k_whitecap_mean_presence =
    1.0 - 0.5 * (k_whitecap_birth_s / k_whitecap_life_s + (1.0 - k_whitecap_last));
// A patch's white averaged over its life.
inline f64 whitecap_mean_white() noexcept {
  constexpr u32 k_steps = 64;
  f64 sum = 0.0;
  for (u32 i = 0; i < k_steps; ++i) {
    const f64 age =
        (static_cast<f64>(i) + 0.5) / static_cast<f64>(k_steps) * k_whitecap_life_s;
    sum += whitecap_presence(age) * whitecap_lace_mean(whitecap_density(age));
  }
  return sum / static_cast<f64>(k_steps);
}

// **The record** of a body drawing `waves` under a wind of `u10` m/s blowing `to` (unit) over
// `fetch_m`, the fetch those waves were drawn over (a growing sea's is shorter than its water's).
// Cover 0, the rest default, where there is no white to draw: under the onset, or a table of no
// waves.
//
// **How white the cover is.** The law counts the water that looks white, old foam with new, so the
// patches cover the law's share and thin as they age, and the left foam's mean is their lace's:
// 0.29 of fresh foam's. With the crests that is 0.36 of fresh foam's 55 %, a reflectance of 20 % over
// the cover, against the 22 % (11 either way) a whitecap has over its life (Koepke 1984, Appl. Opt.
// 23, by its abstract), which thins for the same reason. `fresh` is the other reading, kept to be
// looked at beside it (`renderer.water.whitecaps_fresh`): patches enough that the mean white is fresh
// foam's over the whole cover.
inline WaterWhitecaps water_whitecaps_of(const WaterWave (&waves)[k_water_waves], f64 u10, Vec2 to,
                                         f64 fetch_m, bool fresh = false) noexcept {
  WaterWhitecaps out;
  const f64 cover = water_whitecap_cover(u10);
  if (!(cover > 0.0) || !(fetch_m > 0.0)) return out;
  const f64 two_pi = 6.283185307179586;
  const f64 peak = jonswap_peak(u10, fetch_m);
  const f64 k0 = peak * peak / k_water_spectrum_g;
  // The fold's moments, each wave kept as `water_wave_add` keeps it at this footprint; a table whose
  // steepness is all in its short bands takes every one.
  f64 grain = k_whitecap_grain * two_pi / k0;
  f64 m2 = 0.0;
  f64 m4 = 0.0;
  f64 mk = 0.0;
  for (u32 pass = 0; pass < 2 && !(m2 > 0.0); ++pass) {
    if (pass == 1) grain = 0.0;
    for (const WaterWave& w : waves) {
      if (!(w.amplitude > 0.0f)) continue;
      const f64 k = static_cast<f64>(w.k);
      const f64 keep = grain > 0.0 ? std::clamp(two_pi / k / (2.0 * grain) - 1.0, 0.0, 1.0) : 1.0;
      const f64 q = static_cast<f64>(w.steepness) * keep;
      m2 += q * q;
      m4 += q * q * q * q;
      mk += q * q * k * k;
    }
  }
  if (!(m2 > 0.0)) return out;
  const f64 sigma = std::sqrt(0.5 * m2);
  // The fourth cumulant over the variance squared: k4 sum q^4 / (sum q^2 / 2)^2, over 24.
  const f64 excess = 4.0 * k_whitecap_carrier_k4 * m4 / (m2 * m2) / 24.0;
  const f64 active = k_whitecap_active_share * cover;
  // The two echoes together cover what the active crests do not; each is a lattice of cells whose
  // patches thin over the cell's edge and stand for their life's mean presence, so the area a
  // threshold takes is the stage's share over those. Its white in the mean is `tone` of that share.
  const f64 stage_b = (cover - active) / (1.0 - active);
  const f64 window = (1.0 - k_whitecap_cell_edge) * (1.0 - k_whitecap_cell_edge);
  const f64 mean_white = whitecap_mean_white();
  const f64 tone = fresh ? 1.0 : mean_white / k_whitecap_mean_presence;
  const f64 left =
      stage_b * tone / (static_cast<f64>(k_whitecap_echoes) * mean_white * window);
  // Rice's mean chord of a normal field above a level z, along the way its waves run (the whole
  // k_rms is taken as that way's; across it a cap is longer): sqrt(2 pi) / (z k_rms).
  const f64 z = std::max(whitecap_quantile(active), 1.0);
  const f64 cap = std::sqrt(two_pi) / (z * std::sqrt(mk / m2));
  out.wind = to;
  out.cover = static_cast<f32>(cover);
  out.active = static_cast<f32>(active);
  out.left = static_cast<f32>(left);
  out.sigma = static_cast<f32>(sigma);
  out.excess = static_cast<f32>(excess);
  out.grain_m = static_cast<f32>(grain);
  out.cap_m = static_cast<f32>(std::clamp(cap, 0.3, 12.0));
  out.k0 = static_cast<f32>(k0);
  out.streak = static_cast<f32>(
      std::clamp((u10 - k_whitecap_streak_from_m_s) /
                     (k_whitecap_streak_full_m_s - k_whitecap_streak_from_m_s),
                 0.0, 1.0));
  out.spacing_m = static_cast<f32>(whitecap_streak_spacing(k0));
  out.drift_m_s = static_cast<f32>(k_whitecap_drift * u10);
  out.tone = static_cast<f32>(tone);
  return out;
}

// The white a record's sea has in the mean, fresh foam 1: its crests whole, its left foam at `tone`.
// What the near form's patches and the far tone both average to.
inline f64 whitecap_mean_of(const WaterWhitecaps& caps) noexcept {
  const f64 active = static_cast<f64>(caps.active);
  return active + (static_cast<f64>(caps.cover) - active) * static_cast<f64>(caps.tone);
}

// The record into the five entries `set_water_spectrum` filled, after the waves.
inline void set_water_whitecaps(ResolveMaterial* entries, const WaterWhitecaps& caps) noexcept {
  std::memcpy(reinterpret_cast<unsigned char*>(entries) + k_water_whitecaps_offset, &caps,
              sizeof(caps));
}

}  // namespace engine::gfx
