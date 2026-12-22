// The record of a run's pipeline requests (pipeline_record.h; gfx.md, "The record of requests";
// roadmap T417): a line gives its request back under the key the creation was logged with, several
// processes' files merge into one set, a line that is not this build's is refused, and a run that
// does not ask records nothing. A request is described and recorded by the device's recorder alone
// (pipeline_recorder.h), so all but the last two cases open no device.
#include "../src/pipeline_recorder.h"
#include "raster_path.h"

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/pipeline_record.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_temp_dir.h>

#include <filesystem>
#include <fstream>
#include <shaders/terrain_material_probe.spv.h>
#include <shaders/triangle.spv.h>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

using namespace engine;
using gfx::detail::PipelineRecorder;
using gfx::detail::PipelineRecordFile;
using gfx::detail::PipelineRequest;

namespace {

constexpr gfx::ShaderModuleHandle k_vertex{u64{0x10}};
constexpr gfx::ShaderModuleHandle k_resolve{u64{0x11}};
constexpr gfx::ShaderModuleHandle k_task{u64{0x12}};
constexpr gfx::ShaderModuleHandle k_small{u64{0x13}};
constexpr gfx::ShaderModuleHandle k_unnamed{u64{0x14}};
constexpr gfx::ShaderModuleHandle k_from_a_path{u64{0x15}};
constexpr gfx::DescriptorSetLayoutHandle k_table_set{u64{0x20}};
constexpr gfx::DescriptorSetLayoutHandle k_other_set{u64{0x21}};
constexpr gfx::PipelineLayoutHandle k_table_layout{u64{0x30}};
constexpr gfx::PipelineLayoutHandle k_other_layout{u64{0x31}};

// The recorder of a device that made these modules and one bindless table, writing to `file`.
// `build` stands in every module's hash: two builds of the same shaders.
struct Recording {
  PipelineRecorder recorder;

  explicit Recording(PipelineRecordFile* file, u64 build = 1) {
    recorder.record = file;
    add(k_vertex, "scene_vertex", 4096, 0x1000 + build);
    add(k_resolve, "visibility_resolve_rt", 2 * gfx::k_recorded_spirv_bytes, 0x2000 + build);
    add(k_task, "scene_task", 4096, 0x3000 + build);
    add(k_small, "overlay", 4096, 0x4000 + build);
    add(k_unnamed, "", 2 * gfx::k_recorded_spirv_bytes, 0x5000 + build);
    add(k_from_a_path, "shaders/resolve", 2 * gfx::k_recorded_spirv_bytes, 0x6000 + build);
    gfx::BindlessConfig granted;
    granted.sampled_images = 1024;
    granted.acceleration_structures = 16;
    gfx::detail::register_layout(recorder,
                                 {k_table_set.bits(), k_table_layout.bits(),
                                  gfx::detail::table_layout_hash(granted), granted});
  }

  void add(gfx::ShaderModuleHandle module, const char* name, u64 bytes, u64 hash) {
    gfx::detail::register_module(recorder, module, bytes, hash);
    recorder.modules.back().name = name;  // as `name_shader_module` does, given a device
  }

  // Asks for a pipeline and has it made: the request as the recorder described it.
  PipelineRequest make(PipelineRequest request) {
    gfx::detail::describe_request(recorder, request);
    gfx::detail::record_creation(recorder, request, false);
    return request;
  }
};

PipelineRequest compute_request(Recording& from, bool with_table) {
  PipelineRequest r;
  r.kind = gfx::PipelineKind::Compute;
  r.module = k_resolve;
  r.entries[0] = "shade_main";
  r.specialization.set(41, 7).set(3, 0xfffffff0u);  // not in the order of their ids
  r.push_constant_bytes = 16;
  const gfx::DescriptorSetLayoutHandle sets[] = {k_table_set};
  r.layout_hash = gfx::detail::set_layouts_hash(
      from.recorder, {sets, with_table ? usize{1} : usize{0}}, &r.layout_facts);
  return r;
}

PipelineRequest graphics_request() {
  PipelineRequest r;
  r.kind = gfx::PipelineKind::Graphics;
  r.graphics.vertex = k_vertex;
  r.graphics.fragment = k_resolve;
  r.graphics.layout = k_table_layout;
  r.graphics.color_format = gfx::Format::R16G16B16A16Sfloat;
  r.graphics.depth_format = gfx::Format::D32Sfloat;
  r.graphics.cull = gfx::CullMode::Back;
  r.graphics.depth_test = true;
  r.graphics.depth_compare = gfx::CompareOp::Equal;
  r.graphics.blend = gfx::BlendMode::Alpha;
  r.graphics.specialization.set(2, 1);
  r.entries[0] = "vs_main";
  r.entries[1] = "fs_shade";
  return r;
}

PipelineRequest mesh_request(bool with_task) {
  PipelineRequest r;
  r.kind = gfx::PipelineKind::Mesh;
  if (with_task) r.mesh.task = k_task;
  r.mesh.mesh = k_vertex;
  r.mesh.fragment = k_resolve;
  r.mesh.layout = k_table_layout;
  r.mesh.color_format = gfx::Format::R8G8B8A8Unorm;
  r.mesh.depth_write = true;
  r.entries[0] = "task_main";
  r.entries[1] = "mesh_main";
  r.entries[2] = "fs_main";
  return r;
}

Vector<std::string> lines_of(const std::string& path) {
  Vector<std::string> out;
  std::ifstream in(path, std::ios::binary);
  std::string line;
  while (std::getline(in, line))
    out.push_back(line);
  return out;
}

std::string line_text(const PipelineRequest& request) {
  return write_json(request.record_line, JsonWriteOptions{.pretty = false});
}

// Why a line is refused; "" for one that is read.
std::string refusal(std::string_view line) {
  gfx::RecordedPipeline out;
  std::string why;
  return gfx::parse_recorded_pipeline(line, out, &why) ? std::string() : why;
}

usize files_in(const std::string& directory) {
  std::error_code ec;
  usize count = 0;
  for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end;
       it.increment(ec))
    ++count;
  return count;
}

}  // namespace

// Fails when a field the key is taken from is not in the line, or is read back as another value.
// It cannot pass by accident: `request.key` is taken by stage 0's function from the engine's own
// description, before there is a line, and the key it is held against is taken from nothing but
// what the parser gave back; the two agree only if every input came through. The keys are held
// apart from each other, so a key that ignored its request would fail too.
TEST_CASE("pipeline record: a line gives back its request, under the key it was made with") {
  const test::TempDir tmp("gfx_pipeline_record");
  REQUIRE(tmp.ok());
  PipelineRecordFile file(tmp.file("engine-1.jsonl"));
  Recording run(&file);
  run.recorder.key_bits = gfx::detail::k_key_micromaps;
  PipelineRecordFile next_file(tmp.file("next-1.jsonl"));  // so that its keys are taken
  Recording next_build(&next_file, 2);
  next_build.recorder.key_bits = gfx::detail::k_key_micromaps;

  PipelineRequest depth_only = graphics_request();
  depth_only.graphics.fragment = {};
  depth_only.graphics.vertex = k_resolve;
  const PipelineRequest asked[] = {compute_request(run, false), compute_request(run, true),
                                   graphics_request(),          depth_only,
                                   mesh_request(true),          mesh_request(false)};
  Vector<u64> keys;
  for (const PipelineRequest& request : asked) {
    CAPTURE(keys.size());
    const PipelineRequest made = run.make(request);
    REQUIRE(made.key != 0);
    REQUIRE_FALSE(made.record_line.is_null());
    const std::string line = line_text(made);
    gfx::RecordedPipeline read;
    std::string why;
    REQUIRE_MESSAGE(gfx::parse_recorded_pipeline(line, read, &why), why << " in " << line);
    CHECK(read.key == made.key);
    const u64 spirv[3] = {read.stages[0].spirv_hash, read.stages[1].spirv_hash,
                          read.stages[2].spirv_hash};
    CHECK(gfx::recorded_pipeline_key(read, spirv) == made.key);
    CHECK(gfx::recorded_pipeline_line(read) == line);
    for (const u64 earlier : keys)
      CHECK(earlier != made.key);
    keys.push_back(made.key);

    // The next build's shaders, found by the names in the line: the key that build logs.
    u64 next[3] = {};
    for (u32 i = 0; i < 3; ++i) {
      for (const gfx::detail::ModuleName& m : next_build.recorder.modules) {
        if (read.stages[i].present() && m.name == read.stages[i].module) next[i] = m.spirv_hash;
      }
    }
    PipelineRequest rebuilt = request;
    gfx::detail::describe_request(next_build.recorder, rebuilt);
    REQUIRE(rebuilt.key != 0);
    CHECK(rebuilt.key != made.key);
    CHECK(gfx::recorded_pipeline_key(read, next) == rebuilt.key);
  }

  // The words of one line, against the request it was written from.
  const Vector<std::string> lines = lines_of(file.path());
  REQUIRE(lines.size() == 6);
  gfx::RecordedPipeline drawn;
  REQUIRE(gfx::parse_recorded_pipeline(lines[2], drawn));
  CHECK((drawn.kind == gfx::PipelineKind::Graphics));
  CHECK(drawn.stages[0].module == "scene_vertex");
  CHECK(drawn.stages[1].module == "visibility_resolve_rt");
  CHECK(drawn.stages[1].entry == "fs_shade");
  CHECK_FALSE(drawn.stages[2].present());
  CHECK((drawn.color_format == gfx::Format::R16G16B16A16Sfloat));
  CHECK((drawn.depth_compare == gfx::CompareOp::Equal));
  CHECK((drawn.blend == gfx::BlendMode::Alpha));
  CHECK(drawn.depth_test);
  CHECK_FALSE(drawn.depth_write);
  CHECK(drawn.has_table);
  CHECK(drawn.table.sampled_images == 1024);
  CHECK(drawn.micromaps);
  CHECK_FALSE(drawn.statistics);
  gfx::RecordedPipeline computed;
  REQUIRE(gfx::parse_recorded_pipeline(lines[0], computed));
  CHECK_FALSE(computed.has_table);
  CHECK(computed.push_constant_bytes == 16);
  REQUIRE(computed.specialization.count == 2);
  CHECK(computed.specialization.ids[0] == 41);  // the order they were given in
  CHECK(computed.specialization.values[1] == 0xfffffff0u);
}

// Fails when the reader takes a line it was not written for: another version's, one whose fields
// were changed under its key, one cut short, or one that names a path.
TEST_CASE("pipeline record: a line of another version, or one its key contradicts, is refused") {
  const test::TempDir tmp("gfx_pipeline_record");
  REQUIRE(tmp.ok());
  PipelineRecordFile file(tmp.file("engine-1.jsonl"));
  Recording run(&file);
  const PipelineRequest made = run.make(graphics_request());
  REQUIRE_FALSE(made.record_line.is_null());
  const std::string good = line_text(made);
  REQUIRE(refusal(good) == "");

  const auto with = [&made](const char* name, JsonValue value) {
    JsonValue line = made.record_line;
    line.set(name, std::move(value));
    return write_json(line, JsonWriteOptions{.pretty = false});
  };
  const std::string newer = refusal(with("v", gfx::k_pipeline_record_version + 1));
  CHECK_MESSAGE(newer.find("version") != std::string::npos, newer);
  CHECK(refusal(with("v", JsonValue())) != "");

  // Every member taken away in turn: none is one the reader does without.
  for (const char* name : {"kind", "key", "stages", "table", "device", "constants", "state"}) {
    CAPTURE(name);
    CHECK(refusal(with(name, JsonValue())) != "");
  }

  // One field changed and the key left as it was, which is how a wrong pipeline would be compiled.
  JsonValue state = *made.record_line.find("state");
  state.set("depth_write", true);
  const std::string changed = refusal(with("state", std::move(state)));
  CHECK_MESSAGE(changed.find("key") != std::string::npos, changed);

  JsonValue stages = *made.record_line.find("stages");
  stages[usize{1}].set("module", "D:/somewhere/resolve");
  CHECK(refusal(with("stages", std::move(stages))) != "");

  CHECK(refusal(std::string_view(good).substr(0, good.size() / 2)) != "");
  CHECK(refusal("[]") != "");
  CHECK(refusal("") != "");

  // A refused line is counted and named, and the lines round it are read.
  gfx::PipelineRecord record;
  gfx::PipelineRecordRead report;
  record.read_text(with("v", gfx::k_pipeline_record_version + 1) + "\n" + good + "\n\n", report);
  CHECK(report.lines == 2);
  CHECK(report.refused == 1);
  CHECK(report.first_refusal == newer);
  CHECK(record.requests().size() == 1);
}

// Fails when two processes that asked for the same pipelines leave a set that holds one twice, or
// loses one only one of them asked for, or whose bytes depend on which file was read first.
TEST_CASE("pipeline record: two processes' files merge into one set") {
  const test::TempDir tmp("gfx_pipeline_record");
  REQUIRE(tmp.ok());
  PipelineRecordFile first(tmp.file("engine_view-1.jsonl"));
  PipelineRecordFile second(tmp.file("engine_view-2.jsonl"));
  Recording one(&first);
  Recording two(&second);
  one.make(graphics_request());
  one.make(mesh_request(true));
  two.make(compute_request(two, true));
  two.make(graphics_request());
  REQUIRE(lines_of(first.path()).size() == 2);
  REQUIRE(lines_of(second.path()).size() == 2);
  // A request's line is the same bytes whichever process wrote it.
  CHECK(lines_of(first.path())[0] == lines_of(second.path())[1]);

  gfx::PipelineRecord record;
  gfx::PipelineRecordRead report;
  REQUIRE(record.read(tmp.path(), report));
  CHECK(report.files == 2);
  CHECK(report.lines == 4);
  CHECK_MESSAGE(report.refused == 0, report.first_refusal);
  CHECK(record.requests().size() == 3);

  gfx::PipelineRecord other_way;
  gfx::PipelineRecordRead ignored;
  REQUIRE(other_way.read(second.path(), ignored));
  REQUIRE(other_way.read(first.path(), ignored));
  CHECK(other_way.text() == record.text());

  // What the set writes is a record like any other.
  gfx::PipelineRecord again;
  gfx::PipelineRecordRead of_text;
  again.read_text(record.text(), of_text);
  CHECK(of_text.refused == 0);
  CHECK(again.text() == record.text());

  gfx::PipelineRecordRead none;
  CHECK_FALSE(again.read(tmp.file("not-there"), none));
}

// Fails when a changed shader leaves its request in the set twice, as a line a build and a line a
// changed build, or when the older one is the one that stays.
TEST_CASE("pipeline record: a request whose shader changed is one request, the later line's") {
  const test::TempDir tmp("gfx_pipeline_record");
  REQUIRE(tmp.ok());
  PipelineRecordFile kept(tmp.file("kept.jsonl"));
  PipelineRecordFile fresh(tmp.file("fresh.jsonl"));
  Recording before(&kept, 1);
  Recording after(&fresh, 2);
  const u64 old_key = before.make(graphics_request()).key;
  before.make(mesh_request(false));
  const u64 new_key = after.make(graphics_request()).key;
  REQUIRE(old_key != new_key);

  gfx::PipelineRecord record;
  gfx::PipelineRecordRead report;
  REQUIRE(record.read(kept.path(), report));
  REQUIRE(record.read(fresh.path(), report));
  REQUIRE(record.requests().size() == 2);  // the mesh request the later run did not make is kept
  CHECK(record.requests()[0].key == new_key);
}

// Fails when a request is written twice by one process, or one that should have no line gets one.
TEST_CASE("pipeline record: a key has one line, and what the record cannot say has none") {
  const test::TempDir tmp("gfx_pipeline_record");
  REQUIRE(tmp.ok());
  PipelineRecordFile file(tmp.file("engine-1.jsonl"));
  Recording run(&file);
  const auto lines = [&file] { return lines_of(file.path()).size(); };
  run.make(graphics_request());
  CHECK(lines() == 1);
  // The same again: from this device, from a second one, and from two that were asked for before
  // either was made, as a batch's are.
  CHECK(run.make(graphics_request()).record_line.is_null());
  Recording second_device(&file);
  second_device.make(graphics_request());
  CHECK(lines() == 1);
  PipelineRequest twice[2] = {mesh_request(true), mesh_request(true)};
  for (PipelineRequest& request : twice)
    gfx::detail::describe_request(run.recorder, request);
  for (const PipelineRequest& request : twice) {
    CHECK_FALSE(request.record_line.is_null());
    gfx::detail::record_creation(run.recorder, request, true);
  }
  CHECK(lines() == 2);

  // None of these: under the size, a module nobody named, a name that is a path, layouts that are
  // no bindless table's, a reload's, and one the driver refused.
  PipelineRequest request = graphics_request();
  request.graphics.fragment = k_small;
  run.make(request);
  request.graphics.fragment = k_unnamed;
  run.make(request);
  request.graphics.fragment = k_from_a_path;
  run.make(request);
  request = graphics_request();
  request.graphics.layout = k_other_layout;
  run.make(request);
  request = compute_request(run, false);
  const gfx::DescriptorSetLayoutHandle own[] = {k_other_set};
  request.layout_hash = gfx::detail::set_layouts_hash(run.recorder, own, &request.layout_facts);
  run.make(request);
  {
    const gfx::PipelineReloadScope reload;
    run.make(mesh_request(false));
  }
  CHECK(lines() == 2);
  request = mesh_request(false);
  gfx::detail::describe_request(run.recorder, request);
  CHECK_FALSE(request.record_line.is_null());
  request.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
  gfx::detail::record_creation(run.recorder, request, false);
  CHECK(lines() == 2);
  // The refused one is still wanted: made after all, it is recorded.
  run.make(mesh_request(false));
  CHECK(lines() == 3);
}

// Fails when a process that has more requests than its file may hold leaves them out unsaid: the
// record of it has to say that it was cut, since what reads a record sees no log.
TEST_CASE("pipeline record: a full file says it was cut, and counts what it turned away") {
  const test::TempDir tmp("gfx_pipeline_record");
  REQUIRE(tmp.ok());
  PipelineRecordFile file(tmp.file("engine-1.jsonl"), 2);
  Recording run(&file);
  run.make(graphics_request());
  run.make(mesh_request(true));
  run.make(graphics_request());  // has its line: nothing is turned away
  CHECK(file.turned_away() == 0);
  CHECK(lines_of(file.path()).size() == 2);
  CHECK(run.make(mesh_request(false)).record_line.is_null());
  CHECK(run.make(compute_request(run, true)).record_line.is_null());
  CHECK(file.turned_away() == 2);
  CHECK(lines_of(file.path()).size() == 3);  // one mark, however many went

  gfx::PipelineRecord record;
  gfx::PipelineRecordRead report;
  REQUIRE(record.read(file.path(), report));
  CHECK(report.full == 1);
  CHECK(report.lines == 2);
  CHECK_MESSAGE(report.refused == 0, report.first_refusal);
  CHECK(record.requests().size() == 2);

  // Two asked for while there was room for one, as a batch's are.
  PipelineRecordFile narrow(tmp.file("engine-2.jsonl"), 1);
  Recording batch(&narrow);
  PipelineRequest both[2] = {mesh_request(true), mesh_request(false)};
  for (PipelineRequest& request : both) {
    gfx::detail::describe_request(batch.recorder, request);
    CHECK_FALSE(request.record_line.is_null());
  }
  for (const PipelineRequest& request : both)
    gfx::detail::record_creation(batch.recorder, request, true);
  CHECK(narrow.turned_away() == 1);
  CHECK(lines_of(narrow.path()).size() == 2);  // the first one's line, and the mark
}

// Fails when a value that asks for nothing makes a file or a directory, or when one directory gets
// two files from one process.
TEST_CASE("pipeline record: the switch's value names one file a process, or none") {
  const test::TempDir tmp("gfx_pipeline_record");
  REQUIRE(tmp.ok());
  CHECK(gfx::detail::pipeline_record_file("") == nullptr);
  CHECK(gfx::detail::pipeline_record_file("0") == nullptr);
  CHECK(gfx::detail::pipeline_record_file("a-relative-directory") == nullptr);
  CHECK_FALSE(std::filesystem::exists("a-relative-directory"));
  const std::string directory = tmp.file("made/by/the/run");
  PipelineRecordFile* file = gfx::detail::pipeline_record_file(directory);
  REQUIRE(file != nullptr);
  CHECK(std::filesystem::is_directory(directory));
  CHECK(files_in(directory) == 0);  // the file comes with its first line
  CHECK(gfx::detail::pipeline_record_file(directory) == file);
  CHECK(file->path().ends_with(".jsonl"));
}

namespace {

// Three small pipelines a device on any tier makes: one drawn with the bindless table, one compute
// with it and one that takes no set.
struct SmallPipelines {
  const gfx::Device& device;
  gfx::ShaderModuleHandle triangle;
  gfx::ShaderModuleHandle probe;
  gfx::BindlessSet table;

  explicit SmallPipelines(const gfx::Device& d) : device(d) {
    std::string error;
    triangle = gfx::create_shader_module(device, shaders::k_triangle_spirv,
                                         shaders::k_triangle_spirv_size, &error);
    REQUIRE_MESSAGE(triangle.valid(), error);
    gfx::name_shader_module(device, triangle, "triangle");
    probe = gfx::create_shader_module(device, shaders::k_terrain_material_probe_spirv,
                                      shaders::k_terrain_material_probe_spirv_size, &error);
    REQUIRE_MESSAGE(probe.valid(), error);
    gfx::name_shader_module(device, probe, "terrain_material_probe");
    REQUIRE_MESSAGE(table.create(device, gfx::BindlessConfig{}, &error), error);
  }
  ~SmallPipelines() {
    table.destroy();
    gfx::destroy_shader_module(device, probe);
    gfx::destroy_shader_module(device, triangle);
  }
  SmallPipelines(const SmallPipelines&) = delete;
  SmallPipelines& operator=(const SmallPipelines&) = delete;

  gfx::ShaderModuleHandle by_name(std::string_view name) const {
    if (name == "triangle") return triangle;
    if (name == "terrain_material_probe") return probe;
    return {};
  }

  // Makes the three and lets them go.
  void make() const {
    std::string error;
    gfx::GraphicsPipelineDesc desc;
    desc.vertex = triangle;
    desc.fragment = triangle;
    desc.layout = table.pipeline_layout();
    desc.color_format = gfx::Format::R8G8B8A8Unorm;
    desc.cull = gfx::CullMode::Back;
    desc.blend = gfx::BlendMode::Alpha;
    gfx::PipelineHandle drawn;
    REQUIRE_MESSAGE(gfx::create_graphics_pipeline(device, desc, drawn, &error), error);
    gfx::destroy_pipeline(device, drawn);

    const gfx::DescriptorSetLayoutHandle sets[] = {table.layout()};
    gfx::Specialization constants;
    constants.set(41, 7).set(40, 1);  // neither module declares them: words of the key alone
    gfx::ComputePipeline computed;
    REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, probe, "footprint_main", sets, 16,
                                                 constants, computed, &error),
                    error);
    gfx::destroy_compute_pipeline(device, computed);
    REQUIRE_MESSAGE(
        gfx::create_compute_pipeline(device, probe, "wet_main", {}, 16, computed, &error), error);
    gfx::destroy_compute_pipeline(device, computed);
  }
};

}  // namespace

// Needs a Vulkan device, any tier. Fails when a line lacks something the driver is asked with: the
// second device is given the lines, the modules by name and a table, and nothing of the first run,
// and its own creations have to be logged under the first run's keys, which stage 0's code takes
// from what each device was really asked.
TEST_CASE("pipeline record: a pipeline made from its line is the compile that was recorded") {
  const test::TempDir tmp("gfx_pipeline_record");
  REQUIRE(tmp.ok());
  const std::string directory = tmp.file("record");
  Vector<gfx::PipelineCreation> made;
  {
    const test::ScopedEnv named(gfx::k_pipeline_record_env, directory);
    gfx::Device device;
    if (!gfx_test::open_device(device)) return;  // says so, and fails under a forced profile
    const SmallPipelines small(device);
    small.make();
    CHECK(files_in(directory) == 0);  // far under the size a request is recorded from
    gfx::set_recorded_spirv_bytes(device, 0);
    small.make();
    small.make();  // the same keys: no line more
    gfx::pipeline_creations(device, made);
    REQUIRE(made.size() == 9);
  }
  REQUIRE(files_in(directory) == 1);
  gfx::PipelineRecord record;
  gfx::PipelineRecordRead report;
  REQUIRE(record.read(directory, report));
  CHECK_MESSAGE(report.refused == 0, report.first_refusal);
  CHECK(report.lines == 3);
  REQUIRE(record.requests().size() == 3);

  const test::ScopedEnv unset(gfx::k_pipeline_record_env, "");
  gfx::Device device;
  REQUIRE(gfx_test::open_device(device));
  const SmallPipelines small(device);
  for (u32 i = 0; i < 3; ++i) {
    const gfx::RecordedPipeline& request = record.requests()[i];
    CAPTURE(i);
    CHECK(request.key == made[i].key);
    gfx::ShaderModuleHandle modules[3];
    for (u32 s = 0; s < 3; ++s)
      modules[s] = small.by_name(request.stages[s].module);
    gfx::RecordedPipelineHandles handles;
    std::string error;
    REQUIRE_MESSAGE(gfx::create_recorded_pipeline(device, request, modules, &small.table, handles,
                                                  &error),
                    error);
    gfx::destroy_recorded_pipeline(device, handles);
  }
  Vector<gfx::PipelineCreation> remade;
  gfx::pipeline_creations(device, remade);
  REQUIRE(remade.size() == 3);
  for (u32 i = 0; i < 3; ++i) {
    CAPTURE(i);
    CHECK(remade[i].key == made[i].key);
    CHECK(remade[i].shader == made[i].shader);
    CHECK(remade[i].entry == made[i].entry);
  }

  // What cannot be asked for as it was is refused before the driver is asked for something else.
  gfx::BindlessConfig fewer;
  fewer.sampled_images = 64;
  gfx::BindlessSet other_table;
  std::string error;
  REQUIRE_MESSAGE(other_table.create(device, fewer, &error), error);
  const gfx::RecordedPipeline& drawn = record.requests()[0];
  REQUIRE(drawn.has_table);
  const gfx::ShaderModuleHandle modules[3] = {small.triangle, small.triangle, {}};
  const gfx::ShaderModuleHandle no_modules[3] = {};
  gfx::RecordedPipelineHandles handles;
  CHECK_FALSE(gfx::create_recorded_pipeline(device, drawn, modules, &other_table, handles));
  CHECK_FALSE(gfx::create_recorded_pipeline(device, drawn, modules, nullptr, handles));
  CHECK_FALSE(gfx::create_recorded_pipeline(device, drawn, no_modules, &small.table, handles));
  gfx::RecordedPipeline other_device = drawn;
  other_device.statistics = !other_device.statistics;
  CHECK_FALSE(gfx::create_recorded_pipeline(device, other_device, modules, &small.table, handles));
  CHECK(gfx::pipeline_creation_count(device) == 3);
}

// Needs a Vulkan device, any tier. Fails when a run that did not ask gets a record: the recorder's
// one pointer is what every creation tests, and null it writes nothing and builds no line.
TEST_CASE("pipeline record: a run without the switch records nothing") {
  const test::ScopedEnv unset(gfx::k_pipeline_record_env, "");  // a gate may have set it
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;  // says so, and fails under a forced profile
  REQUIRE(device.handles().pipelines != nullptr);
  PipelineRecorder& recorder = *device.handles().pipelines;
  CHECK(recorder.record == nullptr);
  gfx::set_recorded_spirv_bytes(device, 0);
  const SmallPipelines small(device);
  PipelineRequest request;
  request.kind = gfx::PipelineKind::Graphics;
  request.graphics.vertex = small.triangle;
  request.graphics.fragment = small.triangle;
  request.graphics.layout = small.table.pipeline_layout();
  request.entries[0] = "vs_main";
  request.entries[1] = "fs_main";
  gfx::detail::describe_request(recorder, request);
  CHECK(request.record_line.is_null());
  small.make();
  CHECK(gfx::pipeline_creation_count(device) == 3);
}
