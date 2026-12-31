#include <core/base/assert.h>
#include <core/hash/hash.h>
#include <core/math/deterministic.h>
#include <core/profiling/startup_trace.h>
#include <core/schema/json_reflect.h>
#include <domain/flora/flora.h>
#include <domain/flora/meadow.h>
#include <domain/flora/sward.h>
#include <domain/geometry/cluster_file.h>
#include <domain/scene_gen/scene_gen.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <schemas/flora.h>
#include <span>

namespace engine::flora {
// ---- G140, the meadow community (meadow.h; flora.md, "The meadow community") -------------------
namespace {
// F and L: Hill et al. (1999), final values, read in the text. Cover: a Domin class's midpoint,
// chosen from the constancy the grounding page records (Domin 4, 4-10 %: 0.07; 5, 11-25 %: 0.18;
// 6, 26-33 %: 0.30). Height, heads, petals and colour: chosen, for the stand-in herb only. G167:
// the crown's radius, chosen from the floras' leaf and branch spans, and the flowering months, the
// British flora's (meadow-community.md, "The meadow at whole density", says which were read).
constexpr MeadowSpeciesTraits k_meadow[] = {
    // The wet margin.
    {"caltha_palustris",
     MeadowRole::forb,
     9,
     7,
     .18,
     .30,
     3,
     5,
     .018,
     60,
     {.80f, .55f, .02f},
     .15,
     3,
     5},
    {"filipendula_ulmaria",
     MeadowRole::forb,
     8,
     7,
     .18,
     1.0,
     24,
     5,
     .004,
     80,
     {.80f, .76f, .56f},
     .20,
     6,
     9},
    {"cardamine_pratensis",
     MeadowRole::forb,
     8,
     7,
     .07,
     .35,
     8,
     4,
     .008,
     75,
     {.56f, .46f, .70f},
     .06,
     4,
     6},
    {"carex_nigra", MeadowRole::sedge, 8, 7, .18, .40, 0, 0, 0, 0, {0, 0, 0}, .08, 0, 0},
    {"juncus_effusus", MeadowRole::rush, 7, 7, .30, .80, 0, 0, 0, 0, {0, 0, 0}, .15, 0, 0},
    // The mesic sward.
    {"ranunculus_acris",
     MeadowRole::forb,
     6,
     7,
     .18,
     .60,
     5,
     5,
     .010,
     75,
     {.85f, .65f, .02f},
     .10,
     4,
     10},
    {"geranium_sylvaticum",
     MeadowRole::forb,
     5,
     6,
     .30,
     .60,
     6,
     5,
     .014,
     80,
     {.35f, .15f, .55f},
     .15,
     6,
     8},
    {"trifolium_pratense",
     MeadowRole::forb,
     5,
     7,
     .18,
     .35,
     3,
     30,
     .012,
     35,
     {.55f, .08f, .30f},
     .10,
     5,
     10},
    {"conopodium_majus",
     MeadowRole::forb,
     5,
     6,
     .07,
     .40,
     1,
     30,
     .020,
     85,
     {.80f, .80f, .75f},
     .06,
     5,
     6},
    // The shade edge.
    {"vaccinium_myrtillus",
     MeadowRole::dwarf_shrub,
     6,
     6,
     .18,
     .30,
     0,
     0,
     0,
     0,
     {0, 0, 0},
     .15,
     0,
     0},
    // The dry slope.
    {"leucanthemum_vulgare",
     MeadowRole::forb,
     4,
     8,
     .07,
     .50,
     1,
     20,
     .020,
     85,
     {.85f, .85f, .78f},
     .08,
     6,
     9},
    {"lotus_corniculatus",
     MeadowRole::forb,
     4,
     7,
     .07,
     .15,
     4,
     6,
     .008,
     60,
     {.85f, .55f, .02f},
     .10,
     5,
     9},
    {"thymus_polytrichus",
     MeadowRole::forb,
     4,
     8,
     .07,
     .10,
     6,
     10,
     .004,
     70,
     {.50f, .25f, .45f},
     .08,
     6,
     9},
};
f64 clamp_to(f64 v, f64 lo, f64 hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }
// The first day of each month of a common year, and the day after the year's last.
constexpr u32 k_month_start[13] = {1, 32, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335, 366};
constexpr f64 k_pi = 3.14159265358979323846;
}  // namespace

std::span<const MeadowSpeciesTraits> meadow_species() noexcept { return k_meadow; }
const MeadowSpeciesTraits* meadow_species(std::string_view name) noexcept {
  for (const auto& species : k_meadow)
    if (species.name == name) return &species;
  return nullptr;
}
MeadowNiche meadow_niche(const MeadowRule& rule, const scene_gen::SiteSample& site, f64 wet,
                         f64 shade) noexcept {
  // The ground's own F: drier on a sunny slope and a steep one, wetter in a hollow, held to the
  // scale's 1 to the wet margin's 9.
  f64 f = static_cast<f64>(rule.moisture_base) -
          static_cast<f64>(rule.heat_dry) * (site.heat_load - 1) -
          static_cast<f64>(rule.slope_dry) * site.slope -
          static_cast<f64>(rule.hollow_wet) * site.curvature;
  f = clamp_to(f, 1, k_meadow_wet_margin);
  // The water's reach: 1 at a channel's bank or a body's outline falling on a smoothstep to 0 at
  // `wet_reach_m`, or the paint's wet band, whichever is wetter, lifts F towards the margin's.
  const f64 t = clamp_to(site.water_m() / static_cast<f64>(rule.wet_reach_m), 0, 1);
  const f64 near = 1 - t * t * (3 - 2 * t);
  const f64 w = std::max(clamp_to(wet, 0, 1), near);
  MeadowNiche niche;
  niche.moisture = f + (k_meadow_wet_margin - f) * w;
  niche.light = static_cast<f64>(rule.light_open) +
                static_cast<f64>(rule.light_shade - rule.light_open) * clamp_to(shade, 0, 1);
  return niche;
}
f64 meadow_wetness(const MeadowRule& rule, const MeadowNiche& niche) noexcept {
  const f64 base = static_cast<f64>(rule.moisture_base);
  if (!(base < k_meadow_wet_margin)) return niche.moisture >= base ? 1 : 0;
  return clamp_to((niche.moisture - base) / (k_meadow_wet_margin - base), 0, 1);
}
f64 meadow_response(const MeadowSpeciesTraits& species, const MeadowNiche& niche) noexcept {
  const f64 df = (niche.moisture - species.moisture) / k_meadow_moisture_tolerance;
  const f64 dl = (niche.light - species.light) / k_meadow_light_tolerance;
  const f64 r2 = df * df + dl * dl;
  // Past `k_meadow_reach` tolerances the species is absent, not a 1/65536 tail on every cell.
  if (r2 > k_meadow_reach * k_meadow_reach) return 0;
  return det::exp(-.5 * r2);
}
u32 meadow_cover(std::span<const MeadowSpeciesTraits* const> species, const MeadowNiche& niche,
                 std::span<u32> out) noexcept {
  u64 sum = 0;
  for (usize i = 0; i < species.size(); ++i) {
    const f64 cover = species[i]->cover * meadow_response(*species[i], niche);
    out[i] = static_cast<u32>(clamp_to(cover, 0, 1) * static_cast<f64>(k_meadow_cover_one));
    sum += out[i];
  }
  // A community's covers may sum past one where several species' optima meet (Domin covers do,
  // the NVC handbook says); a cell holds one plant, so the share is scaled down, in integers.
  if (sum > k_meadow_cover_one) {
    u64 scaled = 0;
    for (usize i = 0; i < species.size(); ++i) {
      out[i] = static_cast<u32>(static_cast<u64>(out[i]) * k_meadow_cover_one / sum);
      scaled += out[i];
    }
    sum = scaled;
  }
  return static_cast<u32>(sum);
}
bool meadow_in_bloom(const MeadowSpeciesTraits& species, u32 day_of_year) noexcept {
  if (species.flowers == 0 || species.bloom_from < 1 || species.bloom_to > 12 ||
      species.bloom_from > species.bloom_to)
    return false;
  return day_of_year >= k_month_start[species.bloom_from - 1] &&
         day_of_year < k_month_start[species.bloom_to];
}
Herb meadow_herb(const MeadowSpeciesTraits& species, u64 seed, u32 day_of_year) {
  Herb h;
  h.seed = seed;
  h.height_m = static_cast<f32>(clamp_to(species.height_m, .1, 2));
  if (species.flowers > 0 && !meadow_in_bloom(species, day_of_year)) {
    // In leaf: the leafy shoot with no heads (a forb's flowering stem is what the season adds).
    h.flowers = 0;
    h.leaves = 6;
    h.leaf_length_m = static_cast<f32>(clamp_to(species.height_m * .15, .01, .3));
  } else if (species.flowers > 0) {
    h.flowers = species.flowers;
    h.spike = species.flowers > 1 ? .3f : 0.0f;
    h.petals = species.petals;
    h.petal_length_m = static_cast<f32>(clamp_to(species.petal_m, .004, .08));
    h.petal_angle_deg = static_cast<f32>(species.petal_angle_deg);
    h.flower_red = species.flower_rgb[0];
    h.flower_green = species.flower_rgb[1];
    h.flower_blue = species.flower_rgb[2];
    h.leaves = 6;
    h.leaf_length_m = static_cast<f32>(clamp_to(species.height_m * .15, .01, .3));
  } else {
    // A sedge's, a rush's or a dwarf shrub's stand-in: leaves alone, narrow and upright for the
    // graminoids, small and spreading for the shrub, from a root with no scape.
    h.flowers = 0;
    h.rosette = true;
    const bool shrub = species.role == MeadowRole::dwarf_shrub;
    h.leaves = shrub ? 30 : 24;
    h.leaf_length_m = static_cast<f32>(shrub ? .03 : clamp_to(species.height_m * .8, .01, .3));
    h.leaf_width = shrub ? .5f : .1f;
    h.leaf_angle_deg = shrub ? 60.0f : 20.0f;
  }
  return h;
}
u32 meadow_far_thin(const MeadowSpeciesTraits& species, u32 day_of_year) noexcept {
  if (species.flowers == 0 || !meadow_in_bloom(species, day_of_year)) return 0;
  return std::clamp<u32>(k_meadow_far_heads / species.flowers, 1, k_meadow_far_thin);
}
namespace {
// A head of `petals` cards of `length` carrying the coloured area of `area` (n l^2): at most `cap`
// cards and at least three, each lengthened to keep the area, and where that would pass the herb's
// 8 cm, more cards of 8 cm (up to the herb's 40), so the area is kept wherever the herb can say it.
void head_of_area(f64 area, u32 cap, Herb& h) {
  constexpr f64 k_longest = .08;
  u32 petals = std::max<u32>(cap, 3);
  f64 length = std::sqrt(area / static_cast<f64>(petals));
  if (length > k_longest) {
    petals = std::min<u32>(40, static_cast<u32>(std::ceil(area / (k_longest * k_longest))));
    length = std::sqrt(area / static_cast<f64>(petals));
  }
  h.petals = petals;
  h.petal_length_m = static_cast<f32>(clamp_to(length, .004, k_longest));
}
}  // namespace
Herb meadow_far_herb(const MeadowSpeciesTraits& species, u64 seed, u32 count, u32 day_of_year) {
  Herb h = meadow_herb(species, seed, day_of_year);
  const u32 thin = meadow_far_thin(species, day_of_year);
  if (thin == 0) return h;
  // The heads of `thin` plants on one stem, and no leaves (the sward's card is the green there).
  h.flowers = std::min(species.flowers * thin, k_meadow_far_heads);
  h.spike = h.flowers > 1 ? .5f : 0.0f;
  h.leaves = 0;
  // Fewer, larger petal cards a head, the coloured area of `count` plants' heads kept:
  // n' l'^2 = count n l^2.
  const f64 area = static_cast<f64>(count) * static_cast<f64>(species.petals) * species.petal_m *
                   species.petal_m;
  head_of_area(area, std::min<u32>(species.petals, 5), h);
  return h;
}
u32 meadow_drift_count(const MeadowSpeciesTraits& species, f64 cell_m) noexcept {
  const f64 crown = species.crown_m > .01 ? species.crown_m : .01;
  const f64 n = cell_m * cell_m / (k_pi * crown * crown);
  return static_cast<u32>(clamp_to(n + .5, 1, k_meadow_drift_max));
}
f64 meadow_drift_radius(const MeadowSpeciesTraits& species, f64 cell_m) noexcept {
  const f64 crown = species.crown_m > .01 ? species.crown_m : .01;
  return crown * std::sqrt(static_cast<f64>(meadow_drift_count(species, cell_m)));
}
u32 meadow_drift_scale(const MeadowSpeciesTraits& species, f64 cell_m) noexcept {
  const f64 crown = species.crown_m > .01 ? species.crown_m : .01;
  const f64 covered = static_cast<f64>(meadow_drift_count(species, cell_m)) * k_pi * crown * crown;
  // The drift's share of the cell, at most the whole of it: a cover of c draws the drift in c over
  // that share of the cells. Held to 64 so the product stays inside 32 bits.
  const f64 scale = clamp_to(cell_m * cell_m / covered, 1, 64);
  return static_cast<u32>(scale * static_cast<f64>(k_meadow_cover_one) + .5);
}
u32 meadow_drift_odds(std::span<const MeadowSpeciesTraits* const> species,
                      std::span<const u32> scales, const MeadowNiche& niche,
                      std::span<u32> out) noexcept {
  u32 covers[16] = {};
  const usize count = std::min<usize>(species.size(), 16);
  meadow_cover(species.first(count), niche, {covers, count});
  u64 sum = 0;
  for (usize i = 0; i < count; ++i) {
    const u64 odds = static_cast<u64>(covers[i]) * scales[i] / k_meadow_cover_one;
    out[i] = static_cast<u32>(std::min<u64>(odds, k_meadow_cover_one));
    sum += out[i];
  }
  // A cell holds one drift: where the odds pass one they are scaled down, in integers, so the
  // species keep their shares of the cells and every cell holds one.
  if (sum > k_meadow_cover_one) {
    u64 scaled = 0;
    for (usize i = 0; i < count; ++i) {
      out[i] = static_cast<u32>(static_cast<u64>(out[i]) * k_meadow_cover_one / sum);
      scaled += out[i];
    }
    sum = scaled;
  }
  return static_cast<u32>(sum);
}
MeadowPlant meadow_drift(const MeadowSpeciesTraits& species, f64 cell_m, u64 seed,
                         u32 day_of_year) {
  MeadowPlant drift;
  drift.herb = meadow_herb(species, seed, day_of_year);
  if (drift.herb.flowers > 0) {
    const f64 area = static_cast<f64>(species.petals) * species.petal_m * species.petal_m;
    head_of_area(area, std::min<u32>(species.petals, k_meadow_drift_petals), drift.herb);
  }
  drift.count = meadow_drift_count(species, cell_m);
  drift.radius_m = static_cast<f32>(clamp_to(meadow_drift_radius(species, cell_m), 0, 1));
  return drift;
}
MeadowPlant meadow_far_drift(const MeadowSpeciesTraits& species, f64 cell_m, u64 seed,
                             u32 day_of_year) {
  MeadowPlant drift;
  drift.herb = meadow_far_herb(species, seed, meadow_drift_count(species, cell_m), day_of_year);
  drift.count = 1;
  drift.height_jitter = 0;
  return drift;
}

namespace {
// The far ring's plants (G140): stream 12 of the patch's hash keeps one plant in `thin` of a
// flowering species', standing for all of them.
constexpr u64 k_far_stream = 12;
// Where a member that names no mesh has its stand-in written: `<ddc>/meadow`, or `meadow` beside
// the scene where no derived-data root is found (the cliffs generator's rule).
std::string recipe_dir(const scene_gen::Context& context) {
  std::string ddc(context.ddc);
  if (ddc.empty()) {
    std::error_code ec;
    const std::filesystem::path from = std::filesystem::absolute(
        std::filesystem::path(context.dir.empty() ? "." : std::string(context.dir)), ec);
    if (!ec) ddc = geometry::find_ddc_root(from.generic_string());
  }
  const std::filesystem::path base =
      !ddc.empty() ? std::filesystem::path(ddc) : std::filesystem::path(std::string(context.dir));
  return (base / "meadow").lexically_normal().generic_string();
}
// Writes the stand-in recipe under its content hash (once: the name is what it says) and names it.
// With `keep` false (`Context::keep`; W459) it hands the recipe's bytes under that name instead,
// and neither looks for the file nor writes one.
bool stand_in(const std::string& dir, bool keep, const MeadowSpeciesTraits& species,
              const MeadowPlant& drift, const char* form, scene_gen::PlacementMesh& out,
              std::string* error) {
  FloraFile file;
  file.species = k_species_meadow;
  file.meadow = drift;
  const std::string text = canonical_flora_json(file);
  char name[96];
  std::snprintf(name, sizeof(name), "%.40s-%s-%016llx.flora.json",
                std::string(species.name).c_str(), form,
                static_cast<unsigned long long>(flora_source_hash(file)));
  const std::filesystem::path path = std::filesystem::path(dir) / name;
  out.path = path.generic_string();
  out.name = std::string("meadow/") + name;
  if (!keep) {
    out.stand_for_file(text);
    return true;
  }
  std::error_code ec;
  if (std::filesystem::exists(path, ec)) return true;
  std::filesystem::create_directories(dir, ec);
  // A partial name of the writer's own, so two hosts opening the same scene at once never write
  // into one file; the rename then lands the same bytes either way.
  const std::filesystem::path partial =
      std::filesystem::path(dir) /
      (std::string(name) + "." +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "." +
       std::to_string(reinterpret_cast<std::uintptr_t>(&text)) + ".partial");
  {
    std::ofstream stream(partial, std::ios::binary | std::ios::trunc);
    stream << text;
    if (!stream.good()) {
      if (error) *error = "sward: cannot write " + partial.generic_string();
      return false;
    }
  }
  std::filesystem::rename(partial, path, ec);
  if (ec) {
    std::error_code removed;
    std::filesystem::remove(partial, removed);
  }
  if (ec && !std::filesystem::exists(path)) {
    if (error) *error = "sward: cannot write " + out.path;
    return false;
  }
  return true;
}
struct Entry {
  SwardPlacements params;
  Vector<scene_gen::PlacementMesh> meshes;
  Vector<u32> family_base;
  u32 cells = 0;
  // G137: each form's families in ascending density (indices into `params.families`). With no form
  // named, form 0 (`any`) holds every family and the pick is the one it always was.
  Vector<u32> form_families[5];
  bool forms = false;
  // G168: for each family the next wetter one of its form and density, or 0 for none (family 0 is
  // always a class's first), and how many such there are. They stand in no form's list, so the
  // density's pick, share, edge and block read the classes alone.
  Vector<u32> wetter;
  u32 wetter_count = 0;
  // The first community mesh in `meshes`; the community's follow every family's.
  u32 forb_base = 0;
  // G140: the community's species, in the entry's order, and each one's far form: its mesh in
  // `meshes` and how many plants it stands for (0: none, a species with no flowers).
  Vector<const MeadowSpeciesTraits*> community;
  Vector<u32> far_mesh;
  Vector<u32> far_thin;
  // G167: each species' drift odds factor (`meadow_drift_scale`), in 1/65536.
  Vector<u32> drift_scale;
  // G275: with `far_share` on, each family's first step mesh in `meshes` and how many steps each of
  // its cards has; the steps follow every other mesh, so no index before them moves. Empty off.
  Vector<u32> step_base;
  Vector<u32> step_count;
};
constexpr u32 k_forms = 5;
constexpr u32 k_forb_id_bit = 0x80000000u;
// How far a patch's centre moves from its cell's, a side, as a fraction of the cell.
constexpr f64 k_jitter = 0.25;
// Uniform in [0, 1) from stream `stream` of a patch's hash.
f64 unit_of(u64 random, u64 stream) {
  return static_cast<f64>(hash_combine(random, stream) >> 11) / 9007199254740992.0;
}
// The patch's turn: `yaw` about +y, then the tip of +y onto the ground's normal at the patch,
// capped at `max_tilt_deg`. The normal is from central differences of the ground half a cell to
// each side (the scale the patch covers), so a patch follows the ground it stands on and not a
// bump a few millimetres wide. The tip is about the axis up x normal, so it leans downhill.
//
// **Past the cap the base still meets the ground** (G301;
// docs/experiments/sward-on-steep-slopes.md):
// with `lift` named, a slope steeper than the cap writes the rest of the ground's gradient there,
// `(|g| - tan cap)` along the gradient, which the host draws as a vertical shear after the turn, so
// the patch's base lies on the ground's plane while its blades lean by the cap and no further (the
// shoot's lean is the recipe's, the base's plane the ground's). At and under the cap, and with no
// slope, `lift` is zero and the turn is the bits it always was. A cap of 0 turns nothing and lifts
// by the whole gradient: blades upright, base on the ground.
Quat patch_rotation(const scene_gen::Ground& ground, i64 x_mm, i64 z_mm, f64 cell_m,
                    f32 max_tilt_deg, f64 yaw, scene_gen::GroundSlope* lift = nullptr) {
  if (lift != nullptr) *lift = scene_gen::GroundSlope{};
  const Quat turn = quat_from_axis_angle(Vec3::unit_y(), static_cast<f32>(yaw));
  const bool tilts = max_tilt_deg > 0;
  if (!tilts && lift == nullptr) return turn;
  const i64 d = std::max<i64>(1, scene_gen::nearest_mm(.5 * cell_m));
  const f64 gx = (ground.surface_mm(x_mm + d, z_mm) - ground.surface_mm(x_mm - d, z_mm)) /
                 static_cast<f64>(2 * d) * 1000.0;
  const f64 gz = (ground.surface_mm(x_mm, z_mm + d) - ground.surface_mm(x_mm, z_mm - d)) /
                 static_cast<f64>(2 * d) * 1000.0;
  const f64 slope = std::sqrt(gx * gx + gz * gz);
  if (!(slope > 1e-9)) return turn;
  const f64 cap = tilts ? static_cast<f64>(max_tilt_deg) * 0.017453292519943295 : 0.0;
  const f64 full = sward_atan(slope);
  if (lift != nullptr && full > cap) {
    // The plane the cap tips the base onto rises tan(cap) along the gradient; the ground rises
    // |g|. The rest is the shear's, along the same direction. `det` for the tangent, so the lift's
    // words are the same on every toolchain, as the angle's are (`sward_atan`).
    const f64 tan_cap = cap > 0.0 ? det::sin(cap) / det::cos(cap) : 0.0;
    const f64 rest = slope - tan_cap;
    if (rest > 0.0) *lift = scene_gen::quantize_slope(gx / slope * rest, gz / slope * rest);
  }
  if (!tilts) return turn;
  const f64 angle = std::min(full, cap);
  // The normal's horizontal part points downhill, -grad/|grad|; up x n = (n.z, 0, -n.x).
  const Vec3 axis{static_cast<f32>(-gz / slope), 0.0f, static_cast<f32>(gx / slope)};
  return quat_from_axis_angle(axis, static_cast<f32>(angle)) * turn;
}
// **The hand-off by distance** (G136; flora.md, "Grass sward (G90)"; renderer.md, "The hand-off by
// distance"). The inner ring places each patch twice, as its near form and as its card, the near
// form named `k_handoff_near` and the card `k_handoff_far`, and the renderer hands one to the other
// across a band of distance from the eye — the near form's blades thinning out as the card's
// thicken in — instead of at the edge of the ring's tiles, where the switch was a straight line
// that jumped as the walker crossed a tile. The card is appended after every near form, so the
// near forms keep the places, ids and order they had; it is the same patch, so it keeps its id and
// its place, and takes the turn ring 1's card has (`card_turns`, G257: free where the near form's
// is a quarter turn). Ring 1 places the card alone, with no role: it draws at every distance. A
// read outside a streamed world (`k_no_ring`: `expand`, the whole read) places the near form alone.
u32 card_of(const Entry& entry, u32 near_mesh) {
  u32 family = 0;
  while (family + 1 < entry.family_base.size() && entry.family_base[family + 1] <= near_mesh)
    ++family;
  return near_mesh + static_cast<u32>(entry.params.families[family].near.size());
}
u32 thinning_code(f32 share, f64 unit);                 // below, with the share
u32 block_thinning(const scene_gen::PaintBlock& block);  // below, with `lay_block`
// G275: what a near form's card is, where the entry's `far_share` is on: a mesh of the entry (the
// card ring 1 draws in that cell, at the paint's share already, so its code is 0), or one of these.
constexpr u32 k_card_own = ~0u;       // the near form's own card, thinned as it is (G272, G278)
constexpr u32 k_card_none = ~0u - 1;  // no card: the cell's share rounds to no step, as in ring 1
// `card_meshes` is empty with `far_share` off: every near form's card is its own.
void hand_off(const Entry& entry, const Vector<Quat>& card_turns, const Vector<u32>& card_meshes,
              scene_gen::Placements& out) {
  const u32 nears = out.instances.size();
  ENGINE_ASSERT(card_turns.size() == nears, "one card turn per near form");
  ENGINE_ASSERT(card_meshes.empty() || card_meshes.size() == nears, "one card per near form");
  out.instances.reserve(2 * nears);
  u32 next_block = 0;  // G308: the blocks name near forms in the list's order
  const u32 nears_with_blocks = out.blocks.size();
  Vector<scene_gen::PaintBlock> card_blocks;
  card_blocks.reserve(nears_with_blocks);
  for (u32 i = 0; i < nears; ++i) {
    // Both forms keep the patch's density share (G272): the card thins as its near form does,
    // evenly (G278): it keeps the free turn, so its square is not the one the edge was fit to, and
    // an edge's card thins evenly to the edge's mean over the square.
    scene_gen::Placement card = out.instances[i];
    out.instances[i].handoff = static_cast<u8>(card.handoff | scene_gen::k_handoff_near);
    if (!card_meshes.empty() && card_meshes[i] != k_card_own) {
      if (card_meshes[i] == k_card_none) continue;
      card.mesh = card_meshes[i];
      card.rotation = card_turns[i];
      card.handoff = scene_gen::k_handoff_far;
      out.instances.push_back(card);
      continue;
    }
    if ((card.handoff & scene_gen::k_handoff_edge) != 0) {
      const u32 code = scene_gen::handoff_thinning(card.handoff);
      f32 mean = 0;
      for (u32 j = 0; j < 8; ++j)
        for (u32 n = 0; n < 8; ++n)
          mean += scene_gen::edge_share(code, (static_cast<f32>(n) + 0.5f) * 0.125f - 0.5f,
                                        (static_cast<f32>(j) + 0.5f) * 0.125f - 0.5f) *
                  (1.0f / 64.0f);
      card.handoff = static_cast<u8>(thinning_code(mean, 0.5) << scene_gen::k_handoff_thin_shift);
    }
    // G308: a block's card lays the paint too (G279 closed), by a block of its own in its own frame
    // — it keeps the free turn, so its square is not its near form's — each texel the near form's
    // block read where that texel's centre stands in the near form's frame, and its code the card
    // block's mean, as the near form's is its own block's. Cards follow every near form, so their
    // blocks follow every near form's, in the instances' order.
    const bool blocked =
        next_block < nears_with_blocks && out.blocks[next_block].instance == i;
    card.mesh = card_of(entry, card.mesh);
    card.rotation = card_turns[i];
    if (blocked) {
      const scene_gen::PaintBlock& near_block = out.blocks[next_block++];
      const Vec3 near_x = rotate(out.instances[i].rotation, Vec3::unit_x());
      const Vec3 near_z = rotate(out.instances[i].rotation, Vec3::unit_z());
      scene_gen::PaintBlock laid;
      laid.instance = static_cast<u32>(out.instances.size());
      laid.half_m = near_block.half_m;
      laid.side = near_block.side;
      const f32 pitch = 2.0f * laid.half_m / static_cast<f32>(laid.side);
      for (u32 j = 0; j < laid.side; ++j) {
        for (u32 n = 0; n < laid.side; ++n) {
          const Vec3 offset =
              rotate(card.rotation, Vec3{(static_cast<f32>(n) + 0.5f) * pitch - laid.half_m, 0.0f,
                                         (static_cast<f32>(j) + 0.5f) * pitch - laid.half_m});
          const f32 u = offset.x * near_x.x + offset.y * near_x.y + offset.z * near_x.z;
          const f32 v = offset.x * near_z.x + offset.y * near_z.y + offset.z * near_z.z;
          const f32 share = scene_gen::paint_block_share(near_block, u, v);
          laid.share[laid.side * j + n] = static_cast<u8>(share * 255.0f + 0.5f);
        }
      }
      card.handoff = static_cast<u8>(block_thinning(laid) << scene_gen::k_handoff_thin_shift);
      card_blocks.push_back(laid);
    }
    card.handoff = static_cast<u8>(card.handoff | scene_gen::k_handoff_far);
    out.instances.push_back(card);
  }
  for (const scene_gen::PaintBlock& laid : card_blocks)
    out.blocks.push_back(laid);
}
bool fail(std::string* error, std::string text) {
  if (error) *error = "sward: " + text;
  return false;
}
// G137: the forms' and the forbs' half of `open`, after the families are read: either every family
// names a form or none does, each form's classes reach weight 1, and the forbs' meshes follow.
bool open_forms(Entry& entry, const scene_gen::Context& context, std::string* error) {
  const auto& p = entry.params;
  entry.forms = entry.form_families[0].empty();
  for (u32 form = 0; form < k_forms; ++form) {
    const auto& list = entry.form_families[form];
    if (!list.empty() && p.families[list.back()].density != 1)
      return fail(error, form == 0 ? "last density family must cover weight 1"
                                   : "last density family of each form must cover weight 1");
  }
  if (!entry.forms && entry.form_families[0].size() + entry.wetter_count != p.families.size())
    return fail(error, "either every family names a form or none does");
  if (entry.forms) {
    const auto& s = p.stature;
    if (!(s.mosaic_m >= 4 && s.mosaic_m <= 200) || !(s.slope_hi_deg >= s.slope_lo_deg) ||
        (s.shade_layer != scene_gen::k_mask_no_layer &&
         s.shade_layer >= scene_gen::k_mask_max_palette) ||
        !(s.band_m >= 0 && s.band_m <= s.mosaic_m))
      return fail(error,
                  "stature needs mosaic_m 4..200, slope_hi_deg >= slope_lo_deg, a palette "
                  "shade_layer or 255 and band_m 0..mosaic_m");
  }
  const auto& m = p.meadow;
  if (!(m.moisture_base >= 1 && m.moisture_base <= 9) ||
      !(m.wet_reach_m >= .5f &&
        static_cast<f64>(m.wet_reach_m) <= scene_gen::k_site_water_reach_m) ||
      !(m.heat_dry >= 0 && m.heat_dry <= 10) || !(m.slope_dry >= 0 && m.slope_dry <= 10) ||
      !(m.hollow_wet >= 0 && m.hollow_wet <= 200) || !(m.light_open >= 1 && m.light_open <= 9) ||
      !(m.light_shade >= 1 && m.light_shade <= 9) || m.day_of_year < 1 || m.day_of_year > 366)
    return fail(error,
                "meadow needs moisture_base 1..9, wet_reach_m 0.5..128, heat_dry and slope_dry "
                "0..10, hollow_wet 0..200, light_open, light_shade 1..9 and day_of_year 1..366");
  entry.forb_base = entry.meshes.size();
  // G140: the one-mesh forbs are the community's now; an entry still naming them is refused rather
  // than read as something it did not say.
  if (!p.forbs.empty()) return fail(error, "forbs is replaced by community (G140)");
  if (p.community.empty()) return true;
  if (p.community.size() > 16 || p.forb_tile_cap > 4096)
    return fail(error, "community needs 1..16 species and forb_tile_cap 0..4096");
  // A plant's ID is its cell's with the top bit set, so the cells must fit in 31 bits.
  const u64 width = static_cast<u64>(static_cast<i64>(p.max_x) - p.min_x + 1);
  const u64 depth = static_cast<u64>(static_cast<i64>(p.max_z) - p.min_z + 1);
  if (width * depth * entry.cells * entry.cells >= k_forb_id_bit)
    return fail(error, "tile window with a community exceeds the 31-bit stable cell ID space");
  // The near meshes first, a member's own or its stand-in's, then the far forms (G140).
  std::string dir;
  const auto authored = [&](const std::string& path) {
    const auto resolved = (std::filesystem::path(context.dir) / path).lexically_normal();
    entry.meshes.push_back({resolved.generic_string(), "meadow", 0});
  };
  const auto generated = [&](const MeadowSpeciesTraits& species, const MeadowPlant& drift,
                             const char* form) {
    if (dir.empty()) dir = recipe_dir(context);
    scene_gen::PlacementMesh mesh;
    if (!stand_in(dir, context.keep, species, drift, form, mesh, error)) return false;
    entry.meshes.push_back(std::move(mesh));
    return true;
  };
  // G167: each stand-in is a drift of the species' plants at its crown's spacing, posed as a field
  // (`meadow`), and a cell draws it at its cover over the drift's share of the cell.
  const f64 cell = static_cast<f64>(p.cell_m);
  const u32 day = m.day_of_year;
  for (const auto& member : p.community) {
    const auto* species = meadow_species(member.species);
    if (species == nullptr)
      return fail(error, "unknown community species '" + member.species + "'");
    entry.community.push_back(species);
    entry.drift_scale.push_back(meadow_drift_scale(*species, cell));
    if (!member.mesh.empty())
      authored(member.mesh);
    else if (!generated(*species, meadow_drift(*species, cell, p.seed, day), "near"))
      return false;
  }
  for (u32 i = 0; i < p.community.size(); ++i) {
    const auto& species = *entry.community[i];
    const u32 thin = meadow_far_thin(species, day);
    entry.far_thin.push_back(thin);
    entry.far_mesh.push_back(entry.meshes.size());
    if (thin == 0) continue;
    if (!p.community[i].far.empty())
      authored(p.community[i].far);
    else if (!generated(species, meadow_far_drift(species, cell, p.seed, day), "far"))
      return false;
  }
  return true;
}
// The stature rule's steepness: `sward_site_form`'s smoothstep of the slope between its thresholds.
f64 steepness(const SwardStature& r, f64 slope_deg) noexcept {
  const f64 lo = static_cast<f64>(r.slope_lo_deg), hi = static_cast<f64>(r.slope_hi_deg);
  if (!(hi > lo)) return slope_deg >= lo ? 1 : 0;
  const f64 t = clamp_to((slope_deg - lo) / (hi - lo), 0, 1);
  return t * t * (3 - 2 * t);
}
// The C library's arctangent rounds differently on MSVC and glibc, and this slope decides the
// form: the sward's own, in plain arithmetic (sward.h).
f64 slope_degrees(f64 slope) noexcept { return sward_atan(slope) * 57.29577951308232; }
// What a patch's cell reads of its site (G137, G140): the niche the community answers to, and the
// form the stature rule picks there, or the nearest form the entry has families for (the other
// habit, then the other stature, then both).
struct CellSite {
  MeadowNiche niche;
  u32 form = 0;
  f64 wet = 0;  // the stature rule's wetness (`meadow_wetness`), which G168's families read too
};
constexpr u32 k_cell_site_fields = scene_gen::k_site_form | scene_gen::k_site_water;
// G137's inputs and G140's (flora.md, "Growth forms by site", "The meadow community"): the site at
// the patch's moved centre (its slope over the site's 10 m baseline, its heat load, curvature and
// distances to water), the paint's wet band and its shade layer's weight, become the niche; the
// stature rule reads the niche's wetness, the site's slope, the shade and the mosaic noise.
CellSite cell_site(const Entry& entry, const scene_gen::Context& context, u32 table,
                   const scene_gen::MaskSample& sample, i64 x_mm, i64 z_mm, u64 random) {
  const auto& p = entry.params;
  const auto& rule = p.stature;
  CellSite out;
  SwardSite site;
  const f64 paint_wet = static_cast<f64>(sample.wetness);
  if (rule.shade_layer != scene_gen::k_mask_no_layer)
    for (u32 ch = 0; ch < scene_gen::k_mask_channels; ++ch)
      if (((table >> (ch * 8)) & 255u) == rule.shade_layer)
        site.shade += static_cast<f64>(sample.weight[ch]);
  const auto here = context.site_mm(x_mm, z_mm, k_cell_site_fields);
  out.niche = meadow_niche(p.meadow, here, paint_wet, site.shade);
  if (entry.forms || entry.wetter_count != 0) out.wet = meadow_wetness(p.meadow, out.niche);
  if (!entry.forms) return out;
  site.wet = out.wet;
  site.slope_deg = slope_degrees(here.slope);
  const u64 base = hash_combine(context.world_seed, p.seed);
  const f64 x = static_cast<f64>(x_mm) * .001, z = static_cast<f64>(z_mm) * .001;
  const f64 scale = static_cast<f64>(rule.mosaic_m);
  // G138: each noise's gradient from the same four nodes, and the cell's two draws (streams 10 and
  // 11 of the patch's hash) for where the band mixes the forms; at band_m 0 neither is read.
  f64 tall_dx = 0, tall_dz = 0, tussock_dx = 0, tussock_dz = 0;
  site.noise_tall =
      sward_mosaic_noise_gradient(hash_combine(base, 0x74616c6cull), x, z, scale, tall_dx, tall_dz);
  site.gradient_tall = std::sqrt(tall_dx * tall_dx + tall_dz * tall_dz);
  site.noise_tussock = sward_mosaic_noise_gradient(hash_combine(base, 0x7475737365ull), x, z, scale,
                                                   tussock_dx, tussock_dz);
  site.gradient_tussock = std::sqrt(tussock_dx * tussock_dx + tussock_dz * tussock_dz);
  site.draw_tall = unit_of(random, 10);
  site.draw_tussock = unit_of(random, 11);
  // **G139, the band where a site field draws the boundary** (flora.md, "Where a site field draws
  // the boundary"). G138's band turns metres into score by the noise's gradient alone, so where the
  // wetness or the slope moves the score the band narrowed to a line. The fields' part of each
  // score is taken again a cell along x and along z, and the band reads the whole score's gradient:
  // the noise's (analytic) plus the fields' (forward differences), as vectors. `sward_site_form`
  // reads a gradient in units of the noise's own (it multiplies by 2 |noise|), so the whole is
  // handed over divided by that; with no field gradient the noise's is handed over as it was.
  const f64 weight = 2 * std::fabs(static_cast<f64>(rule.noise));
  if (rule.band_m > 0 && weight > 0) {
    const i64 h_mm = scene_gen::nearest_mm(static_cast<f64>(p.cell_m));
    const f64 h = static_cast<f64>(h_mm) * .001;
    const auto fields = [&](const scene_gen::SiteSample& s, f64& tall, f64& tussock) {
      const f64 wet = meadow_wetness(p.meadow, meadow_niche(p.meadow, s, paint_wet, site.shade));
      const f64 steep = steepness(rule, slope_degrees(s.slope));
      tall = static_cast<f64>(rule.wet_tall) * wet + static_cast<f64>(rule.steep_tall) * steep;
      tussock =
          static_cast<f64>(rule.wet_tussock) * wet + static_cast<f64>(rule.steep_tussock) * steep;
    };
    f64 tall0 = 0, tussock0 = 0, tall_x = 0, tussock_x = 0, tall_z = 0, tussock_z = 0;
    fields(here, tall0, tussock0);
    fields(context.site_mm(x_mm + h_mm, z_mm, k_cell_site_fields), tall_x, tussock_x);
    fields(context.site_mm(x_mm, z_mm + h_mm, k_cell_site_fields), tall_z, tussock_z);
    const f64 noise = static_cast<f64>(rule.noise);
    const auto whole = [&](f64 field_x, f64 field_z, f64 noise_dx, f64 noise_dz, f64& gradient) {
      if (field_x == 0 && field_z == 0) return;
      const f64 gx = 2 * noise * noise_dx + field_x / h;
      const f64 gz = 2 * noise * noise_dz + field_z / h;
      gradient = std::sqrt(gx * gx + gz * gz) / weight;
    };
    whole(tall_x - tall0, tall_z - tall0, tall_dx, tall_dz, site.gradient_tall);
    whole(tussock_x - tussock0, tussock_z - tussock0, tussock_dx, tussock_dz,
          site.gradient_tussock);
  }
  const u32 form = static_cast<u32>(sward_site_form(rule, site));
  // 1 tall sod, 2 tall tussock, 3 short sod, 4 short tussock.
  const u32 order[4] = {form, form % 2 ? form + 1 : form - 1, form <= 2 ? form + 2 : form - 2,
                        5 - form};
  out.form = form;
  for (const u32 f : order)
    if (!entry.form_families[f].empty()) {
      out.form = f;
      break;
    }
  return out;
}
// The density classes' unbiased stochastic interpolation over one form's families (the pick the
// placement always made, over a list): false where the cell draws no patch.
bool pick_family(const SwardPlacements& p, const Vector<u32>& list, f32 density, u64 random,
                 u32& family) {
  u32 upper = 0;
  while (upper + 1 < list.size() && p.families[list[upper]].density < density)
    ++upper;
  const f32 low = upper == 0 ? 0 : p.families[list[upper - 1]].density;
  const f32 t = (density - low) / (p.families[list[upper]].density - low);
  const f64 unit = static_cast<f64>(random >> 11) / 9007199254740992.0;
  if (unit >= static_cast<f64>(t)) {
    if (upper == 0) return false;
    --upper;
  }
  family = list[upper];
  return true;
}
// **G272, the density share** (grass-sward.md, "Classes that meet within a cell"): the lowest of a
// form's families at or above `density` (every form's last covers 1), and the share of its parts
// that draws `density` — one where the density is the class's. False where the cell draws nothing.
bool share_family(const SwardPlacements& p, const Vector<u32>& list, f32 density, u32& family,
                  f32& share) {
  if (!(density > 0)) return false;
  u32 upper = 0;
  while (upper + 1 < list.size() && p.families[list[upper]].density < density)
    ++upper;
  family = list[upper];
  const f32 at = p.families[family].density;
  share = density >= at ? 1.0f : density / at;
  return true;
}
// **G168, a class by the cell's wetness** (flora.md, "Growth forms by site (G137)"): of `family`
// and those that are its class grown wetter, the wettest at or under `wet` or the next above it,
// by `unit`, a uniform of the cell's own hash, in proportion to where `wet` lies between the two:
// the density classes' unbiased interpolation over the wetness. Under the class's first wetness,
// and for a class with no wetter family, `family` itself.
u32 wet_family(const Entry& entry, u32 family, f64 wet, f64 unit) {
  const auto& families = entry.params.families;
  u32 at = family;
  while (entry.wetter[at] != 0 && static_cast<f64>(families[entry.wetter[at]].site_wet) <= wet)
    at = entry.wetter[at];
  const u32 next = entry.wetter[at];
  if (next == 0) return at;
  const f64 low = static_cast<f64>(families[at].site_wet);
  const f64 high = static_cast<f64>(families[next].site_wet);
  return unit * (high - low) < wet - low ? next : at;
}
// The share's thinning code (`scene_gen::handoff_thinning`; the renderer keeps (31 - code) / 31 of
// the parts), rounded up or down by `unit`, a uniform of the cell's own hash, so a field's codes
// average its share: unbiased, as the pick between classes was, but within a cell's parts rather
// than by whole cells. A share of one is code 0 for every unit.
constexpr u32 k_thin_max = scene_gen::k_handoff_thin_mask >> scene_gen::k_handoff_thin_shift;
u32 thinning_code(f32 share, f64 unit) {
  const f64 code = (1.0 - static_cast<f64>(share)) * static_cast<f64>(k_thin_max) + unit;
  return std::min(static_cast<u32>(code), k_thin_max);
}
// **G275, the far card's step** (grass-sward.md, "The far card's steps (G275)"): the mesh that
// draws `density` in a cell past the pool's reach, where no part can be thinned. The meshes between
// one class of the form and the next are a ladder: the class below whole (nothing under the
// thinnest), the cooked steps of the class above that are denser than it, and the class above
// whole. The density lies between two rungs, and `unit`, a uniform of the cell's own hash, picks
// the upper with the odds that make the two average it: the pick between classes (`pick_family`)
// over a finer ladder, and that pick exactly where a class names no steps. A low `unit` takes the
// denser rung, as it takes the denser thinning code, so the near form and the card round together.
// `k_card_none` where the cell draws no card. `random` picks the variant, as every ring's does.
// G168: the class above and the one below are each drawn by the cell's wetness, `wet_unit` the near
// form's own draw for it. A wetter family has its class's density, so the rungs are the list's.
u32 far_card(const Entry& entry, const Vector<u32>& list, f32 density, u64 random, f64 unit,
             f64 wet, f64 wet_unit) {
  if (!(density > 0)) return k_card_none;
  const auto& families = entry.params.families;
  u32 upper = 0;
  while (upper + 1 < list.size() && families[list[upper]].density < density)
    ++upper;
  const auto grown = [&](u32 first) {
    return entry.wetter_count != 0 ? wet_family(entry, first, wet, wet_unit) : first;
  };
  const u32 above = grown(list[upper]);
  // In sixteenths of the class above.
  const f64 whole = static_cast<f64>(k_sward_card_sixteenths);
  const f64 at = static_cast<f64>(families[above].density);
  const f64 wanted = std::min(whole, whole * static_cast<f64>(density) / at);
  f64 low = upper == 0 ? 0.0 : whole * static_cast<f64>(families[list[upper - 1]].density) / at;
  f64 high = whole;
  u32 low_step = 0, high_step = k_sward_card_sixteenths;  // 0: the class below
  const u32 steps = entry.step_count[above];
  for (u32 k = k_sward_card_sixteenths - steps; k < k_sward_card_sixteenths; ++k) {
    const f64 rung = static_cast<f64>(k);
    if (!(rung > low)) continue;
    if (rung > wanted) {
      high = rung;
      high_step = k;
      break;
    }
    low = rung;
    low_step = k;
  }
  const u32 step = unit * (high - low) < wanted - low ? high_step : low_step;
  if (step == 0 && upper == 0) return k_card_none;
  const u32 family = step == 0 ? grown(list[upper - 1]) : above;
  const u32 variants = families[family].near.size();
  const u32 variant = static_cast<u32>(random % variants);
  if (step == 0 || step == k_sward_card_sixteenths)
    return entry.family_base[family] + variants + variant;
  return entry.step_base[family] + variant * steps + step - (k_sward_card_sixteenths - steps);
}
// The layer's painted density in a mask sample (the words' first holds each channel's layer).
f32 layer_density(std::span<const u32> words, const scene_gen::MaskSample& sample, u32 layer) {
  f32 density = 0;
  for (u32 ch = 0; ch < scene_gen::k_mask_channels; ++ch)
    if (((words[0] >> (ch * 8)) & 255u) == layer) density += sample.weight[ch];
  return density;
}
// **G278** (grass-sward.md, "A painted edge that is not the cell grid"): the paint at a 3 x 3 of a
// cell's points — its corners, its sides' middles and its centre, `out[3 * j + i]` at world x
// offset (i - 1) and z offset (j - 1) half cells — read from the words of the mask tile that holds
// its centre (a cell of the tiles' grid lies within one mask tile, its far side on the tile's last
// points). On the walked meadow's half-metre mask the nine are mask points.
void cell_paint(const scene_gen::GroundMaskInfo& info, std::span<const u32> words,
                const scene_gen::MaskTileRef& centre, u32 layer, f64 cell_m, f32 (&out)[9]) {
  const f64 step = .5 * cell_m * 1000.0 / static_cast<f64>(info.spacing_mm);
  const f64 last = static_cast<f64>(info.cells);
  const auto point = [&](i64 whole, f64 frac, f64 by, i64& at, f64& part) {
    const f64 p = std::clamp(static_cast<f64>(whole) + frac + by, 0.0, last);
    at = std::min(static_cast<i64>(p), static_cast<i64>(info.cells) - 1);
    part = p - static_cast<f64>(at);
  };
  for (u32 j = 0; j < 3; ++j) {
    for (u32 i = 0; i < 3; ++i) {
      scene_gen::MaskTileRef ref = centre;
      point(centre.point_x, centre.frac_x, (static_cast<f64>(i) - 1.0) * step, ref.point_x,
            ref.frac_x);
      point(centre.point_z, centre.frac_z, (static_cast<f64>(j) - 1.0) * step, ref.point_z,
            ref.frac_z);
      out[3 * j + i] = layer_density(words, scene_gen::mask_sample(info, words, ref, 0), layer);
    }
  }
}
// **G308, stage 1** (docs/experiments/sward-brush-paint.md,
// "How a shared patch is cut below the cell"):
// the paint at the texels of a cell's block, in the world's frame (texel (i, j) of `side` at world
// x offset (i + 0.5) pitch - half from the cell's centre, z likewise), `out[side * j + i]`. Through
// the level's point read where its provider has one, the shapes exact at the texel; otherwise the
// mask tile's bilinear, as `cell_paint` reads its nine, from the words of the tile that holds the
// centre (its far side on the tile's last points).
void block_paint(const scene_gen::GroundMasks& masks, const scene_gen::GroundMaskInfo& info,
                 std::span<const u32> words, const scene_gen::MaskTileRef& centre, u32 layer,
                 i64 x_mm, i64 z_mm, f64 cell_m, u32 side, f32* out) {
  const f64 pitch = cell_m / static_cast<f64>(side);
  const f64 per_point = 1000.0 / static_cast<f64>(info.spacing_mm);
  const f64 last = static_cast<f64>(info.cells);
  const auto point = [&](i64 whole, f64 frac, f64 by, i64& at, f64& part) {
    const f64 p = std::clamp(static_cast<f64>(whole) + frac + by, 0.0, last);
    at = std::min(static_cast<i64>(p), static_cast<i64>(info.cells) - 1);
    part = p - static_cast<f64>(at);
  };
  for (u32 j = 0; j < side; ++j) {
    const f64 dz = (static_cast<f64>(j) + .5) * pitch - .5 * cell_m;
    for (u32 i = 0; i < side; ++i) {
      const f64 dx = (static_cast<f64>(i) + .5) * pitch - .5 * cell_m;
      f32& v = out[side * j + i];
      if (masks.ops->point != nullptr) {
        const f64 ox = dx * 1000.0, oz = dz * 1000.0;
        const f64 wx = std::floor(ox), wz = std::floor(oz);
        v = 0.0f;
        if (!masks.ops->point(masks.state, x_mm + static_cast<i64>(wx), ox - wx,
                              z_mm + static_cast<i64>(wz), oz - wz, layer, v))
          v = 0.0f;
        continue;
      }
      scene_gen::MaskTileRef ref = centre;
      point(centre.point_x, centre.frac_x, dx * per_point, ref.point_x, ref.frac_x);
      point(centre.point_z, centre.frac_z, dz * per_point, ref.point_z, ref.frac_z);
      v = layer_density(words, scene_gen::mask_sample(info, words, ref, 0), layer);
    }
  }
}
// The world texel a patch's texel (i, j) lies on under `quarter` quarter turns of the patch's yaw
// (`patch_rotation` takes the patch's (x, z) to the world's (x cos + z sin, z cos - x sin)): a
// square block's texel centres map onto texel centres, so the block is the world's permuted.
u32 block_world_texel(u32 quarter, u32 i, u32 j, u32 side) {
  const u32 n = side - 1u;
  switch (quarter % 4u) {
    case 1: return side * (n - i) + j;
    case 2: return side * (n - j) + (n - i);
    case 3: return side * i + (n - j);
    default: return side * j + i;
  }
}
// A cell is an edge where its paint spans at least 0.6 of the class at its densest point (the
// trail's 0 to 255 spans the whole class, the blob's 0 to 42 two thirds of the quarter class; a
// graded field of 0.42 a metre, the forms' pinned fixture, 0.56 at most) and the edge's shape at
// its best turn misses the paint by at most half what the even share does (squared, over an 8 x 8
// of the cell's points). A gradient over metres spans a few hundredths of a class a cell and stays
// even.
constexpr f32 k_edge_span = .6f;
constexpr f32 k_edge_fit = .5f;
constexpr u32 k_edge_grid = 8;
// G278: whether the cell with paint `paint` (`cell_paint`'s, the bank's factor applied) draws as an
// edge: the class at or above its densest point, its amplitude (whole, or two thirds where the
// paint's rise is that much under the class, rounded between them by `unit`), and the line's
// direction (along one of the patch's axes or its diagonal, under a whole number of quarter turns
// tried from `hashed` on) and place that lay `scene_gen::edge_share` nearest the paint. False, and
// nothing set, where the cell stays even.
//
// **G282** (grass-sward.md, "A step between two covers"): the shape keeps nothing past its line, so
// it lays the paint's rise above the cell's thinnest point, `thinnest`, and the sward draws that
// cover beneath it as an even patch of its own (the placement loop). Where the far side is bare
// ground (a trail's edge) that point is 0 and every value here is G278's to the bit; where it is a
// thinner cover (the blob's border, 42 of 255 against full) the shape drew bare wedges over it.
bool fit_edge(const SwardPlacements& p, const Vector<u32>& list, const f32 (&paint)[9], f64 unit,
              u32 hashed, u32& family, u32& code, u32& quarter, f32& thinnest) {
  f32 hi = paint[0], lo = paint[0];
  for (const f32 v : paint) {
    hi = std::max(hi, v);
    lo = std::min(lo, v);
  }
  u32 top = 0;
  f32 unused = 1.0f;
  if (!share_family(p, list, hi, top, unused)) return false;
  const f32 at = p.families[top].density;
  if (!((hi - lo) / at >= k_edge_span)) return false;
  const f32 rise = std::min(1.0f, (hi - lo) / at);
  const bool whole = rise >= 1.0f - 1e-6f ||
                     (rise > 2.0f / 3.0f && unit < static_cast<f64>((rise - 2.0f / 3.0f) * 3.0f));
  // The paint's rise over the floor at an 8 x 8 of the cell's points, a share of the class: the
  // nine read bilinearly.
  f32 want[k_edge_grid * k_edge_grid];
  f32 x_of[k_edge_grid];
  f32 mean = 0;
  for (u32 n = 0; n < k_edge_grid; ++n)
    x_of[n] = (static_cast<f32>(n) + 0.5f) / static_cast<f32>(k_edge_grid) - 0.5f;
  for (u32 j = 0; j < k_edge_grid; ++j) {
    for (u32 i = 0; i < k_edge_grid; ++i) {
      const f32 gx = 2.0f * (x_of[i] + 0.5f), gz = 2.0f * (x_of[j] + 0.5f);
      const u32 ci = gx < 1.0f ? 0u : 1u, cj = gz < 1.0f ? 0u : 1u;
      const f32 fx = gx - static_cast<f32>(ci), fz = gz - static_cast<f32>(cj);
      const f32 v = (paint[3 * cj + ci] * (1 - fx) + paint[3 * cj + ci + 1] * fx) * (1 - fz) +
                    (paint[3 * cj + 3 + ci] * (1 - fx) + paint[3 * cj + 3 + ci + 1] * fx) * fz;
      want[k_edge_grid * j + i] = std::min(1.0f, (v - lo) / at);
      mean += want[k_edge_grid * j + i] / static_cast<f32>(k_edge_grid * k_edge_grid);
    }
  }
  f32 even = 0;
  for (const f32 v : want)
    even += (v - mean) * (v - mean);
  // `patch_rotation`'s yaw takes the patch's (x, z) to the world's (x cos + z sin, z cos - x sin);
  // a world point is in the patch's frame at (x cos - z sin, x sin + z cos).
  constexpr f32 k_cos[4] = {1, 0, -1, 0}, k_sin[4] = {0, 1, 0, -1};
  f32 best = 0;
  u32 chosen = 0, turn = 4;
  for (u32 k = 0; k < 4; ++k) {
    const u32 q = (hashed + k) % 4;
    for (u32 shape = 0; shape < 16; ++shape) {
      const u32 c = (whole ? 16u : 0u) | shape;
      f32 miss = 0;
      for (u32 j = 0; j < k_edge_grid; ++j) {
        for (u32 i = 0; i < k_edge_grid; ++i) {
          const f32 lx = x_of[i] * k_cos[q] - x_of[j] * k_sin[q];
          const f32 lz = x_of[i] * k_sin[q] + x_of[j] * k_cos[q];
          const f32 d = scene_gen::edge_share(c, lx, lz) - want[k_edge_grid * j + i];
          miss += d * d;
        }
      }
      if (turn == 4 || miss < best) {
        best = miss;
        chosen = c;
        turn = q;
      }
    }
  }
  if (!(best <= k_edge_fit * even)) return false;
  family = top;
  code = chosen;
  quarter = turn;
  thinnest = lo;
  return true;
}
// G308: whether a cell whose block paint is `texels` (`block_paint`'s, the world's frame, before
// the bank's factor) lays a block: uneven where a texel differs from the texels' mean by more than
// one step of 255. Then the class at or above its densest texel, and each texel of the patch's
// frame (turned by `quarter`, `block_world_texel`) its paint over that class, of 255. False, and
// nothing set, where the cell stays even.
bool lay_block(const SwardPlacements& p, const Vector<u32>& list, f32* texels, u32 side, f32 bank,
               u32 quarter, f32 half_m, u32& family, scene_gen::PaintBlock& block) {
  const u32 count = side * side;
  f32 hi = 0, mean = 0;
  for (u32 t = 0; t < count; ++t) {
    texels[t] *= bank;
    hi = std::max(hi, texels[t]);
    mean += texels[t];
  }
  mean /= static_cast<f32>(count);
  bool uneven = false;
  for (u32 t = 0; t < count; ++t)
    uneven = uneven || std::fabs(texels[t] - mean) > 1.0f / 255.0f;
  u32 top = 0;
  f32 unused = 1.0f;
  if (!uneven || !share_family(p, list, hi, top, unused)) return false;
  const f32 at = p.families[top].density;
  block.half_m = half_m;
  block.side = side;
  for (u32 j = 0; j < side; ++j) {
    for (u32 i = 0; i < side; ++i) {
      const f32 v = std::min(1.0f, texels[block_world_texel(quarter, i, j, side)] / at);
      block.share[side * j + i] = static_cast<u8>(v * 255.0f + 0.5f);
    }
  }
  family = top;
  return true;
}
// G308 stage 2: the thinning code a block's patch carries in its `handoff` — the block's mean share,
// one at least and short of the code that draws nothing — so a reader that has no block (the
// resolve's canopy, the far field's rest, a host with no paint pool) thins it evenly to its mean,
// and every reader asks it part by part as a thinned patch. A reader with the block reads its share
// in place of the code's (gfx::paint_pool_share).
u32 block_thinning(const scene_gen::PaintBlock& block) {
  const u32 count = block.side * block.side;
  f32 mean = 0;
  for (u32 t = 0; t < count; ++t)
    mean += static_cast<f32>(block.share[t]);
  mean /= 255.0f * static_cast<f32>(count);
  return std::clamp(thinning_code(mean, 0.5), 1u, k_thin_max - 1u);
}
// G257 (grass-sward.md, "Cells that tile and a ground image that wraps"): a cell whose density lies
// within half a step of the mask's 8 bits of a class's is that class's — the nearest code to the
// class, on either side (128 of 255 is 0.50196, 127 is 0.49804, both half a step from 0.5) — and a
// sliver over half a step, so that a code exactly half a step away is not lost to the f32 sum.
constexpr f32 k_settle = 0.5f / 255.0f + 1e-6f;
// The class a cell settles on at `density`, or a negative value where it lies between classes: the
// top class (every form's last family covers weight 1) or, where the entry names no forms, any
// family's own density. Where no bank thins it a settled cell draws its class for certain (the pick
// is given the class's own density, not the mask's code beside it, which at 64 of 255 drew the
// upper class in 0.4 % of cells), so its neighbours of the same code draw the same class and its
// patch can tile them. A bank's thinning multiplies the density after the settle, so there a
// settled cell may draw a lower class or nothing, still at its centre on a quarter turn.
f32 settled_class(const Entry& entry, f32 density) {
  if (density >= 1.0f - k_settle) return 1.0f;
  if (entry.forms) return -1.0f;
  for (const auto& family : entry.params.families)
    if (std::fabs(density - family.density) <= k_settle) return family.density;
  return -1.0f;
}
// G275: the families' steps, read where `far_share` is on alone, after every mesh the entry had.
bool open_steps(Entry& entry, const scene_gen::Context& context, std::string* error) {
  const auto& p = entry.params;
  if (p.far_share == SwardFarShare::off) return true;
  if (static_cast<u32>(p.far_share) > static_cast<u32>(SwardFarShare::quartered))
    return fail(error, "unknown far_share");
  bool any = false;
  for (const auto& family : p.families) {
    const u32 cards = family.cards.size();
    const u32 steps = family.steps.size() / cards;
    if (family.steps.size() != steps * cards || steps >= k_sward_card_sixteenths)
      return fail(error, "a family's steps are the same number for each of its cards, 0..15");
    entry.step_base.push_back(entry.meshes.size());
    entry.step_count.push_back(steps);
    any = any || steps != 0;
    for (const auto& path : family.steps) {
      if (path.empty()) return fail(error, "empty family mesh path");
      const auto resolved = (std::filesystem::path(context.dir) / path).lexically_normal();
      entry.meshes.push_back({resolved.generic_string(), "sward", 0});
    }
  }
  return any || fail(error, "far_share needs a family that names steps");
}
// G246 (docs/experiments/sward-band-by-leaf-width.md): the entry's own hand-off band, declared on
// every mesh of its families, near forms and cards alike, so the two forms of a patch share one
// band. Called once every mesh is in the list; the community's have no role and are left as they
// are. No placement is touched, with the band named or not. Nothing at all where it is not named.
bool declare_band(Entry& entry, std::string* error) {
  const auto& p = entry.params;
  if (p.handoff_leaf_px == 0) return true;
  if (!(p.handoff_leaf_px >= .1f && p.handoff_leaf_px <= 8))
    return fail(error, "handoff_leaf_px must be 0 or 0.1..8");
  if (!(p.leaf_width_mm >= .1f && p.leaf_width_mm <= 100))
    return fail(error, "leaf_width_mm must be 0.1..100");
  if (!(p.handoff_fade >= .05f && p.handoff_fade <= 1))
    return fail(error, "handoff_fade must be 0.05..1");
  const scene_gen::HandoffBand band{p.leaf_width_mm * .001f / p.handoff_leaf_px, p.handoff_fade};
  for (scene_gen::PlacementMesh& mesh : entry.meshes)
    if (mesh.name == "sward") mesh.handoff = band;
  return true;
}
// G366: how wide the entry's leaves are drawn, said on every mesh of its families, near forms,
// cards and steps alike, band named or not. A number out of the field's range is refused by
// `declare_band` where the band is named, as it always was, and here says nothing, which leaves
// the entry's blades as they are drawn with every switch that reads it off.
void declare_leaf_width(Entry& entry) noexcept {
  const f32 mm = entry.params.leaf_width_mm;
  if (!(mm >= .1f && mm <= 100)) return;
  for (scene_gen::PlacementMesh& mesh : entry.meshes)
    if (mesh.name == "sward") mesh.leaf_width_m = mm * .001f;
}
bool open(const JsonValue& params, const scene_gen::Context& context, void** state,
          std::string* error) {
  *state = nullptr;
  auto entry = std::make_unique<Entry>();
  schema::ReadContext read;
  if (!schema::from_json(entry->params, params, read) || !read.ok())
    return fail(error, "invalid engine.flora.SwardPlacements");
  const auto& p = entry->params;
  if ((p.cell_m != 1 && p.cell_m != 2) || !(context.tile_size >= p.cell_m) ||
      context.tile_size > 1024 || std::fmod(context.tile_size, p.cell_m) != 0)
    return fail(error, "cell_m must be 1 or 2 and divide the tile size (at most 1024 m)");
  entry->cells = static_cast<u32>(context.tile_size / p.cell_m);
  if (!(p.max_tilt_deg >= 0 && p.max_tilt_deg <= 45))
    return fail(error, "max_tilt_deg must be 0..45");
  if (p.min_x > p.max_x || p.min_z > p.max_z || p.layer >= scene_gen::k_mask_max_palette)
    return fail(error, "invalid tile window or palette layer");
  const u64 width = static_cast<u64>(static_cast<i64>(p.max_x) - p.min_x + 1);
  const u64 depth = static_cast<u64>(static_cast<i64>(p.max_z) - p.min_z + 1);
  const u64 tile_cells = static_cast<u64>(entry->cells) * entry->cells;
  if (width > 0xffffffffull / depth || width * depth > 0xffffffffull / tile_cells)
    return fail(error, "tile window exceeds the nonzero 32-bit stable cell ID space");
  if (p.families.empty() || p.families.size() > 16)
    return fail(error, "need 1..16 ascending density families");
  f32 previous[k_forms] = {};
  u32 last[k_forms] = {};  // G168: each form's last family, a class's wettest so far
  entry->wetter.resize(p.families.size(), 0u);
  for (u32 index = 0; index < p.families.size(); ++index) {
    const auto& family = p.families[index];
    const u32 form = static_cast<u32>(family.form);
    if (form >= k_forms) return fail(error, "unknown family form");
    if (!(family.site_wet >= 0 && family.site_wet <= 1))
      return fail(error, "a family's site_wet is 0..1");
    // G168: the density of the form's last family, more wetness: that class grown wetter.
    const bool wetter = !entry->form_families[form].empty() && family.density == previous[form] &&
                        family.site_wet > p.families[last[form]].site_wet;
    if (!((family.density > previous[form] || wetter) && family.density <= 1) ||
        family.near.empty() || family.near.size() > 16 || family.cards.size() != family.near.size())
      return fail(error, "families need ascending density and equal near/cards lists (1..16)");
    previous[form] = family.density;
    if (wetter) {
      entry->wetter[last[form]] = index;
      ++entry->wetter_count;
    } else {
      entry->form_families[form].push_back(index);
    }
    last[form] = index;
    entry->family_base.push_back(entry->meshes.size());
    for (const auto* paths : {&family.near, &family.cards}) {
      for (const auto& path : *paths) {
        if (path.empty()) return fail(error, "empty family mesh path");
        const auto resolved = (std::filesystem::path(context.dir) / path).lexically_normal();
        entry->meshes.push_back({resolved.generic_string(), "sward", 0});
      }
    }
  }
  if (!open_forms(*entry, context, error) || !open_steps(*entry, context, error)) return false;
  scene_gen::GroundMasks masks;
  if (!context.ground.masks(masks, error)) return false;
  if (!masks.valid()) return fail(error, "requires the cooked terrain mask level");
  // Last, so that whatever this function opens before it is in the list: a mesh pushed after it
  // would hand over in the session's band beside a patch that hands over in the entry's.
  if (!declare_band(*entry, error)) return false;
  declare_leaf_width(*entry);
  *state = entry.release();
  return true;
}
void close(void* state) noexcept { delete static_cast<Entry*>(state); }
bool occupies(const void* state, scene_gen::TileCoord tile) noexcept {
  const auto& p = static_cast<const Entry*>(state)->params;
  return tile.x >= p.min_x && tile.x <= p.max_x && tile.z >= p.min_z && tile.z <= p.max_z;
}
u8 representation(const void*, const scene_gen::Context& context) noexcept {
  return context.ring == scene_gen::k_no_ring ? 0 : std::min<u8>(context.ring, 2);
}
bool meshes(void* state, const scene_gen::Context&, Vector<scene_gen::PlacementMesh>& out,
            std::string*) {
  out = static_cast<const Entry*>(state)->meshes;
  return true;
}
// G140, the meadow's community (G137's forbs before it): a cell that drew a patch draws one drift,
// its species by the odds its niche gives the community — stream 4 of the patch's hash, its top
// 16 bits against the odds' running sum in 1/65536 (G167: each cover over the drift's share of the
// cell, `meadow_drift_odds`), so a species covers its cover's share of the ground at its crown's
// density and a cell past the sum holds grass alone. Within 0.35 of a cell a side of the patch's
// moved centre, so inside the circle the patch cleared earlier structures by, and asked of the
// exclusion at its own point. Upright (a herb grows vertical) and turned by stream 7; its rank
// among a tile's from stream 9.
//
// **The far ring** (representation 1) draws the same plant in the same cell and keeps one in
// `meadow_far_thin` of a flowering species' (stream 12), as its far form: the heads of that many
// plants on one stem, leafless, their coloured area kept (`meadow_far_herb`). A species with no
// flowers has no far form; the sward's card is its colour there.
struct Forb {
  u64 rank = 0;
  u32 plants = 1;  // how many plants it stands for
  scene_gen::Placement placed;
};
void add_forb(const Entry& entry, const scene_gen::Context& context, u64 random, u32 id, f64 px,
              f64 pz, const MeadowNiche& niche, bool far, Vector<Forb>& forbs) {
  const auto& p = entry.params;
  u32 covers[16] = {};
  const u32 count = entry.community.size();
  meadow_drift_odds({entry.community.data(), count}, {entry.drift_scale.data(), count}, niche,
                    {covers, count});
  const u32 draw = static_cast<u32>(hash_combine(random, 4) >> 48);
  u32 sum = 0, species = count;
  for (u32 i = 0; i < count; ++i) {
    sum += covers[i];
    if (draw < sum) {
      species = i;
      break;
    }
  }
  if (species == count) return;
  const u32 thin = far ? entry.far_thin[species] : 1;
  if (thin == 0 || hash_combine(random, k_far_stream) % thin != 0) return;
  const f64 cell = static_cast<f64>(p.cell_m);
  const f64 fx = px + (unit_of(random, 5) * 2 - 1) * .35 * cell;
  const f64 fz = pz + (unit_of(random, 6) * 2 - 1) * .35 * cell;
  const i64 fx_mm = scene_gen::nearest_mm(fx), fz_mm = scene_gen::nearest_mm(fz);
  if (context.excluded_mm(fx_mm, fz_mm)) return;
  Forb forb;
  forb.rank = hash_combine(random, 9);
  forb.placed.id = id | k_forb_id_bit;
  forb.plants = thin;
  forb.placed.mesh = far ? entry.far_mesh[species] : entry.forb_base + species;
  forb.placed.position = {fx, context.ground.surface_mm(fx_mm, fz_mm), fz};
  forb.placed.rotation = quat_from_axis_angle(
      Vec3::unit_y(), static_cast<f32>(unit_of(random, 7) * 6.283185307179586));
  forbs.push_back(forb);
}
// A tile keeps at most `forb_tile_cap` drifts, those of lowest rank (G167: a budget lever only,
// since a drift is the field kind and runs no pose table; the default keeps every one), and appends
// them after the patches in their cells' order, so the answer is the tile's whatever the request
// order. A far form counts as the drifts it stands for, so both rings hold the same flowers a tile
// at the cap.
void keep_forbs(const Entry& entry, Vector<Forb>& forbs, scene_gen::Placements& out) {
  if (forbs.empty()) return;
  const u64 cap = entry.params.forb_tile_cap;
  u64 total = 0;
  for (const auto& forb : forbs)
    total += forb.plants;
  if (total > cap) {
    std::sort(forbs.begin(), forbs.end(), [](const Forb& a, const Forb& b) {
      return a.rank != b.rank ? a.rank < b.rank : a.placed.id < b.placed.id;
    });
    u32 kept = 0;
    u64 sum = 0;
    while (kept < forbs.size() && sum + forbs[kept].plants <= cap)
      sum += forbs[kept++].plants;
    forbs.resize(kept);
    std::sort(forbs.begin(), forbs.end(),
              [](const Forb& a, const Forb& b) { return a.placed.id < b.placed.id; });
  }
  for (const auto& forb : forbs)
    out.instances.push_back(forb.placed);
}
// **Where a call's time goes** (T172-2; scene_collision.md, "Where the sward's tile waits"): the
// wall time of the mask reads, the site, the ground, the exclusion and the forbs, summed over a
// call's cells and handed to the startup trace as one stage's detail when a trace is on. Read
// nowhere else: with no trace it costs one relaxed load a call.
struct TileSplit {
  enum : u32 { k_masks, k_site, k_ground, k_exclusion, k_forbs, k_parts };
  bool on = profiling::trace_enabled();
  i64 start = on ? profiling::trace_now_ns() : 0;
  i64 ns[k_parts] = {};
  u32 mask_reads = 0;
  // The time of one scope, charged to `part` however the scope is left.
  struct Timed {
    TileSplit& split;
    u32 part;
    i64 from;
    Timed(TileSplit& s, u32 k) noexcept
        : split(s), part(k), from(s.on ? profiling::trace_now_ns() : 0) {}
    ~Timed() {
      if (split.on) split.ns[part] += profiling::trace_now_ns() - from;
    }
    Timed(const Timed&) = delete;
    Timed& operator=(const Timed&) = delete;
  };
  void report(u32 cells, u32 placed) const {
    if (!on) return;
    const f64 total = static_cast<f64>(profiling::trace_now_ns() - start) * 1e-6;
    f64 parts = 0;
    for (const i64 v : ns)
      parts += static_cast<f64>(v) * 1e-6;
    char detail[256];
    std::snprintf(detail, sizeof(detail),
                  "masks %.2f ms (%u reads), site %.2f, ground %.2f, exclusion %.2f, forbs %.2f, "
                  "other %.2f, total %.2f, cells %u, placed %u",
                  static_cast<f64>(ns[k_masks]) * 1e-6, mask_reads,
                  static_cast<f64>(ns[k_site]) * 1e-6, static_cast<f64>(ns[k_ground]) * 1e-6,
                  static_cast<f64>(ns[k_exclusion]) * 1e-6, static_cast<f64>(ns[k_forbs]) * 1e-6,
                  total - parts, total, cells, placed);
    const profiling::TraceStage stage("sward split", detail);
  }
};
bool tile(void* state, scene_gen::TileCoord at, const scene_gen::Context& context,
          scene_gen::Placements& out, std::string* error) {
  out.clear();
  out.kind = representation(state, context);
  if (out.kind >= 2 || !occupies(state, at)) return true;
  const auto& entry = *static_cast<const Entry*>(state);
  const auto& p = entry.params;
  TileSplit split;
  scene_gen::GroundMasks masks;
  if (!context.ground.masks(masks, error)) return false;
  scene_gen::GroundMaskInfo info;
  if (!masks.valid() || masks.ops->info == nullptr || masks.ops->tile == nullptr ||
      !masks.ops->info(masks.state, info) || info.spacing_mm <= 0 || info.cells < 1 ||
      (info.cells & (info.cells - 1)) != 0 || info.cells > 1024 || p.layer >= info.palette)
    return fail(error, "invalid or missing mask level/layer");
  // **One read of each mask tile a call covers** (T172-2; flora.md, "Grass sward (G90)"): the
  // cells walk x within z, so a row of cells crosses every mask tile of its row of mask tiles, and
  // the next row crosses them again. Keeping the last tile alone read each one once per row of
  // cells — 512 reads for the 64 mask tiles of a 64 m tile over the forest's 8 m mask tiles, each
  // a turn of the level's one lock, and a refill of its read window whenever another thread had
  // moved it. The row of mask tiles the cells are in is kept whole instead, each tile read when a
  // cell first needs it, so a call reads each tile it covers once and in the archive's order.
  const u32 n = scene_gen::mask_tile_words(info.cells);
  const auto tx_of = [&](u32 x) {
    const f64 wx = static_cast<f64>(at.x) * static_cast<f64>(context.tile_size) +
                   (x + .5) * static_cast<f64>(p.cell_m);
    return scene_gen::mask_tile_of(info, scene_gen::nearest_mm(wx), 0, 0, 0).tx;
  };
  const i32 row_tx0 = tx_of(0);
  const u32 row_span = static_cast<u32>(tx_of(entry.cells - 1) - row_tx0) + 1;
  Vector<u32> row_words(row_span * n);
  Vector<u8> row_state(row_span, u8{0});  // 0 not read, 1 read, 2 none there
  i32 row_tz = 0;
  bool row_set = false;
  Vector<Forb> forbs;
  Vector<Quat> card_turns;  // ring 0: each near form's card's turn, in the near forms' order
  // G275 (grass-sward.md, "The far card's steps (G275)"): in the two rings that draw cards of a
  // streamed world, an evenly painted cell's card is the cooked step nearest its paint's share.
  const bool far_share = p.far_share != SwardFarShare::off && context.ring <= 1;
  const bool far_centred = far_share && p.far_share != SwardFarShare::moved;
  const bool far_quartered = far_share && p.far_share == SwardFarShare::quartered;
  Vector<u32> card_meshes;  // ring 0 with `far_share`: each near form's card (`hand_off`)
  // G308: a cell's block paint, the world's frame, kept for the call (empty with blocks off).
  Vector<f32> texels(
      p.paint_blocks ? scene_gen::k_paint_block_max_side * scene_gen::k_paint_block_max_side : 0u);
  scene_gen::PaintBlock block;  // G308: the block a cell lays, written whole by `lay_block`
  const u64 width = static_cast<u64>(static_cast<i64>(p.max_x) - p.min_x + 1);
  const u64 tile_id = static_cast<u64>(static_cast<i64>(at.z) - p.min_z) * width +
                      static_cast<u64>(static_cast<i64>(at.x) - p.min_x);
  for (u32 z = 0; z < entry.cells; ++z) {
    for (u32 x = 0; x < entry.cells; ++x) {
      const f64 wx = static_cast<f64>(at.x) * static_cast<f64>(context.tile_size) +
                     (x + .5) * static_cast<f64>(p.cell_m);
      const f64 wz = static_cast<f64>(at.z) * static_cast<f64>(context.tile_size) +
                     (z + .5) * static_cast<f64>(p.cell_m);
      const i64 x_mm = scene_gen::nearest_mm(wx), z_mm = scene_gen::nearest_mm(wz);
      // Check in i64 before mask_tile_of narrows its tile coordinates to i32. An unrelated
      // distant placement window must not wrap into the authored mask level.
      const i64 mask_x =
          scene_gen::mask_floor_div(scene_gen::mask_floor_div(x_mm, info.spacing_mm), info.cells);
      const i64 mask_z =
          scene_gen::mask_floor_div(scene_gen::mask_floor_div(z_mm, info.spacing_mm), info.cells);
      if (mask_x < info.tile_min_x || mask_x > info.tile_max_x || mask_z < info.tile_min_z ||
          mask_z > info.tile_max_z)
        continue;
      const auto ref = scene_gen::mask_tile_of(info, x_mm, 0, z_mm, 0);
      if (!row_set || ref.tz != row_tz) {
        row_set = true;
        row_tz = ref.tz;
        std::fill(row_state.begin(), row_state.end(), u8{0});
      }
      const u32 slot = static_cast<u32>(ref.tx - row_tx0);
      const std::span<u32> words(row_words.data() + static_cast<usize>(slot) * n, n);
      if (row_state[slot] == 0) {
        const TileSplit::Timed timed(split, TileSplit::k_masks);
        ++split.mask_reads;
        row_state[slot] = masks.ops->tile(masks.state, ref.tx, ref.tz, words) ? 1 : 2;
      }
      if (row_state[slot] != 1) continue;
      const auto sample = scene_gen::mask_sample(info, words, ref, 0);
      f32 density = layer_density(words, sample, p.layer);
      // G278 (grass-sward.md, "A painted edge that is not the cell grid"): where the pool poses the
      // patch, a 1 m cell's paint at nine points, read before its centre decides anything, so a
      // cell a painted edge crosses may draw though its centre reads none.
      const bool shared = out.kind == 0;
      f32 paint[9] = {};
      bool crossed = false;
      // G308: with blocks, the block's texels in the world's frame are read where the nine were.
      const bool blocked = shared && p.paint_blocks;
      const u32 side =
          blocked ? static_cast<u32>(p.cell_m / scene_gen::k_paint_block_pitch_m + 0.5f) : 0u;
      if (blocked) {
        block_paint(masks, info, words, ref, p.layer, x_mm, z_mm, static_cast<f64>(p.cell_m), side,
                    texels.data());
        // The cell's density is its texels' mean, so an even cell reads the paint the block would
        // (the point read's, where the provider has one) and not the lattice's at its centre.
        f32 mean = 0;
        for (u32 t = 0; t < side * side; ++t) {
          crossed = crossed || texels[t] != texels[0];
          mean += texels[t];
        }
        density = mean / static_cast<f32>(side * side);
      } else if (shared && p.cell_m == 1) {
        cell_paint(info, words, ref, p.layer, 1.0, paint);
        for (const f32 v : paint)
          crossed = crossed || v != paint[4];
      }
      if (!(density > 0) && !crossed) continue;
      const u32 id =
          static_cast<u32>(tile_id * entry.cells * entry.cells + z * entry.cells + x + 1);
      const u64 random = hash_combine(hash_combine(context.world_seed, p.seed), id);
      // The patch's own place, turn and lean come from independent streams of the same hash, so
      // they are the patch's whatever the ring, the tile order or the density that kept it. The
      // centre moves up to `k_jitter` of a cell a side: a patch's half-diagonal is the same at
      // any yaw, so the exclusion below tests the *moved* centre against the same radius and the
      // whole patch still clears an earlier structure. (A quarter cell keeps neighbours' edges
      // within half a cell of touching; their leaves overhang the rest.)
      const f64 cell = static_cast<f64>(p.cell_m);
      // G257 (grass-sward.md, "Cells that tile and a ground image that wraps"): a cell whose class
      // is certain stands at its centre, turned a whole number of quarter turns, so that a run of
      // such cells tiles the ground with no gap between patches — turned freely and moved, square
      // patches left 0.16 of a full field bare, and the flat ground image read through the gaps
      // as lighter polygons at a walker's eye. A cell between two classes keeps the free turn and
      // the move, which break up the edge where the classes mix. The density is the mask's alone:
      // a bank's thinning keeps or drops a patch and never moves the ones it keeps.
      const f32 settled_at = settled_class(entry, density);
      if (settled_at >= 0) density = settled_at;
      // G272 (grass-sward.md, "Classes that meet within a cell"): where the pool poses the patch —
      // the inner ring and a read outside a world, `out.kind` 0 — no cell's class is a pick any
      // more: it draws the lowest class at or above its density, thinned to it by the share, so
      // every such cell is certain and tiles as G257's settled ones do. Ring 1's cards are past
      // the pool's reach and keep the pick, the free turn and the move; with G275's `far_share`
      // they draw a cooked step in every cell too, and stand at its centre unless it says `moved`.
      const bool settled = settled_at >= 0 || shared || far_centred;
      // The forbs' drift keeps the place it had in every ring: the moved centre where the class is
      // not certain.
      const f64 bx = settled_at >= 0 ? wx : wx + (unit_of(random, 1) * 2 - 1) * k_jitter * cell;
      const f64 bz = settled_at >= 0 ? wz : wz + (unit_of(random, 2) * 2 - 1) * k_jitter * cell;
      const f64 px = settled ? wx : bx;
      const f64 pz = settled ? wz : bz;
      bool excluded = false;
      f32 bank = 1.0f;  // G135's factor at the patch, which an edge's paint takes too (G278)
      {
        const TileSplit::Timed timed(split, TileSplit::k_exclusion);
        for (const auto& earlier : context.earlier) {
          if (!(earlier.radius > 0)) continue;
          const f64 dx = px - static_cast<f64>(earlier.x_mm) * .001;
          const f64 dz = pz - static_cast<f64>(earlier.z_mm) * .001;
          // The full patch clears earlier structures, not merely its centre.
          const f64 radius = earlier.radius + .7071067811865476 * cell;
          if (dx * dx + dz * dz < radius * radius) {
            excluded = true;
            break;
          }
        }
        // G135: nothing grows in a hole, a stream's bed and banks or under water, and a bank's
        // grass thins towards it (scene_gen.md, "Exclusion"). Not asked of a scene with none, so
        // its density is the mask's to the bit.
        if (!excluded && context.exclusion != nullptr) {
          const i64 jx_mm = scene_gen::nearest_mm(px), jz_mm = scene_gen::nearest_mm(pz);
          if (context.excluded_mm(jx_mm, jz_mm))
            excluded = true;
          else {
            bank = static_cast<f32>(context.riparian_factor_mm(jx_mm, jz_mm));
            density *= bank;
          }
        }
      }
      if (excluded) continue;
      // Unbiased stochastic interpolation between adjacent authored density classes. The field
      // is identical in all rings; ring and request order never participate in the hash. G137: of
      // the families of the form the site picks, when the entry names forms.
      const bool plants = !entry.community.empty() && out.kind <= 1;
      CellSite at_cell;
      if (entry.forms || plants || entry.wetter_count != 0) {
        const TileSplit::Timed timed(split, TileSplit::k_site);
        at_cell = cell_site(entry, context, words[0], sample, scene_gen::nearest_mm(bx),
                            scene_gen::nearest_mm(bz), random);
      }
      const u32 form = at_cell.form;
      u32 upper = 0;
      // The pick's answer is kept where the share decides the patch: a cell's drift of forbs
      // follows the cell that would have drawn a patch, so the community holds its cover.
      const bool picked = pick_family(p, entry.form_families[form], density, random, upper);
      u32 thinning = 0;
      // The settled turn, a whole number of quarter turns by the hash, unless the cell is an edge.
      u32 quarter = static_cast<u32>(std::floor(unit_of(random, 3) * 4)) % 4;
      const u32 hashed = quarter;
      bool edge = false;
      f32 thinnest = 0;  // G282: an edge's thinnest painted point, drawn beneath it
      bool laid = false;  // G308: a block lays the paint below the cell
      // G275: the card this cell draws past the pool's reach, rounded by the near form's own draw.
      const u32 far_mesh = far_share
                               ? far_card(entry, entry.form_families[form], density, random,
                                          unit_of(random, 13), at_cell.wet, unit_of(random, 15))
                               : k_card_none;
      if (shared) {
        f32 share = 1.0f;
        const bool even = share_family(p, entry.form_families[form], density, upper, share);
        if (even) thinning = thinning_code(share, unit_of(random, 13));
        // G278: a cell a painted edge crosses draws the class at its densest point with the edge's
        // shape laid across the patch (its code in the thinning's bits beside the edge bit), turned
        // so the shape's line meets the paint's. A 1 m cell only: the renderer lays the shape over
        // a patch a metre square. G308: with blocks, the class at its densest texel instead, and
        // the block of that class's shares, turned with the patch; G278's line is not fit.
        if (crossed && blocked) {
          laid = lay_block(p, entry.form_families[form], texels.data(), side, bank, quarter,
                           static_cast<f32>(.5 * cell), upper, block);
          if (laid) thinning = block_thinning(block);  // stage 2: the block's mean, its fallback
        } else if (crossed) {
          for (f32& v : paint)
            v *= bank;
          edge = fit_edge(p, entry.form_families[form], paint, unit_of(random, 13), hashed, upper,
                          thinning, quarter, thinnest);
        }
        if (!even && !edge && !laid) continue;
      } else if (far_share) {
        // The pick no longer decides whether ring 1 draws; it still decides the cell's forbs.
        if (far_mesh == k_card_none) thinning = k_thin_max;
      } else if (!picked) {
        continue;
      }
      if (!edge && thinning == k_thin_max) {  // a share under 1/62: the patch would draw no part
        if (plants && picked) {
          const TileSplit::Timed timed(split, TileSplit::k_forbs);
          add_forb(entry, context, random, id, bx, bz, at_cell.niche, out.kind == 1, forbs);
        }
        continue;
      }
      // G168: the class's family by the cell's wetness, one draw for the patch, the cover beneath
      // its edge and its card in either ring, so within its density class no hand-off changes it
      // (ring 1 may pick the class below, whose families may name other wetnesses). A mesh chosen
      // from the density's list by any other path asks `wet_family` with this draw too.
      if (entry.wetter_count != 0)
        upper = wet_family(entry, upper, at_cell.wet, unit_of(random, 15));
      const auto& family = p.families[upper];
      scene_gen::Placement placed;
      placed.id = id;
      placed.handoff = static_cast<u8>((thinning << scene_gen::k_handoff_thin_shift) |
                                       (edge ? scene_gen::k_handoff_edge : 0u));
      placed.mesh = entry.family_base[upper] + static_cast<u32>(random % family.near.size()) +
                    (out.kind == 1 ? family.near.size() : 0);
      if (far_share && out.kind == 1) placed.mesh = far_mesh;
      const i64 px_mm = scene_gen::nearest_mm(px), pz_mm = scene_gen::nearest_mm(pz);
      {
        const TileSplit::Timed timed(split, TileSplit::k_ground);
        placed.position = {px, context.ground.surface_mm(px_mm, pz_mm), pz};
        // The card keeps the free turn wherever the near form is settled (G257): its two planes
        // stand on the patch's own x and z, which a quarter turn keeps on the world's, so every
        // card of a settled field faced world X or Z on the cell grid, the banding the free turn
        // was added against (flora.md, "Grass sward (G90)"). The card stands for the patch as a
        // whole, and the gaps a free turn leaves are the near band's fault, not the card's.
        const f64 free_yaw = unit_of(random, 3) * 6.283185307179586;
        const f64 yaw = settled ? static_cast<f64>(quarter) * 1.5707963267948966 : free_yaw;
        // G301: the lift is the place's, not the turn's, so the free turn's call writes it for the
        // near form, its card and the cover beneath an edge alike.
        const Quat free_turn = patch_rotation(context.ground, px_mm, pz_mm, cell, p.max_tilt_deg,
                                              free_yaw, &placed.lift);
        const bool turned = !settled || (out.kind == 1 && !far_quartered);
        placed.rotation = turned ? free_turn
                                 : patch_rotation(context.ground, px_mm, pz_mm, cell,
                                                  p.max_tilt_deg, yaw);
        // G275: an evenly painted cell's card is ring 1's own, so its groups are the ones that
        // stand there on the other side of the ring's edge; an edge's and a block's keep theirs.
        const bool stepped = far_share && !edge && !laid;
        const Quat card_turn = far_quartered && stepped ? placed.rotation : free_turn;
        if (context.ring == 0) card_turns.push_back(card_turn);
        if (context.ring == 0 && far_share) card_meshes.push_back(stepped ? far_mesh : k_card_own);
      }
      // A height field is sampled per patch, which is turned about its axis, moved in its cell and
      // tipped onto the ground. Wetness-specific morphology requires separately cooked families,
      // and the scale stays 1: silently scaling real leaf dimensions is forbidden.
      out.instances.push_back(placed);
      if (laid) {  // G308: the block names its patch by its place in the list
        block.instance = static_cast<u32>(out.instances.size() - 1);
        out.blocks.push_back(block);
      }
      // G282 (grass-sward.md, "A step between two covers"): where an edge's far side is a thinner
      // cover and not bare ground, the cell draws that cover beneath the edge: the class at or
      // above its thinnest point, thinned to it, evenly over the cell, at its centre on the hashed
      // quarter turn, as a cell painted at that density draws, and its card beside the edge's. The
      // edge's patch lays the rise above it.
      if (edge && thinnest > 0) {
        u32 under = 0;
        f32 share = 1.0f;
        const bool covers = share_family(p, entry.form_families[form], thinnest, under, share);
        const u32 code = thinning_code(share, unit_of(random, 14));
        if (covers && code < k_thin_max) {
          if (entry.wetter_count != 0)
            under = wet_family(entry, under, at_cell.wet, unit_of(random, 15));
          scene_gen::Placement beneath = placed;
          beneath.handoff = static_cast<u8>(code << scene_gen::k_handoff_thin_shift);
          beneath.mesh =
              entry.family_base[under] + static_cast<u32>(random % p.families[under].near.size());
          {
            const TileSplit::Timed timed(split, TileSplit::k_ground);
            beneath.rotation = patch_rotation(context.ground, px_mm, pz_mm, cell, p.max_tilt_deg,
                                              static_cast<f64>(hashed) * 1.5707963267948966);
          }
          out.instances.push_back(beneath);
          if (context.ring == 0) {
            const Quat card_turn = card_turns.back();  // the edge's card's free turn
            card_turns.push_back(card_turn);
            if (far_share) card_meshes.push_back(k_card_own);
          }
        }
      }
      if (plants && picked) {
        const TileSplit::Timed timed(split, TileSplit::k_forbs);
        add_forb(entry, context, random, id, bx, bz, at_cell.niche, out.kind == 1, forbs);
      }
    }
  }
  if (context.ring == 0) hand_off(entry, card_turns, card_meshes, out);
  // G137's forbs follow the hand-off's pair, with no role: a herb draws at every distance of the
  // near ring, and hand_off must never see one (its card twin would be a mesh that is no card).
  keep_forbs(entry, forbs, out);
  split.report(entry.cells * entry.cells, static_cast<u32>(out.instances.size()));
  return true;
}
bool expand(void* state, const scene_gen::Context& context, scene_gen::Placements& out,
            std::string* error) {
  out.clear();
  const auto& entry = *static_cast<const Entry*>(state);
  out.meshes = entry.meshes;
  scene_gen::Placements one;
  // i64 loop counters avoid overflow at an inclusive INT_MAX tile bound.
  for (i64 z = entry.params.min_z; z <= entry.params.max_z; ++z)
    for (i64 x = entry.params.min_x; x <= entry.params.max_x; ++x) {
      if (!tile(state, {static_cast<i32>(x), static_cast<i32>(z)}, context, one, error))
        return false;
      // G308 stage 2: a tile's paint blocks come with its instances, each renamed by its patch's
      // place in the whole list, so the renderer reads them (docs/experiments/sward-brush-paint.md).
      const u32 base = out.instances.size();
      for (const auto& p : one.instances)
        out.instances.push_back(p);
      for (scene_gen::PaintBlock block : one.blocks) {
        block.instance += base;
        out.blocks.push_back(block);
      }
    }
  return true;
}
const scene_gen::PlacementGeneratorDesc k_generator{.name = "sward",
                                                    .open = &open,
                                                    .close = &close,
                                                    .expand = &expand,
                                                    .meshes = &meshes,
                                                    .tile = &tile,
                                                    .occupies = &occupies,
                                                    .representation = &representation,
                                                    // a call's mask words and forbs are its own
                                                    .tile_reentrant = true};
const scene_gen::Registrar k_registrar{k_generator};
}  // namespace
}  // namespace engine::flora
