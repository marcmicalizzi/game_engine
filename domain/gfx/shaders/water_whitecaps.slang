// **Whitecaps and wind streaks on open water** (roadmap W133; docs/subsystems/water.md, "Whitecaps
// and wind streaks"; gfx/water_whitecaps.h, which makes the record and says why each number is what
// it is). White where the wind's own table folds now, and where it folded at two earlier times,
// carried down the wind and fading; from afar the law's cover as one tone. No entry point:
// visibility_resolve.slang includes it in the water modules, after water.slang, whose waves, noise
// and lace it uses. Mirrored in double by domain/gfx/tests/water_reference.h (`whitecaps`).

#ifndef WATER_WHITECAPS_SLANG
#define WATER_WHITECAPS_SLANG 1

// gfx::k_spec_water_whitecaps, set where the scene holds a record (`renderer.water.whitecaps` on at
// its load). False, its default, the driver folds the callers' branch away.
[vk::constant_id(133)] const bool k_water_whitecaps = false;

// Mirrors gfx::WaterWhitecaps (64 bytes).
struct WaterWhitecaps {
  float2 wind;
  float cover;
  float active;
  float left;
  float sigma;
  float excess;
  float grain_m;
  float cap_m;
  float k0;
  float streak;
  float spacing_m;
  float drift_m_s;
  float tone;
  float pad1;
  float pad2;
};
static const uint64_t k_water_whitecaps_offset = 512;  // gfx::k_water_whitecaps_offset

static const float k_whitecap_life_s = 8.0;        // gfx::k_whitecap_life_s
static const float k_whitecap_decay_s = 7.0;       // gfx::k_whitecap_decay_s
static const float k_whitecap_birth_s = 1.0;       // gfx::k_whitecap_birth_s
static const float k_whitecap_last = 0.75;         // gfx::k_whitecap_last
static const uint k_whitecap_echoes = 2u;          // gfx::k_whitecap_echoes
static const float k_whitecap_cell_m = 24.0;       // gfx::k_whitecap_cell_m
static const float k_whitecap_cell_edge = 0.15;    // gfx::k_whitecap_cell_edge
static const float k_whitecap_cell_wander = 0.35;  // gfx::k_whitecap_cell_wander
static const float k_whitecap_streak_depth = 0.5;  // gfx::k_whitecap_streak_depth
static const float k_whitecap_draw_out = 3.0;      // gfx::k_whitecap_draw_out
static const float k_whitecap_edge = 0.3;          // gfx::k_whitecap_edge

// gfx::whitecap_quantile.
float water_whitecap_quantile(float p) {
  const float q = max(min(p, 1.0 - p), 1e-9);
  const float t = sqrt(-2.0 * log(q));
  const float z = t - (2.515517 + t * (0.802853 + t * 0.010328)) /
                          (1.0 + t * (1.432788 + t * (0.189269 + t * 0.001308)));
  return p <= 0.5 ? z : -z;
}

// How much of the pixel's patch is over the fold that leaves `area` of the sea above it: 0 or 1 but
// for the patch's edge, `k_whitecap_edge` of the threshold's e-folding wide each side.
float water_whitecap_over(WaterWhitecaps c, float fold, float area) {
  const float z = water_whitecap_quantile(area);
  const float at = c.sigma * (z + (z * z * z - 3.0 * z) * c.excess);
  const float edge = k_whitecap_edge * c.sigma / max(abs(z), 1.0);
  return clamp((fold - at) / (2.0 * edge) + 0.5, 0.0, 1.0);
}

// **The fold** at body-local p and the clock t: the table's `lift`, the first-order loss of the
// Jacobian, over the waves the record's grain keeps. The table whole, so never the pixel's footprint
// nor the depth's calm: the threshold is for the whole table's distribution.
float water_whitecap_fold(WaterWave* waves, float2 p, float t, float grain, bool capillary) {
  WaterSum sum = (WaterSum)0;
  if (capillary) {
    for (uint i = 0; i < k_water_waves; ++i) water_wave_add<1>(waves[i], p, t, grain, 1.0, 0.0, sum);
  } else {
    for (uint i = 0; i < k_water_waves; ++i) water_wave_add<0>(waves[i], p, t, grain, 1.0, 0.0, sum);
  }
  return sum.lift;
}

// **The streaks' factor on the left foam** at p: 1 in the mean over the sea at every wind, lines
// along the wind `spacing_m` apart that wander over a few spacings, from no lines at 13 m/s to
// `k_whitecap_streak_depth` either way of the mean at 22. `footprint` fades a streak the pixel
// cannot hold into the mean.
float water_wind_streaks(WaterWhitecaps c, float2 p, float footprint) {
  if (!(c.streak > 0.0)) return 1.0;
  const float2 q = float2(dot(float2(-c.wind.y, c.wind.x), p), dot(c.wind, p)) / c.spacing_m;
  const float wander = 1.2 * water_value_noise(float2(q.x * 0.35, q.y * 0.12) + float2(4.7, 8.3));
  const float keep =
      footprint > 0.0 ? clamp(c.spacing_m / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
  return 1.0 + k_whitecap_streak_depth * c.streak * keep * sin(k_water_two_pi * (q.x + wander));
}

// A patch's age in its life at the clock t, its cell's phase in [0, 1). A life divides the clock's
// period, so an age runs on across the wrap; it goes back to 0 only at a life's end, where the
// patch is nothing.
float water_whitecap_age(float t, float phase) {
  return k_whitecap_life_s * frac(t / k_whitecap_life_s - phase);
}
// gfx::whitecap_presence.
float water_whitecap_presence(float age) {
  return smoothstep(0.0, k_whitecap_birth_s, age) *
         (1.0 - smoothstep(k_whitecap_last * k_whitecap_life_s, k_whitecap_life_s, age));
}

// **The foam left behind** at p: two echoes, each a lattice of wandering cells, the second's cells
// over the first's corners. A cell's patches are the fold as it stood at one earlier time, `age`
// ago, moved down the wind by the drift and drawn out along it about the cell's middle as they age;
// the crest that left them has gone on. One time a cell, and not one lag for the whole sea: a
// constant lag would carry the patch along behind its crest, and one time for the whole sea would
// have all its foam come and go together. A cell's patches thin to nothing over its edge, so no
// edge shows.
float water_whitecap_left(WaterWhitecaps c, WaterWave* waves, bool capillary, float2 p, float t,
                          float footprint) {
  const float streaks = water_wind_streaks(c, p, footprint);
  const float2 wide = p / (1.7 * k_whitecap_cell_m);
  const float2 wander = k_whitecap_cell_wander * (float2(water_value_noise(wide + float2(2.3, 6.1)),
                                                         water_value_noise(wide + float2(9.4, 1.7))) -
                                                  0.5);
  float white = 0.0;
  for (uint j = 0; j < k_whitecap_echoes; ++j) {
    const float shift = 0.5 * float(j);
    const float2 u = p / k_whitecap_cell_m + shift + wander;
    const float2 cell = floor(u);
    const float2 inside = min(u - cell, 1.0 - (u - cell));
    const float2 edge = smoothstep(float2(0.0), float2(k_whitecap_cell_edge), inside);
    const float area = min(c.left * streaks * edge.x * edge.y, 0.98);
    if (!(area > 1e-6)) continue;
    const uint h = water_envelope_hash(uint(int(cell.x)), uint(int(cell.y)), 0x57c1u + j);
    const float age = water_whitecap_age(t, float(h >> 8) * (1.0 / 16777216.0));
    const float presence = water_whitecap_presence(age);
    if (!(presence > 0.0)) continue;
    const float2 middle = (cell + 0.5 - shift) * k_whitecap_cell_m;
    float2 q = p - middle - c.wind * (c.drift_m_s * age);
    const float drawn = 1.0 + (k_whitecap_draw_out - 1.0) * c.streak * (age / k_whitecap_life_s);
    q -= c.wind * (dot(c.wind, q) * (1.0 - 1.0 / drawn));
    q += middle;
    const float over = water_whitecap_over(
        c, water_whitecap_fold(waves, q, t - age, c.grain_m, capillary), area);
    if (!(over > 0.0)) continue;
    // The shore's lace, its holes drawn out along the wind with the streaks.
    const float lace = water_lace(q, c.wind, 0.0, 1.0 + 1.5 * c.streak,
                                  clamp(0.25 * c.cap_m, 0.15, 1.2), h & 0xfffu,
                                  exp(-age / k_whitecap_decay_s), footprint);
    white += presence * over * lace;
  }
  return min(white, 1.0);
}

// **An open sea's white at body-local p**, `depth` metres of still water under it: 0 to 1, laid by
// `water_foam_over` with the shore's. The pixel's footprint decides first: past half a cap's chord
// it takes the cover's mean white itself (gfx::whitecap_mean_of), in its streaks, and sums no wave.
// Offshore only, by the weight the table takes against the shore's train (`water_offshore_weight`),
// from the wind sea's own peak in the record, so the mesh and the plane past its outline weigh it
// alike. **Never on a live body's surface** (ADR-0080, decision 6), nor a channel's: such a body
// carries no record, and its bit is refused here whatever the table holds.
float water_whitecaps(uint64_t materials, uint index, uint flags, float2 p, float t,
                      float footprint, float depth) {
  const uint both = k_material_water_open | k_material_water_spectrum;
  const uint never = k_material_water_live | k_material_water_channel;
  if ((flags & (both | never)) != both) return 0.0;
  WaterWave* waves = water_waves(materials, index);
  const uint64_t table = materials + uint64_t(index + 2u) * uint64_t(k_resolve_material_bytes);
  const WaterWhitecaps c = ((WaterWhitecaps*)(table + k_water_whitecaps_offset))[0];
  if (!(c.cover > 0.0)) return 0.0;
  float unused;
  const float offshore = water_offshore_weight(c.k0, depth, unused);
  if (!(offshore > 0.0)) return 0.0;
  const float keep = footprint > 0.0 ? clamp(c.cap_m / (2.0 * footprint) - 1.0, 0.0, 1.0) : 1.0;
  float white = 0.0;
  if (keep < 1.0) {
    const float streaks = water_wind_streaks(c, p, footprint);
    white = (1.0 - keep) *
            clamp(c.active + (c.cover - c.active) * c.tone * streaks, 0.0, 1.0);
  }
  if (keep > 0.0) {
    const bool capillary = (flags & k_material_water_capillary) != 0;
    const float now = water_whitecap_over(
        c, water_whitecap_fold(waves, p, t, c.grain_m, capillary), c.active);
    const float left = water_whitecap_left(c, waves, capillary, p, t, footprint);
    white += keep * (1.0 - (1.0 - now) * (1.0 - left));
  }
  return offshore * white;
}

#endif  // WATER_WHITECAPS_SLANG
