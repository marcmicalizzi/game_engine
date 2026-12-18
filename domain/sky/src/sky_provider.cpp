// The sky provider "earth" (docs/subsystems/sky.md; scene_gen/sky.h; ADR-0048): a scene's sky entry
// made into an ephemeris on its calendar, Earth's air at its turbidity, and the star table.
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/sky.h>
#include <domain/sky/earth.h>
#include <domain/sky/ephemeris.h>
#include <domain/sky/sky.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace engine::sky {

namespace {

constexpr f64 k_pi = 3.14159265358979323846;

// The seed of the star table every Earth sky draws: the stars are Earth's, not a scene's.
constexpr u32 k_star_seed = 1u;

struct EarthSky {
  Calendar calendar;
  // The civil form (W185): a place and a moment, when the entry gives them.
  bool civil = false;
  CivilCalendar civil_calendar;
  scene_gen::Atmosphere air;
  Vector<scene_gen::Star> stars;
  // A lit region's glow (W350), when the entry declares one.
  bool has_glow = false;
  scene_gen::SkyGlowModel glow;
};

void earth_destroy(void* state) noexcept { delete static_cast<EarthSky*>(state); }

Vec3 vec3(const Direction& d) noexcept {
  return Vec3{static_cast<f32>(d.x), static_cast<f32>(d.y), static_cast<f32>(d.z)};
}

void earth_state(const void* state, f64 time_s, scene_gen::SkyState& out) noexcept {
  const auto& sky = *static_cast<const EarthSky*>(state);
  Ephemeris e;
  if (sky.civil)
    ephemeris(sky.civil_calendar, time_s, e);
  else
    ephemeris(sky.calendar, time_s, e);
  out = scene_gen::SkyState{};
  out.sun = vec3(e.sun);
  out.moon = vec3(e.moon);
  out.sun_illuminance = static_cast<f32>(1.0 / (e.sun_distance_au * e.sun_distance_au));
  out.moon_illuminance =
      static_cast<f32>(moon_illuminance(k_moon_albedo, k_moon_radius_km, e.moon_distance_km,
                                        e.moon_elongation_rad, e.sun_distance_au));
  out.moon_lit = static_cast<f32>(e.moon_lit);
  out.sun_radius = static_cast<f32>(k_sun_radius_km / (e.sun_distance_au * k_au_km));
  out.moon_radius = static_cast<f32>(k_moon_radius_km / e.moon_distance_km);
  out.moon_albedo = static_cast<f32>(k_moon_albedo);
  out.celestial_x = vec3(e.celestial_x);
  out.celestial_y = vec3(e.celestial_y);
  out.celestial_z = vec3(e.celestial_z);
  out.day_of_year = e.day_of_year;
  out.hour = e.hour;
  if (sky.has_glow) {
    const f64 elevation = std::asin(std::clamp(e.sun.y, -1.0, 1.0)) * (180.0 / k_pi);
    out.glow_on = static_cast<f32>(glow_on_share(elevation));
  }
}

const scene_gen::Atmosphere* earth_air(const void* state) noexcept {
  return &static_cast<const EarthSky*>(state)->air;
}

std::span<const scene_gen::Star> earth_star_table(const void* state) noexcept {
  const auto& sky = *static_cast<const EarthSky*>(state);
  return std::span<const scene_gen::Star>(sky.stars.data(), sky.stars.size());
}

const scene_gen::SkyGlowModel* earth_glow(const void* state) noexcept {
  const auto& sky = *static_cast<const EarthSky*>(state);
  return sky.has_glow ? &sky.glow : nullptr;
}

constexpr scene_gen::SkyOps k_earth_ops{.destroy = &earth_destroy,
                                        .state = &earth_state,
                                        .atmosphere = &earth_air,
                                        .stars = &earth_star_table,
                                        .glow = &earth_glow};

bool in_range(f64 v, f64 lo, f64 hi) noexcept { return std::isfinite(v) && v >= lo && v <= hi; }

// The solar form's defaults (engine.scene.Sky): a civil sky that moves one of them gave it by hand.
constexpr f32 k_default_day_of_year = 80.0f;
constexpr f32 k_default_moon_age_days = 0.0f;

// The civil form (W185; sky.md, "The sky by place and civil time"): all four fields or none, never
// beside the solar form's day or moon age, each within its range. Empty: the entry is fine (or is
// the solar form); otherwise the sentence that refuses it.
std::string civil_refusal(const scene::Sky& entry) {
  const bool any = entry.longitude_deg.has_value() || entry.date.has_value() ||
                   entry.time_of_day_h.has_value() || entry.utc_offset_h.has_value();
  if (!any) return {};
  std::string missing;
  auto lack = [&](bool has, const char* name) {
    if (has) return;
    missing += missing.empty() ? "" : ", ";
    missing += name;
  };
  lack(entry.longitude_deg.has_value(), "sky.longitude_deg");
  lack(entry.date.has_value(), "sky.date");
  lack(entry.time_of_day_h.has_value(), "sky.time_of_day_h");
  lack(entry.utc_offset_h.has_value(), "sky.utc_offset_h");
  if (!missing.empty())
    return "a sky by place and civil time gives sky.longitude_deg, sky.date, sky.time_of_day_h and "
           "sky.utc_offset_h together; this one has no " +
           missing;
  if (entry.day_of_year != k_default_day_of_year)
    return "sky.day_of_year is given beside a civil date: the date gives the day, so drop "
           "sky.day_of_year (or the civil fields)";
  if (entry.moon_age_days != k_default_moon_age_days)
    return "sky.moon_age_days is given beside a civil date: the ephemeris gives the moon's age, so "
           "drop sky.moon_age_days (or the civil fields)";
  if (!in_range(*entry.longitude_deg, -180.0, 180.0))
    return "sky.longitude_deg must be within [-180, 180]";
  if (entry.date->year < 1900 || entry.date->year > 2100)
    return "sky.date.year must be within [1900, 2100], where the ephemeris's formulae hold";
  if (!valid_civil_date(entry.date->year, entry.date->month, entry.date->day))
    return "sky.date is not a day of the calendar (" + std::to_string(entry.date->year) + "-" +
           std::to_string(entry.date->month) + "-" + std::to_string(entry.date->day) + ")";
  if (!(std::isfinite(*entry.time_of_day_h) && *entry.time_of_day_h >= 0.0 &&
        *entry.time_of_day_h < 24.0))
    return "sky.time_of_day_h must be within [0, 24) (15.5 is 15:30)";
  if (!in_range(*entry.utc_offset_h, -14.0, 14.0))
    return "sky.utc_offset_h must be within [-14, 14] hours (-4 is EDT)";
  return {};
}

// A lit region's glow (W350; sky.md, "A city's glow"): each field within its range, and the model
// the renderer draws from — the colour taken to a luminance of 1 (a 4,000 K blackbody when the
// entry names none) and the zenith in sun units per steradian. Empty: the block is fine, and `out`
// holds it; otherwise the sentence that refuses it.
std::string glow_refusal(const scene::SkyGlow& g, scene_gen::SkyGlowModel& out) {
  if (!(std::isfinite(g.zenith_mcd_m2) && g.zenith_mcd_m2 > 0.0f && g.zenith_mcd_m2 <= 1000.0f))
    return "sky.glow.zenith_mcd_m2 must be within (0, 1000] (Berlin's centre measured 11.3)";
  if (!in_range(static_cast<f64>(g.radius_km), 0.5, 200.0))
    return "sky.glow.radius_km must be within [0.5, 200]";
  if (!in_range(static_cast<f64>(g.uplight), 0.0, 0.5))
    return "sky.glow.uplight must be within [0, 0.5]";
  if (!in_range(static_cast<f64>(g.reflectance), 0.0, 1.0))
    return "sky.glow.reflectance must be within [0, 1]";
  Vec3 color = blackbody_color(k_glow_default_kelvin);
  if (g.color.has_value()) {
    const Vec3 c = *g.color;
    const f64 lum = 0.2126 * static_cast<f64>(c.x) + 0.7152 * static_cast<f64>(c.y) +
                    0.0722 * static_cast<f64>(c.z);
    const bool channels = in_range(static_cast<f64>(c.x), 0.0, 1.0e6) &&
                          in_range(static_cast<f64>(c.y), 0.0, 1.0e6) &&
                          in_range(static_cast<f64>(c.z), 0.0, 1.0e6);
    if (!channels || !(lum > 1.0e-6))
      return "sky.glow.color must be finite and not negative, with some luminance";
    color = c * static_cast<f32>(1.0 / lum);
  }
  out.color = color;
  out.zenith = static_cast<f32>(static_cast<f64>(g.zenith_mcd_m2) * 1.0e-3 / k_sun_lux);
  out.radius_km = g.radius_km;
  out.uplight = g.uplight;
  out.reflectance = g.reflectance;
  return {};
}

bool earth_make(const scene::Sky& entry, scene_gen::SkyProvider& out, std::string* error) {
  auto refuse = [&](const char* what) {
    if (error != nullptr) *error = what;
    return false;
  };
  if (!in_range(static_cast<f64>(entry.latitude_deg), -90.0, 90.0))
    return refuse("sky.latitude_deg must be within [-90, 90]");
  if (const std::string civil = civil_refusal(entry); !civil.empty()) return refuse(civil.c_str());
  if (!in_range(static_cast<f64>(entry.day_of_year), 1.0, 366.0))
    return refuse("sky.day_of_year must be within [1, 366]");
  if (!in_range(static_cast<f64>(entry.moon_age_days), 0.0, k_synodic_month_days))
    return refuse("sky.moon_age_days must be within [0, 29.53]");
  if (!in_range(static_cast<f64>(entry.turbidity), 1.0, 10.0))
    return refuse("sky.turbidity must be within [1, 10]");
  if (!in_range(static_cast<f64>(entry.ground_albedo), 0.0, 1.0))
    return refuse("sky.ground_albedo must be within [0, 1]");
  scene_gen::SkyGlowModel glow;
  if (entry.glow.has_value()) {
    const std::string why = glow_refusal(*entry.glow, glow);
    if (!why.empty()) return refuse(why.c_str());
  }
  auto* sky = new EarthSky{};  // engine-lint: allow-raw-new an ops table's context
  sky->has_glow = entry.glow.has_value();
  sky->glow = glow;
  sky->calendar.latitude_deg = static_cast<f64>(entry.latitude_deg);
  sky->calendar.day_of_year = static_cast<f64>(entry.day_of_year);
  sky->calendar.moon_age_days = static_cast<f64>(entry.moon_age_days);
  if (entry.date.has_value()) {  // the civil form, checked whole above
    sky->civil = true;
    sky->civil_calendar.latitude_deg = static_cast<f64>(entry.latitude_deg);
    sky->civil_calendar.longitude_deg = *entry.longitude_deg;
    sky->civil_calendar.utc_offset_h = *entry.utc_offset_h;
    sky->civil_calendar.days_j2000 =
        days_from_j2000(entry.date->year, entry.date->month, entry.date->day, *entry.time_of_day_h,
                        *entry.utc_offset_h);
  }
  sky->air = earth_atmosphere(static_cast<f64>(entry.turbidity));
  if (entry.stars) sky->stars = earth_stars(k_star_seed, k_star_magnitude_limit);
  out = scene_gen::SkyProvider(&k_earth_ops, sky);
  return true;
}

constexpr scene_gen::SkyProviderDesc k_earth{.name = scene_gen::k_default_sky, .make = &earth_make};
const scene_gen::Registrar k_earth_registrar{k_earth};

}  // namespace

}  // namespace engine::sky
