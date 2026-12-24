// The scene generator "deposits" (rocks.md, "Terrain-aware deposits (G128)"): a placement
// generator through the scene-generator registry that plans a region's rockfall and sediment once
// and hands each tile its patches' recipes when the tile activates (G191; scene_gen.md, "A tile's
// meshes"; ADR-0061), so nothing of a deposit exists on a host before its tile does.
//
// **What it holds.** The plan (its per-sample arrays and its blocks) for the entry's life, kept
// once a process by its inputs' key (T120, `PlanCache` below), and each candidate patch's place. A
// patch's recipe is made from the plan when a tile asks for it, and is the same bytes whenever and
// in whatever order its tile comes in.
//
// **A layer that tiles itself** (G192; rocks.md, "A layer that tiles itself"): with `cell_m` there
// is no plan of the region. `open` checks the layer and plans nothing; a tile plans the cells its
// samples belong to, with their aprons, the first time one is asked for, and the entry keeps the
// cells asked for last (`CellStore`). A patch is made by the same function from either.
#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/log/log.h>
#include <core/schema/json_reflect.h>
#include <domain/geometry/far_form.h>
#include <domain/rocks/deposits.h>
#include <domain/scene_gen/derived_root.h>
#include <domain/scene_gen/far_tile.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <span>

namespace engine::rocks {
namespace {
ENGINE_LOG_CATEGORY_DEFINE(log_deposits, "deposits");
// G192: 28 bytes a sample (29 with a formation), so 4 Mi samples are about 117 MB: sixty-four cells
// of 256 m at a metre. The cells a tile is reading are kept whatever this says.
tunables::Int resident_samples{"rocks.deposits.resident_samples", 4194304, 4096, i64{1} << 31,
                               "Samples of its cells' plans a tiled deposits layer keeps for the "
                               "next tile to ask"};
struct PatchPlace {
  scene_gen::Placement placement;
  scene_gen::TileCoord tile;
  f64 width = 0;
  f64 depth = 0;
  i64 bx = 0;  // the patch's cell on the layer's patch lattice
  i64 bz = 0;
};
// A plan's blocks by the patch each one's centre stands in: patches `bx0`.., `bz0`.., row by row.
struct BlockBuckets {
  i64 bx0 = 0, bz0 = 0, columns = 0, rows = 0;
  Vector<u32> first_block, block_order;
};
// G192: one cell of a tiled layer. `making` is held while it is planned, so one thread plans it and
// the others that ask wait; once planned it changes only when it is let go, which nobody reading it
// allows (`users`).
struct Cell {
  std::mutex making;
  const DepositPlan* plan = nullptr;  // held through `PlanCache`
  u64 key = 0;
  std::string why;  // the plan's refusal: a function of the layer and the ground, so it stands
  BlockBuckets blocks;
  // Under the store's mutex.
  u32 users = 0;
  u64 used = 0;
  bool resident = false;
};
struct CellStore {
  DepositCells grid;
  Vector<std::unique_ptr<Cell>> cells;  // `grid.columns` a row
  std::mutex mutex;
  Vector<u32> resident;  // the cells planned
  u64 samples = 0;       // and what they hold
  u64 clock = 0;
  ~CellStore();
};
struct Entry {
  DepositLayer layer;
  const DepositPlan* plan = nullptr;  // held through `PlanCache`; null for a tiled layer
  u64 key = 0;
  u64 world_seed = 0;
  std::string root;  // where a recipe's file would be: nothing is written there
  i64 patch_mm = 0;
  i64 tile_mm = 0;
  BlockBuckets blocks;  // the region's patch lattice, and a whole plan's blocks on it
  Vector<PatchPlace> patches;
  std::unique_ptr<CellStore> cells;  // G192: a tiled layer's, else null
  ~Entry();
};
i64 floor_div(i64 a, i64 b) {
  const i64 q = a / b;
  return q - (a % b < 0 ? 1 : 0);
}
bool refused(std::string* error, std::string message) {
  if (error) *error = std::move(message);
  return false;
}
// DepositLayer 1 -> 2 (G143): version 1's capped apron, `talus_depth_m`, is gone; the supply rule
// replaces it. A layer that set it to zero asked for no rockfall deposit, which is `supply_m` 0.
bool migrate_layer_1(JsonValue& object, schema::ReadContext&) {
  if (!object.is_object()) return true;
  const JsonValue* depth = object.find("talus_depth_m");
  f64 value = 1.0;
  const bool none = depth != nullptr && depth->get_f64(value) && value <= 0.0;
  object.as_object().erase(std::string("talus_depth_m"));
  if (none) object["supply_m"] = JsonValue(0.0);
  return true;
}
// DepositLayer 2 -> 3 (G191, `far_rings`), 3 -> 4 (G198, `near_rings`), 4 -> 5 (G193, `climate`)
// and 5 -> 6 (G192, `cell_m` and `apron_m`) only added fields, `@since` their versions with
// defaults: those steps are generated (`schema::additive_step`, D27).
const bool k_migration_registered = [] {
  schema::MigrationRegistry::global().add({"engine.rocks.DepositLayer", 1, &migrate_layer_1});
  return true;
}();
// G198: a far tile's placement id, past every piece's (a piece's is its patch's plus k times the
// patch count, k under 16), so the far tile is named apart from every near placement.
constexpr u32 k_far_tile_id_base = 0x40000000u;

// ---- T120: the plan once a load (rocks.md, "A tile solves") ----
// The scene reader opens an entry to read it and closes it, and the world's placements consumer
// opens it again: each open planned the whole region (the forest's two "deposits planned" lines).
// A plan is a function of the layer, the world seed and the ground's heights over the region, so
// it is kept by a key over those for the process: an open that finds its key holds the plan it
// finds, and the last plan let go is kept until another is made, so a close and the next open of
// the same entry plan once. The key reads the ground (sampling is the plan's first step and is
// repeated), never a file, so two roots or a consumer that hands none still share it.
struct CachedPlan {
  u64 key = 0;
  u32 holders = 0;
  std::unique_ptr<DepositPlan> plan;
};
struct PlanCache {
  std::mutex mutex;
  Vector<CachedPlan> plans;  // a few: one a live entry, and the last let go
  u64 plans_made = 0;
};
PlanCache& plan_cache() {
  static PlanCache cache;
  return cache;
}
const DepositPlan* hold_plan(u64 key) {
  PlanCache& c = plan_cache();
  std::lock_guard<std::mutex> lock(c.mutex);
  for (auto& p : c.plans)
    if (p.key == key) {
      ++p.holders;
      return p.plan.get();
    }
  return nullptr;
}
const DepositPlan* keep_plan(u64 key, DepositPlan&& plan) {
  PlanCache& c = plan_cache();
  std::lock_guard<std::mutex> lock(c.mutex);
  for (auto& p : c.plans)
    if (p.key == key) {  // another open made the same plan meanwhile: hold that one
      ++p.holders;
      return p.plan.get();
    }
  // Let go every plan nobody holds: the newest unheld one is the one this replaces.
  for (u32 k = c.plans.size(); k-- > 0;)
    if (c.plans[k].holders == 0) c.plans.erase_at(k);
  CachedPlan entry;
  entry.key = key;
  entry.holders = 1;
  entry.plan = std::make_unique<DepositPlan>(std::move(plan));
  ++c.plans_made;
  c.plans.push_back(std::move(entry));
  return c.plans.back().plan.get();
}
void release_plan(u64 key) {
  PlanCache& c = plan_cache();
  std::lock_guard<std::mutex> lock(c.mutex);
  for (auto& p : c.plans)
    if (p.key == key && p.holders > 0) {
      --p.holders;
      return;
    }
}
Entry::~Entry() {
  if (plan != nullptr) release_plan(key);
}
CellStore::~CellStore() {
  for (const auto& cell : cells)
    if (cell->plan != nullptr) release_plan(cell->key);
}
// The plan's key: the layer's canonical bytes (its version and the solver's), the world seed, and
// every height the plan samples, in whole micrometres, in its own order.
// With a climate (G193), what a face's share is read from as well: the site's latitude and the
// heights its derivatives are taken over, which may stand off the lattice and past the region.
// `cell` (G192): the heights of this window of the region's and not the region's.
bool plan_key(const DepositLayer& layer, const scene_gen::Ground& ground,
              const scene_gen::Ground* uncut, const scene_gen::Site* site, u64 world_seed,
              const DepositWindow* cell, u64& out, std::string& error) {
  if (!ground.present()) {
    error = "engine.rocks deposits: invalid ground (required)";
    return false;
  }
  JsonWriteOptions compact;
  compact.pretty = false;
  const std::string text = write_json(schema::to_json(layer), compact);
  u64 h = hash_combine(hash_bytes(text.data(), text.size()),
                       hash_combine(world_seed, k_deposit_version));
  // **The plan's own ranges before the casts** (T194, fuzzing-design.md's fourth list): the
  // spacing and the region go to whole millimetres by an `f64`-to-`i64` cast, undefined past 9.2 x
  // 10^15 mm, and a layer's numbers are a scene's. Past the plan's bounds (`deposits.cpp`: the
  // region within 10^8 m, the spacing at most 8 m) the plan refuses the layer with its own
  // sentence, so the key is the layer's alone, as below.
  const auto bounded = [](f64 v, f64 limit) { return std::isfinite(v) && std::fabs(v) <= limit; };
  if (!bounded(static_cast<f64>(layer.spacing_m), 1.0e8) || !bounded(layer.region_min[0], 1.0e8) ||
      !bounded(layer.region_min[1], 1.0e8) || !bounded(layer.region_max[0], 1.0e8) ||
      !bounded(layer.region_max[1], 1.0e8)) {
    out = h;
    return true;
  }
  const i64 spacing = scene_gen::nearest_mm(static_cast<f64>(layer.spacing_m));
  if (spacing <= 0) {
    error = "engine.rocks deposits: invalid spacing_m";
    return false;
  }
  const i64 x0 = cell != nullptr ? cell->x0 : scene_gen::nearest_mm(layer.region_min[0]),
            z0 = cell != nullptr ? cell->z0 : scene_gen::nearest_mm(layer.region_min[1]);
  const i64 x1 = cell != nullptr ? cell->x1 : scene_gen::nearest_mm(layer.region_max[0]),
            z1 = cell != nullptr ? cell->z1 : scene_gen::nearest_mm(layer.region_max[1]);
  if (!(x1 > x0 && z1 > z0) || (x1 - x0) / spacing + 1 > layer.max_samples ||
      (z1 - z0) / spacing + 1 > layer.max_samples ||
      ((x1 - x0) / spacing + 1) * ((z1 - z0) / spacing + 1) > static_cast<i64>(layer.max_samples)) {
    out = h;  // the plan refuses it with its own sentence
    return true;
  }
  // The ground, and the ground before its edits where it differs (G190: what a face sheds).
  for (const scene_gen::Ground* g : {&ground, uncut}) {
    if (g == nullptr) continue;
    h = hash_combine(h, g == uncut ? 0x75ull : 0x67ull);
    for (i64 z = z0; z <= z1; z += spacing)
      for (i64 x = x0; x <= x1; x += spacing) {
        const f64 y = g->surface_mm(x, z);
        const i64 um = std::isfinite(y) && std::fabs(y) < 1e9 ? std::llround(y * 1e6) : i64{0x7ff0};
        h = hash_combine(h, static_cast<u64>(um));
      }
  }
  if (layer.climate.has_value()) {
    const scene_gen::Site& asked = site != nullptr ? *site : scene_gen::Site::fallback();
    h = hash_combine(h, std::bit_cast<u64>(asked.latitude_deg()));
    constexpr i64 arm = scene_gen::k_site_step_mm;
    constexpr i64 k_arms[4][2] = {{arm, 0}, {-arm, 0}, {0, arm}, {0, -arm}};
    for (i64 z = z0; z <= z1; z += spacing)
      for (i64 x = x0; x <= x1; x += spacing)
        for (const auto& a : k_arms) {
          const f64 y = ground.surface_mm(x + a[0], z + a[1]);
          const i64 um =
              std::isfinite(y) && std::fabs(y) < 1e9 ? std::llround(y * 1e6) : i64{0x7ff0};
          h = hash_combine(h, static_cast<u64>(um));
        }
  }
  out = h;
  return true;
}

// Buckets a plan's blocks once, in plan order (G143): each goes to the patch its centre stands in
// (the last row and column of samples belong to the patch before them, as the bed's do).
void bucket_blocks(const DepositPlan& plan, i64 patch_mm, BlockBuckets& b) {
  auto patch_of = [&](i64 x_mm, i64 z_mm) {
    const i64 cx = std::min(floor_div(x_mm, patch_mm), b.bx0 + b.columns - 1) - b.bx0;
    const i64 cz = std::min(floor_div(z_mm, patch_mm), b.bz0 + b.rows - 1) - b.bz0;
    return static_cast<u32>(cz * b.columns + cx);
  };
  b.first_block.assign(static_cast<u32>(b.columns * b.rows) + 1, 0);
  for (const auto& block : plan.blocks)
    ++b.first_block[patch_of(block.x_mm, block.z_mm) + 1];
  for (u32 k = 1; k < b.first_block.size(); ++k)
    b.first_block[k] += b.first_block[k - 1];
  b.block_order.resize(plan.blocks.size());
  Vector<u32> fill(b.first_block);
  for (u32 k = 0; k < plan.blocks.size(); ++k)
    b.block_order[fill[patch_of(plan.blocks[k].x_mm, plan.blocks[k].z_mm)]++] = k;
}

// ---- What a patch is made from: the region's plan, or the cells that own its samples (G192) ----
struct SampleAt {
  const DepositPlan* plan;
  u32 i;
};
struct BlocksAt {
  const DepositPlan* plan;
  const BlockBuckets* buckets;
};
struct RegionPlan {
  const Entry& e;
  DepositWindow region() const {
    const DepositPlan& p = *e.plan;
    return {p.x_mm, p.z_mm, p.x_mm + static_cast<i64>(p.width - 1) * p.spacing_mm,
            p.z_mm + static_cast<i64>(p.depth - 1) * p.spacing_mm};
  }
  i64 spacing_mm() const { return e.plan->spacing_mm; }
  bool has_rock() const { return !e.plan->rock.empty(); }
  // By the region's sample.
  SampleAt at(u32 ix, u32 iz) const { return {e.plan, iz * e.plan->width + ix}; }
  BlocksAt blocks(i64, i64) const { return {e.plan, &e.blocks}; }
};
// The cells' own plans, every one asked held by the caller (`HeldCells`). A sample is read from the
// one cell that owns it, so two patches that share a border read one value there whatever the two
// cells' plans say of it: the seam between cells closes by construction.
struct CellPlans {
  const Entry& e;
  DepositWindow region() const { return e.cells->grid.region; }
  i64 spacing_mm() const { return e.cells->grid.spacing_mm; }
  bool has_rock() const { return e.layer.formation.has_value(); }
  const Cell& cell(i64 x_mm, i64 z_mm) const {
    const DepositCells& g = e.cells->grid;
    return *e.cells->cells[g.row_of(z_mm) * g.columns + g.column_of(x_mm)];
  }
  SampleAt at(u32 ix, u32 iz) const {
    const DepositCells& g = e.cells->grid;
    const i64 x = g.region.x0 + static_cast<i64>(ix) * g.spacing_mm;
    const i64 z = g.region.z0 + static_cast<i64>(iz) * g.spacing_mm;
    const DepositPlan& p = *cell(x, z).plan;
    return {&p, static_cast<u32>((z - p.z_mm) / g.spacing_mm) * p.width +
                    static_cast<u32>((x - p.x_mm) / g.spacing_mm)};
  }
  // A patch lies in one cell, whose blocks are those whose centres stand in it.
  BlocksAt blocks(i64 x0, i64 z0) const {
    const Cell& c = cell(x0, z0);
    return {c.plan, &c.blocks};
  }
};

// A patch of the plan, its corner `x0`, `z0` and its height `y0`, and whether it holds anything:
// what `open` checks and `tile` hands, made the same way by both.
template <typename Source>
void make_patch(const Entry& e, const Source& from, i64 bx, i64 bz, u32 id, DepositPatch& p,
                i64& x0, i64& z0, f64& y0, i64& x1, i64& z1, bool& any, f64& overhang) {
  const DepositWindow region = from.region();
  const i64 spacing_mm = from.spacing_mm();
  x0 = std::max(region.x0, bx * e.patch_mm);
  z0 = std::max(region.z0, bz * e.patch_mm);
  x1 = std::min(region.x1, (bx + 1) * e.patch_mm);
  z1 = std::min(region.z1, (bz + 1) * e.patch_mm);
  const u32 ix = static_cast<u32>((x0 - region.x0) / spacing_mm);
  const u32 iz = static_cast<u32>((z0 - region.z0) / spacing_mm);
  p = e.layer.patch;
  p.seed = hash_combine(p.seed, hash_combine(e.layer.seed, hash_combine(e.world_seed, id)));
  p.width = static_cast<u32>((x1 - x0) / spacing_mm) + 1;
  p.depth = static_cast<u32>((z1 - z0) / spacing_mm) + 1;
  p.spacing_m = e.layer.spacing_m;
  // G143's third pass: the corner the bed's clasts are anchored to (rocks.md, "The bed is rubble").
  p.origin_mm = {x0, z0};
  p.ground.clear();
  p.thickness.clear();
  p.coarse.clear();
  p.sink.clear();
  p.slope.clear();
  p.blocks.clear();
  const SampleAt corner = from.at(ix, iz);
  y0 = corner.plan->ground[corner.i];
  any = false;
  for (u32 z = 0; z < p.depth; ++z)
    for (u32 x = 0; x < p.width; ++x) {
      const SampleAt s = from.at(ix + x, iz + z);
      const DepositPlan& plan = *s.plan;
      const u32 i = s.i;
      p.ground.push_back(static_cast<f32>(plan.ground[i] - y0));
      p.thickness.push_back(plan.thickness[i]);
      p.coarse.push_back(plan.coarse[i]);
      // G143: the edge field and the top's gradient, from the plan (rocks.md, "The edge and the
      // seams").
      p.sink.push_back(plan.sink[i]);
      p.slope.push_back(plan.slope[2 * i]);
      p.slope.push_back(plan.slope[2 * i + 1]);
      any = any || plan.thickness[i] > .001f;
    }
  // G143: the patch's blocks, local to its corner, and its rock: the bed most of its deposit and
  // its blocks were shed from (a patch is one material; the lowest type wins a tie).
  const BlocksAt shed = from.blocks(x0, z0);
  const BlockBuckets& buckets = *shed.buckets;
  const u32 slot = static_cast<u32>((bz - buckets.bz0) * buckets.columns + (bx - buckets.bx0));
  u32 votes[static_cast<u32>(RockType::Dolostone) + 1] = {};
  overhang = 0;
  for (u32 k = buckets.first_block[slot]; k < buckets.first_block[slot + 1]; ++k) {
    const DepositPlanBlock& b = shed.plan->blocks[buckets.block_order[k]];
    DepositBlock local;
    local.x_m = static_cast<f32>(static_cast<f64>(b.x_mm - x0) / 1000.0);
    local.z_m = static_cast<f32>(static_cast<f64>(b.z_mm - z0) / 1000.0);
    local.y_m = static_cast<f32>(b.y_m - y0);
    for (u32 a = 0; a < 3; ++a)
      local.half[a] = static_cast<f32>(b.half[a]);
    local.slope[0] = static_cast<f32>(b.slope[0]);
    local.slope[1] = static_cast<f32>(b.slope[1]);
    local.yaw = static_cast<f32>(b.yaw);
    local.buried = static_cast<f32>(b.buried);
    local.seed = b.seed;
    p.blocks.push_back(local);
    overhang = std::max(overhang, std::max(b.half[0], b.half[2]));
    ++votes[static_cast<u32>(b.type)];
  }
  any = any || !p.blocks.empty();
  if (from.has_rock()) {
    for (u32 z = 0; z < p.depth; ++z)
      for (u32 x = 0; x < p.width; ++x) {
        const SampleAt s = from.at(ix + x, iz + z);
        if (s.plan->thickness[s.i] > .001f) ++votes[static_cast<u32>(s.plan->rock[s.i])];
      }
    u32 best = 0;
    for (u32 t = 1; t <= static_cast<u32>(RockType::Dolostone); ++t)
      if (votes[t] > votes[best]) best = t;
    if (votes[best] > 0) p.type = static_cast<RockType>(best);
  }
}

// One candidate patch: whether it holds anything, checked, and where it stands. False with the
// sentence when it holds something no mesh can be built of.
template <typename Source>
bool place_patch(const Entry& e, const Source& from, i64 bx, i64 bz, u32 id, PatchPlace& at,
                 bool& any, std::string& why) {
  DepositPatch p;
  i64 x0 = 0, z0 = 0, x1 = 0, z1 = 0;
  f64 y0 = 0, overhang = 0;
  any = false;
  make_patch(e, from, bx, bz, id, p, x0, z0, y0, x1, z1, any, overhang);
  if (!any) return true;
  if (!deposit_patch_in_range(p, why)) return false;
  // Validate capacity before returning a scene that would fail later in its mesh build, without
  // building it (G143): the patch is solved when its tile's mesh is built through the mesh
  // generator registry and the derived-data cache.
  // G191: no triangle cap here; the build holds a patch under a streamed host's cluster limit
  // (deposits.cpp, `build_deposit_container`).
  if (!deposit_patch_fits(p, why)) return false;
  at = {};
  at.placement.position = {static_cast<f64>(x0) / 1000.0, y0, static_cast<f64>(z0) / 1000.0};
  at.placement.id = id;
  const i64 tx = floor_div(x0, e.tile_mm), tz = floor_div(z0, e.tile_mm);
  if (tx < std::numeric_limits<i32>::min() || tx > std::numeric_limits<i32>::max() ||
      tz < std::numeric_limits<i32>::min() || tz > std::numeric_limits<i32>::max()) {
    why = "deposits: tile coordinate out of range";
    return false;
  }
  at.tile = {static_cast<i32>(tx), static_cast<i32>(tz)};
  at.width = static_cast<f64>(x1 - x0) / 1000.0;
  at.depth = static_cast<f64>(z1 - z0) / 1000.0;
  at.bx = bx;
  at.bz = bz;
  return true;
}

// ---- G192: the cells a tile reads ----
// Whether the host's ground was edited, and the ground before it was (G190).
bool ground_before(const scene_gen::Context& context, scene_gen::Ground& before) {
  before = context.uncut();
  return before.present() && (before.surface_fn != context.ground.surface_fn ||
                              before.context != context.ground.context);
}
// A cell's plan by its key, or made: under the cell's `making`.
bool plan_cell(const Entry& e, Cell& cell, u32 column, u32 row, const scene_gen::Context& c) {
  const DepositCells& grid = e.cells->grid;
  const DepositWindow window = grid.window(column, row), core = grid.core(column, row);
  scene_gen::Ground before;
  const bool edited = ground_before(c, before);
  if (!plan_key(e.layer, c.ground, edited ? &before : nullptr, c.site, e.world_seed, &window,
                cell.key, cell.why))
    return false;
  // A small region's cells may share a window and own different parts of it.
  cell.key = hash_combine(cell.key, (static_cast<u64>(row) << 32) | column);
  const DepositPlan* plan = hold_plan(cell.key);
  if (plan == nullptr) {
    DepositPlan made;
    DepositCellReport report;
    if (!plan_deposits_cell(e.layer, c.ground, grid, column, row, made, report, cell.why,
                            edited ? &before : nullptr, c.site))
      return false;
    if (report.open_feet > 0)
      ENGINE_LOG_WARN(log_deposits, "a deposits cell's apron is shorter than a face that feeds it",
                      log::field("x_m", static_cast<f64>(core.x0) / 1000.0),
                      log::field("z_m", static_cast<f64>(core.z0) / 1000.0),
                      log::field("feet", static_cast<u64>(report.open_feet)),
                      log::field("apron_m", static_cast<f64>(e.layer.apron_m)));
    ENGINE_LOG_DEBUG(log_deposits, "deposits cell planned",
                     log::field("x_m", static_cast<f64>(core.x0) / 1000.0),
                     log::field("z_m", static_cast<f64>(core.z0) / 1000.0),
                     log::field("piles", static_cast<u64>(made.piles.size())),
                     log::field("blocks", static_cast<u64>(made.blocks.size())),
                     log::field("window_samples", report.window_samples));
    // The drainage is the plan's own working; a patch never reads it.
    made.drainage_m2 = Vector<f64>();
    plan = keep_plan(cell.key, std::move(made));
  }
  cell.blocks.bx0 = floor_div(core.x0, e.patch_mm);
  cell.blocks.bz0 = floor_div(core.z0, e.patch_mm);
  // To the last patch that starts in the cell: the region's last sample alone starts none.
  cell.blocks.columns =
      std::min(floor_div(core.x1, e.patch_mm), e.blocks.bx0 + e.blocks.columns - 1) -
      cell.blocks.bx0 + 1;
  cell.blocks.rows =
      std::min(floor_div(core.z1, e.patch_mm), e.blocks.bz0 + e.blocks.rows - 1) -
      cell.blocks.bz0 + 1;
  bucket_blocks(*plan, e.patch_mm, cell.blocks);
  cell.plan = plan;
  return true;
}
// The cells one ask reads, held from the first read to the last: a cell held is never let go.
class HeldCells {
 public:
  explicit HeldCells(CellStore& store) : store_(store) {}
  HeldCells(const HeldCells&) = delete;
  HeldCells& operator=(const HeldCells&) = delete;
  ~HeldCells() {
    std::lock_guard<std::mutex> lock(store_.mutex);
    for (u32 slot : held_)
      --store_.cells[slot]->users;
  }
  bool hold(const Entry& e, u32 column, u32 row, const scene_gen::Context& c, std::string& why) {
    const u32 slot = row * store_.grid.columns + column;
    Cell& cell = *store_.cells[slot];
    std::lock_guard<std::mutex> making(cell.making);
    if (cell.plan == nullptr) {
      if (cell.why.empty()) (void)plan_cell(e, cell, column, row, c);
      if (cell.plan == nullptr) {
        why = cell.why;
        return false;
      }
    }
    std::lock_guard<std::mutex> lock(store_.mutex);
    if (!cell.resident) {
      cell.resident = true;
      store_.resident.push_back(slot);
      store_.samples += cell.plan->ground.size();
    }
    ++cell.users;
    cell.used = ++store_.clock;
    held_.push_back(slot);
    let_go_oldest();
    return true;
  }

 private:
  // Under the store's mutex: the cells asked for longest ago go until the rest are within the
  // limit. One being read or held is passed over; its `making` is tried and never waited for, since
  // a thread that has it may be waiting for the store.
  void let_go_oldest() {
    const u64 limit = static_cast<u64>(resident_samples.get());
    while (store_.samples > limit) {
      u32 oldest = ~0u;
      for (u32 k = 0; k < store_.resident.size(); ++k) {
        const Cell& cell = *store_.cells[store_.resident[k]];
        if (cell.users == 0 &&
            (oldest == ~0u || cell.used < store_.cells[store_.resident[oldest]]->used))
          oldest = k;
      }
      if (oldest == ~0u) return;
      Cell& cell = *store_.cells[store_.resident[oldest]];
      std::unique_lock<std::mutex> theirs(cell.making, std::try_to_lock);
      if (!theirs.owns_lock()) return;
      store_.samples -= cell.plan->ground.size();
      release_plan(cell.key);
      cell.plan = nullptr;
      cell.blocks = {};
      cell.resident = false;
      store_.resident.erase_at(oldest);
    }
  }
  CellStore& store_;
  Vector<u32> held_;
};
// A tiled layer's patches on a tile, in the region's order, their cells held by `held`.
bool tile_patches(const Entry& e, scene_gen::TileCoord tile, const scene_gen::Context& c,
                  HeldCells& held, Vector<PatchPlace>& out, std::string& why) {
  const DepositCells& g = e.cells->grid;
  const i64 x0 = std::max(g.region.x0, static_cast<i64>(tile.x) * e.tile_mm);
  const i64 z0 = std::max(g.region.z0, static_cast<i64>(tile.z) * e.tile_mm);
  const i64 x1 = std::min(g.region.x1, (static_cast<i64>(tile.x) + 1) * e.tile_mm);
  const i64 z1 = std::min(g.region.z1, (static_cast<i64>(tile.z) + 1) * e.tile_mm);
  if (x0 >= x1 || z0 >= z1) return true;
  // The far borders' samples are a neighbour cell's when the tile ends where its cell does.
  for (u32 row = g.row_of(z0); row <= g.row_of(z1); ++row)
    for (u32 column = g.column_of(x0); column <= g.column_of(x1); ++column)
      if (!held.hold(e, column, row, c, why)) return false;
  const CellPlans from{e};
  for (i64 bz = floor_div(z0, e.patch_mm); bz <= floor_div(z1 - 1, e.patch_mm); ++bz)
    for (i64 bx = floor_div(x0, e.patch_mm); bx <= floor_div(x1 - 1, e.patch_mm); ++bx) {
      const u32 id =
          static_cast<u32>((bz - e.blocks.bz0) * e.blocks.columns + (bx - e.blocks.bx0)) + 1;
      PatchPlace at;
      bool any = false;
      if (!place_patch(e, from, bx, bz, id, at, any, why)) return false;
      if (any) out.push_back(at);
    }
  return true;
}

// The host's tile and the layer's patch against the samples: patches that divide the tile, whole
// spacings each. Sets the entry's two edges.
bool check_edges(Entry& e, const scene_gen::Context& context, i64 spacing_mm, std::string& why) {
  auto refuse = [&](const char* message) {
    why = message;
    return false;
  };
  if (!(context.tile_size >= .25f && context.tile_size <= 100000.0f))
    return refuse("deposits: invalid tile_size");
  e.tile_mm = scene_gen::nearest_mm(static_cast<f64>(context.tile_size));
  if (e.tile_mm % spacing_mm != 0)
    return refuse("deposits: tile_size must be a whole number of spacings");
  const f64 patch_edge = static_cast<f64>(e.layer.patch_m);
  if (!(patch_edge >= 1 && patch_edge <= 32 && e.layer.patch_m >= e.layer.spacing_m))
    return refuse("deposits: invalid patch_m");
  e.patch_mm = scene_gen::nearest_mm(patch_edge);
  if (e.tile_mm % e.patch_mm != 0 || e.patch_mm % spacing_mm != 0 || e.patch_mm / spacing_mm > 64)
    return refuse(
        "deposits: patch_m must divide tile_size and contain at most 64 whole spacings");
  return true;
}
// The region's patch lattice: a patch's id is its place on it, row by row, plus one.
void lay_patches(Entry& e, const DepositWindow& region) {
  e.blocks.bx0 = floor_div(region.x0, e.patch_mm);
  e.blocks.bz0 = floor_div(region.z0, e.patch_mm);
  e.blocks.columns = floor_div(region.x1 - 1, e.patch_mm) - e.blocks.bx0 + 1;
  e.blocks.rows = floor_div(region.z1 - 1, e.patch_mm) - e.blocks.bz0 + 1;
}
// G192: a tiled layer opens on its fields alone. Everything a plan or a patch could refuse that
// does not depend on the ground is refused here; what does (a height that is not finite) is a
// tile's refusal, which the host logs.
bool open_cells(Entry& e, const scene_gen::Context& context, std::string& why) {
  if (!context.ground.present()) {
    why = "engine.rocks deposits: invalid ground (required)";
    return false;
  }
  auto store = std::make_unique<CellStore>();
  if (!deposit_cells(e.layer, store->grid, why)) return false;
  const DepositCells& g = store->grid;
  if (!check_edges(e, context, g.spacing_mm, why)) return false;
  if (g.cell_mm % e.tile_mm != 0) {
    why = "deposits: cell_m must be a whole number of tile_size";
    return false;
  }
  if (!scene_gen::generator_derived_dir(context, "deposits", "deposits", e.root, why)) return false;
  lay_patches(e, g.region);
  // A patch's sixteen pieces are named past every patch, and the far tiles past every piece.
  if (e.blocks.columns * e.blocks.rows >= static_cast<i64>(k_far_tile_id_base / 16u)) {
    why = "deposits: patch_m (too many patches over the region to name)";
    return false;
  }
  for (const i64 end : {g.region.x0, g.region.z0, g.region.x1, g.region.z1}) {
    const i64 t = floor_div(end, e.tile_mm);
    if (t < std::numeric_limits<i32>::min() || t >= std::numeric_limits<i32>::max()) {
      why = "deposits: tile coordinate out of range";
      return false;
    }
  }
  // The fullest patch: one the deposit covers, against the layer's triangle budget.
  DepositPatch full = e.layer.patch;
  full.width = static_cast<u32>(e.patch_mm / g.spacing_mm) + 1;
  full.depth = full.width;
  full.spacing_m = e.layer.spacing_m;
  full.ground.assign(full.width * full.depth, 0.0f);
  full.thickness.assign(full.width * full.depth, 0.1f);
  full.coarse.assign(full.width * full.depth, 0.0f);
  if (!deposit_patch_fits(full, why)) return false;
  store->cells.reserve(g.columns * g.rows);
  for (u32 k = 0; k < g.columns * g.rows; ++k)
    store->cells.push_back(std::make_unique<Cell>());
  ENGINE_LOG_INFO(log_deposits, "deposits planned as its tiles ask",
                  log::field("cells", static_cast<u64>(store->cells.size())),
                  log::field("cell_m", static_cast<f64>(e.layer.cell_m)),
                  log::field("apron_m", static_cast<f64>(e.layer.apron_m)));
  e.cells = std::move(store);
  return true;
}

bool open(const JsonValue& params, const scene_gen::Context& context, void** state,
          std::string* error) {
  *state = nullptr;
  auto e = std::make_unique<Entry>();
  schema::ReadContext reader;
  // A placement entry carries no version; only a version-1 layer names `talus_depth_m`.
  const bool version_1 = params.is_object() && params.find("talus_depth_m") != nullptr;
  if (!(version_1 ? schema::from_json_versioned(e->layer, params, 1, reader)
                  : schema::from_json(e->layer, params, reader)) ||
      !reader.ok()) {
    std::string message = "engine.rocks.DepositLayer";
    for (const auto& d : reader.diagnostics)
      message += "; " + d.path + ": " + d.message;
    return refused(error, message);
  }
  if (context.stand.present())
    return refused(error, "deposits require static ground; rebake for changed terrain");
  if (!(e->layer.far_rings >= 1 && e->layer.far_rings <= 8))
    return refused(error, "engine.rocks.DepositLayer: far_rings 1..8");
  if (!(e->layer.near_rings >= 1 && e->layer.near_rings <= e->layer.far_rings))
    return refused(error, "engine.rocks.DepositLayer: near_rings 1..far_rings");
  DepositPatch validation = e->layer.patch;
  validation.width = 2;
  validation.depth = 2;
  validation.spacing_m = e->layer.spacing_m;
  validation.ground.assign(4, 0.0f);
  validation.thickness.assign(4, 0.1f);
  validation.coarse.assign(4, 0.0f);
  std::string validation_error;
  if (!deposit_patch_in_range(validation, validation_error))
    return refused(error, validation_error);
  auto absolute_image = [&](std::optional<std::string>& path) {
    if (path && !path->empty()) {
      std::error_code path_error;
      const auto input = std::filesystem::path(*path);
      const auto resolved = std::filesystem::absolute(
          input.is_absolute() ? input : std::filesystem::path(context.dir) / input, path_error);
      if (path_error) return false;
      *path = resolved.generic_string();
    }
    return true;
  };
  auto& material = e->layer.patch.material;
  if (!absolute_image(material.base_color) || !absolute_image(material.normal) ||
      !absolute_image(material.roughness) || !absolute_image(material.metallic) ||
      !absolute_image(material.height))
    return refused(error, "deposits: cannot resolve material image path");
  std::string why;
  e->world_seed = context.world_seed;
  if (e->layer.cell_m != 0.0f) {
    if (!open_cells(*e, context, why)) return refused(error, why);
    *state = e.release();
    return true;
  }
  // G190: the ground before its edits, where the host has edits, so a face an edit cut sheds
  // nothing (the scene reader's `Context::uncut()`; a host that offers none hands the ground).
  scene_gen::Ground before;
  const bool edited = ground_before(context, before);
  if (!plan_key(e->layer, context.ground, edited ? &before : nullptr, context.site,
                context.world_seed, nullptr, e->key, why))
    return refused(error, why);
  e->plan = hold_plan(e->key);
  const bool found = e->plan != nullptr;
  if (!found) {
    DepositPlan plan;
    if (!plan_deposits(e->layer, context.ground, plan, why, edited ? &before : nullptr,
                       context.site))
      return refused(error, why);
    // The drainage is the plan's own working; a patch never reads it.
    plan.drainage_m2 = Vector<f64>();
    e->plan = keep_plan(e->key, std::move(plan));
  }
  const DepositPlan& plan = *e->plan;
  if (!check_edges(*e, context, plan.spacing_mm, why)) return refused(error, why);
  // The recipes are named under the host's root and nowhere else (T119; scene_gen.md, "The
  // derived-data root"): an entry opened with no root is refused by name rather than rooted at a
  // guess. Nothing is written there (G191): a recipe travels with its tile, and its `path` is
  // where its file would be, the name a host's cache and log know it by.
  if (!scene_gen::generator_derived_dir(context, "deposits", "deposits", e->root, why))
    return refused(error, why);
  const RegionPlan from{*e};
  lay_patches(*e, from.region());
  bucket_blocks(plan, e->patch_mm, e->blocks);
  u32 id = 0;
  for (i64 bz = e->blocks.bz0; bz < e->blocks.bz0 + e->blocks.rows; ++bz)
    for (i64 bx = e->blocks.bx0; bx < e->blocks.bx0 + e->blocks.columns; ++bx) {
      ++id;
      PatchPlace at;
      bool any = false;
      if (!place_patch(*e, from, bx, bz, id, at, any, why)) return refused(error, why);
      if (any) e->patches.push_back(at);
    }
  // G143, G190: what the plan found, once an entry: a scene's piles and blocks by count, what it
  // moved on and refused, and whether this open made the plan or found it (T120).
  f64 refused_m3 = 0;
  for (const auto& r : plan.refused)
    refused_m3 += r.volume_m3;
  ENGINE_LOG_INFO(log_deposits, found ? "deposits plan reused" : "deposits planned",
                  log::field("piles", static_cast<u64>(plan.piles.size())),
                  log::field("blocks", static_cast<u64>(plan.blocks.size())),
                  log::field("patches", static_cast<u64>(e->patches.size())),
                  log::field("moved", static_cast<u64>(plan.moved)),
                  log::field("refused", static_cast<u64>(plan.refused.size())),
                  log::field("refused_m3", refused_m3));
  *state = e.release();
  return true;
}
void close(void* state) noexcept { delete static_cast<Entry*>(state); }
bool allowed(const Entry& e, const PatchPlace& p, const scene_gen::Context& c) {
  // G135: a patch whose every corner and middle is over a hole has no ground to lie on (only holes:
  // gravel and rubble in a stream's bed are what a stream is). A scene with none asks nothing.
  if (c.exclusion != nullptr) {
    const f64 x0 = p.placement.position.x, z0 = p.placement.position.z;
    bool all = true;
    for (u32 k = 0; k < 5 && all; ++k) {
      const f64 fx = k == 4 ? 0.5 : static_cast<f64>(k & 1u);
      const f64 fz = k == 4 ? 0.5 : static_cast<f64>(k >> 1);
      all = c.excluded_mm(scene_gen::nearest_mm(x0 + fx * p.width),
                          scene_gen::nearest_mm(z0 + fz * p.depth), scene_gen::k_exclude_holes);
    }
    if (all) return false;
  }
  if (!e.layer.avoid_earlier) return true;
  for (const auto& f : c.earlier) {
    const f64 x = static_cast<f64>(f.x_mm) / 1000.0 - p.placement.position.x;
    const f64 z = static_cast<f64>(f.z_mm) / 1000.0 - p.placement.position.z;
    const f64 dx = x - std::clamp(x, 0.0, p.width), dz = z - std::clamp(z, 0.0, p.depth);
    const f64 r = f.radius + static_cast<f64>(e.layer.clear_m);
    if (dx * dx + dz * dz <= r * r) return false;
  }
  return true;
}
// G191: a patch's mesh, handed as its recipe with the placement that names it; a patch whose
// finest form is over `k_deposit_piece_triangles` as its pieces (rocks.md, "A patch under the
// cluster limit"), each its own mesh and placement at its own corner, so no mesh a tile hands is
// over a streamed host's cluster limit and none is coarser or sparser than the patch it is of.
template <typename Source>
void hand(const Entry& e, const Source& from, const PatchPlace& at,
          Vector<scene_gen::PlacementMesh>& meshes, Vector<scene_gen::Placement>& instances) {
  DepositPatch p;
  i64 x0 = 0, z0 = 0, x1 = 0, z1 = 0;
  f64 y0 = 0, overhang = 0;
  bool any = false;
  make_patch(e, from, at.bx, at.bz, at.placement.id, p, x0, z0, y0, x1, z1, any, overhang);
  Vector<DepositPiece> pieces;
  deposit_patch_pieces(p, pieces);
  const i64 spacing_mm = from.spacing_mm();
  const u64 patch_count = static_cast<u64>(e.blocks.columns * e.blocks.rows);
  JsonWriteOptions compact;
  compact.pretty = false;
  for (u32 k = 0; k < pieces.size(); ++k) {
    const DepositPatch& piece = pieces[k].patch;
    std::string text = write_json(schema::to_json(piece), compact);
    char name[64];
    std::snprintf(name, sizeof(name), "deposit-%016llx.deposit.json",
                  static_cast<unsigned long long>(deposit_source_hash(piece)));
    // Its reach from its corner: its diagonal and its largest block's overhang past it.
    f64 overhang_k = 0;
    for (const DepositBlock& b : piece.blocks)
      overhang_k = std::max(overhang_k, static_cast<f64>(std::max(b.half[0], b.half[2])));
    const f64 w = static_cast<f64>(static_cast<i64>(piece.width - 1) * spacing_mm) / 1000.0;
    const f64 d = static_cast<f64>(static_cast<i64>(piece.depth - 1) * spacing_mm) / 1000.0;
    const f64 reach = pieces.size() == 1
                          ? std::sqrt(at.width * at.width + at.depth * at.depth) + overhang
                          : std::sqrt(w * w + d * d) + overhang_k;
    scene_gen::Placement placed = at.placement;
    // A piece's corner, in whole millimetres; the patch's height, which its samples are from.
    placed.position.x =
        static_cast<f64>(x0 + static_cast<i64>(pieces[k].sample_x) * spacing_mm) / 1000.0;
    placed.position.z =
        static_cast<f64>(z0 + static_cast<i64>(pieces[k].sample_z) * spacing_mm) / 1000.0;
    // The first piece keeps the patch's name; the k-th is named past every patch's.
    placed.id = static_cast<u32>(at.placement.id + k * patch_count);
    placed.mesh = meshes.size();  // no resident kit: a tile's meshes are all its own
    meshes.push_back(scene_gen::PlacementMesh(io::join_path(e.root, name),
                                              std::string("deposits/") + name, 0, std::move(text),
                                              static_cast<f32>(reach)));
    instances.push_back(placed);
  }
}
// Every patch of `patches` on `tile` the entry allows, as the near form hands them.
template <typename Source>
void hand_near(const Entry& e, const Source& from, std::span<const PatchPlace> patches,
               scene_gen::TileCoord tile, const scene_gen::Context& c, scene_gen::Placements& out) {
  for (const auto& p : patches)
    if (p.tile == tile && allowed(e, p, c)) {
      hand(e, from, p, out.meshes, out.instances);
      ++out.things;
    }
}
// The form a ring draws (G191, G198): 0 the patches before `near_rings`; 2 + k the far tile at the
// far form's level k (rocks.md, "A deposit past the first ring"); 1 nothing past `far_rings`. A
// whole read is near.
u8 form_of(const Entry& e, const scene_gen::Context& c) {
  if (c.ring == scene_gen::k_no_ring || c.ring < e.layer.near_rings) return 0;
  if (c.ring >= e.layer.far_rings) return 1;
  const u32 level = std::min<u32>(c.ring - e.layer.near_rings, geometry::k_far_form_levels - 1);
  return static_cast<u8>(2 + level);
}
// G198's second pass: the patches' recipe budget one far tile stands for, at most. Four patches at
// the forest's budget (128,000 triangles each) built a far tile of 2,261 clusters, 55% of a
// streamed host's 4,096 (`renderer.meshes.max_clusters`); a whole 64 m tile of them built 4,385 to
// 4,761 on G191's streamed scene and was refused by name (rocks.md, "A deposit past the first
// ring"). So a tile's patches are handed as far tiles of square blocks of the patch lattice, as
// many patches a block as this holds, at the least one.
constexpr u64 k_far_tile_budget_triangles = 512'000;
// The side of a far tile's block, in patches: the largest power of two whose square of patches'
// budgets is within `k_far_tile_budget_triangles`.
i64 far_block_patches(const Entry& e) {
  const u64 each = std::max<u64>(e.layer.patch.triangle_budget, 1);
  i64 side = 1;
  while (side < 64 && static_cast<u64>(4 * side * side) * each <= k_far_tile_budget_triangles)
    side *= 2;
  return side;
}
template <typename Source>
void hand_far_block(const Entry& e, const Source& from, std::span<const PatchPlace> patches,
                    scene_gen::TileCoord tile, const scene_gen::Context& c, u32 level, i64 side,
                    i64 block_x, i64 block_z, scene_gen::Placements& out);
// G198: a tile's patches past `near_rings` as far tiles (scene_gen/far_tile.h), one a block of
// `far_block_patches` patches: every piece the near form hands, as a member, at its place from the
// tile's corner, drawn at `level`; each far tile one placement at the corner. Nothing when no patch
// of the tile is allowed.
template <typename Source>
void hand_far(const Entry& e, const Source& from, std::span<const PatchPlace> patches,
              scene_gen::TileCoord tile, const scene_gen::Context& c, u32 level,
              scene_gen::Placements& out) {
  const i64 side = far_block_patches(e);
  // The blocks in the order their first patch comes, and each patch's block.
  Vector<i64> block_x, block_z;
  for (const auto& p : patches) {
    if (!(p.tile == tile) || !allowed(e, p, c)) continue;
    const i64 bx = floor_div(p.bx, side), bz = floor_div(p.bz, side);
    bool seen = false;
    for (u32 b = 0; b < block_x.size() && !seen; ++b)
      seen = block_x[b] == bx && block_z[b] == bz;
    if (!seen) {
      block_x.push_back(bx);
      block_z.push_back(bz);
    }
  }
  for (u32 b = 0; b < block_x.size(); ++b)
    hand_far_block(e, from, patches, tile, c, level, side, block_x[b], block_z[b], out);
}
template <typename Source>
void hand_far_block(const Entry& e, const Source& from, std::span<const PatchPlace> patches,
                    scene_gen::TileCoord tile, const scene_gen::Context& c, u32 level, i64 side,
                    i64 block_x, i64 block_z, scene_gen::Placements& out) {
  Vector<scene_gen::PlacementMesh> meshes;
  Vector<scene_gen::Placement> instances;
  u32 first_id = 0;
  bool first = true;
  for (const auto& p : patches) {
    if (!(p.tile == tile) || !allowed(e, p, c)) continue;
    if (floor_div(p.bx, side) != block_x || floor_div(p.bz, side) != block_z) continue;
    if (first) first_id = p.placement.id;
    first = false;
    hand(e, from, p, meshes, instances);
    ++out.things;
  }
  if (instances.empty()) return;
  const i64 tile_mm = scene_gen::nearest_mm(static_cast<f64>(c.tile_size));
  const i64 x0 = static_cast<i64>(tile.x) * tile_mm, z0 = static_cast<i64>(tile.z) * tile_mm;
  const i64 y0 = scene_gen::nearest_mm(instances[0].position.y);
  scene_gen::FarTile far;
  far.level = level;
  far.meshes = std::move(meshes);
  for (const scene_gen::Placement& placed : instances) {
    scene_gen::FarTilePlacement fp;
    fp.mesh = placed.mesh;
    fp.x_mm = scene_gen::nearest_mm(placed.position.x) - x0;
    fp.y_mm = scene_gen::nearest_mm(placed.position.y) - y0;
    fp.z_mm = scene_gen::nearest_mm(placed.position.z) - z0;
    far.placements.push_back(fp);
    // What a later entry is handed of the ground the pieces stand on: each piece's disc, as the
    // near ring's placements give it, and not one disc over the whole tile.
    out.shapes.add_disc(scene_gen::nearest_mm(placed.position.x),
                        scene_gen::nearest_mm(placed.position.z),
                        static_cast<f64>(far.meshes[placed.mesh].reach));
  }
  scene_gen::PlacementMesh mesh;
  std::string why;
  // Reach 0: the far tile's own footprint is a point, its pieces' are the shapes above.
  if (!scene_gen::far_tile_mesh(far, e.root, 0.0f, mesh, &why)) return;
  scene_gen::Placement at;
  at.position = {static_cast<f64>(x0) / 1000.0, static_cast<f64>(y0) / 1000.0,
                 static_cast<f64>(z0) / 1000.0};
  // Named past every piece's: the patch count times the most pieces a patch is cut into.
  at.id = static_cast<u32>(first_id + k_far_tile_id_base);
  at.mesh = out.meshes.size();  // a tile's blocks each hand their own far tile; no resident kit
  out.meshes.push_back(std::move(mesh));
  out.instances.push_back(at);
}
bool expand(void* state, const scene_gen::Context& c, scene_gen::Placements& out,
            std::string* error) {
  if (c.stand.present())
    return refused(error, "deposits require static ground; rebake for changed terrain");
  // A whole read appends after what `out` already lists: each placement names the mesh it handed.
  const auto& e = *static_cast<Entry*>(state);
  if (e.cells != nullptr) {
    // G192: tile by tile, so a whole read holds no more of the region than a walk does. The patches
    // are the untiled layer's, in the tiles' order and not the region's rows'.
    const DepositWindow r = e.cells->grid.region;
    for (i64 tz = floor_div(r.z0, e.tile_mm); tz <= floor_div(r.z1 - 1, e.tile_mm); ++tz)
      for (i64 tx = floor_div(r.x0, e.tile_mm); tx <= floor_div(r.x1 - 1, e.tile_mm); ++tx) {
        const scene_gen::TileCoord at{static_cast<i32>(tx), static_cast<i32>(tz)};
        HeldCells held(*e.cells);
        Vector<PatchPlace> patches;
        std::string why;
        if (!tile_patches(e, at, c, held, patches, why)) return refused(error, why);
        hand_near(e, CellPlans{e}, std::span<const PatchPlace>(patches.data(), patches.size()), at,
                  c, out);
      }
    return true;
  }
  for (const auto& p : e.patches)
    if (allowed(e, p, c)) {
      hand(e, RegionPlan{e}, p, out.meshes, out.instances);
      ++out.things;
    }
  return true;
}
// A tile's patches in the form its ring draws, near or far.
template <typename Source>
void hand_form(const Entry& e, const Source& from, std::span<const PatchPlace> patches,
               scene_gen::TileCoord tile, const scene_gen::Context& c, u8 form,
               scene_gen::Placements& out) {
  if (form >= 2)
    hand_far(e, from, patches, tile, c, form - 2u, out);
  else
    hand_near(e, from, patches, tile, c, out);
}
bool tile(void* state, scene_gen::TileCoord tile, const scene_gen::Context& c,
          scene_gen::Placements& out, std::string* error) {
  if (c.stand.present())
    return refused(error, "deposits require static ground; rebake for changed terrain");
  out.clear();
  const auto& e = *static_cast<Entry*>(state);
  const u8 form = form_of(e, c);
  // A host counts at most four kinds: the far tile's levels past the first share the last.
  out.kind = std::min<u8>(form, 3);
  if (form == 1) return true;
  if (e.cells != nullptr) {
    HeldCells held(*e.cells);
    Vector<PatchPlace> patches;
    std::string why;
    if (!tile_patches(e, tile, c, held, patches, why)) return refused(error, why);
    hand_form(e, CellPlans{e}, std::span<const PatchPlace>(patches.data(), patches.size()), tile, c,
              form, out);
    return true;
  }
  hand_form(e, RegionPlan{e}, std::span<const PatchPlace>(e.patches.data(), e.patches.size()), tile,
            c, form, out);
  return true;
}
bool occupies(const void* state, scene_gen::TileCoord tile) noexcept {
  const Entry& e = *static_cast<const Entry*>(state);
  // G192: a tiled layer has planned nothing yet, so every tile of its region may hold a patch.
  if (e.cells != nullptr) {
    const DepositWindow& r = e.cells->grid.region;
    const i64 x = static_cast<i64>(tile.x) * e.tile_mm, z = static_cast<i64>(tile.z) * e.tile_mm;
    return x < r.x1 && z < r.z1 && x + e.tile_mm > r.x0 && z + e.tile_mm > r.z0;
  }
  for (const auto& p : e.patches)
    if (p.tile == tile) return true;
  return false;
}
u8 representation(const void* state, const scene_gen::Context& c) noexcept {
  return form_of(*static_cast<const Entry*>(state), c);
}
constexpr scene_gen::PlacementGeneratorDesc k_deposits{.name = "deposits",
                                                       .open = &open,
                                                       .close = &close,
                                                       .expand = &expand,
                                                       .meshes = nullptr,
                                                       .tile = &tile,
                                                       .occupies = &occupies,
                                                       .representation = &representation,
                                                       .tile_meshes = true,
                                                       // hands the patches planned at open; a far
                                                       // tile's recipe is made in memory; a tiled
                                                       // layer's cells are planned under locks
                                                       .tile_reentrant = true};
const scene_gen::Registrar k_registrar{k_deposits};
}  // namespace

u64 deposit_plans_made() {
  PlanCache& c = plan_cache();
  std::lock_guard<std::mutex> lock(c.mutex);
  return c.plans_made;
}
}  // namespace engine::rocks
