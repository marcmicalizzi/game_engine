// engine-view's streamed world (world_view.h).
#include "world_view.h"

#include "game_runner.h"  // k_max_placement_query_m: what the query cache is bounded by

// What `anim_lod.h` brought in before it read the animation capability's rule (A44), which a
// build without the capability (no-ECS, minimal) has no header for.
#include <domain/sim/tiers.h>
#include <systems/renderer/view_set.h>

#if ENGINE_VIEW_WORLD

#include <core/json/json.h>
#include <core/log/log.h>
#include <core/schema/json_reflect.h>
#include <core/time/time.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flythrough.h>
#include <systems/world/scene_consumers.h>
#include <systems/world/tile_ring.h>

#include <algorithm>
#include <cmath>
#include <schemas/world_tiles.h>

namespace engine::view {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_view_world, "view.world");

// Tiles of placements stood on the moving sand again an update: a full pass over the held tiles
// takes their count over this many updates, nearest first (scatter.md, "A moving ground").
constexpr u32 k_restand_tiles = 4;

// **The most blocks one hand-over names** (F37; renderer.md, "The frame loop allocates nothing"),
// which the renderer reserves every list a hand-over grows from, once, at the load. A tile is
// active within the outer radius, widened by the hysteresis and a tile, of the one observer, the
// camera: the square of tiles round it, and a rate-limited update's activations over that for the
// few it leaves active outside. A tile's hand-off cells are runs of their own, each within the
// band's end, the margin, the lead (at most the band's end) and the hold of the eye, and a tile
// more for the placements' reach; at most a tile's own cells each. The game's props: one more.
u32 most_hand_over_blocks(const world::RingParams& ring,
                          const world::PlacementTilesConfig& config) {
  const f64 reach = static_cast<f64>(ring.radius[ring.ring_count - 1]) *
                        (1.0 + static_cast<f64>(ring.hysteresis)) +
                    1.0;
  const u64 side = 2 * static_cast<u64>(std::ceil(reach)) + 1;
  u64 blocks = side * side + ring.max_activations + 1;
  const f64 cell = static_cast<f64>(config.handoff_cell_m);
  if (config.handoff_to_m > 0.0f && cell > 0.0) {
    const f64 tile = static_cast<f64>(ring.tile_size);
    const f64 band = 2.0 * static_cast<f64>(config.handoff_to_m) +
                     static_cast<f64>(config.handoff_margin_m) +
                     static_cast<f64>(config.handoff_hold_m) + tile;
    const u64 cells_side = 2 * static_cast<u64>(std::ceil(band / cell)) + 1;
    const u64 per_tile = static_cast<u64>(std::ceil(tile / cell));
    blocks += std::min(cells_side * cells_side, side * side * per_tile * per_tile);
  }
  return static_cast<u32>(std::min<u64>(blocks, 0xffffffffull));
}

}  // namespace

ViewWorld::~ViewWorld() { close_log(); }

bool ViewWorld::create(const renderer::SceneData& data, renderer::SceneRenderer& renderer,
                       std::string* error, renderer::TerrainTileSet* tiles) {
  data_ = &data;
  renderer_ = &renderer;
  world::RingParams params;
  params.tile_size = data.world.tile_size;
  if (data.world.ring_count > 0) {
    params.ring_count = data.world.ring_count;
    for (u32 r = 0; r < world::k_max_rings; ++r)
      params.radius[r] = r < data.world.ring_count ? data.world.radius[r] : 0.0f;
  }
  params.hysteresis = data.world.hysteresis;
  params.max_activations = world::max_activations_tunable();
  params.max_deactivations = world::max_deactivations_tunable();
  // The world's tiles drawn: the ring the tile set was built for — the scene's block, or the
  // world's defaults for `--terrain-tiles` on a scene with none. **With no streamed placements the
  // ring takes no budget**: the drawn ground's events are a hash map's writes, and what they cost
  // is the renderer's rebuild, which runs on its own worker and takes whatever changed since the
  // last one in one go. The default budget of eight activations an update fell behind the flow of
  // desert-endless's rings at 100 m/s (about ten a frame, counting the tiles moving inwards), and
  // its horizon thinned: 8,971 of 12,900 tiles held after 12 km (renderer.md, "Which tiles").
  // **Nor with streamed placements beside them** (2026-10-12): the placements' cost is the tiles
  // their kinds reach — a scatter layer's `far` leaves every outer ring's tile empty at the cost
  // of a mask (scatter.md, "The budget is the LOD policy") — so the ring that draws to the horizon
  // is not held to a budget a few near tiles would be.
  if (tiles != nullptr) {
    params = world::DrawnTiles::ring_params(tiles->tiles_desc());
    params.max_activations = 0;
    params.max_deactivations = 0;
  }
  const char* why = nullptr;
  if (!world_.configure(params, &why)) {
    if (error != nullptr) *error = std::string("the scene's world rings: ") + why;
    return false;
  }
  placements_config_.tile_size = params.tile_size;
  placements_config_.ring_count = params.ring_count;
  if (data.world.ring_count > 0) {
    for (u32 r = 0; r < data.world.ring_count; ++r)
      placements_config_.ruins[r] = static_cast<world::RingRuins>(data.world.ruins[r]);
  }
  // The drawn ground first: a tile is drawn before anything is placed on it (world.md, "The
  // order"), then what stands on it.
  if (tiles != nullptr) {
    drawn_.create(*tiles);
    drawn_consumer_ = world_.add_consumer(drawn_.consumer());
  }
  // The scene's streamed placement entries, whatever generators they name: the reader has already
  // refused a name this executable does not carry, and the consumer finds each by it again.
  if (!data.streamed.empty()) {
    // In the declared order, through the one function that states it; the drawn ground, when the
    // world draws one, is registered above. The pair budget is the renderer's own: with the ray
    // tracing chain, what the device's geometry indices name over the views.
    placements_config_.max_pairs = renderer.scene().pair_limit();
    placements_config_.fixed_pairs = renderer.scene().static_pair_count();
    world::admission_tunables(placements_config_);  // no trading at the cap (T131)
    if (!placements_.create(data, placements_config_, error)) return false;
    placements_.set_run_sink(&ViewWorld::hand_over, this);
    renderer.declare_dynamic_tiles(most_hand_over_blocks(params, placements_config_));
    // A streamed world's tiles are built off this thread, and a tile's meshes too (world.md,
    // "Builds off the frame's thread", "A tile's meshes: residency by reference"): a pool of its
    // own, small — one job of tiles at a time and a mesh build or two beside it — since the frame's
    // own jobs keep the machine's workers.
    jobs::JobSystemConfig pool;
    pool.performance_workers = 1;
    pool.efficiency_workers = renderer.scene().mesh_room().slots != 0 ? 3u : 1u;
    pool.pin_threads = false;
    if (!mesh_jobs_.has_value()) mesh_jobs_.emplace(pool);
    placements_.set_build_jobs(&*mesh_jobs_);
    world::connect_scene_meshes(placements_, renderer,
                                renderer.scene().mesh_room().slots != 0 ? &*mesh_jobs_ : nullptr);
    placements_consumer_ = static_cast<u16>(world_.consumer_count());
    world::add_scene_consumers(world_, nullptr, &placements_);
    // Each scene mesh's kind for `nearest_placement`: the generator of the streamed entry whose
    // resident meshes it is (`StreamedPlacements::meshes`), by the generator's registered name.
    mesh_kind_.clear();
    kinds_.clear();
    for (const renderer::StreamedPlacements& entry : data.streamed) {
      u32 k = 0;
      while (k < kinds_.size() && kinds_[k] != entry.generator)
        ++k;
      if (k == kinds_.size()) kinds_.push_back(entry.generator);
      for (const u32 mesh : entry.meshes) {
        while (mesh_kind_.size() <= mesh)
          mesh_kind_.push_back(~u32{0});
        mesh_kind_[mesh] = k;
      }
    }
  }
  ENGINE_LOG_INFO(log_view_world, "world", log::field("tile_size", params.tile_size),
                  log::field("rings", params.ring_count), log::field("inner", params.radius[0]),
                  log::field("outer", params.radius[params.ring_count - 1]),
                  log::field("consumers", world_.consumer_count()),
                  log::field("max_activations", params.max_activations));
  return true;
}

// The tail goes over tile by tile: each tile's run of it is a block of its own in the renderer,
// named by the tile's key, so a change costs the renderer the tiles that changed and not the whole
// tail (docs/subsystems/renderer.md, "Instances that come and go"). The ranges are the ruins
// consumer's own, for the tail it is handing over.
bool ViewWorld::hand_over(void* context, std::span<const world::PlacementTiles::TileRange> runs,
                          std::string* error) {
  auto* self = static_cast<ViewWorld*>(context);
  // **Each tile's own instances and version** (W81): the renderer reads only the tiles whose
  // version it does not hold, and nothing writes a tail. Until 2026-10-31 the consumer wrote the
  // whole tail every commit and the renderer compared every tile of it against what it held.
  self->blocks_.clear();
  u32 total = 0;
  for (const world::PlacementTiles::TileRange& range : runs) {
    // A hand-off cell's run names its tile (G205): the renderer ages it by the tile's block.
    self->blocks_.push_back(renderer::DynamicBlock{
        range.key, range.first, range.count, range.ring, range.instances, range.version,
        range.from_version, range.changed, range.changed_count, range.part_of});
    total = range.first + range.count;
  }
  // The appended block (game_props.h): after the tiles, under its own key, from the props' own
  // list. It carries no version, so the renderer compares its few instances each time.
  if (self->extra_ != nullptr && !self->extra_->empty()) {
    self->blocks_.push_back(renderer::DynamicBlock{self->extra_key_, total,
                                                   static_cast<u32>(self->extra_->size()), 0,
                                                   self->extra_->data(), 0});
  }
  const std::span<const renderer::SceneInstance> whole;  // every block names its own
  // A world started over (a flythrough's repeat) is laid out again from scratch, as its first fill
  // was: without it each repeat would inherit where the last one's tiles ended up, and the repeats'
  // occlusion histories — and so their visible pair counts — would differ where their pictures
  // do not.
  const bool compact = self->compact_next_;
  self->compact_next_ = false;
  return self->renderer_->set_dynamic_instances(
      whole, std::span<const renderer::DynamicBlock>(self->blocks_.data(), self->blocks_.size()),
      error, compact);
}

bool ViewWorld::hand_over_now(std::string* error) {
  if (!valid()) return true;
  const std::span<const world::PlacementTiles::TileRange> runs =
      data_->streamed.empty() ? std::span<const world::PlacementTiles::TileRange>()
                              : placements_.runs();
  return hand_over(this, runs, error);
}

bool ViewWorld::nearest_placement(std::string_view kind, const WorldPos& from, f64 radius,
                                  WorldPos& out, f64& distance) {
  if (!valid() || !(radius > 0.0)) return false;
  u32 wanted = ~u32{0};
  for (u32 k = 0; k < kinds_.size(); ++k) {
    if (kinds_[k] == kind) wanted = k;
  }
  if (wanted == ~u32{0}) return false;
  const u32 entries = placements_.entries_for(kind);
  // The tiles the radius reaches, one square of them at a time out from the walker's, and in each
  // the instances the scene puts there (`query_tile`): a ruin's pieces, a scatter's rocks, each at
  // `origin + transform.position` (ADR-0053), measured over the ground. Square k's tiles are at
  // least `(k - 1/2) · tile - off` away — the square's inner edge less how far the walker stands
  // from its own tile's centre — so the search stops at the first square that cannot hold anything
  // nearer than the best so far, or anything within the radius at all. Ties go to the first met,
  // and the order is fixed (square by square, then z, then x), so the answer is the scene's.
  const f32 tile_size = placements_config_.tile_size;
  const f64 size = static_cast<f64>(tile_size);
  const i32 reach = static_cast<i32>(std::ceil(radius / size));
  const world::TileCoord centre = world::tile_at(from, tile_size);
  const WorldPos centre_at = world::tile_center(centre, tile_size);
  const f64 off = std::max(std::fabs(from.x - centre_at.x), std::fabs(from.z - centre_at.z));
  f64 best = radius * radius;
  bool found = false;
  const auto visit = [&](i32 dx, i32 dz) {
    const world::TileCoord tile{centre.x + dx, centre.z + dz};
    for (const renderer::SceneInstance& instance : placements_.query_tile(tile, entries)) {
      if (instance.mesh >= mesh_kind_.size() || mesh_kind_[instance.mesh] != wanted) continue;
      const f64 x = instance.origin.x + static_cast<f64>(instance.transform.position.x);
      const f64 z = instance.origin.z + static_cast<f64>(instance.transform.position.z);
      const f64 d2 = (x - from.x) * (x - from.x) + (z - from.z) * (z - from.z);
      if (d2 > best || (found && d2 == best)) continue;
      best = d2;
      found = true;
      out = WorldPos{x, instance.origin.y + static_cast<f64>(instance.transform.position.y), z};
    }
  };
  for (i32 k = 0; k <= reach; ++k) {
    const f64 nearest_possible = k == 0 ? 0.0 : (static_cast<f64>(k) - 0.5) * size - off;
    if (nearest_possible > radius) break;
    if (found && best <= nearest_possible * nearest_possible) break;
    if (k == 0) {
      visit(0, 0);
      continue;
    }
    for (i32 dz = -k; dz <= k; ++dz) {
      if (dz == -k || dz == k) {
        for (i32 dx = -k; dx <= k; ++dx)
          visit(dx, dz);
      } else {
        visit(-k, dz);
        visit(k, dz);
      }
    }
  }
  // The cache keeps the tiles within the runner's cap of the walker and drops the rest: bounded by
  // the cap, whatever radii the module alternates between (the fixture asks 6 m every tick and
  // 400 m once a second; trimming to each query's own reach would regenerate the far tiles every
  // second).
  placements_.trim_query_tiles(centre,
                               static_cast<i32>(std::ceil(k_max_placement_query_m / size)) + 1);
  if (found) distance = std::sqrt(best);
  return found;
}

void ViewWorld::query_stats(u64& generated_tiles, f64& generate_ms) const noexcept {
  generated_tiles = placements_.stats().queried;
  generate_ms = static_cast<f64>(placements_.stats().query_ns) / 1.0e6;
}

// The log is kept in memory and written whole at the end — a line an update is a few hundred bytes,
// a flythrough a few thousand updates — so writing it costs the timed frames nothing. Opening it
// writes the file empty at once, so a path that cannot be written is refused before the run.

bool ViewWorld::open_log(const std::string& path, std::string* error) {
  close_log();
  if (io::write_file(path, std::string_view()) != io::Status::Ok) {
    if (error != nullptr) *error = "cannot write " + path;
    return false;
  }
  log_path_ = path;
  log_text_.clear();
  return true;
}

void ViewWorld::close_log() {
  if (log_path_.empty()) return;
  log_text_ += write_json(schema::to_json(summary()), JsonWriteOptions{.pretty = false});
  log_text_ += '\n';
  if (io::write_file(log_path_, log_text_) != io::Status::Ok) {
    ENGINE_LOG_WARN(log_view_world, "the world log was not written", log::field("path", log_path_));
  }
  log_path_.clear();
  log_text_.clear();
}

ViewWorld::Counters ViewWorld::counters() const noexcept {
  Counters c;
  c.placements = placements_.stats();
  if (renderer_ != nullptr) c.tiles = renderer_->stats().tiles;
  const auto calls = [](const world::ConsumerStats& s) {
    return s.activate_ns + s.change_ns + s.deactivate_ns + s.commit_ns;
  };
  if (drawn_consumer_ < world_.consumer_count())
    c.drawn_ns = calls(world_.consumer_stats(drawn_consumer_));
  if (placements_consumer_ < world_.consumer_count()) {
    const world::ConsumerStats& s = world_.consumer_stats(placements_consumer_);
    c.placements_ns = calls(s);
    c.placement_events_ns = s.activate_ns + s.change_ns + s.deactivate_ns;
  }
  c.ring_ns = ring_ns_;
  c.end_update_ns = end_update_ns_;
  c.restand_ns = restand_ns_;
  return c;
}

void ViewWorld::add_parts(const Counters& then, scene::FrameWorld& out) const noexcept {
  if (renderer_ == nullptr) return;
  const world::PlacementTilesStats& p = placements_.stats();
  const world::PlacementTilesStats& p0 = then.placements;
  const renderer::TileStats& t = renderer_->stats().tiles;
  const renderer::TileStats& t0 = then.tiles;
  const auto ms = [](f64 ns) { return ns / 1.0e6; };
  out.tiles_built += static_cast<u32>(p.tiles_built - p0.tiles_built);
  out.tiles_ms += ms(static_cast<f64>(p.tiles_ns - p0.tiles_ns));
  out.admit_ms += ms(static_cast<f64>(p.admit_ns - p0.admit_ns));
  out.withheld = p.withheld;
  out.pending = p.pending;
  out.commit_ms += ms(static_cast<f64>(p.tail_ns - p0.tail_ns));
  out.handover_ms += ms(t.change_ns - t0.change_ns);
  out.compare_ms += ms(t.compare_ns - t0.compare_ns);
  out.layout_ms += ms(t.layout_ns - t0.layout_ns);
  out.write_ms += ms(t.write_ns - t0.write_ns);
  out.slots_written += static_cast<u32>(t.slots_written - t0.slots_written);
  out.compactions += static_cast<u32>(t.compactions - t0.compactions);
  out.tight += static_cast<u32>(t.tight - t0.tight);
  out.after_ms += ms(t.after_ns - t0.after_ns);
  out.fires_ms += ms(t.fires_ns - t0.fires_ns);
  out.far_ms += ms(t.far_ns - t0.far_ns);
  out.place_ms += ms(t.place_ns - t0.place_ns);
  out.relayout_ms += ms(t.relayout_ns - t0.relayout_ns);
  // Version 2 (W155): the update by who spent it, and the placements' calls by part.
  const Counters now = counters();
  out.ring_ms += ms(static_cast<f64>(now.ring_ns - then.ring_ns));
  out.drawn_ms += ms(static_cast<f64>(now.drawn_ns - then.drawn_ns));
  out.placements_ms += ms(static_cast<f64>((now.placements_ns - then.placements_ns) +
                                           (now.end_update_ns - then.end_update_ns)));
  out.restand_ms += ms(static_cast<f64>(now.restand_ns - then.restand_ns));
  out.events_ms += ms(static_cast<f64>(now.placement_events_ns - then.placement_events_ns));
  out.due_ms += ms(static_cast<f64>(p.due_ns - p0.due_ns));
  out.meshes_ms += ms(static_cast<f64>(p.meshes_ns - p0.meshes_ns));
  out.cells_ms += ms(static_cast<f64>(p.cells_ns - p0.cells_ns));
}

bool ViewWorld::update(const renderer::Camera& camera, u64 tick, Mode mode, u32 repeat, u32 frame,
                       bool recorded, std::string* error) {
  last_update_ms_ = 0.0;
  if (renderer_ == nullptr) return true;
  const i64 started = time::monotonic_ns();
  if (mode == Mode::Restart) {
    world_.clear(tick);
    compact_next_ = true;
  }
  observers_.clear();  // kept, so a frame's update allocates nothing for it
  observers_.add(camera.position, 1.0f);
  // **The placements' build budget** (W82; world.md, "The consumers"): a moving camera's update
  // builds at most the tunable's tiles, nearest first, and the rest of a burst waits for the next
  // updates; a restart or a complete fill builds every tile it holds.
  // The handover pass builds every tile in its event, since it measures each tile's pop there.
  const bool budgeted = mode == Mode::Budgeted || mode == Mode::Fill;
  placements_.begin_update(budgeted && !whole_builds_ ? world::max_builds_tunable() : 0u);
  {
    // The world log is the measurement's and not the frame loop's: what it allocates (a line a
    // frame, the ring's times for the summary) a flight leaves out of the frame-loop count.
    const renderer::FlightBookkeeping bookkeeping;
    log_.before(world_);
    placements_before_ = placements_.stats();
    tiles_before_ = renderer_->stats().tiles;
  }
  world_.update(observers_, tick, mode != Mode::Budgeted);
  ring_ns_ += world_.last().ring_ns;  // the frame record's `world.ring_ms` (W155)
  // The due tiles a burst left, on an update whose events did not touch the placements.
  const i64 end_started = time::monotonic_ns();
  if (!data_->streamed.empty()) (void)placements_.end_update();
  const i64 restand_started = time::monotonic_ns();
  end_update_ns_ += restand_started - end_started;
  // **A moving ground** (scatter.md, "A moving ground"): the sand the renderer draws stands at its
  // surface time, and the placements standing on it follow, a few tiles an update, nearest first
  // (`world::PlacementTiles::restand`). Nothing when the ground does not move.
  if (!data_->streamed.empty() && data_->terrain.enabled) {
    (void)placements_.restand(renderer_->scene().ground_time_s(), k_restand_tiles);
  }
  restand_ns_ += time::monotonic_ns() - restand_started;
  // A consumer that could not take a tile says so in its own log line and counts it; the frame
  // draws what the scene has, so nothing here fails the run. `error` is for the hook's contract.
  (void)error;
  // The update's own wall time, before the log's line is written (and the log's `before` above,
  // a copy of a few counters, inside it).
  last_update_ms_ = static_cast<f64>(time::monotonic_ns() - started) / 1.0e6;
  const renderer::FlightBookkeeping bookkeeping;
  world::TileFrame line = log_.after(world_, repeat, frame, recorded);
  if (log_path_.empty()) return true;
  // What the renderer holds after the update: the load's prefix and the placements' tail.
  line.instances = data_->instances.size();
  line.pairs = data_->pair_count;
  line.buildings = placements_.stats().buildings;
  line.ruin_instances = placements_.stats().instances;
  line.instances += placements_.stats().instances;
  line.pairs += placements_.stats().pairs;
  if (!data_->streamed.empty()) {
    // What this update's placements cost, the difference of the run's counters across it (W81).
    const world::PlacementTilesStats& now = placements_.stats();
    const world::PlacementTilesStats& then = placements_before_;
    const renderer::TileStats& t = renderer_->stats().tiles;
    const renderer::TileStats& t0 = tiles_before_;
    const auto ms = [](f64 ns) { return ns / 1.0e6; };
    world::TilePlacementsFrame p;
    // Every generator call that built a tile, re-stood ones included (`build` counts each once).
    i64 build_ns = 0;
    u64 built = 0;
    for (u32 k = 0; k < world::k_placement_kinds; ++k) {
      build_ns += now.build_ns[k] - then.build_ns[k];
      built += now.built[k] - then.built[k];
    }
    p.built = static_cast<u32>(built);
    p.build_ms = ms(static_cast<f64>(build_ns));
    p.admit_ms = ms(static_cast<f64>(now.admit_ns - then.admit_ns));
    p.tail_ms = ms(static_cast<f64>(now.tail_ns - then.tail_ns));
    p.handed = static_cast<u32>(now.handed - then.handed);
    p.tail_instances = now.instances;
    p.sink_ms = ms(static_cast<f64>(now.sink_ns - then.sink_ns));
    p.compare_ms = ms(t.compare_ns - t0.compare_ns);
    p.layout_ms = ms(t.layout_ns - t0.layout_ns);
    p.write_ms = ms(t.write_ns - t0.write_ns);
    p.after_ms = ms(t.after_ns - t0.after_ns);
    p.relayout_ms = ms(t.relayout_ns - t0.relayout_ns);
    p.slots_written = t.slots_written - t0.slots_written;
    p.compared = t.compared - t0.compared;
    p.kept = static_cast<u32>(t.kept - t0.kept);
    p.rewritten = static_cast<u32>(t.rewritten - t0.rewritten);
    p.placed = static_cast<u32>((t.reused - t0.reused) + (t.appended - t0.appended));
    p.freed = static_cast<u32>(t.freed - t0.freed);
    p.compactions = static_cast<u32>(t.compactions - t0.compactions);
    p.tight = static_cast<u32>(t.tight - t0.tight);
    p.relayouts = static_cast<u32>(t.relayouts - t0.relayouts);
    p.worker_ms = ms(static_cast<f64>(now.worker_ns - then.worker_ns));
    p.collected = static_cast<u32>(now.collected - then.collected);
    p.discarded = static_cast<u32>(now.discarded - then.discarded);
    p.released = static_cast<u32>(now.released - then.released);
    p.returned = static_cast<u32>(now.returned - then.returned);
    p.reformed = static_cast<u32>(now.reformed - then.reformed);
    p.reformed_instances = static_cast<u32>(now.reformed_instances - then.reformed_instances);
    p.reform_ms = ms(static_cast<f64>(now.reform_ns - then.reform_ns));
    p.told = t.told - t0.told;
    line.placements = std::move(p);
  }
  log_text_ += write_json(schema::to_json(line), JsonWriteOptions{.pretty = false});
  log_text_ += '\n';
  return true;
}

world::TileWorldSummary ViewWorld::summary() const {
  world::TileWorldSummary summary = log_.summary(world_);
  for (u32 r = 0; r < world_.params().ring_count; ++r)
    summary.ruins.push_back(world::ring_ruins_name(placements_config_.ruins[r]));
  // The consumer counts by the representation a generator drew, the generator's own numbering; the
  // summary's columns are the ruins' — laid in blocks (0), assembled in sections or walls (1, 2),
  // which is the scene's `RingRuins` — and a city's tiles, which draw one kind, count as assembled.
  const world::PlacementTilesStats& s = placements_.stats();
  const auto blocks = static_cast<u32>(world::RingRuins::Blocks);
  for (u32 k = 0; k < world::k_placement_kinds; ++k) {
    if (k == blocks) {
      summary.laid += s.built[k];
      summary.lay_ms += static_cast<f64>(s.build_ns[k]) / 1.0e6;
    } else {
      summary.assembled += s.built[k];
      summary.assemble_ms += static_cast<f64>(s.build_ns[k]) / 1.0e6;
    }
  }
  summary.dropped = s.dropped;
  summary.refused = s.refused;
  summary.insert_ms = static_cast<f64>(s.sink_ns) / 1.0e6;
  summary.insert_ms_max = static_cast<f64>(s.max_sink_ns) / 1.0e6;
  summary.handed = s.handed;
  summary.placement_room_bytes = placements_.room_bytes();
  summary.build_jobs = s.jobs;
  summary.worker_ms = static_cast<f64>(s.worker_ns) / 1.0e6;
  summary.collected = s.collected;
  summary.discarded = s.discarded;
  summary.collect_ms_max = static_cast<f64>(s.max_collect_ns) / 1.0e6;
  summary.released = s.released;
  summary.returned = s.returned;
  summary.mesh_yielded = s.mesh_yielded;
  summary.handoff_cells = s.handoff_cells;
  summary.handoff_cells_in = s.handoff_cells_in;
  summary.handoff_instances = s.handoff_instances;
  summary.handoff_pairs_out = s.handoff_pairs_out;
  summary.handoff_flips = s.handoff_flips;
  summary.handoff_ms = static_cast<f64>(s.handoff_ns) / 1.0e6;
  const renderer::GpuScene& scene = renderer_->scene();
  summary.prefix_pairs = scene.static_pair_count();
  summary.slot_pairs = scene.ring_slot_pairs();
  summary.pair_limit = scene.pair_limit();
  summary.tail_pairs = s.pairs;
  for (u32 r = 0; r < world_.params().ring_count && r < world::k_max_rings; ++r) {
    summary.ring_tiles.push_back(s.ring_tiles[r]);
    summary.ring_instances.push_back(s.ring_instances[r]);
    summary.ring_pairs.push_back(s.ring_pairs[r]);
    summary.ring_withheld.push_back(s.ring_withheld[r]);
  }
  const renderer::AuthoredStats& a = data_->authored;
  summary.authored_streamed = a.streamed;
  summary.authored_kept = a.kept_actors + a.kept_deformed + a.kept_reach + a.kept_paged;
  summary.authored_forms = a.forms;
  summary.authored_form_clusters = a.form_clusters;
  summary.authored_tile_floor = data_->tail_floor_pairs;
  return summary;
}

bool ViewWorld::fly_handovers(const renderer::CameraPath& camera_path, u32 frames,
                              const std::string& path, u32& handovers, std::string* error) {
  handovers = 0;
  std::string out;
  renderer::CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  u64 tick = 0;
  bool ok = true;
  // The world as the timed pass starts it, and a few frames there so the history is a moving one.
  ok = update(renderer::camera_path_frame(camera_path, 0, frames), tick++, Mode::Restart, 0, 0,
              false, error);
  for (u32 w = 0; w < 4 && ok; ++w) {
    renderer::FrameDesc frame;
    frame.camera = renderer::camera_path_frame(camera_path, 0, frames);
    ok = renderer_->render_offscreen(frame, error);
  }
  // A handover is measured one tile at a time: the frame as the update left it, against the same
  // frame with only that tile's instances put back as they were before the update. Everything else
  // the update did — tiles coming in at the outer ring, going at the back, other tiles changing —
  // is in both pictures, so what differs is the one tile's pop and nothing else.
  Vector<renderer::SceneInstance> before_tail;
  Vector<renderer::SceneInstance> after_tail;
  Vector<u8> before_rubble;
  Vector<u8> after_rubble;
  Vector<renderer::SceneInstance> swapped;
  Vector<world::PlacementTiles::TileRange> before_ranges;
  Vector<world::PlacementTiles::TileRange> after_ranges;
  // A tile the pair budget left out of the tail has no range; it would sit where the next one
  // starts, so that is where an empty range of it is.
  auto range_of = [](const Vector<world::PlacementTiles::TileRange>& ranges, u64 key, u32 total) {
    for (const world::PlacementTiles::TileRange& range : ranges) {
      if (range.key == key) return range;
      if (range.key > key) return world::PlacementTiles::TileRange{key, range.first, 0};
    }
    return world::PlacementTiles::TileRange{key, total, 0};
  };
  auto pairs_of = [&](const renderer::SceneInstance* first, u32 count) {
    u32 pairs = 0;
    for (u32 i = 0; i < count; ++i)
      pairs += data_->parts[first[i].mesh].cluster_count;
    return pairs;
  };
  // The renderer keeps each tile's instances in a block of their own, wherever the block is, so a
  // capture's instance slot is turned back into its place in the tail before a tile's pixels are
  // counted, while the scene still holds the tail that drew it. The load's own instances and an
  // empty pixel become `k_no_id`.
  Vector<u32> tail_of_slot;
  auto to_tail = [&](renderer::CapturedFrame& shot) {
    renderer_->scene().tail_indices(tail_of_slot);
    const u32 pixels = shot.width * shot.height;
    for (u32 p = 0; p < pixels; ++p) {
      u32& id = shot.ids[p * renderer::k_id_words];
      if (id == renderer::k_no_id) continue;
      id = id < tail_of_slot.size() && tail_of_slot[id] != ~0u ? tail_of_slot[id]
                                                               : renderer::k_no_id;
    }
  };
  // The blocks of a tail laid out as `ranges` say, with tile `key`'s run `count` long.
  Vector<renderer::DynamicBlock> blocks;
  auto blocks_of = [&](const Vector<world::PlacementTiles::TileRange>& ranges, u64 key, u32 count) {
    blocks.clear();
    u32 first = 0;
    bool placed = false;
    for (const world::PlacementTiles::TileRange& range : ranges) {
      if (!placed && range.key >= key) {
        if (count > 0) blocks.push_back(renderer::DynamicBlock{key, first, count});
        first += count;
        placed = true;
        if (range.key == key) continue;
      }
      blocks.push_back(renderer::DynamicBlock{range.key, first, range.count});
      first += range.count;
    }
    if (!placed && count > 0) blocks.push_back(renderer::DynamicBlock{key, first, count});
    return std::span<const renderer::DynamicBlock>(blocks.data(), blocks.size());
  };
  whole_builds_ = true;
  struct Restore {
    bool& flag;
    ~Restore() { flag = false; }
  } restore{whole_builds_};
  for (u32 f = 0; f < frames && ok; ++f) {
    renderer::FrameDesc frame;
    frame.camera = renderer::camera_path_frame(camera_path, f, frames);
    frame.frame_index = f;
    before_tail.assign(placements_.tail().begin(), placements_.tail().end());
    before_rubble.assign(placements_.tail_tags().begin(), placements_.tail_tags().end());
    placements_.tile_ranges(before_ranges);
    ok = update(frame.camera, tick++, Mode::Budgeted, 0, f, false, error);
    if (!ok) break;
    bool changed = false;
    for (const world::TileEvent& event : world_.last_events())
      changed = changed || is_handover(event);
    if (!changed) {
      ok = renderer_->render_offscreen(frame, error);
      continue;
    }
    // Each picture is drawn once before it is captured, so the capture's occlusion history is its
    // own tail's at this camera and its visible pairs are comparable with the other's.
    renderer::CapturedFrame after;
    ok = renderer_->render_offscreen(frame, error) &&
         renderer_->capture(frame, channels, after, error);
    const u32 visible_after = renderer_->stats().visible_pairs();
    after_tail.assign(placements_.tail().begin(), placements_.tail().end());
    after_rubble.assign(placements_.tail_tags().begin(), placements_.tail_tags().end());
    placements_.tile_ranges(after_ranges);
    if (ok) to_tail(after);
    // A distance for the log line, from the eye in f64 (ADR-0053).
    const WorldPos eye = frame.camera.position;
    for (const world::TileEvent& event : world_.last_events()) {
      if (!ok) break;
      if (!is_handover(event)) continue;
      const u64 key = world::tile_key(event.tile);
      const world::PlacementTiles::TileRange was = range_of(before_ranges, key, before_tail.size());
      const world::PlacementTiles::TileRange now = range_of(after_ranges, key, after_tail.size());
      // The update's tail with this tile's block as it was: the blocks before it are the same
      // length in both, so the tile starts at `now.first` either way.
      swapped.clear();
      for (u32 i = 0; i < now.first; ++i)
        swapped.push_back(after_tail[i]);
      for (u32 i = 0; i < was.count; ++i)
        swapped.push_back(before_tail[was.first + i]);
      for (u32 i = now.first + now.count; i < after_tail.size(); ++i)
        swapped.push_back(after_tail[i]);
      renderer::CapturedFrame before;
      ok = renderer_->set_dynamic_instances(
               std::span<const renderer::SceneInstance>(swapped.data(), swapped.size()),
               blocks_of(after_ranges, key, was.count), error) &&
           renderer_->render_offscreen(frame, error) &&
           renderer_->capture(frame, channels, before, error);
      if (!ok) break;
      to_tail(before);
      const u32 visible_before = renderer_->stats().visible_pairs();
      // What popped: coverage that came or went, and depths that moved by more than a thousandth
      // of the nearer (reversed-Z: larger is nearer) — binned by how far, the last three bins
      // being geometry that moved rather than relief on a surface that stayed; colours that
      // changed by more than 8 of 255; the pixels the tile's own instances drew; and which of the
      // changed pixels show the tile's rubble in either picture.
      constexpr f32 k_bin_edges[4] = {3.0e-3f, 1.0e-2f, 3.0e-2f, 1.0e-1f};
      u32 coverage = 0;
      u32 depth = 0;
      u32 moved = 0;
      u32 bins[5] = {0, 0, 0, 0, 0};
      u32 rubble = 0;
      u32 color = 0;
      u32 tile_before = 0;
      u32 tile_after = 0;
      const u32 pixels = after.width * after.height;
      for (u32 p = 0; p < pixels; ++p) {
        const f32 a = before.depth[p];
        const f32 b = after.depth[p];
        bool popped = false;
        if ((a == 0.0f) != (b == 0.0f)) {
          ++coverage;
          popped = true;
        } else if (a != 0.0f && std::fabs(a - b) > 1.0e-3f * std::max(a, b)) {
          ++depth;
          popped = true;
          const f32 diff = std::fabs(a - b);
          const f32 nearer = std::max(a, b);
          u32 bin = 0;
          while (bin < 4 && diff > k_bin_edges[bin] * nearer)
            ++bin;
          ++bins[bin];
          moved += bin >= 2 ? 1u : 0u;
        }
        const u8* ca = before.color.data() + u64{p} * 4u;
        const u8* cb = after.color.data() + u64{p} * 4u;
        bool shade = false;
        for (u32 k = 0; k < 3; ++k)
          shade = shade || (ca[k] > cb[k] ? ca[k] - cb[k] : cb[k] - ca[k]) > 8;
        color += shade ? 1u : 0u;
        const u32 ia = before.ids[u64{p} * renderer::k_id_words];
        const u32 ib = after.ids[u64{p} * renderer::k_id_words];
        // Places in the tail each picture drew (`to_tail`): in the swapped tail the tile's run
        // starts at `now.first` as it does in the update's.
        const bool in_before =
            ia != renderer::k_no_id && ia >= now.first && ia < now.first + was.count;
        const bool in_after =
            ib != renderer::k_no_id && ib >= now.first && ib < now.first + now.count;
        tile_before += in_before ? 1u : 0u;
        tile_after += in_after ? 1u : 0u;
        if (popped && ((in_before && before_rubble[was.first + (ia - now.first)] != 0) ||
                       (in_after && after_rubble[ib] != 0))) {
          ++rubble;
        }
      }
      world::TileHandover line;
      line.frame = f;
      line.x = event.tile.x;
      line.z = event.tile.z;
      line.from_ring = event.from;
      line.to_ring = event.to;
      line.from = drawn_as(event.from);
      line.to = drawn_as(event.to);
      const WorldPos c = world::tile_center(event.tile, world_.params().tile_size);
      line.distance = static_cast<f32>(
          std::sqrt((c.x - eye.x) * (c.x - eye.x) + (c.z - eye.z) * (c.z - eye.z)));
      line.tile_before = tile_before;
      line.tile_after = tile_after;
      line.coverage_changed = coverage;
      line.depth_changed = depth;
      line.depth_moved = moved;
      line.color_changed = color;
      line.rubble_changed = rubble;
      for (const u32 n : bins)
        line.depth_bins.push_back(n);
      line.visible_before = visible_before;
      line.visible_after = visible_after;
      line.instances_before = was.count;
      line.instances_after = now.count;
      line.pairs_before = pairs_of(before_tail.data() + was.first, was.count);
      line.pairs_after = pairs_of(after_tail.data() + now.first, now.count);
      out += write_json(schema::to_json(line), JsonWriteOptions{.pretty = false});
      out += '\n';
      ++handovers;
    }
    // The update's own tail again, tile by tile: every block but the swapped tile's is where it
    // was.
    blocks.clear();
    for (const world::PlacementTiles::TileRange& range : after_ranges)
      blocks.push_back(renderer::DynamicBlock{range.key, range.first, range.count});
    ok = ok && renderer_->set_dynamic_instances(
                   std::span<const renderer::SceneInstance>(after_tail.data(), after_tail.size()),
                   std::span<const renderer::DynamicBlock>(blocks.data(), blocks.size()), error);
  }
  if (ok && io::write_file(path, out) != io::Status::Ok) {
    if (error != nullptr) *error = "cannot write " + path;
    return false;
  }
  return ok;
}

bool ViewWorld::is_handover(const world::TileEvent& event) const noexcept {
  if (event.kind != world::TileEventKind::ChangeRing) return false;
  if (!placements_.occupied(event.tile)) return false;
  // Whatever the entries on the tile draw the two rings as: the ruins' blocks, sections and walls,
  // and a scene's own trees in the distance form each ring allows (renderer.md, "Authored
  // instances per tile").
  return placements_.redraws(event.tile, event.from, event.to);
}

const char* ViewWorld::drawn_as(u8 ring) const noexcept {
  return world::ring_ruins_name(ring < placements_config_.ring_count
                                    ? placements_config_.ruins[ring]
                                    : world::RingRuins::Walls);
}

JsonValue ViewWorld::summary_json() const { return schema::to_json(summary()); }

}  // namespace engine::view

#endif  // ENGINE_VIEW_WORLD
