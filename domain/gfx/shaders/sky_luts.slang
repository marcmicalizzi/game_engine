// The sky's tables and the frame's sums (docs/subsystems/gfx.md, "The sky"; sky.h, sky.slang):
// seven compute entry points, each pushing the address of the frame's `SkyParams` and a lit
// region's glow (`SkyGlow`, W350: zeros where there is none).
//
//   transmittance_main  once a scene: the transmittance to the top of the air, 256 x 64
//   multiscatter_main   once a scene, after it: Hillaire's Psi_ms, 32 x 32
//   sky_view_main       a frame whose block moved: the sky from the eye, 192 x 108
//   aerial_main         the same frames: the air between the eye and a surface, 64 x 32 x 32 slices
//   sky_frame_main      the same frames, after both: the ambient term's coefficients, the lights at
//                       the eye and the exposure (`SkyFrame`), one workgroup
//   glow_transfer_main  once a scene with a glow: the transfer f_ms by height, 32 rows (W350)
//   glow_main           a frame whose block moved and whose glow is on, before the view and the
//                       aerial passes: the glow's rows for a unit emission (W350)
//
// The first two depend only on the air and the ground's albedo, so the renderer builds them when a
// scene's sky is made; the last three depend on where the sun, the moon and the eye are and on the
// exposure, and are rebuilt from scratch on every frame whose block differs from the one they were
// last built from (R284; systems/renderer sky.h, `take_frame_tables`), which is what lets a day run
// at any rate with no history to go stale.
// domain/gfx/tests/sky_reference.h builds every one of them again in double precision.

#include "sky.slang"

// Mirrors gfx::k_sky_glow_* in sky.h.
static const uint k_sky_glow_transfer_rows = 32;
static const uint k_sky_glow_view_row = 32;
static const uint k_sky_glow_aerial_row = 32 + 108;
static const uint k_sky_glow_reference_row = 32 + 108 + 32 * 32;
static const uint k_sky_glow_threads = 108 + 32 + 1;
static const uint k_sky_glow_azimuths = 8;
static const uint k_sky_glow_zeniths = 4;

// Mirrors gfx::SkyGlow (48 bytes): a lit region's glow this frame, or zeros.
struct SkyGlow {
  float4 color;    // rgb the emitted colour (luminance 1), w the zenith's target, sun units / sr
  float4 disc;     // x radius km, y uplight F, z reflectance G, w the reference height km
  uint64_t table;  // float4[k_sky_glow_reference_row + 1]; 0: no glow
  uint pad0;
  uint pad1;
};

// Mirrors gfx::SkyPush (64 bytes).
struct SkyPush {
  uint64_t params;
  uint64_t pad;
  SkyGlow glow;
};

[[vk::push_constant]] ConstantBuffer<SkyPush> g_push;

// The scale that makes the glow's rows, which `glow_main` builds for a unit emission, the declared
// glow: the target over the luminance the unit emission gives the zenith at the reference height
// (W350; the whole term is linear in the emission). The caller has made sure there is a table.
float sky_glow_scale(SkyGlow glow) {
  float4* rows = (float4*)glow.table;
  const float y = sky_luminance(rows[k_sky_glow_reference_row].rgb);
  return y > 0.0 ? glow.color.w / y : 0.0;
}

// ---- the transmittance ------------------------------------------------------------------------
//
// 256 midpoint steps, not Hillaire's 40: his aerosol is a clean air's (a vertical depth of 0.005),
// and a desert's haze is thirty times that with a scale height of 1.2 km, which a 2.5 km step reads
// at its midpoint as a third of its mean — 3% of the blue light straight up at a turbidity of 2.5
// (sky_tests.cpp). The table is built once a scene, so the steps cost nothing a frame.

static const uint k_sky_transmittance_steps = 256;

[shader("compute")]
[numthreads(8, 8, 1)]
void transmittance_main(uint3 id : SV_DispatchThreadID) {
  SkyParams* sky = (SkyParams*)g_push.params;
  if (id.x >= k_sky_transmittance_width || id.y >= k_sky_transmittance_height) return;
  const float2 uv = (float2(id.xy) + 0.5) /
                    float2(float(k_sky_transmittance_width), float(k_sky_transmittance_height));
  float r;
  float h;
  float mu;
  sky_transmittance_ray(sky, uv, r, h, mu);
  const float bottom = sky->radii.x;
  const float d = sky_distance_to_top(bottom, sky->radii.y, r, h, mu);
  const float dt = d / float(k_sky_transmittance_steps);
  float3 depth = float3(0.0);
  for (uint i = 0; i < k_sky_transmittance_steps; ++i) {
    const float t = (float(i) + 0.5) * dt;
    depth += sky_medium(sky, sky_height_along(bottom, r, h, mu, t)).extinction * dt;
  }
  float4* out = (float4*)sky->transmittance;
  out[id.y * k_sky_transmittance_width + id.x] = float4(exp(-depth), 1.0);
}

// ---- Psi_ms (Hillaire 2020, section 5.5) ------------------------------------------------------
//
// At a height h, with a light of unit illuminance at zenith cosine mu_light: the second order of
// scattering L_2 arriving at the point over the whole sphere, with the ground's reflection, and the
// transfer f_ms — the share of isotropically scattered light the sphere of air round the point sends
// back to it — both with an isotropic phase function over 64 directions of 20 steps. Every higher
// order is then a geometric series, Psi_ms = L_2 / (1 - f_ms).

static const uint k_sky_ms_directions = 8;  // a side: 64 directions
static const uint k_sky_ms_steps = 20;

[shader("compute")]
[numthreads(8, 8, 1)]
void multiscatter_main(uint3 id : SV_DispatchThreadID) {
  SkyParams* sky = (SkyParams*)g_push.params;
  const uint n = k_sky_multiscatter_size;
  if (id.x >= n || id.y >= n) return;
  const float2 uv = (float2(id.xy) + 0.5) / float(n);
  const float mu_light = sky_unit_from_tex(uv.x, float(n)) * 2.0 - 1.0;
  const float bottom = sky->radii.x;
  const float top = sky->radii.y;
  const float h = saturate(sky_unit_from_tex(uv.y, float(n))) * (top - bottom);
  const float r = bottom + h;
  const float3 light = float3(sqrt(max(1.0 - mu_light * mu_light, 0.0)), mu_light, 0.0);
  const float uniform_phase = 1.0 / (4.0 * k_sky_pi);
  float3 l_sum = float3(0.0);
  float3 f_sum = float3(0.0);
  for (uint i = 0; i < k_sky_ms_directions; ++i) {
    for (uint j = 0; j < k_sky_ms_directions; ++j) {
      const float theta = 2.0 * k_sky_pi * (float(i) + 0.5) / float(k_sky_ms_directions);
      const float phi = acos(1.0 - 2.0 * (float(j) + 0.5) / float(k_sky_ms_directions));
      const float3 dir = float3(cos(theta) * sin(phi), cos(phi), sin(theta) * sin(phi));
      const float mu = dir.y;
      const float nu = dot(dir, light);
      const bool ground = sky_hits_ground(bottom, r, h, mu);
      const float t_max = ground ? sky_distance_to_ground(bottom, r, h, mu)
                                 : sky_distance_to_top(bottom, top, r, h, mu);
      const float dt = t_max / float(k_sky_ms_steps);
      float3 radiance = float3(0.0);
      float3 transfer = float3(0.0);
      float3 throughput = float3(1.0);
      for (uint s = 0; s < k_sky_ms_steps; ++s) {
        const float t = (float(s) + 0.5) * dt;
        const float hs = sky_height_along(bottom, r, h, mu, t);
        const float rs = bottom + hs;
        const SkyMedium m = sky_medium(sky, hs);
        const float3 scattering = m.rayleigh + m.mie;
        const float mu_s = (r * mu_light + t * nu) / rs;
        const float3 to_light = sky_transmittance_to_light(sky, rs, hs, mu_s);
        const float3 in_s = to_light * scattering * uniform_phase;
        const float3 absorbed = sky_absorbed(m.extinction * dt) / max(m.extinction, float3(1e-9));
        radiance += throughput * in_s * absorbed;
        transfer += throughput * scattering * absorbed;
        throughput *= exp(-m.extinction * dt);
      }
      if (ground) {
        const float mu_g = (r * mu_light + t_max * nu) / bottom;
        const float3 to_light = sky_transmittance_to_light(sky, bottom, 0.0, mu_g);
        radiance += throughput * to_light * max(mu_g, 0.0) * sky->ground_albedo.rgb / k_sky_pi;
      }
      l_sum += radiance;
      f_sum += transfer;
    }
  }
  const float count = float(k_sky_ms_directions * k_sky_ms_directions);
  // (sum * 4 pi / count) * the isotropic phase 1 / (4 pi): the mean over the sphere.
  const float3 l2 = l_sum / count;
  const float3 fms = f_sum / count;
  float4* out = (float4*)sky->multiscatter;
  out[id.y * n + id.x] = float4(l2 / (float3(1.0) - fms), 1.0);
}

// ---- the sky from the eye ---------------------------------------------------------------------

static const uint k_sky_view_steps = 32;

[shader("compute")]
[numthreads(8, 8, 1)]
void sky_view_main(uint3 id : SV_DispatchThreadID) {
  SkyParams* sky = (SkyParams*)g_push.params;
  if (id.x >= k_sky_view_width || id.y >= k_sky_view_height) return;
  const float2 uv =
      (float2(id.xy) + 0.5) / float2(float(k_sky_view_width), float(k_sky_view_height));
  const float h = sky->camera.w;
  const float bottom = sky->radii.x;
  const float r = bottom + h;
  const float3 dir = sky_view_direction(sky, h, uv);
  const bool ground = sky_hits_ground(bottom, r, h, dir.y);
  const float t_max = ground ? sky_distance_to_ground(bottom, r, h, dir.y)
                             : sky_distance_to_top(bottom, sky->radii.y, r, h, dir.y);
  float3 radiance = float3(0.0);
  float3 throughput = float3(1.0);
  sky_march(sky, r, h, dir, t_max, k_sky_view_steps, radiance, throughput);
  // Below the horizon the ray meets the planet's ground, which reflects the sun and the moon that
  // reach it: the albedo over pi times the illuminance on it.
  if (ground) {
    const float mu_sun = (r * sky->sun.y + t_max * dot(dir, sky->sun.xyz)) / bottom;
    float3 lit = sky->sun_illuminance.rgb * sky_transmittance_to_light(sky, bottom, 0.0, mu_sun) *
                 max(mu_sun, 0.0);
    if ((sky->flags & k_sky_moon) != 0u) {
      const float mu_moon = (r * sky->moon.y + t_max * dot(dir, sky->moon.xyz)) / bottom;
      lit += sky->moon_illuminance.rgb * sky_transmittance_to_light(sky, bottom, 0.0, mu_moon) *
             max(mu_moon, 0.0);
    }
    radiance += throughput * lit * sky->ground_albedo.rgb / k_sky_pi;
  }
  // A lit region's glow (W350): the row of this texel's elevation, the same at every azimuth.
  if (g_push.glow.table != 0) {
    float4* rows = (float4*)g_push.glow.table;
    radiance += rows[k_sky_glow_view_row + id.y].rgb * sky_glow_scale(g_push.glow);
  }
  float4* out = (float4*)sky->sky_view;
  out[id.y * k_sky_view_width + id.x] = float4(radiance, 1.0);
}

// ---- the air between the eye and a surface ------------------------------------------------------
//
// The sky-view table's parameterization with a third axis: one thread per direction marches out to
// `k_sky_aerial_distance_km` and writes, at the end of every slice, what the air so far has added
// (rgb) and the mean of what it has kept (a). It does not stop at the planet's ground: a surface is
// what ends a ray here, and a surface a little below the world's zero (a basin) still gets its air.

static const uint k_sky_aerial_substeps = 2;

[shader("compute")]
[numthreads(8, 8, 1)]
void aerial_main(uint3 id : SV_DispatchThreadID) {
  SkyParams* sky = (SkyParams*)g_push.params;
  if (id.x >= k_sky_aerial_width || id.y >= k_sky_aerial_height) return;
  const float2 uv =
      (float2(id.xy) + 0.5) / float2(float(k_sky_aerial_width), float(k_sky_aerial_height));
  const float h0 = sky->camera.w;
  const float bottom = sky->radii.x;
  const float r0 = bottom + h0;
  const float3 dir = sky_view_direction(sky, h0, uv);
  const float mu = dir.y;
  const float3 sun = sky->sun.xyz;
  const float3 moon = sky->moon.xyz;
  const bool moon_on = (sky->flags & k_sky_moon) != 0u;
  const float nu_sun = dot(dir, sun);
  const float nu_moon = dot(dir, moon);
  float3 radiance = float3(0.0);
  float3 throughput = float3(1.0);
  float t_prev = 0.0;
  float4* out = (float4*)sky->aerial;
  const uint plane = k_sky_aerial_width * k_sky_aerial_height;
  // A lit region's glow (W350): the slice's row of this texel's elevation, added at each write.
  const bool glow = g_push.glow.table != 0;
  const float glow_scale = glow ? sky_glow_scale(g_push.glow) : 0.0;
  for (uint k = 1; k <= k_sky_aerial_depth; ++k) {
    const float f = float(k) / float(k_sky_aerial_depth);
    const float t_end = k_sky_aerial_distance_km * f * f;
    const float dt = (t_end - t_prev) / float(k_sky_aerial_substeps);
    for (uint s = 0; s < k_sky_aerial_substeps; ++s) {
      const float t = t_prev + (float(s) + 0.5) * dt;
      const float h = sky_height_along(bottom, r0, h0, mu, t);
      const float r = bottom + max(h, 0.0);
      const float hc = max(h, 0.0);
      const SkyMedium m = sky_medium(sky, hc);
      float3 in_s = sky_light_scattering(sky, m, r, hc, (r0 * sun.y + t * nu_sun) / r, nu_sun,
                                         sky->sun_illuminance.rgb);
      if (moon_on) {
        in_s += sky_light_scattering(sky, m, r, hc, (r0 * moon.y + t * nu_moon) / r, nu_moon,
                                     sky->moon_illuminance.rgb);
      }
      radiance += throughput * in_s * sky_absorbed(m.extinction * dt) /
                  max(m.extinction, float3(1e-9));
      throughput *= exp(-m.extinction * dt);
    }
    t_prev = t_end;
    if (glow) {
      float4* rows = (float4*)g_push.glow.table;
      const float3 lit = rows[k_sky_glow_aerial_row + (k - 1) * k_sky_aerial_height + id.y].rgb;
      out[(k - 1) * plane + id.y * k_sky_aerial_width + id.x] =
          float4(radiance + lit * glow_scale, (throughput.x + throughput.y + throughput.z) / 3.0);
    } else {
      out[(k - 1) * plane + id.y * k_sky_aerial_width + id.x] =
          float4(radiance, (throughput.x + throughput.y + throughput.z) / 3.0);
    }
  }
}

// ---- the frame's sums: the ambient term, the lights at the eye, the exposure --------------------
//
// One workgroup. The upper hemisphere, `k_sky_sh_rows` rows of zenith angle by twice as many of
// azimuth at their midpoints, is read out of the sky-view table (plus the night's glow) and projected
// on the nine harmonics, and the level irradiance it gives is summed beside them. Then one thread
// finishes: the sun's and the moon's light at the eye through the air, the ground's radiance — its
// albedo over pi times the sun, the moon and the sky on a level surface, uniform below the horizon as
// the stand-in's was — added as the lower hemisphere's own two nonzero coefficients, the whole
// convolved with the cosine lobe (Ramamoorthi and Hanrahan: pi, 2 pi / 3, pi / 4, over pi), and the
// exposure metered from the sun's and the moon's light on a level surface and pi times the sky's
// mean radiance.

static const uint k_sky_sh_rows = 32;
static const uint k_sky_frame_threads = 256;
// The frame's sums: the nine harmonics, then the level irradiance.
static const uint k_sky_frame_sums = 10;
static const uint k_sky_frame_words = 3 * k_sky_frame_sums;
static const uint k_sky_frame_half = k_sky_frame_threads / 2;

// **The ten sums in one tree** (R284; renderer.md, "The sky's tables follow their inputs"). Each
// sum used to be a tree of its own, ten barriers each: a hundred in one workgroup. They are one
// tree now, a slot a thread of the lower half and a word of a sum a row (word-major, so a step's
// threads touch consecutive words). Its shape is the one each sum had: the upper half's values
// added to the lower half's, then strides 64 down to 1, so every sum adds the same values in the
// same order and the table is the same bits, at nine barriers. The upper half writes its values and
// the lower half adds its own from its registers, which is the first step without its 128 slots:
// 15,360 bytes of shared memory.
groupshared float g_sky_part[k_sky_frame_words * k_sky_frame_half];

float sky_part(uint word, uint slot) { return g_sky_part[word * k_sky_frame_half + slot]; }

void sky_part_set(uint word, uint slot, float value) {
  g_sky_part[word * k_sky_frame_half + slot] = value;
}

// Thread 0's `sums` become the workgroup's totals; every other thread's are left as they were.
void sky_group_sums(uint thread, inout float3 sums[k_sky_frame_sums]) {
  if (thread >= k_sky_frame_half) {
    const uint slot = thread - k_sky_frame_half;
    for (uint c = 0; c < k_sky_frame_sums; ++c) {
      sky_part_set(3 * c, slot, sums[c].x);
      sky_part_set(3 * c + 1, slot, sums[c].y);
      sky_part_set(3 * c + 2, slot, sums[c].z);
    }
  }
  GroupMemoryBarrierWithGroupSync();
  if (thread < k_sky_frame_half) {
    for (uint c = 0; c < k_sky_frame_sums; ++c) {
      sky_part_set(3 * c, thread, sums[c].x + sky_part(3 * c, thread));
      sky_part_set(3 * c + 1, thread, sums[c].y + sky_part(3 * c + 1, thread));
      sky_part_set(3 * c + 2, thread, sums[c].z + sky_part(3 * c + 2, thread));
    }
  }
  GroupMemoryBarrierWithGroupSync();
  for (uint stride = k_sky_frame_half / 2; stride > 0; stride >>= 1) {
    if (thread < stride) {
      for (uint w = 0; w < k_sky_frame_words; ++w) {
        sky_part_set(w, thread, sky_part(w, thread) + sky_part(w, thread + stride));
      }
    }
    GroupMemoryBarrierWithGroupSync();
  }
  if (thread == 0) {
    for (uint c = 0; c < k_sky_frame_sums; ++c) {
      sums[c] = float3(sky_part(3 * c, 0), sky_part(3 * c + 1, 0), sky_part(3 * c + 2, 0));
    }
  }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void sky_frame_main(uint3 thread_id : SV_GroupThreadID) {
  SkyParams* sky = (SkyParams*)g_push.params;
  const uint thread = thread_id.x;
  const uint rows = k_sky_sh_rows;
  const uint cols = 2 * k_sky_sh_rows;
  const float d_theta = 0.5 * k_sky_pi / float(rows);
  const float d_phi = 2.0 * k_sky_pi / float(cols);
  float3 sh[9];
  for (uint c = 0; c < 9; ++c) sh[c] = float3(0.0);
  float3 level = float3(0.0);
  for (uint k = thread; k < rows * cols; k += k_sky_frame_threads) {
    const uint row = k / cols;
    const uint col = k - row * cols;
    const float theta = (float(row) + 0.5) * d_theta;
    const float phi = (float(col) + 0.5) * d_phi;
    const float s = sin(theta);
    const float3 dir = float3(s * cos(phi), cos(theta), s * sin(phi));
    const float3 radiance = sky_view_radiance(sky, dir) + sky->night.rgb;
    const float d_omega = s * d_theta * d_phi;
    float basis[9];
    sky_sh_basis(dir, basis);
    for (uint c = 0; c < 9; ++c) sh[c] += radiance * (basis[c] * d_omega);
    level += radiance * (dir.y * d_omega);
  }
  float3 sums[k_sky_frame_sums];
  for (uint c = 0; c < 9; ++c) sums[c] = sh[c];
  sums[9] = level;
  sky_group_sums(thread, sums);
  if (thread != 0) return;
  for (uint c = 0; c < 9; ++c) sh[c] = sums[c];
  level = sums[9];
  // The sky's mean radiance over its hemisphere, times pi: what a level surface would get from it if
  // every part of the sky counted as much as the zenith. The first harmonic is 0.282095 of the
  // integral, and pi / (2 pi) of the integral is half of it.
  const float3 dome = sh[0] / (2.0 * 0.282095);

  const float h = sky->camera.w;
  const float r = sky->radii.x + h;
  const float3 sun_ground = sky->sun_illuminance.rgb * sky_transmittance_to_light(sky, r, h, sky->sun.y);
  float3 moon_ground = float3(0.0);
  if ((sky->flags & k_sky_moon) != 0u) {
    moon_ground = sky->moon_illuminance.rgb * sky_transmittance_to_light(sky, r, h, sky->moon.y);
  }
  const float3 lit = sun_ground * max(sky->sun.y, 0.0) + moon_ground * max(sky->moon.y, 0.0);
  const float3 ground = sky->local_albedo.rgb * (lit + level) / k_sky_pi;
  // The uniform lower hemisphere's projection: Y_0 over it is 0.282095 * 2 pi, Y_1 (the up axis)
  // 0.488603 * -pi, and every other harmonic nothing.
  sh[0] += ground * (0.282095 * 2.0 * k_sky_pi);
  sh[1] += ground * (-0.488603 * k_sky_pi);
  SkyFrame* frame = (SkyFrame*)sky->frame;
  for (uint c = 0; c < 9; ++c) {
    const float band = c == 0 ? 1.0 : (c < 4 ? 2.0 / 3.0 : 0.25);
    frame->sh[c] = float4(sh[c] * band, 0.0);
  }
  frame->ground = float4(ground, 0.0);
  frame->sun_ground = float4(sun_ground, sky->sun.y);
  frame->moon_ground = float4(moon_ground, sky->moon.y);
  // **The meter** (sky.h, "the exposure rule"): the sun's and the moon's light on a level surface,
  // and the sky's mean over its dome rather than its light on a level surface, which weighs the
  // horizon by its cosine — a dusk whose glow is all at the horizon would read dark on a level
  // meter and be exposed until the glow and the sand it lights were white.
  const float lux = 128000.0 * sky_luminance(lit + dome);
  const float ev = sky->exposure.x >= 0.5
                       ? sky->exposure.y
                       : sky_exposure_ev100(lux, sky->exposure.y, sky->exposure.z, sky->exposure.w);
  frame->exposure =
      float4(128000.0 * k_sky_pi / (2.5 * exp2(ev)), ev, lux, 128000.0 * sky_luminance(dome));
}

// ---- a lit region's glow (W350; gfx.md, "A city's glow in the tables") --------------------------
//
// The air over a lit city scattering the light its ground sends up
// (docs/experiments/city-sky-glow-grounding.md). The ground is a disc of radius `disc.x` round the
// eye's foot, every point of it sending up Garstang's emission function for a unit luminous
// emittance:
//
//   L(theta) = G (1 - F) / pi + 0.554 F theta^4 / (2 pi cos theta)
//
// the light reflected by a Lambertian ground of reflectance G and the light the fittings send
// straight up, which rises as theta^4 towards the horizon (0.554 is what makes F the share of the
// flux sent up). A point of the air receives that light from every direction in which its downward
// look meets the disc, carried by the transmittance table, and scatters it towards the eye with the
// air's own phase functions; every order past the first follows Hillaire's series, the light the
// point receives on average times f_ms / (1 - f_ms). The world is flat for the disc (a point's foot
// is its distance along the ray times the ray's horizontal part), as it is for the eye.

// The transfer f_ms at a height: what the air round a point sends back to it of the light it
// scatters isotropically, `multiscatter_main`'s transfer sum. The transfer of a sphere of air does
// not depend on a direction's azimuth, so its 8 zenith bands of 20 steps, each once: the mean of
// its 64 directions. Once a scene with a glow, `k_sky_glow_transfer_rows` heights in Psi_ms's
// height parameterization.
[shader("compute")]
[numthreads(32, 1, 1)]
void glow_transfer_main(uint3 id : SV_DispatchThreadID) {
  SkyParams* sky = (SkyParams*)g_push.params;
  const uint n = k_sky_glow_transfer_rows;
  if (id.x >= n || g_push.glow.table == 0) return;
  const float bottom = sky->radii.x;
  const float top = sky->radii.y;
  const float h =
      saturate(sky_unit_from_tex((float(id.x) + 0.5) / float(n), float(n))) * (top - bottom);
  const float r = bottom + h;
  float3 f_sum = float3(0.0);
  for (uint j = 0; j < k_sky_ms_directions; ++j) {
    const float mu = 1.0 - 2.0 * (float(j) + 0.5) / float(k_sky_ms_directions);
    const bool ground = sky_hits_ground(bottom, r, h, mu);
    const float t_max = ground ? sky_distance_to_ground(bottom, r, h, mu)
                               : sky_distance_to_top(bottom, top, r, h, mu);
    const float dt = t_max / float(k_sky_ms_steps);
    float3 throughput = float3(1.0);
    for (uint s = 0; s < k_sky_ms_steps; ++s) {
      const float t = (float(s) + 0.5) * dt;
      const SkyMedium m = sky_medium(sky, sky_height_along(bottom, r, h, mu, t));
      const float3 absorbed = sky_absorbed(m.extinction * dt) / max(m.extinction, float3(1e-9));
      f_sum += throughput * (m.rayleigh + m.mie) * absorbed;
      throughput *= exp(-m.extinction * dt);
    }
  }
  float4* out = (float4*)g_push.glow.table;
  out[id.x] = float4(f_sum / float(k_sky_ms_directions), 1.0);
}

// The transfer at height h, linear between the column's rows.
float3 sky_glow_transfer(SkyParams* sky, SkyGlow glow, float h) {
  const float n = float(k_sky_glow_transfer_rows);
  const float v = sky_tex_from_unit(saturate(h / (sky->radii.y - sky->radii.x)), n);
  return sky_bilinear(glow.table, 1, k_sky_glow_transfer_rows, float2(0.5, v), false).rgb;
}

// Where the disc lies along the horizontal direction e from a foot q (km from its centre): from
// `near_d` to `far_d`, or false where the line misses it or it is behind.
bool sky_glow_span(float2 q, float2 e, float radius, out float near_d, out float far_d) {
  near_d = 0.0;
  far_d = 0.0;
  const float b = dot(q, e);
  const float c = dot(q, q) - radius * radius;
  const float disc = b * b - c;
  if (disc <= 0.0) return false;
  const float root = sqrt(disc);
  far_d = root - b;
  if (far_d <= 0.0) return false;
  near_d = max(-b - root, 0.0);
  return true;
}

// What the light from a ground point at zenith cosine c keeps on its way up to a point at (r, h):
// the transmittance to the top from the ground over the one from the point, along the same slant.
float3 sky_glow_carried(SkyParams* sky, float r, float h, float c) {
  const float3 from_ground = sky_transmittance(sky, sky->radii.x, 0.0, c);
  const float3 from_point = sky_transmittance(sky, r, h, c);
  return min(from_ground / max(from_point, float3(1.0e-20)), float3(1.0));
}

// One direction of the inner quadrature: light from the ground at zenith cosine c, azimuth e, of
// weight w (the emission times the direction's share of the solid angle), towards a point at
// (r, h) and on to the eye along `view`.
void sky_glow_sample(SkyParams* sky, float r, float h, float2 e, float c, float w, float3 view,
                     inout float3 rayleigh, inout float3 mie, inout float3 mean) {
  const float s = sqrt(max(1.0 - c * c, 0.0));
  const float3 towards = float3(s * e.x, -c, s * e.y);  // from the point down to the ground
  const float nu = dot(view, towards);
  const float3 carried = sky_glow_carried(sky, r, h, c) * w;
  rayleigh += carried * sky_phase_rayleigh(nu);
  mie += carried * sky_phase_mie(nu, sky->mie_extinction.w);
  mean += carried;
}

// What the lit disc adds per unit length at a point of the air of medium m at height h, whose foot
// is q from the disc's centre, towards the eye along `view`: single scattering, then every higher
// order through f_ms. 8 azimuths, and along each 4 zenith angles a term: the reflected light's
// uniform in the cosine (its radiance is the same in every direction, so that is uniform in solid
// angle), the fittings' light's uniform in s = -ln cos theta, which takes its theta^4 / cos theta
// in its stride (L sin theta d theta = 0.554 F theta^4 ds / 2 pi). The direction's cosine at the
// ground and at the point are the same: the disc is flat.
float3 sky_glow_scattering(SkyParams* sky, SkyGlow glow, SkyMedium m, float2 q, float h,
                           float3 view) {
  const float hs = max(h, 1.0e-3);
  const float r = sky->radii.x + hs;
  const float radius = glow.disc.x;
  const float uplight = glow.disc.y;
  const float reflected = glow.disc.z * (1.0 - uplight) / k_sky_pi;
  const float d_phi = 2.0 * k_sky_pi / float(k_sky_glow_azimuths);
  float3 rayleigh = float3(0.0);
  float3 mie = float3(0.0);
  float3 mean = float3(0.0);
  for (uint a = 0; a < k_sky_glow_azimuths; ++a) {
    const float phi = (float(a) + 0.5) * d_phi;
    const float2 e = float2(cos(phi), sin(phi));
    float near_d;
    float far_d;
    if (!sky_glow_span(q, e, radius, near_d, far_d)) continue;
    const float c0 = hs / sqrt(hs * hs + near_d * near_d);
    const float c1 = hs / sqrt(hs * hs + far_d * far_d);
    const float s0 = 0.5 * log(1.0 + near_d * near_d / (hs * hs));
    const float s1 = 0.5 * log(1.0 + far_d * far_d / (hs * hs));
    for (uint k = 0; k < k_sky_glow_zeniths; ++k) {
      const float x = (float(k) + 0.5) / float(k_sky_glow_zeniths);
      const float c_r = c0 + (c1 - c0) * x;
      const float w_r = d_phi * (c0 - c1) / float(k_sky_glow_zeniths) * reflected;
      sky_glow_sample(sky, r, hs, e, c_r, w_r, view, rayleigh, mie, mean);
      const float c_d = exp(-(s0 + (s1 - s0) * x));
      const float theta = acos(clamp(c_d, 0.0, 1.0));
      const float t2 = theta * theta;
      const float w_d = (s1 - s0) / float(k_sky_glow_zeniths * k_sky_glow_azimuths) * 0.554 *
                        uplight * t2 * t2;
      sky_glow_sample(sky, r, hs, e, c_d, w_d, view, rayleigh, mie, mean);
    }
  }
  const float3 f_ms = sky_glow_transfer(sky, glow, hs);
  const float3 multiple =
      (m.rayleigh + m.mie) * f_ms / (float3(1.0) - f_ms) * mean / (4.0 * k_sky_pi);
  return glow.color.rgb * (m.rayleigh * rayleigh + m.mie * mie + multiple);
}

// The disc itself seen along a ray that meets it at zenith cosine c (looking down): Garstang's
// radiance for a unit emittance in the glow's colour.
float3 sky_glow_emitted(SkyGlow glow, float c) {
  const float theta = acos(clamp(c, 0.0, 1.0));
  const float t2 = theta * theta;
  const float l = glow.disc.z * (1.0 - glow.disc.y) / k_sky_pi +
                  0.554 * glow.disc.y * t2 * t2 / (2.0 * k_sky_pi * max(c, 1.0e-4));
  return glow.color.rgb * l;
}

// The glow's in-scattered radiance along a ray from (r0, h0) in direction `dir` out to `t_max` km:
// `sky_march`'s segments, a square law apart, and its energy-conserving step.
float3 sky_glow_march(SkyParams* sky, SkyGlow glow, float r0, float h0, float3 dir, float t_max,
                      uint samples, inout float3 throughput) {
  const float bottom = sky->radii.x;
  const float mu = dir.y;
  const float2 across = float2(dir.x, dir.z);
  float3 radiance = float3(0.0);
  float t_prev = 0.0;
  for (uint i = 0; i < samples; ++i) {
    const float f = float(i + 1) / float(samples);
    const float t_next = t_max * f * f;
    const float dt = t_next - t_prev;
    const float t = t_prev + 0.5 * dt;
    t_prev = t_next;
    const float h = sky_height_along(bottom, r0, h0, mu, t);
    const SkyMedium m = sky_medium(sky, h);
    const float3 s = sky_glow_scattering(sky, glow, m, across * t, h, dir);
    radiance += throughput * s * sky_absorbed(m.extinction * dt) / max(m.extinction, float3(1e-9));
    throughput *= exp(-m.extinction * dt);
  }
  return radiance;
}

// The glow's rows for a unit emission (sky.h, "a lit region's glow"): a thread a sky-view
// elevation, a thread an aerial elevation (all its slices, as `aerial_main` marches them), and one
// for the zenith at the reference height, which `sky_glow_scale` reads. The eye stands at the
// disc's centre, so a row is every azimuth's: each is built at azimuth zero.
[shader("compute")]
[numthreads(64, 1, 1)]
void glow_main(uint3 id : SV_DispatchThreadID) {
  SkyParams* sky = (SkyParams*)g_push.params;
  const SkyGlow glow = g_push.glow;
  if (id.x >= k_sky_glow_threads || glow.table == 0) return;
  float4* out = (float4*)glow.table;
  const float bottom = sky->radii.x;
  const float h0 = sky->camera.w;
  const float r0 = bottom + h0;
  const uint row = id.x;
  if (row < k_sky_view_height) {
    const float3 dir =
        sky_view_direction(sky, h0, float2(0.0, (float(row) + 0.5) / float(k_sky_view_height)));
    const bool ground = sky_hits_ground(bottom, r0, h0, dir.y);
    const float t_max = ground ? sky_distance_to_ground(bottom, r0, h0, dir.y)
                               : sky_distance_to_top(bottom, sky->radii.y, r0, h0, dir.y);
    float3 throughput = float3(1.0);
    float3 radiance = sky_glow_march(sky, glow, r0, h0, dir, t_max, k_sky_view_steps, throughput);
    // Below the horizon the ray meets the ground: inside the disc, the lit city itself.
    if (ground && t_max * length(float2(dir.x, dir.z)) <= glow.disc.x) {
      radiance += throughput * sky_glow_emitted(glow, -dir.y);
    }
    out[k_sky_glow_view_row + row] = float4(radiance, 1.0);
    return;
  }
  if (row < k_sky_view_height + k_sky_aerial_height) {
    const uint y = row - k_sky_view_height;
    const float3 dir =
        sky_view_direction(sky, h0, float2(0.0, (float(y) + 0.5) / float(k_sky_aerial_height)));
    const float mu = dir.y;
    const float2 across = float2(dir.x, dir.z);
    float3 radiance = float3(0.0);
    float3 throughput = float3(1.0);
    float t_prev = 0.0;
    for (uint k = 1; k <= k_sky_aerial_depth; ++k) {
      const float f = float(k) / float(k_sky_aerial_depth);
      const float t_end = k_sky_aerial_distance_km * f * f;
      const float dt = (t_end - t_prev) / float(k_sky_aerial_substeps);
      for (uint s = 0; s < k_sky_aerial_substeps; ++s) {
        const float t = t_prev + (float(s) + 0.5) * dt;
        const float hc = max(sky_height_along(bottom, r0, h0, mu, t), 0.0);
        const SkyMedium m = sky_medium(sky, hc);
        const float3 in_s = sky_glow_scattering(sky, glow, m, across * t, hc, dir);
        radiance += throughput * in_s * sky_absorbed(m.extinction * dt) /
                    max(m.extinction, float3(1e-9));
        throughput *= exp(-m.extinction * dt);
      }
      t_prev = t_end;
      out[k_sky_glow_aerial_row + (k - 1) * k_sky_aerial_height + y] = float4(radiance, 1.0);
    }
    return;
  }
  // The zenith at the reference height, from the disc's centre.
  const float hr = glow.disc.w;
  const float rr = bottom + hr;
  float3 throughput = float3(1.0);
  const float t_top = sky_distance_to_top(bottom, sky->radii.y, rr, hr, 1.0);
  out[k_sky_glow_reference_row] = float4(
      sky_glow_march(sky, glow, rr, hr, float3(0.0, 1.0, 0.0), t_top, k_sky_view_steps, throughput),
      1.0);
}
