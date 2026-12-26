#pragma once

// Pipelines created in parallel, and what each one cost (docs/subsystems/gfx.md, "Pipelines
// created in parallel"; roadmap R149).
//
// **A cold pipeline is the driver compiling its shaders, and the driver does it on the thread that
// asks.** A small scene's set took 75 to 98 s on the RTX 5090 with every cache cold, CPU seconds
// equal to wall seconds, while thirty-odd threads idled (T117). Vulkan lets several threads create
// pipelines at once against one `VkPipelineCache` unless the cache was made with
// `VK_PIPELINE_CACHE_CREATE_EXTERNALLY_SYNCHRONIZED_BIT`, which the device's is not (gfx.md, "The
// pipeline cache"), so the set can compile side by side.
//
// **A batch leaves every call site as it reads.** Between `PipelineBatch`'s construction and its
// `end`, a `create_compute_pipeline`, `create_graphics_pipeline` or `create_mesh_pipeline` made *on
// the thread that opened the batch* records its request — the description copied, its entry points
// owned, the caller's out-parameter kept — and returns true at once (a compute pipeline's layout is
// made then and is in the out-parameter already; the pipeline handle stays null until the end).
// `end` compiles the recorded set on a pool of `gfx.pipelines.threads` threads, the largest SPIR-V
// first, fills every out-parameter, and reports the first failure in the order the requests were
// made, naming its shader. Nothing may *use* a pipeline of the batch before its end. Creations on
// other threads, and every creation outside a batch, are made at once, as before. A batch opened
// while one is open on the same thread nests into it, and the outermost end compiles. A batch that
// goes out of scope without `end` (an early return on an error) compiles nothing: its pipelines
// stay null and the layouts already made are the caller's to destroy, as on any failure.
//
// **Every creation is timed**, batched or not, and kept on the device with its module's name (the
// shader library names the modules it makes), its entry points and its SPIR-V size, so a cold start
// says where it went: `pipeline_creations`, the log line "pipeline created", and engine-view's
// summary (`load.pipelines`).

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>
#include <domain/gfx/device.h>
#include <domain/gfx/rhi.h>

#include <string>
#include <string_view>

namespace engine::gfx {

enum class PipelineKind : u8 { Compute, Graphics, Mesh };

// One number the driver reports about a pipeline it made, under ENGINE_PIPELINE_STATISTICS=1
// (gfx.md, "What the driver says a pipeline costs"; R205): the executable (a stage, in the
// driver's own words), the statistic's own name, and its value.
struct PipelineStatistic {
  std::string executable;
  std::string name;
  f64 value = 0.0;
};

// One pipeline the device made, and what it cost.
struct PipelineCreation {
  std::string shader;  // the module's name ("" for a module no library named)
  std::string entry;   // its entry points, "vs/fs" for a graphics pipeline
  PipelineKind kind = PipelineKind::Compute;
  u64 spirv_bytes = 0;  // of the modules it was made from
  f64 seconds = 0.0;    // wall time inside the driver's create call
  bool batched = false;
  bool ok = true;
  Vector<PipelineStatistic> statistics;  // empty unless the switch is on and the driver reports
  // The driver's creation feedback (T239; gfx.md, "The pipeline cache"): `feedback` when it gave
  // any, and `from_cache` when it says the pipeline was found in the device's pipeline cache
  // (`VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT`) — the count a test holds a
  // warm cache by, where a time would be the machine's.
  bool feedback = false;
  bool from_cache = false;
  // R377 (gfx.md, "Pipelines after the first frame"): asked for after the device's first frame
  // (`mark_first_frame`) outside a `PipelineReloadScope`, or inside one at any time. Decided on the
  // thread that asked, when it asked, so a batched creation compiled on a pool thread keeps it.
  bool after_first_frame = false;
  bool reloaded = false;
  // R402: asked for inside a `PipelineJobScope` — a job of the pipeline queue's runner, on its own
  // thread, which ADR-0087 allows in play — and so never `after_first_frame`.
  bool queued = false;
  // T417 (gfx.md, "Which compile it was"): one hash over what the driver was asked to compile, each
  // stage's SPIR-V and entry point, the specialization constants, the layout and the state, so two
  // creations with one key, in any two processes, are the same compile asked for twice. A report's
  // identity, which decides nothing: no cache is looked up by it. 0, uncomputed, when neither the
  // log's line at the level in force nor the record below would say it.
  u64 key = 0;
};

// A creation's key as the log and the record write it: sixteen lower-case hexadecimal digits, a
// string because a JSON reader that keeps numbers in doubles would round it.
struct PipelineKeyText {
  static constexpr u32 k_digits = 16;
  char text[k_digits] = {};
  std::string_view view() const noexcept { return {text, k_digits}; }
};
PipelineKeyText pipeline_key_text(u64 key) noexcept;

// **The record of slow creations** (T417; gfx.md, "Which compile it was"). In a process whose
// environment names the GPU lock's hold log (`ENGINE_GPU_LOCK_LOG`, read once as the device is
// made), every creation that took this long or longer is also a JSON line in the file beside that
// log, `<hold log>-pipelines.<extension>`: CTest keeps no log of a process a test starts, and this
// is how engine-view's compiles under a test are read. With the variable unset nothing is written.
inline constexpr f64 k_slow_pipeline_seconds = 1.0;
// How long is slow, for one device: a case's seam, which records a quick creation without a wait.
// Nothing outside a test calls it.
void set_slow_pipeline_seconds(const Device& device, f64 seconds) noexcept;

// One batch's end: how many it compiled, on how many threads, the wall time of the whole and the
// sum of its pipelines' own times (their ratio is what the threads bought).
struct PipelineBatchRecord {
  u32 count = 0;
  u32 threads = 0;
  f64 wall_seconds = 0.0;
  f64 sum_seconds = 0.0;
  f64 largest_seconds = 0.0;  // the one pipeline no width can go under
};

class PipelineBatch {
 public:
  explicit PipelineBatch(const Device& device) noexcept;
  ~PipelineBatch();
  ENGINE_NON_COPYABLE(PipelineBatch);

  // Compiles what the batch recorded and fills the out-parameters. False with the first failure's
  // shader, entry and result in `error`. A nested batch's end returns true and leaves the work to
  // the outermost one. Calling it twice is calling it once.
  bool end(std::string* error = nullptr);

 private:
  const Device* device_ = nullptr;
  bool open_ = false;
};

// The library's name for a module `create_shader_module` made, for the timings (shader_library.cpp
// names every module it makes; a module nobody names reports as "").
void name_shader_module(const Device& device, ShaderModuleHandle module, std::string_view name);

// Every creation since the device was made, in the order they finished, and every batch.
void pipeline_creations(const Device& device, Vector<PipelineCreation>& out);
void pipeline_batches(const Device& device, Vector<PipelineBatchRecord>& out);
// How many creations the device has made: what a host compares to decide whether its pipeline
// cache may have grown since it last wrote it (T239), without the driver's size query.
u64 pipeline_creation_count(const Device& device) noexcept;

// **The creations after the first frame** (R377; gfx.md, "Pipelines after the first frame"; the
// design, docs/experiments/pipelines-before-the-first-frame.md, target 4). A scene's pipelines are
// made before its first frame; whoever draws the frames marks the device once the first has been
// recorded (`SceneRenderer::begin_frame` does at its second frame), and every creation asked for
// after the mark is counted, by its kind:
//   - `after_first_frame`: any creation but the two below. Held at zero by the frame-loop cases.
//   - `reloaded`: a creation asked for inside a `PipelineReloadScope` on the asking thread — a
//     shader hot reload (`SceneRenderer::poll_shaders`), or a developer's change of a setting
//     that keys a pipeline (engine-host's rebuild for a call's new settings; the design's open
//     question 1: counted apart, never in a measured run).
// The first mark counts and later ones do nothing; a device never marked counts nothing late.
// **The mark is the load's, not the device's**: a load begins with `begin_pipeline_load`
// (`SceneRenderer::create`, `EarlyPipelines::start`), which clears it, so a second renderer on one
// device (engine-view's `--verify-occlusion`, engine-host's next `render.load`) counts its own
// load before its own first frame. What was counted stays counted.
void mark_first_frame(const Device& device) noexcept;
void begin_pipeline_load(const Device& device) noexcept;
bool first_frame_marked(const Device& device) noexcept;

// Every creation asked for on this thread while one is open is `reloaded`. Nests; per thread, not
// per device, because a reload is an act of the thread that does it.
class PipelineReloadScope {
 public:
  PipelineReloadScope() noexcept;
  ~PipelineReloadScope();
  ENGINE_NON_COPYABLE(PipelineReloadScope);
};

struct PipelineLateCounts {
  u64 before_first_frame = 0;  // none of the three below: every creation, on a device not marked
  u64 after_first_frame = 0;
  u64 reloaded = 0;
  u64 queued = 0;  // made by the pipeline queue's runner (`PipelineJobScope`, R402), at any time
};
PipelineLateCounts pipeline_late_counts(const Device& device) noexcept;

// **What one job of the pipeline queue asked the driver for** (R402; pipeline_queue.h; gfx.md,
// "The pipeline queue"). The runner opens a `PipelineJobScope` on its own thread around one job;
// every create call that thread makes while it is open is the queue's (`PipelineCreation::queued`,
// never `after_first_frame`), and is tallied here for the runner to turn into the job's outcome.
// With `cache_only` and a device that offers it (`DeviceFeatures::pipeline_cache_control`), each
// creation is asked to fail rather than compile
// (`VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT`): a refusal makes nothing, returns
// false from the create call with the out-parameter cleared, counts `compile_required`, and is not
// a creation (nothing is recorded or logged as made). Without the feature the ask is refused the
// same way without a call, so the queue takes the entry through its cold path and its allowance.
// **Never batched**: a creation inside the scope is made at once even where the thread has a
// `PipelineBatch` open, so this tally sees it. Nests: the innermost scope tallies.
struct PipelineJobTally {
  u32 made = 0;              // creations the driver made
  u32 from_cache = 0;        // of those, its feedback said the application's cache held them
  u32 compile_required = 0;  // cache-only creations it refused because they needed a compile
  u32 failed = 0;            // any other failure
};

class PipelineJobScope {
 public:
  explicit PipelineJobScope(bool cache_only) noexcept;
  ~PipelineJobScope();
  ENGINE_NON_COPYABLE(PipelineJobScope);
  const PipelineJobTally& tally() const noexcept { return tally_; }

 private:
  PipelineJobTally tally_;
  PipelineJobTally* previous_tally_ = nullptr;
  bool previous_cache_only_ = false;
};

// The summary block (apps.md, "The summary's load block"): the count, the sum of the creations'
// seconds, `after_first_frame` and `reloaded` (R377, `pipeline_late_counts`), every batch, and
// every creation sorted slowest first.
JsonValue pipeline_creations_json(const Device& device);

const char* pipeline_kind_name(PipelineKind kind) noexcept;

}  // namespace engine::gfx
