// Running water and the surf (world_field.h; S113; docs/subsystems/world_sound.md, "Running
// water and the surf"; the grounding, docs/experiments/world-sound.md, "Running water", "Surf"
// and "Read again by S113").
//
// A host's flow table sends the stretches of its solved channels and its surf table the stretches
// of shore where a body's train breaks; at a refresh each is a source whose power at the listener
// is the power the water gives up, a share of it heard in the air (`k_water_airborne_efficiency`,
// a stated choice), spread as a line near and a point far and carried through the same path as a
// crown's. The loudest of each kind are voices of their own; the rest are their sector's bed's,
// by power. A trickle is heard as separate bubbles struck on its voice's resonators.

#include "world_field.h"

#include <core/hash/hash.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/world_sound/path.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::world_sound {

namespace {

tunables::Int world_streams{"audio.world.streams", 4, 0, 16,
                            "Stretches of running water heard as voices of their own"};
tunables::Int world_falls{"audio.world.falls", 4, 0, 16, "Falls heard as voices of their own"};
tunables::Int world_surfs{"audio.world.surf", 3, 0, 16,
                          "Stretches of surf heard as voices of their own"};
tunables::Float world_water_reach{
    "audio.world.water_reach_m", 800.0, 10.0, 20000.0,
    "A stream or surf farther than this is not summed (a fall: reach_m)"};
tunables::Int world_max_water{
    "audio.world.max_water", 4096, 0, 1 << 20,
    "Stretches and surf a refresh takes from the tables; the rest counted"};
tunables::Bool world_surf_cull{
    "audio.world.surf_cull", true,
    "Skip a stretch of surf whose bound at the listener is 20 dB under the floor (off: cost all)"};
tunables::Bool world_surf_stretch{
    "audio.world.surf_stretch", false,
    "Join a shore's surf into one line a stretch, across the zone (read when a scene is attached)"};
// Where the swing a joined line loses against its rows falls to about 1 dB over a long shore
// (world_sound.md, "Near the water the rows are kept apart"). That 1 dB is what is first heard of a
// noise modulated at 2 to 10 Hz; the surf's own rate is slower: SOURCE-OWED, a choice for a listen.
tunables::Float world_surf_near{
    "audio.world.surf_near_m", 160.0, 0.0, 2000.0,
    "A joined stretch of surf nearer than this is heard row by row (surf_stretch)"};

constexpr f64 k_pi = 3.14159265358979323846;
constexpr f64 k_rho = 998.2;  // water at 20 degC, kg/m^3
constexpr f64 k_g = 9.81;
// The reference intensity of dB SPL's scale in a plane wave (rho c ~ 400 rayl: within 0.1 dB of
// 20 uPa), so an intensity over it is the power a band's level in dB SPL stands for here.
constexpr f64 k_intensity_ref = 1e-12;

// **The spectrum: bubbles.** Water alone is nearly silent; what rings is air (Minnaert: f a = 3.26
// m/s [F]). Under breaking water bubbles larger than the Hinze scale, about 1 mm, number as radius
// to the -10/3 and smaller ones as radius to the -3/2 (Deane and Stokes 2002 [A]). Taking each
// bubble's energy as its surface area (a choice: no source read gives a bubble's acoustic energy
// against its radius), the power an octave of radius carries is a^(-1/3) above the Hinze scale and
// a^(3/2) below it: in frequency, rising 1 dB an octave to the Hinze scale's ring and falling 4.5
// dB an octave over it. Running water rings there, 3.26 kHz.
constexpr f64 k_minnaert_m_s = 3.26;
constexpr f64 k_hinze_hz = 3260.0;
// **A fall**: its height and its flow raise the level, each with less return as it grows, and
// falling on water gives 5 to 10 dB more between 250 Hz and 2 kHz than falling on stone, which adds
// about 5 dB at the top (Galbrun and Ali's laboratory work, in Al-Musawi's thesis of 2012 [F]);
// taken as 7.5 dB on 250 Hz to 2 kHz on water and 5 dB on 4 and 8 kHz on the bed, the spectrum then
// scaled back to the law's power. **At every height, which is the engine's choice**: the thesis has
// the two landings over 10 dB apart for a fall of half a metre and 3 at most for one of two metres
// (S185). Its low end grows with its flow (S110's table): the bubbles' ring is lowered as the cube
// root of 1 + Q (Q in m^3/s; a choice). **The cap**: at a plunge pool the acoustic power rises with
// the flow to a threshold and then holds (Gauvain and others 2026 [A]), and past a critical
// discharge a free fall's further flow is hardly perceived (Demarchi, Boes and Sauter 2013, seven
// Swiss falls [A]); neither gives the threshold, so a fall's power is counted to a unit discharge
// of 0.5 m^2/s over its lip's wet width and held there (a choice).
constexpr f64 k_fall_unit_cap_m2_s = 0.5;
constexpr f64 k_fall_water_db = 7.5;
constexpr f64 k_fall_rock_db = 5.0;
// **The surf**: a broad peak near 1 kHz, moving to 250 to 400 Hz for waves over 1 m (Tollefsen and
// Byrne reading Bolin and Abom's figure [S]): the bubbles' ring at 1 kHz to a breaking height of 1
// m, lowered in octaves to 325 Hz at 2 m and held there. A surging wave (surf similarity over 2,
// Battjes 1974, as `gfx::breaker_type`) runs up and back with little air entrained: a quarter of
// the power (a choice).
constexpr f64 k_surf_peak_hz = 1000.0;
constexpr f64 k_surf_peak_big_hz = 325.0;
constexpr f64 k_surging_share = 0.25;
// **The wave's own sound**: a wave is heard as it breaks at a place, so a stretch of surf's power
// follows the train's phase there (the arrival field's crest at the break: the water's clock less
// the arrival, over the period). Its envelope rises over the last 5 % of a period as the crest
// arrives and falls as e^(-phi / 0.25) through the bore (choices: the roller's life is the
// picture's 0.3 of a period, water.md "Where a crest breaks"), normalised to its mean so the power
// over a period is the law's.
constexpr f64 k_surf_rise = 0.05;
constexpr f64 k_surf_decay = 0.25;
// **A stretch of shore as one line** (S128; world_sound.md, "One line a shore stretch"): its
// members run within 22.5 degrees of its first's shore either way, S122's bin's width, so an even
// bend of the longest stretch stands at most 128 x 0.785 / 8 = 12.6 m off its chord, inside a
// host's 16 m record (computed here). The cap takes a hundredth of a metre of rounding (a direction
// is two f32s). A spread under a thousandth of the period and a depth under a tenth of a metre are
// none: the line is then costed and played as S122's is.
constexpr f64 k_surf_stretch_cos = 0.92387953251128674;  // cos(22.5 degrees)
constexpr f64 k_surf_stretch_slack_m = 0.01;
constexpr f64 k_surf_least_spread = 1e-3;
constexpr f64 k_surf_least_across_m = 0.1;
constexpr f64 k_surf_row_m = 16.0;  // engine-view's cell of records: how far apart rows stand
// **A trickle is separate bubbles** (S110's table: sparse pings when the flow is small): a
// stream's share heard as bubbles is 1 under 2 L/s and 0 over 20 L/s, linear between (choices),
// struck at 15 a second for each L/s, at most 60 a second, on its voice's four resonators. Each is
// a radius drawn from Deane and Stokes' two slopes between 0.25 and 5 mm (a drop entrains a bubble
// regularly between 1 and 5 mm across, Phillips and others 2018 [F]), ringing at Minnaert's
// frequency for it and damped at van den Doel's 0.043 f + 0.0014 f^1.5 a second (his liquid sounds,
// through GRAME's Faust example that cites them [F]); each carries an equal share of the power.
constexpr f64 k_trickle_full_m3_s = 0.002;
constexpr f64 k_trickle_none_m3_s = 0.020;
constexpr f64 k_bubbles_per_m3 = 15000.0;
constexpr f64 k_bubbles_max_hz = 60.0;
constexpr f64 k_bubble_min_mm = 0.25;
constexpr f64 k_bubble_max_mm = 5.0;
// Where the sound leaves from, over the ground for the ground's term, and how near it is heard.
constexpr f64 k_stream_height_m = 0.2;
constexpr f64 k_fall_height_m = 0.5;
constexpr f64 k_surf_height_m = 0.5;
constexpr f64 k_water_min_m = 1.0;
constexpr f64 k_fall_min_m = 2.0;

f64 pow10(f64 db) noexcept { return std::pow(10.0, db / 10.0); }

// The bubbles' octave shape with its ring at `peak_hz`, powers summing to one.
void bubble_shape(f64 peak_hz, f64 (&out)[8]) noexcept {
  f64 sum = 0.0;
  for (u32 b = 0; b < 8; ++b) {
    const f64 x = static_cast<f64>(audio::k_noise_band_hz[b]) / peak_hz;
    out[b] = x <= 1.0 ? std::cbrt(x) : 1.0 / (x * std::sqrt(x));
    sum += out[b];
  }
  for (f64& p : out)
    p /= sum;
}

// A stretch's or a fall's octave shape, powers summing to one (`cost_stretch`'s, S113): a stream
// rings at the Hinze scale; a fall lower as its flow grows, with more in the middle octaves where
// it lands in water and more at the top where it lands on the bed.
void stretch_shape(const Stretch& st, f64 (&shape)[8]) noexcept {
  if (!st.fall) {
    bubble_shape(k_hinze_hz, shape);
    return;
  }
  const f64 q = st.discharge_m3s > 0.0f ? static_cast<f64>(st.discharge_m3s) : 0.0;
  bubble_shape(k_hinze_hz / std::cbrt(1.0 + q), shape);
  f64 sum = 0.0;
  for (u32 b = 0; b < 8; ++b) {
    if (st.lands_on_water && b >= 2 && b <= 5) shape[b] *= pow10(k_fall_water_db);
    if (!st.lands_on_water && b >= 6) shape[b] *= pow10(k_fall_rock_db);
    sum += shape[b];
  }
  for (f64& p : shape)
    p /= sum;
}

u64 key_of(const WorldPos& p, u64 salt) noexcept {
  const f64 v[3] = {p.x, p.y, p.z};
  return (hash_bytes(v, sizeof(v)) ^ salt) | 1u;
}

// A line from `a` to `b` heard from `at`: the nearest point on it, the perpendicular distance to
// it (at least `least`) and the angle it subtends there, so its intensity is W' angle / (2 pi r)
// for W' watts a metre radiated into the half space over the ground (the line's own closed form:
// 3 dB a doubling near, 6 far).
void line_from(const WorldPos& a, const WorldPos& b, const WorldPos& at, f64 least,
               WorldPos& nearest, f64& r, f64& angle) noexcept {
  const f64 ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
  const f64 len = std::sqrt(ux * ux + uy * uy + uz * uz);
  const f64 px = at.x - a.x, py = at.y - a.y, pz = at.z - a.z;
  if (!(len > 1e-6)) {
    nearest = a;
    r = std::sqrt(px * px + py * py + pz * pz);
    r = r > least ? r : least;
    angle = 0.0;
    return;
  }
  const f64 s = (px * ux + py * uy + pz * uz) / len;  // along the line from `a`
  const f64 fx = px - s * ux / len, fy = py - s * uy / len, fz = pz - s * uz / len;
  r = std::sqrt(fx * fx + fy * fy + fz * fz);
  r = r > least ? r : least;
  angle = std::atan((len - s) / r) - std::atan(-s / r);
  const f64 t = s < 0.0 ? 0.0 : (s > len ? len : s);
  nearest = WorldPos{a.x + ux * t / len, a.y + uy * t / len, a.z + uz * t / len};
}

// **What a stretch of surf can deliver at the listener, at most** (S113's surf cull): its line's
// intensity is W' angle / (2 pi r) with r its perpendicular distance (at least `least`), and
// angle / r is the integral over the line of 1 / (r^2 + x^2), each term at most 1 / rho^2 for rho
// the distance to the line's nearest point (and at most 1 / least^2), so the intensity is at most
// W' L / (2 pi max(rho, least)^2); rho is at least the horizontal distance to its middle less its
// half. The path's terms take nothing back but the ground's, which gives at most 6 dB (-1.5 at
// each end and -3 over the middle, ISO 9613-2's least: path.cpp), and the shape sums to one, so
// this times 10^0.6 bounds every band's sum after the path. In the units of `cull_power_`.
f64 surf_bound_power(const Surf& su, const WorldPos& listener, f64 eff) noexcept {
  if (!(su.power_w_m > 0.0f) || !(su.length_m > 0.0f)) return 0.0;
  const f64 xi = static_cast<f64>(su.surf_similarity);
  const f64 watts_m = eff * static_cast<f64>(su.power_w_m) * (xi > 2.0 ? k_surging_share : 1.0);
  const f64 sx = su.at.x - listener.x, sz = su.at.z - listener.z;
  // S128: a stretch with a depth is costed as two lines, the nearer `across_m` this side of it.
  const f64 edge = std::sqrt(sx * sx + sz * sz) - 0.5 * static_cast<f64>(su.length_m) -
                   static_cast<f64>(su.across_m);
  const f64 rho = edge > k_fall_min_m ? edge : k_fall_min_m;
  constexpr f64 k_ground_gain_max = 3.9810717055349722;  // 10^0.6
  return watts_m * static_cast<f64>(su.length_m) * k_ground_gain_max / (2.0 * k_pi * rho * rho) /
         k_intensity_ref;
}

// ---- one line a shore stretch (S128; world_sound.md, "One line a shore stretch") ---------------

// The share of its power a breaker is heard with (`screen_surf`'s and `surf_bound_power`'s rule).
f64 breaker_share(f32 surf_similarity) noexcept {
  return static_cast<f64>(surf_similarity) > 2.0 ? k_surging_share : 1.0;
}

// A record that sounds: `screen_surf` hears nothing of one with no power, length or period, and a
// value that is not finite has no place to stand.
bool surf_sounds(const Surf& s) noexcept {
  return s.power_w_m > 0.0f && s.length_m > 0.0f && s.period_s > 0.0f && std::isfinite(s.at.x) &&
         std::isfinite(s.at.y) && std::isfinite(s.at.z) && std::isfinite(s.along.x) &&
         std::isfinite(s.along.y) && std::isfinite(s.length_m) && std::isfinite(s.power_w_m) &&
         std::isfinite(s.height_m) && std::isfinite(s.surf_similarity) &&
         std::isfinite(s.period_s) && std::isfinite(s.arrival_s);
}

// The records' own order, by every value they hold, so two that compare equal are the same record
// and the order they arrived in is nowhere in the answer.
bool surf_before(const Surf& a, const Surf& b) noexcept {
  if (a.at.x != b.at.x) return a.at.x < b.at.x;
  if (a.at.z != b.at.z) return a.at.z < b.at.z;
  if (a.at.y != b.at.y) return a.at.y < b.at.y;
  if (a.arrival_s != b.arrival_s) return a.arrival_s < b.arrival_s;
  if (a.power_w_m != b.power_w_m) return a.power_w_m < b.power_w_m;
  if (a.length_m != b.length_m) return a.length_m < b.length_m;
  if (a.along.x != b.along.x) return a.along.x < b.along.x;
  if (a.along.y != b.along.y) return a.along.y < b.along.y;
  if (a.height_m != b.height_m) return a.height_m < b.height_m;
  if (a.surf_similarity != b.surf_similarity) return a.surf_similarity < b.surf_similarity;
  return a.period_s < b.period_s;
}

// The shore's unit direction at a record, along +x where it gives none (as `screen_surf` takes it).
void surf_direction(const Surf& s, f64& ux, f64& uz) noexcept {
  const f64 x = static_cast<f64>(s.along.x), z = static_cast<f64>(s.along.y);
  const f64 l = std::sqrt(x * x + z * z);
  ux = l > 1e-9 ? x / l : 1.0;
  uz = l > 1e-9 ? z / l : 0.0;
}

// The share of the period an even spread of arrivals covers when their resultant is `resultant`
// long (the length of the power-weighted mean of e^(2 pi i phase), 1 for one crest): a spread s has
// sin(pi s) / (pi s), which falls from 1 to 0 as s goes from 0 to 1, so it is found by halving.
f64 spread_of(f64 resultant) noexcept {
  if (!(resultant < 1.0)) return 0.0;
  f64 lo = 0.0, hi = 1.0;
  for (u32 i = 0; i < 26; ++i) {  // past an f32's step
    const f64 mid = 0.5 * (lo + hi);
    const f64 x = k_pi * mid;
    if (std::sin(x) > resultant * x) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  const f64 s = 0.5 * (lo + hi);
  return s < k_surf_least_spread ? 0.0 : s;
}

// The surf's envelope (`tick_water`'s) summed from phase 0 to `x`, `x` any number of periods;
// `mean` is its sum over one.
f64 envelope_sum(f64 x, f64 mean) noexcept {
  const f64 whole = std::floor(x);
  const f64 phi = x - whole;
  const f64 fall = phi < 1.0 - k_surf_rise ? phi : 1.0 - k_surf_rise;
  const f64 rise = phi - fall;
  return whole * mean + k_surf_decay * (1.0 - std::exp(-fall / k_surf_decay)) +
         rise * rise / (2.0 * k_surf_rise);
}

u32 join_surf_squares(const Surf* records, u32 count, Vector<Surf>& out);  // S122's, below

// With `rows`, every line that merges crests or depth also gets what S122's join makes of its own
// records, for a listener near it (`emit_surf`).
u32 join_surf_stretches(const Surf* records, u32 count, Vector<SurfLine>& out, Vector<Surf>* rows) {
  // The records that sound, by `k_surf_stretch_gap_m` square of the world's grid (so a record's
  // neighbours are in three runs of the table) and then by their own values.
  struct Node {
    i64 x = 0, z = 0;
    u32 index = 0;
  };
  Vector<Node> nodes;
  nodes.reserve(count);
  for (u32 i = 0; i < count; ++i) {
    if (!surf_sounds(records[i])) continue;
    Node n;
    n.x = static_cast<i64>(std::floor(records[i].at.x / k_surf_stretch_gap_m));
    n.z = static_cast<i64>(std::floor(records[i].at.z / k_surf_stretch_gap_m));
    n.index = i;
    nodes.push_back(n);
  }
  std::sort(nodes.begin(), nodes.end(), [records](const Node& a, const Node& b) noexcept {
    if (a.x != b.x) return a.x < b.x;
    if (a.z != b.z) return a.z < b.z;
    return surf_before(records[a.index], records[b.index]);
  });
  const u32 n = static_cast<u32>(nodes.size());
  Vector<u8> taken;
  taken.resize(n, u8{0});
  Vector<u32> members;
  members.reserve(n);
  Vector<Surf> zone;  // a line's own records, in the chain's order
  u32 lines = 0;
  for (u32 seed = 0; seed < n; ++seed) {
    if (taken[seed] != 0) continue;
    // **The stretch**: from its first record, every neighbour of a member that fits, nearest in the
    // chain first. Its place and direction are what the others' extents are measured by.
    const Surf& lead = records[nodes[seed].index];
    f64 lx = 1.0, lz = 0.0;
    surf_direction(lead, lx, lz);
    f64 along_lo = -0.5 * static_cast<f64>(lead.length_m), along_hi = -along_lo;
    f64 across_lo = 0.0, across_hi = 0.0;
    members.clear();
    members.push_back(seed);
    taken[seed] = 1;
    for (u32 g = 0; g < members.size(); ++g) {
      const Node from = nodes[members[g]];
      const Surf& f = records[from.index];
      for (i64 ox = -1; ox <= 1; ++ox) {
        const Node first{from.x + ox, from.z - 1, 0u};
        const Node* q = std::lower_bound(nodes.begin(), nodes.end(), first,
                                         [](const Node& a, const Node& b) noexcept {
                                           return a.x != b.x ? a.x < b.x : a.z < b.z;
                                         });
        for (; q != nodes.end() && q->x == first.x && q->z <= from.z + 1; ++q) {
          const u32 at = static_cast<u32>(q - nodes.begin());
          if (taken[at] != 0) continue;
          const Surf& s = records[q->index];
          if (s.period_s != lead.period_s) continue;  // another train
          const f64 gx = s.at.x - f.at.x, gz = s.at.z - f.at.z;
          if (gx * gx + gz * gz > k_surf_stretch_gap_m * k_surf_stretch_gap_m) continue;
          f64 sx = 1.0, sz = 0.0;
          surf_direction(s, sx, sz);
          if (std::fabs(sx * lx + sz * lz) < k_surf_stretch_cos) continue;  // the shore has turned
          const f64 dx = s.at.x - lead.at.x, dz = s.at.z - lead.at.z;
          const f64 along = dx * lx + dz * lz;
          const f64 across = dz * lx - dx * lz;
          const f64 half = 0.5 * static_cast<f64>(s.length_m);
          const f64 lo = std::min(along_lo, along - half), hi = std::max(along_hi, along + half);
          const f64 near = std::min(across_lo, across), far = std::max(across_hi, across);
          if (hi - lo > k_surf_stretch_m + k_surf_stretch_slack_m ||
              far - near > k_surf_stretch_m + k_surf_stretch_slack_m)
            continue;  // longer or deeper than one line stands for
          along_lo = lo;
          along_hi = hi;
          across_lo = near;
          across_hi = far;
          taken[at] = 1;
          members.push_back(at);
        }
      }
    }
    ++lines;
    if (members.size() == 1) {
      out.push_back(SurfLine{lead, 0u, 0u});
      continue;
    }
    // The power each is heard with weights its place (from the first's, so the sums keep their
    // digits far out), direction, height, similarity and phase, as S122's join weights them.
    f64 power = 0.0, px = 0.0, py = 0.0, pz = 0.0, dirx = 0.0, dirz = 0.0;
    f64 height = 0.0, xi = 0.0, ps = 0.0, pc = 0.0;
    const f64 period = static_cast<f64>(lead.period_s);
    for (const u32 m : members) {
      const Surf& s = records[nodes[m].index];
      const f64 w = static_cast<f64>(s.power_w_m) * static_cast<f64>(s.length_m) *
                    breaker_share(s.surf_similarity);
      f64 sx = 1.0, sz = 0.0;
      surf_direction(s, sx, sz);
      const f64 sense = sx * lx + sz * lz < 0.0 ? -1.0 : 1.0;  // one sense along the shore
      power += w;
      px += w * (s.at.x - lead.at.x);
      py += w * (s.at.y - lead.at.y);
      pz += w * (s.at.z - lead.at.z);
      dirx += w * sense * sx;
      dirz += w * sense * sz;
      height += w * static_cast<f64>(s.height_m);
      xi += w * static_cast<f64>(s.surf_similarity);
      f64 phase = static_cast<f64>(s.arrival_s) / period;
      phase -= std::floor(phase);
      ps += w * std::sin(2.0 * k_pi * phase);
      pc += w * std::cos(2.0 * k_pi * phase);
    }
    px /= power;
    py /= power;
    pz /= power;
    // Every member is within 22.5 degrees of the first, so the directions' sum is never nothing.
    const f64 dl = std::sqrt(dirx * dirx + dirz * dirz);
    const f64 ux = dirx / dl, uz = dirz / dl;
    f64 lo = 0.0, hi = 0.0, square = 0.0;
    for (u32 g = 0; g < members.size(); ++g) {
      const Surf& s = records[nodes[members[g]].index];
      const f64 dx = s.at.x - lead.at.x - px, dz = s.at.z - lead.at.z - pz;
      const f64 along = dx * ux + dz * uz;
      const f64 across = dz * ux - dx * uz;
      const f64 half = 0.5 * static_cast<f64>(s.length_m);
      lo = g == 0 || along - half < lo ? along - half : lo;
      hi = g == 0 || along + half > hi ? along + half : hi;
      square += static_cast<f64>(s.power_w_m) * static_cast<f64>(s.length_m) *
                breaker_share(s.surf_similarity) * across * across;
    }
    const f64 span = hi - lo;
    const f64 mid = 0.5 * (lo + hi);
    Surf line;
    line.at = WorldPos{lead.at.x + px + ux * mid, lead.at.y + py, lead.at.z + pz + uz * mid};
    line.along = Vec2{static_cast<f32>(ux), static_cast<f32>(uz)};
    line.length_m = static_cast<f32>(span);
    line.height_m = static_cast<f32>(height / power);
    line.surf_similarity = static_cast<f32>(xi / power);
    // What the line's own breaker will be heard with is given back, so the power heard is the sum.
    line.power_w_m = static_cast<f32>(power / span / breaker_share(line.surf_similarity));
    line.period_s = lead.period_s;
    f64 phase = std::atan2(ps, pc) / (2.0 * k_pi);
    phase -= std::floor(phase);
    line.arrival_s = static_cast<f32>(phase * period);
    line.phase_spread = static_cast<f32>(spread_of(std::sqrt(ps * ps + pc * pc) / power));
    const f64 deep = std::sqrt(square / power);
    line.across_m = deep < k_surf_least_across_m ? 0.0f : static_cast<f32>(deep);
    SurfLine stretch{line, 0u, 0u};
    if (rows != nullptr && (line.phase_spread > 0.0f || line.across_m > 0.0f)) {
      zone.clear();
      for (const u32 m : members)
        zone.push_back(records[nodes[m].index]);
      stretch.first_row = static_cast<u32>(rows->size());
      stretch.row_count = join_surf_squares(zone.data(), static_cast<u32>(zone.size()), *rows);
    }
    out.push_back(stretch);
  }
  return lines;
}

// How far a listener is, over the ground, from a line's zone's edge (negative inside it), the edge
// taken sqrt(3) of `across_m` from the line, where a zone that breaks evenly across its depth with
// that root mean square ends.
f64 surf_edge_m(const Surf& line, const WorldPos& listener) noexcept {
  f64 ux = 1.0, uz = 0.0;
  surf_direction(line, ux, uz);
  const f64 x = listener.x - line.at.x, z = listener.z - line.at.z;
  const f64 half = 0.5 * static_cast<f64>(line.length_m);
  const f64 along = std::clamp(x * ux + z * uz, -half, half);
  const f64 dx = x - along * ux, dz = z - along * uz;
  const f64 edge = 1.7320508075688772 * static_cast<f64>(line.across_m);
  return std::sqrt(dx * dx + dz * dz) - edge;
}

// **What a joined line ranks by for a voice** (S128), a share of its power. It holds a whole zone's
// power where a near stretch's rows are sent one by one, so by its power a far line takes the
// voice of the wave breaking in front of the listener. Past the near band it therefore ranks as
// one of the rows it stands for: its power over how many S122 lines it holds, `k_surf_join_m`
// along the shore by a host's 16 m across it (n rows that far apart have a root mean square of 16
// sqrt((n^2 - 1) / 12)). Through the band and as far again the share falls from one, evenly in
// decibels, so a line that takes over from its own rows does it while its part is still small. The
// fall's span, twice the band, is a design value picked by the page's sums, for a listen to settle.
f64 surf_rank(const Surf& line, const WorldPos& listener, f64 near_m) noexcept {
  const f64 deep = static_cast<f64>(line.across_m) / k_surf_row_m;
  const f64 rows = std::sqrt(1.0 + 12.0 * deep * deep);
  const f64 along = std::max(static_cast<f64>(line.length_m) / k_surf_join_m, 1.0);
  const f64 past = (surf_edge_m(line, listener) - near_m) / (2.0 * k_surf_near_band_m) + 0.25;
  return std::pow(rows * along, -std::clamp(past, 0.0, 1.0));
}

}  // namespace

f64 surf_bound_db(const Surf& surf, const WorldPos& listener) noexcept {
  const f64 p = surf_bound_power(surf, listener, k_water_airborne_efficiency);
  return p > 0.0 ? 10.0 * std::log10(p) : -1000.0;
}

u32 join_surf(const Surf* records, u32 count, Vector<Surf>& out) {
  if (!world_surf_stretch.get()) return join_surf_squares(records, count, out);
  Vector<SurfLine> lines;  // S128
  const u32 n = join_surf_stretches(records, count, lines, nullptr);
  for (const SurfLine& l : lines)
    out.push_back(l.line);
  return n;
}

u32 join_surf(const Surf* records, u32 count, Vector<SurfLine>& lines, Vector<Surf>& rows) {
  if (world_surf_stretch.get()) return join_surf_stretches(records, count, lines, &rows);
  Vector<Surf> squares;
  const u32 n = join_surf_squares(records, count, squares);
  for (const Surf& s : squares)
    lines.push_back(SurfLine{s, 0u, 0u});
  return n;
}

void emit_surf(const SurfLine& stretch, const Vector<Surf>& rows, const WorldPos& listener,
               f64 reach_m, f64 near_m, const SurfSink& sink) noexcept {
  const auto send = [&](const Surf& s, f64 share) noexcept {
    const f64 x = s.at.x - listener.x, z = s.at.z - listener.z;
    if (std::sqrt(x * x + z * z) - 0.5 * static_cast<f64>(s.length_m) > reach_m) return;
    if (share == 1.0) {
      sink.emit(sink.user, s);
      return;
    }
    Surf part = s;
    part.power_w_m = static_cast<f32>(static_cast<f64>(s.power_w_m) * share);
    sink.emit(sink.user, part);
  };
  f64 line_share = 1.0;
  if (stretch.row_count > 0) {
    const f64 past = (surf_edge_m(stretch.line, listener) - near_m) / k_surf_near_band_m;
    line_share = std::clamp(past + 0.5, 0.0, 1.0);
  }
  if (line_share > 0.0) send(stretch.line, line_share);
  if (line_share == 1.0) return;
  for (u32 k = 0; k < stretch.row_count; ++k)
    send(rows[stretch.first_row + k], 1.0 - line_share);
}

f64 world_surf_near_m() noexcept { return world_surf_near.get(); }

namespace {

u32 join_surf_squares(const Surf* records, u32 count, Vector<Surf>& out) {
  // **Neighbouring records along one shore, one line** (S122; world_sound.md, "The surf joined
  // into lines"). A group is a `k_surf_join_m` square of the world's grid, the shore's direction in
  // eighths of a half turn (a shore has no sign), the breaker's class (a surging one gives a
  // quarter of its power, `k_surging_share`, so the two never share a line), the period, and the
  // crest's arrival in eighths of it. Records are taken in the order of those keys and then of
  // their index, so the lines and their order are a function of the records alone.
  struct Key {
    i64 x = 0, z = 0;
    u32 sector = 0, surging = 0, octant = 0;
    u32 period_bits = 0;
    u32 index = 0;
  };
  Vector<Key> keys;
  keys.reserve(count);
  for (u32 i = 0; i < count; ++i) {
    const Surf& s = records[i];
    Key k;
    k.index = i;
    k.x = static_cast<i64>(std::floor(s.at.x / k_surf_join_m));
    k.z = static_cast<i64>(std::floor(s.at.z / k_surf_join_m));
    f64 a = std::atan2(static_cast<f64>(s.along.y), static_cast<f64>(s.along.x));
    if (a < 0.0) a += k_pi;
    if (a >= k_pi) a -= k_pi;
    k.sector = static_cast<u32>(a / (k_pi / 8.0)) % 8u;
    k.surging = s.surf_similarity > 2.0f ? 1u : 0u;
    const f64 t = static_cast<f64>(s.period_s);
    f64 phase = t > 0.0 ? static_cast<f64>(s.arrival_s) / t : 0.0;
    phase -= std::floor(phase);
    k.octant = static_cast<u32>(phase * 8.0) % 8u;
    std::memcpy(&k.period_bits, &s.period_s, 4);
    keys.push_back(k);
  }
  const auto same = [](const Key& a, const Key& b) noexcept {
    return a.x == b.x && a.z == b.z && a.sector == b.sector && a.surging == b.surging &&
           a.octant == b.octant && a.period_bits == b.period_bits;
  };
  std::sort(keys.begin(), keys.end(), [](const Key& a, const Key& b) noexcept {
    if (a.x != b.x) return a.x < b.x;
    if (a.z != b.z) return a.z < b.z;
    if (a.sector != b.sector) return a.sector < b.sector;
    if (a.surging != b.surging) return a.surging < b.surging;
    if (a.period_bits != b.period_bits) return a.period_bits < b.period_bits;
    if (a.octant != b.octant) return a.octant < b.octant;
    return a.index < b.index;
  });
  u32 lines = 0;
  for (u32 g = 0; g < keys.size();) {
    u32 e = g + 1;
    while (e < keys.size() && same(keys[g], keys[e]))
      ++e;
    ++lines;
    if (e == g + 1) {
      out.push_back(records[keys[g].index]);
      g = e;
      continue;
    }
    // The members' power, W' L, weights their place, direction, height, similarity and phase.
    const Surf& lead = records[keys[g].index];
    const f64 lx = static_cast<f64>(lead.along.x), lz = static_cast<f64>(lead.along.y);
    f64 power = 0.0, cx = 0.0, cy = 0.0, cz = 0.0, dx = 0.0, dz = 0.0;
    f64 height = 0.0, xi = 0.0, ps = 0.0, pc = 0.0;
    const f64 period = static_cast<f64>(lead.period_s);
    for (u32 m = g; m < e; ++m) {
      const Surf& s = records[keys[m].index];
      const f64 w = static_cast<f64>(s.power_w_m) * static_cast<f64>(s.length_m);
      f64 ax = static_cast<f64>(s.along.x), az = static_cast<f64>(s.along.y);
      if (ax * lx + az * lz < 0.0) {  // one sense along the shore
        ax = -ax;
        az = -az;
      }
      power += w;
      cx += w * s.at.x;
      cy += w * s.at.y;
      cz += w * s.at.z;
      dx += w * ax;
      dz += w * az;
      height += w * static_cast<f64>(s.height_m);
      xi += w * static_cast<f64>(s.surf_similarity);
      f64 phase = period > 0.0 ? static_cast<f64>(s.arrival_s) / period : 0.0;
      phase -= std::floor(phase);
      ps += w * std::sin(2.0 * k_pi * phase);
      pc += w * std::cos(2.0 * k_pi * phase);
    }
    if (!(power > 0.0)) {  // nothing to carry: the records as they are
      for (u32 m = g; m < e; ++m)
        out.push_back(records[keys[m].index]);
      lines += e - g - 1;
      g = e;
      continue;
    }
    cx /= power;
    cy /= power;
    cz /= power;
    const f64 dl = std::sqrt(dx * dx + dz * dz);
    const f64 ux = dl > 1e-9 ? dx / dl : lx, uz = dl > 1e-9 ? dz / dl : lz;
    // The span the members cover along that direction, each its own length about its place.
    f64 lo = 0.0, hi = 0.0;
    for (u32 m = g; m < e; ++m) {
      const Surf& s = records[keys[m].index];
      const f64 along = (s.at.x - cx) * ux + (s.at.z - cz) * uz;
      const f64 half = 0.5 * static_cast<f64>(s.length_m);
      lo = m == g || along - half < lo ? along - half : lo;
      hi = m == g || along + half > hi ? along + half : hi;
    }
    const f64 span = hi - lo;
    const f64 mid = 0.5 * (lo + hi);
    Surf line;
    line.at = WorldPos{cx + ux * mid, cy, cz + uz * mid};
    line.along = Vec2{static_cast<f32>(ux), static_cast<f32>(uz)};
    line.length_m = static_cast<f32>(span);
    line.power_w_m = static_cast<f32>(power / span);  // W' L summed, over the line's length
    line.height_m = static_cast<f32>(height / power);
    line.surf_similarity = static_cast<f32>(xi / power);
    line.period_s = lead.period_s;
    f64 phase = std::atan2(ps, pc) / (2.0 * k_pi);
    phase -= std::floor(phase);
    line.arrival_s = static_cast<f32>(phase * period);
    out.push_back(line);
    g = e;
  }
  return lines;
}

}  // namespace

f64 surf_power_w_m(f64 height_m, f64 period_s) noexcept {
  if (!(height_m > 0.0) || !(period_s > 0.0)) return 0.0;
  return k_rho * k_g * k_g * height_m * height_m * period_s / (64.0 * k_pi);
}

f64 surf_envelope_mean() noexcept {
  // The rise's mean over its share, then e^(-phi / decay)'s over the rest.
  return k_surf_rise * 0.5 + k_surf_decay * (1.0 - std::exp(-(1.0 - k_surf_rise) / k_surf_decay));
}

void water_config_from_tunables(FieldConfig& c) noexcept {
  c.streams = static_cast<u32>(world_streams.get());
  c.falls = static_cast<u32>(world_falls.get());
  c.surfs = static_cast<u32>(world_surfs.get());
  c.max_water = static_cast<u32>(world_max_water.get());
  c.water_reach_m = world_water_reach.get();
  c.surf_cull = world_surf_cull.get();
  c.surf_near_m = world_surf_near.get();
}

void WorldField::take_water(const WaterSource& s) noexcept {
  if (!(s.total > 0.0)) return;
  if (water_.size() < config_.max_water) {
    water_.push_back(s);
    return;
  }
  // Full: one source is dropped whichever it is — this one, or the farthest kept, which this one
  // replaces — so the count is the sources sent past the cap, the same either way.
  ++res_water_dropped_;
  if (config_.max_water == 0) return;
  // Full: the farthest kept goes if this one is nearer (a total order: distance, then key).
  const auto farther = [this](u32 a, u32 b) noexcept {
    if (water_[a].dist != water_[b].dist) return water_[a].dist < water_[b].dist;
    return water_[a].key < water_[b].key;
  };
  if (water_heap_.empty()) {
    for (u32 i = 0; i < water_.size(); ++i)
      water_heap_.push_back(i);
    std::make_heap(water_heap_.begin(), water_heap_.end(), farther);
  }
  const u32 top = water_heap_.front();
  const bool nearer =
      s.dist < water_[top].dist || (s.dist == water_[top].dist && s.key < water_[top].key);
  if (!nearer) return;
  std::pop_heap(water_heap_.begin(), water_heap_.end(), farther);
  water_[top] = s;
  std::push_heap(water_heap_.begin(), water_heap_.end(), farther);
}

void WorldField::add_water_to_bed(const WaterSource& s, const WorldPos& listener,
                                  f64 sign) noexcept {
  const u32 sectors = static_cast<u32>(beds_.size());
  if (sectors == 0 || !(s.total > 0.0)) return;
  const f64 dx = s.at.x - listener.x;
  const f64 dz = s.at.z - listener.z;
  const f64 d = std::sqrt(dx * dx + dz * dz);
  f64 azimuth = std::atan2(dx, -dz);  // 0 north (-z), clockwise from above, as the crowns'
  if (azimuth < 0.0) azimuth += 2.0 * k_pi;
  u32 sector = static_cast<u32>(azimuth / (2.0 * k_pi) * sectors);
  if (sector >= sectors) sector = sectors - 1;
  Bed& b = beds_next_[sector];
  for (u32 k = 0; k < 8; ++k)
    b.water[k] += sign * s.band[k];
  b.water_total += sign * s.total;
  b.water_count += sign > 0.0 ? 1 : -1;
  if (d > 1e-6) {
    b.dx += sign * s.total * dx / d;
    b.dz += sign * s.total * dz / d;
  }
}

// A stretch or a fall before its path (S127: `cost_stretch`'s first half, which the gather runs
// too when the cap bites): whether it is taken, where it sounds, its power, distance and key.
bool WorldField::screen_stretch(const Stretch& st, const WorldPos& listener, WaterSource& s,
                                f64& power) const noexcept {
  const f64 eff = k_water_airborne_efficiency;
  const f64 q = st.discharge_m3s > 0.0f ? static_cast<f64>(st.discharge_m3s) : 0.0;
  const f64 h = st.drop_m > 0.0f ? static_cast<f64>(st.drop_m) : 0.0;
  if (!(q > 0.0) || !(h > 0.0)) return false;  // no flow, or still water: nothing given up
  // A stream past `audio.world.water_reach_m` is not taken (a fall is, to the whole reach): the
  // forest staging's walk sent 39,142 stretches a refresh within 2 km, at 10 ms.
  if (!st.fall) {
    const f64 mx = 0.5 * (st.a.x + st.b.x) - listener.x, mz = 0.5 * (st.a.z + st.b.z) - listener.z;
    const f64 hx = 0.5 * (st.b.x - st.a.x), hz = 0.5 * (st.b.z - st.a.z);
    const f64 far = std::sqrt(mx * mx + mz * mz) - std::sqrt(hx * hx + hz * hz);
    if (far > config_.water_reach_m) return false;
  }
  s.kind = st.fall ? WorldVoiceKind::Fall : WorldVoiceKind::Stream;
  f64 intensity = 0.0;
  if (st.fall) {
    const f64 width = st.wet_width_m > 0.1f ? static_cast<f64>(st.wet_width_m) : 0.1;
    const f64 held = q < k_fall_unit_cap_m2_s * width ? q : k_fall_unit_cap_m2_s * width;
    const f64 watts = eff * k_rho * k_g * held * h;
    s.at = st.b;  // the foot
    const f64 fx = s.at.x - listener.x, fy = s.at.y - listener.y, fz = s.at.z - listener.z;
    f64 r = std::sqrt(fx * fx + fy * fy + fz * fz);
    r = r > k_fall_min_m ? r : k_fall_min_m;
    intensity = watts / (2.0 * k_pi * r * r);  // a point over the ground: the half space
    s.spread = 0.0f;
  } else {
    const f64 watts = eff * k_rho * k_g * q * h;
    const f64 lx = st.b.x - st.a.x, ly = st.b.y - st.a.y, lz = st.b.z - st.a.z;
    const f64 len = std::sqrt(lx * lx + ly * ly + lz * lz);
    const f64 half = 0.5 * static_cast<f64>(st.wet_width_m);
    const f64 least = half > k_water_min_m ? half : k_water_min_m;
    f64 r = 0.0;
    f64 angle = 0.0;
    line_from(st.a, st.b, listener, least, s.at, r, angle);
    intensity = len > 1e-6 && angle > 0.0 ? (watts / len) * angle / (2.0 * k_pi * r)
                                          : watts / (2.0 * k_pi * r * r);
    s.spread = static_cast<f32>(angle / k_pi < 1.0 ? angle / k_pi : 1.0);
    const f64 share = (k_trickle_none_m3_s - q) / (k_trickle_none_m3_s - k_trickle_full_m3_s);
    s.trickle = share < 0.0 ? 0.0 : (share > 1.0 ? 1.0 : share);
    const f64 rate = k_bubbles_per_m3 * q;
    s.bubbles_hz = s.trickle > 0.0 ? (rate < k_bubbles_max_hz ? rate : k_bubbles_max_hz) : 0.0;
  }
  power = intensity / k_intensity_ref;
  // A stretch 20 dB under the floor before its path is not taken: a thousand of them summed in a
  // bed would still be at the floor.
  if (!(power > cull_power_)) return false;
  const f64 dx = s.at.x - listener.x, dy = s.at.y - listener.y, dz = s.at.z - listener.z;
  s.dist = std::sqrt(dx * dx + dz * dz);
  if (dx * dx + dy * dy + dz * dz > config_.reach_m * config_.reach_m) return false;
  // Identity: where the stretch starts and ends (a fall: its foot), so a stretch keeps its voice
  // across refreshes while the listener moves along it.
  s.key = key_of(st.a, key_of(st.b, st.fall ? 0xfa11ull : 0x5eull));
  return true;
}

// A stretch or a fall from the snapshot: its power, its spreading and its path, as one source.
void WorldField::cost_stretch(const Stretch& st, const WorldPos& listener) noexcept {
  WaterSource s;
  f64 power = 0.0;
  if (!screen_stretch(st, listener, s, power)) return;
  f64 shape[8];
  stretch_shape(st, shape);
  const f64 height = st.fall ? k_fall_height_m : k_stream_height_m;
  const f64 dx = s.at.x - listener.x, dy = s.at.y - listener.y, dz = s.at.z - listener.z;
  path_terms(dx, dy + height, dz, height, s.path);
  s.total = 0.0;
  for (u32 b = 0; b < 8; ++b) {
    s.band[b] = power * shape[b] * s.path[b];
    s.total += s.band[b];
  }
  take_water(s);
}

// A stretch of surf before its path (S127: `cost_surf`'s first half, which the gather runs too when
// the cap bites). 0: not seen (out of reach, or culled and counted in `culled`); 1: seen, with no
// power to take; 2: seen and taken.
u32 WorldField::screen_surf(const Surf& su, const WorldPos& listener, WaterSource& s, f64& power,
                            u64& culled) const noexcept {
  const f64 eff = k_water_airborne_efficiency;
  if (!(su.power_w_m > 0.0f) || !(su.length_m > 0.0f) || !(su.period_s > 0.0f)) return 0u;
  const f64 sx = su.at.x - listener.x, sz = su.at.z - listener.z;
  if (std::sqrt(sx * sx + sz * sz) - 0.5 * static_cast<f64>(su.length_m) > config_.water_reach_m)
    return 0u;
  // The streams' cull before the closed forms, on a bound of what it could deliver after its
  // path: one under the floor less 20 dB is skipped, counted and never costed.
  if (config_.surf_cull && !(surf_bound_power(su, listener, eff) > cull_power_)) {
    ++culled;
    return 0u;
  }
  const f64 xi = static_cast<f64>(su.surf_similarity);
  const f64 watts_m = eff * static_cast<f64>(su.power_w_m) * (xi > 2.0 ? k_surging_share : 1.0);
  const f64 half = 0.5 * static_cast<f64>(su.length_m);
  const f64 ax = static_cast<f64>(su.along.x), az = static_cast<f64>(su.along.y);
  const f64 al = std::sqrt(ax * ax + az * az);
  const f64 ux = al > 1e-9 ? ax / al : 1.0, uz = al > 1e-9 ? az / al : 0.0;
  const WorldPos a{su.at.x - ux * half, su.at.y, su.at.z - uz * half};
  const WorldPos b{su.at.x + ux * half, su.at.y, su.at.z + uz * half};
  s.kind = WorldVoiceKind::Surf;
  f64 r = 0.0;
  f64 angle = 0.0;
  line_from(a, b, listener, k_fall_min_m, s.at, r, angle);
  f64 intensity = watts_m * angle / (2.0 * k_pi * r);
  if (su.across_m > 0.0f) {
    // **The zone's depth** (S128): breakers `across_m` from the line at the root mean square are
    // heard as two lines of half the power that far to each side of it, Gauss's two points, which
    // hold the zone's mean place and its spread. It sounds from the louder one's nearest point, and
    // its path is taken there, as a line's is at its own nearest point.
    intensity = 0.0;
    f64 most = -1.0;
    for (const f64 side : {-1.0, 1.0}) {
      const f64 ox = -uz * side * static_cast<f64>(su.across_m);
      const f64 oz = ux * side * static_cast<f64>(su.across_m);
      WorldPos nearest{};
      f64 row_r = 0.0;
      f64 row_angle = 0.0;
      line_from(WorldPos{a.x + ox, a.y, a.z + oz}, WorldPos{b.x + ox, b.y, b.z + oz}, listener,
                k_fall_min_m, nearest, row_r, row_angle);
      const f64 row = 0.5 * watts_m * row_angle / (2.0 * k_pi * row_r);
      intensity += row;
      if (row > most) {
        most = row;
        s.at = nearest;
        angle = row_angle;
      }
    }
  }
  s.spread = static_cast<f32>(angle / k_pi < 1.0 ? angle / k_pi : 1.0);
  power = intensity / k_intensity_ref;
  const f64 dx = s.at.x - listener.x, dy = s.at.y - listener.y, dz = s.at.z - listener.z;
  s.dist = std::sqrt(dx * dx + dz * dz);
  if (dx * dx + dy * dy + dz * dz > config_.reach_m * config_.reach_m) return 0u;
  s.period_s = static_cast<f64>(su.period_s);
  s.arrival_s = static_cast<f64>(su.arrival_s);
  s.phase_spread = static_cast<f64>(su.phase_spread);
  if (su.phase_spread > 0.0f || su.across_m > 0.0f) {
    // A joined line (S128): its key is not that of a row which stands where it does.
    s.rank = surf_rank(su, listener, config_.surf_near_m);
    s.key = key_of(su.at, 0x128ull);
  } else {
    s.key = key_of(su.at, 0x5afull);
  }
  // `take_water` refuses a source whose bands sum to nothing. Its bands are this power times a
  // shape whose octaves are all positive times the path's terms, none of which reaches zero within
  // any reach the tunables allow, so the sum is nothing exactly when the power is (S127).
  return power > 0.0 ? 2u : 1u;
}

// A stretch of surf (since S122 a line the host's records were joined into, `join_surf`).
void WorldField::cost_surf(const Surf& su, const WorldPos& listener) noexcept {
  WaterSource s;
  f64 power = 0.0;
  if (screen_surf(su, listener, s, power, res_surf_culled_) == 0u) return;
  const f64 hb = static_cast<f64>(su.height_m);
  const f64 octaves = hb <= 1.0 ? 0.0 : (hb >= 2.0 ? 1.0 : hb - 1.0);
  f64 shape[8];
  bubble_shape(k_surf_peak_hz * std::pow(k_surf_peak_big_hz / k_surf_peak_hz, octaves), shape);
  const f64 dx = s.at.x - listener.x, dy = s.at.y - listener.y, dz = s.at.z - listener.z;
  path_terms(dx, dy + k_surf_height_m, dz, k_surf_height_m, s.path);
  s.total = 0.0;
  for (u32 i = 0; i < 8; ++i) {
    s.band[i] = power * shape[i] * s.path[i];
    s.total += s.band[i];
  }
  ++res_surf_seen_;
  take_water(s);
}

// ---- the water capped at the gather (S127; world_sound.md, "The water capped at the gather") ----

void WorldField::gather_stretch(const Stretch& st) noexcept {
  ++snap_.sent;
  if (!snap_.capped) {
    if (!config_.gather_cap || snap_.sent <= config_.max_water) {
      snap_.stretches.push_back(st);  // S122's copy: `compute` caps what it costs
      return;
    }
    cap_snapshot();
  }
  WaterSource s;
  f64 power = 0.0;
  if (screen_stretch(st, snap_.listener, s, power)) keep_water(s.dist, s.key, &st, nullptr);
}

void WorldField::gather_surf(const Surf& su) noexcept {
  ++snap_.sent;
  if (!snap_.capped) {
    if (!config_.gather_cap || snap_.sent <= config_.max_water) {
      snap_.surf.push_back(su);
      return;
    }
    cap_snapshot();
  }
  WaterSource s;
  f64 power = 0.0;
  const u32 seen = screen_surf(su, snap_.listener, s, power, snap_.culled);
  if (seen == 0u) return;
  ++snap_.surf_seen;
  if (seen == 2u) keep_water(s.dist, s.key, nullptr, &su);
}

void WorldField::cap_snapshot() noexcept {
  // What is held is `max_water` records at most, sent in the order `compute` takes them (the flow
  // table's, then the surf's), so none is dropped here: each one `take_water` would take is moved
  // to the front of its table, in the order it came, with a slot of its own.
  snap_.capped = true;
  const WorldPos at = snap_.listener;
  u32 kept = 0;
  for (u32 i = 0; i < snap_.stretches.size(); ++i) {
    WaterSource s;
    f64 power = 0.0;
    if (!screen_stretch(snap_.stretches[i], at, s, power)) continue;
    if (kept != i) snap_.stretches[kept] = snap_.stretches[i];
    snap_.slots.push_back(WaterSlot{s.dist, s.key, kept, false});
    ++kept;
  }
  snap_.stretches.resize(kept);
  kept = 0;
  for (u32 i = 0; i < snap_.surf.size(); ++i) {
    WaterSource s;
    f64 power = 0.0;
    const u32 seen = screen_surf(snap_.surf[i], at, s, power, snap_.culled);
    if (seen == 0u) continue;
    ++snap_.surf_seen;
    if (seen != 2u) continue;
    if (kept != i) snap_.surf[kept] = snap_.surf[i];
    snap_.slots.push_back(WaterSlot{s.dist, s.key, kept, true});
    ++kept;
  }
  snap_.surf.resize(kept);
}

void WorldField::keep_water(f64 dist, u64 key, const Stretch* st, const Surf* su) noexcept {
  // `take_water`'s rule, on the same (distance, key) in the same order, so each slot ends holding
  // the source `water_` would hold at that index: while there is room, the next slot; then one is
  // dropped whichever it is, and the farthest kept goes if this one is nearer (S127).
  Vector<WaterSlot>& slots = snap_.slots;
  const bool surf = su != nullptr;
  if (slots.size() < config_.max_water) {
    WaterSlot k{dist, key, 0u, surf};
    if (surf) {
      k.index = snap_.surf.size();
      snap_.surf.push_back(*su);
    } else {
      k.index = snap_.stretches.size();
      snap_.stretches.push_back(*st);
    }
    slots.push_back(k);
    return;
  }
  ++snap_.dropped;
  if (config_.max_water == 0) return;
  const auto farther = [&slots](u32 a, u32 b) noexcept {
    if (slots[a].dist != slots[b].dist) return slots[a].dist < slots[b].dist;
    return slots[a].key < slots[b].key;
  };
  if (gather_heap_.empty()) {
    for (u32 i = 0; i < slots.size(); ++i)
      gather_heap_.push_back(i);
    std::make_heap(gather_heap_.begin(), gather_heap_.end(), farther);
  }
  const u32 top = gather_heap_.front();
  const bool nearer = dist < slots[top].dist || (dist == slots[top].dist && key < slots[top].key);
  if (!nearer) return;
  std::pop_heap(gather_heap_.begin(), gather_heap_.end(), farther);
  WaterSlot& k = slots[top];
  // Over the record it replaces when that was of its kind; else at the end of its own table (the
  // other's record is left dead: no slot names it, and nothing costs or hashes it).
  if (k.surf == surf) {
    if (surf) {
      snap_.surf[k.index] = *su;
    } else {
      snap_.stretches[k.index] = *st;
    }
  } else if (surf) {
    k.index = snap_.surf.size();
    snap_.surf.push_back(*su);
  } else {
    k.index = snap_.stretches.size();
    snap_.stretches.push_back(*st);
  }
  k.dist = dist;
  k.key = key;
  k.surf = surf;
  std::push_heap(gather_heap_.begin(), gather_heap_.end(), farther);
}

void WorldField::refresh_water(const WorldPos& listener) noexcept {
  // `compute`'s (S122): the snapshot's stretches and surf, as the tables sent them at the gather.
  water_.clear();
  water_heap_.clear();
  res_water_dropped_ = 0;
  res_surf_culled_ = 0;
  res_surf_seen_ = 0;
  if (snap_.capped) {
    // The gather kept what `take_water` would keep, slot by slot (S127): each costs here as it
    // would have, in the order `water_` would have held it, and none is dropped; the counts are
    // the gather's, made over every record sent.
    for (const WaterSlot& k : snap_.slots) {
      if (k.surf) {
        cost_surf(snap_.surf[k.index], listener);
      } else {
        cost_stretch(snap_.stretches[k.index], listener);
      }
    }
    res_water_dropped_ = snap_.dropped;
    res_surf_culled_ = snap_.culled;
    res_surf_seen_ = snap_.surf_seen;
  } else {
    for (const Stretch& st : snap_.stretches)
      cost_stretch(st, listener);
    for (const Surf& su : snap_.surf)
      cost_surf(su, listener);
  }
  // Everything into its sector's bed, by power (the surf at its mean over a period).
  for (const WaterSource& s : water_)
    add_water_to_bed(s, listener, 1.0);
  // The loudest of each kind as voices of their own, a chosen one kept across 3 dB, each taken out
  // of its bed again by the same arithmetic it went in with: its power is kept across a promotion.
  const WorldVoiceKind kinds[3] = {WorldVoiceKind::Stream, WorldVoiceKind::Fall,
                                   WorldVoiceKind::Surf};
  const u32 counts[3] = {config_.streams, config_.falls, config_.surfs};
  const u32 n = static_cast<u32>(water_.size());
  for (u32 kind = 0; kind < 3; ++kind) {
    const u32 want = counts[kind] < k_max_water_voices ? counts[kind] : k_max_water_voices;
    u64(&next)[k_max_water_voices] = next_water_[kind];
    for (u64& k : next)
      k = 0;
    for (u32 slot = 0; slot < want; ++slot) {
      f64 best = 0.0;
      u32 best_i = ~0u;
      for (u32 i = 0; i < n; ++i) {
        const WaterSource& s = water_[i];
        if (s.kind != kinds[kind]) continue;
        bool taken = false;
        for (u32 j = 0; j < slot; ++j)
          taken = taken || next[j] == s.key;
        if (taken) continue;
        f64 level = s.total * s.rank;  // 1 but for a joined line of surf (S128)
        for (u32 j = 0; j < want; ++j)
          if (snap_.water[kind][j] == s.key) level *= 2.0;  // 3 dB
        if (level > best) {
          best = level;
          best_i = i;
        }
      }
      next[slot] = best_i != ~0u ? water_[best_i].key : 0u;
      next_water_index_[kind][slot] = best_i;
      if (best_i != ~0u) add_water_to_bed(water_[best_i], listener, -1.0);
    }
  }
}

void WorldField::apply_water() noexcept {
  // A voice whose source is still chosen keeps it; the others go quiet, then take the new ones.
  const u32 counts[3] = {config_.streams, config_.falls, config_.surfs};
  u32 first = water_first_;
  for (u32 kind = 0; kind < 3; ++kind) {
    const u32 want = counts[kind] < k_max_water_voices ? counts[kind] : k_max_water_voices;
    const u64(&next)[k_max_water_voices] = next_water_[kind];
    for (u32 slot = 0; slot < want; ++slot) {
      Voice& v = voices_[first + slot];
      bool kept = false;
      for (u32 j = 0; j < want && !kept; ++j)
        kept = next[j] != 0 && next[j] == v.key;
      if (!kept && v.key != 0) {
        silence(v);
        v.key = 0;
      }
    }
    for (u32 j = 0; j < want; ++j) {
      if (next[j] == 0) continue;
      u32 at = ~0u;
      for (u32 slot = 0; slot < want && at == ~0u; ++slot)
        at = voices_[first + slot].key == next[j] ? slot : ~0u;
      for (u32 slot = 0; slot < want && at == ~0u; ++slot) {
        if (voices_[first + slot].key == 0) {
          voices_[first + slot].key = next[j];
          voices_[first + slot].has_sent = false;
          WaterVoice& w = water_voices_[first + slot - water_first_];
          w.next_bubble_s = -1.0;
          w.rng = static_cast<u32>(next[j] ^ (next[j] >> 32)) | 1u;
          at = slot;
        }
      }
      if (at == ~0u) continue;
      water_voices_[first + at - water_first_].source = water_[next_water_index_[kind][j]];
    }
    first += counts[kind];
  }
}

void WorldField::tick_water(const WorldPos& frame, bool frame_moved) noexcept {
  (void)frame;
  const f64 clock = static_cast<f64>(gfx::water_clock(wind_.world_time_s));
  for (u32 i = water_first_; i < voices_.size(); ++i) {
    Voice& v = voices_[i];
    for (f64& p : v.bands)
      p = 0.0;
    v.tone_hz = 0.0;
    if (v.key == 0) continue;
    const WaterSource& s = water_voices_[i - water_first_].source;
    f64 scale = 1.0 - s.trickle;  // a trickle's share is its bubbles'
    if (s.kind == WorldVoiceKind::Surf && s.period_s > 0.0) {
      // The wave as it breaks here: its phase at the water's clock, the crest at 0.
      f64 phi = (clock - s.arrival_s) / s.period_s;
      phi -= std::floor(phi);
      f64 e = 0.0;
      if (s.phase_spread > 0.0) {
        // A stretch of shore (S128): crests arriving evenly over this share of the period, so the
        // envelope's mean over that window about the phase; over a whole period, its mean.
        const f64 half = 0.5 * s.phase_spread;
        e = (envelope_sum(phi + half, surf_shape_mean_) -
             envelope_sum(phi - half, surf_shape_mean_)) /
            s.phase_spread;
      } else {
        e = phi >= 1.0 - k_surf_rise ? (phi - (1.0 - k_surf_rise)) / k_surf_rise
                                     : std::exp(-phi / k_surf_decay);
      }
      scale = e / surf_shape_mean_;
    }
    for (u32 b = 0; b < 8; ++b)
      v.bands[b] = s.band[b] * scale;
    v.info.wind_m_s = 0.0f;
    const f64 mx = s.at.x - v.at.x, my = s.at.y - v.at.y, mz = s.at.z - v.at.z;
    const bool moved = mx * mx + my * my + mz * mz > 1.0;
    v.at = s.at;
    v.spread = s.spread;
    v.needs_place = v.needs_place || moved || frame_moved;
  }
}

void WorldField::account_levels() noexcept {
  // After the hold: each voice's bands as described this tick (a trickle's bubbles in its level),
  // the beds' water share scaled by the hold's factor.
  const f64 held = std::pow(10.0, static_cast<f64>(stats_.held_db) / 10.0);
  f64 p[k_level_kinds] = {};
  for (u32 i = 0; i < voices_.size(); ++i) {
    const Voice& v = voices_[i];
    f64 sum = 0.0;
    for (const f64 b : v.bands)
      sum += b;
    switch (v.kind) {
      case WorldVoiceKind::Crown: p[0] += sum; break;
      case WorldVoiceKind::Bed: {
        p[1] += sum;
        if (sum > 0.0) {
          const Bed& b = beds_[i - config_.crowns];
          for (const f64 w : b.water)
            p[2] += w > 0.0 ? w * held : 0.0;
        }
        break;
      }
      case WorldVoiceKind::EarLeft:
      case WorldVoiceKind::EarRight: p[3] += sum; break;
      case WorldVoiceKind::Stream:
      case WorldVoiceKind::Fall:
      case WorldVoiceKind::Surf: {
        const WaterSource& s = water_voices_[i - water_first_].source;
        const bool heard =
            v.key != 0 && (config_.solo == 0 || config_.solo == static_cast<u32>(v.kind) - 1u);
        const f64 bubbles = heard ? s.total * s.trickle : 0.0;
        p[4 + static_cast<u32>(v.kind) - static_cast<u32>(WorldVoiceKind::Stream)] += sum + bubbles;
        break;
      }
      default: break;
    }
  }
  for (u32 k = 0; k < k_level_kinds; ++k)
    level_sum_[k] += p[k];
  ++level_ticks_;
  const f64 wind = p[0] + p[3] + (p[1] - p[2] > 0.0 ? p[1] - p[2] : 0.0);
  if (p[4] + p[5] > wind) ++water_over_wind_;
}

f64 WorldField::mean_level_db(u32 kind) const noexcept {
  if (kind >= k_level_kinds || level_ticks_ == 0) return -1000.0;
  const f64 mean = level_sum_[kind] / static_cast<f64>(level_ticks_);
  return mean > 0.0 ? 10.0 * std::log10(mean) : -1000.0;
}

void WorldField::strike_bubbles(Voice& v, WaterVoice& w, f64 now_s, f64 dt) noexcept {
  const WaterSource& s = w.source;
  if (!(s.trickle > 0.0) || !(s.bubbles_hz > 0.0) || v.voice.is_null()) return;
  if (w.next_bubble_s < 0.0) w.next_bubble_s = now_s;
  // The bubbles' power at the listener before the path, in full scale's units, shared equally.
  f64 before = 0.0;
  for (u32 b = 0; b < 8; ++b)
    before += s.path[b] > 0.0 ? s.band[b] / s.path[b] : 0.0;
  const f64 scale = std::pow(10.0, -config_.reference_db / 10.0);
  const f64 share = s.trickle * before * scale / s.bubbles_hz;  // a bubble's energy a second
  const auto next_u = [&w]() noexcept {
    w.rng ^= w.rng << 13;
    w.rng ^= w.rng >> 17;
    w.rng ^= w.rng << 5;
    return (static_cast<f64>(w.rng >> 8) + 0.5) / 16777216.0;  // (0, 1)
  };
  // Deane and Stokes' two slopes as one distribution of radius over [0.25, 5] mm, drawn by its
  // inverse: n ~ a^(-3/2) under 1 mm (its integral 2 there), a^(-10/3) over it (0.4186).
  const f64 small = 2.0 * (1.0 / std::sqrt(k_bubble_min_mm) - 1.0);
  const f64 large = (1.0 - std::pow(k_bubble_max_mm, -7.0 / 3.0)) * 3.0 / 7.0;
  u32 struck = 0;
  while (w.next_bubble_s <= now_s + dt && struck < 4) {
    const f64 x = next_u() * (small + large);
    const f64 a_mm = x < small ? 1.0 / ((1.0 / std::sqrt(k_bubble_min_mm) - 0.5 * x) *
                                        (1.0 / std::sqrt(k_bubble_min_mm) - 0.5 * x))
                               : std::pow(1.0 - (x - small) * 7.0 / 3.0, -3.0 / 7.0);
    const f64 f = k_minnaert_m_s / (a_mm * 1e-3);
    const f64 damping = 0.043 * f + 0.0014 * f * std::sqrt(f);
    // A ring A r^n sin carries A^2 / (2 (1 - r^2)) ~ A^2 fs / (4 d) in its samples: so a bubble of
    // `share` x fs over a second's samples has A = sqrt(4 d share), and its band's path on it.
    f64 path = 1.0;
    {
      f64 o = f > 62.5 ? std::log2(f / 62.5) : 0.0;
      o = o < 7.0 ? o : 7.0;
      const u32 i = static_cast<u32>(o);
      const f64 t = o - static_cast<f64>(i);
      path = i >= 7 ? s.path[7] : s.path[i] * (1.0 - t) + s.path[i + 1] * t;
    }
    const f64 amp = std::sqrt(4.0 * damping * share * path);
    if (mixer_->strike_noise(
            v.voice, audio::noise_strike(w.resonator, static_cast<f32>(f),
                                         static_cast<f32>(damping), static_cast<f32>(amp)))) {
      ++stats_.commands;
      ++stats_.bubbles;
    }
    w.resonator = (w.resonator + 1u) % audio::k_noise_resonators;
    w.next_bubble_s += -std::log(next_u()) / s.bubbles_hz;
    ++struck;
  }
  if (w.next_bubble_s < now_s) w.next_bubble_s = now_s;  // a backlog is not struck all at once
}

}  // namespace engine::world_sound
