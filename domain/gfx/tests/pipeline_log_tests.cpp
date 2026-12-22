// What a run's logs say of its compiles (pipeline_batch.h; gfx.md, "Which compile it was"; roadmap
// T417), on a device: the `key` of the line "pipeline created", and the record of slow creations
// beside the GPU lock's hold log. The key's own rules are pipeline_key_tests.cpp's, with no device.
#include "../src/pipeline_recorder.h"
#include "raster_path.h"

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/log/log.h>
#include <core/time/time.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_batch.h>
#include <foundation/gpu_lock/device_hold.h>
#include <foundation/gpu_lock/gpu_lock.h>
#include <foundation/gpu_lock/hold_log.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_temp_dir.h>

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
  // This process's hold is taken first, so that it is logged where the run asked and not in this
  // case's scratch: a hold keeps the environment its first device found.
  gpu_lock::DeviceHold hold;
  (void)hold.acquire();
  const std::string holds = tmp.file("suite-holds.jsonl");
  const test::ScopedEnv named(gpu_lock::k_env_log, holds);
  // A run may keep one cache for its suites (T269); this case's creations are compiles.
  const test::ScopedEnv no_cache(test::k_pipeline_cache_env, "0");
  const std::string record = gpu_lock::log_beside(holds, "pipelines");

  gfx::Device device;
  if (!gfx_test::open_device(device)) return;  // says so, and fails under a forced profile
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
  const i64 before_ms = time::wall_unix_ms();
  fill.make(2);
  const i64 after_ms = time::wall_unix_ms();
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
  CHECK(start_ms >= before_ms - 2);
  CHECK(start_ms <= after_ms + 2);
}

TEST_CASE("pipeline created: nothing is recorded in a run that logs no holds") {
  gpu_lock::DeviceHold hold;  // as above
  (void)hold.acquire();
  const test::ScopedEnv unset(gpu_lock::k_env_log, "");
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;  // says so, and fails under a forced profile
  REQUIRE(device.handles().pipelines != nullptr);
  CHECK(device.handles().pipelines->slow_record.empty());
  const FillPipelines fill(device);
  const CaptureLog log_lines;
  gfx::set_slow_pipeline_seconds(device, 0.0);
  fill.make(1);
  CHECK(log_lines.keys().size() == 1);  // the log's line is the same either way
}
