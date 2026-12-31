// A scene's water bodies (scene_water.h; docs/subsystems/water.md, "Why a capability").
//
// The renderer is not a capability and the water is (ADR-0027), so the meshes come from the water
// capability's placement generator, found by name in the registry as every placement generator is
// (ADR-0046), and the renderer names nothing else of it. What is the renderer's is the material: a
// body's shading numbers — its colours with their defaults, its roughness and waves, and the
// direction they travel, the ground's wind where the block follows it — resolved here, where the
// ground provider is, and packed by the GPU scene into the mesh's material
// (`gfx::set_water_material`).
#include <core/log/log.h>
#include <core/math/math.h>
#include <core/schema/json_reflect.h>
#include <domain/gfx/water_spectrum.h>
#include <domain/gfx/water_swash.h>
#include <domain/gfx/wet_ground.h>
#include <domain/scene_gen/derived_root.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/water_channel.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <renderer_log.h>
#include <scene_water.h>
#include <systems/renderer/water_caps.h>

namespace engine::renderer {

namespace {

// **Ripples under a light wind** (W338 stage 1; water.md, "Ripples under a light wind"): read once
// when a scene is read, into every body's `SceneWater::ripples`. Off, the default: every table is
// the one it was before W338.
tunables::Bool water_ripples{
    "renderer.water.ripples", false,
    "Small water under a light wind (W338 stage 1): every wave table's sea is glass at and under "
    "0.6 m/s and whole from 1.5, and its short bands take the capillary-gravity relation's "
    "wavenumber and group speed; read when a scene is read. Off: the table as before W338"};

// **Cat's paws** (W338 stage 2; water_gust.h; water.md, "Ripples under a light wind"): read once
// when a scene is read, into every body's `SceneWater::gusts`, and only beside the ripples: the
// paws are the onset taken at each pixel's own gust, and without the ripples there is no onset.
tunables::Bool water_gusts{
    "renderer.water.gusts", false,
    "Cat's paws on small water (W338 stage 2), with renderer.water.ripples on: the wind at a pixel "
    "is the body's times a gust field carried down the wind, which sets its short ripples and its "
    "roughness, so a light wind's glass is crossed by dark patches; read when a scene is read. "
    "Off, or with the ripples off: the picture without it"};

// **A live grid body's levels** (W241; water.md, "A body drawn from the live state"): read once when
// a scene is read, into every grid body's `SceneWater::live_levels`. The water generator says what
// is true of the file it writes, that its rest pose measures no error in any collapse, and hands a
// grid body `finest_only` whatever this says; the renderer owns the pass that makes the levels
// honest each frame, so it is here, where the reader takes the generator's word, that the word is
// set aside. Nothing after the load reads the tunable: what was loaded says what is fitted.
tunables::Bool water_live_levels{
    "renderer.water.live_levels", false,
    "A water body drawn from a live grid keeps its levels of detail, their errors fitted on the "
    "card every frame to the heights its state holds, so its still water and flat dry ground "
    "coarsen with distance and its shores and fronts keep their cells; read when a scene is read "
    "(W241; docs/experiments/live-grid-levels.md). Off: built and drawn at its finest level"};

// The water generator's parameters (systems/water's `generator_params`, which this module cannot
// call): the block's bodies under "bodies", and the claimed body's index under "claimed" (W227).
JsonValue water_params(const Vector<scene::WaterBody>& bodies, u32 claimed) {
  JsonValue list = JsonValue::array();
  for (const scene::WaterBody& body : bodies)
    list.push_back(schema::to_json(body));
  JsonValue params = JsonValue::object();
  params.set("bodies", std::move(list));
  if (claimed < bodies.size()) params.set("claimed", claimed);
  return params;
}

gfx::WaterShading shading_of(const scene::WaterBody& body, const TerrainDesc& terrain,
                             const TerrainSampler& ground, f32& wind) {
  gfx::WaterShading s;
  wind = 0.0f;
  if (body.shallow.has_value()) s.shallow = *body.shallow;
  if (body.deep.has_value()) s.deep = *body.deep;
  s.roughness = body.roughness;
  s.depth_fade_m = body.depth_fade_m;
  s.wave_amplitude_m = body.wave_amplitude_m;
  s.wave_length_m = body.wave_length_m;
  s.chop = body.chop;
  s.shore_m = body.shore_m;
  s.seed = body.seed;
  // The waves' direction: the ground's wind at the scene's time when the block follows it and the
  // ground says one, the block's own direction otherwise. The load's: a wind that veers through the
  // day does not turn the waves until the scene is read again (water.md, "The block").
  f32 wx = 0.0f;
  f32 wz = 0.0f;
  if (body.wind_follow && terrain.enabled && ground.ok() &&
      ground.provider().wind(terrain.time_s, wx, wz) && (wx != 0.0f || wz != 0.0f)) {
    const f32 len = std::sqrt(wx * wx + wz * wz);
    s.direction = Vec2{wx / len, wz / len};
    wind = len;
  } else {
    const f32 a = radians(body.direction_deg);
    s.direction = Vec2{std::cos(a), std::sin(a)};
  }
  return s;
}

// The body's depth map beside its mesh (systems/water's `depth_map_bytes`, whose layout this
// mirrors because the renderer may not call the capability; water_scene_tests.cpp holds the two
// together): `<stem>.depth` for `<stem>.glb`. No file, or one this reader does not know, is no
// map, and the water branch draws from the vertex depths as before the map. A mesh handed as its
// bytes (W458) brings the map's the same way (`PlacementMesh::beside`), and no file is looked for.
SceneWaterDepth read_depth_map(const scene_gen::PlacementMesh& mesh) {
  SceneWaterDepth map;
  constexpr std::string_view k_glb = ".glb";
  const std::string& mesh_path = mesh.path;
  if (mesh_path.size() <= k_glb.size() ||
      mesh_path.compare(mesh_path.size() - k_glb.size(), k_glb.size(), k_glb) != 0)
    return map;
  const std::string path = mesh_path.substr(0, mesh_path.size() - k_glb.size()) + ".depth";
  std::string read;
  if (mesh.recipe.empty()) {
    if (!io::exists(path) || io::read_file(path, read) != io::Status::Ok) return map;
  } else if (mesh.beside.empty()) {
    return map;
  }
  const std::string& bytes = mesh.recipe.empty() ? read : mesh.beside;
  const auto byte = [&](usize at) { return u32{static_cast<u8>(bytes[at])}; };
  const auto u32_at = [&](usize at) {
    return byte(at) | (byte(at + 1) << 8) | (byte(at + 2) << 16) | (byte(at + 3) << 24);
  };
  const auto f32_at = [&](usize at) {
    const u32 bits = u32_at(at);
    f32 v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
  };
  // "EWDM", the version, the size, the bank (version 1: 0), origin x and z, the texel, the
  // deepest, and since version 3 the mesh's three spacings; then u16 texels over [-bank, deepest]
  // (version 1: [0, deepest]).
  const u32 version = bytes.size() >= 8 ? u32_at(4) : 0u;
  if (bytes.size() < 32 || u32_at(0) != 0x4d445745u || version < 1u || version > 3u) {
    ENGINE_LOG_WARN(log_renderer, "water depth map unread", log::field("path", path));
    return map;
  }
  const usize head = version >= 3u ? 44 : 32;
  const u32 size = u32_at(8);
  if (size < 2 || size > 4096 || bytes.size() != head + usize{size} * size * 2) {
    ENGINE_LOG_WARN(log_renderer, "water depth map unread", log::field("path", path));
    return map;
  }
  map.size = size;
  map.origin = Vec2{f32_at(16), f32_at(20)};
  map.texel_m = f32_at(24);
  map.depth_max = f32_at(28);
  map.bank_max = version == 1u ? 0.0f : f32_at(12);
  map.mesh_far_m = version >= 3u ? f32_at(32) : 4.0f * map.texel_m;
  map.mesh_near_m = version >= 3u ? f32_at(36) : 4.0f * map.texel_m;
  map.mesh_grade = version >= 3u ? f32_at(40) : 0.0f;
  if (!(map.mesh_far_m >= 0.0f) || !(map.mesh_near_m >= 0.0f) || !(map.mesh_grade >= 0.0f) ||
      !std::isfinite(map.mesh_far_m + map.mesh_near_m + map.mesh_grade)) {
    ENGINE_LOG_WARN(log_renderer, "water depth map unread", log::field("path", path));
    return SceneWaterDepth{};
  }
  if (!(map.bank_max >= 0.0f) || !std::isfinite(map.bank_max)) {
    ENGINE_LOG_WARN(log_renderer, "water depth map unread", log::field("path", path));
    return SceneWaterDepth{};
  }
  map.texels.resize(size * size);
  for (u32 t = 0; t < size * size; ++t)
    map.texels[t] =
        static_cast<u16>(byte(head + usize{t} * 2) | (byte(head + 1 + usize{t} * 2) << 8));
  return map;
}

// A mesh of the water's onto the description: its path and, when the generator handed its bytes and
// wrote no file (`Context::keep` false; W458), those bytes, which the load imports in its place.
void add_water_mesh(const scene_gen::PlacementMesh& mesh, SceneDesc& out) {
  out.meshes.push_back(mesh.path);
  if (!mesh.recipe.empty()) out.recipes.push_back(MeshRecipe{mesh.path, mesh.recipe});
}

// **A closed body's fetch** (water.md, "The spectrum"; S100 stage B): the longest reach of its own
// water along its wind — the fetch field's largest value over the depth map — no longer than the
// block's `fetch_km`: a wind cannot blow over more water than the lake holds along it. With no map,
// the block's.
f64 closed_fetch_m(const SceneWaterDepth& map, Vec2 wind, f64 fetch_m) {
  if (map.size < 2) return fetch_m;
  const u32 count = map.size * map.size;
  Vector<f32> depth(count);
  const f64 range = static_cast<f64>(map.depth_max) + static_cast<f64>(map.bank_max);
  for (u32 i = 0; i < count; ++i)
    depth[i] = static_cast<f32>(static_cast<f64>(map.texels[i]) / 65535.0 * range -
                                static_cast<f64>(map.bank_max));
  Vector<f32> fetch(count);
  const f64 longest = gfx::water_fetch_field(depth.data(), map.size, static_cast<f64>(map.texel_m),
                                             wind, fetch.data());
  return std::min(fetch_m, longest);
}

}  // namespace

u32 claimed_water_body(const scene::Scene& file, std::string_view start_body) noexcept {
  const u32 none = static_cast<u32>(file.water.size());
  if (start_body.empty()) return none;
  bool grid = false;  // only a grid body draws the domain: with none, the pool stays drawn baked
  for (const scene::WaterBody& body : file.water)
    grid = grid || body.shape.grid.has_value();
  u32 claim = none;
  for (u32 k = 0; grid && k < file.water.size(); ++k)
    if (file.water[k].name == start_body && !file.water[k].shape.grid.has_value()) claim = k;
  return claim;
}

bool check_live_mask_regions(const scene::Scene& file, const scene::TerrainMasks& masks,
                             const SceneFileOptions& options, std::string& error) {
  for (const scene::TerrainMaskRegion& region : masks.regions) {
    if (region.live_water.empty() && region.live_seed.has_value()) {  // W372
      error = "terrain.masks: region \"" + region.name +
              "\" names a live_seed and no live_water: the seed names a piece of a live area's "
              "water, so name the area too";
      return false;
    }
    if (region.live_water.empty()) continue;
    const std::string where =
        "terrain.masks: region \"" + region.name + "\" names the live water \"" + region.live_water;
    if (!region.water_body.empty() || !region.polygon.empty() || region.radius_m > 0 ||
        region.cells.has_value()) {
      error = where + "\" and an outline of its own; give it one";
      return false;
    }
    bool found = false;
    for (const scene::LiveWater& area : file.live_water)
      found = found || area.name == region.live_water;
    if (!found) {
      error = where + "\", which the scene's live_water does not have";
      return false;
    }
    // Only engine-view answers the hook (live_water_view.cpp), and not under `--reference`;
    // engine-host, engine-editor, engine-content and the ground-only read (`SceneGround`) read with
    // it null in every build, so the sentence names the one host that loads the region and the
    // outlines it may carry instead (masks_check_tests.cpp holds it).
    if (options.live_water_cells.cells == nullptr) {
      error = where +
              "\", whose wet cells at tick 0 are its outline, and this host does not make the "
              "live water's start state: load the scene in engine-view built with "
              "ENGINE_WITH_WATER_LIVE, or give the region a polygon, a circle (center and "
              "radius_m) or a water_body in place of live_water";
      return false;
    }
  }
  return true;
}

bool resolve_live_mask_regions(const scene::Scene& file, const SceneFileOptions& options,
                               SceneDesc& out, std::string& error) {
  if (!out.terrain.masks.has_value()) return true;
  bool any = false;
  for (const scene::TerrainMaskRegion& region : out.terrain.masks->regions)
    any = any || !region.live_water.empty();
  if (!any) return true;
  // The ground the host samples is the composed one with no masks: a mask changes no height, and a
  // provider handed a region still naming its area would refuse it (tileset's validation).
  TerrainDesc bare = out.terrain;
  bare.masks.reset();
  for (scene::TerrainMaskRegion& region : out.terrain.masks->regions) {
    if (region.live_water.empty()) continue;
    const scene::LiveWater* area = nullptr;
    for (const scene::LiveWater& a : file.live_water)
      if (a.name == region.live_water) area = &a;
    const SceneFileOptions::LiveWaterCells& host = options.live_water_cells;
    if (area == nullptr || host.cells == nullptr) {  // check_live_mask_regions refused these
      error = "terrain.masks: region \"" + region.name + "\" names live water it cannot resolve";
      return false;
    }
    scene::TerrainMaskCells cells;
    std::string why;
    const WorldPos* seed = region.live_seed.has_value() ? &*region.live_seed : nullptr;  // W372
    if (!host.cells(host.context, *area, {file.water.data(), file.water.size()}, bare, out.world,
                    seed, cells, why)) {
      error = "terrain.masks: region \"" + region.name + "\": the live water \"" + area->name +
              "\" gives no outline: " + why;
      return false;
    }
    region.cells = std::move(cells);
    region.live_water.clear();
    region.live_seed.reset();
  }
  return true;
}

bool read_scene_water(const scene::Scene& file, const std::string& path, const std::string& dir,
                      const TerrainSampler& ground, std::string_view claimed, SceneDesc& out,
                      std::string& error) {
  if (file.water.empty()) return true;
  // R266 (water_live.md, "Beside baked water"): the body a live domain the host runs starts from is
  // the domain's water, so it is drawn by nothing baked: no mesh, no instance, no depth map, no
  // shore record. Its description stays, for the start state; the file's `water` stays whole for
  // every reader that takes an outline from it (a ground mask region's `water_body`).
  const u32 claim = claimed_water_body(file, claimed);
  // W227: every body goes to the generator, the claimed one named, so the capability reads and
  // checks it as a drawn one and numbers every body by its place in the file; no mesh is made.
  if (claim < file.water.size()) out.live_water_start = file.water[claim];
  const u32 meshed = claim < file.water.size() ? file.water.size() - 1 : file.water.size();
  const scene_gen::GeneratorRegistry& registry = scene_gen::GeneratorRegistry::global();
  const scene_gen::PlacementGeneratorDesc* generator = registry.find_placement("water");
  if (generator == nullptr) {
    error = path +
            ": the scene has water, and this build carries no water capability "
            "(ENGINE_WITH_WATER is off): " +
            registry.unknown_placement("water");
    return false;
  }
  scene_gen::Context context;
  context.world_seed = out.terrain.enabled ? out.terrain.seed : 0;
  context.dir = dir;
  const std::string where = path + ": water";
  context.where = where;
  // The host's derived-data root, set on the description before the file is read, else the
  // scene's own: the one rule (T119; scene_gen.md, "The derived-data root"). The pool's mesh is
  // written under it, never under a `ddc/` found from the working directory.
  const std::string root = scene_gen::host_derived_root(out.ddc, dir, true);
  context.ddc = root;
  context.keep = out.cache;  // W458: a load that keeps nothing is handed the bytes, not files
  if (out.terrain.enabled) context.ground = ground.provider().view();
  void* state = nullptr;
  if (!generator->open(water_params(file.water, claim), context, &state, &error)) return false;
  struct Close {
    const scene_gen::PlacementGeneratorDesc* generator;
    void* state;
    ~Close() { generator->close(state); }
  } close{generator, state};
  scene_gen::Placements placed;
  if (!generator->expand(state, context, placed, &error)) return false;
  // Mesh p and instance p are the p-th body not claimed (systems/water, `generator_params`).
  if (placed.meshes.size() != meshed || placed.instances.size() != meshed) {
    error = where + ": the water generator made " + std::to_string(placed.meshes.size()) +
            " meshes for " + std::to_string(meshed) + " bodies";
    return false;
  }
  // After the authored meshes and instances, and that order is nothing a host may rely on or need
  // to predict: engine-view's clip loader asks each mesh's `origin` and never opens a generated
  // one as a clip source (docs/subsystems/apps.md, "Mixed scenes"), whatever its index.
  const bool ripples = water_ripples.get();  // W338: once a scene, every body alike
  const bool gusts = water_gusts.get() && ripples;
  if (water_gusts.get() && !ripples)
    ENGINE_LOG_WARN(log_renderer, "renderer.water.gusts draws nothing without the ripples",
                    log::field("needs", "renderer.water.ripples"));
  const bool whitecaps = water_whitecaps_tunable();  // W133: once a scene too
  const bool whitecaps_fresh = water_whitecaps_fresh_tunable();
  const bool live_levels = water_live_levels.get();  // W241: the same
  for (u32 k = 0, p = 0; k < file.water.size(); ++k) {
    if (k == claim) continue;  // R266: mesh p is body k, the claimed body handed to no generator
    const u32 mesh = out.meshes.size();
    add_water_mesh(placed.meshes[p], out);
    SceneMeshInfo info;
    info.name = placed.meshes[p].name;
    info.origin = "water";
    SceneWater water;
    water.body = file.water[k];
    water.live_levels = live_levels && file.water[k].shape.grid.has_value();
    // W226: the generator's word, read as said, but for a body whose levels the renderer fits.
    info.finest_only = placed.meshes[p].finest_only && !water.live_levels;
    f32 wind = 0.0f;
    water.shading = shading_of(file.water[k], out.terrain, ground, wind);
    // **Every body's waves from the spectrum** (water.md, "The spectrum"; S100 stage B): an open
    // body's wind is the ground's where it has one and the body follows it, its own otherwise, over
    // its `fetch_km`; a closed body's is its own `wind_m_s` (a pool under trees does not feel the
    // region's wind unless its block says so) over its own reach along it. No wind: the four sines.
    if (wind <= 0.0f || !file.water[k].open) wind = file.water[k].wind_m_s;
    // **The scene's wind** (gfx.md, "The water reads the wind"; W136): a body that follows the wind
    // takes the scene's, open or closed — its speed and its direction — in place of the ground's
    // and its own. A fixed one is the body's own wind said once for the scene; a varying one draws
    // the largest sea it raises at load (the bounds and the shore's train are sized by it) on the
    // grid every state fits, and the GPU scene redraws it as the sea moves.
    const bool scene_wind = file.water[k].wind_follow && out.wind.kind != gfx::WindKind::none;
    water.scene_wind = scene_wind;
    if (scene_wind) {
      const gfx::WindSample now = gfx::wind_at(out.wind, 0.0);
      water.shading.direction = now.to;
      wind = static_cast<f32>(now.speed_m_s);
    }
    water.wind_m_s = wind;
    water.ripples = ripples;
    // A body drawn from a live state takes its surface from the state, not from this table.
    water.gusts = gusts && !file.water[k].shape.grid.has_value();
    if (water.gusts)
      water.gust_intensity = static_cast<f32>(gfx::wind_turbulence(out.wind.roughness_m));
    water.whitecaps = whitecaps;
    water.whitecaps_fresh = whitecaps_fresh;
    water.depth = read_depth_map(placed.meshes[p]);
    water.fetch_m = file.water[k].fetch_km * 1000.0f;
    if (!file.water[k].open && (wind > 0.0f || scene_wind))
      water.fetch_m = static_cast<f32>(
          closed_fetch_m(water.depth, water.shading.direction, static_cast<f64>(water.fetch_m)));
    // **The swell a scene names** (gfx.md, "A swell a scene names"; W136-3): an open body that
    // follows the scene's wind and names no swell of its own takes the sky's, beside the scene's
    // wind or, with none, its own: the table draws both on a grid that holds both, and the swell is
    // the train that comes ashore (gpu_scene.cpp, `water_swash_numbers`).
    const scene::WaterBody& block = file.water[k];
    const bool own_swell = block.open && block.swell_height_m > 0.0f && block.swell_period_s > 0.0f;
    const bool scene_swell = block.wind_follow && block.open && !own_swell &&
                             out.wind.swell.kind != gfx::SwellKind::none;
    water.scene_swell = scene_swell;
    if (own_swell) {  // the body's own swell is its first train (S102), the sky's below
      water.swell_train_m = block.swell_height_m;
      water.swell_train_period_s = block.swell_period_s;
      const f32 a = radians(block.swell_direction_deg);
      water.swell_train_to = Vec2{std::cos(a), std::sin(a)};
    }
    if (scene_wind || scene_swell) {
      water.sea = out.wind;
      if (!scene_swell) water.sea.swell = gfx::SwellDesc{};
      if (!scene_wind) {
        water.sea.kind = gfx::WindKind::fixed;
        water.sea.speed_m_s = static_cast<f64>(wind);
        water.sea.to_deg = std::atan2(static_cast<f64>(water.shading.direction.y),
                                      static_cast<f64>(water.shading.direction.x)) *
                           (180.0 / gfx::k_wind_pi);
      }
    }
    if ((scene_swell || (scene_wind && out.wind.varies())) && water.fetch_m > 0.0f) {
      const gfx::WaterWindRange range =
          gfx::water_wind_range(water.sea, static_cast<f64>(water.fetch_m), ripples);
      if (!range.grid.valid() && ripples) {
        // W338: a wind that never passes the onset raises nothing: glass, the table with no
        // waves, rather than the block's four sines (no grid: every redraw keeps it so).
        for (u32 i = 0; i < gfx::k_water_waves; ++i)
          water.waves.push_back(gfx::WaterWave{});
      }
      if (range.grid.valid()) {
        water.grid = range.grid;
        water.wind_max_height_m = static_cast<f32>(range.max_height_m);
        water.wind_m_s = static_cast<f32>(range.max_wind_m_s);
        if (scene_swell) {
          water.swell_train_m = static_cast<f32>(range.max_groundswell_m);
          water.swell_train_period_s = static_cast<f32>(range.groundswell_period_s);
          water.swell_train_to = range.groundswell_to;
        }
        gfx::WaterWave waves[gfx::k_water_waves];
        gfx::water_spectrum_on_grid(range.max_state, range.grid, file.water[k].seed, waves,
                                    water.gusts ? static_cast<f64>(water.fetch_m) : 0.0);
        for (const gfx::WaterWave& wave : waves)
          water.waves.push_back(wave);
        ENGINE_LOG_INFO(
            log_renderer, "water follows the scene's wind", log::field("body", file.water[k].name),
            log::field("fetch_m", water.fetch_m), log::field("grid_lo", range.grid.lo),
            log::field("grid_hi", range.grid.hi), log::field("max_height_m", range.max_height_m),
            log::field("max_wind_m_s", range.max_wind_m_s),
            log::field("swell_m", range.max_groundswell_m),
            log::field("swell_period_s", range.groundswell_period_s));
      }
    } else if (wind > 0.0f && water.fetch_m > 0.0f) {
      gfx::WaterWave waves[gfx::k_water_waves];
      gfx::water_spectrum(static_cast<f64>(wind), static_cast<f64>(water.fetch_m),
                          water.shading.direction, file.water[k].seed, waves, ripples, water.gusts);
      for (const gfx::WaterWave& wave : waves)
        water.waves.push_back(wave);
    }
    info.water = std::move(water);
    out.mesh_info.push_back(std::move(info));
    SceneInstance instance;
    instance.mesh = mesh;
    instance.transform = placed.instances[p].turn();
    instance.origin = placed.instances[p].position;
    out.instances.push_back(instance);
    ++p;
  }
  return true;
}

// **What feeds a body's train** (scene.h; water.md, "What feeds the train"; W153). Until W153 this
// was the GPU scene's own, and took a body's own `wind_m_s` whenever the wind it was made at was 0:
// a body following a calm scene wind ran up its shore at the wind its block named for itself.
WaterSwashNumbers water_swash_numbers(const SceneWater& water) {
  WaterSwashNumbers n;
  const scene::WaterBody& body = water.body;
  // The one wind the reader resolved: the body's own, the ground's or the scene's (0 when calm).
  n.wind = static_cast<f64>(water.wind_m_s);
  // The fetch the scene's reader found (S100 stage B): an open body's `fetch_km`, a closed body's
  // own reach along its wind.
  n.fetch_m = static_cast<f64>(water.fetch_m);
  n.slope = gfx::water_mean_shore_slope(
      water.depth.texels.data(), water.depth.size, static_cast<f64>(water.depth.texel_m),
      static_cast<f64>(water.depth.depth_max), static_cast<f64>(water.depth.bank_max));
  n.wave = gfx::swash_wave(n.wind, n.fetch_m);
  n.direction = water.shading.direction;
  // **A swell** (S102; water.md, "The swell") is the train that shoals, turns, breaks and runs up,
  // from its own direction; the wind's wave keeps the surface offshore. W136-3: the body's own or
  // the sky's at its largest, as the scene's reader set them (`SceneWater::swell_train_*`).
  if (body.open && water.swell_train_m > 0.0f && water.swell_train_period_s > 0.0f) {
    if (n.wave.period_s > 0.0) {
      const f64 omega = 6.283185307179586 / gfx::swash_period(n.wave.period_s);
      n.wind_k0 = omega * omega / gfx::k_swash_g;
    } else {
      n.wind_k0 = 1.0;  // no wind sea to calm: any positive number marks the swell
    }
    n.wind_wave = n.wave;
    n.wave.height_m = static_cast<f64>(water.swell_train_m);
    n.wave.period_s = std::min(static_cast<f64>(water.swell_train_period_s), 30.0);
    n.direction = water.swell_train_to;
  }
  // Stockdon et al.'s, as it was, under the steep shore's ceiling (S102), which only a long low
  // wave on a steep shore reaches.
  n.run_up = std::min(gfx::stockdon_r2(n.wave.height_m, n.wave.period_s, n.slope),
                      gfx::k_swash_steep_cap * n.wave.height_m);
  n.tide = body.open ? body.tide_m : 0.0f;
  return n;
}

// **Channels** (scene_water.h; docs/subsystems/water.md, "Channels"; roadmap S96).
namespace {

// A channel's optics as a body carries them, so the GPU scene packs its material, its volume
// optics and its depth map exactly as it does a body's: the same names, the same defaults
// (engine.scene.WaterChannel). The body has no shape, which `water::read_body` refuses, so a host
// that wades in the scene's bodies (engine-view's walker) leaves a channel out.
scene::WaterBody channel_body(const scene::WaterChannel& channel) {
  scene::WaterBody body;
  body.name = channel.name;
  body.level_m = channel.points.empty() ? 0.0 : channel.points[0].y;
  body.shore_m = channel.shore_m;
  body.shallow = channel.shallow;
  body.deep = channel.deep;
  body.depth_fade_m = channel.depth_fade_m;
  body.roughness = channel.roughness;
  body.seed = static_cast<u32>(channel.seed ^ (channel.seed >> 32));
  body.absorption = channel.absorption;
  body.scattering = channel.scattering;
  body.transmission = channel.transmission;
  body.turbidity = channel.turbidity;
  return body;
}

// **The plunges** (water.md, "The plunge"; roadmap S98, S106). A stretch falls where the solve
// says so: a station flagged a fall's lip and the next its foot (`scene_gen/water_channel.h`; the
// description is checked before this reader sees it). A foot that lies inside a body — a texel of
// the body's depth map under it holds water — and within a metre of the body's level lands in it,
// and the body draws its white water (`SceneWater::plunges`).
//
// **A body drawn from a live state** (W360; docs/experiments/live-water-start-body.md, "The
// plunge") has no level and no water of its own at load: its depth map holds the ground at the
// level it was written with, and the water is the state's, which moves. So a grid body takes a fall
// no still body took whose disc reaches its drawn rectangle, with no level test and no texel test
// (a host that draws the start pool baked has the pool and its grid both, and the pool keeps its
// plunge however the block orders them), and the resolve's live arm draws the disc only where the
// state holds water at the pixel. Its foot stands on the domain's edge or just outside it, since a
// channel drawn inside a live domain is refused at the load.
constexpr f64 k_plunge_level_m = 1.0;
constexpr f64 k_plunge_radius_share = 0.25;  // the disc's radius: the fall's height over four
constexpr f64 k_plunge_radius_min_m = 1.0;
constexpr f64 k_plunge_radius_max_m = 8.0;

// Whether a disc of `radius` about body-local (x, z) reaches a grid body's drawn rectangle, the
// one its vertices span (a vertex at every cell's centre, so half a cell inside the cells' outer
// edges), centred on the body's place (the grid's centre at its level). A disc that reached only
// the outer half-cell would take one of the body's seven records and draw nothing.
bool disc_meets_grid(const scene::WaterGrid& grid, f64 x, f64 z, f64 radius) {
  const f64 cell = static_cast<f64>(grid.cell_m);
  const f64 hx = 0.5 * cell * (static_cast<f64>(grid.nx) - 1.0);
  const f64 hz = 0.5 * cell * (static_cast<f64>(grid.nz) - 1.0);
  const f64 dx = std::max(std::abs(x) - hx, 0.0);
  const f64 dz = std::max(std::abs(z) - hz, 0.0);
  return dx * dx + dz * dz < radius * radius;
}

bool stretch_falls_here(const scene::WaterChannel& c, u32 i) {
  if (i + 1 >= c.points.size() || i + 1 >= c.flags.size()) return false;
  return (c.flags[i] & scene_gen::k_channel_fall_lip) != 0 &&
         (c.flags[i + 1] & scene_gen::k_channel_fall_foot) != 0 &&
         c.points[i].y > c.points[i + 1].y;
}

// **A channel's banks** (water.md, "Channels"; roadmap S99, S106): one `gfx::WaterShore` stretch
// record a drawn stretch — one whose two stations do not both stand over a bank, as the sheet's
// are — its two points the middles of the solved wet reach at its stations, relative to the
// channel instance's place `at`, its half widths half the wet reach, and its fringe — the
// capillary rise of the bank's material (`gfx::capillary_fringe_m`; a channel's description names
// no material, so `gfx::k_bank_default`) plus the spray band of its regime: a fall
// (`stretch_falls_here`) its share of the drop, a rapid (the solved Froude number above 1 at
// either end) a fixed band. Static: no swash, `material` none.
Vector<gfx::WaterShore> channel_bank_records(const scene::WaterChannel& c, const WorldPos& at) {
  Vector<gfx::WaterShore> out;
  const f32 fringe = gfx::capillary_fringe_m(gfx::k_bank_default);
  const u32 n = c.points.size();
  if (c.wet_left_m.size() != n || c.wet_right_m.size() != n || c.froude.size() != n ||
      c.flags.size() != n)
    return out;
  for (u32 i = 0; i + 1 < n; ++i) {
    const WorldPos& p = c.points[i];
    const WorldPos& q = c.points[i + 1];
    // A stretch with no sheet has no banks: both stations over a bank, and the water written
    // there a film or climbing (the water capability's `stretch_drawn`, channel.h, whose two
    // numbers these are: a film under 2 cm, a rise over a millimetre; S108).
    if ((c.flags[i] & c.flags[i + 1] & scene_gen::k_channel_over_bank) != 0 &&
        (c.depth_m.size() != n || c.depth_m[i] < 0.02f || c.depth_m[i + 1] < 0.02f ||
         q.y > p.y + 0.001))
      continue;
    f32 spray = 0.0f;
    if (stretch_falls_here(c, i)) {
      const f64 drop = p.y - q.y;
      spray = std::min(gfx::k_spray_fall_share * static_cast<f32>(drop), gfx::k_spray_fall_max_m);
    } else if (c.froude[i] > 1.0f || c.froude[i + 1] > 1.0f) {
      spray = gfx::k_spray_rapid_m;
    }
    // Left of the line is the side of (-dz, dx): the wet reach's middle is half the difference of
    // its two sides that way.
    const f64 dx = q.x - p.x, dz = q.z - p.z;
    const f64 len = std::sqrt(dx * dx + dz * dz);
    const f64 lx = len > 0.0 ? -dz / len : 0.0, lz = len > 0.0 ? dx / len : 0.0;
    const auto middle = [&](const WorldPos& s, u32 k) {
      const f64 shift =
          0.5 * (static_cast<f64>(c.wet_left_m[k]) - static_cast<f64>(c.wet_right_m[k]));
      return Vec4{static_cast<f32>(s.x + lx * shift - at.x),
                  static_cast<f32>(s.z + lz * shift - at.z), static_cast<f32>(s.y - at.y),
                  std::max(0.5f * (c.wet_left_m[k] + c.wet_right_m[k]), 0.01f)};
    };
    gfx::WaterShore r;
    r.wet_m = fringe + spray;
    r.material = 0xffffffffu;
    r.stretch_a = middle(p, i);
    r.stretch_b = middle(q, i + 1);
    // The stretch's square, grown by its half width and where a 1:25 bank rises the fringe: the
    // run alone dries the ground there (water.slang's `water_channel_saturation`), so nothing past
    // it can be wet and the square ends at it.
    const f32 grow = std::max(r.stretch_a.w, r.stretch_b.w) + 25.0f * r.wet_m;
    r.lo = Vec2{std::min(r.stretch_a.x, r.stretch_b.x) - grow,
                std::min(r.stretch_a.y, r.stretch_b.y) - grow};
    r.hi = Vec2{std::max(r.stretch_a.x, r.stretch_b.x) + grow,
                std::max(r.stretch_a.y, r.stretch_b.y) + grow};
    out.push_back(r);
  }
  return out;
}

// Whether body-local (x, z) is over water in the body's map (its nearest texel).
bool over_water(const SceneWaterDepth& map, f64 x, f64 z) {
  if (map.size < 2 || !(map.texel_m > 0.0f)) return false;
  const f64 i =
      std::floor((x - static_cast<f64>(map.origin.x)) / static_cast<f64>(map.texel_m) + 0.5);
  const f64 j =
      std::floor((z - static_cast<f64>(map.origin.y)) / static_cast<f64>(map.texel_m) + 0.5);
  if (i < 0.0 || j < 0.0 || i >= static_cast<f64>(map.size) || j >= static_cast<f64>(map.size))
    return false;
  return map.texels[static_cast<u32>(j) * map.size + static_cast<u32>(i)] > 0;
}

// Finds the bodies the channels' falls land in and fills their plunges.
void find_plunges(const scene::Scene& file, SceneDesc& out) {
  // The bodies already read: mesh index and the instance that places it.
  struct BodyAt {
    u32 mesh;
    WorldPos origin;
  };
  Vector<BodyAt> bodies;
  for (const SceneInstance& instance : out.instances) {
    if (instance.mesh >= out.mesh_info.size()) continue;
    const SceneMeshInfo& info = out.mesh_info[instance.mesh];
    if (!info.water.has_value() || info.water->channel || info.water->depth.size < 2) continue;
    bodies.push_back(BodyAt{instance.mesh, instance.origin});
  }
  if (bodies.empty()) return;
  for (u32 k = 0; k < file.water_channels.size(); ++k) {
    const scene::WaterChannel& c = file.water_channels[k];
    const u32 n = c.points.size();
    for (u32 i = 0; i + 1 < n; ++i) {
      // The foot of a fall: the stretch into point i + 1 falls and the one out of it does not.
      if (!stretch_falls_here(c, i) || stretch_falls_here(c, i + 1)) continue;
      u32 top = i;
      while (top > 0 && stretch_falls_here(c, top - 1))
        --top;
      const WorldPos& foot = c.points[i + 1];
      const f64 height = c.points[top].y - foot.y;
      const f64 radius =
          std::clamp(k_plunge_radius_share * height, k_plunge_radius_min_m, k_plunge_radius_max_m);
      // Still bodies first, whatever their order in the file, and a grid body only when none took
      // the fall (W360): a host that draws the start pool baked keeps the pool's plunge however
      // the block lists the pool and its grid.
      bool taken = false;
      for (u32 pass = 0; pass < 2 && !taken; ++pass) {
        const bool grids = pass == 1;
        for (const BodyAt& body : bodies) {
          SceneWater& water = *out.mesh_info[body.mesh].water;
          if (water.body.shape.grid.has_value() != grids) continue;
          const f64 x = foot.x - body.origin.x;
          const f64 z = foot.z - body.origin.z;
          if (grids) {
            // W360: the live state decides where the water is, per pixel (above).
            if (!disc_meets_grid(*water.body.shape.grid, x, z, radius)) continue;
          } else {
            if (std::abs(foot.y - water.body.level_m) > k_plunge_level_m) continue;
            if (!over_water(water.depth, x, z)) continue;
          }
          gfx::WaterPlunge plunge;
          plunge.at = Vec2{static_cast<f32>(x), static_cast<f32>(z)};
          plunge.radius_m = static_cast<f32>(radius);
          plunge.speed_m_s = static_cast<f32>(std::sqrt(2.0 * 9.81 * height));
          water.plunges.push_back(plunge);
          taken = true;
          break;
        }
      }
    }
  }
  // The highest falls first. **A plunge whose centre lies in a higher one's disc is that one's
  // white water** (W138): the falls of one cascade, or of two lines, landing within a few metres
  // are one churned patch, and drawing two discs over it draws nothing more. Until W138 each was a
  // record of its own, and at twice the forest's flow three bodies held more than a table entry
  // keeps and the load warned of each. Then no more than a table entry holds: what is left past it
  // is the lowest of falls that stand apart, said once at information level.
  for (const BodyAt& body : bodies) {
    Vector<gfx::WaterPlunge>& list = out.mesh_info[body.mesh].water->plunges;
    if (list.empty()) continue;
    std::stable_sort(list.begin(), list.end(),
                     [](const gfx::WaterPlunge& a, const gfx::WaterPlunge& b) {
                       return a.radius_m > b.radius_m;
                     });
    const u32 found = list.size();
    u32 kept = 0;
    for (u32 k = 0; k < list.size(); ++k) {
      bool inside = false;
      for (u32 j = 0; j < kept && !inside; ++j) {
        const f32 dx = list[k].at.x - list[j].at.x, dz = list[k].at.y - list[j].at.y;
        inside = dx * dx + dz * dz < list[j].radius_m * list[j].radius_m;
      }
      if (!inside) list[kept++] = list[k];
    }
    list.resize(kept);
    if (list.size() > gfx::k_water_plunges) {
      ENGINE_LOG_INFO(log_renderer,
                      "a water body has more falls apart than it keeps; the lowest left",
                      log::field("body", out.mesh_info[body.mesh].name), log::field("falls", found),
                      log::field("apart", list.size()), log::field("kept", gfx::k_water_plunges));
      list.resize(gfx::k_water_plunges);
    }
  }
}

}  // namespace

bool read_scene_water_channels(const scene::Scene& file, const std::string& path,
                               const std::string& dir, const TerrainSampler& ground, bool look,
                               SceneDesc& out, std::string& error) {
  if (file.water_channels.empty()) return true;
  const scene_gen::GeneratorRegistry& registry = scene_gen::GeneratorRegistry::global();
  const scene_gen::PlacementGeneratorDesc* generator = registry.find_placement("water_channel");
  if (generator == nullptr) {
    error = path +
            ": the scene has water channels, and this build carries no water capability "
            "(ENGINE_WITH_WATER is off): " +
            registry.unknown_placement("water_channel");
    return false;
  }
  scene_gen::Context context;
  context.world_seed = out.terrain.enabled ? out.terrain.seed : 0;
  context.dir = dir;
  const std::string where = path + ": water_channels";
  context.where = where;
  const std::string root = scene_gen::host_derived_root(out.ddc, dir, true);  // T119's one rule
  context.ddc = root;
  context.keep = out.cache;  // W458, as the bodies'
  if (out.terrain.enabled) context.ground = ground.provider().view();
  JsonValue list = JsonValue::array();
  // A description is solved or it is refused by name, and the refusal is the water capability's
  // (`water::read_channel`, through `scene_gen::water_channel_solved`): the generator's `open`
  // below reads every channel and names the one it refuses.
  for (const scene::WaterChannel& channel : file.water_channels)
    list.push_back(schema::to_json(channel));
  JsonValue params = JsonValue::object();
  params.set("channels", std::move(list));
  // The channels whose falls land in a body (S98): the body draws the plunge. (Until S106 a
  // channel that ended in one was named to the generator so its ribbon built no plunge stretch;
  // the solved description has the water below a foot, and the sheet builds nothing of its own.)
  find_plunges(file, out);
  void* state = nullptr;
  if (!generator->open(params, context, &state, &error)) return false;
  struct Close {
    const scene_gen::PlacementGeneratorDesc* generator;
    void* state;
    ~Close() { generator->close(state); }
  } close{generator, state};
  scene_gen::Placements placed;
  if (!generator->expand(state, context, placed, &error)) return false;
  const u32 count = file.water_channels.size();
  if (placed.meshes.size() != count || placed.instances.size() != count) {
    error = where + ": the water channel generator made " + std::to_string(placed.meshes.size()) +
            " meshes for " + std::to_string(count) + " channels";
    return false;
  }
  for (u32 k = 0; k < count; ++k) {
    // A channel with no drawn stretch has no sheet (S106: every station over its bank), which the
    // generator says with a mesh of no path: no mesh, no instance and no banks.
    if (placed.meshes[k].path.empty()) continue;
    const u32 mesh = out.meshes.size();
    add_water_mesh(placed.meshes[k], out);
    SceneMeshInfo info;
    info.name = placed.meshes[k].name;
    info.origin = "water";
    SceneWater water;
    water.body = channel_body(file.water_channels[k]);
    const scene::WaterChannel& c = file.water_channels[k];
    if (c.shallow.has_value()) water.shading.shallow = *c.shallow;
    if (c.deep.has_value()) water.shading.deep = *c.deep;
    water.shading.roughness = c.roughness;
    water.shading.depth_fade_m = c.depth_fade_m;
    water.shading.shore_m = c.shore_m;
    water.shading.seed = water.body.seed;
    water.channel = true;
    water.channel_source = c;  // A43: what a game module's `water_at` answers from
    water.depth = read_depth_map(placed.meshes[k]);
    SceneInstance instance;
    instance.mesh = mesh;
    instance.transform = placed.instances[k].turn();
    instance.origin = placed.instances[k].position;
    // The banks (S99), local to where the instance stands: its origin plus its offset, unrotated.
    const WorldPos stands{instance.origin.x + static_cast<f64>(instance.transform.position.x),
                          instance.origin.y + static_cast<f64>(instance.transform.position.y),
                          instance.origin.z + static_cast<f64>(instance.transform.position.z)};
    water.banks = channel_bank_records(c, stands);
    info.water = std::move(water);
    out.mesh_info.push_back(std::move(info));
    // W335 (docs/experiments/water-tile-bodies.md): while the host looks at a mixed area live, a
    // channel that runs into one is not drawn; its mesh and description stay for the queries.
    // "Into" is water_live's `mixed_reaches` test, which this reader cannot call: a station in the
    // area's rectangle with its edges included, x0 <= x <= x0 + size.x and z0 <= z <= z0 + size.y.
    bool looked = false;
    for (const scene::LiveWater& area : file.live_water) {
      if (!look || area.tier != scene::LiveWaterTier::Mixed) continue;
      for (const WorldPos& p : c.points)
        looked = looked || (p.x >= area.origin.x && p.z >= area.origin.z &&
                            p.x <= area.origin.x + static_cast<f64>(area.size.x) &&
                            p.z <= area.origin.z + static_cast<f64>(area.size.y));
    }
    if (!looked) out.instances.push_back(instance);
  }
  return true;
}

}  // namespace engine::renderer
