#pragma once

// The device's record of its pipeline creations and its open batch (pipeline_batch.h; gfx.md,
// "Pipelines created in parallel"). Private to gfx: device.cpp's three `create_*_pipeline`
// functions ask it whether to make a pipeline now or record it for the batch, and report every
// creation's time to it; pipeline_batch.cpp compiles a batch and reads the record back.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/hash_set.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/pipeline_record.h>

#include <atomic>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace engine::gfx::detail {

// What a request's layout is, for the record of requests (T417; pipeline_record.h): a bindless
// table's of these granted capacities, no set at all (a compute pipeline that takes addresses), or
// one the record has no words for, which is a test's own set layout.
struct LayoutFacts {
  enum class Kind : u8 { Other, NoSets, Table };
  Kind kind = Kind::Other;
  BindlessConfig granted;
};

// One pipeline to make: the description copied, the entry points owned (a caller's `const char*`
// need not outlive a batch), and where the result goes.
struct PipelineRequest {
  PipelineKind kind = PipelineKind::Compute;
  ShaderModuleHandle module;      // compute
  PipelineLayoutHandle layout;    // compute: made before the request, already in `compute_out`
  GraphicsPipelineDesc graphics;  // graphics
  MeshPipelineDesc mesh;          // mesh
  Specialization specialization;  // compute (graphics: `graphics.specialization`)
  // compute: [0]; graphics: vertex, fragment; mesh: task, mesh, fragment
  std::string entries[3];
  ComputePipeline* compute_out = nullptr;  // compute
  PipelineHandle* out = nullptr;           // graphics and mesh
  std::string shader;                      // the modules' names, for the report
  std::string entry;                       // the entry points, for the report
  u64 spirv_bytes = 0;
  // T417, for the key, since a layout's handle says nothing of it. `layout_hash`: what the layout
  // is made of; compute: `set_layouts_hash`, set by the asker; graphics and mesh: the bindless
  // table's (`BindlessLayout`), found by `describe_request`.
  u64 layout_hash = 0;
  u32 push_constant_bytes = 0;  // compute: beside the sets (a table's own are in its hash)
  u64 key = 0;                  // `pipeline_request_key`, set by `describe_request` if wanted
  VkResult result = VK_SUCCESS;
  VkPipeline pipeline = VK_NULL_HANDLE;
  i64 begin_ns = 0;
  i64 end_ns = 0;
  Vector<PipelineStatistic> statistics;  // the driver's, under ENGINE_PIPELINE_STATISTICS=1
  // The driver's creation feedback (`VkPipelineCreationFeedback`, core in Vulkan 1.3; T239): the
  // pipeline's own flags, so a creation says whether it came from the device's pipeline cache.
  u32 feedback_flags = 0;
  // R377 (`PipelineCreation`): set by `describe_request` on the asking thread.
  bool after_first_frame = false;
  bool reloaded = false;
  // R402 (`PipelineJobScope`): asked inside one, and asked to fail rather than compile. Set by
  // `describe_request` on the asking thread. Where the device does not offer the flag, the create
  // call refuses a `cache_only` request unmade, as the driver would.
  bool queued = false;
  bool cache_only = false;
  // T417, the record of requests: the layout's facts, found where `layout_hash` is, and the line
  // to write once the pipeline is made, null (which holds no memory) when there is none to write:
  // the run records nothing, or not this request, or has its line already (`describe_request`).
  LayoutFacts layout_facts;
  JsonValue record_line;
};

struct ModuleName {
  u64 module = 0;  // the handle's bits
  u64 spirv_bytes = 0;
  u64 spirv_hash = 0;  // of the bytes, with the salt's when there is one (`make_shader_module`)
  std::string name;
};

// A bindless table's layouts and what they are made of (T417; bindless.cpp, `BindlessSet::create`):
// one hash over the granted capacities and the push-constant bytes, all that differs from one table
// to another. No other set layout and no other graphics layout is made outside the tests, and one
// process does hold two tables at once (engine-view's loading frame has a small one).
struct BindlessLayout {
  u64 set_layout = 0;       // the handles' bits
  u64 pipeline_layout = 0;  // the same, of the table's own pipeline layout
  u64 hash = 0;             // `table_layout_hash(granted)`
  BindlessConfig granted;
};

// All that tells one table's layouts from another's, for its pipelines' keys: the bindings, their
// types, stages and flags are `BindlessSet::create`'s own, the same every time. **A field of the
// layouts that comes to vary joins it here**, and joins the record's line (pipeline_record.h).
u64 table_layout_hash(const BindlessConfig& granted) noexcept;
// A compute pipeline's sets: how many, and what each is made of (a table's hash, or 0).
u64 sets_layout_hash(std::span<const u64> made_of) noexcept;

// What every pipeline of a device is made with whatever its request says, a bit each, in the key:
// the micromap constant every stage carries (device.cpp, `micromap_key`) and the statistics flag
// (R205).
inline constexpr u32 k_key_micromaps = 1u << 0;
inline constexpr u32 k_key_statistics = 1u << 1;

// **Which compile a request asks the driver for** (T417; gfx.md, "Which compile it was"): one hash
// over each present stage's SPIR-V (`spirv`, in the order of `PipelineRequest::entries`) and entry
// point, the specialization constants as they are handed over, what the layout is made of, and
// every field of the description that enters the create info, with `device_bits` (above). A pure
// function, so that a case holds it with no device, and the same in every process: no handle,
// address or report's name is in it. The state device.cpp fixes for every pipeline (triangle lists,
// one sample, counter-clockwise fronts, a dynamic viewport and scissor) is not, being one value;
// **a description that gains a field, or a fixed state that becomes one, joins it here**, and the
// record of requests with it (`RecordedPipeline`, and its version). It combines hashes taken
// before: no SPIR-V is read.
u64 pipeline_request_key(const PipelineRequest& request, const u64 (&spirv)[3],
                         u32 device_bits) noexcept;

// The file one process writes its record of requests to (T417; pipeline_record.h): one a directory
// named, shared by the process's devices, which a test makes many of. No second process writes it,
// so no line waits for another's and none is torn by one.
class PipelineRecordFile {
 public:
  explicit PipelineRecordFile(std::string path, u32 max_lines = k_pipeline_record_max_lines)
      : path_(std::move(path)), max_lines_(max_lines) {}
  ENGINE_NON_COPYABLE(PipelineRecordFile);

  const std::string& path() const noexcept { return path_; }
  // Whether a request of this key has no line yet and may still have one.
  bool wants(u64 key);
  // Writes the line, unless the key has one. The file is made by the first. **One that does not
  // open is said once in the log and not tried again**, for this process: a try waits two seconds
  // for the file (hold_log.h), which every later creation would pay.
  void append(u64 key, const JsonValue& line);
  // Requests that got no line because the file had `max_lines`, a repeated one each time.
  u64 turned_away();

 private:
  // Both with `mutex_` held. `write`: false, and `unwritable_` from then on, when the file does not
  // open. `turn_away`: counted, the first marked in the file, and said in the log.
  bool write(const JsonValue& line);
  void turn_away();

  const std::string path_;
  const u32 max_lines_;
  std::mutex mutex_;
  HashSet<u64> written_;
  u64 turned_away_ = 0;
  bool unwritable_ = false;
};

// pipeline_record.cpp. This process's file in `directory`, ENGINE_PIPELINE_RECORD's value; null,
// and nothing recorded, when it is empty or `0`, and with a warning when it is no absolute path or
// cannot be made. The file lives as long as the process.
PipelineRecordFile* pipeline_record_file(std::string_view directory);
// Whether a name may stand in a record: a shader's or an entry point's own characters, no path's.
bool plain_name(std::string_view name) noexcept;
JsonValue recorded_pipeline_json(const RecordedPipeline& request);

struct PipelineRecorder {
  // Guards everything below: a pipeline may be created on any thread, a batch is one thread's.
  std::mutex mutex;
  Vector<ModuleName> modules;
  Vector<BindlessLayout> layouts;  // T417: the live tables', one or two
  Vector<PipelineCreation> creations;
  Vector<PipelineBatchRecord> batches;
  // The open batch: the thread that opened it, how deep it is nested there, what it holds.
  std::thread::id owner;
  u32 depth = 0;
  Vector<PipelineRequest> requests;
  bool first_frame = false;  // `mark_first_frame` (R377)
  // ENGINE_SHADER_SALT's value when the device was made (R377; `salt_spirv`, pipeline.h): every
  // module the device makes is salted with it. Written once before the device is handed out and
  // never again, so it is read without the lock. Empty: nothing salted.
  std::string shader_salt;
  // T417. The `k_key_*` bits of this device, and the record of slow creations beside the GPU lock's
  // hold log (foundation/gpu_lock/hold_log.h): empty when the environment names no hold log, and
  // then nothing is recorded. Both written once and read without the lock, as `shader_salt` is.
  u32 key_bits = 0;
  std::string slow_record;
  // How long a creation takes to be recorded there, in seconds (`set_slow_pipeline_seconds`).
  std::atomic<f64> slow_seconds{k_slow_pipeline_seconds};
  // T417, the record of requests: null when the run keeps none. Written once, as `slow_record` is.
  // The size a request's modules have together to be recorded (`set_recorded_spirv_bytes`).
  PipelineRecordFile* record = nullptr;
  std::atomic<u64> record_spirv_bytes{k_recorded_spirv_bytes};
};

// pipeline_batch.cpp
void register_module(PipelineRecorder& recorder, ShaderModuleHandle module, u64 spirv_bytes,
                     u64 spirv_hash);
void forget_module(PipelineRecorder& recorder, ShaderModuleHandle module);
// T417: a bindless table made, and one about to be destroyed (before its handles can be reused).
void register_layout(PipelineRecorder& recorder, const BindlessLayout& layout);
void forget_layout(PipelineRecorder& recorder, DescriptorSetLayoutHandle set_layout);
// A compute request's `layout_hash`: how many sets, and what each is made of; a set layout that is
// no table's (a test's own) counts and says nothing more. 0 when no key is wanted. `facts`, when
// given, is what the record of requests can say of the same sets.
u64 set_layouts_hash(PipelineRecorder& recorder,
                     std::span<const DescriptorSetLayoutHandle> set_layouts,
                     LayoutFacts* facts = nullptr);
// Fills the request's `shader`, `entry` and `spirv_bytes` from its modules and entry points, and
// its `after_first_frame`, `reloaded`, `queued` and `cache_only` from the device's mark and the
// calling thread's scopes. Its `key` too, when the creation's log line, the record of slow
// creations or the record of requests would carry it; 0 otherwise. Its `record_line` when the run
// records requests and this one is to be recorded: here, on the asking thread, because a module may
// be let go before a batch's end.
void describe_request(PipelineRecorder& recorder, PipelineRequest& request);
// Whether the calling thread holds `recorder`'s open batch, and if so records the request.
bool record_if_batched(PipelineRecorder& recorder, PipelineRequest& request);
// One pipeline made, its time added to the record and the log, and to the record of slow creations
// when the run keeps one and it took that long, and to the record of requests when it has a line
// and the driver made it (T417).
void record_creation(PipelineRecorder& recorder, const PipelineRequest& made, bool batched);
// R402: adds a queued request's outcome to the calling thread's open `PipelineJobScope`, if any.
void tally_job_creation(const PipelineRequest& made);

// device.cpp: `create_shader_module` for a caller that holds `hash_bytes` of the bytes already (the
// shader library keeps it, `Shader::hash`), so that they are hashed once a module (T417).
ShaderModuleHandle make_shader_module(const Device& device, const unsigned char* spirv, usize bytes,
                                      u64 spirv_hash, std::string* error);

// device.cpp: the `vkCreate*Pipelines` call behind each kind, made from a request's copies, and
// the result into the caller's out-parameter (on failure: the error as the unbatched call gives
// it, the out-parameter cleared, a compute pipeline's layout destroyed). `make_pipeline` sets the
// request's `end_ns` when the driver's call returns, before the statistics' readout (R205).
VkResult make_pipeline(const Device& device, PipelineRequest& request);
bool finish_request(const Device& device, PipelineRequest& request, std::string* error);

}  // namespace engine::gfx::detail
