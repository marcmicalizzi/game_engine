#include <core/log/log.h>
#include <core/platform/thread.h>
#include <core/profiling/startup_trace.h>
#include <core/time/time.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/flora_motion.h>
#include <systems/world/placement_tiles.h>

#include <algorithm>
#include <utility>

namespace engine::world {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_world_placements, "world.placements");

// The load's ring forms are made for as many rings as the world can have (G197).
static_assert(renderer::k_ring_forms_max == k_max_rings, "ring forms cover every ring");

// **No trading at the pair cap** (T131; world.md, "No trading at the pair cap"). The owner's walk
// on 2026-11-13 sat at the cap with a tile let go and another drawn in its place every few frames:
// each trade rebuilds the tiles' runs, and the scene's tables after them. A tile now displaces a
// drawn one only when it is a tile nearer (a walker's whole stride at 4.5 m/s is a 64 m tile in
// fourteen seconds), grows the drawn set only into room it leaves a sixty-fourth of the budget
// beyond itself (what the departures behind a walker free before the arrivals ahead are built),
// and a tile let go waits two seconds of commits before it grows the set again.
tunables::Float placements_admit_bias{
    "world.placements.admit_bias", 1.0, 0.0, 64.0,
    "Tiles a held tile must be nearer than a drawn one, in the same ring, to take its place at the "
    "pair budget"};
tunables::Int placements_admit_spare{
    "world.placements.admit_spare_pairs", 0, 0, 1 << 24,
    "Pairs of the budget a tile past every drawn tile must leave free to be admitted (0: a "
    "sixty-fourth of the budget)"};
tunables::Int placements_admit_hold_off{
    "world.placements.admit_hold_off", 120, 0, 1 << 20,
    "Commits a tile the pair budget let go waits before it may be admitted past the drawn tiles "
    "again"};

// **A hand-off placement is held by its band** (G205; world.md). The cell a tile's near-role
// placements are kept and handed on by, how far past the band's end a cell comes in, how much
// farther it goes, and how many updates of the eyes' motion it comes in ahead of them.
tunables::Float placements_handoff_cell{
    "world.placements.handoff_cell_m", 4.0, 0.0, 4096.0,
    "Metres: the cell a tile's near hand-off placements are handed on by, only while the band can "
    "reach it (0: with their tile, whole)"};
tunables::Float placements_handoff_margin{
    "world.placements.handoff_margin_m", 1.0, 0.0, 1024.0,
    "Metres past the hand-off band's end at which a cell of near placements is handed on"};
tunables::Float placements_handoff_hold{
    "world.placements.handoff_hold_m", 2.0, 0.0, 1024.0,
    "Metres past where it came in that a handed cell of near placements stays before it goes"};
tunables::Int placements_handoff_lead{
    "world.placements.handoff_lead_updates", 2, 0, 1024,
    "Updates of the eyes' motion a cell of near placements is handed on ahead of the band"};

// **A large placement is kept by its size** (W84; scatter.md, "A large placement is kept by its
// size"). Off until the owner has seen it: on, it puts instances in rings that held none.
tunables::Float placements_keep_px{
    "world.placements.keep_px", 0.0, 0.0, 256.0,
    "A placement past its kind's distance is still placed in a ring while it is this many pixels "
    "across at the ring's floor (W84; 0: the kind's distance alone; read when a scene's tiles are "
    "made)"};

// A tile that holds no placement at all, drawn or drawn as nothing in its ring (G202): what a build
// lets go. One whose ring draws every placement as nothing is kept, so a move inward rewrites it.
template <class Block>
bool holds_nothing(const Block& block) noexcept {
  return block.instances.empty() && block.forms.unseen.empty();
}

// **Both sides of `stage`'s swap have room for the tile's build** (T497; world.md, "A tile's
// meshes: residency by reference"): each list a build fills is swapped with a held twin at the next
// one, so a twin with no room would grow there, on the frame's thread. It is given the build's as
// the build is taken, in a commit that grew that. Only while it holds nothing: a held list that is
// drawn is named by the last commit's runs and never moves, and `finalize` asks again once it goes.
template <class Block>
void give_twins_room(Block& block) {
  const auto give = [](auto& held, const auto& built) {
    if (held.empty()) held.reserve(built.capacity());
  };
  give(block.held_instances, block.instances);
  give(block.held_tags, block.tags);
  give(block.held_tickets, block.tickets);
  give(block.held_handoff.cells, block.handoff.cells);
}

// Whether two instances of the consumer's own making draw the same (W449): every member `generate`
// and `reform` set. The rest are the scene file's and the callers', and at their defaults here.
bool same_drawn(const renderer::SceneInstance& a, const renderer::SceneInstance& b) noexcept {
  return a.mesh == b.mesh && a.origin == b.origin && a.transform == b.transform &&
         a.lift == b.lift && a.slope == b.slope && a.motion_key == b.motion_key &&
         a.handoff == b.handoff && a.grounded == b.grounded;
}

}  // namespace

void admission_tunables(PlacementTilesConfig& config) noexcept {
  config.admit_bias = static_cast<f32>(placements_admit_bias.get());
  config.admit_spare_pairs = static_cast<u32>(placements_admit_spare.get());
  config.admit_hold_off = static_cast<u32>(placements_admit_hold_off.get());
  // The band's end is the renderer's, the one it gives every instance with a role
  // (`gfx::pack_handoff_band`: centimetres, the end in the high half).
  config.handoff_to_m = static_cast<f32>(renderer::sward_handoff_band_tunable() >> 16) * 0.01f;
  config.handoff_cell_m = static_cast<f32>(placements_handoff_cell.get());
  config.handoff_margin_m = static_cast<f32>(placements_handoff_margin.get());
  config.handoff_hold_m = static_cast<f32>(placements_handoff_hold.get());
  config.handoff_lead_updates = static_cast<u32>(placements_handoff_lead.get());
  config.keep_px = static_cast<f32>(placements_keep_px.get());
}

// **The job** (T131; world.md, "Builds off the frame's thread"): up to a budget of due tiles, each
// with the ring and the serial it was due with, built one after another by `generate` on the job
// system's efficiency pool. The committing thread writes the slots before it schedules the job and
// reads them only once `counter` is done; the job writes only the slots.
struct PlacementTiles::Job {
  struct Slot {
    u64 key = 0;
    u8 ring = 0;
    u64 serial = 0;
    Vector<renderer::SceneInstance> instances;
    Vector<u8> tags;
    Forms forms;
    Generated built;
  };
  PlacementTiles* owner = nullptr;
  jobs::Counter counter;
  bool in_flight = false;
  u32 count = 0;
  Vector<Slot> slots;  // `count` of them used; their room is kept from job to job
  const renderer::TerrainSampler* stand = nullptr;
  f64 stood = 0.0;                       // the surface time `stand` stands at
  Vector<scene_gen::Footprint> earlier;  // the job's own
};

void PlacementTiles::Generated::reset() noexcept {
  ok = true;
  buildings = resident_buildings = 0;
  stood = 0.0;
  meshes.clear();
  copied = 0;
  for (u32 k = 0; k < k_placement_kinds; ++k) {
    built[k] = 0;
    build_ns[k] = 0;
  }
  seated = lowered = 0;
  seat_ns = ns = 0;
}

const char* ring_ruins_name(RingRuins ruins) noexcept {
  switch (ruins) {
    case RingRuins::Blocks: return "blocks";
    case RingRuins::Sections: return "sections";
    case RingRuins::Walls: return "walls";
  }
  return "?";
}

// One streamed entry: its generator, the state it opened (its kits, its plan, and the scratch a
// tile at a time reuses — so each entry is its own allocation and never moves), and which scene
// mesh each of the generator's resident meshes is.
struct PlacementTiles::Entry {
  const scene_gen::PlacementGeneratorDesc* generator = nullptr;
  void* state = nullptr;
  const renderer::StreamedPlacements* source = nullptr;
  scene_gen::Placements placed;  // one entry's tile output, kept across arrivals and rebuilds
  // The least scale kept of each resident mesh past the generator's own distance (W84), ring by
  // ring: `kept_scale[ring * meshes + mesh]`. Written by `create` and only read after it, so the
  // job reads it too. Empty with `keep_px` 0.
  Vector<f32> kept_scale;
  ~Entry() {
    if (generator != nullptr) generator->close(state);
  }
};

// **A stand** (W453; world.md, "Builds off the frame's thread"): the surface at one time, and the
// description it is made from. A `TerrainSampler` keeps the address of its description (terrain.h),
// so the two are one object, the description declared first: the sampler is made over the member
// and goes before it. Never copied nor moved, since the sampler holds the address of its own
// owner's member; it changes hands by its pointer.
struct PlacementTiles::Stand {
  explicit Stand(renderer::TerrainDesc at) : desc(std::move(at)), sampler(desc) {}
  Stand(const Stand&) = delete;
  Stand& operator=(const Stand&) = delete;
  Stand(Stand&&) = delete;
  Stand& operator=(Stand&&) = delete;
  const renderer::TerrainDesc desc;
  const renderer::TerrainSampler sampler;
};

PlacementTiles::PlacementTiles() = default;
PlacementTiles::~PlacementTiles() {
  // A job still building reads the entries this lets go.
  if (job_ != nullptr && job_->in_flight) build_jobs_->wait(job_->counter);
}

const renderer::TerrainSampler* PlacementTiles::stand_sampler() const noexcept {
  return stand_ != nullptr ? &stand_->sampler : nullptr;
}

scene_gen::Context PlacementTiles::context_for(const Entry& entry, u8 ring,
                                               bool scene_ground) const noexcept {
  return context_in(entry, ring, scene_ground ? nullptr : stand_sampler(),
                    std::span<const scene_gen::Footprint>(earlier_.data(), earlier_.size()));
}

scene_gen::Context PlacementTiles::context_in(
    const Entry& entry, u8 ring, const renderer::TerrainSampler* stand,
    std::span<const scene_gen::Footprint> earlier) const noexcept {
  scene_gen::Context context;
  context.world_seed = scene_->terrain.enabled ? scene_->terrain.seed : 0;
  context.tile_size = config_.tile_size;
  context.dir = entry.source->dir;
  context.where = entry.source->where;
  context.ddc = entry.source->ddc;  // the whole read's root (T119; scene_gen.md)
  context.keep = entry.source->keep;  // and whether that load keeps derived data (W459)
  if (ground_ != nullptr) context.ground = ground_->provider().view();
  if (!scene_->terrain.exclusion.empty()) context.exclusion = &scene_->terrain.exclusion;
  context.site = &scene_->terrain.site;
  if (scene_->terrain.formation.has_value()) context.formation = &*scene_->terrain.formation;
  context.uncut_ground = uncut_hook_;
  if (stand != nullptr) context.stand = stand->provider().view();
  context.earlier = earlier;
  context.world = &world_rings_;
  context.ring = ring;
  if (!entry.kept_scale.empty() && ring < world_rings_.rings.size()) {
    const u32 meshes = entry.source->meshes.size();
    context.kept_scale = std::span<const f32>(entry.kept_scale.data() + ring * meshes, meshes);
  }
  return context;
}

void PlacementTiles::seat(renderer::SceneInstance& instance, Generated& counts) const {
  const u32 m = instance.mesh;
  if (m >= scene_->sources.size() || !(scene_->sources[m].seat.radius_m > 0.0f)) return;
  if (m < scene_->mesh_info.size() && scene_->mesh_info[m].fit.active()) return;
  const i64 start = time::monotonic_ns();
  const scene_gen::Exclusion* holes =
      scene_->terrain.exclusion.empty() ? nullptr : &scene_->terrain.exclusion;
  const scene_gen::SeatResult r = scene_gen::seat_on_ground(
      ground_->provider().view(), holes, scene_gen::mesh_seat(scene_->sources[m].seat),
      instance.transform.scale, instance.origin);
  if (r.seated) {
    instance.slope = r.slope;
    ++counts.seated;
    if (r.lowered_m > 0.0) ++counts.lowered;
  }
  counts.seat_ns += time::monotonic_ns() - start;
}

bool PlacementTiles::create(const renderer::SceneData& scene, const PlacementTilesConfig& config,
                            std::string* error) {
  settle();  // a job of the last scene's still reads its entries
  scene_ = &scene;
  config_ = config;
  entries_.clear();
  tiles_.clear();
  changes_.restart();  // every tile went (S138)
  spare_tiles_.clear();
  free_blocks_.clear();
  tail_.clear();
  tail_tags_.clear();
  tail_stale_ = false;
  runs_.clear();
  tail_pairs_ = 0;
  stats_ = PlacementTilesStats{};
  // The world block the generators read a ring's representation from: the config's words, with the
  // scene's radii (or the ring's defaults).
  world_rings_ = scene::WorldRings{};
  world_rings_.tile_size = config.tile_size;
  const RingParams defaults;
  for (u32 r = 0; r < config.ring_count && r < k_max_rings; ++r) {
    scene::WorldRing ring;
    ring.radius = scene.world.ring_count > r ? scene.world.radius[r] : defaults.radius[r];
    ring.ruins = static_cast<scene::RingRuins>(config.ruins[r]);
    world_rings_.rings.push_back(ring);
  }
  ground_.reset();
  stand_.reset();
  job_stand_.reset();
  if (job_ != nullptr) job_->count = 0;
  stand_time_ = scene.terrain.enabled ? scene.terrain.time_s : 0.0;
  earlier_.clear();
  if (scene.terrain.enabled) ground_ = std::make_unique<renderer::TerrainSampler>(scene.terrain);
  uncut_ = std::make_unique<renderer::UncutGround>(scene.terrain);
  uncut_hook_ = uncut_->hook();
  // No room for a tile's meshes until a host says where they go (`set_meshes`).
  meshes_.create(scene.mesh_options, TileMeshConfig{}, TileMeshSink{}, nullptr);
  mesh_refusals_logged_ = 0;
  // Each mesh's reach on the ground, measured as the reader measures it for a whole read.
  radius_of_.clear();
  for (const geometry::ClusterMeshPart& part : scene.parts)
    radius_of_.push_back(
        renderer::ground_radius(scene.lod, part.first_cluster, part.cluster_count));
  const scene_gen::GeneratorRegistry& registry = scene_gen::GeneratorRegistry::global();
  FlatMap<u64, u32> tile_counts;
  for (const renderer::StreamedPlacements& source : scene.streamed) {
    auto entry = std::make_unique<Entry>();
    entry->source = &source;
    entry->generator = registry.find_placement(source.generator);
    if (entry->generator == nullptr) {
      if (error != nullptr)
        *error = source.where + " " + registry.unknown_placement(source.generator);
      return false;
    }
    if (entry->generator->tile == nullptr) {
      if (error != nullptr) {
        *error = source.where + ": the placement generator \"" + source.generator +
                 "\" has no tiles, so a streamed world cannot hold it";
      }
      entry->generator = nullptr;
      return false;
    }
    const scene_gen::Context context = context_for(*entry, scene_gen::k_no_ring);
    std::string why;
    void* state = nullptr;
    if (!entry->generator->open(source.params, context, &state, &why)) {
      if (error != nullptr) *error = why;
      entry->generator = nullptr;
      return false;
    }
    entry->state = state;
    u32 largest = 0;
    for (const renderer::StreamedPlacements::TileInstances& bound : source.tile_instances) {
      tile_counts[tile_key(TileCoord{bound.x, bound.z})] += bound.count;
      largest = std::max(largest, bound.count);
    }
    entry->placed.instances.reserve(largest);
    // W84: what each ring keeps of each resident mesh by its size, from the forms the load made.
    // An entry whose meshes are its rings' forms already has no table of them and is told nothing.
    if (config.keep_px > 0.0f && !source.own_forms && !source.meshes.empty()) {
      entry->kept_scale.reserve(world_rings_.rings.size() * source.meshes.size());
      for (u32 r = 0; r < world_rings_.rings.size(); ++r) {
        for (const u32 mesh : source.meshes) {
          entry->kept_scale.push_back(
              renderer::least_kept_scale(scene.ring_forms, mesh, r, config.keep_px));
        }
      }
    }
    ENGINE_LOG_INFO(log_world_placements, "placements streamed", log::field("entry", source.where),
                    log::field("generator", source.generator),
                    log::field("meshes", source.meshes.size()));
    entries_.push_back(std::move(entry));
  }
  u32 total = 0;
  u32 largest = 0;
  spare_tiles_.reserve(tile_counts.size());
  for (u32 i = 0; i < tile_counts.size(); ++i) {
    TileBlock& spare = spare_tiles_[tile_counts.key_at(i)];
    const u32 count = tile_counts.value_at(i);
    spare.instances.reserve(count);
    spare.tags.reserve(count);
    spare.forms.sources.reserve(count);  // what each was picked from (G202): 4 bytes an instance
    total += count;
    largest = std::max(largest, count);
  }
  tiles_.reserve(spare_tiles_.size());
  ranks_.reserve(spare_tiles_.size());
  runs_.reserve(spare_tiles_.size());
  changes_.reserve(0);  // S138: its least room; `set_ring` makes it the tiles the ring may hold
  // The tail, for a consumer that writes it every commit (an instance sink, or none). A run sink
  // gives it back (`set_run_sink`).
  tail_.reserve(total);
  tail_tags_.reserve(total);
  earlier_.reserve(largest);
  if (scene.tile_meshes) {
    // W449: the part of a build a tile draws while its meshes are not in is some of that build's
    // placements, so the most the finite entries put on one tile hold theirs. An entry that
    // declares no count still grows these, as it does the split's lists (F43).
    resident_instances_.reserve(largest);
    resident_tags_.reserve(largest);
  }
  if (cells_on()) reserve_split(largest);  // F43
  return true;
}

void PlacementTiles::set_ring(const TileRing* ring) {
  ring_ = ring;
  if (ring == nullptr) return;
  // F43: every tile held is one the ring tracks (set_ring's note).
  const u32 held = ring->reserved_tiles();
  ranks_.reserve(held);
  emptied_.reserve(held);
  waiting_.reserve(held);
  changes_.reserve(held);
}

TileConsumer PlacementTiles::consumer() noexcept {
  TileConsumer out;
  out.name = "placements";
  out.context = this;
  out.rings = 0x7Fu;
  out.activate = &PlacementTiles::activate;
  out.change_ring = &PlacementTiles::change_ring;
  out.deactivate = &PlacementTiles::deactivate;
  out.commit = &PlacementTiles::commit;
  return out;
}

bool PlacementTiles::occupied(TileCoord tile) const noexcept {
  const scene_gen::TileCoord at{tile.x, tile.z};
  for (const std::unique_ptr<Entry>& entry : entries_) {
    if (entry->generator->occupies == nullptr || entry->generator->occupies(entry->state, at))
      return true;
  }
  return false;
}

bool PlacementTiles::rebuilds(TileCoord tile, u8 from, u8 to) const noexcept {
  const scene_gen::TileCoord at{tile.x, tile.z};
  for (const std::unique_ptr<Entry>& entry : entries_) {
    const scene_gen::PlacementGeneratorDesc& g = *entry->generator;
    if (g.occupies != nullptr && !g.occupies(entry->state, at)) continue;
    if (g.representation == nullptr ||
        g.representation(entry->state, context_for(*entry, from)) !=
            g.representation(entry->state, context_for(*entry, to))) {
      return true;
    }
  }
  return false;
}

bool PlacementTiles::redraws(TileCoord tile, u8 from, u8 to) const noexcept {
  if (rebuilds(tile, from, to)) return true;
  const scene_gen::TileCoord at{tile.x, tile.z};
  for (const std::unique_ptr<Entry>& entry : entries_) {
    const scene_gen::PlacementGeneratorDesc& g = *entry->generator;
    if (g.occupies != nullptr && !g.occupies(entry->state, at)) continue;
    // **Or draws one of its meshes as another form** (G197; ring_forms.h): the load's table says
    // so, for every scale, from the entry's resident meshes alone.
    const Vector<u32>& meshes = entry->source->meshes;
    if (!entry->source->own_forms &&
        !renderer::same_ring_forms(scene_->ring_forms,
                                   std::span<const u32>(meshes.data(), meshes.size()), from, to)) {
      return true;
    }
  }
  return false;
}

const PlacementTiles::Handoff& PlacementTiles::no_cells() noexcept {
  static const Handoff none;
  return none;
}

std::span<const renderer::SceneInstance> PlacementTiles::tile_instances(
    TileCoord tile) const noexcept {
  const TileBlock* block = tiles_.find_value(tile_key(tile));
  if (block == nullptr) return {};
  return block->drawn();
}

void PlacementTiles::set_meshes(const TileMeshConfig& config, TileMeshSink sink,
                                jobs::JobSystem* jobs) {
  if (scene_ == nullptr) return;
  meshes_.create(scene_->mesh_options, config, sink, jobs);
}

void PlacementTiles::set_build_jobs(jobs::JobSystem* jobs) noexcept {
  settle();
  build_jobs_ = jobs;
}

void PlacementTiles::settle() { collect(true); }

bool PlacementTiles::settle_within(u32 at_most_ms) {
  if (job_ == nullptr || !job_->in_flight) return true;
  const i64 until = time::monotonic_ns() + static_cast<i64>(at_most_ms) * 1'000'000;
  // A sleep and not a spin: the worker runs below normal priority, and this thread off its core is
  // what lets it on. `JobSystem::wait` has no bound.
  while (!job_->counter.done()) {
    if (time::monotonic_ns() >= until) return false;
    platform::sleep_ms(1);
  }
  collect(false);
  return true;
}

void PlacementTiles::release_tickets(Vector<u32>& tickets) noexcept {
  for (const u32 slot : tickets)
    meshes_.release(slot);
  tickets.clear();
}

// Before a build: what the tile draws now becomes what it draws while the build waits for its
// meshes. A tile already waiting keeps what it holds and lets the build it never drew go. A part of
// a build (W449) is held like anything else, and is stale: the part of the new one replaces it.
void PlacementTiles::stage(TileBlock& block) {
  block.partial_stale = block.partial;
  if (block.waiting) {
    release_tickets(block.tickets);
    return;
  }
  block.held_instances.swap(block.instances);
  block.held_tags.swap(block.tags);
  block.held_tickets.swap(block.tickets);
  block.held_buildings = block.buildings;
  // Its near placements' cells go with what it draws (G205); the build's are made when it is drawn.
  std::swap(block.held_handoff, block.handoff);
  block.handoff.clear();
}

// The pairs of the tile's own run: what it draws — its last build once that is drawn, the part of
// one a refused tile holds until then (W449) — but the near placements its cells hold (G205), which
// are counted cell by cell and only while a cell is handed on.
u32 PlacementTiles::count_pairs(const TileBlock& block) const noexcept {
  u64 pairs = 0;
  // Whether or not it is fresh or withheld now (T215: `own_run`).
  const std::span<const renderer::SceneInstance> own =
      own_run(block.drawn(), block.drawn_handoff().count, false, false);
  for (const renderer::SceneInstance& instance : own) {
    if (instance.mesh < scene_->parts.size()) {
      pairs += scene_->parts[instance.mesh].cluster_count;
    } else {
      pairs += meshes_.clusters(meshes_.slot_of(instance.mesh));
    }
  }
  return pairs > renderer::k_max_pairs ? renderer::k_max_pairs + 1u : static_cast<u32>(pairs);
}

// Whether the tile's last build can be drawn exactly now (W170; `TileMeshSink::textures_ready`): a
// tile that names no mesh of its own is not asked about, and a whole commit asks nothing.
bool PlacementTiles::textures_ready(const TileBlock& block) const {
  if (build_budget_ == 0 || block.tickets.empty()) return true;
  return meshes_.textures_ready(
      std::span<const renderer::SceneInstance>(block.instances.data(), block.instances.size()));
}

// The tile's last build is what it draws from here: every mesh it names is resident (or it names
// none). What it drew before goes, with its meshes' references; a new version, never one a tile
// held before (W81), tells the renderer the tile changed without it reading an instance.
void PlacementTiles::finalize(TileBlock& block) {
  release_tickets(block.held_tickets);
  block.held_instances.clear();
  block.held_tags.clear();
  block.held_buildings = 0;
  block.waiting = false;
  block.starved = false;
  block.partial = block.partial_stale = false;
  // Its near placements set apart by cell (G205), so the tile's own run and its pairs are the rest.
  block.held_handoff.clear();
  split_near(block.instances, block.tags, &block.forms, block.handoff);
  if (meshes_.enabled()) give_twins_room(block);  // T497: `stage` swaps in no other scene
  block.pairs = count_pairs(block);
  drawn_anew(block);
}

void PlacementTiles::drawn_anew(TileBlock& block) noexcept {
  block.version = changes_.next_version(block.key);
  // It is a new block, not the one a form change was counted against (G202).
  block.reformed_from = 0;
  block.changed.clear();
  block.reform_handed = false;
}

// **What a tile can draw without its own meshes** (W449; world.md, "A tile the room refuses draws
// what it can"): the placements of its last build whose meshes the load made, which are resident
// for the run whatever the room does. The test is `count_pairs`': a mesh under the scene's parts is
// the load's and any other is the table's, drawn only once it is admitted. In the build's own
// order, its near placements by cell as the whole build's are, so the part of a build drawn before
// (`yield_farthest`, split already) and of one made again (not split yet) are the same instances in
// the same places, and a tile that gives its meshes up and is refused again hands nothing new.
bool PlacementTiles::resident_of(const TileBlock& block) {
  resident_instances_.clear();
  resident_tags_.clear();
  for (u32 i = 0; i < block.instances.size(); ++i) {
    if (block.instances[i].mesh >= scene_->parts.size()) continue;
    resident_instances_.push_back(block.instances[i]);
    resident_tags_.push_back(block.tags[i]);
  }
  split_near(resident_instances_, resident_tags_, nullptr, resident_handoff_);
  const std::span<const renderer::SceneInstance> drawn = block.drawn();
  if (drawn.size() != resident_instances_.size()) return true;
  for (u32 i = 0; i < resident_instances_.size(); ++i)
    if (!same_drawn(drawn[i], resident_instances_[i])) return true;
  return false;
}

// The tile waits, and draws that part of its build from here, in place of what it held. Where the
// part is what it drew already — the build was made again and is the same — nothing is handed on
// anew: the version stands, and so do the cells and the keys they are handed under (G205).
void PlacementTiles::draw_resident(TileBlock& block) {
  block.partial = true;
  block.partial_stale = false;
  if (!resident_of(block)) return;
  release_tickets(block.held_tickets);  // none of the part's meshes is the table's
  block.held_instances.assign(resident_instances_.begin(), resident_instances_.end());
  block.held_tags.assign(resident_tags_.begin(), resident_tags_.end());
  std::swap(block.held_handoff, resident_handoff_);
  block.held_buildings = block.held_instances.empty() ? 0u : block.resident_buildings;
  block.pairs = count_pairs(block);
  drawn_anew(block);
}

u64 PlacementTiles::room_bytes() const noexcept {
  const auto room = [](const TileBlock& block) {
    // With what the tile's placements were picked from (G202): a source mesh a drawn instance,
    // and the whole of each its ring draws as nothing.
    const Forms& f = block.forms;
    return u64{block.instances.capacity() + block.held_instances.capacity() + f.unseen.capacity()} *
               sizeof(renderer::SceneInstance) +
           u64{block.tags.capacity() + block.held_tags.capacity() + f.unseen_tags.capacity()} *
               sizeof(u8) +
           u64{f.sources.capacity() + f.unseen_at.capacity()} * sizeof(u32) +
           u64{block.handoff.cells.capacity() + block.held_handoff.cells.capacity()} *
               sizeof(NearCell);
  };
  u64 bytes = 0;
  for (u32 i = 0; i < spare_tiles_.size(); ++i)
    bytes += room(spare_tiles_.value_at(i));
  for (u32 i = 0; i < tiles_.size(); ++i)
    bytes += room(tiles_.value_at(i));
  for (const TileBlock& block : free_blocks_)
    bytes += room(block);
  return bytes;
}

bool PlacementTiles::withheld(TileCoord tile) const noexcept {
  const TileBlock* block = tiles_.find_value(tile_key(tile));
  return block != nullptr && block->withheld;
}

void PlacementTiles::tile_ranges(Vector<TileRange>& out) const {
  out.clear();
  u32 first = 0;
  for (u32 i = 0; i < tiles_.size(); ++i) {
    const TileBlock& block = tiles_.value_at(i);
    if (block.withheld) continue;
    // What it draws: its last build, or what it held while that build waits for its meshes.
    const std::span<const renderer::SceneInstance> drawn = block.drawn();
    if (drawn.empty()) continue;  // a new tile whose first build still waits draws nothing
    // Its own run and its hand-off cells that are handed on (G205): one range over both. With a
    // cell handed they are not one array, so the range names no instances and no version. The
    // cells only as a reader may hand them (`TileBlock::cells`, T215-M1).
    const Handoff& set = block.cells();
    const u32 own = static_cast<u32>(block.own().size());
    const u32 count = own + set.in_instances;
    if (count == 0) continue;
    if (set.in_instances != 0) {
      out.push_back(TileRange{tiles_.key_at(i), first, count, block.ring, nullptr, 0});
      first += count;
      continue;
    }
    TileRange range{tiles_.key_at(i), first, count, block.ring, drawn.data(), block.version};
    if (block.reformed_from != 0) {  // its forms changed in place since the last hand-over (G202)
      range.from_version = block.reformed_from;
      range.changed = block.changed.data();
      range.changed_count =
          static_cast<u32>(std::lower_bound(block.changed.begin(), block.changed.end(), own) -
                           block.changed.begin());
    }
    out.push_back(range);
    first += count;
  }
}

void PlacementTiles::tile_own(Vector<TileOwn>& out) const {
  out.clear();
  for (u32 i = 0; i < tiles_.size(); ++i) {
    const TileBlock& block = tiles_.value_at(i);
    // A tile that draws nothing of its own is not listed, as no other reader lists one. T214 (the
    // owner's walk, 2026-11-22): a tile the mesh room yielded (`yield_farthest`) drew nothing and
    // kept its last build's hand-off count, and `0 - count` listed it with four billion instances,
    // which the world's sound walked; the run comes from `own_run` now, which never wraps (T215).
    const std::span<const renderer::SceneInstance> own = block.own();
    if (own.empty()) continue;
    out.push_back(
        TileOwn{tiles_.key_at(i), own.data(), static_cast<u32>(own.size()), block.version});
  }
}

PlacementTiles::TileOwn PlacementTiles::tile_own_of(u64 key) const noexcept {
  TileOwn out;
  out.key = key;
  const TileBlock* block = tiles_.find_value(key);
  if (block == nullptr) return out;
  const std::span<const renderer::SceneInstance> own = block->own();
  if (own.empty()) return out;
  out.instances = own.data();
  out.count = static_cast<u32>(own.size());
  out.version = block->version;
  return out;
}

// The drawn tiles' instances and tags in tile order: what a commit hands an instance sink, and
// what `tail()` answers after a commit that handed a run sink the tiles instead (W81).
void PlacementTiles::write_tail() const {
  tail_.clear();
  tail_tags_.clear();
  for (u32 i = 0; i < tiles_.size(); ++i) {
    const TileBlock& block = tiles_.value_at(i);
    if (block.withheld) continue;
    // The tile's own run, then its hand-off cells that are handed on (G205), as the runs go.
    const std::span<const renderer::SceneInstance> drawn = block.drawn();
    const Vector<u8>& tags = block.waiting ? block.held_tags : block.tags;
    // Its cells follow its own run; a tile drawing fewer than its cells hold hands none (T215).
    const Handoff& set = block.cells();
    const u32 own = static_cast<u32>(block.own().size());
    for (u32 k = 0; k < own; ++k) {
      tail_.push_back(drawn[k]);
      tail_tags_.push_back(tags[k]);
    }
    for (const NearCell& cell : set.cells) {
      if (!cell.in) continue;
      for (u32 k = own + cell.first; k < own + cell.first + cell.count; ++k) {
        tail_.push_back(drawn[k]);
        tail_tags_.push_back(tags[k]);
      }
    }
  }
  tail_stale_ = false;
}

std::span<const renderer::SceneInstance> PlacementTiles::tail() const {
  if (tail_stale_) write_tail();
  return {tail_.data(), tail_.size()};
}

std::span<const u8> PlacementTiles::tail_tags() const {
  if (tail_stale_) write_tail();
  return {tail_tags_.data(), tail_tags_.size()};
}

// The tile's placements in `ring`'s representation: every entry's, in the scene's order, each
// exactly what the whole read put on the tile, into `instances` and `tags`. False when a generator
// refused the tile (a kit whose footprints do not fit it); what did build is kept. **It reads only
// what `create` made and the entries' own state** (T131): no stat, no mesh table, no member scratch
// — `earlier` is the caller's — so it is the same function on the committing thread and on a job,
// and a tile is the same bytes whichever built it. The meshes the tile's entries hand are listed in
// `out.meshes`, and an instance of one names `k_handed | k` until `install` gives it its slot.
bool PlacementTiles::generate(TileCoord tile, u8 ring, u32 entries, bool for_query,
                              const renderer::TerrainSampler* stand,
                              Vector<scene_gen::Footprint>& earlier,
                              Vector<renderer::SceneInstance>& instances, Vector<u8>& tags,
                              Forms& forms, Generated& out) const {
  const i64 build_started = time::monotonic_ns();
  out.reset();
  instances.clear();
  tags.clear();
  forms.clear();
  const scene_gen::TileCoord at{tile.x, tile.z};
  bool ok = true;
  // Each entry is handed the footprints of the entries before it on this tile (ADR-0046 decision
  // 4, as built): the tile is a function of the entries, the seed, the tile, the ground and those.
  earlier.clear();
  // **The shapes the entries before this one occupy on the tile** (R144; scene_gen.md, "The shapes
  // a tile occupies"): the scene's exclusion with them added, made the first time an entry of this
  // tile hands any — a tile no shape reaches is handed the scene's own object, as it always was.
  // The copy is the scene's holes, water and channels; an exclusion that reads one beneath it
  // would spare it, which is asked of `scene_gen` on that page.
  scene_gen::Exclusion shaped;
  bool has_shaped = false;
  const u32 run = entries < entries_.size() ? entries : entries_.size();
  for (u32 e = 0; e < run; ++e) {
    Entry& entry = *entries_[e];
    if (entry.generator->occupies != nullptr && !entry.generator->occupies(entry.state, at))
      continue;
    scene_gen::Placements& placed = entry.placed;
    placed.clear();
    std::string why;
    const i64 start = time::monotonic_ns();
    scene_gen::Context context =
        context_in(entry, ring, for_query ? nullptr : stand,
                   std::span<const scene_gen::Footprint>(earlier.data(), earlier.size()));
    if (has_shaped) context.exclusion = &shaped;
    if (!entry.generator->tile(entry.state, at, context, placed, &why)) {
      ok = false;
      ENGINE_LOG_WARN(log_world_placements, "a tile's placements were not made",
                      log::field("entry", entry.source->where), log::field("x", tile.x),
                      log::field("z", tile.z), log::field("error", why));
      continue;
    }
    // Its shapes, for the entries after it: into the tile's exclusion and, after its placements'
    // discs, into `earlier`. A polygon's points are the entry's own `placed`, which stands until
    // the entry's next tile.
    if (!placed.shapes.empty() && e + 1 < entries_.size()) {
      if (!has_shaped) shaped = scene_->terrain.exclusion;
      has_shaped = true;
      if (!shaped.add_footprints(placed.shapes.span(), &why)) {
        ok = false;
        ENGINE_LOG_WARN(log_world_placements, "a tile's shape was refused",
                        log::field("entry", entry.source->where), log::field("x", tile.x),
                        log::field("z", tile.z), log::field("error", why));
      }
    }
    if (placed.things == 0 && placed.instances.empty() && placed.shapes.empty())
      continue;  // nothing on this tile
    const Vector<u32>& meshes = entry.source->meshes;
    // **The leaves its meshes hang** (S91; scene_collision.md, "What is drawn swings with what
    // collides"): each a mesh the tile hands and a placement at its declared angle, after the
    // entry's own, so theirs keep their places. A query's tile hangs none: a leaf is no placement
    // of its kind, and so it leaves no footprint for the entries after it either (`own`, below), as
    // the whole read, which hangs its leaves after every entry, gives them none.
    const u32 own = placed.instances.size();
    if (!for_query && !renderer::hang_placement_leaves(placed, meshes.size(), nullptr, why)) {
      ok = false;
      ENGINE_LOG_WARN(log_world_placements, "a tile's leaves were not hung",
                      log::field("entry", entry.source->where), log::field("error", why));
    }
    // **The meshes the tile handed** (scene_gen.md, "A tile's meshes"): listed here, in the order
    // handed, and named in the table of them (`TileMeshes`) by `install`, on the committing thread
    // — which builds one the first time a tile names it and holds it while any tile does. A query's
    // tile names none: it is a function of the scene alone, and a tile's mesh is resident only
    // while a held tile draws it.
    const u32 handed_base = out.meshes.size();
    if (!for_query) {
      for (u32 k = 0; k < placed.meshes.size(); ++k)
        out.meshes.push_back(MeshRef{e, k});
    }
    for (u32 n = 0; n < placed.instances.size(); ++n) {
      const scene_gen::Placement& p = placed.instances[n];
      // One list: the entry's resident meshes, then this tile's own.
      u32 scene_mesh = ~0u;
      f32 reach = 0.0f;
      if (p.mesh < meshes.size()) {
        scene_mesh = meshes[p.mesh];
        reach = scene_mesh < radius_of_.size() ? radius_of_[scene_mesh] : 0.0f;
      } else if (p.mesh - meshes.size() < placed.meshes.size()) {
        const u32 k = p.mesh - meshes.size();
        reach = placed.meshes[k].reach;  // the generator's word: nothing is built yet
        if (!for_query) scene_mesh = k_handed | (handed_base + k);
      } else {
        ok = false;
        ENGINE_LOG_WARN(log_world_placements, "a tile's placement names a mesh it did not hold",
                        log::field("entry", entry.source->where), log::field("mesh", p.mesh));
        continue;
      }
      // At the placement's `WorldPos`, with its rotation and scale (ADR-0053): the renderer adds
      // the mesh's fit to it in f64 (`renderer::instance_translation`).
      // **Its form in the tile's ring** (G197; ring_forms.h): the mesh, a cheaper form or nothing;
      // a placement drawn as nothing still hands its footprint to the entries after it. Asked for a
      // resident mesh alone: a tile's own carries `k_handed | k` until `install`, and the load's
      // table has no row for it. A pure read of the table, so it answers alike on the job.
      // A placement with a hand-off role (the sward's near form and its card, G136) keeps its own
      // mesh in every ring: its thinning by distance is the pool pass's, not a ring's (G204).
      const u32 form = p.mesh < meshes.size() && scene_gen::handoff_role(p.handoff) == 0
                           ? renderer::pick_ring_form(scene_->ring_forms, scene_mesh, ring, p.scale)
                           : scene_mesh;
      renderer::SceneInstance instance;
      instance.mesh = scene_mesh;
      instance.transform = p.turn();
      instance.origin = p.position;
      instance.handoff = p.handoff;  // the near and far forms' hand-off (G136)
      instance.lift = p.lift;        // its base on ground past its tilt cap (G301)
      instance.grounded = true;
      // Seated by its footprint (G201 stage 2): a resident mesh with a seat, on the scene's ground,
      // by the function the load seats a whole read's with, so the two place it alike. By the
      // source mesh's seat in every ring (G202): a placement stands where it stands whatever form
      // draws it, so a form changed in place needs no seat of its own (a cut carries its source's).
      if (!entry.source->seated && ground_ != nullptr && p.mesh < meshes.size())
        seat(instance, out);
      // The whole read's place, for an entry whose ids name it (the `authored` entry's): what a
      // swaying tree's phase is hashed from, so it sways as it would loaded, whenever its tile came
      // (renderer.md, "Streamed trees sway").
      if (entry.source->motion_key_base != renderer::k_motion_key_load && p.id != 0)
        instance.motion_key = entry.source->motion_key_base + (p.id - 1);
      // What it was picked from, kept beside it (G202): a drawn one's source mesh, or the whole of
      // one its ring draws as nothing, so a ring change of forms alone rewrites it in place.
      if (form != renderer::k_no_ring_form) {
        forms.sources.push_back(scene_mesh);
        instance.mesh = form;
        instances.push_back(instance);
        tags.push_back(p.tag);
      } else {
        forms.unseen_at.push_back(static_cast<u32>(instances.size()));
        forms.unseen.push_back(instance);
        forms.unseen_tags.push_back(p.tag);
      }
      // Its footprint for the entries after it, whether or not the room takes its mesh or its ring
      // draws it: what a tile is never depends on what is resident (T131; until then a placement
      // whose mesh the table refused left no footprint, so a later entry stood where it would have
      // been), nor on its form (G197). A hung leaf leaves none (`own`, above).
      if (e + 1 < entries_.size() && n < own) {
        const f32 scale = std::max(std::fabs(p.scale.x), std::fabs(p.scale.z));
        earlier.push_back(scene_gen::Footprint{scene_gen::nearest_mm(p.position.x),
                                               scene_gen::nearest_mm(p.position.z),
                                               static_cast<f64>(reach * scale)});
      }
    }
    if (e + 1 < entries_.size())
      for (const scene_gen::Footprint& shape : placed.shapes.span())
        earlier.push_back(shape);
    const u32 kind = placed.kind < k_placement_kinds ? placed.kind : k_placement_kinds - 1;
    out.build_ns[kind] += time::monotonic_ns() - start;
    ++out.built[kind];
    out.buildings += placed.things;
    if (placed.meshes.empty()) out.resident_buildings += placed.things;  // W449
  }
  out.ok = ok;
  out.ns = time::monotonic_ns() - build_started;
  return ok;
}

// The hand-over of one tile's build, on the committing thread: its handed meshes named in the table
// in the order handed (so their slots, and the tile's tickets, are what a build in place gave), its
// instances of them given their slots — or left out where the table refused one, said a few times a
// run — and then what the tile draws. `block.instances` and `block.tags` hold the build.
bool PlacementTiles::install(TileBlock& block, Generated& built) {
  bool ok = built.ok;
  handed_.clear();
  for (u32 k = 0; k < built.meshes.size(); ++k) {
    const MeshRef ref = built.meshes[k];
    const Entry& entry = *entries_[ref.entry];
    const scene_gen::PlacementMesh& mesh =
        k < built.copied ? built.copies[k] : entry.placed.meshes[ref.index];
    std::string refused;
    const u32 slot = meshes_.acquire(mesh, entry.source->dir, &refused);
    if (slot == TileMeshes::k_none) {
      ok = false;
      // Once a streamed entry and a few times a run, not once a tile: a world whose host made no
      // room would otherwise say it for every tile of every ring.
      if (mesh_refusals_logged_ < 8) {
        ++mesh_refusals_logged_;
        ENGINE_LOG_WARN(log_world_placements, "a tile's mesh has no room",
                        log::field("entry", entry.source->where), log::field("error", refused));
      }
    } else {
      block.tickets.push_back(slot);
    }
    handed_.push_back(slot);
  }
  if (!built.meshes.empty()) {
    Forms& forms = block.forms;
    u32 kept = 0;
    u32 u = 0;  // the next unseen placement, whose place among the drawn moves with the drops
    for (u32 i = 0; i < block.instances.size(); ++i) {
      while (u < forms.unseen_at.size() && forms.unseen_at[u] <= i)
        forms.unseen_at[u++] = kept;
      renderer::SceneInstance instance = block.instances[i];
      if ((instance.mesh & k_handed) != 0) {
        const u32 slot = handed_[instance.mesh & ~k_handed];
        if (slot == TileMeshes::k_none) continue;  // refused above: not drawn
        instance.mesh = meshes_.scene_mesh(slot);
        forms.sources[i] = instance.mesh;  // a tile's own mesh draws itself in every ring
      }
      block.instances[kept] = instance;
      block.tags[kept] = block.tags[i];
      forms.sources[kept] = forms.sources[i];
      ++kept;
    }
    while (u < forms.unseen_at.size())
      forms.unseen_at[u++] = kept;
    block.instances.resize(kept);
    block.tags.resize(kept);
    forms.sources.resize(kept);
  }
  block.buildings = built.buildings;
  block.resident_buildings = built.resident_buildings;
  block.stood = built.stood;
  for (u32 k = 0; k < k_placement_kinds; ++k) {
    stats_.built[k] += built.built[k];
    stats_.build_ns[k] += built.build_ns[k];
  }
  stats_.seated += built.seated;
  stats_.lowered += built.lowered;
  stats_.seat_ns += built.seat_ns;
  // **A build that names a mesh not yet resident waits** (world.md, "A tile's meshes: residency by
  // reference"): the tile goes on drawing what it held, with the pairs and the version of that,
  // until a commit has every mesh in (`admit_meshes`). Any other build is what the tile draws at
  // once — a new version for its new instances, never one a tile held before (W81), which is what
  // tells the renderer a tile no update rebuilt is the block it holds without reading it — and
  // its pairs are counted from the meshes it names, the scene's and the table's.
  bool wait = false;
  for (const u32 slot : block.tickets)
    wait = wait || !meshes_.resident(slot);
  wait = wait || !textures_ready(block);  // W170: resident meshes whose textures lack a level
  if (wait) {
    if (!block.waiting) {
      block.waiting_since = mesh_commits_;  // R223: from its first wait
      // W449: and whether that began inside the outermost ring, as after a jump or at a start. A
      // tile an observer comes to begins at the outermost, where its far form is what to draw,
      // unless its build came late or first names a mesh nearer.
      block.waits_inside = ring_ != nullptr && u32{block.ring} + 1u < ring_->params().ring_count;
    }
    block.waiting = true;
    if (block.held_instances.empty()) block.pairs = 0;  // it draws nothing meanwhile
    give_twins_room(block);  // T497: now, since it may be let go before the build is drawn
  } else {
    finalize(block);
  }
  ++stats_.tiles_built;
  return ok;
}

// A tile built where it is asked for: the generators' half and the hand-over, one after the other,
// on this thread. No job may be in flight (`settle` first): it asks the same entries.
bool PlacementTiles::build(TileCoord tile, u8 ring, TileBlock& out, u32 entries, bool for_query) {
  const i64 build_started = time::monotonic_ns();
  ENGINE_ASSERT(job_ == nullptr || !job_->in_flight, "a tile built beside a job in flight");
  out.ring = ring;
  if (for_query) {
    const bool ok = generate(tile, ring, entries, true, nullptr, earlier_, out.instances, out.tags,
                             query_forms_, inline_);
    out.buildings = inline_.buildings;
    out.stood = scene_->terrain.enabled ? scene_->terrain.time_s : 0.0;
    out.pairs = 0;  // never drawn: nothing to budget
    stats_.query_ns += inline_.ns;
    stats_.seated += inline_.seated;
    stats_.lowered += inline_.lowered;
    stats_.seat_ns += inline_.seat_ns;
    return ok;
  }
  out.due = out.fresh = false;  // its instances are its ring's from here
  // With room for a tile's meshes, what the tile draws now is kept while the build waits for its
  // own (`stage`); without, the build replaces it in place, as it always did.
  if (meshes_.enabled()) stage(out);
  bool ok = generate(tile, ring, entries, false, stand_sampler(), earlier_, out.instances, out.tags,
                     out.forms, inline_);
  inline_.stood = stand_time_;
  ok = install(out, inline_) && ok;
  stats_.tiles_ns += time::monotonic_ns() - build_started;
  return ok;
}

// ---- queries
// --------------------------------------------------------------------------------------

u32 PlacementTiles::entries_for(std::string_view generator) const noexcept {
  u32 through = 0;
  for (u32 e = 0; e < entries_.size(); ++e) {
    if (entries_[e]->source->generator == generator) through = e + 1;
  }
  return through;
}

std::span<const renderer::SceneInstance> PlacementTiles::query_tile(TileCoord tile, u32 entries) {
  const u32 want = entries < entries_.size() ? entries : entries_.size();
  const u64 key = tile_key(tile);
  QueryTile* cached = query_tiles_.find_value(key);
  if (cached != nullptr && cached->entries >= want)
    return {cached->instances.data(), cached->instances.size()};
  // The innermost ring's representation (ring 0), the scene's own ground: a function of the scene
  // and the tile. What did not build is logged by `build` and left out, as a streamed tile's is.
  ++stats_.queried;
  // The entries' generators are a job's while it runs: a query waits for it (a game module's ask,
  // a few tiles a second at most, and a cache hit after the first).
  settle();
  (void)build(tile, 0, query_scratch_, want, true);
  QueryTile& slot = query_tiles_[key];
  slot.entries = want;
  slot.instances.assign(query_scratch_.instances.begin(), query_scratch_.instances.end());
  return {slot.instances.data(), slot.instances.size()};
}

void PlacementTiles::trim_query_tiles(TileCoord centre, i32 reach) {
  for (u32 i = 0; i < query_tiles_.size();) {
    const TileCoord t = tile_of_key(query_tiles_.key_at(i));
    const i32 dx = t.x > centre.x ? t.x - centre.x : centre.x - t.x;
    const i32 dz = t.z > centre.z ? t.z - centre.z : centre.z - t.z;
    if (dx > reach || dz > reach) {
      const u64 key = query_tiles_.key_at(i);  // a copy: erase moves the element it names
      query_tiles_.erase(key);
    } else {
      ++i;
    }
  }
}

// A tile activated or moved: its placements in the ring's representation. Whether it is drawn is
// the budget's, decided at the commit over every tile held (`admit`), not here: deciding per event
// would give the budget to whichever tiles come first in tile order, and a first fill would then
// refuse a building beside the camera for one at the horizon.
u32 PlacementTiles::restand(f64 surface_time_s, u32 budget) {
  if (scene_ == nullptr || !scene_->terrain.enabled || entries_.empty() || budget == 0) return 0;
  if (surface_time_s != stand_time_) {
    // The surface where it stands now: the terrain's own function at that time, a provider made
    // once a time the host hands over (the dunes' is a closed form of time; terrain.md).
    renderer::TerrainDesc at = scene_->terrain;
    at.time_s = surface_time_s;
    // A job in flight stands its tiles on the surface it was given, kept until it is collected.
    if (job_ != nullptr && job_->in_flight && stand_ != nullptr && job_->stand == stand_sampler())
      job_stand_ = std::move(stand_);
    stand_ = std::make_unique<Stand>(std::move(at));
    stand_time_ = surface_time_s;
  }
  // Built here, a job's tiles first: it asks the same entries (and may let a tile go).
  if (!on_jobs()) settle();
  // The tiles still standing on another time, innermost ring first, then nearest, then in tile
  // order — the order the pair budget draws them in — so a frame's budget goes where it is seen.
  ranks_.clear();
  for (u32 i = 0; i < tiles_.size(); ++i) {
    if (tiles_.value_at(i).stood == stand_time_) continue;
    if (tiles_.value_at(i).due) continue;  // built at the surface's time when its turn comes
    Rank rank;
    rank.ring = tiles_.value_at(i).ring;
    rank.score = ring_ != nullptr ? ring_->score_of(tile_of_key(tiles_.key_at(i))) : 0.0f;
    rank.key = tiles_.key_at(i);
    rank.index = i;
    ranks_.push_back(rank);
  }
  if (ranks_.empty()) return 0;
  std::sort(ranks_.begin(), ranks_.end(), [](const Rank& a, const Rank& b) {
    if (a.ring != b.ring) return a.ring < b.ring;
    if (a.score != b.score) return a.score < b.score;
    return a.key < b.key;
  });
  const i64 start = time::monotonic_ns();
  u32 built = 0;
  if (on_jobs()) {
    // **Off the frame's thread** (T131): the tiles are made due, and the job builds them in the
    // pair budget's order with the others, standing on the surface at its time; each draws what it
    // stood on until then. The next commit hands them over.
    for (const Rank& rank : ranks_) {
      if (built >= budget) break;
      mark_due(tiles_.value_at(rank.index));
      ++built;
    }
    stats_.restood += built;
    stats_.restand_ns += time::monotonic_ns() - start;
    return built;
  }
  for (const Rank& rank : ranks_) {
    if (built >= budget) break;
    TileBlock& held = tiles_.value_at(rank.index);
    if (!build(tile_of_key(rank.key), held.ring, held)) ++stats_.failures;
    ++built;
  }
  stats_.restood += built;
  stats_.restand_ns += time::monotonic_ns() - start;
  commit_tail();  // the update's own commit built its budget's due tiles already
  return built;
}

bool PlacementTiles::take(const TileEvent& event) {
  const u64 key = tile_key(event.tile);
  TileBlock* held = tiles_.find_value(key);
  // A tile no entry occupies is never built: its build would come out empty and be let go.
  if (held == nullptr && !occupied(event.tile)) return true;
  // Nor a tile of the world's first column while the hand-off cells are on: its key is one a
  // cell's run may be handed under (G205; world.md, "A hand-off placement is held by its band").
  if (held == nullptr && cells_on() && cell_key_reserved(key)) return true;
  if (build_budget_ != 0) {
    // **Built at a commit, within its budget** (W82, `build_due`): a held tile keeps drawing what
    // it holds until then, and a new one is held empty and drawn as nothing.
    if (held != nullptr) {
      held->ring = event.to;
      mark_due(*held);  // a job's result for its last ask is let go when it comes
      ++stats_.deferred;
      return true;
    }
    ++stats_.deferred;
    TileBlock block;
    if (TileBlock* spare = spare_tiles_.find_value(key)) {
      block = std::move(*spare);
    } else if (!free_blocks_.empty()) {
      block = std::move(free_blocks_.back());
      free_blocks_.pop_back();
    }
    block.instances.clear();
    block.tags.clear();
    block.buildings = 0;
    block.pairs = 0;
    block.ring = event.to;
    block.withheld = false;
    block.key = key;
    mark_due(block);
    block.fresh = true;
    tiles_.insert_or_assign(key, std::move(block));
    return true;
  }
  // Built in its event: a job's tiles first, since it asks the same entries. `held` is looked up
  // again, since taking them may have let a tile go.
  if (job_ != nullptr && job_->in_flight) {
    settle();
    held = tiles_.find_value(key);
  }
  if (held != nullptr) {
    const bool built = build(event.tile, event.to, *held);
    if (!built) ++stats_.failures;
    if (holds_nothing(*held)) {
      recycle(key, std::move(*held));
      tiles_.erase(key);
    }
    return built;
  }
  TileBlock block;
  if (TileBlock* spare = spare_tiles_.find_value(key)) {
    block = std::move(*spare);
  } else if (!free_blocks_.empty()) {
    block = std::move(free_blocks_.back());
    free_blocks_.pop_back();
  }
  block.key = key;  // before the build, which lists the tile as changed by it
  const bool built = build(event.tile, event.to, block);
  if (!built) ++stats_.failures;
  if (holds_nothing(block)) {
    recycle(key, std::move(block));
    return built;
  }
  block.withheld = false;
  tiles_.insert_or_assign(key, std::move(block));
  return built;
}

void PlacementTiles::recycle(u64 key, TileBlock&& block) {
  changes_.add(key);
  // Its meshes' references go with it, the build's and what it drew: a mesh no held tile names is
  // let go at a later commit, after the tail no longer names it (`TileMeshes::end_commit`).
  release_tickets(block.tickets);
  release_tickets(block.held_tickets);
  block.held_instances.clear();
  block.held_tags.clear();
  block.held_buildings = 0;
  block.waiting = false;
  block.starved = false;
  block.partial = block.partial_stale = block.waits_inside = false;
  block.resident_buildings = 0;
  block.admitted = false;
  block.released = false;
  block.due = false;
  block.fresh = false;
  block.instances.clear();
  block.tags.clear();
  block.forms.clear();
  block.handoff.clear();
  block.held_handoff.clear();
  block.handed = block.reformed_from = 0;
  block.changed.clear();
  block.reform_handed = false;
  if (TileBlock* spare = spare_tiles_.find_value(key)) {
    *spare = std::move(block);
  } else if (block.instances.capacity() != 0 || block.tags.capacity() != 0) {
    free_blocks_.push_back(std::move(block));
  }
}

// Each of the consumer's calls is a stage of the startup trace (T167): a world update's frame was
// one call of this consumer's for up to 148 ms on the forest's fast flight, with no zone to say
// which call or why.
bool PlacementTiles::activate(void* context, const TileEvent& event) {
  ENGINE_STARTUP_STAGE("placements activate");
  return static_cast<PlacementTiles*>(context)->take(event);
}

bool PlacementTiles::change_ring(void* context, const TileEvent& event) {
  ENGINE_STARTUP_STAGE("placements ring change");
  auto* self = static_cast<PlacementTiles*>(context);
  // Built again only when some entry on the tile draws the two rings as different representations
  // (the ruins: sections with debris to walls only is a change, and so is anything to or from
  // blocks), or has none. **Forms alone are rewritten in place** (G202): the placements are the
  // same in both rings, so the tile's instances take the new ring's forms from what it keeps
  // (`reform`), and no generator is asked. A tile due for a build keeps its ask: it is built for
  // the ring it is in when its turn comes, or rewritten for it when a job built it for the last.
  // A tile not held put nothing on its tile in any form, so a form change gives it nothing.
  if (self->rebuilds(event.tile, event.from, event.to)) return self->take(event);
  TileBlock* held = self->tiles_.find_value(tile_key(event.tile));
  if (held == nullptr) return true;
  held->ring = event.to;
  if (!held->due) self->reform(*held, event.to);
  return true;
}

// **The forms rewritten in place** (G202; world.md, "A ring change rewrites the forms in place"):
// every placement the tile keeps — its drawn instances by their source meshes and the ones its last
// ring drew as nothing — in the tile's order, each asked `pick_ring_form` for `ring` with its own
// scale, so the result is what `generate` makes for that ring, instance for instance. Where what it
// draws changed, the tile takes a new version and records which instances the renderer holds
// otherwise: the indices whose mesh moved, or every index from the first placement that was drawn
// and is not (or the reverse), counted against the version the renderer was last handed. A tile
// whose build waits for its meshes rewrites the build and draws what it held meanwhile; what it
// held being a part of that build (W449), the commit takes the part again in the new ring's forms.
void PlacementTiles::reform(TileBlock& block, u8 ring) {
  const i64 start = time::monotonic_ns();
  Forms& next = reform_forms_;
  next.clear();
  reform_instances_.clear();
  reform_tags_.clear();
  const Forms& had = block.forms;
  const u32 drawn = static_cast<u32>(block.instances.size());
  u32 moved_at = ~0u;  // the first index of the new list a placement came into or left from
  auto place = [&](const renderer::SceneInstance& from, u32 source, u8 tag, bool was_drawn) {
    // A hand-off role keeps its own mesh, as `generate` gives it (G204).
    const u32 form =
        scene_gen::handoff_role(from.handoff) != 0
            ? source
            : renderer::pick_ring_form(scene_->ring_forms, source, ring, from.transform.scale);
    const bool shown = form != renderer::k_no_ring_form;
    if (shown != was_drawn && moved_at == ~0u)
      moved_at = static_cast<u32>(reform_instances_.size());
    if (!shown) {
      next.unseen_at.push_back(static_cast<u32>(reform_instances_.size()));
      next.unseen.push_back(from);
      next.unseen.back().mesh = source;
      next.unseen_tags.push_back(tag);
      return;
    }
    next.sources.push_back(source);
    reform_instances_.push_back(from);
    reform_instances_.back().mesh = form;
    reform_tags_.push_back(tag);
  };
  u32 u = 0;
  for (u32 i = 0; i <= drawn; ++i) {
    for (; u < had.unseen.size() && had.unseen_at[u] == i; ++u)
      place(had.unseen[u], had.unseen[u].mesh, had.unseen_tags[u], false);
    if (i < drawn) place(block.instances[i], had.sources[i], block.tags[i], true);
  }
  // The instances the renderer would hold otherwise: every one past the first that came or went,
  // and before it each whose form moved (the same placements in the same order there).
  const u32 now = static_cast<u32>(reform_instances_.size());
  const u32 aligned = moved_at < now ? moved_at : now;
  u32 changes = 0;
  const bool shift = moved_at != ~0u || now != drawn;
  reform_scratch_.clear();
  for (u32 i = 0; i < aligned && i < drawn; ++i) {
    if (reform_instances_[i].mesh != block.instances[i].mesh) reform_scratch_.push_back(i);
  }
  if (shift) {
    for (u32 i = aligned; i < now; ++i)
      reform_scratch_.push_back(i);
  }
  changes = reform_scratch_.size();
  block.instances.swap(reform_instances_);
  block.tags.swap(reform_tags_);
  std::swap(block.forms, next);
  stats_.reform_ns += time::monotonic_ns() - start;
  if (changes == 0 && !shift) return;  // the same instances: the block it was, its version kept
  ++stats_.reformed;
  stats_.reformed_instances += changes;
  if (block.waiting) {  // drawn when its meshes are in, as a new block (`finalize`)
    block.partial_stale = block.partial;
    return;
  }
  block.pairs = count_pairs(block);
  // Counted against what the renderer holds: the version it was handed, with this change and any
  // made since that hand-over; a tile built since it was handed is new to it in every instance.
  if (block.reform_handed) {
    block.reformed_from = 0;
    block.changed.clear();
    block.reform_handed = false;
  }
  if (block.reformed_from == 0 && block.version == block.handed && block.handed != 0) {
    block.reformed_from = block.handed;
    block.changed.assign(reform_scratch_.begin(), reform_scratch_.end());
  } else if (block.reformed_from != 0 && !shift) {
    // A second change before a hand-over: the union of the two, in order.
    reform_merge_.clear();
    u32 a = 0;
    u32 b = 0;
    while (a < block.changed.size() || b < reform_scratch_.size()) {
      const u32 x = a < block.changed.size() ? block.changed[a] : ~0u;
      const u32 y = b < reform_scratch_.size() ? reform_scratch_[b] : ~0u;
      reform_merge_.push_back(x < y ? x : y);
      a += x <= y ? 1u : 0u;
      b += y <= x ? 1u : 0u;
    }
    block.changed.swap(reform_merge_);
  } else {
    block.reformed_from = block.handed;
    block.changed.clear();
    for (u32 i = 0; i < now; ++i)
      block.changed.push_back(i);
  }
  block.version = changes_.next_version(block.key);
}

void PlacementTiles::deactivate(void* context, const TileEvent& event) {
  ENGINE_STARTUP_STAGE("placements deactivate");
  auto* self = static_cast<PlacementTiles*>(context);
  const u64 key = tile_key(event.tile);
  TileBlock* held = self->tiles_.find_value(key);
  if (held == nullptr) return;
  self->recycle(key, std::move(*held));
  self->tiles_.erase(key);
  ++self->stats_.dropped;
}

// Which held tiles the tail draws: by ring, innermost first, then by the ring's score — the
// nearest first — then in tile order, admitted while the scene stays within its pair budget and
// none after the first that does not fit, so every tile drawn outranks every tile withheld. A
// function of the tiles held, their rings and the observers, like the ring itself.
// The due tiles a commit builds (W82): the first `build_budget_` of them in the pair budget's order
// — innermost ring, nearest, tile order — or all of them with no budget. A build that puts nothing
// on its tile lets the tile go, as an event's build does. **With a job system and a budget** (T131)
// none of that is here: the commit takes what the last job finished and starts the next.
void PlacementTiles::build_due() {
  if (on_jobs()) {
    collect(false);
    start_job();
    return;
  }
  settle();  // a whole commit: a job of an earlier update's first, then the rest here
  ranks_.clear();
  for (u32 i = 0; i < tiles_.size(); ++i) {
    if (!tiles_.value_at(i).due) continue;
    const u64 key = tiles_.key_at(i);
    Rank rank;
    rank.ring = tiles_.value_at(i).ring;
    rank.score = ring_ != nullptr ? ring_->score_of(tile_of_key(key)) : 0.0f;
    rank.key = key;
    rank.index = i;
    ranks_.push_back(rank);
  }
  if (ranks_.empty()) return;
  std::sort(ranks_.begin(), ranks_.end(), [](const Rank& a, const Rank& b) {
    if (a.ring != b.ring) return a.ring < b.ring;
    if (a.score != b.score) return a.score < b.score;
    return a.key < b.key;
  });
  const u32 count =
      build_budget_ == 0 || build_budget_ > ranks_.size() ? ranks_.size() : build_budget_;
  emptied_.clear();
  for (u32 r = 0; r < count; ++r) {
    TileBlock& block = tiles_.value_at(ranks_[r].index);
    if (!build(tile_of_key(ranks_[r].key), block.ring, block)) ++stats_.failures;
    if (holds_nothing(block)) emptied_.push_back(ranks_[r].key);
  }
  for (const u64 key : emptied_) {
    TileBlock* block = tiles_.find_value(key);
    if (block == nullptr) continue;
    recycle(key, std::move(*block));
    tiles_.erase(key);
  }
}

// A held tile left out of the tail, or drawn again: its own run came or went with no new version,
// so it is listed here (S138). A fresh tile's run is empty either way, and is not.
void PlacementTiles::set_withheld(TileBlock& block, bool out) noexcept {
  if (block.withheld == out) return;
  block.withheld = out;
  if (!block.fresh) changes_.add(block.key);
}

// **No trading at the cap** (T131; world.md, "No trading at the pair cap"). The order is the one
// above with a drawn tile ranked `admit_bias` tiles nearer than it stands, so a held tile takes a
// drawn one's place only when it is that much nearer, and a small move reorders nothing. A tile
// ranked before the farthest drawn one is admitted while it fits, as before — an arrival beside the
// observer displaces the farthest drawn tile at once. A tile ranked past every drawn tile grows the
// drawn set, and does so only with `admit_spare_pairs` of the budget still free after it and not
// within `admit_hold_off` commits of the budget letting it go: room a departure frees is not filled
// from the horizon only to be taken back when the arrival it was freed for is built. Either way
// none is admitted after the first that is not, so no withheld tile outranks a drawn one by more
// than the bias.
void PlacementTiles::admit() {
  ++commits_;
  ranks_.clear();
  const f32 bias = config_.admit_bias * config_.tile_size;
  for (u32 i = 0; i < tiles_.size(); ++i) {
    const u64 key = tiles_.key_at(i);
    TileBlock& block = tiles_.value_at(i);
    // A tile held and never built is not drawn and takes nothing of the budget (W82).
    if (block.fresh) {
      set_withheld(block, true);
      block.admitted = false;
      continue;
    }
    Rank rank;
    rank.ring = block.ring;
    rank.score = ring_ != nullptr ? ring_->score_of(tile_of_key(key)) : 0.0f;
    if (block.admitted) rank.score -= bias;
    rank.key = key;
    rank.index = i;
    ranks_.push_back(rank);
  }
  std::sort(ranks_.begin(), ranks_.end(), [](const Rank& a, const Rank& b) {
    if (a.ring != b.ring) return a.ring < b.ring;
    if (a.score != b.score) return a.score < b.score;
    return a.key < b.key;
  });
  // The farthest drawn tile in that order: a tile past it grows the drawn set.
  u32 last_drawn = 0;
  bool any_drawn = false;
  for (u32 r = 0; r < ranks_.size(); ++r) {
    if (!tiles_.value_at(ranks_[r].index).admitted) continue;
    last_drawn = r;
    any_drawn = true;
  }
  const u32 fixed = config_.fixed_pairs != 0 ? config_.fixed_pairs : scene_->pair_count;
  // A sixty-fourth of what the tiles may hold, by default: the budget less the fixed prefix.
  const u64 tile_room = config_.max_pairs > fixed ? u64{config_.max_pairs - fixed} : 0u;
  const u64 spare =
      config_.admit_spare_pairs != 0 ? u64{config_.admit_spare_pairs} : tile_room / 64u;
  u64 pairs = fixed;
  u64 live_pairs = 0;
  bool full = false;
  u32 withheld = 0;
  u32 newly = 0;
  u8 nearest = k_inactive;
  for (u32 r = 0; r < ranks_.size(); ++r) {
    const Rank& rank = ranks_[r];
    TileBlock& block = tiles_.value_at(rank.index);
    // Its own run and the run of each hand-off cell handed on (G205): each a block of the layout.
    const Handoff& set = block.waiting ? block.held_handoff : block.handoff;
    const u32 reserved = renderer::reserved_tile_pairs(block.pairs) + set.in_reserved;
    const bool grows = !block.admitted && (!any_drawn || r > last_drawn);
    const bool held_off =
        grows && block.released && commits_ - block.released_at < u64{config_.admit_hold_off};
    const u64 room = grows ? spare : 0u;
    if (!full && !held_off && pairs + reserved + room <= config_.max_pairs) {
      pairs += reserved;
      live_pairs += u64{block.pairs} + set.in_pairs;
      if (!block.admitted && block.released) ++stats_.returned;  // out and back in: a trade
      set_withheld(block, false);
      block.admitted = true;
      continue;
    }
    full = true;
    ++withheld;
    newly += block.withheld ? 0u : 1u;
    nearest = rank.ring < nearest ? rank.ring : nearest;
    set_withheld(block, true);
    if (block.admitted) {
      block.admitted = false;
      block.released = true;
      block.released_at = commits_;
      ++stats_.released;
    }
  }
  tail_pairs_ = static_cast<u32>(live_pairs);
  if (withheld != 0 && withheld != stats_.withheld) {
    ENGINE_LOG_WARN(log_world_placements, "the pair budget withholds tiles' placements",
                    log::field("withheld", withheld), log::field("nearest_ring", nearest),
                    log::field("pairs", pairs), log::field("budget", config_.max_pairs));
  }
  stats_.refused += newly;
  stats_.withheld = withheld;
}

// The farthest tile past `wanting` that names a mesh — drawn, or **waiting** with meshes of its
// build in or what it drew before — gives every mesh it names up (so what only it named can be let
// go for room) and is due again: built at a later commit, when it will wait in its turn, and until
// then it draws its placements of the load's meshes (W449), which take nothing of the room, or
// nothing where it has none. The order is the pair budget's, so a tile is only displaced by one
// that outranks it, and nothing swings back. **W118** (T131): until 2026-11-13 only a drawn tile
// that was not waiting gave its meshes up, and a ring step makes every tile it moves wait — its new
// form's meshes partly in, its old form's held for what it draws — so after the first step of a
// walk at the room's size nothing past the first fill had anything to give, and no new tile was
// drawn (the forest's deposits, `far_rings` 3 at the default 256 MiB).
bool PlacementTiles::yield_farthest(const Rank& wanting) {
  ENGINE_STARTUP_STAGE("meshes yield");   // a farther tile's meshes given up (W285)
  profiling::trace_count(tiles_.size());  // the tiles looked at
  const f32 band = mesh_band();
  u32 farthest = ~0u;
  Rank far_rank;
  // Only a tile that holds a mesh in the room has room to give: a waiting tile whose build is still
  // building, or built and not admitted, would be built again for nothing.
  const auto holds_room = [this](const TileBlock& block) {
    for (const u32 slot : block.tickets)
      if (meshes_.resident(slot)) return true;
    for (const u32 slot : block.held_tickets)
      if (meshes_.resident(slot)) return true;
    return false;
  };
  for (u32 i = 0; i < tiles_.size(); ++i) {
    const TileBlock& block = tiles_.value_at(i);
    if (block.fresh || !holds_room(block)) continue;
    Rank rank;
    rank.ring = block.ring;
    rank.key = tiles_.key_at(i);
    rank.score = ring_ != nullptr ? ring_->score_of(tile_of_key(rank.key)) : 0.0f;
    // Every tile here holds room, so each takes `admit_meshes`' band (R223), and `wanting` took
    // it there if it held any or had waited the band's bound: one order for asking and giving.
    rank.score -= band;
    rank.index = i;
    const auto after = [](const Rank& a, const Rank& b) {
      if (a.ring != b.ring) return a.ring > b.ring;
      if (a.score != b.score) return a.score > b.score;
      return a.key > b.key;
    };
    if (!after(rank, wanting)) continue;
    if (farthest == ~0u || after(rank, far_rank)) {
      farthest = i;
      far_rank = rank;
    }
  }
  if (farthest == ~0u) return false;
  TileBlock& block = tiles_.value_at(farthest);
  // What is left of its last build without the room (W449), before that build goes; a tile that
  // waited drew this already, or something else it now gives up.
  const bool moved = resident_of(block);
  release_tickets(block.tickets);
  release_tickets(block.held_tickets);
  // Its near placements' cells are those of what it draws from here (T214): cells kept past what
  // they were made from went on reserving and counting pairs in `admit` for instances it no longer
  // held, were staged as what it draws while its next build waited, and made every reader's
  // `drawn - count` wrap. The part it drew already keeps its cells, with the keys they are handed
  // under.
  if (moved) {
    std::swap(block.handoff, resident_handoff_);
  } else if (block.waiting) {
    std::swap(block.handoff, block.held_handoff);
  }
  block.held_handoff.clear();
  block.instances.assign(resident_instances_.begin(), resident_instances_.end());
  block.tags.assign(resident_tags_.begin(), resident_tags_.end());
  block.held_instances.clear();
  block.held_tags.clear();
  const bool draws = !block.instances.empty();
  block.buildings = draws ? block.resident_buildings : 0u;
  block.held_buildings = 0;
  // And what its instances were picked from (T215), as `recycle` lets it go: no reader takes it
  // after a yield — the tile is due, so a ring change leaves `reform` to its next build, and every
  // build replaces it — but `sources` is parallel to the instances just replaced, and a forms walk
  // over a yielded tile would have read the last build's placements as this one's.
  block.forms.clear();
  block.waiting = false;
  block.starved = false;
  block.partial = true;  // until its build is what it draws, so what is left stays on through that
  block.partial_stale = false;
  block.pairs = count_pairs(block);
  if (moved || !draws) drawn_anew(block);
  mark_due(block);
  // One that has nothing left draws nothing until it is built again and its meshes are in.
  block.fresh = !draws;
  if (!draws) block.admitted = false;
  ++stats_.mesh_yielded;
  return true;
}

// **A commit's admissions** (world.md, "A tile's meshes: residency by reference"): the tiles whose
// last build waits, in the pair budget's order — innermost ring, nearest, tile order — each asked
// for its meshes in turn. A mesh the room has no run for is made room for by what nobody names
// (the lingering meshes, longest unnamed first) and then by the farthest drawn tile past this one;
// when neither is left the tile is the room's first withheld, and every tile after it in the order
// is withheld with it, so the room goes to the nearest tiles whatever order they arrived in. A
// tile whose meshes are all in draws its build from this commit on. **A refused tile that draws
// nothing draws the part of its build that needs no room** (W449, `draw_resident`), as does one
// whose wait began inside the outermost ring, and one that drew before the build goes on drawing
// that, whole, as any waiting tile does.
void PlacementTiles::admit_meshes() {
  stats_.mesh_waiting = 0;
  stats_.mesh_starved = 0;
  stats_.mesh_starved_left_out = 0;
  for (u32 r = 0; r < k_max_rings; ++r)
    stats_.ring_mesh_starved[r] = stats_.ring_mesh_left_out[r] = stats_.ring_mesh_early[r] = 0;
  stats_.mesh_starved_ring = k_inactive;
  stats_.mesh_starved_m = -1.0f;
  if (!meshes_.enabled()) return;
  waiting_.clear();
  ++mesh_commits_;
  // **The band** (R223; world.md, "A withheld mesh is let go and built again"): a tile holding
  // room — a mesh of its build or of what it drew resident, or one being built again under its
  // reservation — counts as `take_band_m` metres nearer, here and in `yield_farthest`, so a walker
  // pacing between two waiting tiles leaves the one being built its room until the other is nearer
  // by more than the band. The ring is compared first, so an inner ring's tile is never behind.
  // **Bounded in commits**: a tile that has waited `take_band_commits` commits takes the band too,
  // so the plain distance decides between it and a holder again, here and in the yield, which
  // compares against this rank (0: the band never lapses).
  const f32 band = mesh_band();
  const u64 lapse = meshes_.config().take_band_commits;
  const auto lapsed = [this, lapse](const TileBlock& block) {
    return lapse != 0 && mesh_commits_ - block.waiting_since >= lapse;
  };
  const auto holds_room = [this](const TileBlock& block) {
    for (const u32 slot : block.tickets)
      if (meshes_.resident(slot) || meshes_.reserved(slot)) return true;
    for (const u32 slot : block.held_tickets)
      if (meshes_.resident(slot)) return true;
    return false;
  };
  for (u32 i = 0; i < tiles_.size(); ++i) {
    if (!tiles_.value_at(i).waiting) continue;
    Rank rank;
    rank.ring = tiles_.value_at(i).ring;
    rank.key = tiles_.key_at(i);
    rank.score = ring_ != nullptr ? ring_->score_of(tile_of_key(rank.key)) : 0.0f;
    const TileBlock& block = tiles_.value_at(i);
    if (band > 0.0f && (holds_room(block) || lapsed(block))) rank.score -= band;
    rank.index = i;
    waiting_.push_back(rank);
  }
  if (waiting_.empty()) return;
  std::sort(waiting_.begin(), waiting_.end(), [](const Rank& a, const Rank& b) {
    if (a.ring != b.ring) return a.ring < b.ring;
    if (a.score != b.score) return a.score < b.score;
    return a.key < b.key;
  });
  bool full = false;
  bool moving = false;  // R222: a nearer mesh waits for a run the room is making
  u32 starved = 0;
  u32 newly = 0;
  u32 left_out = 0;  // the refused tiles' placements that nothing draws (W449)
  emptied_.clear();
  for (const Rank& rank : waiting_) {
    // By key: a yield above this point changed no index (nothing is erased until the end).
    TileBlock& block = tiles_.value_at(rank.index);
    if (!block.waiting) continue;  // it gave its meshes up to a nearer one above
    bool ready = true;
    bool refused = false;
    for (u32 t = 0; t < block.tickets.size();) {
      const u32 slot = block.tickets[t];
      // Behind a mesh a run is being made for (R222) nothing is asked, so nothing farther takes
      // the run, and nothing is withheld: the order stands, a commit later.
      const bool behind = (full || moving) && !meshes_.resident(slot);
      TileMeshes::Admit result = !behind ? meshes_.admit(slot)
                                 : full  ? TileMeshes::Admit::no_room
                                         : TileMeshes::Admit::deferred;
      bool made = false;
      while (result == TileMeshes::Admit::no_room && !full) {
        // What nobody names, then a farther mesh's reservation (R218: nothing drawn changes; only
        // when the mesh would fit with none), then a run made of the room's own free clusters
        // (R222: nothing drawn changes either), then a farther tile's resident meshes: the head of
        // the order waits only for what nearer tiles hold. A taking the count a commit declined
        // (R223) is not made up by a yield, which would throw more work away than the taking.
        if (!meshes_.evict_lingering() && !meshes_.release_farther_reservation(slot)) {
          if (meshes_.taking_declined()) break;
          // Not asked again of a mesh the room still refuses with its run made.
          const renderer::MeshRun run = made ? renderer::MeshRun::none : meshes_.make_run(slot);
          if (run == renderer::MeshRun::moving) {
            result = TileMeshes::Admit::deferred;
            moving = true;
            break;
          }
          made = run == renderer::MeshRun::made;
          if (!made && !yield_farthest(rank)) break;
        }
        result = meshes_.admit(slot);
      }
      if (result == TileMeshes::Admit::failed) {
        // Its mesh could not be built (said once, by the table): the tile draws the rest.
        const u32 scene_mesh = meshes_.scene_mesh(slot);
        Forms& forms = block.forms;
        u32 kept = 0;
        u32 u = 0;  // as `install` drops a refused mesh's instances (G202)
        for (u32 k = 0; k < block.instances.size(); ++k) {
          while (u < forms.unseen_at.size() && forms.unseen_at[u] <= k)
            forms.unseen_at[u++] = kept;
          if (block.instances[k].mesh == scene_mesh) continue;
          block.instances[kept] = block.instances[k];
          block.tags[kept] = block.tags[k];
          forms.sources[kept] = forms.sources[k];
          ++kept;
        }
        while (u < forms.unseen_at.size())
          forms.unseen_at[u++] = kept;
        block.instances.resize(kept);
        block.tags.resize(kept);
        forms.sources.resize(kept);
        meshes_.release(slot);
        block.tickets.erase(block.tickets.begin() + t);
        ++stats_.failures;
        continue;
      }
      if (result == TileMeshes::Admit::no_room || result == TileMeshes::Admit::waiting) {
        // Withheld, by this refusal or a nearer tile's: the mesh gives its host copy back and is
        // built again when the room can take it (world.md, "A withheld mesh is let go and built
        // again"). One in its refused wait (R223) is withheld the same, with no room made for it,
        // so nothing farther goes in ahead of it.
        meshes_.withhold(slot);
        refused = true;
        full = true;
      }
      ready = ready && result == TileMeshes::Admit::done;
      ++t;
    }
    if (ready && textures_ready(block)) {
      finalize(block);
      if (holds_nothing(block)) emptied_.push_back(rank.key);
      continue;
    }
    ++stats_.mesh_waiting;
    // **The part of it that needs no room** (W449): with nothing to draw, from its first refusal or
    // from a wait that began inside the outermost ring, and again when the build that part is of
    // has moved on. Never for a tile that only waits and began at the outermost ring: its meshes
    // are on their way, and every tile an observer comes to would be handed over twice.
    const bool part = refused || block.waits_inside;
    if (block.partial ? block.partial_stale : (part && block.held_instances.empty()))
      draw_resident(block);
    const u32 ring = block.ring < k_max_rings ? block.ring : k_max_rings - 1;
    if (refused) {
      ++starved;
      newly += block.starved ? 0u : 1u;
      block.starved = true;
      ++stats_.ring_mesh_starved[ring];
      // What of it nothing draws, asked of what it holds and not of how it came to hold that: all
      // of its build but the part it holds, so the whole build of a tile that holds nothing, which
      // every refused tile that drew nothing before is where the call above is not made. What a
      // tile drew before is whole, its last ring's, and leaves out none.
      const u32 placed = static_cast<u32>(block.instances.size());
      const u32 held = static_cast<u32>(block.held_instances.size());
      const bool whole_before = !block.partial && held != 0;
      const u32 out = whole_before || held >= placed ? 0u : placed - held;
      stats_.ring_mesh_left_out[ring] += out;
      left_out += out;
      stats_.mesh_starved_ring = std::min(stats_.mesh_starved_ring, block.ring);
      if (ring_ != nullptr) {  // asked again: `rank.score` may carry the band (R223)
        const f32 metres = ring_->score_of(tile_of_key(rank.key));
        if (stats_.mesh_starved_m < 0.0f || metres < stats_.mesh_starved_m)
          stats_.mesh_starved_m = metres;
      }
    } else {
      block.starved = false;
      // Handed on early: it only waits, and what it draws meanwhile is a part of its build.
      if (block.partial && !block.held_instances.empty()) ++stats_.ring_mesh_early[ring];
    }
  }
  for (const u64 key : emptied_) {
    TileBlock* block = tiles_.find_value(key);
    if (block == nullptr) continue;
    recycle(key, std::move(*block));
    tiles_.erase(key);
  }
  stats_.mesh_starved = starved;
  stats_.mesh_starved_left_out = left_out;
  stats_.mesh_starved_peak = std::max(stats_.mesh_starved_peak, starved);
  if (newly != 0) {
    // Which bound bound: the room's clusters (the budget), said with what it holds; and where it is
    // seen (W449): the innermost ring with a refused tile, the nearest one's distance, and the
    // placements of them all that nothing draws.
    const TileMeshStats& held = meshes_.stats();
    ENGINE_LOG_WARN(
        log_world_placements, "the mesh room withholds tiles' meshes",
        log::field("withheld", starved), log::field("newly", newly),
        log::field("nearest_ring", stats_.mesh_starved_ring),
        log::field("nearest_m", stats_.mesh_starved_m), log::field("left_out", left_out),
        log::field("bound", "renderer.meshes.budget_mib"),
        log::field("resident_meshes", held.resident),
        log::field("resident_clusters", held.clusters),
        log::field("room_clusters", meshes_.config().clusters),
        log::field("resident_mib", static_cast<f64>(held.bytes) / (1024.0 * 1024.0)),
        log::field("shelved_meshes", held.shelved),
        log::field("reserved_clusters", held.reserved_clusters),
        log::field("reservations_taken", held.reservations_taken),
        log::field("rebuilds_refused", held.rebuilds_refused),
        log::field("runs_made", held.runs_made), log::field("run_waits", held.run_waits),
        log::field("waiting_host_mib", static_cast<f64>(held.host_bytes) / (1024.0 * 1024.0)));
  }
}

// ---- the job (T131; world.md, "Builds off the frame's thread") ---------------------------------

void PlacementTiles::mark_due(TileBlock& block) noexcept {
  block.due = true;
  block.serial = ++next_serial_;
}

// On a worker of the efficiency pool: each slot's tile, one after another, by the same function a
// build in place calls, and the meshes each handed copied out of its entries' scratch before the
// next tile overwrites it.
void PlacementTiles::run_job(void* data) noexcept {
  Job& job = *static_cast<Job*>(data);
  const PlacementTiles& self = *job.owner;
  for (u32 s = 0; s < job.count; ++s) {
    Job::Slot& slot = job.slots[s];
    Generated& built = slot.built;
    (void)self.generate(tile_of_key(slot.key), slot.ring, ~0u, false, job.stand, job.earlier,
                        slot.instances, slot.tags, slot.forms, built);
    built.stood = job.stood;
    if (built.copies.size() < built.meshes.size()) built.copies.resize(built.meshes.size());
    for (u32 k = 0; k < built.meshes.size(); ++k) {
      const MeshRef ref = built.meshes[k];
      built.copies[k] = self.entries_[ref.entry]->placed.meshes[ref.index];
    }
    built.copied = built.meshes.size();
  }
}

// What the job finished, handed over: each tile still held and still due for the ask the job
// answered is staged, given the job's instances — copied into its own room, so what the world keeps
// resident is the tiles' and not the job's — and installed, as a build in place is. A tile that was
// let go, or asked for again (a ring change, a yield) while the job built it, is not: its next job
// builds it. This is the frame's whole share of a tile's building: a copy and a few table lookups a
// tile, `budget` tiles at most a commit (`collect_ns`).
void PlacementTiles::collect(bool wait) {
  if (job_ == nullptr || !job_->in_flight) return;
  Job& job = *job_;
  if (!job.counter.done()) {
    if (!wait) return;
    build_jobs_->wait(job.counter);
  }
  job.in_flight = false;
  const i64 started = time::monotonic_ns();
  emptied_.clear();
  for (u32 s = 0; s < job.count; ++s) {
    Job::Slot& slot = job.slots[s];
    stats_.worker_ns += slot.built.ns;
    TileBlock* block = tiles_.find_value(slot.key);
    if (block == nullptr || !block->due || block->serial != slot.serial) {
      ++stats_.discarded;
      continue;
    }
    block->due = block->fresh = false;
    if (meshes_.enabled()) stage(*block);
    block->instances.assign(slot.instances.begin(), slot.instances.end());
    block->tags.assign(slot.tags.begin(), slot.tags.end());
    block->forms.assign(slot.forms);
    if (!install(*block, slot.built)) ++stats_.failures;
    // A ring change of forms alone while the job built it (G202): the tile was left due with the
    // serial the job answered, and its forms are rewritten for the ring it is in now.
    if (block->ring != slot.ring) reform(*block, block->ring);
    ++stats_.collected;
    if (holds_nothing(*block)) emptied_.push_back(slot.key);
  }
  for (const u64 key : emptied_) {
    TileBlock* block = tiles_.find_value(key);
    if (block == nullptr) continue;
    recycle(key, std::move(*block));
    tiles_.erase(key);
  }
  job.count = 0;
  job_stand_.reset();  // nothing reads the surface it stood on now
  const i64 dt = time::monotonic_ns() - started;
  stats_.collect_ns += dt;
  stats_.tiles_ns += dt;
  stats_.max_collect_ns = dt > stats_.max_collect_ns ? dt : stats_.max_collect_ns;
}

// The next job: the first `build_budget_` due tiles in the pair budget's order — innermost ring,
// nearest, tile order — each with the ring and the serial it is due with, standing on the surface
// the held tiles stand on now.
void PlacementTiles::start_job() {
  if (job_ == nullptr) {
    job_ = std::make_unique<Job>();
    job_->owner = this;
  }
  Job& job = *job_;
  if (job.in_flight) return;
  ranks_.clear();
  for (u32 i = 0; i < tiles_.size(); ++i) {
    if (!tiles_.value_at(i).due) continue;
    Rank rank;
    rank.ring = tiles_.value_at(i).ring;
    rank.key = tiles_.key_at(i);
    rank.score = ring_ != nullptr ? ring_->score_of(tile_of_key(rank.key)) : 0.0f;
    rank.index = i;
    ranks_.push_back(rank);
  }
  if (ranks_.empty()) return;
  std::sort(ranks_.begin(), ranks_.end(), [](const Rank& a, const Rank& b) {
    if (a.ring != b.ring) return a.ring < b.ring;
    if (a.score != b.score) return a.score < b.score;
    return a.key < b.key;
  });
  const u32 count = build_budget_ < ranks_.size() ? build_budget_ : ranks_.size();
  if (job.slots.size() < count) job.slots.resize(count);
  for (u32 r = 0; r < count; ++r) {
    const TileBlock& block = tiles_.value_at(ranks_[r].index);
    Job::Slot& slot = job.slots[r];
    slot.key = ranks_[r].key;
    slot.ring = block.ring;
    slot.serial = block.serial;
  }
  job.count = count;
  job.stand = stand_sampler();
  job.stood = stand_time_;
  job.in_flight = true;
  job.counter.add(1);
  ++stats_.jobs;
  build_jobs_->schedule(jobs::Pool::Efficiency,
                        jobs::Job{&PlacementTiles::run_job, &job, &job.counter});
}

void PlacementTiles::commit(void* context) {
  ENGINE_STARTUP_STAGE("placements commit");
  auto* self = static_cast<PlacementTiles*>(context);
  self->committed_ = true;
  const i64 due_start = time::monotonic_ns();
  self->build_due();
  // The tiles' meshes, between the builds that name them and the tail that draws them: a whole
  // update waits for every build and admits everything the room has; a budgeted one takes what
  // has finished, within its allowance.
  const i64 meshes_start = time::monotonic_ns();
  self->stats_.due_ns += meshes_start - due_start;
  {
    // The frame record's `world.meshes_ms` less `meshes end commit`, as a stage whose children name
    // its parts (W285; world.md, "What a commit's meshes cost").
    ENGINE_STARTUP_STAGE("placements meshes");
    self->meshes_.begin_commit(self->build_budget_ == 0);
    self->admit_meshes();
  }
  self->stats_.meshes_ns += time::monotonic_ns() - meshes_start;
  self->commit_tail();
  // After the tail is handed on, so nothing the renderer draws names a mesh this lets go.
  const i64 end_start = time::monotonic_ns();
  self->meshes_.end_commit();
  self->stats_.meshes_ns += time::monotonic_ns() - end_start;
}

u32 PlacementTiles::end_update() {
  // Nothing due and nothing of the tiles' meshes outstanding: a tile that waits for a mesh, a
  // build not collected, or a mesh nobody names whose linger a commit counts (W82's reason, for
  // the meshes: a camera that stopped touches no consumer, and its tiles' meshes still arrive).
  const TileMeshStats& meshes = meshes_.stats();
  const bool meshes_due = stats_.mesh_waiting != 0 || meshes.building != 0 || meshes.waiting != 0 ||
                          meshes.lingering != 0;
  // Or a hand-off cell the band reached or left (G205): the eyes moved, and no tile's event says
  // so.
  const i64 cells_start = time::monotonic_ns();
  const bool cells = !committed_ && refresh_cells();
  stats_.cells_ns += time::monotonic_ns() - cells_start;
  if (committed_ || (stats_.pending == 0 && !meshes_due && !cells)) return 0;
  const u64 before = stats_.tiles_built;
  commit(this);
  return static_cast<u32>(stats_.tiles_built - before);
}

void PlacementTiles::commit_tail() {
  PlacementTiles* self = this;
  // Every active tile's instances, in tile order: the map is sorted by key, so a scene streamed to
  // a set of tiles has one tail — one numbering of its pairs — whatever order the tiles came in.
  // The hand-off cells the band reaches now (G205), before the budget is decided over them.
  const i64 cells_start = time::monotonic_ns();
  self->refresh_cells();
  const i64 admit_start = time::monotonic_ns();
  self->stats_.cells_ns += admit_start - cells_start;
  self->admit();
  const i64 tail_start = time::monotonic_ns();
  self->stats_.admit_ns += tail_start - admit_start;
  u32 buildings = 0;
  u32 instances = 0;
  PlacementTilesStats& stats = self->stats_;
  for (u32 r = 0; r < k_max_rings; ++r) {
    stats.ring_tiles[r] = stats.ring_instances[r] = stats.ring_pairs[r] = 0;
    stats.ring_withheld[r] = 0;
  }
  stats.mesh_starved_drawn = 0;
  u32 pending = 0;
  for (u32 i = 0; i < self->tiles_.size(); ++i) {
    const TileBlock& block = self->tiles_.value_at(i);
    const u32 ring = block.ring < k_max_rings ? block.ring : k_max_rings - 1;
    pending += block.due ? 1u : 0u;
    if (block.fresh) continue;  // not built yet: neither drawn nor withheld (W82)
    if (block.withheld) {
      ++stats.ring_withheld[ring];
      continue;
    }
    // Nor one that waits for its meshes and has nothing to draw meanwhile (W449): it was counted
    // as a drawn tile of no instances, which hid it. Refused, it is in `ring_mesh_starved`.
    if (block.waiting && block.held_instances.empty()) continue;
    // What it draws: its last build, or what it held while that build waits for its meshes.
    // (Of its near placements, the cells handed on: G205.)
    const Handoff& set = block.cells();
    const u32 drawn = static_cast<u32>(block.own().size()) + set.in_instances;
    ++stats.ring_tiles[ring];
    if (block.waiting && block.starved) stats.mesh_starved_drawn += drawn;  // refused, and drawn
    stats.ring_instances[ring] += drawn;
    stats.ring_pairs[ring] += block.pairs + set.in_pairs;
    buildings += block.drawn_buildings();
    instances += drawn;
  }
  // **The tiles, not a tail** (W81): a run sink is handed each drawn tile's own instances and
  // version, and nothing is copied — a commit costs its tiles' bookkeeping, and the renderer reads
  // only the tiles whose version it does not hold. Until 2026-10-31 every commit wrote the whole
  // tail and the renderer compared all of it: the v23 forest's flight spent 6.3 s of its 40 s
  // writing it and 2.7 s comparing it (docs/experiments/forest-load-in-2026-10-31.md).
  if (self->run_sink_ != nullptr) {
    // A form change handed at the last commit is the renderer's now (G202), and the runs say what
    // this commit hands; then each drawn tile's version is the one handed.
    for (u32 i = 0; i < self->tiles_.size(); ++i) {
      TileBlock& block = self->tiles_.value_at(i);
      if (!block.reform_handed) continue;
      block.reformed_from = 0;
      block.changed.clear();
      block.reform_handed = false;
    }
    self->make_runs(self->runs_);
    self->tail_stale_ = true;
    for (u32 i = 0; i < self->tiles_.size(); ++i) {
      TileBlock& block = self->tiles_.value_at(i);
      // Its own run was handed: exactly when `make_runs` handed one, which asks `own()` (T215-M2;
      // the test this took itself ignored `fresh`, so `handed` could name a version never handed).
      const bool shown = !block.own().empty();
      block.handed = shown ? block.version : 0;
      block.reform_handed = shown && block.reformed_from != 0;
      if (!shown) {
        block.reformed_from = 0;
        block.changed.clear();
      }
    }
  } else {
    self->write_tail();
  }
  self->stats_.buildings = buildings;
  self->stats_.pending = pending;
  self->stats_.instances = instances;
  self->stats_.pairs = self->tail_pairs_;
  self->stats_.tail_ns += time::monotonic_ns() - tail_start;
  if (self->sink_ == nullptr && self->run_sink_ == nullptr) return;
  std::string error;
  const i64 start = time::monotonic_ns();
  const bool ok =
      self->run_sink_ != nullptr
          ? self->run_sink_(self->run_sink_context_,
                            std::span<const TileRange>(self->runs_.data(), self->runs_.size()),
                            &error)
          : self->sink_(
                self->sink_context_,
                std::span<const renderer::SceneInstance>(self->tail_.data(), self->tail_.size()),
                &error);
  const i64 dt = time::monotonic_ns() - start;
  self->stats_.sink_ns += dt;
  self->stats_.max_sink_ns = dt > self->stats_.max_sink_ns ? dt : self->stats_.max_sink_ns;
  ++self->stats_.handed;
  if (!ok) {
    ++self->stats_.failures;
    ENGINE_LOG_ERROR(log_world_placements, "the renderer refused the placements' instances",
                     log::field("instances", self->stats_.instances),
                     log::field("pairs", self->tail_pairs_), log::field("error", error));
  }
}

}  // namespace engine::world
