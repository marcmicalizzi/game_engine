#pragma once

// **The record of a run's pipeline requests** (roadmap T417; gfx.md, "The record of requests"):
// what a run asked the driver to compile, written down so that a later tool can ask for the same
// against a build's shaders with none of the run's programs started. Behind a switch, and off:
//
//   ENGINE_PIPELINE_RECORD=<an absolute directory>
//
// Each process then writes the requests of its devices to a file of its own there, one JSON line a
// request; the reader below merges any number of such files into one set. The parsing half opens no
// device, so a tool reads a record before it takes the GPU lock.
//
// **What a line holds** is every input of `PipelineCreation::key` (pipeline_batch.h) in words a
// second build understands: a module by its name in the shader library, never by a handle, and a
// bindless table by its capacities. What the driver compiles is the shaders' own bytes, which a
// line does not carry: whoever makes the request again brings its own build's, found by the
// module's name. The hash in the line is a note of what the recording build had, and **nothing asks
// that the next build's agree**, since a night whose shaders changed is what a record is kept for.
// No path, no environment value, no process and no time is in a line, so that a request's line is
// the same bytes from any program.

#include <core/base/types.h>
#include <core/containers/hash_map.h>
#include <core/containers/vector.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/rhi.h>

#include <string>
#include <string_view>

namespace engine::gfx {

inline constexpr const char* k_pipeline_record_env = "ENGINE_PIPELINE_RECORD";

// The first field a reader looks at. Raised when a line's fields change or change their meaning,
// and when the key gains an input: a reader refuses every other version and guesses at none.
inline constexpr u32 k_pipeline_record_version = 1;

// The requests worth a line: those whose modules hold this much SPIR-V together. By size, because
// gfx knows no module of the renderer's by name, and because a request's time says nothing in a run
// whose cache is warm, which is every run after the first. In one gate's debug suite of 2026-12 the
// requests at or over it were a third of the creations and all but 0.2 % of the seconds spent in
// creations of a second or more.
inline constexpr u64 k_recorded_spirv_bytes = 256 * 1024;

// A process writes at most this many lines. The first request past them puts a mark in the file,
// which a reader counts (`PipelineRecordRead::full`), and the log says how many were turned away.
// In that suite no test executable named more than twenty-six different modules and entry points
// over the size above, so what reaches this is a fault: a constant with a different value every
// time, say. Provisional: that suite's log had no key, so how many variants of those a process asks
// for was not counted; the first record of a whole suite says it.
inline constexpr u32 k_pipeline_record_max_lines = 4096;

// The size above, for one device: a case's seam, which records a small shader. Nothing outside a
// test calls it.
void set_recorded_spirv_bytes(const Device& device, u64 bytes) noexcept;

// One stage of a recorded request; one the pipeline has not has no module.
struct RecordedStage {
  std::string module;  // the shader library's name for it (`name_shader_module`)
  std::string entry;
  u64 spirv_hash = 0;  // `Shader::hash` of the bytes the recording build had
  bool present() const noexcept { return !module.empty(); }
};

// How many stages a kind can have, and how `RecordedPipeline::stages` is ordered: compute 1; vertex
// and fragment; task, mesh and fragment.
u32 recorded_stage_count(PipelineKind kind) noexcept;

struct RecordedPipeline {
  PipelineKind kind = PipelineKind::Compute;
  RecordedStage stages[3];
  Specialization specialization;  // compute and graphics, the pairs in the order they were given
  // The layout. `has_table`: a bindless table's of these granted capacities, which every graphics
  // and mesh request has; a compute request without one has no set at all.
  bool has_table = false;
  BindlessConfig table;
  u32 push_constant_bytes = 0;  // compute; the others' are the table's
  // Graphics and mesh; `blend` is graphics' alone.
  Format color_format = Format::Undefined;
  Format depth_format = Format::Undefined;
  CullMode cull = CullMode::None;
  bool depth_test = false;
  bool depth_write = false;
  CompareOp depth_compare = CompareOp::GreaterOrEqual;
  BlendMode blend = BlendMode::None;
  // The two facts of the recording device that enter every create call: opacity micromaps enabled,
  // and pipelines made to be asked for their statistics. A device that differs makes other
  // pipelines.
  bool micromaps = false;
  bool statistics = false;
  // `PipelineCreation::key` of the request as it was recorded.
  u64 key = 0;
};

// The key a creation of `request` has when its stages' SPIR-V has these hashes (in the order of
// `RecordedPipeline::stages`; one for a stage it has not is not read). With the hashes the record
// holds it is `request.key`; with another build's it is what that build's creation is logged under,
// which is how a warm-up is held against the run that follows it.
u64 recorded_pipeline_key(const RecordedPipeline& request, const u64 (&spirv)[3]);

// One request as one line, without its newline: compact JSON, the members sorted.
std::string recorded_pipeline_line(const RecordedPipeline& request);

// Reads one line. False, with why in `error` and `out` left alone, for text that is no such line, a
// line of another version, one that lacks a field, and **one whose fields do not give the key it
// says**: the key is taken again here from what was read, with the hashes the line itself holds, so
// a field written wrong, read wrong or edited by hand is a refused line and never another pipeline
// compiled in its place, while a line older than its shader reads as well as it ever did. The one
// field the key cannot answer for is a module's name, which the driver never sees.
bool parse_recorded_pipeline(std::string_view line, RecordedPipeline& out,
                             std::string* error = nullptr);

// What a read found.
struct PipelineRecordRead {
  u32 files = 0;
  u32 lines = 0;    // with something in them, the marks below apart
  u32 refused = 0;  // of those; a process killed in mid-write leaves one at its file's end
  u32 full = 0;     // marks of a process that had more requests than `k_pipeline_record_max_lines`
  std::string first_refusal;
};

// A set of requests, merged from any number of files. One request is there once: two lines that
// differ in nothing but their shaders' bytes (the hashes, and so the key) are one request of two
// builds, and the one added later stands. So a kept record takes a newer run's over it, and a
// request whose shader has changed since is still there to be made.
class PipelineRecord {
 public:
  // False when it took the place of one that was there.
  bool add(const RecordedPipeline& request);
  // Every line of `text`, refused ones counted and passed over. A full process's mark is counted
  // in `report` and not kept: whoever writes the set out again says from there that it was cut.
  void read_text(std::string_view text, PipelineRecordRead& report);
  // One file, or every `*.jsonl` of a directory in the order of their names. False when `path` or a
  // file in it could not be read; what was read stays.
  bool read(std::string_view path, PipelineRecordRead& report);

  const Vector<RecordedPipeline>& requests() const noexcept { return requests_; }
  // The set as a file, its lines sorted: the same bytes whatever order they were added in.
  std::string text() const;

 private:
  Vector<RecordedPipeline> requests_;
  HashMap<u64, u32> index_;  // a request less its shaders' bytes, to its place above
};

// What `create_recorded_pipeline` makes: `compute` for a compute request, `pipeline` for another.
struct RecordedPipelineHandles {
  ComputePipeline compute;
  PipelineHandle pipeline;
};

// Asks `device` for a recorded pipeline: `modules` are the present stages' modules, found by the
// names in the request, and `table` a bindless table of the request's capacities, or null for a
// request without one. Inside a `PipelineBatch` it is recorded for the batch like any creation, and
// `out` has to stay where it is until the batch's end. False, with why in `error`, when the driver
// refuses it, when a module it needs is null, when the table is not of those capacities (a device
// grants less than another asked), and on a device whose micromaps or statistics flag differ from
// the request's, where the driver would be asked for something else.
bool create_recorded_pipeline(const Device& device, const RecordedPipeline& request,
                              const ShaderModuleHandle (&modules)[3], const BindlessSet* table,
                              RecordedPipelineHandles& out, std::string* error = nullptr);
void destroy_recorded_pipeline(const Device& device, RecordedPipelineHandles& handles) noexcept;

}  // namespace engine::gfx
