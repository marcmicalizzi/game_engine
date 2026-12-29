#pragma once

// What a flythrough benchmark records and how it is summarized (docs/plan/09-testing-profiling.md
// §9.4, docs/subsystems/renderer.md "Scenes, camera paths and flythroughs"). Both hosts fly a
// camera path the same way — engine-view `--camera-path --benchmark` and `render.benchmark` with
// a `camera_path` — and both turn `Stats::last` into the same `engine.scene.FrameRecord`s and the
// same percentiles, so a number from either names the same thing.
//
// **Per frame, then per path.** A run flies the path `repeats` times. Each frame's cost is the
// median of its repeats — which takes out a one-off hiccup without hiding a frame that is always
// slow — and the path is then summarized by the median, p95 and p99 of those per-frame figures:
// the median says what the scene costs, the tails say what its worst stretch costs, and a
// flythrough exists to find the worst stretch.
//
// **The census is a second pass, on purpose.** Visible pairs by DAG level and by mesh need the
// frame's visible list, and the renderer never reads a buffer back inside a frame. Reading it
// between frames would put a wait in the timed loop and let the clocks fall, so the census flies
// the path again with a fresh renderer, one frame at a time, reading each list back — and
// compares its visible pairs with the timed pass's, frame by frame, which is also a determinism
// check.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/device.h>
#include <systems/renderer/camera_path.h>
#include <systems/renderer/coverage_census.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/motion_census.h>
#include <systems/renderer/reach_census.h>
#include <systems/renderer/reach_rays.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>

#include <schemas/scene.h>
#include <span>
#include <string>

namespace engine::renderer {

// The frame `stats` describes, as the benchmark's JSON line has it. `cpu_ms`, `frame_ms` and
// `ticks` are left at zero for the caller: they are measured around the renderer by whoever runs
// the frame loop (`fly_camera_path` below, engine-view's interactive loop), which the renderer
// does not see.
//
// **The measurement rule is here** (ADR-0064; renderer.md, "Sampling over time: the measurement
// rule"): the record carries `stats.reconstruction` as its `reconstruction` block, and its times
// are its `gpu_ms` only when that is a native measurement (`Reconstruction::native`); otherwise
// they are under `reconstructed` and `gpu_ms` is null. `summarize_frames` holds a summary to the
// same rule over its records: one record that was not native and the summary has no `gpu_ms`.
//
// **The zones' names, once a file** (R289, `scene::FrameZones`;
// docs/experiments/frame-waits-on-the-card.md, "17. The zones on every record"). With zones in
// `stats` (`renderer.frame.zones`) the record carries each as an index into its file's table of
// names, the gap from the end of the zone before it to its start (`scene::FrameZones` has the rule
// a reader sums by) and a length, in whole nanoseconds, and lists in `zones_ns.added` the names it
// is the first of its file to use. `zone_names` is that file's table, kept by whoever writes the
// file: a flight keeps one (`fly_camera_path`), a window session another. With none, the record
// keeps a table of its own and lists every name it uses, so it reads alone.
class ZoneNames;
scene::FrameRecord frame_record(const FrameStats& stats, u32 repeat, u32 frame, f64 time,
                                ZoneNames* zone_names = nullptr);

// **A frame's memory sample beside its record** (R550; renderer.md, "What the card's memory does at
// a step"): the record's place in the records, and the sample of the few frames that took one.
struct RtMemoryLine {
  u32 record = 0;
  scene::FrameRtMemory sample;
};
scene::FrameRtMemory frame_rt_memory(const RtMemorySample& sample);
// Appends to `text` the record as a benchmark's line has it, without the newline: `record`'s own
// JSON, and with a sample the key `rt_memory` among its keys. With none, the record's JSON alone.
void append_record_line(const scene::FrameRecord& record, const scene::FrameRtMemory* sample,
                        std::string& text);

// A file's table of zone names (above): at most `k_max_zone_names`, each a copy, so the table may
// outlive the renderer whose timer named them. The table grows in the records' order, so a file's
// records are written in the order `frame_record` built them, every one of them, or a reader meets
// an index before the name it stands for.
inline constexpr u32 k_max_zone_names = 256;
class ZoneNames {
 public:
  ZoneNames() = default;
  // `zone_name`'s index, `place` being the zone's place in its frame: a name not yet in the table
  // is appended to it and to `added`. False, and nothing appended, when the table is full.
  bool index(const char* zone_name, u32 place, u8& out, Vector<std::string>& added);
  u32 size() const noexcept { return names_.size(); }
  const std::string& name(u32 i) const noexcept { return names_[i]; }
  // True the first time it is asked for a table, so a file's first dropped zone is logged once.
  bool first_drop() noexcept;

 private:
  // The index the zone at each place of the last frame had: a frame's zones are mostly the last
  // frame's in the same order, so a lookup is one comparison where it can be.
  static constexpr u32 k_hints = 256;
  Vector<std::string> names_;
  u8 hints_[k_hints] = {};
  bool dropped_ = false;
};

// The block a record and a summary carry for `state`.
scene::Reconstruction reconstruction_block(const Reconstruction& state);
// A record's times wherever it carries them: `gpu_ms`, or `reconstructed.gpu_ms`; null for neither.
// For a reader that prints or compares a figure knowing which it is; a cost reader takes `gpu_ms`.
const scene::PassMs* record_pass_ms(const scene::FrameRecord& record) noexcept;
// The same rule for a summary line a host writes by hand (engine-view's plain summary): `open` goes
// where `"gpu_ms":` stood and `close` after the times' closing brace. Native, `open` is the
// `reconstruction` block and `"gpu_ms":`; otherwise the block, `"gpu_ms":null` and
// `"reconstructed":{"gpu_ms":`, with `close` the brace that ends it.
struct MeasurementKeys {
  std::string open;
  const char* close = "";
};
MeasurementKeys measurement_keys(const Reconstruction& state);

// **Every millisecond of a frame** (R130, roadmap T71 part 3; `scene::FrameSections`): what a
// frame loop measured around one frame, in its order, on `time::monotonic_ns`'s clock. `start` is
// the loop iteration's start, `end` when the last measured part returned, `next_start` the next
// iteration's start; the parts are the loop's own spans in milliseconds, zero for a part the loop
// does not have (a flight has no acquire, ticks or present). `begin_call_ms` is the whole
// `begin_frame` call, which the renderer's own `FrameCpu::wait_ms` (`slot_wait_ms`) splits into the
// slot's wait and the rest, and `resize_ms` is inside the rest. The loop's tail is
// `next_start - end`, and `other_ms` what the parts leave of the wall time.
struct FrameSpans {
  i64 start = 0;
  i64 end = 0;
  i64 next_start = 0;
  f64 host_ms = 0.0;
  f64 begin_call_ms = 0.0;
  f64 slot_wait_ms = 0.0;
  f64 resize_ms = 0.0;
  f64 fold_ms = 0.0;
  f64 acquire_ms = 0.0;
  f64 ticks_ms = 0.0;
  f64 submit_ms = 0.0;
  f64 after_ms = 0.0;
  f64 present_ms = 0.0;
  // The frame's thread's own CPU time from `start` to `next_start` (W155;
  // `profiling::thread_cpu_ns`), negative when the loop did not measure it.
  f64 thread_cpu_ms = -1.0;
  // Of the tail, what a window's present path held before the next frame started: the pacer's
  // wait and the frame-rate ceiling's yield (T212; `FrameSections::pace_ms`). Zero offscreen.
  f64 pace_ms = 0.0;
};
scene::FrameSections frame_sections(const FrameSpans& spans);
// The run's ray tracing chain into the summary's `rt` block, all but the per-frame percentiles
// `summarize_frames` fills.
void summarize_rt(const RtStats& stats, scene::FlythroughRt& out);
// The GPU timer's room and the most a frame opened and lost (T448): the summary's `timer` block,
// and engine-view's report's.
scene::FlythroughTimer timer_block(const TimerStats& stats);
// What the renderer's own stats say of the run, its `rt` and `timer` blocks; both hosts call it
// after the flight so the numbers are the run's.
void summarize_stats(const Stats& stats, scene::FlythroughSummary& out);
// The scene's textures into the summary's `textures` block: distinct textures built and decoded,
// the images that shared another mesh's upload, and the bytes uploaded and saved
// (docs/subsystems/renderer.md, "One upload per distinct image").
void summarize_textures(const GpuScene& scene, scene::FlythroughTextures& out);
// What the scene's geometry holds, streamed or whole, into the summary's `geometry` block (W202;
// docs/subsystems/renderer.md, "What a streamed scene holds, counted"). Called once, after the run:
// it walks the scene's clusters and pages and reads buffer sizes, so no frame does anything for it.
void summarize_geometry(const GpuScene& scene, const GeometryStreamer& streamer,
                        scene::FlythroughGeometry& out);

// One submission of a flight, as the hook before it sees it (`FlightOptions::before_frame`).
struct FlightStep {
  u32 repeat = 0;
  u32 frame = 0;          // the path frame; a warm-up's is 0 and the drain's the last
  u32 warmup = ~0u;       // its place in its repeat's warm-up, or ~0 for a path frame or the drain
  bool recorded = false;  // a path frame whose numbers the flight records
  Camera camera;          // the camera the frame is drawn from
  // With `FlightOptions::measure_world`: the frame record's `world` (W82), whose parts the hook
  // fills — the world's update, the ground's frame — and whose `total_ms` and `other_ms` the flight
  // fills from the hook's own wall time. Null otherwise.
  scene::FrameWorld* world = nullptr;
};
// Called before every submission, warm-ups and the drain included, between two frames: where a
// host that changes the scene as the camera moves — a streamed world (docs/subsystems/world.md) —
// does it. False stops the flight with `error`.
using FlightHook = bool (*)(void* context, const FlightStep& step, std::string* error);

// **What the frame loop allocated is counted, and a measurement is not the frame loop.** A flight
// counts the engine allocations and device buffers its thread makes in each frame's host turn,
// `begin_frame` and `submit_frame` (`FrameRecord::allocations`, `buffers`; docs/subsystems/
// renderer.md, "The frame loop allocates nothing"). A host whose hook also *records* the frame for
// the benchmark — a time-lapse's state for the record, a world log's line — holds one of these
// round that recording, and what it allocates is left out of the count: the record exists because
// somebody is measuring, and a game's frame does not make it. On any thread, nested or not, flying
// or not; outside a flight it changes nothing anybody reads.
class FlightBookkeeping {
 public:
  FlightBookkeeping() noexcept;
  ~FlightBookkeeping();
  FlightBookkeeping(const FlightBookkeeping&) = delete;
  FlightBookkeeping& operator=(const FlightBookkeeping&) = delete;

  // What every scope on this thread has left out since the thread started: allocations and
  // buffers. `fly_camera_path` subtracts the change across a frame from that frame's count.
  static u64 allocations_left_out() noexcept;
  static u64 buffers_left_out() noexcept;

 private:
  u64 allocations_ = 0;
  u64 buffers_ = 0;
  bool outermost_ = false;
};

// How a timed flight is flown. `frames` of 0 is the path's own frame count; any other count
// resamples it. `frames_in_flight` must be the renderer's (`SceneRenderer::Desc`), because that
// many frames are drawn after the last one so that its numbers come back.
struct FlightOptions {
  FlightHook before_frame = nullptr;
  void* before_frame_context = nullptr;
  // **The water at the eye** (W370; water_eye.h), asked at every frame's camera, warm-ups and the
  // drain included, into `FrameDesc::eye_water`. Null: every eye is dry, as before it. It must not
  // allocate: it runs inside the frame the flight counts.
  EyeWater (*eye_water)(void* context, WorldPos eye) = nullptr;
  void* eye_water_context = nullptr;
  // Each record carries `world`: the hook's wall time as `total_ms`, split by the parts the hook
  // names in `FlightStep::world` and the rest as `other_ms` (W82). A flight's `cpu_ms` stays the
  // renderer's own; the hook's turn is in `frame_ms`, and now named beside it.
  bool measure_world = false;
  u32 frames = 0;
  u32 repeats = 1;
  u32 warmup = 0;  // frames at the path's first camera before every repeat
  // And at least this much wall time of them. A frame count alone cannot warm a fast card: 240
  // frames of a 0.1 ms scene is 24 ms of work, which leaves the clocks where idle left them, and
  // the first frames of the path are then measured on a card still coming up (E1 on Pascal found
  // the same frames reading 1.55, 0.77 and 0.71 ms back to back for exactly that reason).
  f64 warmup_seconds = 0.0;
  u32 frames_in_flight = 2;
  // **The flight's clocks** (clocks.h; renderer.md, "One world clock, and the day's length"). A
  // frame is a sixtieth of a real second, the frame index's clock, so path frame f's sky stands
  // `sky_start_s + sun_rate * f / 60` game seconds past the scene's epoch (`FrameDesc::sky_time_s`)
  // — the hour engine-view's plain offscreen run lights frame f with — and its water, fires and
  // trees `world_rate * f / 60` world seconds in; every repeat, and every warm-up frame (at the
  // path's first camera), alike. `sun_rate` is game seconds of the sky's day per real second
  // (lighting.h, "The sun's day"), `sky_start_s` the `--time-of-day` offset from the epoch.
  f64 sun_rate = 0.0;
  f64 world_rate = 1.0;
  f64 sky_start_s = 0.0;
};

struct Flight {
  u32 frames = 0;                      // path frames flown per repeat
  Vector<scene::FrameRecord> records;  // one per path frame per repeat, in fold order
  f64 seconds = 0.0;                   // wall time of the path frames, all repeats
  u64 submitted = 0;                   // every frame submitted, warm-ups and the drain included
  // One per repeat: its recorded frames on the wall clock (T257, `scene::MeasuredWindow`), what a
  // sampler beside the flight reduces over so the load, the warm-up and the drain stay out.
  Vector<scene::MeasuredWindow> windows;
  Vector<RtMemoryLine> rt_memory;  // in the records' order; empty with the sample off (R550)
};

// The timed pass: `repeats` flights of `path`, each after `warmup` frames at its first camera,
// with the renderer's frames kept in flight and each frame's numbers read out of `Stats::last`
// when its slot comes around. The renderer's statistics are reset first. A frame's `frame_index`
// is its path frame, so a frame and its repeats are lit alike. False with `error` when a frame
// could not be recorded.
bool fly_camera_path(SceneRenderer& renderer, const CameraPath& path, const FlightOptions& options,
                     Flight& out, std::string* error = nullptr);

// Median, p95, p99, max and mean of `values`, with linear interpolation between the closest
// ranks. Zeros for an empty span.
scene::Percentiles percentiles(std::span<const f64> values);

// The summary's statistics over a run's records: every frame of `frames` has one record per
// repeat, in any order. Fills `gpu_ms`, `visible_pairs`, `deterministic`, `mismatched_frames`,
// the streaming totals, and one `markers` entry per marker of `path` (mapped onto `frames` when
// the run resampled the path). Records past `frames` or `repeats` are ignored.
void summarize_frames(std::span<const scene::FrameRecord> records, u32 frames, u32 repeats,
                      const CameraPath& path, scene::FlythroughSummary& out);

// **A run's frames by their own intervals, the slowest named** (T137; apps.md, "The summary's slow
// frames"). A record's `sections.wall_ms` is its frame's own loop iteration and every part of the
// record is a part of it; `frame_ms` is the interval *before* the frame, and reading a long one
// against its own record's parts is how the forest walk's 32 stalls came to be called time "no
// section names" for a batch — each was named, `world.ground_ms`, in the record before.
// `summarize_frames` calls `summarize_slow` with `k_slow_frame_ms`: the counts over 33, 50 and
// 100 ms, the percentiles to p99.9, and the `k_slow_frames_named` slowest frames over the limit,
// each with `slowest_span`'s answer — the largest part at each step down the record's sections,
// `world` and `cpu` blocks while one part holds at least half of the one above it
// (`host.ground.wait`, `host.update.handover.write`, `submit.tables`, `slot_wait`). It reads the
// records after the run, so it costs a frame nothing.
inline constexpr f64 k_slow_frame_ms = 50.0;
inline constexpr u32 k_slow_frames_named = 32;
scene::SlowFrame slowest_span(const scene::FrameRecord& record);
void summarize_slow(std::span<const scene::FrameRecord> records, f64 limit_ms,
                    scene::FlythroughSummary& out);

// **The frames that waited for the ground** (W248; tileset.md, "An offscreen replay's long frames
// (F38)"): every record whose `terrain.wait_ms` passed `threshold_ms`, each repeat's first frame
// included, counted and summed into `out.ground_waits` (`steps` and `source` left for the host to
// say); null when no record carries a `terrain` block. `summarize_frames` calls it with
// `k_ground_wait_frame_ms`: a frame that stood still a millisecond for the ground's workers waited
// where a window's would not have. The forest's replay of 2026-12-01 was read for its frame times
// for a day before anyone read its 1,384 such frames, 217 s of them; this is the count that says so
// first.
inline constexpr f64 k_ground_wait_frame_ms = 1.0;
void summarize_ground_waits(std::span<const scene::FrameRecord> records, f64 threshold_ms,
                            scene::FlythroughSummary& out);

// **What the mesh room refused over a run** (W449; world.md, "A tile the room refuses draws what it
// can"): every record's `world` counts, each repeat's first frame included, into `out.refused`: the
// frames with a tile refused, the worst of each count and the first frame that had it, the frames
// with a placement left out because the room refused its tile and the last of them (a thing missing
// for another reason is in neither: apps.md); null when no record carries a `world`. The frame
// numbers are the records' own, in the order they were flown. `summarize_frames` calls it.
void summarize_refused(std::span<const scene::FrameRecord> records, scene::FlythroughSummary& out);

// **The bytes written for the card, staged for it and copied back over a run** (R227; renderer.md,
// "What a frame writes for the card and copies back"): over the path's frames that carry
// `gpu_frame.transfer`, each frame's median across its repeats, figure by figure, into
// `out.transfer`; null when no record carries it. `summarize_frames` calls it.
void summarize_transfer(std::span<const scene::FrameRecord> records, u32 frames, u32 repeats,
                        scene::FlythroughSummary& out);

// The run frame a marker at the path's own rate lands on when the path is flown in `frames`.
u32 marker_frame(const CameraPath& path, u32 marker, u32 frames) noexcept;

// Reads a completed frame's visible list back and counts it. Create once per scene; `count` after
// each `SceneRenderer::render_offscreen` (which waits for the frame and folds its visible counts
// into `stats`). Blocking, and so never inside a timed run.
class VisibleCensus {
 public:
  VisibleCensus() noexcept = default;
  ~VisibleCensus();
  VisibleCensus(const VisibleCensus&) = delete;
  VisibleCensus& operator=(const VisibleCensus&) = delete;

  bool create(const gfx::Device& device, const GpuScene& scene, std::string* error = nullptr);
  void destroy() noexcept;

  // `levels[l]` is the frame's visible pairs at DAG level l (0 is the source geometry), and
  // `meshes[m]` its visible pairs of scene mesh m. Both are resized to fit.
  //
  // **And the chain's census** (R152; docs/experiments/rt-chain-walk-2026-11-12.md): the same
  // entries, and the shadow casters' run after them, by what the ray tracing chain does with their
  // instance (`GpuScene::rt_instance_kind`, 0 to 7) and by its rank in the drop order
  // (`rt_instance_rank`: 0 the prefix, ring + 1 a tail's, the last rank everything past it):
  // `chain()[(caster * k_chain_ranks + rank) * k_chain_kinds + kind]`, which says what a frame's
  // structures are for — its own builds against references, the deforming against the rigid, ring
  // by ring. With `renderer.rt.census_log` (false) every counted frame logs it, one line.
  static constexpr u32 k_chain_ranks = 6;
  static constexpr u32 k_chain_kinds = 8;
  bool count(const SceneData& data, const GpuScene& scene, const Stats& stats, Vector<u32>& levels,
             Vector<u32>& meshes, std::string* error = nullptr);
  std::span<const u32> chain() const noexcept {
    return std::span<const u32>(chain_, 2 * k_chain_ranks * k_chain_kinds);
  }
  // **The swaying trees' motion** (R206; `renderer.rt.census_motion`, `GpuScene::flora_motion`):
  // every frame's deforming entries of a swaying tree, drawn and caster, summed over the counted
  // frames by the crown's distance (`k_motion_distance_m`, metres: under 10, 10 to 20, ... 640 and
  // on) and by how far the tree's farthest tip moved since the last frame in pixels at 3840 x 2160
  // and 55 degrees (`k_motion_px`: under a quarter, ... 16 and on), and the trees with an entry by
  // distance. `motion()[((caster * k_motion_bins) + distance) * k_motion_bins + px]`, then the
  // trees at `2 * k_motion_bins * k_motion_bins + distance`; logged every 120th counted frame.
  static constexpr u32 k_motion_bins = 8;
  std::span<const u64> motion() const noexcept {
    return std::span<const u64>(motion_, (2 * k_motion_bins + 1) * k_motion_bins);
  }
  // **The cut itself** (R206-L1): every view's drawn runs of the frame `stats` describes, each
  // entry as `instance << 32 | cluster`, sorted — what a test compares two frames' cuts by, to the
  // pair rather than by their counts. With `casters`, the pairs kept only as shadow casters in
  // their place. Blocking, as `count`.
  bool pairs(const GpuScene& scene, const Stats& stats, Vector<u64>& out,
             std::string* error = nullptr, bool casters = false);
  // **What the pool passes are dispatched over** (R295; docs/experiments/deform-dispatch.md): the
  // drawn runs' entries and the casters', summed over the counted frames, by what their instance's
  // deform record runs (`k_deform_kinds`: rigid, terrain, a swaying tree, a field's blades, a skin,
  // a live water grid, a water body's waves, anything else) and whether the entry has a pool block
  // (read back from `deform_slots`): `deform()[(caster * k_deform_kinds + kind) * 2 + placed]`. And
  // the placed deforming entries' cluster vertex counts, in sixteens (bin b holds 16 b + 1 to
  // 16 b + 16; the last bin a cluster the CPU does not hold): `deform_vertices()[caster *
  // k_deform_bins + bin]`. Logged every 60th counted frame, and the run's whole when the census is
  // destroyed. A scene with no pool counts every entry rigid and reads no slots.
  static constexpr u32 k_deform_kinds = 8;
  static constexpr u32 k_deform_bins = 17;
  std::span<const u64> deform() const noexcept {
    return std::span<const u64>(deform_, 2 * k_deform_kinds * 2);
  }
  std::span<const u64> deform_vertices() const noexcept {
    return std::span<const u64>(deform_vertices_, 2 * k_deform_bins);
  }
  // **What owns no pixel** (R417; coverage_census.h): the frame `count` has just counted, its
  // drawn and caster entries against `ids`, that frame's id image (`k_id_words` a pixel, as
  // `SceneRenderer::read_last_frame` or `capture` reads it), by visibility class, chain kind and
  // rank, summed over the counted frames into `coverage()` and logged a line a frame. Called only
  // with `census_coverage_tunable()`; off, nothing here is read back or allocated. Blocking.
  bool count_coverage(const SceneData& data, const GpuScene& scene, const Stats& stats,
                      std::span<const u32> ids, std::string* error = nullptr);
  const CoverageTally& coverage() const noexcept { return coverage_; }
  bool coverage_instance_seen(u32 instance) const noexcept {
    return coverage_counter_.instance_seen(instance);
  }

  // **What the frame reached** (W430; reach_census.h): `frame`, the one `count` has just counted,
  // its drawn runs, its casters' and its cascades', and the clusters its structures give the
  // census's own rays (reach_rays.h) where it built any, into `reach()` and a log line a frame.
  // With `census_reach_tunable()` off it does nothing and succeeds. On, the first call makes the
  // scene's tables, the rays' pipeline and every buffer; the counter allocates nothing after it.
  // Blocking.
  bool count_reach(GpuScene& scene, SceneRenderer& renderer, const FrameDesc& frame,
                   std::string* error = nullptr);
  const ReachCounter& reach() const noexcept { return reach_; }

  // **What the frames built and posed, by mover and ring** (R413; motion_census.h), with
  // `renderer.flora.ring_census`: the drawn runs' entries and the casters', each by its instance's
  // mover and rank, with what the chain made of it and whether it has a pool block, over the
  // counted frames. `with_built` is the summary's `flora` block with that census in it as `built`
  // — an object of its own where no tree sways and `flora` is null — and `flora` untouched when no
  // frame was counted.
  const BuiltCensus& built() const noexcept { return built_; }
  JsonValue with_built(JsonValue flora) const;

 private:
  void count_built(const SceneData& data, const GpuScene& scene, const Stats& stats,
                   const u32* entries, const u32* slots, u64 count, u32 caster);
  bool copy_runs(const GpuScene& scene, const Stats& stats, bool casters, u64& entries,
                 std::string* error);
  bool copy_cascades(const GpuScene& scene, const Stats& stats, u64& entries, std::string* error);
  bool count_deform(const SceneData& data, const GpuScene& scene, const Stats& stats,
                    const u32* entries, u64 count, u32 caster, std::string* error);
  void count_motion(const GpuScene& scene, const u32* entries, u64 count, u32 caster);
  void log_motion() const;
  void log_deform() const;
  const gfx::Device* device_ = nullptr;
  gfx::BufferResource staging_;
  gfx::BufferResource slots_;  // the runs' `deform_slots` words, for `deform()` (R295)
  u64 deform_[2 * k_deform_kinds * 2] = {};
  u64 deform_vertices_[2 * k_deform_bins] = {};
  u32 deform_logged_ = 0;  // counted frames the last deform line covered
  u32 chain_[2 * k_chain_ranks * k_chain_kinds] = {};
  u64 motion_[(2 * k_motion_bins + 1) * k_motion_bins] = {};
  BuiltCensus built_;       // R413
  bool building_ = false;   // the frame being counted goes into `built_`
  Vector<u32> trees_seen_;  // per instance slot, the frame it was last counted in, for the trees
  u32 counted_ = 0;  // frames counted, for the log's line
  // The coverage census's (R417): its counter, the run's sums, and a frame's inputs, kept.
  CoverageCounter coverage_counter_;
  CoverageTally coverage_;
  Vector<u32> coverage_drawn_;
  Vector<u32> coverage_casters_;
  Vector<u8> coverage_kind_;
  Vector<u8> coverage_rank_;
  Vector<u32> coverage_triangles_;
  ReachCounter reach_;  // the reach census's (W430), empty until `count_reach`
  ReachRays reach_rays_;
};

}  // namespace engine::renderer
