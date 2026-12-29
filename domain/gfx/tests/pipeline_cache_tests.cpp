// The pipeline cache on disk (pipeline_cache.h; gfx.md, "The pipeline cache"; roadmap W75): the
// header check without a device, and with one, a cache that is written when a pipeline grew it,
// read back by the next device, ignored when its header is another device's, and a compute
// shader that writes the same bytes through a cached pipeline as through a fresh one.
#include "raster_path.h"

#include <core/time/time.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/pipeline_cache.h>
#include <domain/gfx/pipeline_keep.h>
#include <domain/gfx/pipeline_runner.h>
#include <domain/gfx/shader_library.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <shaders/fill.spv.h>
#include <span>
#include <string>
#include <thread>

using namespace engine;

namespace {

Vector<u8> header_for(const gfx::PipelineCacheIdentity& id) {
  Vector<u8> bytes(gfx::k_pipeline_cache_header_bytes + 16, u8{0});
  const u32 words[4] = {gfx::k_pipeline_cache_header_bytes, 1u, id.vendor_id, id.device_id};
  std::memcpy(bytes.data(), words, sizeof(words));
  std::memcpy(bytes.data() + 16, id.uuid, sizeof(id.uuid));
  return bytes;
}

gfx::PipelineCacheIdentity some_device() {
  gfx::PipelineCacheIdentity id;
  id.vendor_id = 0x10de;
  id.device_id = 0x2b85;
  id.driver_version = 0x9a4a8000;
  for (u32 i = 0; i < 16; ++i)
    id.uuid[i] = static_cast<u8>(i * 7 + 1);
  return id;
}

struct FillParams {
  u32 count;
  u32 multiplier;
  u32 offset;
};

// The fill shader through `device`'s pipeline, its output read back.
bool fill(const gfx::Device& device, Vector<u32>& out) {
  const gfx::Handles& h = device.handles();
  std::string error;
  gfx::ShaderModuleHandle module =
      gfx::create_shader_module(device, shaders::k_fill_spirv, shaders::k_fill_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  VkDescriptorSetLayoutBinding binding{};
  binding.binding = 0;
  binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  binding.descriptorCount = 1;
  binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  VkDescriptorSetLayoutCreateInfo layout_info{};
  layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  layout_info.bindingCount = 1;
  layout_info.pBindings = &binding;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  REQUIRE(vkCreateDescriptorSetLayout(h.device, &layout_info, nullptr, &set_layout) == VK_SUCCESS);
  gfx::ComputePipeline pipeline;
  const gfx::DescriptorSetLayoutHandle layouts[] = {gfx::vk::wrap(set_layout)};
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "fill", layouts, sizeof(FillParams),
                                               pipeline, &error),
                  error);
  constexpr u32 k_count = 256;
  const u64 bytes = u64{k_count} * sizeof(u32);
  gfx::BufferResource storage;
  gfx::BufferResource readback;
  REQUIRE(gfx::create_buffer(device, bytes,
                             gfx::BufferUsage::Storage | gfx::BufferUsage::TransferSrc, false,
                             storage, &error));
  REQUIRE(gfx::create_buffer(device, bytes, gfx::BufferUsage::TransferDst, true, readback, &error));
  VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
  VkDescriptorPoolCreateInfo pool_info{};
  pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  pool_info.maxSets = 1;
  pool_info.poolSizeCount = 1;
  pool_info.pPoolSizes = &pool_size;
  VkDescriptorPool pool = {};
  REQUIRE(vkCreateDescriptorPool(h.device, &pool_info, nullptr, &pool) == VK_SUCCESS);
  VkDescriptorSetAllocateInfo alloc{};
  alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  alloc.descriptorPool = pool;
  alloc.descriptorSetCount = 1;
  alloc.pSetLayouts = &set_layout;
  VkDescriptorSet set = {};
  REQUIRE(vkAllocateDescriptorSets(h.device, &alloc, &set) == VK_SUCCESS);
  VkDescriptorBufferInfo buffer_info{gfx::vk::native(storage.buffer), 0, bytes};
  VkWriteDescriptorSet write{};
  write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
  write.dstSet = set;
  write.dstBinding = 0;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  write.pBufferInfo = &buffer_info;
  vkUpdateDescriptorSets(h.device, 1, &write, 0, nullptr);
  const FillParams params{k_count, 3u, 11u};
  REQUIRE_MESSAGE(gfx::submit_immediate(
                      device,
                      [&](gfx::CommandList commands) {
                        commands.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
                        vkCmdBindDescriptorSets(
                            gfx::vk::native(commands), VK_PIPELINE_BIND_POINT_COMPUTE,
                            gfx::vk::native(pipeline.layout), 0, 1, &set, 0, nullptr);
                        commands.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0,
                                                sizeof(FillParams), &params);
                        commands.dispatch((k_count + 63) / 64, 1, 1);
                        VkMemoryBarrier2 to_copy{};
                        to_copy.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                        to_copy.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
                        to_copy.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
                        to_copy.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
                        to_copy.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
                        VkDependencyInfo dep{};
                        dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
                        dep.memoryBarrierCount = 1;
                        dep.pMemoryBarriers = &to_copy;
                        vkCmdPipelineBarrier2(gfx::vk::native(commands), &dep);
                        gfx::BufferCopy copy{0, 0, bytes};
                        commands.copy_buffer(storage.buffer, readback.buffer, copy);
                      },
                      &error),
                  error);
  out.resize(k_count);
  std::memcpy(out.data(), readback.mapped, static_cast<usize>(bytes));
  vkDestroyDescriptorPool(h.device, pool, nullptr);
  gfx::destroy_buffer(device, storage);
  gfx::destroy_buffer(device, readback);
  gfx::destroy_compute_pipeline(device, pipeline);
  vkDestroyDescriptorSetLayout(h.device, set_layout, nullptr);
  gfx::destroy_shader_module(device, module);
  return true;
}

}  // namespace

TEST_CASE("pipeline cache: a header names one device and driver, and anything else is refused") {
  const gfx::PipelineCacheIdentity id = some_device();
  const Vector<u8> good = header_for(id);
  CHECK(gfx::pipeline_cache_header_matches(std::span<const u8>(good.data(), good.size()), id));
  // Shorter than a header, another vendor, another device, another UUID, another header version.
  CHECK_FALSE(gfx::pipeline_cache_header_matches(std::span<const u8>(good.data(), 31), id));
  for (const u32 at : {4u, 8u, 12u, 16u, 31u}) {
    Vector<u8> bad = good;
    bad[at] ^= 0x5au;
    CHECK_FALSE(
        gfx::pipeline_cache_header_matches(std::span<const u8>(bad.data(), bad.size()), id));
  }
  CHECK(gfx::pipeline_cache_file("d/pipeline-cache", id).ends_with("10de-2b85-9a4a8000.bin"));
  gfx::PipelineCacheIdentity other = id;
  other.driver_version += 1;
  CHECK(gfx::pipeline_cache_file("d", other) != gfx::pipeline_cache_file("d", id));
}

TEST_CASE("pipeline cache: written when a pipeline grew it, read back, and the same bytes drawn") {
  const test::TempDir tmp("gfx_pipeline_cache");
  REQUIRE(tmp.ok());
  gfx::DeviceOptions options;
  options.pipeline_cache_dir = tmp.file("pipeline-cache");
  // The test main keeps every device's cache off (test_environment.h, `k_pipeline_cache_env`)
  // unless a run names its own directory (T269), so the off switch is held here, not inherited:
  // with it off, a directory changes nothing; this case turns it on over its own scratch.
  {
    const test::ScopedEnv cache_off(test::k_pipeline_cache_env, "0");
    gfx::Device device;
    if (!gfx_test::open_device(device, options)) return;
    CHECK_FALSE(device.pipeline_cache().enabled);
  }
  const test::ScopedEnv cache_on(test::k_pipeline_cache_env, "1");

  Vector<u32> first;
  std::string path;
  {
    gfx::Device device;
    if (!gfx_test::open_device(device, options)) return;
    const gfx::PipelineCacheReport& report = device.pipeline_cache();
    REQUIRE(report.enabled);
    CHECK_FALSE(report.loaded);  // nothing there yet
    path = report.path;
    REQUIRE(fill(device, first));
    REQUIRE(device.save_pipeline_cache());
    CHECK(device.pipeline_cache().saved_bytes > gfx::k_pipeline_cache_header_bytes);
    CHECK(io::exists(path));
  }
  Vector<u32> second;
  {
    gfx::Device device;
    REQUIRE(gfx_test::open_device(device, options));
    CHECK(device.pipeline_cache().loaded);
    CHECK(device.pipeline_cache().loaded_bytes > gfx::k_pipeline_cache_header_bytes);
    CHECK(device.pipeline_cache().ignored.empty());
    REQUIRE(fill(device, second));
  }
  CHECK(first == second);  // a pipeline from the cache computes what a fresh one did

  // Another device's header (one byte of the UUID changed): ignored, said, and the device works.
  std::string bytes;
  REQUIRE(io::read_file(path, bytes) == io::Status::Ok);
  REQUIRE(bytes.size() > 20);
  bytes[20] = static_cast<char>(bytes[20] ^ 0x5a);
  REQUIRE(io::write_file(path, bytes) == io::Status::Ok);
  {
    gfx::Device device;
    REQUIRE(gfx_test::open_device(device, options));
    CHECK_FALSE(device.pipeline_cache().loaded);
    CHECK(device.pipeline_cache().ignored == "another device's or driver's header");
    Vector<u32> third;
    REQUIRE(fill(device, third));
    CHECK(third == first);
  }
  // Not a cache at all.
  REQUIRE(io::write_file(path, "not a pipeline cache") == io::Status::Ok);
  {
    gfx::Device device;
    REQUIRE(gfx_test::open_device(device, options));
    CHECK_FALSE(device.pipeline_cache().loaded);
    CHECK(device.pipeline_cache().ignored == "shorter than a header");
  }
  // No directory: no cache, every pipeline made without one, as before.
  {
    gfx::Device device;
    REQUIRE(gfx_test::open_device(device));
    CHECK_FALSE(device.pipeline_cache().enabled);
    Vector<u32> plain;
    REQUIRE(fill(device, plain));
    CHECK(plain == first);
  }
}

// **A run's one directory** (T269; pipeline_cache.h, `effective_pipeline_cache_dir`;
// test_environment.h, `pipeline_cache_switch`): the switch's `0` is no cache, an absolute path is
// the directory in place of the options' and also where they name none, anything else leaves the
// options'. The test main gives every test process `0` unless the run names an absolute directory,
// and then one directory per test executable, the same for its copy in another preset's tree.
TEST_CASE("pipeline cache: a run's directory replaces the options', one per test executable") {
  CHECK(gfx::effective_pipeline_cache_dir("d/pipeline-cache", "") == "d/pipeline-cache");
  CHECK(gfx::effective_pipeline_cache_dir("d/pipeline-cache", "1") == "d/pipeline-cache");
  CHECK(gfx::effective_pipeline_cache_dir("d/pipeline-cache", "0").empty());
  CHECK(gfx::effective_pipeline_cache_dir("", "1").empty());
  CHECK(gfx::effective_pipeline_cache_dir("d/pipeline-cache", "relative/dir") ==
        "d/pipeline-cache");

  const test::TempDir tmp("gfx_pipeline_cache_run");
  REQUIRE(tmp.ok());
  const std::string run = tmp.file("gate-pipelines");
  CHECK(test::pipeline_cache_switch("", "engine_gfx_tests") == "0");
  CHECK(test::pipeline_cache_switch("relative/dir", "engine_gfx_tests") == "0");
  const std::string value =
      test::pipeline_cache_switch(run, tmp.file("msvc-debug/domain/gfx/engine_gfx_tests.exe"));
  CHECK(value != "0");
  CHECK(value.ends_with("/engine_gfx_tests"));
  CHECK(value == test::pipeline_cache_switch(run, tmp.file("msvc-no-ecs/engine_gfx_tests")));
  CHECK(value != test::pipeline_cache_switch(run, tmp.file("msvc-debug/engine_water_tests.exe")));
  CHECK(gfx::effective_pipeline_cache_dir("", value) == value);
  CHECK(gfx::effective_pipeline_cache_dir("d/pipeline-cache", value) == value);
}

// **Two devices publishing to one directory** (T269; gfx.md, "The pipeline cache"): a run's
// directory is one file for every test process, so a device that loaded it before another device's
// write and writes after it must keep the other's pipelines, not drop them with the file it read.
// Two devices open on an empty directory, each makes a pipeline of its own (the fill with two
// values of its specialization constant), the first writes, then the second, which merges what the
// first published before its write. A third device finds both: held by the driver's creation
// feedback, never a clock. Nothing but the file is left in the directory.
namespace {

// The fill with its specialization constant (fill.slang's id 7) at `bias`: a pipeline of its own
// for each value, made and destroyed. Whether the driver found it in the device's cache, and
// whether it said at all.
struct Made {
  bool feedback = false;
  bool from_cache = false;
};
Made fill_pipeline(const gfx::Device& device, u32 bias) {
  const gfx::Handles& h = device.handles();
  std::string error;
  gfx::ShaderModuleHandle module =
      gfx::create_shader_module(device, shaders::k_fill_spirv, shaders::k_fill_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  VkDescriptorSetLayoutBinding binding{};
  binding.binding = 0;
  binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  binding.descriptorCount = 1;
  binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  VkDescriptorSetLayoutCreateInfo layout_info{};
  layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  layout_info.bindingCount = 1;
  layout_info.pBindings = &binding;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  REQUIRE(vkCreateDescriptorSetLayout(h.device, &layout_info, nullptr, &set_layout) == VK_SUCCESS);
  const gfx::DescriptorSetLayoutHandle layouts[] = {gfx::vk::wrap(set_layout)};
  gfx::Specialization specialization;
  specialization.set(7, bias);
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "fill", layouts, sizeof(FillParams),
                                               specialization, pipeline, &error),
                  error);
  gfx::destroy_compute_pipeline(device, pipeline);
  vkDestroyDescriptorSetLayout(h.device, set_layout, nullptr);
  gfx::destroy_shader_module(device, module);
  Vector<gfx::PipelineCreation> creations;
  gfx::pipeline_creations(device, creations);
  REQUIRE_FALSE(creations.empty());
  Made made;
  made.feedback = creations[creations.size() - 1].feedback;
  made.from_cache = creations[creations.size() - 1].from_cache;
  return made;
}

}  // namespace

TEST_CASE("pipeline cache: two devices publishing to one directory both keep what they made") {
  const test::TempDir tmp("gfx_pipeline_cache_publish");
  REQUIRE(tmp.ok());
  gfx::DeviceOptions options;
  options.pipeline_cache_dir = tmp.file("pipeline-cache");
  const test::ScopedEnv cache_on(test::k_pipeline_cache_env, "1");
  {
    gfx::Device first;
    if (!gfx_test::open_device(first, options)) return;
    gfx::Device second;
    REQUIRE(gfx_test::open_device(second, options));
    CHECK_FALSE(first.pipeline_cache().loaded);  // an empty directory: both start with nothing
    CHECK_FALSE(second.pipeline_cache().loaded);
    const Made one = fill_pipeline(first, 1);
    const Made two = fill_pipeline(second, 2);
    if (!one.feedback || !two.feedback) {
      MESSAGE(
          "the driver gives no creation feedback: whether a pipeline came from the cache is "
          "not said here");
      return;
    }
    CHECK_FALSE(one.from_cache);
    CHECK_FALSE(two.from_cache);
    REQUIRE(first.save_pipeline_cache());   // publishes the first value
    REQUIRE(second.save_pipeline_cache());  // read nothing at its open; publishes both
  }
  gfx::Device third;
  REQUIRE(gfx_test::open_device(third, options));
  CHECK(third.pipeline_cache().loaded);
  const Made one = fill_pipeline(third, 1);
  const Made two = fill_pipeline(third, 2);
  CHECK_MESSAGE(one.from_cache, "the first device's pipeline was dropped by the second's write");
  CHECK_MESSAGE(two.from_cache, "the second device's pipeline is not in the file it wrote");
  Vector<io::DirEntry> entries;
  REQUIRE(io::list_directory(options.pipeline_cache_dir, entries) == io::Status::Ok);
  CHECK(entries.size() == 1);  // the file, and no temporary copy beside it
}

// **A run's directory is written once a process** (T272; pipeline_keep.h): a first suite rewrote an
// executable's file whole at every case's device end. Held by counts and the file's presence, never
// a clock: three devices in turn each make a pipeline of their own and find the one before (opened
// from what the process kept), and no file exists until the flush, which writes one. A device after
// the flush reads the file and finds all three. A file another process published since the last
// merge (its time moved here by hand) is not overwritten: the flush writes a part beside it, the
// next device merges the part, and the next flush writes the file and removes the part.
TEST_CASE("pipeline cache: a run's directory is written once a process, a newer file never over") {
  const test::TempDir tmp("gfx_pipeline_cache_keep");
  REQUIRE(tmp.ok());
  const std::string run = tmp.file("run");
  REQUIRE(io::is_absolute_path(run));
  // What this process kept for the run it is itself part of is written first, so the counts below
  // are this case's.
  (void)gfx::flush_pipeline_cache_keep();
  const test::ScopedEnv in_run(test::k_pipeline_cache_env, run);
  const gfx::PipelineCacheKeepStats before = gfx::pipeline_cache_keep_stats();
  std::string path;
  for (u32 bias = 1; bias <= 3; ++bias) {
    gfx::Device device;
    if (!gfx_test::open_device(device)) return;
    REQUIRE(device.pipeline_cache().enabled);
    path = device.pipeline_cache().path;
    const Made made = fill_pipeline(device, bias);
    if (!made.feedback) {
      MESSAGE(
          "the driver gives no creation feedback: whether a pipeline came from the cache is "
          "not said here");
      (void)gfx::flush_pipeline_cache_keep();
      return;
    }
    CHECK_FALSE(made.from_cache);
    if (bias > 1) {
      CHECK(device.pipeline_cache().loaded);
      CHECK_MESSAGE(fill_pipeline(device, bias - 1).from_cache,
                    "the device did not open from what the last device kept");
    }
  }
  gfx::PipelineCacheKeepStats now = gfx::pipeline_cache_keep_stats();
  CHECK(now.kept - before.kept == 3);
  CHECK(now.written == before.written);
  CHECK_MESSAGE(!io::exists(path), "a device's end wrote the run's file");
  CHECK(gfx::flush_pipeline_cache_keep() == 1);
  now = gfx::pipeline_cache_keep_stats();
  CHECK(now.written - before.written == 1);
  REQUIRE(io::exists(path));
  {
    gfx::Device device;
    REQUIRE(gfx_test::open_device(device));
    CHECK(device.pipeline_cache().loaded);
    for (u32 bias = 1; bias <= 3; ++bias)
      CHECK_MESSAGE(fill_pipeline(device, bias).from_cache, "the flush's file lacks a pipeline");
    CHECK_FALSE(fill_pipeline(device, 4).from_cache);
  }
  // Another process publishes before this one's flush: its file stays, this process's goes beside.
  std::string published;
  REQUIRE(io::read_file(path, published) == io::Status::Ok);
  std::error_code ec;
  const std::filesystem::path native(path);
  std::filesystem::last_write_time(
      native, std::filesystem::last_write_time(native, ec) + std::chrono::hours(1), ec);
  REQUIRE_FALSE(ec);
  CHECK(gfx::flush_pipeline_cache_keep() == 1);
  now = gfx::pipeline_cache_keep_stats();
  CHECK(now.written - before.written == 1);
  CHECK(now.parts_written - before.parts_written == 1);
  std::string after;
  REQUIRE(io::read_file(path, after) == io::Status::Ok);
  CHECK(after == published);
  // Another process's part in flight beside it (T292): its temporary copy, whole and with this
  // device's header, as `io::write_file_atomic` leaves it just before the rename. It is not a part:
  // the next device does not merge it and the next write does not remove it under its writer.
  const Vector<std::string> parts = gfx::pipeline_cache_parts(path);
  REQUIRE(parts.size() == 1);
  const std::string in_flight = parts[0] + ".4242.0.tmp";
  REQUIRE(io::write_file(in_flight, published) == io::Status::Ok);
  {
    gfx::Device device;
    REQUIRE(gfx_test::open_device(device));
    CHECK_MESSAGE(fill_pipeline(device, 4).from_cache, "the part was not merged at the open");
  }
  CHECK(gfx::flush_pipeline_cache_keep() == 1);
  now = gfx::pipeline_cache_keep_stats();
  CHECK(now.written - before.written == 2);
  CHECK(now.parts_folded - before.parts_folded == 1);
  CHECK_MESSAGE(io::exists(in_flight), "a write removed another process's part before its rename");
  REQUIRE(io::remove_file(in_flight) == io::Status::Ok);
  Vector<io::DirEntry> entries;
  REQUIRE(io::list_directory(std::string(io::parent_path(path)), entries) == io::Status::Ok);
  CHECK(entries.size() == 1);  // the file; the part folded into it is gone
  CHECK(now.lost == before.lost);
}

// **What the ends cost on a file of a run's and of engine-view's size** (T292; a measurement, never
// a check, so it runs only when ENGINE_PIPELINE_CACHE_MEASURE names a cache file of this device's,
// read and never written, and is skipped otherwise, as the tree's other long forms are, so no
// suite's run writes its 2.8 GB): the process end's write at the sizes T272's parts wrote (29, 58
// and 81 MB, the file's own bytes cut, three times each); a device end
// in an options directory (engine-view's) merging the whole published file and writing it, twice;
// and in a run's directory a device end merging a file another process published and the process's
// end writing it once. Every time is printed and also in the device's log lines; nothing is
// asserted on a clock. docs/ci/a-runs-pipeline-cache.md, "What the ends cost", has the numbers.
namespace {
std::string measure_file() {
#if defined(_WIN32)
  char* v = nullptr;
  std::size_t size = 0;
  std::string out;
  if (_dupenv_s(&v, &size, "ENGINE_PIPELINE_CACHE_MEASURE") == 0 && v != nullptr) out = v;
  std::free(v);
  return out;
#else
  const char* v = std::getenv("ENGINE_PIPELINE_CACHE_MEASURE");
  return v != nullptr ? std::string(v) : std::string();
#endif
}
f64 ms_since(i64 start) { return static_cast<f64>(time::monotonic_ns() - start) / 1e6; }
}  // namespace

TEST_CASE("pipeline cache: measured, a device end's merge and a process end's write on a file" *
          doctest::skip(measure_file().empty())) {
  const std::string source = measure_file();
  REQUIRE_FALSE(source.empty());
  std::string bytes;
  REQUIRE(io::read_file(source, bytes) == io::Status::Ok);
  const test::TempDir tmp("gfx_pipeline_cache_measure");
  REQUIRE(tmp.ok());
  for (const u64 mb : {u64{29}, u64{58}, u64{81}}) {
    const std::string_view cut = std::string_view(bytes).substr(
        0, static_cast<usize>(std::min<u64>(mb << 20, bytes.size())));
    for (u32 rep = 0; rep < 3; ++rep) {
      const i64 start = time::monotonic_ns();
      REQUIRE(gfx::write_pipeline_cache_file(tmp.file("writes/w.bin"), cut));
      MESSAGE("process end's write: " << cut.size() << " bytes in " << ms_since(start) << " ms");
    }
  }
  REQUIRE(io::remove_file(tmp.file("writes/w.bin")) == io::Status::Ok);

  // An options directory, as engine-view's: the end merges the whole file, then writes it.
  gfx::DeviceOptions options;
  options.pipeline_cache_dir = tmp.file("options");
  std::string path;
  {
    const test::ScopedEnv cache_on(test::k_pipeline_cache_env, "1");
    {
      gfx::Device device;
      if (!gfx_test::open_device(device, options)) return;
      path = device.pipeline_cache().path;
    }
    if (io::file_name(path) != io::file_name(source)) {
      MESSAGE("the file is not this device's (" << io::file_name(path)
                                                << "): nothing more measured");
      return;
    }
    REQUIRE(gfx::write_pipeline_cache_file(path, bytes));
    for (u32 rep = 0; rep < 2; ++rep) {
      gfx::Device device;
      REQUIRE(gfx_test::open_device(device, options));
      CHECK(device.pipeline_cache().loaded);
      (void)fill_pipeline(device, 7100 + rep);
      const i64 start = time::monotonic_ns();
      REQUIRE(device.save_pipeline_cache());
      MESSAGE("device end, options directory: merged "
              << device.pipeline_cache().loaded_bytes << " bytes and wrote "
              << device.pipeline_cache().saved_bytes << " in " << ms_since(start) << " ms");
    }
  }
  REQUIRE(io::remove_file(path) == io::Status::Ok);

  // A run's directory: another process publishes while the device lives, so its end merges the
  // whole file; the process's end then writes it once.
  (void)gfx::flush_pipeline_cache_keep();
  const std::string run = tmp.file("run");
  const test::ScopedEnv in_run(test::k_pipeline_cache_env, run);
  const std::string run_path = io::join_path(run, io::file_name(source));
  REQUIRE(gfx::write_pipeline_cache_file(run_path, bytes));
  const gfx::PipelineCacheKeepStats before = gfx::pipeline_cache_keep_stats();
  {
    gfx::Device device;
    REQUIRE(gfx_test::open_device(device));
    REQUIRE(device.pipeline_cache().path == run_path);
    (void)fill_pipeline(device, 7200);
    std::error_code ec;
    const std::filesystem::path native(run_path);
    std::filesystem::last_write_time(
        native, std::filesystem::last_write_time(native, ec) + std::chrono::hours(1), ec);
    REQUIRE_FALSE(ec);
  }
  const gfx::PipelineCacheKeepStats ended = gfx::pipeline_cache_keep_stats();
  CHECK(gfx::flush_pipeline_cache_keep() == 1);
  const gfx::PipelineCacheKeepStats flushed = gfx::pipeline_cache_keep_stats();
  CHECK(flushed.written - before.written == 1);
  MESSAGE("run's directory: the device end merged in "
          << static_cast<f64>(ended.end_merge_ns - before.end_merge_ns) / 1e6
          << " ms; the process end wrote " << (flushed.written_bytes - ended.written_bytes)
          << " bytes in " << static_cast<f64>(flushed.write_ns - ended.write_ns) / 1e6 << " ms");
}

// **The write off a call's path** (T239; pipeline_cache.h, `PipelineCacheWriter`): held by counts,
// never a clock. A write that cannot finish until the case lets it go has started when `start`
// returns and has not landed; a second `start` while it runs is refused (one write in flight); the
// case lets it go, `finish` waits for it, and its answer is taken once. A failed write is said as
// failed. The host's calls hand their bytes here, so a reply never waits for the file.
namespace {
struct HeldWrite {
  std::atomic<bool> release{false};
  std::atomic<u32> writes{0};
  bool answer = true;
  std::string last;
};
bool held_write(void* context, std::string_view, std::string_view bytes) noexcept {
  HeldWrite& w = *static_cast<HeldWrite*>(context);
  while (!w.release.load(std::memory_order_acquire))
    std::this_thread::yield();
  w.last = std::string(bytes);
  w.writes.fetch_add(1, std::memory_order_relaxed);
  return w.answer;
}
}  // namespace

TEST_CASE("pipeline cache: the writer writes off the caller's thread, one write at a time") {
  HeldWrite held;
  gfx::PipelineCacheWriter writer(&held_write, &held);
  gfx::PipelineCacheWriter::Finished done;
  CHECK_FALSE(writer.take_finished(done));  // nothing written yet
  REQUIRE(writer.start("a.bin", std::string(64, 'a')));
  // `start` returned with the write held: started, not landed, and in flight.
  CHECK(writer.started() == 1);
  CHECK(writer.written() == 0);
  CHECK(held.writes.load() == 0);
  CHECK(writer.busy());
  CHECK_FALSE(writer.take_finished(done));
  CHECK_FALSE(writer.start("a.bin", std::string(96, 'b')));  // one in flight
  CHECK(writer.started() == 1);
  held.release.store(true, std::memory_order_release);
  writer.finish();
  CHECK_FALSE(writer.busy());
  CHECK(writer.written() == 1);
  REQUIRE(writer.take_finished(done));
  CHECK(done.ok);
  CHECK(done.bytes == 64);
  CHECK(held.last == std::string(64, 'a'));
  CHECK_FALSE(writer.take_finished(done));  // taken once
  // A write that fails is said as failed, and the next one may start.
  held.answer = false;
  REQUIRE(writer.start("a.bin", std::string(80, 'c')));
  writer.finish();
  REQUIRE(writer.take_finished(done));
  CHECK_FALSE(done.ok);
  CHECK(writer.failed() == 1);
  CHECK(writer.started() == 2);
}

// **What a crash between the write and the rename leaves** (T239; pipeline_cache.h,
// `sweep_pipeline_cache_temps`): a temporary copy older than the age is removed when a device
// opens its cache, one younger is left (it may be a write in flight), and nothing else is touched.
TEST_CASE("pipeline cache: a crash's temporary file is swept by its age, and nothing else") {
  const test::TempDir tmp("gfx_pipeline_cache_sweep");
  REQUIRE(tmp.ok());
  const std::string dir = tmp.file("pipeline-cache");
  REQUIRE(io::make_directories(dir) == io::Status::Ok);
  const char* names[] = {"10de-2b85-9a4a8000.bin.4242.0.tmp", "10de-2b85-9a4a8000.bin", "notes.tmp",
                         "10de-2b85-9a4a8000.bin.x.0.tmp"};
  for (const char* name : names)
    REQUIRE(io::write_file(io::join_path(dir, name), "x") == io::Status::Ok);
  io::FileInfo info;
  REQUIRE(io::stat_file(io::join_path(dir, names[0]), info) == io::Status::Ok);
  // Younger than the age: kept.
  CHECK(gfx::sweep_pipeline_cache_temps(dir, info.modified_unix_ms + 60 * 1000) == 0);
  CHECK(io::exists(io::join_path(dir, names[0])));
  // Older: the crash's copy goes, the cache, an unrelated file and a name not of the form stay.
  CHECK(gfx::sweep_pipeline_cache_temps(
            dir, info.modified_unix_ms + gfx::k_pipeline_cache_temp_age_ms + 60 * 1000) == 1);
  CHECK_FALSE(io::exists(io::join_path(dir, names[0])));
  for (u32 i = 1; i < 4; ++i)
    CHECK(io::exists(io::join_path(dir, names[i])));
  CHECK(gfx::sweep_pipeline_cache_temps(tmp.file("missing"), 0) == 0);
}

// **A write over a held file** (F53; pipeline_cache.h, `write_pipeline_cache_file`; io.md, "Writing
// a file"): the cache file publishes through `io::publish_file`. Held here as MSVC's runtime holds
// a file (reading and writing shared, never deletion), which stops a rename on Windows: the same
// bytes there are the answer and the write succeeds, where `write_file_atomic` failed after a fifth
// of a second; other bytes are refused to `publish_file`'s bound and leave the file as it was, for
// the device's end to put its cache in a part beside it (T292); let go, they replace it. No
// temporary is left on any path. On POSIX a held file stops no rename. CPU only.
TEST_CASE("pipeline cache: a write over a held file of the same bytes succeeds, of others waits") {
  const test::TempDir tmp("gfx_pipeline_cache_held");
  REQUIRE(tmp.ok());
  const std::string dir = tmp.file("pipeline-cache");
  const std::string path = io::join_path(dir, "10de-2b85-9b460000.bin");
  std::string bytes(100000, '\0');
  for (usize i = 0; i < bytes.size(); ++i)
    bytes[i] = static_cast<char>(i * 7 % 251);
  std::string other = bytes;
  other[99000] = static_cast<char>(other[99000] + 1);  // the same length: only the bytes differ
  REQUIRE(gfx::write_pipeline_cache_file(path, bytes));
  const auto temps = [&dir] {
    Vector<io::DirEntry> entries;
    REQUIRE(io::list_directory(dir, entries) == io::Status::Ok);
    u32 n = 0;
    for (const io::DirEntry& e : entries)
      n += e.name.ends_with(".tmp") ? 1u : 0u;
    return n;
  };
  {
    std::ifstream holder(tmp.native_file("pipeline-cache/10de-2b85-9b460000.bin"),
                         std::ios::binary);
    REQUIRE(holder.is_open());
    CHECK(gfx::write_pipeline_cache_file(path, bytes));
    CHECK(temps() == 0);
#if ENGINE_PLATFORM_WINDOWS
    CHECK_FALSE(gfx::write_pipeline_cache_file(path, other));
#else
    CHECK(gfx::write_pipeline_cache_file(path, other));
#endif
    CHECK(temps() == 0);
  }
  std::string data;
  REQUIRE(io::read_file(path, data) == io::Status::Ok);
#if ENGINE_PLATFORM_WINDOWS
  CHECK(data == bytes);
#else
  CHECK(data == other);
#endif
  CHECK(gfx::write_pipeline_cache_file(path, other));
  REQUIRE(io::read_file(path, data) == io::Status::Ok);
  CHECK(data == other);
  CHECK(temps() == 0);
}

// **A part is its own name and nothing after** (T292; pipeline_cache.h, `pipeline_cache_parts`):
// the listing a device merges at its open, and whose entries the next write removes, takes
// `<file>.part-` and the 27 lower-case hexadecimal digits, and never a part's own temporary copy
// (another process's write in flight: merged half-written, and removed under its writer before the
// rename), a name one digit short or long, another file's part, or a directory. The sweep takes a
// part's copy by its age as it takes a file's, and never the part itself. CPU only.
TEST_CASE(
    "pipeline cache: a part is its own name, its temporary copy swept by age and never merged") {
  const test::TempDir tmp("gfx_pipeline_cache_parts");
  REQUIRE(tmp.ok());
  const std::string dir = tmp.file("pipeline-cache");
  REQUIRE(io::make_directories(dir) == io::Status::Ok);
  const std::string file = "10de-2b85-9b460000.bin";
  const std::string digits = "9e3779b97f4a7c150001a2b3c4d5e";  // 16 + 11, as part_file_name gives
  REQUIRE(digits.size() == 29);
  const std::string part_a = file + ".part-" + digits.substr(0, 27);
  const std::string part_b = file + ".part-" + digits.substr(2, 27);
  const std::string copy = part_a + ".4242.0.tmp";  // a part's write in flight, or a kill's remains
  const char* not_parts[] = {
      "10de-2b85-9b460000.bin.part-9e3779b97f4a7c150001a2b3c4",    // 26 digits
      "10de-2b85-9b460000.bin.part-9e3779b97f4a7c150001a2b3c4d5",  // 28
      "10de-2b85-9b460000.bin.part-9E3779B97F4A7C150001A2B3C4F",   // upper case (27)
      "10de-2b85-9b460000.bin.part-9e3779b97f4a7c150001a2b3c4g",   // not hexadecimal (27)
      "10de-2b85-9a4a8000.bin.part-9e3779b97f4a7c150001a2b3c4d",   // another file's part
      "10de-2b85-9b460000.bin.4242.0.tmp",                         // the file's own copy
  };
  for (const std::string& name : {file, part_a, part_b, copy})
    REQUIRE(io::write_file(io::join_path(dir, name), "x") == io::Status::Ok);
  for (const char* name : not_parts)
    REQUIRE(io::write_file(io::join_path(dir, name), "x") == io::Status::Ok);
  REQUIRE(io::make_directories(io::join_path(dir, file + ".part-" + digits.substr(1, 27))) ==
          io::Status::Ok);

  CHECK(gfx::is_pipeline_cache_part(file, part_a));
  CHECK_FALSE(gfx::is_pipeline_cache_part(file, copy));
  CHECK_FALSE(gfx::is_pipeline_cache_part(file, file));
  CHECK_FALSE(gfx::is_pipeline_cache_part("", ".part-" + digits.substr(0, 27)));
  for (const char* name : not_parts)
    CHECK_FALSE_MESSAGE(gfx::is_pipeline_cache_part(file, name), std::string(name));

  const Vector<std::string> parts = gfx::pipeline_cache_parts(io::join_path(dir, file));
  REQUIRE(parts.size() == 2);
  CHECK(io::file_name(parts[0]) == std::min(part_a, part_b));
  CHECK(io::file_name(parts[1]) == std::max(part_a, part_b));
  CHECK(gfx::pipeline_cache_parts(tmp.file("missing/10de-2b85-9b460000.bin")).empty());

  // The sweep: a part's copy younger than the age stays (it may be a write in flight), an older one
  // goes with the file's own copy, and the parts and everything else stay.
  io::FileInfo info;
  REQUIRE(io::stat_file(io::join_path(dir, copy), info) == io::Status::Ok);
  CHECK(gfx::sweep_pipeline_cache_temps(dir, info.modified_unix_ms + 60 * 1000) == 0);
  CHECK(io::exists(io::join_path(dir, copy)));
  CHECK(gfx::sweep_pipeline_cache_temps(
            dir, info.modified_unix_ms + gfx::k_pipeline_cache_temp_age_ms + 60 * 1000) == 2);
  CHECK_FALSE(io::exists(io::join_path(dir, copy)));
  CHECK_FALSE(io::exists(io::join_path(dir, "10de-2b85-9b460000.bin.4242.0.tmp")));
  for (const std::string& name : {file, part_a, part_b})
    CHECK(io::exists(io::join_path(dir, name)));
  for (u32 i = 0; i < 5; ++i)
    CHECK(io::exists(io::join_path(dir, not_parts[i])));
  CHECK(gfx::pipeline_cache_parts(io::join_path(dir, file)).size() == 2);
}

// The batch (pipeline_batch.h; gfx.md, "Pipelines created in parallel"; R149): inside it a create
// call records and returns, the handle null and a compute layout already made; a nested batch's
// end leaves the work to the outer one; another thread's creation is made at once; the end fills
// every out-parameter; a batch dropped without its end compiles nothing; every creation is timed
// under its module's name, and the fill computes the same bytes through a batched pipeline.
TEST_CASE("pipeline batch: recorded, compiled together at its end, timed under the shader's name") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  const gfx::Handles& h = device.handles();
  std::string error;
  gfx::ShaderModuleHandle module =
      gfx::create_shader_module(device, shaders::k_fill_spirv, shaders::k_fill_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  gfx::name_shader_module(device, module, "fill");
  VkDescriptorSetLayoutBinding binding{};
  binding.binding = 0;
  binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  binding.descriptorCount = 1;
  binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  VkDescriptorSetLayoutCreateInfo layout_info{};
  layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  layout_info.bindingCount = 1;
  layout_info.pBindings = &binding;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  REQUIRE(vkCreateDescriptorSetLayout(h.device, &layout_info, nullptr, &set_layout) == VK_SUCCESS);
  const gfx::DescriptorSetLayoutHandle layouts[] = {gfx::vk::wrap(set_layout)};
  auto make = [&](gfx::ComputePipeline& out) {
    // The entry point from a buffer that dies before the batch's end: the request owns its copy.
    std::string entry = "fill";
    return gfx::create_compute_pipeline(device, module, entry.c_str(), layouts, sizeof(FillParams),
                                        out, &error);
  };

  constexpr u32 k_batched = 6;
  gfx::ComputePipeline batched[k_batched];
  gfx::ComputePipeline elsewhere;
  {
    gfx::PipelineBatch batch(device);
    for (u32 i = 0; i + 1 < k_batched; ++i) {
      REQUIRE_MESSAGE(make(batched[i]), error);
      CHECK(batched[i].layout.valid());
      CHECK_FALSE(batched[i].pipeline.valid());
    }
    {
      gfx::PipelineBatch inner(device);
      REQUIRE_MESSAGE(make(batched[k_batched - 1]), error);
      CHECK(inner.end(&error));
      CHECK_FALSE(batched[k_batched - 1].pipeline.valid());  // the outer end compiles it
    }
    std::thread other([&] { (void)make(elsewhere); });
    other.join();
    CHECK(elsewhere.pipeline.valid());  // another thread's creation is not the batch's
    REQUIRE_MESSAGE(batch.end(&error), error);
  }
  for (const gfx::ComputePipeline& p : batched)
    CHECK(p.pipeline.valid());

  gfx::ComputePipeline dropped;
  {
    gfx::PipelineBatch batch(device);
    REQUIRE(make(dropped));
  }
  CHECK(dropped.layout.valid());
  CHECK_FALSE(dropped.pipeline.valid());
  gfx::ComputePipeline now;
  REQUIRE(make(now));
  CHECK(now.pipeline.valid());

  Vector<gfx::PipelineCreation> creations;
  gfx::pipeline_creations(device, creations);
  REQUIRE(creations.size() == k_batched + 2);  // the batch, the other thread's, the last one
  u32 in_batch = 0;
  for (const gfx::PipelineCreation& c : creations) {
    CHECK(c.shader == "fill");
    CHECK(c.entry == "fill");
    CHECK(c.kind == gfx::PipelineKind::Compute);
    CHECK(c.spirv_bytes == shaders::k_fill_spirv_size);
    CHECK(c.ok);
    CHECK(c.seconds >= 0.0);
    in_batch += c.batched ? 1u : 0u;
  }
  CHECK(in_batch == k_batched);
  CHECK_FALSE(creations[creations.size() - 1].batched);
  Vector<gfx::PipelineBatchRecord> batches;
  gfx::pipeline_batches(device, batches);
  REQUIRE(batches.size() == 1);  // the nested end and the dropped batch compiled nothing
  CHECK(batches[0].count == k_batched);
  CHECK(batches[0].threads >= 1);
  CHECK(batches[0].sum_seconds >= batches[0].largest_seconds);
  const JsonValue summary = gfx::pipeline_creations_json(device);
  u64 count = 0;
  REQUIRE(summary.find("count")->get_u64(count));
  CHECK(count == creations.size());
  CHECK(summary.find("slowest")->size() == creations.size());

  for (gfx::ComputePipeline& p : batched)
    gfx::destroy_compute_pipeline(device, p);
  gfx::destroy_compute_pipeline(device, elsewhere);
  gfx::destroy_compute_pipeline(device, dropped);
  gfx::destroy_compute_pipeline(device, now);
  vkDestroyDescriptorSetLayout(h.device, set_layout, nullptr);
  gfx::destroy_shader_module(device, module);
}

// R377 (pipeline_batch.h, "The creations after the first frame"; gfx.md, "Pipelines after the
// first frame"): nothing counts late on a device never marked; after the mark a creation counts
// `after_first_frame`, and one asked for inside a reload scope counts `reloaded` instead — batched
// as well, its answer taken on the asking thread although a pool thread compiles it — and the
// summary block says both.
TEST_CASE("pipeline creations: counted after the first frame, and a reload apart") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  const gfx::Handles& h = device.handles();
  std::string error;
  gfx::ShaderModuleHandle module =
      gfx::create_shader_module(device, shaders::k_fill_spirv, shaders::k_fill_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  VkDescriptorSetLayoutBinding binding{};
  binding.binding = 0;
  binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  binding.descriptorCount = 1;
  binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  VkDescriptorSetLayoutCreateInfo layout_info{};
  layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  layout_info.bindingCount = 1;
  layout_info.pBindings = &binding;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  REQUIRE(vkCreateDescriptorSetLayout(h.device, &layout_info, nullptr, &set_layout) == VK_SUCCESS);
  const gfx::DescriptorSetLayoutHandle layouts[] = {gfx::vk::wrap(set_layout)};
  auto make = [&](gfx::ComputePipeline& out) {
    return gfx::create_compute_pipeline(device, module, "fill", layouts, sizeof(FillParams), out,
                                        &error);
  };
  gfx::ComputePipeline before;
  REQUIRE_MESSAGE(make(before), error);
  CHECK_FALSE(gfx::first_frame_marked(device));
  gfx::PipelineLateCounts counts = gfx::pipeline_late_counts(device);
  CHECK(counts.before_first_frame == 1);
  CHECK(counts.after_first_frame == 0);
  CHECK(counts.reloaded == 0);

  gfx::mark_first_frame(device);
  gfx::mark_first_frame(device);  // the first mark counts, a second changes nothing
  CHECK(gfx::first_frame_marked(device));
  gfx::ComputePipeline late;
  REQUIRE_MESSAGE(make(late), error);
  constexpr u32 k_reloaded = 3;
  gfx::ComputePipeline reloaded[k_reloaded];
  {
    const gfx::PipelineReloadScope reloading;
    REQUIRE_MESSAGE(make(reloaded[0]), error);
  }
  {
    // Asked inside the scope and compiled at an end outside it: the answer is the asker's, taken
    // when it asked, never the thread's or the moment's that records the creation.
    gfx::PipelineBatch batch(device);
    {
      const gfx::PipelineReloadScope reloading;
      for (u32 i = 1; i < k_reloaded; ++i)
        REQUIRE_MESSAGE(make(reloaded[i]), error);
    }
    REQUIRE_MESSAGE(batch.end(&error), error);
  }
  for (const gfx::ComputePipeline& p : reloaded)
    CHECK(p.pipeline.valid());
  counts = gfx::pipeline_late_counts(device);
  CHECK(counts.before_first_frame == 1);
  CHECK(counts.after_first_frame == 1);
  CHECK(counts.reloaded == k_reloaded);

  const JsonValue summary = gfx::pipeline_creations_json(device);
  const JsonValue* after = summary.find("after_first_frame");
  const JsonValue* again = summary.find("reloaded");
  REQUIRE(after != nullptr);
  REQUIRE(again != nullptr);
  u64 value = 0;
  REQUIRE(after->get_u64(value));
  CHECK(value == 1);
  REQUIRE(again->get_u64(value));
  CHECK(value == k_reloaded);

  gfx::destroy_compute_pipeline(device, before);
  gfx::destroy_compute_pipeline(device, late);
  for (gfx::ComputePipeline& p : reloaded)
    gfx::destroy_compute_pipeline(device, p);
  vkDestroyDescriptorSetLayout(h.device, set_layout, nullptr);
  gfx::destroy_shader_module(device, module);
}

namespace {

// R402's maker for the case below: the fill pipeline, once for an ask and once more if the ask was
// refused. A refused ask returns false from the create call with `made` left empty; the scope's
// tally says why, so the maker answers true.
struct FillMaker {
  const gfx::Device* device = nullptr;
  gfx::ShaderModuleHandle module;
  gfx::DescriptorSetLayoutHandle layout;
  gfx::ComputePipeline made[2];
  std::atomic<u32> calls{0};

  static bool make(void* context, const gfx::PipelineJob& job) {
    auto* self = static_cast<FillMaker*>(context);
    const u32 call = self->calls.fetch_add(1);
    if (call >= 2 || job.key != 1) return false;
    const gfx::DescriptorSetLayoutHandle layouts[] = {self->layout};
    (void)gfx::create_compute_pipeline(*self->device, self->module, "fill", layouts,
                                       sizeof(FillParams), self->made[call]);
    return true;
  }
};

}  // namespace

// R402 (pipeline_runner.h; gfx.md, "The pipeline queue"): a pipeline the device has made once is
// made again by the queue's runner on a thread of its own, its first job a cache-only ask where
// the device offers one. Every creation the runner makes is the queue's and none counts as made
// after the first frame, though the device's first frame is marked. Whether the driver answers
// the ask from the cache or refuses it (and the compile follows) is the driver's, so the case
// holds the sum and not which. The revert it is for: `describe_request` without `!request.queued`
// in `after_first_frame`. `pipeline_late_counts` still counts that creation `queued` (it reads
// `queued` first), but the summary's `after_first_frame` counts every creation marked so, and
// moves from 0 to 1.
TEST_CASE(
    "pipeline runner: a made pipeline is made again by the queue, as its own and never "
    "after the first frame") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  const gfx::Handles& h = device.handles();
  std::string error;
  gfx::ShaderModuleHandle module =
      gfx::create_shader_module(device, shaders::k_fill_spirv, shaders::k_fill_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  VkDescriptorSetLayoutBinding binding{};
  binding.binding = 0;
  binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  binding.descriptorCount = 1;
  binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  VkDescriptorSetLayoutCreateInfo layout_info{};
  layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  layout_info.bindingCount = 1;
  layout_info.pBindings = &binding;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  REQUIRE(vkCreateDescriptorSetLayout(h.device, &layout_info, nullptr, &set_layout) == VK_SUCCESS);
  const gfx::DescriptorSetLayoutHandle layouts[] = {gfx::vk::wrap(set_layout)};
  gfx::ComputePipeline first;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "fill", layouts, sizeof(FillParams),
                                               first, &error),
                  error);
  gfx::mark_first_frame(device);

  FillMaker maker;
  maker.device = &device;
  maker.module = module;
  maker.layout = layouts[0];
  gfx::PipelineQueueConfig config;
  config.max_jobs = 2;
  config.cache_control = device.features().pipeline_cache_control;
  gfx::PipelineQueueEntryDesc entry;
  entry.key = 1;
  entry.shader = "fill";
  entry.entry = "fill";
  gfx::PipelineQueueCounts counts;
  {
    gfx::PipelineRunner runner(config, gfx::PipelineMaker{&maker, &FillMaker::make});
    runner.want(7, &entry, 1);
    runner.drain();
    CHECK(runner.region_state(7) == gfx::PipelineRegionState::ready);
    counts = runner.counts();
  }
  const u32 made =
      (maker.made[0].pipeline.valid() ? 1u : 0u) + (maker.made[1].pipeline.valid() ? 1u : 0u);
  CHECK(made == 1);
  CHECK(counts.from_cache + counts.compiled_cold == 1);
  CHECK(counts.failed == 0);
  const u64 asks_expected = config.cache_control ? 1u : 0u;
  CHECK(counts.cache_asks == asks_expected);
  const gfx::PipelineLateCounts late = gfx::pipeline_late_counts(device);
  CHECK(late.before_first_frame == 1);
  CHECK(late.after_first_frame == 0);
  CHECK(late.queued == 1);
  const JsonValue summary = gfx::pipeline_creations_json(device);
  const JsonValue* after = summary.find("after_first_frame");
  REQUIRE(after != nullptr);
  u64 after_count = 0;
  REQUIRE(after->get_u64(after_count));
  CHECK(after_count == 0);

  for (gfx::ComputePipeline& p : maker.made)
    gfx::destroy_compute_pipeline(device, p);
  gfx::destroy_compute_pipeline(device, first);
  vkDestroyDescriptorSetLayout(h.device, set_layout, nullptr);
  gfx::destroy_shader_module(device, module);
}

// R377 (pipeline.h, `salt_spirv`; gfx.md, "A salted compile"): without a device, the salt adds one
// `OpSourceExtension` at the head of the debug section and moves no other word, so the module
// reflects the same; two salts make two modules and one salt the same one twice; words that are not
// a module are refused.
TEST_CASE("shader salt: one debug instruction, every other word kept, new bytes per salt") {
  Vector<u32> words(static_cast<u32>(shaders::k_fill_spirv_size / 4));
  std::memcpy(words.data(), shaders::k_fill_spirv, shaders::k_fill_spirv_size);
  const std::span<const u32> plain(words.data(), words.size());
  Vector<u32> a;
  Vector<u32> again;
  Vector<u32> b;
  std::string error;
  REQUIRE_MESSAGE(gfx::salt_spirv(plain, "one", a, &error), error);
  REQUIRE_MESSAGE(gfx::salt_spirv(plain, "one", again, &error), error);
  REQUIRE_MESSAGE(gfx::salt_spirv(plain, "two", b, &error), error);
  // "engine-salt one" is 15 bytes: four words with its nul, and the instruction's own word.
  REQUIRE(a.size() == words.size() + 5u);
  CHECK(std::memcmp(a.data(), again.data(), usize{a.size()} * 4u) == 0);
  REQUIRE(b.size() == a.size());
  CHECK(std::memcmp(a.data(), b.data(), usize{a.size()} * 4u) != 0);
  // Where it went: every instruction before it sets a mode, and the words around it are the
  // module's own, in order.
  u32 at = 5;
  while (at < words.size()) {
    const u32 op = words[at] & 0xffffu;
    const bool mode =
        op == 17u || op == 10u || op == 11u || op == 14u || op == 15u || op == 16u || op == 331u;
    if (!mode) break;
    at += words[at] >> 16;
  }
  CHECK((a[at] & 0xffffu) == 4u);  // OpSourceExtension
  CHECK((a[at] >> 16) == 5u);
  CHECK(std::memcmp(a.data(), words.data(), usize{at} * 4u) == 0);
  CHECK(std::memcmp(a.data() + at + 5u, words.data() + at, usize{words.size() - at} * 4u) == 0);
  gfx::ShaderReflection before;
  gfx::ShaderReflection after;
  REQUIRE(gfx::reflect_spirv(plain, before, &error));
  REQUIRE_MESSAGE(gfx::reflect_spirv(std::span<const u32>(a.data(), a.size()), after, &error),
                  error);
  REQUIRE(after.entry_points.size() == before.entry_points.size());
  for (u32 i = 0; i < before.entry_points.size(); ++i)
    CHECK(after.entry_points[i].name == before.entry_points[i].name);
  CHECK(after.bindings.size() == before.bindings.size());
  CHECK(after.push_constant_bytes == before.push_constant_bytes);
  // Refused: no header, and an instruction that claims more than the module holds.
  Vector<u32> refused;
  CHECK_FALSE(gfx::salt_spirv(std::span<const u32>(words.data(), 3), "one", refused, &error));
  Vector<u32> overrun = words;
  overrun[5] = (0xffffu << 16) | (overrun[5] & 0xffffu);
  CHECK_FALSE(gfx::salt_spirv(std::span<const u32>(overrun.data(), overrun.size()), "one", refused,
                              &error));
}

namespace {

// ENGINE_SHADER_SALT for the devices opened after it; "" removes it.
void set_salt_switch(const char* value) {
#if defined(_WIN32)
  (void)_putenv_s("ENGINE_SHADER_SALT", value);
#else
  if (value[0] == '\0') {
    (void)unsetenv("ENGINE_SHADER_SALT");
  } else {
    (void)setenv("ENGINE_SHADER_SALT", value, 1);
  }
#endif
}

// The fill's output on a new device under the salt `value`, and its one module's size as the
// device's timings recorded it.
bool salted_fill(const char* value, Vector<u32>& out, u64& module_bytes) {
  set_salt_switch(value);
  gfx::Device device;
  const bool opened = gfx_test::open_device(device);
  set_salt_switch("");
  if (!opened) return false;
  REQUIRE(fill(device, out));
  Vector<gfx::PipelineCreation> creations;
  gfx::pipeline_creations(device, creations);
  REQUIRE(creations.size() == 1);
  module_bytes = creations[0].spirv_bytes;
  return true;
}

}  // namespace

// R377 (gfx.md, "A salted compile"): with a device, a salted device hands the driver the salted
// module — larger by the instruction — and the program computes the same bytes.
TEST_CASE("shader salt: the device compiles the salted module, and computes the same bytes") {
  Vector<u32> plain;
  u64 plain_bytes = 0;
  if (!salted_fill("", plain, plain_bytes)) return;
  Vector<u32> salted;
  u64 salted_bytes = 0;
  REQUIRE(salted_fill("r377-case", salted, salted_bytes));
  CHECK(plain_bytes == shaders::k_fill_spirv_size);
  CHECK(salted_bytes > plain_bytes);
  REQUIRE(salted.size() == plain.size());
  CHECK(std::memcmp(salted.data(), plain.data(), usize{plain.size()} * 4u) == 0);
}

// The driver's own statistics (pipeline_batch.h; gfx.md, "What the driver says a pipeline costs";
// R205): with ENGINE_PIPELINE_STATISTICS=1 a device whose driver offers
// VK_KHR_pipeline_executable_properties keeps each executable's numbers with the creation and the
// summary writes them; without the switch nothing is asked and nothing is kept.
namespace {

void set_statistics_switch(const char* value) {
#if defined(_WIN32)
  (void)_putenv_s("ENGINE_PIPELINE_STATISTICS", value);
#else
  (void)setenv("ENGINE_PIPELINE_STATISTICS", value, 1);
#endif
}

// One compute pipeline of the fill on a new device; its creation's statistics into `out`.
bool fill_statistics(bool on, bool& offered, Vector<gfx::PipelineStatistic>& out) {
  set_statistics_switch(on ? "1" : "0");
  gfx::Device device;
  const bool opened = gfx_test::open_device(device);
  set_statistics_switch("0");
  if (!opened) return false;
  offered = device.handles().pipeline_statistics;
  std::string error;
  gfx::ShaderModuleHandle module =
      gfx::create_shader_module(device, shaders::k_fill_spirv, shaders::k_fill_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  VkDescriptorSetLayoutBinding binding{};
  binding.binding = 0;
  binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  binding.descriptorCount = 1;
  binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  VkDescriptorSetLayoutCreateInfo layout_info{};
  layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  layout_info.bindingCount = 1;
  layout_info.pBindings = &binding;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  REQUIRE(vkCreateDescriptorSetLayout(device.handles().device, &layout_info, nullptr,
                                      &set_layout) == VK_SUCCESS);
  const gfx::DescriptorSetLayoutHandle layouts[] = {gfx::vk::wrap(set_layout)};
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "fill", layouts, sizeof(FillParams),
                                               pipeline, &error),
                  error);
  Vector<gfx::PipelineCreation> creations;
  gfx::pipeline_creations(device, creations);
  REQUIRE(creations.size() == 1);
  out = creations[0].statistics;
  const JsonValue summary = gfx::pipeline_creations_json(device);
  const JsonValue* slowest = summary.find("slowest");
  REQUIRE(slowest != nullptr);
  CHECK(((*slowest)[0].find("statistics") != nullptr) == !out.empty());
  gfx::destroy_compute_pipeline(device, pipeline);
  vkDestroyDescriptorSetLayout(device.handles().device, set_layout, nullptr);
  gfx::destroy_shader_module(device, module);
  return true;
}

}  // namespace

TEST_CASE("pipeline statistics: the driver's own numbers kept with a creation, behind a switch") {
  bool offered = false;
  Vector<gfx::PipelineStatistic> off;
  if (!fill_statistics(false, offered, off)) return;
  CHECK_FALSE(offered);
  CHECK(off.empty());
  Vector<gfx::PipelineStatistic> on;
  REQUIRE(fill_statistics(true, offered, on));
  if (!offered) {
    MESSAGE("the driver offers no VK_KHR_pipeline_executable_properties: nothing is kept");
    CHECK(on.empty());
    return;
  }
  REQUIRE_FALSE(on.empty());
  for (const gfx::PipelineStatistic& s : on) {
    CHECK_FALSE(s.executable.empty());
    CHECK_FALSE(s.name.empty());
  }
}

// ---- a cache a list (R381; device.h, `open_pipeline_list`; gfx.md, "A file a list") ------------

TEST_CASE("pipeline cache by list: a list's file is named by its device, its driver and its list") {
  const gfx::PipelineCacheIdentity id = some_device();
  const std::string file = gfx::pipeline_list_cache_file("d/pipeline-cache", id, 0x1a2bu);
  CHECK(file == "d/pipeline-cache/lists/10de-2b85-9a4a8000/0000000000001a2b.bin");
  CHECK(gfx::pipeline_list_cache_file("d", id, ~u64{0}).ends_with("/ffffffffffffffff.bin"));
  gfx::PipelineCacheIdentity other = id;
  other.driver_version += 1;
  const std::string mine = gfx::pipeline_list_cache_file("d", id, 1);
  const std::string others = gfx::pipeline_list_cache_file("d", other, 1);
  CHECK(io::parent_path(mine) != io::parent_path(others));  // a folder a driver
  // Never the one file's name, whatever the list.
  CHECK(gfx::pipeline_list_cache_file("d", id, 0) != gfx::pipeline_cache_file("d", id));
}

namespace {

std::string bytes_of(const std::string& path) {
  std::string bytes;
  REQUIRE_MESSAGE(io::read_file(path, bytes) == io::Status::Ok, path);
  return bytes;
}

constexpr u64 k_list_a = 0xa11ce;
constexpr u64 k_list_b = 0xb0b;

}  // namespace

// Off is the one file, and no list can be opened. On, over the same directory: the one file is
// neither read (its pipeline is made again) nor written (its bytes are what they were); each list
// has a file of its own, holding its own pipelines and not the other's; changing back to a list
// reads nothing again; and the next device reads the file of the list it opens and no other.
TEST_CASE("pipeline cache by list: each list reads and writes its own file, never the one file") {
  const test::TempDir tmp("gfx_pipeline_cache_lists");
  REQUIRE(tmp.ok());
  gfx::DeviceOptions options;
  options.pipeline_cache_dir = tmp.file("pipeline-cache");
  const test::ScopedEnv cache_on(test::k_pipeline_cache_env, "1");
  std::string one_file;
  {
    gfx::Device device;
    if (!gfx_test::open_device(device, options)) return;
    CHECK_FALSE(device.pipeline_cache_by_list());
    CHECK(device.pipeline_cache().enabled);
    one_file = device.pipeline_cache().path;
    CHECK_FALSE(device.open_pipeline_list(k_list_a));
    CHECK(device.pipeline_cache().path == one_file);
    const Made nine = fill_pipeline(device, 9);
    if (!nine.feedback) {
      MESSAGE(
          "the driver gives no creation feedback: whether a pipeline came from the cache is "
          "not said here");
      return;
    }
    CHECK_FALSE(nine.from_cache);
  }
  Vector<io::DirEntry> entries;
  REQUIRE(io::list_directory(options.pipeline_cache_dir, entries) == io::Status::Ok);
  CHECK(entries.size() == 1);  // the one file, and no folder of lists
  const std::string before = bytes_of(one_file);

  options.pipeline_cache_by_list = true;
  std::string path_a;
  std::string path_b;
  {
    gfx::Device device;
    REQUIRE(gfx_test::open_device(device, options));
    CHECK(device.pipeline_cache_by_list());
    CHECK_FALSE(device.pipeline_cache().enabled);  // no list named: no cache, and no file read
    CHECK_FALSE(device.pipeline_cache().loaded);
    CHECK(device.save_pipeline_cache());  // nothing to write
    REQUIRE(device.open_pipeline_list(k_list_a));
    path_a = device.pipeline_cache().path;
    CHECK(device.pipeline_cache().enabled);
    CHECK_FALSE(device.pipeline_cache().loaded);
    CHECK_FALSE(fill_pipeline(device, 9).from_cache);  // it is in the one file, which was not read
    CHECK_FALSE(fill_pipeline(device, 1).from_cache);

    REQUIRE(device.open_pipeline_list(k_list_b));
    path_b = device.pipeline_cache().path;
    CHECK(path_b != path_a);
    CHECK_FALSE_MESSAGE(fill_pipeline(device, 1).from_cache, "list B answered from list A's cache");
    CHECK_FALSE(fill_pipeline(device, 2).from_cache);
    REQUIRE(device.save_pipeline_cache());  // the open list's, B
    CHECK(io::exists(path_b));
    CHECK_FALSE(io::exists(path_a));

    REQUIRE(device.open_pipeline_list(k_list_a));
    CHECK(device.pipeline_cache().path == path_a);
    CHECK_FALSE(device.pipeline_cache().loaded);  // no file was read for it, then or now
    CHECK(fill_pipeline(device, 1).from_cache);
    CHECK_FALSE(fill_pipeline(device, 2).from_cache);
    // The device's end writes A, which grew and was never saved, and finds B written.
  }
  CHECK(io::exists(path_a));
  CHECK_MESSAGE(bytes_of(one_file) == before, "a device that keeps a cache a list wrote the one");
  entries.clear();
  REQUIRE(io::list_directory(io::parent_path(path_a), entries) == io::Status::Ok);
  CHECK(entries.size() == 2);  // the two lists' files, and no temporary copy beside them

  gfx::Device next;
  REQUIRE(gfx_test::open_device(next, options));
  REQUIRE(next.open_pipeline_list(k_list_b));
  CHECK(next.pipeline_cache().loaded);
  CHECK(next.pipeline_cache().loaded_bytes == bytes_of(path_b).size());  // B's bytes and no more
  CHECK(fill_pipeline(next, 1).from_cache);
  CHECK(fill_pipeline(next, 2).from_cache);
  CHECK_FALSE_MESSAGE(fill_pipeline(next, 9).from_cache, "list A's file was read for list B");
}

// The file's own rules hold a list's file as they hold the one: a stranger's header is not used and
// is replaced once the list makes something, and two devices on one list both keep what they made.
TEST_CASE("pipeline cache by list: a stranger's file is ignored, and two devices keep both") {
  const test::TempDir tmp("gfx_pipeline_cache_list_publish");
  REQUIRE(tmp.ok());
  gfx::DeviceOptions options;
  options.pipeline_cache_dir = tmp.file("pipeline-cache");
  options.pipeline_cache_by_list = true;
  const test::ScopedEnv cache_on(test::k_pipeline_cache_env, "1");
  std::string path;
  {
    gfx::Device probe;
    if (!gfx_test::open_device(probe, options)) return;
    REQUIRE(probe.open_pipeline_list(k_list_a));
    path = probe.pipeline_cache().path;
  }
  CHECK_FALSE(io::exists(path));  // a list that made nothing writes nothing
  REQUIRE(gfx::write_pipeline_cache_file(path, "not a pipeline cache"));
  {
    gfx::Device first;
    REQUIRE(gfx_test::open_device(first, options));
    REQUIRE(first.open_pipeline_list(k_list_a));
    CHECK_FALSE(first.pipeline_cache().loaded);
    CHECK_FALSE(first.pipeline_cache().ignored.empty());
    gfx::Device second;
    REQUIRE(gfx_test::open_device(second, options));
    REQUIRE(second.open_pipeline_list(k_list_a));
    const Made one = fill_pipeline(first, 1);
    const Made two = fill_pipeline(second, 2);
    if (!one.feedback || !two.feedback) {
      MESSAGE(
          "the driver gives no creation feedback: whether a pipeline came from the cache is "
          "not said here");
      return;
    }
    REQUIRE(first.save_pipeline_cache());
    REQUIRE(second.save_pipeline_cache());  // merges the first's file before it writes
  }
  {
    gfx::Device third;
    REQUIRE(gfx_test::open_device(third, options));
    REQUIRE(third.open_pipeline_list(k_list_a));
    CHECK(third.pipeline_cache().loaded);
    CHECK_MESSAGE(fill_pipeline(third, 1).from_cache, "the first device's pipeline was dropped");
    CHECK_MESSAGE(fill_pipeline(third, 2).from_cache,
                  "the second device's pipeline was not written");
  }

  // A whole cache under another device's header (one byte of the UUID changed): not read, and not
  // merged into what replaces it.
  std::string bytes = bytes_of(path);
  REQUIRE(bytes.size() > gfx::k_pipeline_cache_header_bytes);
  bytes[20] = static_cast<char>(bytes[20] ^ 0x5a);
  REQUIRE(gfx::write_pipeline_cache_file(path, bytes));
  {
    gfx::Device fourth;
    REQUIRE(gfx_test::open_device(fourth, options));
    REQUIRE(fourth.open_pipeline_list(k_list_a));
    CHECK_FALSE(fourth.pipeline_cache().loaded);
    CHECK(fourth.pipeline_cache().ignored == "another device's or driver's header");
    CHECK_FALSE_MESSAGE(fill_pipeline(fourth, 1).from_cache, "a stranger's file was read");
  }
  gfx::Device fifth;
  REQUIRE(gfx_test::open_device(fifth, options));
  REQUIRE(fifth.open_pipeline_list(k_list_a));
  CHECK_MESSAGE(fifth.pipeline_cache().loaded, "the stranger's file was not replaced");
  CHECK(fill_pipeline(fifth, 1).from_cache);
  CHECK_FALSE_MESSAGE(fill_pipeline(fifth, 2).from_cache, "a stranger's file was merged");
}

// The renderer names a list before it knows the whole of it (scene_pipeline_cache.h), so a file is
// what the loads that named it made and never a claim to be complete: a pipeline the file lacks is
// made, joins it beside what it held, and is there for the next device that names the list.
TEST_CASE("pipeline cache by list: a pipeline the list did not foresee joins its file") {
  const test::TempDir tmp("gfx_pipeline_cache_list_grows");
  REQUIRE(tmp.ok());
  gfx::DeviceOptions options;
  options.pipeline_cache_dir = tmp.file("pipeline-cache");
  options.pipeline_cache_by_list = true;
  const test::ScopedEnv cache_on(test::k_pipeline_cache_env, "1");
  std::string path;
  {
    gfx::Device device;
    if (!gfx_test::open_device(device, options)) return;
    REQUIRE(device.open_pipeline_list(k_list_a));
    path = device.pipeline_cache().path;
    if (!fill_pipeline(device, 1).feedback) {
      MESSAGE(
          "the driver gives no creation feedback: whether a pipeline came from the cache is "
          "not said here");
      return;
    }
  }
  {
    gfx::Device device;
    REQUIRE(gfx_test::open_device(device, options));
    REQUIRE(device.open_pipeline_list(k_list_a));
    CHECK(device.pipeline_cache().loaded);
    CHECK(fill_pipeline(device, 1).from_cache);
    CHECK_FALSE(fill_pipeline(device, 2).from_cache);  // not in the file
    // The device's end writes the list again, which has grown past the file it read.
  }
  gfx::Device next;
  REQUIRE(gfx_test::open_device(next, options));
  REQUIRE(next.open_pipeline_list(k_list_a));
  CHECK_MESSAGE(fill_pipeline(next, 1).from_cache, "what the file held was lost as it grew");
  CHECK_MESSAGE(fill_pipeline(next, 2).from_cache, "the pipeline not foreseen was not kept");
  Vector<io::DirEntry> entries;
  REQUIRE(io::list_directory(io::parent_path(path), entries) == io::Status::Ok);
  CHECK(entries.size() == 1);  // the one list's file
}

// A run's directory is one file written once a process (T272), whatever the option asks: the
// suites' shared compiles are the reason it exists.
TEST_CASE("pipeline cache by list: a run's directory keeps its one file") {
  const test::TempDir tmp("gfx_pipeline_cache_list_run");
  REQUIRE(tmp.ok());
  const std::string run = test::pipeline_cache_switch(tmp.file("run"), "gfx_tests");
  REQUIRE(run != "0");
  const test::ScopedEnv in_the_run(test::k_pipeline_cache_env, run);
  gfx::DeviceOptions options;
  options.pipeline_cache_by_list = true;
  gfx::Device device;
  if (!gfx_test::open_device(device, options)) return;
  CHECK_FALSE(device.pipeline_cache_by_list());
  CHECK_FALSE(device.open_pipeline_list(k_list_a));
  CHECK(device.pipeline_cache().enabled);
  CHECK(io::parent_path(device.pipeline_cache().path) == run);
}
