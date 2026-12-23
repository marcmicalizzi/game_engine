// What an eye under a body's surface sees (docs/subsystems/water.md, "An eye under the water";
// docs/experiments/underwater-view-grounding.md; roadmap W370), with no device: the window's edge
// and its Fresnel against the exact equations, the path's light against its integral and against
// the volume tier's, the switch's place in the resolve's pipelines, and the body named to the
// resolve. The pictures are refract_scene_tests.cpp's.
#include <core/containers/vector.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/water_eye.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <water_reference.h>  // domain/gfx/tests

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr f64 k_radian = brdf_ref::k_pi / 180.0;

// The exact reflectance of unpolarised light at a level surface, the ray at `a` on one side and `b`
// on the other (Mobley, "The Level Sea Surface", eq. 5).
f64 fresnel_exact(f64 a, f64 b) {
  const f64 s = std::sin(a - b) / std::sin(a + b);
  const f64 t = std::tan(a - b) / std::tan(a + b);
  return 0.5 * (s * s + t * t);
}

u32 underwater_in(const gfx::Specialization& spec) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == gfx::k_spec_water_underwater) return spec.values[i];
  return ~0u;
}

struct SwitchHeld {
  explicit SwitchHeld(bool on) { set(on); }
  void set(bool on) {
    REQUIRE(tunables::apply_overrides(on ? "renderer.water.underwater=true"
                                         : "renderer.water.underwater=false"));
  }
  ~SwitchHeld() { (void)tunables::apply_overrides("renderer.water.underwater=false"); }
  SwitchHeld(const SwitchHeld&) = delete;
  SwitchHeld& operator=(const SwitchHeld&) = delete;
};

}  // namespace

// The window: whole reflection past asin(1 / 1.33) = 48.753 degrees, and inside it the air side's
// reflectance, which the exact equations give for either direction of the ray. Schlick's at the air
// side's cosine is within 0.0600 of them (its worst, at 48.4 degrees, where the air side grazes);
// taken at the water side's cosine it would be 0.37 out at 48 degrees, and have no rim at all.
TEST_CASE("water eye: the window ends at the critical angle, its Fresnel the air side's") {
  const f64 critical = std::asin(1.0 / water_ref::k_ior) / k_radian;
  CHECK(critical == doctest::Approx(48.753).epsilon(1e-4));
  CHECK(water_ref::eye_window(std::cos((critical + 0.001) * k_radian)) == 0.0);
  CHECK(water_ref::eye_window(std::cos((critical - 0.001) * k_radian)) > 0.0);
  CHECK(water_ref::eye_window(0.1) == 0.0);
  CHECK(water_ref::eye_window(1.0) == doctest::Approx(1.0 - water_ref::k_f0).epsilon(1e-12));
  f64 worst = 0.0;
  f64 last = 1.0;
  for (u32 i = 1; i < 4870; ++i) {
    const f64 inside = static_cast<f64>(i) * 0.01 * k_radian;
    const f64 outside = std::asin(water_ref::k_ior * std::sin(inside));
    const f64 exact = fresnel_exact(inside, outside);
    REQUIRE(fresnel_exact(outside, inside) == doctest::Approx(exact).epsilon(1e-12));
    f64 cos_t = 0.0;
    const f64 share = water_ref::eye_window(std::cos(inside), &cos_t);
    REQUIRE(cos_t == doctest::Approx(std::cos(outside)).epsilon(1e-9));
    REQUIRE(share <= last);  // it only darkens towards the rim
    last = share;
    worst = std::max(worst, std::fabs((1.0 - share) - exact));
  }
  MESSAGE("Schlick at the air side's cosine: at most " << worst << " from the exact equations");
  CHECK(worst < 0.0605);
  const f64 near_rim = 48.0 * k_radian;
  const f64 exact = fresnel_exact(near_rim, std::asin(water_ref::k_ior * std::sin(near_rim)));
  CHECK(exact - water_ref::schlick(std::cos(near_rim)) > 0.3);  // the wrong cosine, told apart
}

// The light a path gathers, in closed form, against the integral it is, looking up (where the rate
// along the path is negative, and where it is nothing), level and down, from a centimetre to deep
// water: the midpoint rule over 4,000 steps, 1 in 10^5.
TEST_CASE("water eye: the light along the eye's path is its integral, looking up or down") {
  const f64 sigmas[3] = {0.05, 0.48, 1.41};
  const f64 rates[3] = {1.0, 1.25, 1.5};
  const f64 depths[3] = {0.3, 2.0, 10.0};
  // -0.8 and -2/3 are where 1 + k mu is nothing for k of 1.25 and 1.5.
  const f64 slopes[8] = {-1.0, -0.8, -0.7, -2.0 / 3.0, -0.2, 0.0, 0.3, 1.0};
  const f64 lengths[3] = {0.01, 0.3, 5.0};
  u32 held = 0;
  for (const f64 sigma : sigmas)
    for (const f64 k : rates)
      for (const f64 d0 : depths)
        for (const f64 mu : slopes)
          for (const f64 s : lengths) {
            if (d0 + mu * s < 0.0) continue;  // out of the water
            constexpr u32 k_steps = 4000;
            const f64 h = s / static_cast<f64>(k_steps);
            f64 sum = 0.0;
            for (u32 i = 0; i < k_steps; ++i) {
              const f64 u = (static_cast<f64>(i) + 0.5) * h;
              sum += std::exp(-sigma * (k * (d0 + u * mu) + u));
            }
            CAPTURE(sigma);
            CAPTURE(k);
            CAPTURE(d0);
            CAPTURE(mu);
            CAPTURE(s);
            REQUIRE(water_ref::eye_gather(sigma, k, d0, mu, s) ==
                    doctest::Approx(sum * h).epsilon(1e-5).scale(0.0));  // relative
            ++held;
          }
  CHECK(held > 400u);
}

// One medium: from the surface down, the light an eye under water gathers along a path is what the
// volume tier adds to a bed seen from above along the same path, so there is no second set of
// numbers. And over a long level path it tends to a constant, the water's own light at that depth.
TEST_CASE("water eye: the medium from below is the volume tier's from above") {
  water_ref::Optics o;
  o.extinction = {0.48, 0.10, 0.07};
  o.scattering = {0.03, 0.035, 0.045};
  const water_ref::Dvec3 sun_dir = brdf_ref::normalize({0.4, 0.7, 0.2});
  const water_ref::Dvec3 sun{4.0, 3.8, 3.5};
  const water_ref::Dvec3 sky{0.3, 0.45, 0.7};
  const water_ref::Dvec3 up{0.0, 1.0, 0.0};
  for (const f64 mu : {0.7, 0.85, 1.0}) {
    for (const f64 length : {0.2, 3.0, 40.0}) {
      CAPTURE(mu);
      CAPTURE(length);
      water_ref::Path p;
      p.length = length;
      p.depth = length * mu;
      const water_ref::Dvec3 above =
          water_ref::volume(o, p, up, {0.0, 0.0, 0.0}, sun_dir, sun, 1.0, 1.0, sky);
      const water_ref::Dvec3 below =
          water_ref::eye_scatter(o, sun_dir, sun, sky, 0.0, mu, length);
      CHECK(below.x == doctest::Approx(above.x).epsilon(1e-5).scale(0.0));  // relative
      CHECK(below.y == doctest::Approx(above.y).epsilon(1e-5).scale(0.0));
      CHECK(below.z == doctest::Approx(above.z).epsilon(1e-5).scale(0.0));
    }
  }
  const water_ref::Dvec3 far_off = water_ref::eye_scatter(o, sun_dir, sun, sky, 2.0, 0.0, 500.0);
  const water_ref::Dvec3 farther = water_ref::eye_scatter(o, sun_dir, sun, sky, 2.0, 0.0, 1000.0);
  CHECK(farther.z == doctest::Approx(far_off.z).epsilon(1e-9).scale(0.0));
  CHECK(far_off.z > far_off.x);  // clear water's own light is blue
}

// The surface from below as the device case compares it (`eye_ceiling`, both tiers): an eye at the
// surface, looking straight up, sees the sky by 1 - F0 and the glow by F0; past the critical angle
// the sky's colour is nowhere in it. Far under the surface the path's own light is all there is
// along a slanting ray, the window's too: that light comes down k metres of water a metre of depth
// (1 / cos l for the sun's, 1.25 for the sky's) and what the surface shows 1 / up of them, which is
// more wherever `up` is under 0.8. Straight up it is less, so there the surface never falls behind
// the path, and what it adds stays the surface's own light dimmed over the depth.
TEST_CASE("water eye: the surface from below is the window's sky and the water's own light") {
  water_ref::Optics o;
  o.extinction = {0.33, 0.135, 0.095};
  o.scattering = {0.03, 0.035, 0.045};
  const water_ref::Dvec3 sun_dir = brdf_ref::normalize({0.4, 0.7, 0.2});
  const water_ref::Dvec3 sun{1.0, 1.0, 1.0};
  const water_ref::Dvec3 ambient{0.2, 0.25, 0.3};
  const water_ref::Dvec3 deep{0.02, 0.1, 0.12};
  const water_ref::Dvec3 sky{0.55, 0.7, 0.9};
  const water_ref::Dvec3 black{0.0, 0.0, 0.0};
  const auto high = [&](water_ref::Dvec3 above, f64 up, f64 depth) {
    return water_ref::eye_ceiling(o, sun_dir, sun, ambient, above, up, depth);
  };
  const auto low = [&](water_ref::Dvec3 above, f64 up, f64 depth) {
    return water_ref::eye_ceiling_low(deep, 4.0, sun_dir, sun, ambient, above, up, depth);
  };
  const f64 glow =
      water_ref::eye_scatter(o, sun_dir, sun, ambient, 0.0, 1.0, water_ref::k_open_deep).y;
  const f64 at_surface = (1.0 - water_ref::k_f0) * sky.y + water_ref::k_f0 * glow;
  CHECK(high(sky, 1.0, 0.0).y == doctest::Approx(at_surface).epsilon(1e-9).scale(0.0));
  CHECK(high(sky, 0.5, 0.7).y == high(black, 0.5, 0.7).y);  // 60 degrees off the vertical
  CHECK(low(sky, 0.5, 0.7).y == low(black, 0.5, 0.7).y);
  CHECK(high(sky, 0.9, 0.7).y > high(black, 0.9, 0.7).y);
  CHECK(low(sky, 0.9, 0.7).y > low(black, 0.9, 0.7).y);
  const auto path = [&](f64 up, f64 depth) {
    return water_ref::eye_scatter(o, sun_dir, sun, ambient, depth, -up, depth / up).y;
  };
  CHECK(water_ref::eye_window(0.7) > 0.8);  // well inside the window: the sky is there to be lost
  CHECK(high(sky, 0.7, 600.0).y == doctest::Approx(path(0.7, 600.0)).epsilon(1e-9).scale(0.0));
  const f64 dimmed = at_surface * std::exp(-o.extinction.y * 400.0);
  CHECK(high(sky, 1.0, 400.0).y ==
        doctest::Approx(dimmed + path(1.0, 400.0)).epsilon(1e-9).scale(0.0));
  CHECK(dimmed > path(1.0, 400.0));
}

// Off, no pipeline's word moves; on, every water module's carries the constant, traced or not, and
// no scene without water does. The class fold makes its pipelines by the same helper on every class
// (resolve_classes.cpp), which resolve_class_water_tests.cpp's case under the level holds.
TEST_CASE("water eye: the switch is off, and moves no pipeline while it is off") {
  CHECK(!water_underwater_tunable());  // the default
  SwitchHeld held(false);
  ScenePipelineFacts wet;
  wet.water = true;
  const ScenePipelineFacts dry;
  for (const bool traced : {true, false}) {
    CAPTURE(traced);
    held.set(false);
    const ResolvePipelineChoice off = resolve_pipeline_choice(wet, traced, 0);
    CHECK(underwater_in(off.specialization) == ~0u);
    held.set(true);
    const ResolvePipelineChoice on = resolve_pipeline_choice(wet, traced, 0);
    CHECK(underwater_in(on.specialization) == 1u);
    CHECK(on.specialization.count == off.specialization.count + 1u);
    CHECK(std::string(on.module) == std::string(off.module));  // one SPIR-V, folded by the driver
    const ResolvePipelineChoice none = resolve_pipeline_choice(dry, traced, 0);
    CHECK(underwater_in(none.specialization) == ~0u);
  }
  gfx::Specialization spec;
  water_underwater_specialize(spec, false);
  CHECK(spec.count == 0u);
  water_underwater_specialize(spec, true);
  CHECK(underwater_in(spec) == 1u);
}

// The body's instance: the first that places its mesh, carried through the band, and packed above
// the flags' two bits; a host that names none leaves the word the flags alone, whose medium is then
// not drawn.
TEST_CASE("water eye: the resolve is told which body the eye is in") {
  Vector<gfx::InstanceDesc> instances;
  instances.resize(4);
  instances[0].mesh = 3;
  instances[1].mesh = 5;
  instances[2].mesh = 7;
  instances[3].mesh = 5;
  CHECK(eye_water_instance_of(instances, 5) == 1u);
  CHECK(eye_water_instance_of(instances, 7) == 2u);
  CHECK(eye_water_instance_of(instances, 9) == k_eye_water_no_instance);
  const f64 level = -2.0;
  const EyeWater in =
      eye_water_next(EyeWater{}, true, level, true, level - 1.0, k_eye_water_band_m, 2u);
  CHECK(in.instance == 2u);
  const EyeWater held = eye_water_next(in, true, level, true, level, k_eye_water_band_m, 2u);
  CHECK(held.in_water);
  CHECK(held.instance == 2u);
  CHECK(eye_water_next(in, false, level, true, level - 1.0, k_eye_water_band_m, 2u).instance ==
        k_eye_water_no_instance);
  gfx::ResolveParams block;
  eye_water_resolve(in, level - 1.0, block);
  CHECK((block.eye_water_flags & 3u) == (gfx::k_eye_water_in | gfx::k_eye_water_open));
  CHECK((block.eye_water_flags >> gfx::k_eye_water_instance_shift) == 3u);  // plus one
  CHECK(block.eye_water_depth_m == doctest::Approx(1.0));
  EyeWater unnamed = in;
  unnamed.instance = k_eye_water_no_instance;
  gfx::ResolveParams flags_only;
  eye_water_resolve(unnamed, level - 1.0, flags_only);
  CHECK(flags_only.eye_water_flags == (gfx::k_eye_water_in | gfx::k_eye_water_open));
  // The last instance the thirty bits name, and the next, which is left unnamed: the medium is not
  // drawn, and no other instance's water is in its place.
  EyeWater last = in;
  last.instance = 0x3ffffffeu;  // 1,073,741,822
  gfx::ResolveParams full;
  eye_water_resolve(last, level - 1.0, full);
  CHECK(full.eye_water_flags == 0xffffffffu);  // both flags, and every bit over them
  last.instance = 0x3fffffffu;
  gfx::ResolveParams past;
  eye_water_resolve(last, level - 1.0, past);
  CHECK(past.eye_water_flags == (gfx::k_eye_water_in | gfx::k_eye_water_open));
  // Shifted as it is, this one's bits would name instance 0.
  last.instance = 0x40000000u;
  gfx::ResolveParams wrapped;
  eye_water_resolve(last, level - 1.0, wrapped);
  CHECK(wrapped.eye_water_flags == (gfx::k_eye_water_in | gfx::k_eye_water_open));
}
