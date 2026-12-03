#pragma once

// **An authored terrain** (docs/subsystems/tileset.md): an authored heightfield
// (`engine.terrain.heightfield/1`, a JSON header beside a raw float32 grid), the tile set built
// from it — its finest tiles at the heightfield's spacing with a point of apron, and its far mip
// chain, each level the surface box-filtered over each point's own cell — and the reader that
// answers the renderer's and the collision's tile source (`scene_gen::TileSource`) from it. The
// `tiles` ground provider (`k_ground_provider`) opens a set from a scene's terrain entry.
//
// **Integer millimetres from the build on.** The float32 source becomes whole millimetres once,
// when the set is built (`quantize_heights`: the unit times `vertical_mm_per_unit`, the scale and
// the offset in f64, rounded half up), and everything after is integers: the tiles hold i32
// millimetres, the box filter sums them exactly in i64 and rounds once, and the reader turns a
// millimetre into a float32 metre by one correctly rounded division. So a set is the same bytes on
// every toolchain, and two readers of it the same floats.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/scene_gen/ground_ask.h>
#include <domain/scene_gen/tile_source.h>
#include <domain/tileset/cuts.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <schemas/tileset.h>
#include <span>
#include <string>
#include <string_view>

namespace engine::jobs {
class JobSystem;
}

namespace engine::scene_gen {
class GroundProvider;
}

namespace engine::tileset {

inline constexpr std::string_view k_heightfield_format = "engine.terrain.heightfield";
inline constexpr u32 k_heightfield_version = 1;
inline constexpr std::string_view k_tileset_format = "engine.tileset";
// Bumped whenever a build's output for the same source and options changes, so a set built by an
// older build is never mistaken for this one's. 2 (2026-10-24, roadmap W76): a level is one
// archive (`<spacing_mm>.tiles`) instead of a directory of tile files; every tile's bytes are
// what its file held, so every level's hash is unchanged and the set's moves through its key.
// 3 (2026-11-11, roadmap T90): a far level's archive is `far-<spacing_mm>.tiles`, so one at the
// finest's spacing no longer replaces the finest's file; the records are the bytes they were.
// 4 (2026-11-11, roadmap T105): no far level is built at or below the finest's spacing (the
// finest answers a filter there), so a coarse ground's set holds fewer levels.
inline constexpr u32 k_tileset_version = 4;
// The name the ground provider registers under (scene_gen.md, "The registrar pattern").
inline constexpr std::string_view k_ground_provider = "tiles";
// The file a set's manifest is, in its directory.
inline constexpr std::string_view k_manifest_name = "manifest.json";

inline constexpr u32 k_max_heightfield_side = 65536;
inline constexpr i64 k_max_spacing_mm = 1'000'000;
// A heightfield's origin, and the offset a build moves it by, within 10^9 m of the world's (T198).
inline constexpr i64 k_max_origin_mm = 1'000'000'000'000;

// ---- the source ---------------------------------------------------------------------------------

// An authored heightfield in memory: `width * height` grid units, rows of x in order of z.
struct Heightfield {
  u32 width = 0;
  u32 height = 0;
  i64 spacing_mm = 1000;
  i64 origin_x_mm = 0;
  i64 origin_z_mm = 0;
  f64 vertical_mm_per_unit = 1000.0;
  Vector<f32> data;
};

// Writes `field` as `json_path` (the header) and its grid beside it, `<stem>.f32`, with the grid's
// hash in the header. False, with a sentence, for a field that is not one or a file not written.
bool write_heightfield(const std::string& json_path, const Heightfield& field, std::string& error);
// Reads a header and its grid, checking the format, the sizes, the spacing, the origin's alignment
// and the grid's hash. `source_hash` is `hash_bytes` over the header's bytes as read — which hold
// the grid's hash — the key every build of it starts from.
bool read_heightfield(const std::string& json_path, Heightfield& out, u64& source_hash,
                      std::string& error);

// The analytic shapes `engine-content terrain-synth` writes, for tests and for a person who wants a
// terrain without a DEM. Polynomials and integer hashes only (no libm), so a seed is the same grid
// on every toolchain.
// `torrent` (W130; channels.md, "How whole a stream is drawn") is the one shape laid in metres
// from the grid's centre rather than over its half-side: a steep valley whose floor carries steps
// and the scour pits at their feet, the ground a step-pool reach is judged on.
enum class SynthKind : u8 { ridge, basin, steps, flat, mountain, torrent };
bool parse_synth_kind(std::string_view name, SynthKind& out) noexcept;
// `size` points a side, `spacing_mm` apart, point (0, 0) at the origin given, metres (units of
// 1000 mm). A non-zero `seed` adds a quarter-metre of seeded roughness.
Heightfield synth_heightfield(SynthKind kind, u32 size, i64 spacing_mm, u64 seed = 0,
                              i64 origin_x_mm = 0, i64 origin_z_mm = 0);

// ---- the build ----------------------------------------------------------------------------------

struct BuildOptions {
  // Points a tile side less one: a tile file holds `cells + 3` points a side.
  u32 cells = 64;
  // The far levels a renderer will ask (renderer.md, "Ground to the horizon"): the first far
  // level's spacing is `far_ratio` times the outermost ring's, and each one after doubles it. A
  // level at or below the heightfield's own spacing is not built (T105): the finest answers it.
  i64 ring_spacing_mm = 2000;
  u32 far_ratio = 4;
  u32 far_levels = 6;
  // Applied to every height before it becomes whole millimetres; the offset moves the grid's
  // origin (x, z: whole spacings) and adds to every height (y).
  f64 vertical_scale = 1.0;
  i64 offset_x_mm = 0;
  i64 offset_y_mm = 0;
  i64 offset_z_mm = 0;
  // **Ground edits** (cuts.h; W89, W98): channels cut into the ground and edits that raise it,
  // written into every level whose spacing is finer than an edit's width, after the level's own
  // heights are made, so the far chain is filtered from the ground as it was and keeps it. Part of
  // the key only when there are some.
  TerrainEdits edits;
};

// The chain's spacings, finest first. False, with a sentence, for options with no chain to build.
bool chain_spacings(const BuildOptions& options, Vector<i64>& out, std::string* error = nullptr);
// The build key: the source's hash, every option and `k_tileset_version`.
u64 tileset_key(u64 source_hash, const BuildOptions& options) noexcept;
// "<ddc>/tilesets/<key as 16 lower-case hex digits>": where a set built into the cache lives.
std::string tileset_cache_dir(std::string_view ddc, u64 key);

// The source's heights as whole millimetres after the options' scale and offset, rows of x in
// order of z: what the finest level holds. False, with a sentence naming the point, for a height
// that is not finite or does not fit an i32 millimetre (2,147 km).
bool quantize_heights(const Heightfield& field, const BuildOptions& options, Vector<i32>& out,
                      std::string& error);

struct BuildResult {
  std::string manifest;  // the manifest's path
  u64 key = 0;
  bool hit = false;  // the set was already there: nothing was written
  u32 levels = 0;
  u32 tiles = 0;
  u64 bytes = 0;          // of the level archives written (or, on a hit, recorded)
  u64 hash = 0;           // every level's hash combined
  u64 edited_points = 0;  // points the edits changed, over every level (0 on a hit)
};

// Builds `field` (whose header hashed to `source_hash`) into `dir`: one archive a level
// (`level_archive`) and `manifest.json` written last, so a set whose manifest is there is whole.
bool build_tileset(const Heightfield& field, u64 source_hash, std::string_view source_name,
                   const BuildOptions& options, const std::string& dir, BuildResult& out,
                   std::string& error);

// **The content step as a library call**: reads `heightfield_json`, and builds its set into `dir`
// — or, with `dir` empty, into the derived-data cache under `ddc` at `tileset_cache_dir` — unless
// the manifest there already records this build's key (a hit; `force` builds anyway).
bool ensure_tileset(const std::string& heightfield_json, const BuildOptions& options,
                    const std::string& dir, const std::string& ddc, bool force, BuildResult& out,
                    std::string& error);

// ---- the reader ---------------------------------------------------------------------------------

// **A built tile set, read back** (docs/subsystems/tileset.md, "The reader"). Tiles are read on
// first ask and retained within a bounded cache. **The reader never holds its lock across work**
// ("The reader's lock"): a request pins the tiles it reads — a resident one with no lock at all,
// through the cache's hints (T128), else under a short lock on the cache's index — and evaluates
// from them with no lock, a tile not resident is read from disk outside the lock
// with an in-flight marker so two callers never read it twice, and an entry a request pins is never
// evicted. **A window's misses are one batch** ("Reading a level"): claimed together and read from
// the level's archive with up to `ReadOptions::depth` range reads in flight. Not movable:
// `source()` points at it. Open/reopen is exclusive with all requests.
class TileSet {
 public:
  // How misses are read (tileset.md, "Reading a level"): `depth` range reads in flight at once
  // (`io::read_queued`), records adjacent in the archive coalesced into runs of up to `run_bytes`
  // (0: every record its own read), and `unbuffered` the archives read past the OS's cache
  // (sector-aligned, through a staging ring) — for a cold measurement, and the provider's
  // `tileset.unbuffered`. The provider fills them from `tileset.read_depth`, `tileset.read_run_kib`
  // and `tileset.unbuffered`.
  struct ReadOptions {
    u32 depth = 32;
    u64 run_bytes = 256 * 1024;
    bool unbuffered = false;
  };
  // Tile payload budget; cache indices are bounded by the same number of tiles. Revisited
  // tiles may be read again after eviction. The index holds at most 2^26 entries even with a
  // larger budget; this limits cache metadata, not source extent. The provider uses
  // tileset.cache_mib.
  // (Two constructors rather than a defaulted `ReadOptions` argument: a nested struct's member
  // initializers are not usable in a default argument inside its enclosing class, which Clang
  // refuses and MSVC accepts.)
  explicit TileSet(u64 cache_bytes = 64ull * 1024 * 1024);
  TileSet(u64 cache_bytes, ReadOptions read);
  const ReadOptions& read_options() const noexcept { return read_; }
  ~TileSet();
  TileSet(const TileSet&) = delete;
  TileSet& operator=(const TileSet&) = delete;

  // Opens `manifest_path`: its format, version and levels checked, no tile read yet.
  bool open(const std::string& manifest_path, std::string& error);
  bool is_open() const noexcept { return !levels_.empty(); }
  const TileSetManifest& manifest() const noexcept { return manifest_; }

  // **The set as a tile source**: at `filter_mm` 0, the ground at each point of any spacing — the
  // finest's own points where the spacing is a multiple of its own, its bilinear surface between
  // them; at a filter, the chain level of that spacing, point for point, at or below the finest's
  // spacing the finest as at no filter (no level is built there, T105), and **a coarser filter
  // it was not built with is refused** (false). Past the data the edge's heights are held: flat
  // beyond it, at every level. No time: every time is the one surface.
  scene_gen::TileSource source() const noexcept;
  bool heights(i64 spacing_mm, i64 filter_mm, i32 i0, i32 j0, u32 nx, u32 nz, u32 block_begin,
               u32 block_end, std::span<f32> out) const noexcept;
  // Whether a lattice of `spacing_mm` filtered to it is answered: one of the chain's levels, or
  // any spacing at or below the finest's, which the finest answers (T105).
  bool has_filter(i64 spacing_mm) const noexcept;

  // **The ground at a point in whole millimetres**: the finest heights' bilinear surface, the edge
  // held past them — what placement and a camera key stand on. `point_mm` is the millimetres, in
  // f64; `height_mm` the float32 metres, one division of it.
  f64 point_mm(i64 x_mm, i64 z_mm) const noexcept;
  f32 height_mm(i64 x_mm, i64 z_mm) const noexcept;
  // **The same surface over a window, as one request** (T128): `out[z * nx + x]` is
  // `point_mm((i0 + x) * spacing_mm, (j0 + z) * spacing_mm)` to the bit, its tiles' misses read
  // as one batch first and pinned once for the window — what a caller that asks every point of a
  // patch (the mask level's cook) asks instead of a point at a time. NaN where `point_mm` is.
  // False only for a set not open, a spacing under 1 or an `out` not `nx * nz`.
  bool surface_mm(i64 spacing_mm, i64 i0, i64 j0, u32 nx, u32 nz,
                  std::span<f64> out) const noexcept;

  // **Reading ahead, as one batch**: the tiles of level `level` (the manifest's order, the finest
  // first) in the rectangle [tx0, tx1] × [tz0, tz1], or the whole level in file order — the shape
  // of a load that will stand a region's placements on the ground — that are not resident, read
  // with one queue of range reads, as many as the cache has room for. Returns the tiles read. A
  // window (`heights`) does this itself for the tiles it reads.
  u32 prefetch(u32 level, i32 tx0, i32 tz0, i32 tx1, i32 tz1) const noexcept;
  u32 prefetch_level(u32 level) const noexcept;

  // ---- reading ahead off the asking thread (W235; tileset.md, "Reading ahead of a walker") ----
  // **A region kept resident**: slot `slot`'s finest tiles within `radius_mm` of (x_mm, z_mm), at
  // most `k_hold_side` a side round the centre's tile, read on the set's own thread and **pinned**
  // there, so the cache's FIFO cannot evict them under a caller that keeps asking them, until the
  // slot moves off them or is let go (a radius under 0). Posting reads nothing, waits for no read
  // and allocates nothing (it is a frame's call; the thread starts on the first post). A slot's
  // region is at most `k_hold_side` tiles a side; the slots together hold at most a quarter of the
  // cache, the tiles nearest each centre first. The stand-in level (`point_mm_seen`) is pinned
  // beside them, on that function's first call only, in at most another quarter: at most half.
  static constexpr u32 k_hold_slots = 4;
  static constexpr u32 k_hold_side = 9;
  void hold(u32 slot, i64 x_mm, i64 z_mm, i64 radius_mm) const noexcept;
  // **The tiles a game asked for, held by tile** (W235; tileset.md, "A game's actors far apart"):
  // the finest tiles the points' bilinear surfaces read, nearest (`near_x_mm`, `near_z_mm`) first,
  // at most `max_bytes` of payload, `k_hold_asked` tiles and a quarter of the cache, read and
  // pinned on the set's own thread beside the slots' regions until the next post replaces them (an
  // empty span lets them go). One box round actors kilometres apart held the middle of nowhere; a
  // tile each holds where they stand. Posting reads nothing and allocates nothing; with the slots'
  // quarter and the stand-in's, the set pins at most three quarters of its cache.
  struct Point {
    i64 x_mm = 0;
    i64 z_mm = 0;
  };
  static constexpr u32 k_hold_asked = 4096;
  void hold_asked(std::span<const Point> points, i64 near_x_mm, i64 near_z_mm,
                  u64 max_bytes) const noexcept;
  // **Whether a region's ground is here** (W239; tileset.md, "A jump waits for its ground"): every
  // finest tile `hold` would name for the region (the same `k_hold_side` cap) resident now, by the
  // cache's hints alone — no lock, no read, no wait, nothing pinned; true for a radius under 0. A
  // hint can be stale either way, so it is a question about timing that no answer may depend on:
  // a jump asks it to choose the tick it lands at, and records the tick.
  bool resident(i64 x_mm, i64 z_mm, i64 radius_mm) const noexcept;
  // Returns once every region posted so far is read and pinned: a test's stand-in for the time a
  // frame gives the thread. At once when nothing was ever posted, and at once while paused.
  void settle() const noexcept;
  // **The thread parked, for a test** (tileset.md, "A jump waits for its ground"): while paused the
  // set's own thread starts on no post, and `pause_ahead(true)` returns only once it is parked (a
  // pass it had begun is finished first). A case that parks it while a frame's ticks run and lets
  // it `settle` between frames gives the read-ahead exactly the time it means to, so how many
  // ticks a wait lasts is the case's and not which thread the machine ran first. Nothing but a
  // test calls it; a set is made unpaused.
  void pause_ahead(bool paused) const noexcept;
  struct HoldStats {
    u32 tiles = 0;          // finest tiles the slots pin now
    u64 bytes = 0;          // their payload and the stand-in's
    u64 reads = 0;          // tiles the thread has read, over the set's life
    u32 standin_tiles = 0;  // the stand-in level's tiles, pinned whole (0: no stand-in)
    u32 asked_tiles = 0;    // of `tiles`, those a game's asks hold (`hold_asked`)
    i64 standin_spacing_mm = 0;
  };
  HoldStats hold_stats() const noexcept;

  // **Resident answers only** (W235): while one lives, the constructing thread's requests on every
  // set read nothing and wait for no other caller's read: a tile not resident fails the request
  // (`heights` false, a point NaN) and counts in `ReaderStats::unread`. For a question whose answer
  // is only seen, asked on a thread that must not stall.
  class ResidentOnly {
   public:
    ResidentOnly() noexcept;
    ~ResidentOnly();
    ResidentOnly(const ResidentOnly&) = delete;
    ResidentOnly& operator=(const ResidentOnly&) = delete;
  };
  // **A point for what is only seen** (W235; tileset.md, "What may be answered approximately"):
  // the exact surface (`point_mm`) where its finest tiles are resident; else the stand-in level's
  // bilinear surface — the first far level, box-filtered, pinned whole by the read-ahead thread —
  // where there is one; else NaN and `none`. Reads nothing and waits for nothing. The first call
  // asks the thread to pin the stand-in (and answers `none` or `exact` until it has): a set nobody
  // asks this of pins no stand-in.
  enum class Seen : u8 { none, standin, exact };
  Seen point_mm_seen(i64 x_mm, i64 z_mm, f64& out) const noexcept;

  // Tiles read so far, and reads that failed (a tile missing or not the manifest's).
  u32 reads() const noexcept { return reads_.load(std::memory_order_relaxed); }
  u32 failures() const noexcept { return failures_.load(std::memory_order_relaxed); }
  struct CacheStats {
    u64 budget_bytes = 0;
    u64 resident_bytes = 0;
    u32 tiles = 0;
    u32 evictions = 0;
  };
  CacheStats cache_stats() const noexcept;

  // **What the reader's requests cost, and who waited** (tileset.md, "The reader's lock"): the
  // reader's lock taken (`locks`), the nanoseconds callers waited for it and held it, the most of
  // each once, tiles found resident (`hits`) and read from disk (`misses`) with the bytes and the
  // nanoseconds the reads took, and the waits for another caller's read of the same tile
  // (`load_waits`). `reader_stats` is this set's over every thread; `thread_reader_stats` the
  // calling thread's over every set, so a frame's thread can tell its own waits from the workers'.
  // Counters only: nothing a request answers depends on them.
  struct ReaderStats {
    u64 locks = 0;
    u64 lock_wait_ns = 0;
    u64 max_lock_wait_ns = 0;
    u64 lock_hold_ns = 0;
    u64 max_lock_hold_ns = 0;
    u64 hits = 0;
    u64 misses = 0;
    u64 io_bytes = 0;
    u64 io_ns = 0;
    u64 load_waits = 0;
    u64 load_wait_ns = 0;
    // Batches of misses read together (a window's, a prefetch's), the tiles they read, the runs
    // of adjacent records they read them in, and the deepest a batch's queue was.
    u64 batches = 0;
    u64 batch_tiles = 0;
    u64 runs = 0;
    u64 most_in_flight = 0;
    // Tiles a request under `ResidentOnly` did not read because they were not resident (W235).
    u64 unread = 0;
    // Of `hits`, the tiles answered by another caller's read this request waited for (W235): a
    // tile a request reaches is exactly one of resident (`hits - waited_hits`), read here
    // (`misses`), or waited for (`waited_hits`). `load_waits` counts the waits themselves.
    u64 waited_hits = 0;
    // **Whose reads** (W235; tileset.md, "Whose reads are on the frame's thread"): of `misses`,
    // those read under each `scene_gen::GroundAsk` tag (index `none` the untagged), and those of a
    // level other than the finest.
    u64 asked[scene_gen::k_ground_asks] = {};
    u64 far_misses = 0;
  };
  ReaderStats reader_stats() const noexcept;
  // `take_max`: the thread's maxima start again after this read, so a caller reads them per frame.
  static ReaderStats thread_reader_stats(bool take_max = false) noexcept;
  // This set's misses read under any tag but `none`, over every thread: cheap enough to read round
  // each of a walker's asks, so it can say which set its thread read.
  u64 asked_misses() const noexcept;

  struct Level;
  struct Counters;

 private:
  struct Pins;
  struct Batch;
  static constexpr u32 k_no_slot = ~u32{0};
  const i32* tile(const Level& level, i32 tx, i32 tz, Pins& pins) const noexcept;
  f64 value(const Level& level, i64 i, i64 j, Pins& pins) const noexcept;
  f64 point_mm_pinned(i64 x_mm, i64 z_mm, Pins& pins) const noexcept;
  void unpin(Pins& pins) const noexcept;  // takes no lock (T128)
  // Whether a hint names (tx, tz) resident, with no lock and no pin: what a window's batch skips
  // before it takes the lock to claim its misses. A guess that can be stale either way; a tile it
  // wrongly calls resident is read alone when it is asked.
  bool hinted(const Level& level, i32 tx, i32 tz) const noexcept;
  u32 claim_locked(const Level& level, i32 tx, i32 tz, Pins* pins) const noexcept;
  // Claims and reads, as one batch, the tiles of `keys` (archive keys, ascending) that are neither
  // resident nor being read, at most `limit`; returns the tiles read.
  u32 fetch(const Level& level, std::span<const u64> keys, u32 limit) const noexcept;
  static void landed(void* context, u32 first, u32 count) noexcept;
  bool valid_record(const i32* record, const Level& level, i32 tx, i32 tz) const noexcept;
  u32 record_words() const noexcept;
  // The read-ahead thread (`hold`): its loop, a resident tile pinned for it (reading it first when
  // it is not), and the stand-in level pinned whole.
  struct Ahead;
  void ahead_run() const noexcept;
  void* pin_held(const Level& level, i32 tx, i32 tz) const noexcept;
  void pin_standin() const noexcept;
  void stop_ahead() const noexcept;

  struct Cache;
  std::unique_ptr<Cache> cache_;
  u64 cache_bytes_;
  ReadOptions read_;

  TileSetManifest manifest_;
  std::string dir_;
  Vector<std::unique_ptr<Level>> levels_;
  mutable std::mutex mutex_;
  std::unique_ptr<Counters> counters_;
  mutable std::atomic<u32> reads_{0};
  mutable std::atomic<u32> failures_{0};
  // Last, so it is destroyed first: its thread is joined before the cache it pins goes.
  std::unique_ptr<Ahead> ahead_;
};

// A level's archive inside a set's directory: the finest's (filter 0) "<spacing_mm>.tiles", a far
// level's "far-<spacing_mm>.tiles", so a level's file says what it is (T90; tileset.md, "Two
// levels at one spacing"). Since T105 no far level is built at the finest's spacing, so the two
// names no longer meet.
std::string level_archive(i64 spacing_mm, i64 filter_mm);

// **The set behind a `tiles` ground** (the capability's typed accessor, scene_gen.md): null for a
// ground another provider made. For capability-specific inspection; ordinary consumers use
// `provider.tiles()`, which returns the same native source with its refusal contract.
const TileSet* tile_set_of(const scene_gen::GroundProvider& provider) noexcept;
// The set behind a tile source (`TileSet::source()`), or null for a source another made: how a host
// that holds only the renderer's source reads that set's `reader_stats`.
const TileSet* tile_set_of(const scene_gen::TileSource& source) noexcept;

}  // namespace engine::tileset
