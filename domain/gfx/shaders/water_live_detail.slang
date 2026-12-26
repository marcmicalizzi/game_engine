// **A live body's flow, drawn on its surface** (roadmap R274, 2026-12-22; docs/water-shading.md,
// "The flow's own surface"; behind `renderer.water.live_detail`, off: `k_water_live_detail`).
// Included by water.slang at its end, over its noise (`water_channel_noise`) and its live flow
// (`water_live_flow`, `water_live_total`). Mirrored in double by
// domain/gfx/tests/water_live_detail_reference.h, name for name: change one and the other.
//
// Two patterns, both slopes of the surface and neither a height the mesh stands on:
//  - **carried**: noise sampled where the water was, moving with the surface at the state's
//    velocity (two copies of a flow map, half a cycle apart);
//  - **standing**: noise fixed to the bed, its wavelength the wave whose speed against the flow is
//    the flow's own. Nothing about it reads the clock.
//
// **One budget.** `water_live_total` is the slope variance the flow has. A part of it is drawn here
// and that part is subtracted from the lobe's, so lobe + drawn is the law's at every pixel,
// distance and speed; what a pixel is too wide to hold goes back to the lobe.
//
// **Nothing at no speed**: the total is exactly 0 there, and the function returns before a lookup,
// so still water keeps the state's own slope and lobe bit for bit.

// ---- the noise's own numbers ---------------------------------------------------------------------
// The mean square of `water_channel_noise`'s gradient, per cell squared, worked out and not
// measured. Its corners' gradients are independent unit vectors, so with W(x) = 1 - (6x^5 - 15x^4 +
// 10x^3) and all integrals over [0, 1]: 4 (int (xW')^2 int W^2 + int W'^2 int x^2 W^2)
// = 4 (0.389610 x 0.391775 + 1.428571 x 0.029693).
static const float k_live_noise_grad2 = 0.780230;
// Its root mean square wavenumber, radians a cell: that over the value's mean square,
// 4 int W^2 int x^2 W^2 = 0.046531. A wavelength of 1.53 cells.
static const float k_live_noise_wavenumber = 4.0949;
// What a pixel as wide as a cell would blur of the **slope's** variance, to second order: a twelfth
// of the slope's own mean square wavenumber, its gradient's mean square over it, 19.9210 / 0.780230
// = 25.533 (the height's is 4.0949^2 = 16.768 and would leave the lobe short). With V = xW:
// 4 (int V''^2 int W^2 + 2 int V'^2 int W'^2 + int V^2 int W''^2)
// = 4 (8.571429 x 0.391775 + 2 x 0.389610 x 1.428571 + 0.029693 x 17.142857).
static const float k_live_noise_blur = 2.1277;

// ---- how much is drawn: the engine's own choices, of no source -----------------------------------
// Under this variance (a rms slope of 0.0003) nothing is drawn, and all of it at twice it: by
// W365's law the surface at about 4 cm/s, the few centimetres a second a pool is glass under.
static const float k_live_detail_flat = 1.0e-7;
// Water thinner than 5 mm draws none, 20 mm all of it: a film's surface is its bed's and the
// waterline's edge stays the state's own.
static const float k_live_detail_film_m = 0.005;
static const float k_live_detail_whole_m = 0.020;
// The steepest rms slope drawn, the baked channel's standing waves' (`k_channel_wave_steepness`).
// Past it (a mean Froude number of about 1.4 up) the rest stays the lobe's: broken water is a blur,
// and its foam is W193's.
static const float k_live_detail_steepest = k_channel_wave_steepness;

// ---- the standing part ---------------------------------------------------------------------------
// Its share of the **slope's** variance: 0.75 of it is at the stationary wave's wavenumber by the
// spectrum of Dolcetti and Krynkin 2017 (0.68 and 0.81 for its two exponents; their 81 and 87 % are
// the height's), and 0.63 of that has its crests within 30 degrees of square to the flow by their
// spread (docs/experiments/live-water-surface-grounding.md, "What R274 draws of it"). Drawing those
// as standing and the rest as carried, and the 30 degrees, are the engine's own.
static const float k_live_standing_share = 0.47;
// The wave stands on 0.95 of the surface's speed: this project's arithmetic, the speed at which the
// relation below gives the flume runs' own wavenumbers (0.91 to 0.97 by run, mean 0.946).
static const float k_live_standing_speed = 0.95;
// Water's surface tension over its density, m^3/s^2 (the baked channel's).
static const float k_live_standing_tension = k_channel_tension;
// No gravity wave stands past the critical flow: g h over the speed squared is held at 1/0.9 and
// over, which holds the wave at 10.8 depths long there. The engine's own.
static const float k_live_standing_longest = 1.0 / 0.9;
// 0.8 of the standing slope's variance is along the wave's own normal, 0.2 along its crest: crests
// a few wavelengths long and not ridges. The engine's own.
static const float k_live_standing_across = 0.8;
// Past the mean's critical flow the crests turn to two crossing sets of oblique fronts, the second
// coming in over this much Froude number. The engine's own.
static const float k_live_front_band = 0.2;

// ---- the carried part ----------------------------------------------------------------------------
// Each copy's cycle, a divisor of the water's 1,024 s clock, so the clock's wrap is no jump.
static const float k_live_carried_cycle_s = 1.0;
// The phase's noise: cells of 12 m and a cycle a unit of it, so neighbouring patches of water reset
// at different times and the surface never pulses as one. Its gradient, 0.074 a metre in the root
// mean square, stretches the pattern by about 0.15 of itself at 2 m/s.
static const float k_live_phase_cell_m = 12.0;

// The share of a pattern's variance a pixel `footprint` metres wide can hold, its cells `cell`
// metres: 0 at two pixels a cell and under, whole at four but for what the pixel's own width
// averages away. Rises with the cell throughout, so nothing pops as the eye moves. 1 where there is
// no pixel. **It counts the cells at rest**: a current that shears packs the carried ones closer,
// by about 1 + 0.58 of the shear (1/s) half way through a cycle, and past some 3.4 /s they can fall
// under the pixel at full strength (water-shading.md says what to look for).
float water_live_detail_kept(float cell, float footprint) {
  if (!(footprint > 0.0)) return 1.0;
  const float r = cell / footprint;
  const float band = clamp(0.5 * r - 1.0, 0.0, 1.0);
  return band * band * (1.0 - k_live_noise_blur / max(r * r, 4.0));
}

// **The stationary wave's wavenumber**, radians a metre, on a surface moving at `surface` m/s over
// `depth` metres: the gravity wave whose phase speed is U = 0.95 of it, (g + T k^2) tanh(k h) =
// U^2 k. In deep water that is a quadratic, whose gravity root is k = g / u2 with u2 below; the
// depth then asks x coth(x) = y with x = k h and y = g h / u2, and x = sqrt(y^2 - e^(1 - y)) is its
// inverse within 0.5 % (exact at both ends). The tension is the deep wave's, too much in thin
// water: the crests come out short by 1.6 % at 4 cm, 7 at 2 cm and 18 at 1 cm, where the film's
// ramp draws a third of them. A fixed count of operations: no loop.
float water_live_standing_k(float surface, float depth) {
  const float u = k_live_standing_speed * surface;
  const float square = u * u;
  const float u2 =
      0.5 * (square +
             sqrt(max(square * square - 4.0 * k_water_g * k_live_standing_tension, 0.0)));
  const float y = max(k_water_g * depth / u2, k_live_standing_longest);
  return sqrt(y * y - exp(1.0 - y)) / depth;
}

// How whole the standing waves are, by the surface's speed and Froude number: W365's own ramps
// (`water_live_flume_rms`), none under 0.23 m/s, the slowest wave there is.
float water_live_stands(float surface, float surface_froude) {
  return saturate((surface - k_live_wave_speed) / (k_live_wave_whole_speed - k_live_wave_speed)) *
         saturate((surface_froude - k_live_wave_froude) /
                  (k_live_wave_whole_froude - k_live_wave_froude));
}

// The slope of a crest pattern: noise of cells `cell` metres at the bed's own place `p`, its slope
// drawn out along the wave's normal `n`. Mean square 1.
float2 water_live_crests(float2 p, float cell, float2 n, uint seed) {
  const float2 s = water_channel_noise(p / cell, seed).yz;
  const float2 along = dot(s, n) * n;
  return (along * sqrt(2.0 * k_live_standing_across) +
          (s - along) * sqrt(2.0 * (1.0 - k_live_standing_across))) *
         rsqrt(k_live_noise_grad2);
}

// The standing slope of variance `variance`; `drawn` gains what a pixel holds of it. The wanted
// cell lies between two of a fixed ladder of powers of two, and the variance is shared between
// those two so that both the slope's and the height's mean square, and so the wavenumber, are the
// wanted ones: as the depth or the speed changes the pattern's weights change and no crest moves.
float2 water_live_standing(WaterLiveFlow f, float speed, float2 p, float footprint, float variance,
                           inout float drawn) {
  const float wanted =
      k_live_noise_wavenumber / water_live_standing_k(k_live_surface_factor * speed, f.depth);
  const float rung = floor(log2(wanted));
  const float cell = exp2(rung);
  const float ratio = wanted / cell;
  const float upper = saturate((ratio * ratio - 1.0) / 3.0);
  // The wave's normals: along the flow under the critical flow; past it at acos(1 / Fr) either side
  // of it, so the fronts lie at asin(1 / Fr) to the flow.
  const float2 d = f.velocity / speed;
  const float froude = speed / sqrt(9.81 * f.depth);
  const float c = min(1.0 / froude, 1.0);
  const float s = sqrt(max(1.0 - c * c, 0.0));
  const float2 left = float2(d.x * c - d.y * s, d.x * s + d.y * c);
  const float2 right = float2(d.x * c + d.y * s, d.y * c - d.x * s);
  const float second = 0.5 * saturate((froude - 1.0) / k_live_front_band);
  float2 slope = float2(0.0, 0.0);
  for (uint i = 0; i < 2; ++i) {
    const float l = i == 0 ? cell : 2.0 * cell;
    const float share = i == 0 ? 1.0 - upper : upper;
    const float v = variance * share * water_live_detail_kept(l, footprint);
    if (!(v > 0.0)) continue;
    drawn += v;
    // A rung's seed is its own, so it is the same pattern as the upper of one pair and the lower of
    // the next. Never under 0: the rungs run from millimetres to kilometres.
    const uint seed = 1628u + 7u * uint(int(rung) + int(i) + 32);
    slope += water_live_crests(p, l, left, seed) * sqrt(v * (1.0 - second));
    if (second > 0.0) slope += water_live_crests(p, l, right, seed + 1000u) * sqrt(v * second);
  }
  return slope;
}

// The two copies of the flow map for a surface moving at `surface` m/s, as `water_channel_phases`
// makes them, with the phase moved by the place's own noise and the cycle's number taken round the
// clock's 1,024, so that the clock's wrap is another cycle and not a jump. `norm` keeps the mean
// square of the blend the same through the cycle: the copies are apart by a jump and so
// independent, and without it the variance would fall to half midway.
WaterChannelPhases water_live_phases(float2 surface, float2 p, float time) {
  const float phase = water_channel_noise(p / k_live_phase_cell_m, 274u).x;
  WaterChannelPhases ph;
  for (uint k = 0; k < 2; ++k) {
    const float s = time / k_live_carried_cycle_s + 0.5 * float(k) + phase;
    const float cycle = floor(s);
    const float t = s - cycle;
    const uint h = water_hash2(int2(int(cycle) & 1023, 548 + int(k)));
    const float2 jump = float2(float(h & 0xffffu), float(h >> 16)) * (37.0 / 65536.0);
    ph.offset[k] = surface * (t * k_live_carried_cycle_s) + jump;
    ph.weight[k] = 1.0 - abs(2.0 * t - 1.0);
  }
  ph.norm = rsqrt(ph.weight[0] * ph.weight[0] + ph.weight[1] * ph.weight[1]);
  return ph;
}

// An octave's weight before the three are made to sum to 1: largest where its cells are as long as
// the water is deep, the size of the turbulence's own eddies, falling either side. The shape is the
// engine's own.
float water_live_octave(float cell, float depth) {
  const float x = cell / depth;
  const float v = x / (1.0 + x * x);
  return v * v;
}

// The carried slope of variance `variance`; `drawn` gains what a pixel holds of it. Three octaves
// of cells a grid's cell, a half and a quarter of it: fixed sizes, their weights by the depth, since
// a lattice whose size followed the depth would slide over the water as the depth changed.
float2 water_live_carried_slope(WaterLiveFlow f, float cell_m, float2 p, float time,
                                float footprint, float variance, inout float drawn) {
  const WaterChannelPhases ph = water_live_phases(k_live_surface_factor * f.velocity, p, time);
  const float3 w = float3(water_live_octave(cell_m, f.depth),
                          water_live_octave(0.5 * cell_m, f.depth),
                          water_live_octave(0.25 * cell_m, f.depth));
  const float sum = w.x + w.y + w.z;
  float2 slope = float2(0.0, 0.0);
  float l = cell_m;
  for (uint o = 0; o < 3; ++o) {
    const float v = variance * (w[o] / sum) * water_live_detail_kept(l, footprint);
    if (v > 0.0) {
      drawn += v;
      const float2 lattice = float2(17.31, 41.73) * float(o);
      float2 s = float2(0.0, 0.0);
      for (uint k = 0; k < 2; ++k) {
        const float2 at = (p - ph.offset[k]) / l + lattice;
        s += ph.weight[k] * water_channel_noise(at, 628u + 101u * o).yz;
      }
      slope += s * (ph.norm * sqrt(v / k_live_noise_grad2));
    }
    l *= 0.5;
  }
  return slope;
}

// **The slope to add to the level's own at a point `p` of the body's frame**, d(height)/d(x, z),
// for a pixel `footprint` metres wide at the water's clock. `dropped` comes in as
// `water_live_total` and leaves with what is drawn taken out of it, never under 0.
float2 water_live_detail(WaterLiveFlow f, float cell_m, float2 p, float time, float footprint,
                         inout float dropped) {
  const float total = dropped;
  const float shown = saturate(total / k_live_detail_flat - 1.0) *
                      saturate((f.depth - k_live_detail_film_m) /
                               (k_live_detail_whole_m - k_live_detail_film_m));
  if (!(shown > 0.0)) return float2(0.0, 0.0);
  const float variance = shown * min(total, k_live_detail_steepest * k_live_detail_steepest);
  const float speed = length(f.velocity);  // over 0: the total is
  const float standing =
      k_live_standing_share *
      water_live_stands(k_live_surface_factor * speed,
                        k_live_surface_factor * speed / sqrt(9.81 * f.depth));
  float drawn = 0.0;
  float2 slope = water_live_carried_slope(f, cell_m, p, time, footprint,
                                          variance * (1.0 - standing), drawn);
  if (standing > 0.0)
    slope += water_live_standing(f, speed, p, footprint, variance * standing, drawn);
  dropped = max(total - drawn, 0.0);
  return slope;
}
