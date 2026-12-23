#include <core/log/log.h>
#include <core/time/time.h>
#include <domain/gfx/acceleration.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/opacity_micromap.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/shader_library.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace engine::gfx {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_micromap, "gfx.micromap");

void set_message(std::string* error, const std::string& message) {
  if (error != nullptr) *error = message;
}

constexpr u64 k_input_alignment = 256;  // VUID: data and triangleArray addresses, 256-aligned

u64 align_up(u64 value, u64 alignment) noexcept {
  return (value + alignment - 1) / alignment * alignment;
}

// A bilinear lookup on the CPU with wrapped addressing, texel centres at half-integers: what the
// shader's `SampleLevel(..., 0).a` computes up to the filter's precision.
f32 bilinear(std::span<const u8> alpha, u32 width, u32 height, f32 u, f32 v) noexcept {
  const f32 x = u * static_cast<f32>(width) - 0.5f;
  const f32 y = v * static_cast<f32>(height) - 0.5f;
  const f32 fx = std::floor(x);
  const f32 fy = std::floor(y);
  const f32 ax = x - fx;
  const f32 ay = y - fy;
  auto texel = [&](i64 tx, i64 ty) {
    const i64 w = static_cast<i64>(width);
    const i64 h = static_cast<i64>(height);
    tx = ((tx % w) + w) % w;
    ty = ((ty % h) + h) % h;
    return static_cast<f32>(alpha[static_cast<usize>(ty * w + tx)]) / 255.0f;
  };
  const i64 ix = static_cast<i64>(fx);
  const i64 iy = static_cast<i64>(fy);
  const f32 a0 = texel(ix, iy) + (texel(ix + 1, iy) - texel(ix, iy)) * ax;
  const f32 a1 = texel(ix, iy + 1) + (texel(ix + 1, iy + 1) - texel(ix, iy + 1)) * ax;
  return a0 + (a1 - a0) * ay;
}

}  // namespace

void micromap_micro_triangle(u32 index, u32 level, f32 (&out)[6]) noexcept {
  f32 b0[2] = {0.0f, 0.0f};
  f32 b1[2] = {1.0f, 0.0f};
  f32 b2[2] = {0.0f, 1.0f};
  for (u32 l = level; l > 0; --l) {
    const u32 digit = (index >> (2u * (l - 1u))) & 3u;
    const f32 m01[2] = {(b0[0] + b1[0]) * 0.5f, (b0[1] + b1[1]) * 0.5f};
    const f32 m12[2] = {(b1[0] + b2[0]) * 0.5f, (b1[1] + b2[1]) * 0.5f};
    const f32 m20[2] = {(b2[0] + b0[0]) * 0.5f, (b2[1] + b0[1]) * 0.5f};
    auto set = [](f32(&to)[2], const f32(&from)[2]) {
      to[0] = from[0];
      to[1] = from[1];
    };
    if (digit == 0u) {
      set(b1, m01);
      set(b2, m20);
    } else if (digit == 1u) {
      set(b0, m20);
      set(b1, m12);
      set(b2, m01);
    } else if (digit == 2u) {
      set(b0, m01);
      set(b2, m12);
    } else {
      set(b0, m12);
      set(b1, m20);
    }
  }
  out[0] = b0[0];
  out[1] = b0[1];
  out[2] = b1[0];
  out[3] = b1[1];
  out[4] = b2[0];
  out[5] = b2[1];
}

u32 micromap_reference_state(std::span<const u8> alpha, u32 width, u32 height, f32 factor,
                             f32 cutoff, const f32 (&t0)[2], const f32 (&t1)[2],
                             const f32 (&t2)[2]) noexcept {
  auto says = [&](f32 a) -> u32 {
    if (a >= cutoff + k_micromap_alpha_margin) return 1u;
    if (a < cutoff - k_micromap_alpha_margin) return 2u;
    return 3u;
  };
  const f32 w = static_cast<f32>(width);
  const f32 h = static_cast<f32>(height);
  const f32 lo_x = std::min({t0[0], t1[0], t2[0]}) * w - 0.5f - k_micromap_texel_margin;
  const f32 lo_y = std::min({t0[1], t1[1], t2[1]}) * h - 0.5f - k_micromap_texel_margin;
  const f32 hi_x = std::max({t0[0], t1[0], t2[0]}) * w - 0.5f + k_micromap_texel_margin;
  const f32 hi_y = std::max({t0[1], t1[1], t2[1]}) * h - 0.5f + k_micromap_texel_margin;
  const i64 x0 = static_cast<i64>(std::floor(lo_x));
  const i64 y0 = static_cast<i64>(std::floor(lo_y));
  const i64 x1 = static_cast<i64>(std::floor(hi_x));
  const i64 y1 = static_cast<i64>(std::floor(hi_y));
  u32 seen = 0;
  if (u64(x1 - x0 + 1) * u64(y1 - y0 + 1) > k_micromap_max_quads) {
    seen = 3u;
  } else {
    const i64 wi = static_cast<i64>(width);
    const i64 hi = static_cast<i64>(height);
    for (i64 y = y0; y <= y1 + 1; ++y) {
      for (i64 x = x0; x <= x1 + 1; ++x) {
        const i64 tx = ((x % wi) + wi) % wi;
        const i64 ty = ((y % hi) + hi) % hi;
        seen |= says(factor * static_cast<f32>(alpha[static_cast<usize>(ty * wi + tx)]) / 255.0f);
      }
    }
  }
  if (seen == 1u) return k_micromap_opaque;
  if (seen == 2u) return k_micromap_transparent;
  const f32 cu = (t0[0] + t1[0] + t2[0]) / 3.0f;
  const f32 cv = (t0[1] + t1[1] + t2[1]) / 3.0f;
  return factor * bilinear(alpha, width, height, cu, cv) >= cutoff ? k_micromap_unknown_opaque
                                                                   : k_micromap_unknown_transparent;
}

bool opacity_micromap_limits(const Device& device, u32& max_2state_level,
                             u32& max_4state_level) noexcept {
  max_2state_level = 0;
  max_4state_level = 0;
  if (!device.features().opacity_micromap) return false;
  VkPhysicalDeviceOpacityMicromapPropertiesEXT omm{};
  omm.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_PROPERTIES_EXT;
  VkPhysicalDeviceProperties2 props{};
  props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
  props.pNext = &omm;
  vkGetPhysicalDeviceProperties2(device.handles().physical, &props);
  max_2state_level = omm.maxOpacity2StateSubdivisionLevel;
  max_4state_level = omm.maxOpacity4StateSubdivisionLevel;
  return true;
}

bool micromap_device_identity(const Device& device, u8 (&out)[28]) noexcept {
  std::memset(out, 0, 28);
  if (device.handles().physical == VK_NULL_HANDLE) return false;
  VkPhysicalDeviceProperties props{};
  vkGetPhysicalDeviceProperties(device.handles().physical, &props);
  const u32 words[3] = {props.vendorID, props.deviceID, props.driverVersion};
  std::memcpy(out, words, sizeof(words));
  std::memcpy(out + sizeof(words), props.pipelineCacheUUID, 16);
  return true;
}

bool micromap_item_digests(const Device& device, ShaderLibrary& shaders,
                           const BindlessSet& bindless, const MicromapBakeInput& in,
                           Vector<u64>& out, std::string* error) {
  out.clear();
  if (!device.features().opacity_micromap) {
    set_message(error, "micromap_item_digests: the device has no VK_EXT_opacity_micromap");
    return false;
  }
  const u32 item_count = static_cast<u32>(in.items.size() / 2);
  if (item_count == 0) return true;
  const gfx::Shader* shader = shaders.get("opacity_micromap_bake", error);
  if (shader == nullptr) return false;
  const DescriptorSetLayoutHandle set_layout = bindless.layout();
  const std::span<const DescriptorSetLayoutHandle> layouts(&set_layout, 1);
  ComputePipeline pipeline;
  if (!create_compute_pipeline(device, shader->module, "omm_bake_main", layouts,
                               sizeof(MicromapBakeParams), pipeline, error)) {
    return false;
  }
  constexpr BufferUsage k_storage = BufferUsage::Storage | BufferUsage::ShaderDeviceAddress;
  BufferResource items;
  BufferResource sums;
  bool ok = upload_buffer(device, in.items.data(), u64{item_count} * 2 * sizeof(u32), k_storage,
                          items, error) &&
            create_buffer(device, u64{item_count} * sizeof(u64), k_storage, true, sums, error);
  if (ok) {
    MicromapBakeParams params;
    params.clusters = in.clusters;
    params.triangles = in.triangles;
    params.attributes = in.attributes;
    params.items = items.address;
    params.keys = sums.address;
    params.count = item_count;
    params.mode = 3u;
    const u32 groups = (item_count + k_micromap_bake_workgroup - 1) / k_micromap_bake_workgroup;
    const u32 groups_x = groups < k_micromap_bake_row ? groups : k_micromap_bake_row;
    const u32 groups_y = (groups + k_micromap_bake_row - 1) / k_micromap_bake_row;
    ok = submit_immediate(
        device,
        [&](CommandList cb) {
          cb.bind_pipeline(BindPoint::Compute, pipeline.pipeline);
          bindless.bind(cb, BindPoint::Compute);
          cb.push_constants(pipeline.layout, ShaderStage::Compute, 0, sizeof(params), &params);
          cb.dispatch(groups_x, groups_y, 1);
        },
        error);
    if (ok) {
      // Each item's two words as one: the first hash high, the second low.
      const auto* words = static_cast<const u32*>(sums.mapped);
      out.resize(item_count);
      for (u32 i = 0; i < item_count; ++i)
        out[i] = (u64{words[2 * i]} << 32) | u64{words[2 * i + 1]};
    }
  }
  destroy_buffer(device, items);
  destroy_buffer(device, sums);
  destroy_compute_pipeline(device, pipeline);
  return ok;
}

void destroy_opacity_micromaps(const Device& device, OpacityMicromapSet& set) noexcept {
  if (set.handle.valid()) {
    vkDestroyMicromapEXT(device.handles().device, vk::native(set.handle), nullptr);
  }
  destroy_buffer(device, set.storage);
  destroy_buffer(device, set.indices);
  destroy_buffer(device, set.cluster_first);
  destroy_buffer(device, set.tables);
  set = OpacityMicromapSet{};
}

namespace {

// **The build**, shared by the bake and `build_opacity_micromap`: one `VkMicromapEXT` over
// `per_level[l]` 4-state entries at each level, its states at `data_address` and its
// `VkMicromapTriangleEXT`s at `triangle_array` (both 256-aligned), into `out.storage` at offset 0.
// Blocking; the scratch is its own.
bool build_micromap(const Device& device, const u32* per_level, u64 data_address,
                    u64 triangle_array, OpacityMicromapSet& out, std::string* error) {
  Vector<VkMicromapUsageEXT> usage;
  for (u32 l = 0; l <= k_micromap_max_level; ++l) {
    if (per_level[l] == 0) continue;
    VkMicromapUsageEXT u{};
    u.count = per_level[l];
    u.subdivisionLevel = l;
    u.format = k_micromap_format_4state;
    usage.push_back(u);
  }
  VkMicromapBuildInfoEXT build{};
  build.sType = VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT;
  build.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT;
  build.flags = VK_BUILD_MICROMAP_PREFER_FAST_TRACE_BIT_EXT;
  build.mode = VK_BUILD_MICROMAP_MODE_BUILD_EXT;
  build.usageCountsCount = static_cast<u32>(usage.size());
  build.pUsageCounts = usage.data();
  VkMicromapBuildSizesInfoEXT sizes{};
  sizes.sType = VK_STRUCTURE_TYPE_MICROMAP_BUILD_SIZES_INFO_EXT;
  const VkDevice vk_device = device.handles().device;
  vkGetMicromapBuildSizesEXT(vk_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build,
                             &sizes);
  if (sizes.micromapSize == 0) {
    set_message(error, "build_micromap: the driver gave no size for the micromap");
    return false;
  }
  constexpr BufferUsage k_storage = BufferUsage::Storage | BufferUsage::ShaderDeviceAddress;
  const u32 scratch_alignment = 256;
  BufferResource scratch;
  if (!create_buffer(device, sizes.micromapSize,
                     BufferUsage::MicromapStorage | BufferUsage::ShaderDeviceAddress, false,
                     out.storage, error) ||
      !create_buffer(device, std::max<u64>(sizes.buildScratchSize, 4) + scratch_alignment,
                     k_storage, false, scratch, error)) {
    destroy_buffer(device, scratch);
    return false;
  }
  VkMicromapCreateInfoEXT create{};
  create.sType = VK_STRUCTURE_TYPE_MICROMAP_CREATE_INFO_EXT;
  create.buffer = vk::native(out.storage.buffer);
  create.offset = 0;
  create.size = sizes.micromapSize;
  create.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT;
  VkMicromapEXT micromap = VK_NULL_HANDLE;
  if (const VkResult r = vkCreateMicromapEXT(vk_device, &create, nullptr, &micromap);
      r != VK_SUCCESS) {
    destroy_buffer(device, scratch);
    set_message(error, "build_micromap: vkCreateMicromapEXT failed (" +
                           std::to_string(static_cast<i32>(r)) + ")");
    return false;
  }
  out.handle = vk::wrap(micromap);
  // The micromap lives at its storage's start: that is the address a cluster record names.
  out.address = out.storage.address;
  build.dstMicromap = micromap;
  build.data.deviceAddress = data_address;
  build.scratchData.deviceAddress = align_up(scratch.address, scratch_alignment);
  build.triangleArray.deviceAddress = triangle_array;
  build.triangleArrayStride = k_micromap_triangle_bytes;
  const bool built = submit_immediate(
      device,
      [&](CommandList cb) {
        vkCmdBuildMicromapsEXT(vk::native(cb), 1, &build);
        acceleration_build_barrier(cb, PipelineStage::AllCommands,
                                   MemoryAccess::MemoryRead | MemoryAccess::MemoryWrite);
      },
      error);
  destroy_buffer(device, scratch);
  return built;
}

}  // namespace

bool build_opacity_micromap(const Device& device, std::span<const u32> data,
                            std::span<const MicromapTriangle> triangles, OpacityMicromapSet& out,
                            std::string* error) {
  destroy_opacity_micromaps(device, out);
  if (!device.features().opacity_micromap) {
    set_message(error, "build_opacity_micromap: the device has no VK_EXT_opacity_micromap");
    return false;
  }
  if (triangles.empty()) {
    set_message(error, "build_opacity_micromap: no triangles");
    return false;
  }
  u32 per_level[k_micromap_max_level + 1] = {};
  for (const MicromapTriangle& t : triangles) {
    if (t.level > k_micromap_max_level || t.format != k_micromap_format_4state) {
      set_message(error, "build_opacity_micromap: a triangle names a level or format it cannot");
      return false;
    }
    ++per_level[t.level];
  }
  constexpr BufferUsage k_input = BufferUsage::Storage | BufferUsage::ShaderDeviceAddress |
                                  BufferUsage::MicromapBuildInput |
                                  BufferUsage::AccelerationBuildInput;
  const u64 data_bytes = std::max<u64>(u64{data.size()} * sizeof(u32), 4);
  const u64 triangle_bytes = u64{triangles.size()} * sizeof(MicromapTriangle);
  BufferResource input;
  if (!create_buffer(
          device, k_input_alignment * 2 + align_up(data_bytes, k_input_alignment) + triangle_bytes,
          k_input, true, input, error)) {
    return false;
  }
  const u64 data_address = align_up(input.address, k_input_alignment);
  const u64 triangle_array = data_address + align_up(data_bytes, k_input_alignment);
  auto* bytes = static_cast<u8*>(input.mapped);
  if (!data.empty()) {
    std::memcpy(bytes + (data_address - input.address), data.data(), data.size() * sizeof(u32));
  }
  std::memcpy(bytes + (triangle_array - input.address), triangles.data(), triangle_bytes);
  const bool built = build_micromap(device, per_level, data_address, triangle_array, out, error);
  destroy_buffer(device, input);
  if (!built) {
    destroy_opacity_micromaps(device, out);
    return false;
  }
  out.stats.storage_bytes = out.storage.size;
  return true;
}

bool bake_opacity_micromaps(const Device& device, ShaderLibrary& shaders,
                            const BindlessSet& bindless, const MicromapBakeInput& in,
                            OpacityMicromapSet& out, std::string* error) {
  return bake_opacity_micromaps(device, shaders, bindless, in, MicromapSink{}, out, error);
}

bool bake_opacity_micromaps(const Device& device, ShaderLibrary& shaders,
                            const BindlessSet& bindless, const MicromapBakeInput& in,
                            const MicromapSink& sink, OpacityMicromapSet& out, std::string* error) {
  destroy_opacity_micromaps(device, out);
  u32 limit_2 = 0;
  u32 limit_4 = 0;
  if (!opacity_micromap_limits(device, limit_2, limit_4)) {
    set_message(error, "bake_opacity_micromaps: the device has no VK_EXT_opacity_micromap");
    return false;
  }
  const u32 item_count = static_cast<u32>(in.items.size() / 2);
  if (item_count == 0 || in.triangle_counts.size() != item_count) return true;
  const i64 start = time::monotonic_ns();

  // Every masked triangle, as {item, triangle}, and each item's first triangle.
  Vector<u32> refs;
  Vector<u32> cluster_first;
  micromap_cluster_first(in.cluster_count, in.items, in.triangle_counts, cluster_first);
  u32 triangle_count = 0;
  for (u32 i = 0; i < item_count; ++i) {
    for (u32 t = 0; t < in.triangle_counts[i]; ++t) {
      refs.push_back(i);
      refs.push_back(t);
    }
    triangle_count += in.triangle_counts[i];
  }
  if (triangle_count == 0) return true;

  const gfx::Shader* shader = shaders.get("opacity_micromap_bake", error);
  if (shader == nullptr) return false;
  const DescriptorSetLayoutHandle set_layout = bindless.layout();
  const std::span<const DescriptorSetLayoutHandle> layouts(&set_layout, 1);
  ComputePipeline pipeline;
  if (!create_compute_pipeline(device, shader->module, "omm_bake_main", layouts,
                               sizeof(MicromapBakeParams), pipeline, error)) {
    return false;
  }
  constexpr BufferUsage k_storage = BufferUsage::Storage | BufferUsage::ShaderDeviceAddress;
  constexpr BufferUsage k_input =
      k_storage | BufferUsage::MicromapBuildInput | BufferUsage::AccelerationBuildInput;
  BufferResource items;
  BufferResource refs_buffer;
  BufferResource codes;
  BufferResource keys;
  BufferResource counters;
  BufferResource writers;
  BufferResource entries;
  BufferResource data;
  BufferResource scratch;
  auto cleanup = [&] {
    destroy_buffer(device, items);
    destroy_buffer(device, refs_buffer);
    destroy_buffer(device, codes);
    destroy_buffer(device, keys);
    destroy_buffer(device, counters);
    destroy_buffer(device, writers);
    destroy_buffer(device, entries);
    destroy_buffer(device, data);
    destroy_buffer(device, scratch);
    destroy_compute_pipeline(device, pipeline);
  };
  auto fail = [&] {
    cleanup();
    destroy_opacity_micromaps(device, out);
    return false;
  };
  constexpr u64 k_counter_bytes =
      u64{k_micromap_max_level + 1} * k_micromap_counter_columns * sizeof(u64);
  if (!upload_buffer(device, in.items.data(), u64{item_count} * 2 * sizeof(u32), k_storage, items,
                     error) ||
      !upload_buffer(device, refs.data(), u64{refs.size()} * sizeof(u32), k_storage, refs_buffer,
                     error) ||
      !create_buffer(device, u64{triangle_count} * sizeof(u32), k_storage, true, codes, error) ||
      !create_buffer(device, u64{triangle_count} * 2 * sizeof(u32), k_storage, true, keys, error) ||
      !create_buffer(device, k_counter_bytes, k_storage, true, counters, error)) {
    return fail();
  }
  std::memset(counters.mapped, 0, k_counter_bytes);
  refs = Vector<u32>{};

  MicromapBakeParams params;
  params.clusters = in.clusters;
  params.triangles = in.triangles;
  params.attributes = in.attributes;
  params.materials = in.materials;
  params.items = items.address;
  params.refs = refs_buffer.address;
  params.codes = codes.address;
  params.keys = keys.address;
  params.counters = counters.address;
  params.count = triangle_count;
  params.target_texels = in.target_texels > 0.0f ? in.target_texels : k_micromap_target_texels;
  auto dispatch = [&](const MicromapBakeParams& p) {
    const u32 groups = (p.count + k_micromap_bake_workgroup - 1) / k_micromap_bake_workgroup;
    const u32 groups_x = groups < k_micromap_bake_row ? groups : k_micromap_bake_row;
    const u32 groups_y = (groups + k_micromap_bake_row - 1) / k_micromap_bake_row;
    return submit_immediate(
        device,
        [&](CommandList cb) {
          cb.bind_pipeline(BindPoint::Compute, pipeline.pipeline);
          bindless.bind(cb, BindPoint::Compute);
          cb.push_constants(pipeline.layout, ShaderStage::Compute, 0, sizeof(p), &p);
          cb.dispatch(groups_x, groups_y, 1);
        },
        error);
  };

  // Classify at the cap, then lower it a level at a time while the budget is short: a coarser
  // level is never less conservative, only less decided.
  //
  // **Deduplication** (R120 stage 3): a triangle's states are a function of its material and its
  // UVs alone, and a forest's leaf cards repeat a few atlas regions, so the triangles with data are
  // sorted by (key, level) and every run of one key shares one entry, written once by its first
  // triangle. The key is a hash; the verify pass below compares the words, so a collision costs
  // an entry and never a wrong state.
  struct Keyed {
    u64 key;
    u32 level;
    u32 triangle;
  };
  u32 cap = std::min({in.max_level, limit_4, k_micromap_max_level, 15u});
  const u32 first_cap = cap;
  Vector<i32> index_host(triangle_count, 0);
  Vector<u8> wanted_host(triangle_count, u8{0});  // R208: a stored part keeps its histogram
  Vector<u32> entry_host;                         // {data offset, level | format << 16} per entry
  Vector<u32> writer_host;                        // {triangle, uses} per entry
  Vector<Keyed> keyed;
  u64 data_bytes = 0;
  MicromapStats stats;
  for (;;) {
    params.mode = 0u | (cap << 8);
    params.count = triangle_count;
    if (!dispatch(params)) return fail();
    const auto* code = static_cast<const u32*>(codes.mapped);
    const auto* key = static_cast<const u64*>(keys.mapped);
    stats = MicromapStats{};
    entry_host.clear();
    writer_host.clear();
    keyed.clear();
    data_bytes = 0;
    for (u32 t = 0; t < triangle_count; ++t) {
      const u32 level = code[t] & 0xfu;
      const u32 seen = (code[t] >> 4) & 0xfu;
      const u32 wanted = (code[t] >> 8) & 0xfu;
      const u32 kept = wanted <= k_micromap_max_level ? wanted : k_micromap_max_level;
      ++stats.wanted_per_level[kept];
      wanted_host[t] = static_cast<u8>(kept);
      if (seen == (1u << k_micromap_transparent)) {
        index_host[t] = k_micromap_fully_transparent;
        ++stats.special_transparent;
      } else if (seen == (1u << k_micromap_opaque)) {
        index_host[t] = k_micromap_fully_opaque;
        ++stats.special_opaque;
      } else if (seen == (1u << k_micromap_unknown_opaque)) {
        index_host[t] = k_micromap_fully_unknown_opaque;
        ++stats.special_unknown;
      } else if (seen == (1u << k_micromap_unknown_transparent)) {
        index_host[t] = k_micromap_fully_unknown_transparent;
        ++stats.special_unknown;
      } else {
        keyed.push_back(Keyed{key[t], level, t});
        ++stats.entries_per_level[level];
      }
    }
    std::sort(keyed.begin(), keyed.end(), [](const Keyed& a, const Keyed& b) {
      if (a.key != b.key) return a.key < b.key;
      if (a.level != b.level) return a.level < b.level;
      return a.triangle < b.triangle;
    });
    for (u32 k = 0; k < keyed.size();) {
      u32 end = k + 1;
      while (end < keyed.size() && keyed[end].key == keyed[k].key &&
             keyed[end].level == keyed[k].level)
        ++end;
      const i32 entry = static_cast<i32>(entry_host.size() / 2);
      for (u32 j = k; j < end; ++j)
        index_host[keyed[j].triangle] = entry;
      entry_host.push_back(static_cast<u32>(data_bytes));
      entry_host.push_back(keyed[k].level | (k_micromap_format_4state << 16));
      writer_host.push_back(keyed[k].triangle);
      writer_host.push_back(static_cast<u32>(end - k));
      data_bytes += micromap_entry_bytes(keyed[k].level);
      ++stats.unique_per_level[keyed[k].level];
      k = end;
    }
    const u64 total = data_bytes + u64{triangle_count} * sizeof(i32) +
                      u64{entry_host.size() / 2} * k_micromap_triangle_bytes;
    if (in.budget_bytes == 0 || total <= in.budget_bytes || cap == 0) break;
    --cap;
  }
  keyed = Vector<Keyed>{};
  stats.triangles = triangle_count;
  stats.level_cap = cap;
  stats.levels_dropped = first_cap - cap;
  stats.index_bytes = u64{triangle_count} * sizeof(i32);
  if (stats.levels_dropped != 0) {
    ENGINE_LOG_WARN(log_micromap, "opacity micromap budget lowered the level cap",
                    log::field("from", first_cap), log::field("to", cap),
                    log::field("budget_bytes", in.budget_bytes));
  }

  // The verify pass: every triangle that shares an entry must be its writer's words; one that is
  // not (a key collision) gets an entry of its own.
  if (!entry_host.empty()) {
    if (!upload_buffer(device, index_host.data(), u64{triangle_count} * sizeof(i32), k_storage,
                       out.indices, error) ||
        !upload_buffer(device, writer_host.data(), u64{writer_host.size()} * sizeof(u32), k_storage,
                       writers, error)) {
      return fail();
    }
    params.mode = 2u | (cap << 8);
    params.count = triangle_count;
    params.indices = out.indices.address;
    params.writers = writers.address;
    if (!dispatch(params)) return fail();
    const auto* code = static_cast<const u32*>(codes.mapped);
    for (u32 t = 0; t < triangle_count; ++t) {
      if ((code[t] & 0x80000000u) == 0) continue;
      const u32 shared = static_cast<u32>(index_host[t]);
      const u32 level = entry_host[2 * shared + 1] & 0xffffu;
      --writer_host[2 * shared + 1];
      index_host[t] = static_cast<i32>(entry_host.size() / 2);
      entry_host.push_back(static_cast<u32>(data_bytes));
      entry_host.push_back(level | (k_micromap_format_4state << 16));
      writer_host.push_back(t);
      writer_host.push_back(1u);
      data_bytes += micromap_entry_bytes(level);
      ++stats.unique_per_level[level];
      ++stats.dedup_mismatches;
    }
    if (stats.dedup_mismatches != 0) {
      destroy_buffer(device, out.indices);
      destroy_buffer(device, writers);
    }
  }
  stats.data_bytes = data_bytes;
  for (u32 l = 0; l <= k_micromap_max_level; ++l)
    stats.unique_entries += stats.unique_per_level[l];

  // The tables the records read, and the per-triangle indices (special or entry).
  out.cluster_first_host = std::move(cluster_first);
  if ((out.indices.size == 0 &&
       !upload_buffer(device, index_host.data(), u64{triangle_count} * sizeof(i32), k_storage,
                      out.indices, error)) ||
      !upload_buffer(device, out.cluster_first_host.data(),
                     u64{std::max<u32>(in.cluster_count, 1u)} * sizeof(u32), k_storage,
                     out.cluster_first, error)) {
    return fail();
  }
  const u32 entry_count = static_cast<u32>(entry_host.size() / 2);
  if (entry_count == 0 && !in.build) {
    out.stats = stats;
    out.stats.bake_ms = static_cast<f64>(time::monotonic_ns() - start) / 1e6;
    if (sink.take != nullptr) {
      MicromapSections sections;
      sections.cluster_first = out.cluster_first_host;
      sections.indices = std::span<const i32>(index_host.data(), index_host.size());
      sections.stats = &out.stats;
      sections.wanted = std::span<const u8>(wanted_host.data(), wanted_host.size());
      sink.take(sink.context, sections);
    }
    cleanup();
    destroy_opacity_micromaps(device, out);
    return true;
  }
  if (entry_count == 0) {
    // Every triangle is a special index: a micromap with no triangle is not a thing to build, and
    // the records name none (`array` 0), so the ray loops decide every candidate as before.
    out.stats = stats;
    MicromapTables tables;
    tables.array = 0;
    tables.indices = out.indices.address;
    tables.cluster_first = out.cluster_first.address;
    if (!upload_buffer(device, &tables, sizeof(tables), k_storage, out.tables, error)) {
      return fail();
    }
    cleanup();
    out.stats.bake_ms = static_cast<f64>(time::monotonic_ns() - start) / 1e6;
    if (sink.take != nullptr) {
      MicromapSections sections;
      sections.cluster_first = out.cluster_first_host;
      sections.indices = std::span<const i32>(index_host.data(), index_host.size());
      sections.stats = &out.stats;
      sections.wanted = std::span<const u8>(wanted_host.data(), wanted_host.size());
      sink.take(sink.context, sections);
    }
    return true;
  }

  // The data pass, one thread an entry, into a 256-aligned input buffer.
  if ((writers.size == 0 &&
       !upload_buffer(device, writer_host.data(), u64{writer_host.size()} * sizeof(u32), k_storage,
                      writers, error)) ||
      !upload_buffer(device, entry_host.data(), u64{entry_host.size()} * sizeof(u32), k_input,
                     entries, error) ||
      // Host-visible only when a sink will read the states back (R207): the data pass then writes
      // them where the host can copy them out, and the build reads them from there.
      !create_buffer(device, align_up(std::max<u64>(data_bytes, 4), 4) + k_input_alignment, k_input,
                     sink.take != nullptr, data, error)) {
    return fail();
  }
  writer_host = Vector<u32>{};
  const u64 data_address = align_up(data.address, k_input_alignment);
  const u64 entries_address = entries.address;  // re-uploaded below if it is not aligned
  BufferResource entries_aligned;
  u64 triangle_array = entries_address;
  if (entries_address % k_input_alignment != 0) {
    if (!create_buffer(device, u64{entry_host.size()} * sizeof(u32) + k_input_alignment, k_input,
                       true, entries_aligned, error)) {
      return fail();
    }
    triangle_array = align_up(entries_aligned.address, k_input_alignment);
    std::memcpy(
        static_cast<u8*>(entries_aligned.mapped) + (triangle_array - entries_aligned.address),
        entry_host.data(), u64{entry_host.size()} * sizeof(u32));
  }
  params.mode = 1u | (cap << 8);
  params.count = entry_count;
  params.indices = out.indices.address;
  params.writers = writers.address;
  params.entries = triangle_array;
  params.data = data_address;
  if (!dispatch(params)) {
    destroy_buffer(device, entries_aligned);
    return fail();
  }
  const auto* counted = static_cast<const u64*>(counters.mapped);
  for (u32 l = 0; l <= k_micromap_max_level; ++l) {
    const u64* row = counted + u64{l} * k_micromap_counter_columns;
    stats.micro_transparent += row[0];
    stats.micro_opaque += row[1];
    stats.micro_unknown += row[2];
    stats.micro_unknown_filter += row[3];
    stats.micro_per_level[l] = row[0] + row[1] + row[2];
    stats.unknown_per_level[l] = row[2];
  }
  // The sections a sink needs, as a stored bake holds them, before the data buffer goes with
  // `cleanup`.
  auto hand_over = [&] {
    if (sink.take == nullptr) return;
    MicromapSections sections;
    sections.cluster_first = out.cluster_first_host;
    sections.indices = std::span<const i32>(index_host.data(), index_host.size());
    sections.triangles = std::span<const MicromapTriangle>(
        reinterpret_cast<const MicromapTriangle*>(entry_host.data()), entry_count);
    sections.data =
        std::span<const u32>(reinterpret_cast<const u32*>(static_cast<const u8*>(data.mapped) +
                                                          (data_address - data.address)),
                             static_cast<usize>(data_bytes / sizeof(u32)));
    sections.stats = &out.stats;
    sections.wanted = std::span<const u8>(wanted_host.data(), wanted_host.size());
    sink.take(sink.context, sections);
  };
  if (!in.build) {
    // R208: the sections alone; the caller builds one micromap from them and the stored parts.
    destroy_buffer(device, entries_aligned);
    stats.bake_ms = static_cast<f64>(time::monotonic_ns() - start) / 1e6;
    out.stats = stats;
    hand_over();
    cleanup();
    destroy_opacity_micromaps(device, out);
    return true;
  }

  // The build: one micromap, its usage counts per level (the stored entries, not the triangles).
  const bool built =
      build_micromap(device, stats.unique_per_level, data_address, triangle_array, out, error);
  destroy_buffer(device, entries_aligned);
  if (!built) return fail();

  MicromapTables tables;
  tables.array = out.address;
  tables.indices = out.indices.address;
  tables.cluster_first = out.cluster_first.address;
  if (!upload_buffer(device, &tables, sizeof(tables), k_storage, out.tables, error)) return fail();
  stats.storage_bytes = out.storage.size;
  stats.bake_ms = static_cast<f64>(time::monotonic_ns() - start) / 1e6;
  out.stats = stats;
  hand_over();
  cleanup();
  return true;
}

void micromap_cluster_first(u32 cluster_count, std::span<const u32> items,
                            std::span<const u32> triangle_counts, Vector<u32>& out) {
  out.assign(cluster_count, k_micromap_none);
  const usize item_count = std::min(items.size() / 2, triangle_counts.size());
  u32 first = 0;
  for (usize i = 0; i < item_count; ++i) {
    const u32 cluster = items[2 * i];
    if (cluster < cluster_count) out[cluster] = first;
    first += triangle_counts[i];
  }
}

bool restore_opacity_micromaps(const Device& device, const MicromapRestore& in,
                               OpacityMicromapSet& out, std::string* error) {
  destroy_opacity_micromaps(device, out);
  if (!device.features().opacity_micromap) {
    set_message(error, "restore_opacity_micromaps: the device has no VK_EXT_opacity_micromap");
    return false;
  }
  if (in.fill == nullptr || in.triangle_count == 0 || in.data_bytes % sizeof(u32) != 0) {
    set_message(error, "restore_opacity_micromaps: nothing to restore");
    return false;
  }
  constexpr BufferUsage k_storage = BufferUsage::Storage | BufferUsage::ShaderDeviceAddress;
  auto fail = [&](const char* why) {
    if (why != nullptr) set_message(error, std::string("restore_opacity_micromaps: ") + why);
    destroy_opacity_micromaps(device, out);
    return false;
  };
  // The per-cluster table: kept on the host too, for the records a CPU writes.
  out.cluster_first_host.resize(std::max<u32>(in.cluster_count, 1u), k_micromap_none);
  if (in.cluster_count != 0 &&
      !in.fill(in.context, MicromapSection::cluster_first, out.cluster_first_host.data(),
               u64{in.cluster_count} * sizeof(u32))) {
    return fail("the per-cluster table did not read");
  }
  // clas_records.slang reads `indices[first + t]` for every cluster unchecked (R207-M2).
  for (const u32 first : out.cluster_first_host)
    if (first != k_micromap_none && first >= in.triangle_count)
      return fail("a cluster's first index is past the indices");
  if (!upload_buffer(device, out.cluster_first_host.data(),
                     u64{out.cluster_first_host.size()} * sizeof(u32), k_storage, out.cluster_first,
                     error)) {
    return fail(nullptr);
  }
  // The indices, read straight into the staging the copy reads from: one host copy, not two.
  {
    const u64 bytes = u64{in.triangle_count} * sizeof(i32);
    BufferResource staging;
    if (!create_buffer(device, bytes, BufferUsage::TransferSrc, true, staging, error)) {
      return fail(nullptr);
    }
    bool ok = in.fill(in.context, MicromapSection::indices, staging.mapped, bytes);
    ok = ok && create_buffer(device, bytes, k_storage | BufferUsage::TransferDst, false,
                             out.indices, error);
    ok = ok &&
         submit_immediate(
             device,
             [&](CommandList commands) {
               commands.copy_buffer(staging.buffer, out.indices.buffer, BufferCopy{0, 0, bytes});
             },
             error);
    destroy_buffer(device, staging);
    if (!ok)
      return fail(error != nullptr && !error->empty() ? nullptr : "the indices did not read");
  }
  MicromapTables tables;
  tables.indices = out.indices.address;
  tables.cluster_first = out.cluster_first.address;
  if (in.entry_count != 0) {
    // The states and the triangle records into the build's own input, as the bake's build reads
    // them, then the build.
    constexpr BufferUsage k_input = BufferUsage::Storage | BufferUsage::ShaderDeviceAddress |
                                    BufferUsage::MicromapBuildInput |
                                    BufferUsage::AccelerationBuildInput;
    const u64 data_bytes = std::max<u64>(in.data_bytes, 4);
    const u64 triangle_bytes = u64{in.entry_count} * sizeof(MicromapTriangle);
    BufferResource input;
    if (!create_buffer(
            device,
            k_input_alignment * 2 + align_up(data_bytes, k_input_alignment) + triangle_bytes,
            k_input, true, input, error)) {
      return fail(nullptr);
    }
    const u64 data_address = align_up(input.address, k_input_alignment);
    const u64 triangle_array = data_address + align_up(data_bytes, k_input_alignment);
    auto* bytes = static_cast<u8*>(input.mapped);
    MicromapTriangle* records =
        reinterpret_cast<MicromapTriangle*>(bytes + (triangle_array - input.address));
    bool ok =
        in.fill(in.context, MicromapSection::triangles, records, triangle_bytes) &&
        (in.data_bytes == 0 || in.fill(in.context, MicromapSection::data,
                                       bytes + (data_address - input.address), in.data_bytes));
    // The usage counts per level are the stored entries', which the records say again: a record
    // past the format's levels or past the states is refused here, before the driver reads it.
    u32 per_level[k_micromap_max_level + 1] = {};
    for (u32 e = 0; ok && e < in.entry_count; ++e) {
      const MicromapTriangle& t = records[e];
      if (t.level > k_micromap_max_level || t.format != k_micromap_format_4state ||
          u64{t.data_offset} + micromap_entry_bytes(t.level) > in.data_bytes) {
        ok = false;
        break;
      }
      ++per_level[t.level];
    }
    for (u32 l = 0; ok && l <= k_micromap_max_level; ++l)
      ok = per_level[l] == in.stats.unique_per_level[l];
    if (!ok) {
      destroy_buffer(device, input);
      return fail("the stored triangle records did not read, or disagree with its counts");
    }
    const bool built = build_micromap(device, per_level, data_address, triangle_array, out, error);
    destroy_buffer(device, input);
    if (!built) return fail(nullptr);
    tables.array = out.address;
  }
  if (!upload_buffer(device, &tables, sizeof(tables), k_storage, out.tables, error)) {
    return fail(nullptr);
  }
  out.stats = in.stats;
  out.stats.storage_bytes = out.storage.size;
  return true;
}

}  // namespace engine::gfx
