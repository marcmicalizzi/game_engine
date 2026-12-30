// The record of a run's pipeline requests (pipeline_record.h; gfx.md, "The record of requests";
// roadmap T417): the line's form both ways, the set several files merge into, a request made again,
// and the file a process writes. Which requests are recorded is pipeline_batch.cpp's
// (`describe_request`), where a request and its modules' names are at hand.
#include "pipeline_recorder.h"

#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/log/log.h>
#include <domain/gfx/pipeline_record.h>
#include <foundation/gpu_lock/hold_log.h>
#include <foundation/io/vfs.h>

#include <algorithm>
#include <memory>
#include <utility>

namespace engine::gfx {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_record, "gfx.pipeline_record");

bool refuse(std::string* error, std::string_view why) {
  if (error != nullptr) error->assign(why);
  return false;
}

// Which of a kind's stages a pipeline cannot be without.
u32 required_stage(PipelineKind kind) noexcept { return kind == PipelineKind::Mesh ? 1u : 0u; }

u32 device_bits_of(const RecordedPipeline& r) noexcept {
  return (r.micromaps ? detail::k_key_micromaps : 0u) |
         (r.statistics ? detail::k_key_statistics : 0u);
}

// The request the key is taken from. Its handles say only which stages are there, which is all the
// key asks of one.
detail::PipelineRequest request_of(const RecordedPipeline& r) {
  const auto stand_in = [&r](u32 stage) {
    return r.stages[stage].present() ? ShaderModuleHandle(u64{1}) : ShaderModuleHandle{};
  };
  detail::PipelineRequest out;
  out.kind = r.kind;
  for (u32 i = 0; i < 3; ++i)
    out.entries[i] = r.stages[i].entry;
  const u64 table = r.has_table ? detail::table_layout_hash(r.table) : 0;
  switch (r.kind) {
    case PipelineKind::Compute:
      out.module = stand_in(0);
      out.specialization = r.specialization;
      out.layout_hash = detail::sets_layout_hash({&table, r.has_table ? usize{1} : usize{0}});
      out.push_constant_bytes = r.push_constant_bytes;
      break;
    case PipelineKind::Graphics:
      out.graphics.vertex = stand_in(0);
      out.graphics.fragment = stand_in(1);
      out.graphics.color_format = r.color_format;
      out.graphics.depth_format = r.depth_format;
      out.graphics.cull = r.cull;
      out.graphics.depth_test = r.depth_test;
      out.graphics.depth_write = r.depth_write;
      out.graphics.depth_compare = r.depth_compare;
      out.graphics.blend = r.blend;
      out.graphics.specialization = r.specialization;
      out.layout_hash = table;
      break;
    case PipelineKind::Mesh:
      out.mesh.task = stand_in(0);
      out.mesh.mesh = stand_in(1);
      out.mesh.fragment = stand_in(2);
      out.mesh.color_format = r.color_format;
      out.mesh.depth_format = r.depth_format;
      out.mesh.cull = r.cull;
      out.mesh.depth_test = r.depth_test;
      out.mesh.depth_write = r.depth_write;
      out.mesh.depth_compare = r.depth_compare;
      out.layout_hash = table;
      break;
  }
  return out;
}

// A request less its shaders' bytes: what two builds' lines of one request share.
u64 request_identity(const RecordedPipeline& r) {
  constexpr u64 k_no_bytes[3] = {};
  u64 id = recorded_pipeline_key(r, k_no_bytes);
  for (const RecordedStage& stage : r.stages)
    id =
        hash_combine(hash_bytes(stage.module.data(), stage.module.size(), id), stage.module.size());
  return id;
}

// The line of a file whose process had more requests than it may write: no request, and no refusal.
JsonValue full_mark() {
  JsonValue mark = JsonValue::object();
  mark.set("v", k_pipeline_record_version);
  mark.set("full", true);
  return mark;
}

// ---- reading a line's fields -----------------------------------------------------------------

bool read_u32(const JsonValue& from, std::string_view name, u32& out) noexcept {
  const JsonValue* value = from.find(name);
  u64 wide = 0;
  if (value == nullptr || !value->get_u64(wide) || wide > ~u32{0}) return false;
  out = static_cast<u32>(wide);
  return true;
}

bool read_bool(const JsonValue& from, std::string_view name, bool& out) noexcept {
  const JsonValue* value = from.find(name);
  return value != nullptr && value->get_bool(out);
}

bool read_text(const JsonValue& from, std::string_view name, std::string_view& out) noexcept {
  const JsonValue* value = from.find(name);
  return value != nullptr && value->get_string(out);
}

// Sixteen lower-case hexadecimal digits, as `pipeline_key_text` writes them.
bool read_hash(const JsonValue& from, std::string_view name, u64& out) noexcept {
  std::string_view text;
  if (!read_text(from, name, text) || text.size() != PipelineKeyText::k_digits) return false;
  u64 value = 0;
  for (const char c : text) {
    u32 digit = 0;
    if (c >= '0' && c <= '9') {
      digit = static_cast<u32>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = static_cast<u32>(c - 'a') + 10u;
    } else {
      return false;
    }
    value = (value << 4) | digit;
  }
  out = value;
  return true;
}

bool read_kind(const JsonValue& line, PipelineKind& out) noexcept {
  std::string_view text;
  if (!read_text(line, "kind", text)) return false;
  for (const PipelineKind kind :
       {PipelineKind::Compute, PipelineKind::Graphics, PipelineKind::Mesh}) {
    if (text != pipeline_kind_name(kind)) continue;
    out = kind;
    return true;
  }
  return false;
}

bool read_stages(const JsonValue& line, RecordedPipeline& r) {
  const JsonValue* stages = line.find("stages");
  if (stages == nullptr || !stages->is_array() ||
      stages->size() != usize{recorded_stage_count(r.kind)})
    return false;
  u32 at = 0;
  for (const JsonValue& from : stages->as_array()) {
    RecordedStage& stage = r.stages[at++];
    if (from.is_null()) continue;
    std::string_view module;
    std::string_view entry;
    if (!read_text(from, "module", module) || !read_text(from, "entry", entry) ||
        !read_hash(from, "spirv", stage.spirv_hash) || !detail::plain_name(module) ||
        !detail::plain_name(entry))
      return false;
    stage.module.assign(module);
    stage.entry.assign(entry);
  }
  return r.stages[required_stage(r.kind)].present();
}

bool read_constants(const JsonValue& line, Specialization& out) noexcept {
  const JsonValue* pairs = line.find("constants");
  if (pairs == nullptr || !pairs->is_array() || pairs->size() > usize{k_max_specialization})
    return false;
  for (const JsonValue& pair : pairs->as_array()) {
    if (!read_u32(pair, "id", out.ids[out.count]) ||
        !read_u32(pair, "value", out.values[out.count]))
      return false;
    ++out.count;
  }
  return true;
}

bool read_table(const JsonValue& line, RecordedPipeline& r) noexcept {
  const JsonValue* table = line.find("table");
  if (table == nullptr) return false;
  if (table->is_null()) return r.kind == PipelineKind::Compute;  // the others have no other layout
  r.has_table = true;
  return read_u32(*table, "sampled_images", r.table.sampled_images) &&
         read_u32(*table, "storage_images", r.table.storage_images) &&
         read_u32(*table, "samplers", r.table.samplers) &&
         read_u32(*table, "acceleration_structures", r.table.acceleration_structures) &&
         read_u32(*table, "push_constant_bytes", r.table.push_constant_bytes);
}

// The numbers are Vulkan's own (rhi.h), which no release changes; the key says whether they are the
// ones that were written.
bool read_state(const JsonValue& line, RecordedPipeline& r) noexcept {
  const JsonValue* state = line.find("state");
  if (state == nullptr) return false;
  u32 color = 0;
  u32 depth = 0;
  u32 cull = 0;
  u32 compare = 0;
  u32 blend = 0;
  if (!read_u32(*state, "color_format", color) || !read_u32(*state, "depth_format", depth) ||
      !read_u32(*state, "cull", cull) || !read_u32(*state, "depth_compare", compare) ||
      !read_bool(*state, "depth_test", r.depth_test) ||
      !read_bool(*state, "depth_write", r.depth_write))
    return false;
  if (r.kind == PipelineKind::Graphics &&
      (!read_u32(*state, "blend", blend) || blend > static_cast<u32>(BlendMode::Alpha)))
    return false;
  r.color_format = static_cast<Format>(color);
  r.depth_format = static_cast<Format>(depth);
  r.cull = static_cast<CullMode>(cull);
  r.depth_compare = static_cast<CompareOp>(compare);
  r.blend = static_cast<BlendMode>(blend);
  return true;
}

}  // namespace

u32 recorded_stage_count(PipelineKind kind) noexcept {
  switch (kind) {
    case PipelineKind::Compute: return 1;
    case PipelineKind::Graphics: return 2;
    case PipelineKind::Mesh: return 3;
  }
  return 0;
}

void set_recorded_spirv_bytes(const Device& device, u64 bytes) noexcept {
  detail::PipelineRecorder* recorder = device.valid() ? device.handles().pipelines : nullptr;
  if (recorder != nullptr) recorder->record_spirv_bytes.store(bytes, std::memory_order_relaxed);
}

u64 recorded_pipeline_key(const RecordedPipeline& request, const u64 (&spirv)[3]) {
  return detail::pipeline_request_key(request_of(request), spirv, device_bits_of(request));
}

std::string recorded_pipeline_line(const RecordedPipeline& request) {
  return write_json(detail::recorded_pipeline_json(request), JsonWriteOptions{.pretty = false});
}

bool parse_recorded_pipeline(std::string_view line, RecordedPipeline& out, std::string* error) {
  JsonValue from;
  if (!parse_json(line, from, JsonParseOptions{.refuse_duplicate_keys = true}).ok ||
      !from.is_object())
    return refuse(error, "not a line of a pipeline record");
  u32 version = 0;
  if (!read_u32(from, "v", version)) return refuse(error, "a line that says no version");
  if (version != k_pipeline_record_version) {
    return refuse(error, "a line of version " + std::to_string(version) + "; this build reads " +
                             std::to_string(k_pipeline_record_version));
  }
  RecordedPipeline r;
  if (!read_kind(from, r.kind)) return refuse(error, "no kind this build knows");
  if (!read_hash(from, "key", r.key)) return refuse(error, "no key");
  if (!read_stages(from, r)) return refuse(error, "its stages do not read");
  if (!read_table(from, r)) return refuse(error, "its table does not read");
  const JsonValue* device = from.find("device");
  if (device == nullptr || !read_bool(*device, "micromaps", r.micromaps) ||
      !read_bool(*device, "statistics", r.statistics))
    return refuse(error, "its device's facts do not read");
  if (r.kind != PipelineKind::Mesh && !read_constants(from, r.specialization))
    return refuse(error, "its constants do not read");
  if (r.kind == PipelineKind::Compute) {
    if (!read_u32(from, "push_constant_bytes", r.push_constant_bytes))
      return refuse(error, "its push constants do not read");
  } else if (!read_state(from, r)) {
    return refuse(error, "its state does not read");
  }
  const u64 spirv[3] = {r.stages[0].spirv_hash, r.stages[1].spirv_hash, r.stages[2].spirv_hash};
  if (recorded_pipeline_key(r, spirv) != r.key)
    return refuse(error, "its fields do not give the key it says");
  out = std::move(r);
  return true;
}

// ---- the set ---------------------------------------------------------------------------------

bool PipelineRecord::add(const RecordedPipeline& request) {
  const auto [place, added] = index_.try_emplace(request_identity(request), requests_.size());
  if (added) {
    requests_.push_back(request);
  } else {
    requests_[place->second] = request;
  }
  return added;
}

void PipelineRecord::read_text(std::string_view text, PipelineRecordRead& report) {
  const std::string mark = write_json(full_mark(), JsonWriteOptions{.pretty = false});
  while (!text.empty()) {
    const usize end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);  // a copy made by hand
    if (line.empty()) continue;
    if (line == mark) {
      ++report.full;
      continue;
    }
    ++report.lines;
    RecordedPipeline request;
    std::string why;
    if (parse_recorded_pipeline(line, request, &why)) {
      add(request);
      continue;
    }
    if (report.refused++ == 0) report.first_refusal = std::move(why);
  }
}

bool PipelineRecord::read(std::string_view path, PipelineRecordRead& report) {
  const auto read_one = [this, &report](std::string_view file) {
    std::string bytes;
    if (io::read_file(file, bytes) != io::Status::Ok) return false;
    ++report.files;
    read_text(bytes, report);
    return true;
  };
  Vector<io::DirEntry> entries;
  const io::Status listed = io::list_directory(path, entries);
  if (listed == io::Status::NotDirectory) return read_one(path);
  if (listed != io::Status::Ok) return false;
  bool whole = true;
  for (const io::DirEntry& entry : entries) {
    if (entry.is_directory || !entry.name.ends_with(".jsonl")) continue;
    whole = read_one(io::join_path(path, entry.name)) && whole;
  }
  return whole;
}

std::string PipelineRecord::text() const {
  Vector<std::string> lines;
  lines.reserve(requests_.size());
  for (const RecordedPipeline& request : requests_)
    lines.push_back(recorded_pipeline_line(request));
  std::sort(lines.begin(), lines.end());
  std::string out;
  for (const std::string& line : lines) {
    out += line;
    out += '\n';
  }
  return out;
}

// ---- a request made again --------------------------------------------------------------------

bool create_recorded_pipeline(const Device& device, const RecordedPipeline& request,
                              const ShaderModuleHandle (&modules)[3], const BindlessSet* table,
                              RecordedPipelineHandles& out, std::string* error) {
  const detail::PipelineRecorder* recorder = device.valid() ? device.handles().pipelines : nullptr;
  if (recorder == nullptr) return refuse(error, "no device");
  if (recorder->key_bits != device_bits_of(request))
    return refuse(error, "recorded on a device whose micromaps or statistics flag differ");
  for (u32 i = 0; i < 3; ++i) {
    if (request.stages[i].present() && !modules[i])
      return refuse(error, "no module for " + request.stages[i].module);
  }
  if (!request.stages[required_stage(request.kind)].present())
    return refuse(error, "a request without its first stage");
  if (request.has_table && (table == nullptr || !(table->capacity() == request.table)))
    return refuse(error, "recorded with a bindless table of other capacities");
  if (!request.has_table && request.kind != PipelineKind::Compute)
    return refuse(error, "a graphics request without a bindless table");
  // An absent stage is asked for as it was: no module, whatever the caller's array holds there.
  const auto module_of = [&](u32 stage) {
    return request.stages[stage].present() ? modules[stage] : ShaderModuleHandle{};
  };
  switch (request.kind) {
    case PipelineKind::Compute: {
      const DescriptorSetLayoutHandle set =
          request.has_table ? table->layout() : DescriptorSetLayoutHandle{};
      return create_compute_pipeline(device, module_of(0), request.stages[0].entry.c_str(),
                                     {&set, request.has_table ? usize{1} : usize{0}},
                                     request.push_constant_bytes, request.specialization,
                                     out.compute, error);
    }
    case PipelineKind::Graphics: {
      GraphicsPipelineDesc desc;
      desc.vertex = module_of(0);
      desc.vertex_entry = request.stages[0].entry.c_str();
      desc.fragment = module_of(1);
      desc.fragment_entry = request.stages[1].entry.c_str();
      desc.layout = table->pipeline_layout();
      desc.color_format = request.color_format;
      desc.depth_format = request.depth_format;
      desc.cull = request.cull;
      desc.depth_test = request.depth_test;
      desc.depth_write = request.depth_write;
      desc.depth_compare = request.depth_compare;
      desc.blend = request.blend;
      desc.specialization = request.specialization;
      return create_graphics_pipeline(device, desc, out.pipeline, error);
    }
    case PipelineKind::Mesh: {
      MeshPipelineDesc desc;
      desc.task = module_of(0);
      desc.task_entry = request.stages[0].entry.c_str();
      desc.mesh = module_of(1);
      desc.mesh_entry = request.stages[1].entry.c_str();
      desc.fragment = module_of(2);
      desc.fragment_entry = request.stages[2].entry.c_str();
      desc.layout = table->pipeline_layout();
      desc.color_format = request.color_format;
      desc.depth_format = request.depth_format;
      desc.cull = request.cull;
      desc.depth_test = request.depth_test;
      desc.depth_write = request.depth_write;
      desc.depth_compare = request.depth_compare;
      return create_mesh_pipeline(device, desc, out.pipeline, error);
    }
  }
  return refuse(error, "no such kind");
}

void destroy_recorded_pipeline(const Device& device, RecordedPipelineHandles& handles) noexcept {
  destroy_compute_pipeline(device, handles.compute);
  if (handles.pipeline) destroy_pipeline(device, handles.pipeline);
  handles.pipeline = {};
}

namespace detail {

// A shader's name or an entry point's: a letter, digit, `_`, `-` or `.`, and nothing else, so that
// no path is ever one (the repository is public, and a record may be kept beside a gate's logs).
bool plain_name(std::string_view name) noexcept {
  constexpr usize k_longest = 128;
  if (name.empty() || name.size() > k_longest) return false;
  for (const char c : name) {
    const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                       c == '_' || c == '-' || c == '.';
    if (!plain) return false;
  }
  return true;
}

JsonValue recorded_pipeline_json(const RecordedPipeline& r) {
  JsonValue line = JsonValue::object();
  line.set("v", k_pipeline_record_version);
  line.set("kind", pipeline_kind_name(r.kind));
  line.set("key", pipeline_key_text(r.key).view());
  JsonValue stages = JsonValue::array();
  for (u32 i = 0; i < recorded_stage_count(r.kind); ++i) {
    JsonValue stage;  // null: a stage the pipeline has not
    if (r.stages[i].present()) {
      stage = JsonValue::object();
      stage.set("module", r.stages[i].module);
      stage.set("entry", r.stages[i].entry);
      stage.set("spirv", pipeline_key_text(r.stages[i].spirv_hash).view());
    }
    stages.push_back(std::move(stage));
  }
  line.set("stages", std::move(stages));
  JsonValue table;
  if (r.has_table) {
    table = JsonValue::object();
    table.set("sampled_images", r.table.sampled_images);
    table.set("storage_images", r.table.storage_images);
    table.set("samplers", r.table.samplers);
    table.set("acceleration_structures", r.table.acceleration_structures);
    table.set("push_constant_bytes", r.table.push_constant_bytes);
  }
  line.set("table", std::move(table));
  JsonValue device = JsonValue::object();
  device.set("micromaps", r.micromaps);
  device.set("statistics", r.statistics);
  line.set("device", std::move(device));
  if (r.kind != PipelineKind::Mesh) {
    JsonValue constants = JsonValue::array();
    for (u32 i = 0; i < r.specialization.count; ++i) {
      JsonValue pair = JsonValue::object();
      pair.set("id", r.specialization.ids[i]);
      pair.set("value", r.specialization.values[i]);
      constants.push_back(std::move(pair));
    }
    line.set("constants", std::move(constants));
  }
  if (r.kind == PipelineKind::Compute) {
    line.set("push_constant_bytes", r.push_constant_bytes);
    return line;
  }
  JsonValue state = JsonValue::object();
  state.set("color_format", static_cast<u32>(r.color_format));
  state.set("depth_format", static_cast<u32>(r.depth_format));
  state.set("cull", static_cast<u32>(r.cull));
  state.set("depth_test", r.depth_test);
  state.set("depth_write", r.depth_write);
  state.set("depth_compare", static_cast<u32>(r.depth_compare));
  if (r.kind == PipelineKind::Graphics) state.set("blend", static_cast<u32>(r.blend));
  line.set("state", std::move(state));
  return line;
}

bool PipelineRecordFile::wants(u64 key) {
  const std::lock_guard<std::mutex> lock(mutex_);
  if (unwritable_ || written_.contains(key)) return false;
  if (written_.size() < max_lines_) return true;
  turn_away();
  return false;
}

void PipelineRecordFile::append(u64 key, const JsonValue& line) {
  const std::lock_guard<std::mutex> lock(mutex_);
  // Asked again: two threads may have asked for one pipeline before either was made, and a batch
  // may have asked for more than there was room left for.
  if (unwritable_ || written_.contains(key)) return;
  if (written_.size() >= max_lines_) {
    turn_away();
    return;
  }
  if (write(line)) written_.insert(key);
}

u64 PipelineRecordFile::turned_away() {
  const std::lock_guard<std::mutex> lock(mutex_);
  return turned_away_;
}

bool PipelineRecordFile::write(const JsonValue& line) {
  if (gpu_lock::append_log_event(path_, line)) return true;
  unwritable_ = true;
  ENGINE_LOG_WARN(log_record, "pipeline record's file does not open: nothing more recorded",
                  log::field("file", path_), log::field("lines", written_.size()));
  return false;
}

void PipelineRecordFile::turn_away() {
  ++turned_away_;
  if (turned_away_ == 1 && !write(full_mark())) return;
  // At 1, 2, 4, 8 and so on: the count is said, and a fault that asks for ever does not fill a log.
  if ((turned_away_ & (turned_away_ - 1)) != 0) return;
  ENGINE_LOG_WARN(log_record, "pipeline record full: requests go unrecorded",
                  log::field("lines", written_.size()), log::field("turned_away", turned_away_));
}

PipelineRecordFile* pipeline_record_file(std::string_view directory) {
  if (directory.empty() || directory == "0") return nullptr;
  if (!io::is_absolute_path(directory)) {
    ENGINE_LOG_WARN(log_record, "ENGINE_PIPELINE_RECORD is not an absolute path: nothing recorded",
                    log::field("value", directory));
    return nullptr;
  }
  if (const io::Status made = io::make_directories(directory); made != io::Status::Ok) {
    ENGINE_LOG_WARN(log_record, "pipeline record's directory not made: nothing recorded",
                    log::field("directory", directory), log::field("error", io::status_name(made)));
    return nullptr;
  }
  // The program and the process as the hold log names them.
  const JsonValue self = gpu_lock::log_event("");
  std::string_view program;
  u64 pid = 0;
  if (const JsonValue* exe = self.find("exe")) (void)exe->get_string(program);
  if (const JsonValue* number = self.find("pid")) (void)number->get_u64(pid);
  if (program.ends_with(".exe")) program.remove_suffix(4);
  if (program.empty()) program = "engine";
  std::string name(program);
  name += '-';
  name += std::to_string(pid);
  name += ".jsonl";
  std::string path = io::join_path(directory, name);

  struct Files {
    std::mutex mutex;
    Vector<std::unique_ptr<PipelineRecordFile>> open;
  };
  static Files files;
  const std::lock_guard<std::mutex> lock(files.mutex);
  for (const std::unique_ptr<PipelineRecordFile>& file : files.open) {
    if (file->path() == path) return file.get();
  }
  files.open.push_back(std::make_unique<PipelineRecordFile>(std::move(path)));
  return files.open.back().get();
}

}  // namespace detail

}  // namespace engine::gfx
