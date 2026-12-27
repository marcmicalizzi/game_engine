// Pipelines created in parallel, and every creation's time (pipeline_batch.h; gfx.md, "Pipelines
// created in parallel"). The Vulkan calls themselves are device.cpp's (`make_pipeline`).
#include "pipeline_recorder.h"

#include <core/base/assert.h>
#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <core/log/log.h>
#include <core/time/time.h>
#include <domain/gfx/pipeline_batch.h>
#include <foundation/gpu_lock/hold_log.h>
#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <atomic>
#include <utility>

namespace engine::gfx {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_pipelines, "gfx.pipelines");

// The batch's width (gfx.md, "Pipelines created in parallel"): read once at each batch's end.
tunables::Int pipeline_threads{
    "gfx.pipelines.threads", 0, 0, 256,
    "Threads a pipeline batch compiles on, read at the batch's end; 0 is automatic (one per "
    "performance CPU but the caller's, capped at gfx.pipelines.max_threads), 1 compiles the batch "
    "on the calling thread in the order it was recorded"};
tunables::Int pipeline_max_threads{
    "gfx.pipelines.max_threads", 8, 1, 256,
    "The automatic width's ceiling: each concurrent compile of a large shader holds the driver's "
    "own working memory, and the measured gain flattens past it (R149)"};

detail::PipelineRecorder* recorder_of(const Device& device) noexcept {
  return device.valid() ? device.handles().pipelines : nullptr;
}

f64 seconds_of(const detail::PipelineRequest& r) noexcept {
  return static_cast<f64>(r.end_ns - r.begin_ns) * 1.0e-9;
}

// "name" for one module, "a+b" for two different ones; the bytes summed over distinct modules.
void add_module(detail::PipelineRecorder& recorder, ShaderModuleHandle module,
                ShaderModuleHandle& seen, std::string& names, u64& bytes) {
  if (!module || module == seen) return;
  seen = module;
  for (const detail::ModuleName& m : recorder.modules) {
    if (m.module != module.bits()) continue;
    if (!names.empty()) names += '+';
    names += m.name.empty() ? std::string("?") : m.name;
    bytes += m.spirv_bytes;
    return;
  }
  if (!names.empty()) names += '+';
  names += '?';
}

void append_entry(std::string& out, const std::string& entry, bool present) {
  if (!present) return;
  if (!out.empty()) out += '/';
  out += entry;
}

// The key's parts (T417; `pipeline_request_key`). A stage the pipeline has not is one word whatever
// its description's entry point says, since the driver is given neither.
u64 key_stage(u64 key, bool present, u64 spirv, const std::string& entry) noexcept {
  key = hash_combine(key, present ? 1u : 0u);
  if (!present) return key;
  key = hash_combine(key, spirv);
  return hash_bytes(entry.data(), entry.size(), key);
}

// The pairs as they are handed over, in their order: a constant the module does not declare changes
// no code and still another key in a driver's cache (device.cpp, `k_micromap_key_id`).
u64 key_constants(u64 key, const Specialization& constants) noexcept {
  key = hash_combine(key, constants.count);
  for (u32 i = 0; i < constants.count; ++i)
    key = hash_combine(key, (u64{constants.ids[i]} << 32) | constants.values[i]);
  return key;
}

// The state a graphics and a mesh pipeline's descriptions share.
template <class Desc>
u64 key_raster_state(u64 key, const Desc& desc) noexcept {
  key = hash_combine(key, static_cast<u64>(desc.color_format));
  key = hash_combine(key, static_cast<u64>(desc.depth_format));
  key = hash_combine(key, static_cast<u64>(desc.cull));
  key = hash_combine(key, (desc.depth_test ? 1u : 0u) | (desc.depth_write ? 2u : 0u));
  return hash_combine(key, static_cast<u64>(desc.depth_compare));
}

// What the device knows of a module it made; null for none, and for one it does not know.
const detail::ModuleName* module_named(const detail::PipelineRecorder& recorder,
                                       ShaderModuleHandle module) noexcept {
  if (!module) return nullptr;
  for (const detail::ModuleName& m : recorder.modules) {
    if (m.module == module.bits()) return &m;
  }
  return nullptr;
}

// Its SPIR-V's hash; 0 for one the device does not know.
u64 spirv_hash_of(const detail::PipelineRecorder& recorder, ShaderModuleHandle module) noexcept {
  const detail::ModuleName* known = module_named(recorder, module);
  return known != nullptr ? known->spirv_hash : 0;
}

// What a bindless table's pipeline layout is made of, into a graphics or a mesh request; a layout
// that is no table's hashes to 0 and has no facts.
void find_table(const detail::PipelineRecorder& recorder, PipelineLayoutHandle layout,
                detail::PipelineRequest& request) noexcept {
  request.layout_hash = 0;
  request.layout_facts = {};
  for (const detail::BindlessLayout& l : recorder.layouts) {
    if (l.pipeline_layout != layout.bits()) continue;
    request.layout_hash = l.hash;
    request.layout_facts = {detail::LayoutFacts::Kind::Table, l.granted};
    return;
  }
}

// Whether anything would say a creation's key: its log line at the level in force, the record of
// slow creations, or the record of requests. Asked as the pipeline is asked for, so a line let
// through only after a batch was recorded and before its end says 0.
bool key_wanted(const detail::PipelineRecorder& recorder) noexcept {
  return log_pipelines.enabled(log::Level::Info) || !recorder.slow_record.empty() ||
         recorder.record != nullptr;
}

// `PipelineReloadScope`s open on this thread (R377): a reload is the act of its own thread.
thread_local u32 t_reload_depth = 0;

// The innermost `PipelineJobScope` open on this thread (R402), and whether it asks cache-only.
thread_local PipelineJobTally* t_job_tally = nullptr;
thread_local bool t_job_cache_only = false;

}  // namespace

PipelineReloadScope::PipelineReloadScope() noexcept { ++t_reload_depth; }

PipelineReloadScope::~PipelineReloadScope() { --t_reload_depth; }

PipelineJobScope::PipelineJobScope(bool cache_only) noexcept
    : previous_tally_(t_job_tally), previous_cache_only_(t_job_cache_only) {
  t_job_tally = &tally_;
  t_job_cache_only = cache_only;
}

PipelineJobScope::~PipelineJobScope() {
  t_job_tally = previous_tally_;
  t_job_cache_only = previous_cache_only_;
}

const char* pipeline_kind_name(PipelineKind kind) noexcept {
  switch (kind) {
    case PipelineKind::Compute: return "compute";
    case PipelineKind::Graphics: return "graphics";
    case PipelineKind::Mesh: return "mesh";
  }
  return "?";
}

PipelineKeyText pipeline_key_text(u64 key) noexcept {
  constexpr const char* k_hex = "0123456789abcdef";
  PipelineKeyText out;
  for (u32 i = 0; i < PipelineKeyText::k_digits; ++i)
    out.text[i] = k_hex[(key >> (60u - 4u * i)) & 0xfu];
  return out;
}

void set_slow_pipeline_seconds(const Device& device, f64 seconds) noexcept {
  detail::PipelineRecorder* recorder = recorder_of(device);
  if (recorder != nullptr) recorder->slow_seconds.store(seconds, std::memory_order_relaxed);
}

namespace detail {

u64 pipeline_request_key(const PipelineRequest& request, const u64 (&spirv)[3],
                         u32 device_bits) noexcept {
  u64 key = hash_combine(k_hash_seed, static_cast<u64>(request.kind));
  key = hash_combine(key, device_bits);
  key = hash_combine(key, request.layout_hash);
  switch (request.kind) {
    case PipelineKind::Compute:
      key = key_stage(key, true, spirv[0], request.entries[0]);
      key = key_constants(key, request.specialization);
      key = hash_combine(key, request.push_constant_bytes);
      break;
    case PipelineKind::Graphics:
      key = key_stage(key, true, spirv[0], request.entries[0]);
      key = key_stage(key, request.graphics.fragment.valid(), spirv[1], request.entries[1]);
      key = key_constants(key, request.graphics.specialization);
      key = key_raster_state(key, request.graphics);
      key = hash_combine(key, static_cast<u64>(request.graphics.blend));
      break;
    case PipelineKind::Mesh:
      key = key_stage(key, request.mesh.task.valid(), spirv[0], request.entries[0]);
      key = key_stage(key, true, spirv[1], request.entries[1]);
      key = key_stage(key, request.mesh.fragment.valid(), spirv[2], request.entries[2]);
      key = key_raster_state(key, request.mesh);
      break;
  }
  return key;
}

namespace {

// One line of the record of slow creations (T417; gfx.md, "Which compile it was"): the program and
// the process as the hold log names them, so a line is found in its hold.
void append_slow_creation(const PipelineRecorder& recorder, const PipelineRequest& made,
                          const PipelineCreation& creation, std::string_view key) {
  const i64 since_begin_ms = (time::monotonic_ns() - made.begin_ns) / 1'000'000;
  JsonValue line = gpu_lock::log_event("pipeline_created");
  line.set("shader", creation.shader);
  line.set("entry", creation.entry);
  line.set("kind", pipeline_kind_name(creation.kind));
  line.set("key", key);
  line.set("ms", creation.seconds * 1.0e3);
  line.set("ok", creation.ok);
  line.set("from_cache", creation.from_cache);
  line.set("start_unix_ms", time::wall_unix_ms() - since_begin_ms);
  gpu_lock::append_log_event(recorder.slow_record, line);
}

// The line a request has in the run's record (T417; pipeline_record.h), or null for one that gets
// none. Not recorded: a request under the size; one a reload made, whose shader is an edited file's
// and no build's; one whose layout or a module's name the record has no words for: a module made
// past the shader library, which names all of its own, and given no name since (gfx's tests make
// such ones, and among the systems water_live and particles do); one that has its line.
JsonValue record_line_of(const PipelineRecorder& recorder, const PipelineRequest& request,
                         const ShaderModuleHandle (&modules)[3]) {
  if (request.spirv_bytes < recorder.record_spirv_bytes.load(std::memory_order_relaxed)) return {};
  if (request.reloaded || request.layout_facts.kind == LayoutFacts::Kind::Other) return {};
  if (!recorder.record->wants(request.key)) return {};
  RecordedPipeline r;
  r.kind = request.kind;
  for (u32 i = 0; i < 3; ++i) {
    if (!modules[i]) continue;
    const ModuleName* known = module_named(recorder, modules[i]);
    if (known == nullptr || !plain_name(known->name) || !plain_name(request.entries[i])) return {};
    r.stages[i] = {known->name, request.entries[i], known->spirv_hash};
  }
  r.has_table = request.layout_facts.kind == LayoutFacts::Kind::Table;
  if (r.has_table) r.table = request.layout_facts.granted;
  r.micromaps = (recorder.key_bits & k_key_micromaps) != 0;
  r.statistics = (recorder.key_bits & k_key_statistics) != 0;
  const auto raster_state = [&r](const auto& desc) {
    r.color_format = desc.color_format;
    r.depth_format = desc.depth_format;
    r.cull = desc.cull;
    r.depth_test = desc.depth_test;
    r.depth_write = desc.depth_write;
    r.depth_compare = desc.depth_compare;
  };
  switch (request.kind) {
    case PipelineKind::Compute:
      r.specialization = request.specialization;
      r.push_constant_bytes = request.push_constant_bytes;
      break;
    case PipelineKind::Graphics:
      r.specialization = request.graphics.specialization;
      r.blend = request.graphics.blend;
      raster_state(request.graphics);
      break;
    case PipelineKind::Mesh: raster_state(request.mesh); break;
  }
  r.key = request.key;
  return recorded_pipeline_json(r);
}

}  // namespace

u64 sets_layout_hash(std::span<const u64> made_of) noexcept {
  u64 hash = hash_combine(k_hash_seed, made_of.size());
  for (const u64 one : made_of)
    hash = hash_combine(hash, one);
  return hash;
}

void register_module(PipelineRecorder& recorder, ShaderModuleHandle module, u64 spirv_bytes,
                     u64 spirv_hash) {
  const std::lock_guard<std::mutex> lock(recorder.mutex);
  for (ModuleName& m : recorder.modules) {
    if (m.module != module.bits()) continue;
    m.spirv_bytes = spirv_bytes;
    m.spirv_hash = spirv_hash;
    m.name.clear();
    return;
  }
  ModuleName m;
  m.module = module.bits();
  m.spirv_bytes = spirv_bytes;
  m.spirv_hash = spirv_hash;
  recorder.modules.push_back(std::move(m));
}

void forget_module(PipelineRecorder& recorder, ShaderModuleHandle module) {
  const std::lock_guard<std::mutex> lock(recorder.mutex);
  for (u32 i = 0; i < recorder.modules.size(); ++i) {
    if (recorder.modules[i].module != module.bits()) continue;
    recorder.modules[i] = std::move(recorder.modules[recorder.modules.size() - 1]);
    recorder.modules.pop_back();
    return;
  }
}

void register_layout(PipelineRecorder& recorder, const BindlessLayout& layout) {
  const std::lock_guard<std::mutex> lock(recorder.mutex);
  recorder.layouts.push_back(layout);
}

void forget_layout(PipelineRecorder& recorder, DescriptorSetLayoutHandle set_layout) {
  const std::lock_guard<std::mutex> lock(recorder.mutex);
  for (u32 i = 0; i < recorder.layouts.size(); ++i) {
    if (recorder.layouts[i].set_layout != set_layout.bits()) continue;
    recorder.layouts[i] = recorder.layouts[recorder.layouts.size() - 1];
    recorder.layouts.pop_back();
    return;
  }
}

u64 set_layouts_hash(PipelineRecorder& recorder,
                     std::span<const DescriptorSetLayoutHandle> set_layouts, LayoutFacts* facts) {
  if (!key_wanted(recorder)) return 0;
  constexpr usize k_most = 8;  // `create_compute_pipeline`'s own bound
  ENGINE_VERIFY(set_layouts.size() <= k_most, "set_layouts_hash: at most 8 set layouts");
  u64 made_of[k_most] = {};
  LayoutFacts found;
  if (set_layouts.empty()) found.kind = LayoutFacts::Kind::NoSets;
  const std::lock_guard<std::mutex> lock(recorder.mutex);
  for (usize i = 0; i < set_layouts.size(); ++i) {
    for (const BindlessLayout& l : recorder.layouts) {
      if (l.set_layout != set_layouts[i].bits()) continue;
      made_of[i] = l.hash;
      if (set_layouts.size() == 1) found = {LayoutFacts::Kind::Table, l.granted};
    }
  }
  if (facts != nullptr) *facts = found;
  return sets_layout_hash({made_of, set_layouts.size()});
}

void describe_request(PipelineRecorder& recorder, PipelineRequest& request) {
  const std::lock_guard<std::mutex> lock(recorder.mutex);
  ShaderModuleHandle seen;
  request.shader.clear();
  request.entry.clear();
  request.spirv_bytes = 0;
  // R377: on the asking thread, when it asks; a batch's pool thread copies the answer.
  request.reloaded = t_reload_depth > 0;
  // R402: a job of the pipeline queue's runner is allowed in play (ADR-0087 decision 4).
  request.queued = t_job_tally != nullptr;
  request.cache_only = request.queued && t_job_cache_only;
  request.after_first_frame = recorder.first_frame && !request.reloaded && !request.queued;
  switch (request.kind) {
    case PipelineKind::Compute:
      add_module(recorder, request.module, seen, request.shader, request.spirv_bytes);
      append_entry(request.entry, request.entries[0], true);
      break;
    case PipelineKind::Graphics:
      add_module(recorder, request.graphics.vertex, seen, request.shader, request.spirv_bytes);
      add_module(recorder, request.graphics.fragment, seen, request.shader, request.spirv_bytes);
      append_entry(request.entry, request.entries[0], true);
      append_entry(request.entry, request.entries[1], request.graphics.fragment.valid());
      break;
    case PipelineKind::Mesh:
      add_module(recorder, request.mesh.task, seen, request.shader, request.spirv_bytes);
      add_module(recorder, request.mesh.mesh, seen, request.shader, request.spirv_bytes);
      add_module(recorder, request.mesh.fragment, seen, request.shader, request.spirv_bytes);
      append_entry(request.entry, request.entries[0], request.mesh.task.valid());
      append_entry(request.entry, request.entries[1], true);
      append_entry(request.entry, request.entries[2], request.mesh.fragment.valid());
      break;
  }
  request.key = 0;
  if (!key_wanted(recorder)) return;
  ShaderModuleHandle modules[3];  // T417: each stage's, in the order of `entries`
  switch (request.kind) {
    case PipelineKind::Compute: modules[0] = request.module; break;
    case PipelineKind::Graphics:
      modules[0] = request.graphics.vertex;
      modules[1] = request.graphics.fragment;
      find_table(recorder, request.graphics.layout, request);
      break;
    case PipelineKind::Mesh:
      modules[0] = request.mesh.task;
      modules[1] = request.mesh.mesh;
      modules[2] = request.mesh.fragment;
      find_table(recorder, request.mesh.layout, request);
      break;
  }
  const u64 spirv[3] = {spirv_hash_of(recorder, modules[0]), spirv_hash_of(recorder, modules[1]),
                        spirv_hash_of(recorder, modules[2])};
  request.key = pipeline_request_key(request, spirv, recorder.key_bits);
  if (recorder.record != nullptr) request.record_line = record_line_of(recorder, request, modules);
}

bool record_if_batched(PipelineRecorder& recorder, PipelineRequest& request) {
  const std::lock_guard<std::mutex> lock(recorder.mutex);
  if (recorder.depth == 0 || recorder.owner != std::this_thread::get_id()) return false;
  // The handle is null until the batch's end fills it; a compute layout is the caller's already.
  if (request.out != nullptr) *request.out = {};
  if (request.compute_out != nullptr) request.compute_out->pipeline = {};
  recorder.requests.push_back(std::move(request));
  return true;
}

void record_creation(PipelineRecorder& recorder, const PipelineRequest& made, bool batched) {
  PipelineCreation c;
  c.shader = made.shader;
  c.entry = made.entry;
  c.kind = made.kind;
  c.spirv_bytes = made.spirv_bytes;
  c.seconds = seconds_of(made);
  c.batched = batched;
  c.ok = made.result == VK_SUCCESS;
  c.statistics = made.statistics;
  c.feedback = (made.feedback_flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) != 0;
  c.from_cache =
      c.feedback &&
      (made.feedback_flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) != 0;
  c.after_first_frame = made.after_first_frame;
  c.reloaded = made.reloaded;
  c.queued = made.queued;
  c.key = made.key;
  const PipelineKeyText key = pipeline_key_text(c.key);
  ENGINE_LOG_INFO(log_pipelines, "pipeline created", log::field("shader", c.shader),
                  log::field("entry", c.entry), log::field("kind", pipeline_kind_name(c.kind)),
                  log::field("key", key.view()), log::field("spirv_bytes", c.spirv_bytes),
                  log::field("ms", c.seconds * 1.0e3), log::field("batched", batched),
                  log::field("ok", c.ok), log::field("from_cache", c.from_cache),
                  log::field("after_first_frame", c.after_first_frame),
                  log::field("reloaded", c.reloaded), log::field("queued", c.queued));
  // A creation in play is a target missed (the design's target 4): said where a log reader looks.
  if (c.after_first_frame) {
    ENGINE_LOG_WARN(log_pipelines, "pipeline created after the first frame",
                    log::field("shader", c.shader), log::field("entry", c.entry),
                    log::field("ms", c.seconds * 1.0e3));
  }
  // T417: a slow creation of a run that logs its holds, in a file whoever keeps that log keeps too.
  if (!recorder.slow_record.empty() &&
      c.seconds >= recorder.slow_seconds.load(std::memory_order_relaxed)) {
    append_slow_creation(recorder, made, c, key.view());
  }
  // T417: a request the driver answered, whether it compiled or found it in a cache: a record that
  // left the found ones out would be empty after one good warm-up.
  if (c.ok && !made.record_line.is_null()) recorder.record->append(made.key, made.record_line);
  const std::lock_guard<std::mutex> lock(recorder.mutex);
  recorder.creations.push_back(std::move(c));
}

void tally_job_creation(const PipelineRequest& made) {
  PipelineJobTally* tally = t_job_tally;
  if (tally == nullptr || !made.queued) return;
  if (made.result == VK_SUCCESS) {
    ++tally->made;
    const bool valid = (made.feedback_flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) != 0;
    const bool hit = (made.feedback_flags &
                      VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) != 0;
    if (valid && hit) ++tally->from_cache;
  } else if (made.result == VK_PIPELINE_COMPILE_REQUIRED && made.cache_only) {
    ++tally->compile_required;
  } else {
    ++tally->failed;
  }
}

}  // namespace detail

PipelineBatch::PipelineBatch(const Device& device) noexcept : device_(&device) {
  detail::PipelineRecorder* recorder = recorder_of(device);
  if (recorder == nullptr) return;
  const std::lock_guard<std::mutex> lock(recorder->mutex);
  const std::thread::id self = std::this_thread::get_id();
  // Another thread's batch is open: this one records nothing, and its creations are made at once.
  if (recorder->depth > 0 && recorder->owner != self) return;
  recorder->owner = self;
  ++recorder->depth;
  open_ = true;
}

// Without `end`, nothing is compiled: the caller is returning an error, and every out-parameter
// already reads as not made (a compute layout made at record time is the caller's to destroy).
PipelineBatch::~PipelineBatch() {
  if (!open_) return;
  detail::PipelineRecorder* recorder = recorder_of(*device_);
  if (recorder == nullptr) return;
  const std::lock_guard<std::mutex> lock(recorder->mutex);
  if (--recorder->depth == 0) {
    recorder->requests.clear();
    recorder->owner = std::thread::id();
  }
}

bool PipelineBatch::end(std::string* error) {
  if (!open_) return true;
  open_ = false;
  detail::PipelineRecorder* recorder = recorder_of(*device_);
  if (recorder == nullptr) return true;
  Vector<detail::PipelineRequest> requests;
  {
    const std::lock_guard<std::mutex> lock(recorder->mutex);
    if (--recorder->depth > 0) return true;  // nested: the outermost end compiles
    requests = std::move(recorder->requests);
    recorder->requests = Vector<detail::PipelineRequest>();
    recorder->owner = std::thread::id();
  }
  const u32 count = requests.size();
  if (count == 0) return true;
  // Largest first, so the longest compile starts at once and the rest fill the other threads
  // around it; the record order breaks ties, so the order is a function of the batch alone.
  Vector<u32> order(count);
  for (u32 i = 0; i < count; ++i)
    order[i] = i;
  std::stable_sort(order.begin(), order.end(),
                   [&](u32 a, u32 b) { return requests[a].spirv_bytes > requests[b].spirv_bytes; });
  const u32 asked = static_cast<u32>(pipeline_threads.get());
  const u32 ceiling = static_cast<u32>(pipeline_max_threads.get());
  const Device& device = *device_;
  auto compile = [&](detail::PipelineRequest& r) {
    r.begin_ns = time::monotonic_ns();
    r.result = detail::make_pipeline(device, r);  // sets `end_ns`, before any statistics' readout
    detail::record_creation(*recorder, r, true);
  };
  const i64 start = time::monotonic_ns();
  // Automatic: the CPUs but the caller's, at most the ceiling; never more threads than requests.
  const u32 cpus = std::thread::hardware_concurrency();
  u32 threads = asked != 0 ? asked : std::min(ceiling, cpus > 1 ? cpus - 1 : 1u);
  if (threads > count) threads = count;
  if (threads <= 1) {
    threads = 1;
    for (u32 i = 0; i < count; ++i)
      compile(requests[i]);
  } else {
    jobs::JobSystemConfig config;
    config.performance_workers = threads;
    config.efficiency_workers = 1;
    config.pin_threads = false;
    jobs::JobSystem pool(config);
    std::atomic<u32> next{0};
    // One lane a thread, each taking the next request in size order until none is left.
    pool.parallel_for(jobs::Pool::Performance, threads, 1, [&](u32, u32) {
      for (;;) {
        const u32 i = next.fetch_add(1, std::memory_order_relaxed);
        if (i >= count) return;
        compile(requests[order[i]]);
      }
    });
  }
  PipelineBatchRecord record;
  record.count = count;
  record.threads = threads;
  record.wall_seconds = static_cast<f64>(time::monotonic_ns() - start) * 1.0e-9;
  for (const detail::PipelineRequest& r : requests) {
    const f64 s = seconds_of(r);
    record.sum_seconds += s;
    if (s > record.largest_seconds) record.largest_seconds = s;
  }
  ENGINE_LOG_INFO(log_pipelines, "pipeline batch", log::field("count", count),
                  log::field("threads", threads),
                  log::field("wall_ms", record.wall_seconds * 1.0e3),
                  log::field("sum_ms", record.sum_seconds * 1.0e3),
                  log::field("largest_ms", record.largest_seconds * 1.0e3));
  {
    const std::lock_guard<std::mutex> lock(recorder->mutex);
    recorder->batches.push_back(record);
  }
  // Every out-parameter filled in record order, and the first failure in that order reported, so
  // what a caller sees does not depend on which thread finished first.
  bool ok = true;
  for (detail::PipelineRequest& r : requests) {
    std::string why;
    if (detail::finish_request(device, r, ok ? &why : nullptr) || !ok) continue;
    ok = false;
    if (error != nullptr) *error = r.shader + " (" + r.entry + "): " + why;
  }
  return ok;
}

void name_shader_module(const Device& device, ShaderModuleHandle module, std::string_view name) {
  detail::PipelineRecorder* recorder = recorder_of(device);
  if (recorder == nullptr || !module) return;
  const std::lock_guard<std::mutex> lock(recorder->mutex);
  for (detail::ModuleName& m : recorder->modules) {
    if (m.module != module.bits()) continue;
    m.name.assign(name);
    return;
  }
}

void pipeline_creations(const Device& device, Vector<PipelineCreation>& out) {
  out.clear();
  detail::PipelineRecorder* recorder = recorder_of(device);
  if (recorder == nullptr) return;
  const std::lock_guard<std::mutex> lock(recorder->mutex);
  out = recorder->creations;
}

void pipeline_batches(const Device& device, Vector<PipelineBatchRecord>& out) {
  out.clear();
  detail::PipelineRecorder* recorder = recorder_of(device);
  if (recorder == nullptr) return;
  const std::lock_guard<std::mutex> lock(recorder->mutex);
  out = recorder->batches;
}

u64 pipeline_creation_count(const Device& device) noexcept {
  detail::PipelineRecorder* recorder = recorder_of(device);
  if (recorder == nullptr) return 0;
  const std::lock_guard<std::mutex> lock(recorder->mutex);
  return recorder->creations.size();
}

void mark_first_frame(const Device& device) noexcept {
  detail::PipelineRecorder* recorder = recorder_of(device);
  if (recorder == nullptr) return;
  const std::lock_guard<std::mutex> lock(recorder->mutex);
  if (recorder->first_frame) return;
  recorder->first_frame = true;
  ENGINE_LOG_INFO(log_pipelines, "first frame", log::field("pipelines", recorder->creations.size()),
                  log::field("pending", recorder->requests.size()));
}

void begin_pipeline_load(const Device& device) noexcept {
  detail::PipelineRecorder* recorder = recorder_of(device);
  if (recorder == nullptr) return;
  const std::lock_guard<std::mutex> lock(recorder->mutex);
  recorder->first_frame = false;
}

bool first_frame_marked(const Device& device) noexcept {
  detail::PipelineRecorder* recorder = recorder_of(device);
  if (recorder == nullptr) return false;
  const std::lock_guard<std::mutex> lock(recorder->mutex);
  return recorder->first_frame;
}

PipelineLateCounts pipeline_late_counts(const Device& device) noexcept {
  PipelineLateCounts out;
  detail::PipelineRecorder* recorder = recorder_of(device);
  if (recorder == nullptr) return out;
  const std::lock_guard<std::mutex> lock(recorder->mutex);
  for (const PipelineCreation& c : recorder->creations) {
    if (c.reloaded) {
      ++out.reloaded;
    } else if (c.queued) {
      ++out.queued;
    } else if (c.after_first_frame) {
      ++out.after_first_frame;
    } else {
      ++out.before_first_frame;
    }
  }
  return out;
}

JsonValue pipeline_creations_json(const Device& device) {
  Vector<PipelineCreation> all;
  Vector<PipelineBatchRecord> batches;
  pipeline_creations(device, all);
  pipeline_batches(device, batches);
  f64 sum = 0.0;
  u64 from_cache = 0;
  u64 after_first_frame = 0;
  u64 reloaded = 0;
  for (const PipelineCreation& c : all) {
    sum += c.seconds;
    from_cache += c.from_cache ? 1u : 0u;
    reloaded += c.reloaded ? 1u : 0u;
    after_first_frame += c.after_first_frame && !c.reloaded ? 1u : 0u;
  }
  JsonValue out = JsonValue::object();
  out.set("count", JsonValue(all.size()));
  out.set("ms", JsonValue(sum * 1.0e3));  // the creations' own times summed, not wall time
  // How many the driver said it found in the device's pipeline cache (T239; gfx.md, "The pipeline
  // cache"): its creation feedback, never a time.
  out.set("from_cache", JsonValue(from_cache));
  // R377 (`pipeline_late_counts`): what was made in play, and what a reload or a developer's
  // change made; both zero on a device whose first frame was never marked.
  out.set("after_first_frame", JsonValue(after_first_frame));
  out.set("reloaded", JsonValue(reloaded));
  JsonValue batch_list = JsonValue::array();
  for (const PipelineBatchRecord& b : batches) {
    JsonValue one = JsonValue::object();
    one.set("count", JsonValue(b.count));
    one.set("threads", JsonValue(b.threads));
    one.set("wall_ms", JsonValue(b.wall_seconds * 1.0e3));
    one.set("sum_ms", JsonValue(b.sum_seconds * 1.0e3));
    one.set("largest_ms", JsonValue(b.largest_seconds * 1.0e3));
    batch_list.push_back(std::move(one));
  }
  out.set("batches", std::move(batch_list));
  Vector<u32> order(all.size());
  for (u32 i = 0; i < all.size(); ++i)
    order[i] = i;
  std::stable_sort(order.begin(), order.end(),
                   [&](u32 a, u32 b) { return all[a].seconds > all[b].seconds; });
  JsonValue slowest = JsonValue::array();
  for (const u32 i : order) {
    const PipelineCreation& c = all[i];
    JsonValue one = JsonValue::object();
    one.set("shader", JsonValue(c.shader));
    one.set("entry", JsonValue(c.entry));
    one.set("kind", JsonValue(pipeline_kind_name(c.kind)));
    one.set("spirv_bytes", JsonValue(c.spirv_bytes));
    one.set("ms", JsonValue(c.seconds * 1.0e3));
    one.set("batched", JsonValue(c.batched));
    one.set("ok", JsonValue(c.ok));
    one.set("from_cache", JsonValue(c.from_cache));
    if (c.after_first_frame) one.set("after_first_frame", JsonValue(true));  // R377: named
    if (c.reloaded) one.set("reloaded", JsonValue(true));
    // The driver's own numbers (ENGINE_PIPELINE_STATISTICS=1; gfx.md, "What the driver says a
    // pipeline costs"), by its own names.
    if (!c.statistics.empty()) {
      JsonValue stats = JsonValue::array();
      for (const PipelineStatistic& s : c.statistics) {
        JsonValue entry = JsonValue::object();
        entry.set("executable", JsonValue(s.executable));
        entry.set("name", JsonValue(s.name));
        entry.set("value", JsonValue(s.value));
        stats.push_back(std::move(entry));
      }
      one.set("statistics", std::move(stats));
    }
    slowest.push_back(std::move(one));
  }
  out.set("slowest", std::move(slowest));
  return out;
}

}  // namespace engine::gfx
