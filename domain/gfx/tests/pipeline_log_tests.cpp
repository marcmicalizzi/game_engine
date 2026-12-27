// What a run's logs say of its compiles (pipeline_batch.h; gfx.md, "Which compile it was"; roadmap
// T417), on a device: the `key` of the line "pipeline created", the bindless table's part of it,
// and the record of slow creations beside the GPU lock's hold log. The key's own rules are
// pipeline_key_tests.cpp's, with no device.
#include "../src/pipeline_recorder.h"
#include "raster_path.h"

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/log/log.h>
#include <core/time/time.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_batch.h>
#include <foundation/gpu_lock/device_hold.h>
#include <foundation/gpu_lock/gpu_lock.h>
#include <foundation/gpu_lock/hold_log.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <shaders/fill.spv.h>
#include <string>

using namespace engine;

namespace {

// The fill (fill.slang) at a value of its specialization constant, `k_fill_bias`, id 7.
struct FillPipelines {
  const gfx::Device& device;
  gfx::ShaderModuleHandle module;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;

  explicit FillPipelines(const gfx::Device& d) : device(d) {
    std::string error;
    module = gfx::create_shader_module(device, shaders::k_fill_spirv, shaders::k_fill_spirv_size,
                                       &error);
    REQUIRE_MESSAGE(module.valid(), error);
    gfx::name_shader_module(device, module, "fill");
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info.bindingCount = 1;
    info.pBindings = &binding;
    REQUIRE(vkCreateDescriptorSetLayout(device.handles().device, &info, nullptr, &set_layout) ==
            VK_SUCCESS);
  }
  ~FillPipelines() {
    vkDestroyDescriptorSetLayout(device.handles().device, set_layout, nullptr);
    gfx::destroy_shader_module(device, module);
  }
  FillPipelines(const FillPipelines&) = delete;
  FillPipelines& operator=(const FillPipelines&) = delete;

  // Makes one and lets it go: a case here reads what was said of it.
  void make(u32 bias) const {
    const gfx::DescriptorSetLayoutHandle layouts[] = {gfx::vk::wrap(set_layout)};
    gfx::Specialization constants;
    constants.set(7, bias);
    gfx::ComputePipeline pipeline;
    std::string error;
    constexpr u32 k_push_bytes = 12;  // fill.slang's count, multiplier and offset
    REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "fill", layouts, k_push_bytes,
                                                 constants, pipeline, &error),
                    error);
    gfx::destroy_compute_pipeline(device, pipeline);
  }
};

struct CaptureLog {
  log::RingSink sink{256};
  CaptureLog() { log::add_sink(&sink); }
  ~CaptureLog() { log::remove_sink(&sink); }
  CaptureLog(const CaptureLog&) = delete;
  CaptureLog& operator=(const CaptureLog&) = delete;

  // The `key` of every "pipeline created" line, in order; "" for a line without one.
  Vector<std::string> keys() const {
    Vector<std::string> out;
    sink.for_each(0, [&out](const log::RingSink::Entry& entry) {
      if (entry.message != "pipeline created") return;
      std::string key;
      for (const log::Field& field : entry.fields) {
        if (field.key == "key" && field.kind == log::Field::Kind::String) key = field.string();
      }
      out.push_back(key);
    });
    return out;
  }
};

// The category of the line "pipeline created" at a level that leaves the line out, and put back.
class QuietPipelines {
 public:
  QuietPipelines() : category_(log::find_category("gfx.pipelines")) {
    REQUIRE(category_ != nullptr);
    previous_ = category_->min_level();
    category_->set_min_level(log::Level::Warn);
  }
  ~QuietPipelines() { category_->set_min_level(previous_); }
  QuietPipelines(const QuietPipelines&) = delete;
  QuietPipelines& operator=(const QuietPipelines&) = delete;

 private:
  log::Category* category_;
  log::Level previous_ = log::Level::Trace;
};

Vector<std::string> lines_of(const std::string& path) {
  Vector<std::string> out;
  std::ifstream in(path, std::ios::binary);
  std::string line;
  while (std::getline(in, line))
    out.push_back(line);
  return out;
}

std::string text_of(const JsonValue& object, const char* name) {
  const JsonValue* value = object.find(name);
  std::string_view text;
  REQUIRE_MESSAGE((value != nullptr && value->get_string(text)), name);
  return std::string(text);
}

}  // namespace

TEST_CASE("pipeline created: a key a compile, and a slow one recorded beside the hold log") {
  const test::TempDir tmp("gfx_pipeline_log");
  REQUIRE(tmp.ok());
  // A device before the variable is changed, so that this process's hold is logged where the run
  // asked and not in this case's scratch: a hold keeps the environment its first device found.
  gfx::Device first;
  if (!gfx_test::open_device(first)) return;  // says so, and fails under a forced profile
  const std::string holds = tmp.file("suite-holds.jsonl");
  const test::ScopedEnv named(gpu_lock::k_env_log, holds);
  // A run may keep one cache for its suites (T269); this case's creations are compiles.
  const test::ScopedEnv no_cache(test::k_pipeline_cache_env, "0");
  const std::string record = gpu_lock::log_beside(holds, "pipelines");

  gfx::Device device;
  REQUIRE(gfx_test::open_device(device));
  const FillPipelines fill(device);
  const CaptureLog log_lines;

  // Far past any creation's time: the key is logged and nothing is recorded.
  gfx::set_slow_pipeline_seconds(device, 1.0e9);
  fill.make(1);
  fill.make(2);
  fill.make(1);
  const Vector<std::string> keys = log_lines.keys();
  REQUIRE(keys.size() == 3);
  for (const std::string& key : keys) {
    CHECK(key.size() == 16);
    CHECK(key.find_first_not_of("0123456789abcdef") == std::string::npos);
  }
  CHECK(keys[0] == keys[2]);
  CHECK(keys[0] != keys[1]);
  CHECK_FALSE(std::filesystem::exists(record));

  // Every creation is slow at a threshold of zero: one creation, one line.
  gfx::set_slow_pipeline_seconds(device, 0.0);
  // The steady clock is read outside the wall clock at both ends, so a thread put aside between the
  // two readings of a pair can only make the wall seem to fall behind, and never hides a step back.
  const i64 before_ns = time::monotonic_ns();
  const i64 before_ms = time::wall_unix_ms();
  fill.make(2);
  const i64 after_ms = time::wall_unix_ms();
  const i64 after_ns = time::monotonic_ns();
  const Vector<std::string> lines = lines_of(record);
  REQUIRE(lines.size() == 1);
  JsonValue line;
  REQUIRE_MESSAGE(parse_json(lines[0], line).ok, lines[0]);
  REQUIRE(line.is_object());
  CHECK(text_of(line, "event") == "pipeline_created");
  CHECK_FALSE(text_of(line, "exe").empty());
  CHECK(text_of(line, "shader") == "fill");
  CHECK(text_of(line, "entry") == "fill");
  CHECK(text_of(line, "kind") == "compute");
  CHECK(text_of(line, "key") == keys[1]);
  for (const char* name : {"pid", "ms", "from_cache", "ok", "start_unix_ms"})
    REQUIRE_MESSAGE(line.find(name) != nullptr, name);
  u64 pid = 0;
  REQUIRE(line.find("pid")->get_u64(pid));
  CHECK(pid == gpu_lock::current_identity().pid);
  f64 ms = -1.0;
  REQUIRE(line.find("ms")->get_f64(ms));
  CHECK(ms >= 0.0);
  bool from_cache = true;
  REQUIRE(line.find("from_cache")->get_bool(from_cache));
  CHECK_FALSE(from_cache);  // this device keeps no pipeline cache
  bool ok = false;
  REQUIRE(line.find("ok")->get_bool(ok));
  CHECK(ok);
  // The start is the wall clock less a monotonic span, each read to the millisecond.
  i64 start_ms = 0;
  REQUIRE(line.find("start_unix_ms")->get_i64(start_ms));
  // **The system clock may step during the creation, and that is not the engine's fault** (T504, as
  // in flythrough_tests.cpp's case of the measured windows). The record takes a wall reading of its
  // own as it is written, so a step back on either side of that reading can put the start outside
  // the case's two. More than twenty milliseconds of disagreement between the clocks is taken as a
  // step, the figure of that case: this call is shorter, one small compile, so the clocks'
  // ordinary disagreement is no more than there. A step back of up to the figure can still fail the
  // case, as it always could.
  constexpr i64 k_clock_step_ms = 20;
  const i64 span_ms = (after_ns - before_ns) / 1'000'000;
  const i64 moved_ms = (after_ms - before_ms) - span_ms;
  if (std::abs(moved_ms) <= k_clock_step_ms) {
    CHECK(start_ms >= before_ms - 2);
    CHECK(start_ms <= after_ms + 2);
  } else {
    MESSAGE("the system clock and the steady clock disagree by "
            << moved_ms
            << " ms over the creation, taken as a step (the clock was set, or this thread was put "
               "aside between two readings): its recorded start is checked only to within that "
               "disagreement and the creation's length");
    // The record's reading was taken before the step or after it, and nothing here says which. So
    // the start lies within the call's steady length of the reading before, or of the one after,
    // and is held to the reach of the two. What passes here unseen is a start wrong by less than
    // the disagreement, as from an engine that takes the wrong length off its reading; a start that
    // is not on the wall clock at all is still red.
    CHECK(start_ms >= std::min(before_ms, after_ms - span_ms) - 2);
    CHECK(start_ms <= std::max(after_ms, before_ms + span_ms) + 2);
  }
}

TEST_CASE("pipeline created: a run that logs no holds records nothing; a key unheard is none") {
  gfx::Device first;  // as above
  if (!gfx_test::open_device(first)) return;
  const test::ScopedEnv unset(gpu_lock::k_env_log, "");
  gfx::Device device;
  REQUIRE(gfx_test::open_device(device));
  REQUIRE(device.handles().pipelines != nullptr);
  CHECK(device.handles().pipelines->slow_record.empty());
  const FillPipelines fill(device);
  const CaptureLog log_lines;
  gfx::set_slow_pipeline_seconds(device, 0.0);
  fill.make(1);
  CHECK(log_lines.keys().size() == 1);  // the log's line is the same either way
  {
    const QuietPipelines quiet;  // the line filtered out: no key is computed
    fill.make(1);
  }
  Vector<gfx::PipelineCreation> made;
  gfx::pipeline_creations(device, made);
  REQUIRE(made.size() == 2);
  CHECK(made[0].key != 0);
  CHECK(made[1].key == 0);
}

// engine-view's loading frame draws the overlay with a small table while the renderer draws the
// same overlay, in the same state, with the full one: two compiles, told apart by the layout alone.
TEST_CASE("pipeline created: what a bindless table is made of is in its pipelines' keys") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;  // says so, and fails under a forced profile
  REQUIRE(device.handles().pipelines != nullptr);
  gfx::detail::PipelineRecorder& recorder = *device.handles().pipelines;
  std::string error;
  gfx::BindlessConfig small_config;
  small_config.sampled_images = 64;
  small_config.storage_images = 4;
  small_config.samplers = 4;
  small_config.acceleration_structures = 0;
  gfx::BindlessSet full;
  gfx::BindlessSet same;
  gfx::BindlessSet small_set;
  REQUIRE_MESSAGE(full.create(device, gfx::BindlessConfig{}, &error), error);
  REQUIRE_MESSAGE(same.create(device, gfx::BindlessConfig{}, &error), error);
  REQUIRE_MESSAGE(small_set.create(device, small_config, &error), error);

  const auto drawn = [&recorder](const gfx::BindlessSet& set) {
    gfx::detail::PipelineRequest r;
    r.kind = gfx::PipelineKind::Graphics;
    r.graphics.layout = set.pipeline_layout();
    gfx::detail::describe_request(recorder, r);
    return r.key;
  };
  const auto computed = [&recorder](const gfx::BindlessSet& set) {
    const gfx::DescriptorSetLayoutHandle layouts[] = {set.layout()};
    return gfx::detail::set_layouts_hash(recorder, layouts);
  };
  CHECK(drawn(full) == drawn(same));
  CHECK(drawn(full) != drawn(small_set));
  CHECK(computed(full) == computed(same));
  CHECK(computed(full) != computed(small_set));

  // A table that is gone is forgotten, before the driver can hand its handles out again.
  CHECK(recorder.layouts.size() == 3);
  small_set.destroy();
  CHECK(recorder.layouts.size() == 2);
  CHECK(drawn(full) == drawn(same));
}
