#include "pipeline_recorder.h"

#include <core/base/assert.h>
#include <core/hash/hash.h>
#include <core/log/log.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/bindless.h>

#include <algorithm>

namespace engine::gfx {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_bindless, "gfx.bindless");

void set_error(std::string* error, const char* what, VkResult result) {
  if (error == nullptr) return;
  error->assign(what);
  error->append(": ");
  error->append(result_name(result));
}

// All that tells one table's layouts from another's, for its pipelines' keys (T417): the bindings,
// their types, stages and flags are `create`'s own, the same every time. **A field of the layouts
// that comes to vary joins it here.**
u64 layout_hash(const BindlessConfig& granted) noexcept {
  u64 hash = hash_combine(k_hash_seed, granted.sampled_images);
  hash = hash_combine(hash, granted.storage_images);
  hash = hash_combine(hash, granted.samplers);
  hash = hash_combine(hash, granted.acceleration_structures);
  return hash_combine(hash, granted.push_constant_bytes);
}

}  // namespace

BindlessSet::~BindlessSet() { destroy(); }

bool BindlessSet::create(const Device& device, const BindlessConfig& config, std::string* error) {
  ENGINE_VERIFY(device_ == nullptr, "BindlessSet::create: already created");
  const Handles& h = device.handles();

  // Clamp to the device's update-after-bind limits. The clamping rule lives in
  // `gfx::clamp_bindless` (domain/gfx/requirements.h) rather than here, because `gpu.adapters`
  // has to report the clamped sizes for a machine no one has run on — and a second copy of the
  // rule in the report would be a rule that can disagree with the set that is actually created.
  // It reads `device.caps()`, so `DeviceOptions::overrides` reaches the clamping too: that is
  // how a device with 1,048,576 update-after-bind slots tests what a Surface Pro gets.
  BindlessCapacity wanted;
  wanted.sampled_images = config.sampled_images;
  wanted.storage_images = config.storage_images;
  wanted.samplers = config.samplers;
  wanted.acceleration_structures =
      device.features().acceleration_structure ? config.acceleration_structures : 0u;
  wanted.push_constant_bytes = config.push_constant_bytes;
  const BindlessCapacity granted = clamp_bindless(device.caps(), wanted, nullptr);
  capacity_ = config;
  capacity_.sampled_images = granted.sampled_images;
  capacity_.storage_images = granted.storage_images;
  capacity_.samplers = granted.samplers;
  capacity_.acceleration_structures = granted.acceleration_structures;
  capacity_.push_constant_bytes = granted.push_constant_bytes;
  const u32 binding_count = capacity_.acceleration_structures > 0 ? 4u : 3u;
  if (capacity_.sampled_images == 0 || capacity_.storage_images == 0 || capacity_.samplers == 0) {
    if (error != nullptr) *error = "device reports no update-after-bind descriptor capacity";
    return false;
  }

  const VkDescriptorBindingFlags flags =
      VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
  const VkDescriptorBindingFlags binding_flags[4] = {flags, flags, flags, flags};
  VkDescriptorSetLayoutBinding bindings[4]{};
  bindings[0].binding = k_binding_sampled_images;
  bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  bindings[0].descriptorCount = capacity_.sampled_images;
  bindings[0].stageFlags = VK_SHADER_STAGE_ALL;
  bindings[1].binding = k_binding_storage_images;
  bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  bindings[1].descriptorCount = capacity_.storage_images;
  bindings[1].stageFlags = VK_SHADER_STAGE_ALL;
  bindings[2].binding = k_binding_samplers;
  bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
  bindings[2].descriptorCount = capacity_.samplers;
  bindings[2].stageFlags = VK_SHADER_STAGE_ALL;
  bindings[3].binding = k_binding_acceleration_structures;
  bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
  bindings[3].descriptorCount = capacity_.acceleration_structures;
  bindings[3].stageFlags = VK_SHADER_STAGE_ALL;

  VkDescriptorSetLayoutBindingFlagsCreateInfo flags_info{};
  flags_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
  flags_info.bindingCount = binding_count;
  flags_info.pBindingFlags = binding_flags;
  VkDescriptorSetLayoutCreateInfo layout_info{};
  layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  layout_info.pNext = &flags_info;
  layout_info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
  layout_info.bindingCount = binding_count;
  layout_info.pBindings = bindings;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  if (const VkResult r = vkCreateDescriptorSetLayout(h.device, &layout_info, nullptr, &set_layout);
      r != VK_SUCCESS) {
    set_error(error, "vkCreateDescriptorSetLayout(bindless)", r);
    return false;
  }
  layout_ = vk::wrap(set_layout);
  device_ = &device;

  const VkDescriptorPoolSize sizes[4] = {
      {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, capacity_.sampled_images},
      {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, capacity_.storage_images},
      {VK_DESCRIPTOR_TYPE_SAMPLER, capacity_.samplers},
      {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, capacity_.acceleration_structures},
  };
  VkDescriptorPoolCreateInfo pool_info{};
  pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
  pool_info.maxSets = 1;
  pool_info.poolSizeCount = binding_count;
  pool_info.pPoolSizes = sizes;
  VkDescriptorPool pool = VK_NULL_HANDLE;
  if (const VkResult r = vkCreateDescriptorPool(h.device, &pool_info, nullptr, &pool);
      r != VK_SUCCESS) {
    set_error(error, "vkCreateDescriptorPool(bindless)", r);
    destroy();
    return false;
  }
  pool_ = vk::wrap(pool);
  VkDescriptorSetAllocateInfo set_info{};
  set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  set_info.descriptorPool = pool;
  set_info.descriptorSetCount = 1;
  set_info.pSetLayouts = &set_layout;
  VkDescriptorSet set = VK_NULL_HANDLE;
  if (const VkResult r = vkAllocateDescriptorSets(h.device, &set_info, &set); r != VK_SUCCESS) {
    set_error(error, "vkAllocateDescriptorSets(bindless)", r);
    destroy();
    return false;
  }
  set_ = vk::wrap(set);

  VkPushConstantRange range{};
  range.stageFlags = VK_SHADER_STAGE_ALL;
  range.offset = 0;
  range.size = capacity_.push_constant_bytes;
  VkPipelineLayoutCreateInfo pipeline_layout_info{};
  pipeline_layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  pipeline_layout_info.setLayoutCount = 1;
  pipeline_layout_info.pSetLayouts = &set_layout;
  pipeline_layout_info.pushConstantRangeCount = capacity_.push_constant_bytes > 0 ? 1 : 0;
  pipeline_layout_info.pPushConstantRanges = &range;
  VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
  if (const VkResult r =
          vkCreatePipelineLayout(h.device, &pipeline_layout_info, nullptr, &pipeline_layout);
      r != VK_SUCCESS) {
    set_error(error, "vkCreatePipelineLayout(bindless)", r);
    destroy();
    return false;
  }
  pipeline_layout_ = vk::wrap(pipeline_layout);
  if (h.pipelines != nullptr) {
    detail::register_layout(*h.pipelines,
                            {layout_.bits(), pipeline_layout_.bits(), layout_hash(capacity_)});
  }

  pools_[0].capacity = capacity_.sampled_images;
  pools_[1].capacity = capacity_.storage_images;
  pools_[2].capacity = capacity_.samplers;
  pools_[3].capacity = capacity_.acceleration_structures;
  ENGINE_LOG_DEBUG(log_bindless, "bindless set created",
                   log::field("sampled_images", capacity_.sampled_images),
                   log::field("storage_images", capacity_.storage_images),
                   log::field("samplers", capacity_.samplers),
                   log::field("acceleration_structures", capacity_.acceleration_structures),
                   log::field("push_constant_bytes", capacity_.push_constant_bytes));
  return true;
}

void BindlessSet::destroy() noexcept {
  if (device_ == nullptr) return;
  const Handles& h = device_->handles();
  if (h.pipelines != nullptr) detail::forget_layout(*h.pipelines, layout_);
  if (pipeline_layout_) vkDestroyPipelineLayout(h.device, vk::native(pipeline_layout_), nullptr);
  if (pool_) vkDestroyDescriptorPool(h.device, vk::native(pool_), nullptr);  // frees the set
  if (layout_) vkDestroyDescriptorSetLayout(h.device, vk::native(layout_), nullptr);
  pipeline_layout_ = {};
  pool_ = {};
  set_ = {};
  layout_ = {};
  for (Pool& p : pools_)
    p = Pool{};
  for (u32& l : live_)
    l = 0;
  pending_.clear();
  device_ = nullptr;
}

u32 BindlessSet::allocate(u32 binding) {
  Pool& pool = pools_[binding];
  u32 slot;
  if (!pool.free.empty()) {
    slot = pool.free.back();
    pool.free.pop_back();
  } else if (pool.next < pool.capacity) {
    slot = pool.next++;
  } else {
    ENGINE_LOG_ERROR(log_bindless, "bindless array full", log::field("binding", binding),
                     log::field("capacity", pool.capacity));
    return k_invalid_slot;
  }
  ++live_[binding];
  return slot;
}

void BindlessSet::write_image(u32 binding, u32 slot, ImageViewHandle view, ImageLayout layout,
                              DescriptorType type) {
  VkDescriptorImageInfo info{};
  info.imageView = vk::native(view);
  info.imageLayout = vk::native(layout);
  VkWriteDescriptorSet write{};
  write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
  write.dstSet = vk::native(set_);
  write.dstBinding = binding;
  write.dstArrayElement = slot;
  write.descriptorCount = 1;
  write.descriptorType = vk::native(type);
  write.pImageInfo = &info;
  vkUpdateDescriptorSets(device_->handles().device, 1, &write, 0, nullptr);
}

u32 BindlessSet::add_sampled_image(ImageViewHandle view, ImageLayout layout) {
  ENGINE_VERIFY(device_ != nullptr, "BindlessSet: not created");
  const u32 slot = allocate(k_binding_sampled_images);
  if (slot != k_invalid_slot)
    write_image(k_binding_sampled_images, slot, view, layout, DescriptorType::SampledImage);
  return slot;
}

u32 BindlessSet::add_storage_image(ImageViewHandle view) {
  ENGINE_VERIFY(device_ != nullptr, "BindlessSet: not created");
  const u32 slot = allocate(k_binding_storage_images);
  if (slot != k_invalid_slot) {
    write_image(k_binding_storage_images, slot, view, ImageLayout::General,
                DescriptorType::StorageImage);
  }
  return slot;
}

u32 BindlessSet::add_sampler(SamplerHandle sampler) {
  ENGINE_VERIFY(device_ != nullptr, "BindlessSet: not created");
  const u32 slot = allocate(k_binding_samplers);
  if (slot == k_invalid_slot) return slot;
  VkDescriptorImageInfo info{};
  info.sampler = vk::native(sampler);
  VkWriteDescriptorSet write{};
  write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
  write.dstSet = vk::native(set_);
  write.dstBinding = k_binding_samplers;
  write.dstArrayElement = slot;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
  write.pImageInfo = &info;
  vkUpdateDescriptorSets(device_->handles().device, 1, &write, 0, nullptr);
  return slot;
}

u32 BindlessSet::add_acceleration_structure(AccelerationStructureHandle structure) {
  ENGINE_VERIFY(device_ != nullptr, "BindlessSet: not created");
  if (!has_acceleration_structures()) return k_invalid_slot;
  const u32 slot = allocate(k_binding_acceleration_structures);
  if (slot == k_invalid_slot) return slot;
  const VkAccelerationStructureKHR native_structure = vk::native(structure);
  VkWriteDescriptorSetAccelerationStructureKHR structures{};
  structures.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
  structures.accelerationStructureCount = 1;
  structures.pAccelerationStructures = &native_structure;
  VkWriteDescriptorSet write{};
  write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
  write.pNext = &structures;
  write.dstSet = vk::native(set_);
  write.dstBinding = k_binding_acceleration_structures;
  write.dstArrayElement = slot;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
  vkUpdateDescriptorSets(device_->handles().device, 1, &write, 0, nullptr);
  return slot;
}

void BindlessSet::update_sampled_image(u32 slot, ImageViewHandle view, ImageLayout layout) {
  ENGINE_VERIFY(slot < pools_[k_binding_sampled_images].next,
                "BindlessSet: slot was never allocated");
  write_image(k_binding_sampled_images, slot, view, layout, DescriptorType::SampledImage);
}

void BindlessSet::update_storage_image(u32 slot, ImageViewHandle view) {
  ENGINE_VERIFY(slot < pools_[k_binding_storage_images].next,
                "BindlessSet: slot was never allocated");
  write_image(k_binding_storage_images, slot, view, ImageLayout::General,
              DescriptorType::StorageImage);
}

void BindlessSet::release_sampled_image(u32 slot, u64 safe_after_value) {
  if (slot == k_invalid_slot) return;
  pending_.push_back(Pending{k_binding_sampled_images, slot, safe_after_value});
}
void BindlessSet::release_storage_image(u32 slot, u64 safe_after_value) {
  if (slot == k_invalid_slot) return;
  pending_.push_back(Pending{k_binding_storage_images, slot, safe_after_value});
}
void BindlessSet::release_sampler(u32 slot, u64 safe_after_value) {
  if (slot == k_invalid_slot) return;
  pending_.push_back(Pending{k_binding_samplers, slot, safe_after_value});
}

void BindlessSet::release_acceleration_structure(u32 slot, u64 safe_after_value) {
  ENGINE_VERIFY(slot < pools_[k_binding_acceleration_structures].next,
                "BindlessSet: slot was never allocated");
  pending_.push_back(Pending{k_binding_acceleration_structures, slot, safe_after_value});
}

void BindlessSet::recycle(u64 completed_value) {
  for (u32 i = 0; i < pending_.size();) {
    const Pending& p = pending_[i];
    if (p.safe_after_value <= completed_value) {
      pools_[p.binding].free.push_back(p.slot);
      ENGINE_ASSERT(live_[p.binding] > 0, "BindlessSet: live count underflow");
      --live_[p.binding];
      pending_.erase_unordered_at(i);
    } else {
      ++i;
    }
  }
}

void BindlessSet::bind(CommandList commands, BindPoint bind_point) const noexcept {
  const VkDescriptorSet set = vk::native(set_);
  vkCmdBindDescriptorSets(vk::native(commands), vk::native(bind_point),
                          vk::native(pipeline_layout_), 0, 1, &set, 0, nullptr);
}

// ---- views and samplers ----------------------------------------------------------------------

namespace {
thread_local u64 t_views_created = 0;
thread_local u64 t_views_destroyed = 0;
}  // namespace

u64 image_views_created_on_thread() noexcept { return t_views_created; }
u64 image_views_destroyed_on_thread() noexcept { return t_views_destroyed; }

bool create_image_view(const Device& device, const ImageResource& image, ImageViewHandle& out,
                       std::string* error) {
  // A depth format's view names the depth aspect: a shadow map is sampled through one, and the
  // render graph's depth attachments (the direct path's, the shadow atlas) are viewed through this
  // function too. Vulkan requires the view's aspect to be one the format has, so a colour aspect
  // on a depth image was invalid usage however quietly it drew.
  VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
  switch (vk::native(image.format)) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D16_UNORM_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT: aspect = VK_IMAGE_ASPECT_DEPTH_BIT; break;
    default: break;
  }
  VkImageViewCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  info.image = vk::native(image.image);
  info.viewType = VK_IMAGE_VIEW_TYPE_2D;
  info.format = vk::native(image.format);
  info.subresourceRange = {aspect, 0, image.levels == 0 ? 1u : image.levels, 0, 1};
  VkImageView view = VK_NULL_HANDLE;
  const VkResult r = vkCreateImageView(device.handles().device, &info, nullptr, &view);
  if (r != VK_SUCCESS) {
    set_error(error, "vkCreateImageView", r);
    out = {};
    return false;
  }
  out = vk::wrap(view);
  ++t_views_created;
  return true;
}

void destroy_image_view(const Device& device, ImageViewHandle view) noexcept {
  if (!view) return;
  vkDestroyImageView(device.handles().device, vk::native(view), nullptr);
  ++t_views_destroyed;
}

bool create_sampler(const Device& device, Filter filter, SamplerHandle& out, std::string* error) {
  VkSamplerCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  info.magFilter = vk::native(filter);
  info.minFilter = vk::native(filter);
  info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.maxLod = 0.0f;
  VkSampler sampler = VK_NULL_HANDLE;
  const VkResult r = vkCreateSampler(device.handles().device, &info, nullptr, &sampler);
  if (r != VK_SUCCESS) {
    set_error(error, "vkCreateSampler", r);
    out = {};
    return false;
  }
  out = vk::wrap(sampler);
  return true;
}

bool create_mip_sampler(const Device& device, f32 max_anisotropy, SamplerHandle& out,
                        std::string* error) {
  VkSamplerCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  info.magFilter = VK_FILTER_LINEAR;
  info.minFilter = VK_FILTER_LINEAR;
  info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
  // Clamped like `create_sampler`, so a built texture and its decoded fallback read the same
  // texels at the edges and the two pictures differ only by what compression and mips do.
  info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.minLod = 0.0f;
  info.maxLod = VK_LOD_CLAMP_NONE;
  const bool anisotropic = device.features().sampler_anisotropy && max_anisotropy > 1.0f;
  info.anisotropyEnable = anisotropic ? VK_TRUE : VK_FALSE;
  // Every device with the feature supports at least 16 (the Vulkan minimum for
  // maxSamplerAnisotropy when samplerAnisotropy is true), so 16 needs no limit query.
  info.maxAnisotropy = anisotropic ? (max_anisotropy > 16.0f ? 16.0f : max_anisotropy) : 1.0f;
  VkSampler sampler = VK_NULL_HANDLE;
  const VkResult r = vkCreateSampler(device.handles().device, &info, nullptr, &sampler);
  if (r != VK_SUCCESS) {
    set_error(error, "vkCreateSampler", r);
    out = {};
    return false;
  }
  out = vk::wrap(sampler);
  return true;
}

bool create_sampler(const Device& device, const SamplerDesc& desc, SamplerHandle& out,
                    std::string* error) {
  VkSamplerCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  info.magFilter = vk::native(desc.mag);
  info.minFilter = vk::native(desc.min);
  info.mipmapMode = desc.mipmapped ? vk::native(desc.mip) : VK_SAMPLER_MIPMAP_MODE_NEAREST;
  info.addressModeU = vk::native(desc.address_u);
  info.addressModeV = vk::native(desc.address_v);
  info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.minLod = 0.0f;
  info.maxLod = desc.mipmapped ? VK_LOD_CLAMP_NONE : 0.0f;
  const bool anisotropic = desc.mipmapped && desc.min == Filter::Linear &&
                           device.features().sampler_anisotropy && desc.max_anisotropy > 1.0f;
  info.anisotropyEnable = anisotropic ? VK_TRUE : VK_FALSE;
  info.maxAnisotropy =
      anisotropic ? (desc.max_anisotropy > 16.0f ? 16.0f : desc.max_anisotropy) : 1.0f;
  VkSampler sampler = VK_NULL_HANDLE;
  const VkResult r = vkCreateSampler(device.handles().device, &info, nullptr, &sampler);
  if (r != VK_SUCCESS) {
    set_error(error, "vkCreateSampler", r);
    out = {};
    return false;
  }
  out = vk::wrap(sampler);
  return true;
}

void destroy_sampler(const Device& device, SamplerHandle sampler) noexcept {
  if (sampler) vkDestroySampler(device.handles().device, vk::native(sampler), nullptr);
}

}  // namespace engine::gfx
