#include <accumulation_need.h>
#include <accumulation_pass.h>
#include <cstring>
#include <motion_pass.h>
#include <noted_buffer.h>
#include <renderer_log.h>
#include <shaders/accumulate.spv.h>
#include <utility>

namespace engine::renderer {

namespace {

constexpr u32 k_workgroup = 8;  // accumulate.slang's
constexpr u32 k_census_buckets = k_accumulate_census_buckets;
constexpr u32 k_census_words = k_accumulate_census_words;

// accumulate.slang's `AccumulatePush`: the view's block and the dispatch's first row of pixels.
struct Push {
  u64 params = 0;
  u32 first_row = 0;
  u32 pad = 0;
};
static_assert(sizeof(Push) == 16, "accumulate.slang's AccumulatePush");

}  // namespace

void AccumulationPass::embed(gfx::ShaderLibrary& shaders) {
  shaders.add_embedded("accumulate", shaders::k_accumulate_spirv, shaders::k_accumulate_spirv_size);
}

bool AccumulationPass::make_pipeline(const gfx::Device& device, const GpuScene& scene,
                                     const gfx::Shader& shader, gfx::ComputePipeline& out,
                                     std::string* error) {
  const gfx::DescriptorSetLayoutHandle set_layout = scene.bindless().layout();
  const std::span<const gfx::DescriptorSetLayoutHandle> sets(&set_layout, 1);
  return gfx::create_compute_pipeline(device, shader.module, "accumulate_main", sets, sizeof(Push),
                                      out, error);
}

void AccumulationPass::take_pipeline(gfx::ComputePipeline& made) noexcept {
  std::swap(pipeline_, made);
}

bool AccumulationPass::create(const gfx::Device& device, GpuScene& scene, const MotionPass& motion,
                              gfx::ShaderLibrary& shaders, u32 width, u32 height,
                              u32 frames_in_flight, const Options& options, std::string* error) {
  device_ = &device;
  scene_ = &scene;
  motion_ = &motion;
  options_ = options;
  width_ = width;
  height_ = height;
  if (!pipeline_.pipeline.valid()) {
    embed(shaders);
    const gfx::Shader* shader = shaders.get("accumulate", error);
    if (shader == nullptr || !make_pipeline(device, scene, *shader, pipeline_, error)) return false;
  }
  AccumulationExtent extent;  // of the parts that are not the screen's
  extent.frames_in_flight = frames_in_flight;
  params_.resize(frames_in_flight);
  for (gfx::BufferResource& block : params_) {
    if (!make_noted_buffer(device, accumulation_memory(AccumulationPart::Blocks, extent),
                           gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress, true,
                           block, refusal_, error)) {
      return false;
    }
  }
  // The census (R194 leg 2): eight words of header and 64 buckets of four a slot, cleared by the
  // CPU before the slot's frame counts.
  census_.resize(frames_in_flight);
  for (gfx::BufferResource& block : census_) {
    if (!make_noted_buffer(device, accumulation_memory(AccumulationPart::Census, extent),
                           gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress, true,
                           block, refusal_, error)) {
      return false;
    }
    std::memset(block.mapped, 0, k_census_words * sizeof(u32));
  }
  return create_images(error);
}

bool AccumulationPass::create_images(std::string* error) {
  gfx::BindlessSet& bindless = scene_->bindless();
  refusal_ = MemoryRefusal{};
  AccumulationExtent extent;
  extent.width = width_;
  extent.height = height_;
  extent.light_samples = keeps_samples(options_.light_follow, options_.mean);
  extent.light_moments = keeps_moments(options_.light_moments, options_.mean);
  const AccumulationMemory image = accumulation_memory(AccumulationPart::Image, extent);
  for (u32 i = 0; i < 2; ++i) {
    if (!gfx::create_image_2d(*device_, image.width, image.height, image.format,
                              gfx::ImageUsage::Storage | gfx::ImageUsage::Sampled, images_[i],
                              error)) {
      refusal_ = MemoryRefusal{image.name, image.bytes};
      return false;
    }
    if (!gfx::create_image_view(*device_, images_[i], image_views_[i], error)) return false;
    storage_slots_[i] = bindless.add_storage_image(image_views_[i]);
    sampled_slots_[i] =
        bindless.add_sampled_image(image_views_[i], gfx::ImageLayout::ShaderReadOnly);
    if (storage_slots_[i] == gfx::BindlessSet::k_invalid_slot ||
        sampled_slots_[i] == gfx::BindlessSet::k_invalid_slot) {
      if (error != nullptr) *error = "no bindless slot for the accumulation's images";
      return false;
    }
  }
  written_ = false;
  count_ = 0;
  light_written_ = false;
  // R272: the light's witness keeps each frame's samples as shown, one f32 a pixel, only when
  // asked.
  if (const AccumulationMemory samples =
          accumulation_memory(AccumulationPart::LightSamples, extent);
      samples.count != 0) {
    for (gfx::BufferResource& block : light_) {
      if (!make_noted_buffer(*device_, samples,
                             gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress,
                             false, block, refusal_, error)) {
        return false;
      }
    }
  }
  // R317: the second witness keeps each pixel's samples' moments, a uint2 a pixel, only when asked.
  moments_written_ = false;
  if (const AccumulationMemory moments =
          accumulation_memory(AccumulationPart::LightMoments, extent);
      moments.count != 0) {
    if (!make_noted_buffer(*device_, moments,
                           gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress, false,
                           moments_, refusal_, error)) {
      return false;
    }
  }
  return true;
}

void AccumulationPass::destroy_images() noexcept {
  if (device_ == nullptr) return;
  const bool slots = scene_ != nullptr && scene_->valid();
  for (u32 i = 0; i < 2; ++i) {
    if (slots) {
      gfx::BindlessSet& bindless = scene_->bindless();
      if (storage_slots_[i] != gfx::BindlessSet::k_invalid_slot)
        bindless.release_storage_image(storage_slots_[i], 0);
      if (sampled_slots_[i] != gfx::BindlessSet::k_invalid_slot)
        bindless.release_sampled_image(sampled_slots_[i], 0);
    }
    storage_slots_[i] = sampled_slots_[i] = gfx::BindlessSet::k_invalid_slot;
    gfx::destroy_image_view(*device_, image_views_[i]);
    if (images_[i].image.valid()) gfx::destroy_image(*device_, images_[i]);
    image_views_[i] = {};
    images_[i] = gfx::ImageResource{};
    if (light_[i].buffer.valid()) gfx::destroy_buffer(*device_, light_[i]);
    light_[i] = gfx::BufferResource{};
  }
  if (moments_.buffer.valid()) gfx::destroy_buffer(*device_, moments_);
  moments_ = gfx::BufferResource{};
  moments_written_ = false;
  if (slots) scene_->bindless().recycle(0);
  written_ = false;
}

bool AccumulationPass::resize(u32 width, u32 height, std::string* error) {
  destroy_images();
  width_ = width;
  height_ = height;
  return create_images(error);
}

void AccumulationPass::destroy() noexcept {
  if (device_ == nullptr) return;
  destroy_images();
  gfx::destroy_compute_pipeline(*device_, pipeline_);
  for (gfx::BufferResource& block : params_)
    gfx::destroy_buffer(*device_, block);
  for (gfx::BufferResource& block : census_)
    gfx::destroy_buffer(*device_, block);
  *this = AccumulationPass{};
}

u64 AccumulationPass::device_bytes() const noexcept {
  u64 bytes = u64{width_} * height_ * 8 * 2;  // two half-float images of four channels
  for (const gfx::BufferResource& block : params_)
    bytes += block.size;
  for (const gfx::BufferResource& block : census_)
    bytes += block.size;
  for (const gfx::BufferResource& block : light_)
    bytes += block.size;
  bytes += moments_.size;
  return bytes;
}

AccumulationPass::Census AccumulationPass::census(u32 slot) const noexcept {
  Census out;
  if (slot >= census_.size() || census_[slot].mapped == nullptr) return out;
  const auto* words = static_cast<const u32*>(census_[slot].mapped);
  for (u32 b = 0; b < k_census_buckets; ++b) {
    const u32* bucket = words + 8 + 4 * b;
    out.pixels += bucket[0];
    out.taken += bucket[1];
    out.trusted += bucket[2];
    out.fresh += bucket[3];
  }
  out.runs = words[4];
  out.whole = words[5] != 0;
  out.witnessed = words[6];
  return out;
}

bool AccumulationPass::record_thunk(const FramePassContext& context, void* user,
                                    std::string* error) {
  return static_cast<AccumulationPass*>(user)->record(context, error);
}

bool AccumulationPass::followed() const noexcept {
  return written_ && motion_->frames_since_reset() > 0 && written_serial_ == motion_->serial();
}

// **Whether there is a history**: the frame before this one drew into the other image, and the
// motion pass measured this frame from it. A reset (a cut, a resize), a frame this pass did not
// draw between the two (a debug view) and the first frame of all have none, and start again.
u32 AccumulationPass::coming() const noexcept {
  const bool history =
      written_ && motion_->had_history() && written_serial_ + 1 == motion_->serial();
  return history ? count_ + 1 : 1;
}

bool AccumulationPass::record(const FramePassContext& context, std::string* error) {
  if (!context.motion.valid()) {
    if (error != nullptr) *error = "the accumulation was given no motion buffer";
    return false;
  }
  const u64 serial = motion_->serial();
  count_ = coming();
  const bool history = count_ > 1;
  const f32 share = 1.0f / static_cast<f32>(count_);
  // The running mean while the history is shorter than the blend's own length, so the frames after
  // a reset weigh alike; then the exponential blend. `mean` mode is the running mean for ever.
  const f32 weight = options_.mean || share > options_.weight ? share : options_.weight;
  const u32 before = current_;
  current_ = 1 - current_;
  written_ = true;
  written_serial_ = serial;

  const u32 slot = context.slot;
  auto* blocks = static_cast<AccumulateParams*>(params_[slot].mapped);
  view_count_ = context.view_count;
  // Last frame's names are the scene's pairs, read through this frame's table: good unless the
  // scene's tables changed between the two (a streamed world's tail), when a pair may name another
  // instance and the colours alone decide.
  const bool trusted = !motion_->tables_changed();
  const bool names = scene_->pair_table.address != 0 && trusted;
  // Since R194's second leg a frame whose layout changed says which slots it wrote (`fresh`), and
  // only their instances lose their names and vectors. The census starts again for this slot, whose
  // last frame is complete and was read when its statistics were folded.
  auto* census = static_cast<u32*>(census_[slot].mapped);
  std::memset(census, 0, k_census_words * sizeof(u32));
  census[4] = motion_->fresh_count();
  census[5] = history && !options_.mean && !trusted ? 1u : 0u;
  // **The light's witness** (R272): on only where something that casts can move this frame (a
  // deformed-vertex pool, an instance the host has moved), so a scene where nothing can is drawn as
  // it was to the byte; it reads last frame's samples, so the frame before must have kept them.
  const bool light_kept = light_[0].buffer.valid();
  const bool light_gate = light_kept && (motion_->has_pool() || motion_->moved_count() != 0);
  const bool light_read =
      light_gate && history && names && light_written_ && light_serial_ + 1 == serial;
  const u32 light_out = current_;
  light_written_ = light_gate;
  light_serial_ = serial;
  // **The second witness** (R317) on the same gate; its states are read only when the frame before
  // wrote them all, and every frame it runs writes them all (a frame with no history starts each
  // pixel's again).
  const bool moments_gate =
      moments_.buffer.valid() && (motion_->has_pool() || motion_->moved_count() != 0);
  const bool moments_read =
      moments_gate && history && names && moments_written_ && moments_serial_ + 1 == serial;
  moments_written_ = moments_gate;
  moments_serial_ = serial;
  // **A still terrain is as still as a rigid instance** (R317 leg 2): a terrain level's tile is
  // drawn by the pool's terrain stage, so it is never rigid, but where every level's description is
  // last frame's its vertices are too, and the witnesses may ask its pixels. Read only by them.
  const bool terrain_still = (light_gate || moments_gate) && scene_->terrain_still();
  for (u32 v = 0; v < view_count_; ++v) {
    const FramePassView& view = context.views[v];
    AccumulateParams p{};
    p.visibility = view.visibility;
    p.prev_visibility = motion_->prev_visibility_address(v);
    p.motion = motion_->motion_address(v);
    p.pairs = scene_->pair_table.address;
    p.pair_count = scene_->pair_count();
    p.width = view.width;
    p.height = view.height;
    p.rect_x = view.x;
    p.rect_y = view.y;
    p.color = context.color_storage;
    p.history = storage_slots_[before];
    p.output = storage_slots_[current_];
    p.weight = weight;
    p.clip_still = options_.clip_still;
    p.clip_moving = options_.clip_moving;
    p.prev_motion = motion_->prev_motion_address(v);
    p.motion_match = options_.motion_match;
    p.moved = motion_->moved_address(slot);
    p.moved_count = p.moved != 0 ? motion_->moved_count() : 0;
    p.knee = context.display_knee;
    p.ceiling = context.display_ceiling;
    p.filter = options_.filter;
    p.reactive_weight = options_.reactive_weight;
    p.prev_depth = motion_->depth().buffer.valid() ? motion_->depth_address(v) : 0;
    p.fresh = trusted ? motion_->fresh_address(slot) : 0;
    p.fresh_count = trusted ? motion_->fresh_count() : 0;
    p.census = options_.census ? census_[slot].address : 0;
    if (scene_->has_water()) {
      p.materials = scene_->materials.address;
      p.cluster_materials = scene_->cluster_materials.address;
      p.instances = scene_->instances.address;
    }
    if (light_gate) {
      p.light_now = light_[light_out].address;
      p.light_before = light_read ? light_[1 - light_out].address : 0;
      p.light_stride = width_;
      p.light_follow = options_.light_follow;
      p.light_margin = options_.light_margin;
      p.instances = scene_->instances.address;  // the pixel's instance's deform word
    }
    if (moments_gate) {
      p.moments = moments_.address;
      p.moments_sigma = options_.light_moments;
      p.moments_flags = (moments_read ? k_accumulate_moments_read : 0u) |
                        (weight <= options_.weight ? k_accumulate_moments_settled : 0u);
      p.light_stride = width_;
      p.light_margin = options_.light_margin;
      p.instances = scene_->instances.address;
    }
    // A view that resamples a wider source (Panini) has no pixel-for-pixel motion or names: its
    // mean is still its mean, and otherwise it is drawn as it was.
    const bool resampled = view.panini;
    if (options_.mean) {
      p.flags = k_accumulate_mean | (history ? k_accumulate_history : 0u);
    } else if (history && !resampled) {
      p.flags = k_accumulate_history | (names ? k_accumulate_names : 0u) |
                (trusted ? k_accumulate_trusted : 0u) |
                (terrain_still ? k_accumulate_terrain_still : 0u) |
                (options_.witness_view ? k_accumulate_witness_view : 0u);
      if (options_.witness_view) p.instances = scene_->instances.address;
    }
    blocks[v] = p;
    view_width_[v] = view.width;
    view_height_[v] = view.height;
  }
  scene_->transfer().add(TransferPath::Params,  // R227: the blocks and the census's clear
                         u64{view_count_} * sizeof(AccumulateParams) +
                             u64{k_census_words} * sizeof(u32));

  gfx::RenderGraph& graph = *context.graph;
  // The image this frame writes holds nothing worth keeping; the other was last read by the encode
  // of the frame that wrote it.
  const gfx::RgImage out =
      graph.import_image("accumulated", images_[current_], gfx::ImageLayout::Undefined,
                         gfx::PipelineStage::ComputeShader | gfx::PipelineStage::FragmentShader,
                         gfx::MemoryAccess::ShaderSampledRead);
  gfx::RgImage past{};
  gfx::RgBuffer past_names{};
  gfx::RgBuffer past_motion{};
  if (history) {
    past = graph.import_image("accumulated before", images_[before],
                              gfx::ImageLayout::ShaderReadOnly, gfx::PipelineStage::FragmentShader,
                              gfx::MemoryAccess::ShaderSampledRead);
    if (!options_.mean) {
      // The resolve's handle where it read the buffer already (R456): one import a buffer.
      past_names = context.visibility_before.valid()
                       ? context.visibility_before
                       : graph.import_buffer("visibility before", motion_->prev_visibility());
      past_motion = graph.import_buffer("motion before", motion_->prev_motion());
    }
  }
  const gfx::RgImage color = context.color;
  const gfx::RgBuffer visibility = context.visibility;
  const gfx::RgBuffer motion = context.motion;
  const gfx::RgBuffer motion_depth = context.motion_depth;
  const bool mean = options_.mean;
  const gfx::RgBuffer census_buffer = graph.import_buffer("accumulate census", census_[slot]);
  gfx::RgBuffer light_now{};
  gfx::RgBuffer light_before{};
  if (light_gate) light_now = graph.import_buffer("accumulate light", light_[light_out]);
  if (light_read) {
    light_before = graph.import_buffer("accumulate light before", light_[1 - light_out]);
  }
  const gfx::RgBuffer moments =
      moments_gate ? graph.import_buffer("accumulate moments", moments_) : gfx::RgBuffer{};
  graph.add_pass(
      "accumulate", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        b.read(color, gfx::Access::ComputeRead);
        if (!mean) {
          b.read(visibility, gfx::Access::ComputeRead);
          b.read(motion, gfx::Access::ComputeRead);
          if (motion_depth.valid()) b.read(motion_depth, gfx::Access::ComputeRead);
        }
        if (past.valid()) b.read(past, gfx::Access::ComputeRead);
        if (past_names.valid()) b.read(past_names, gfx::Access::ComputeRead);
        if (past_motion.valid()) b.read(past_motion, gfx::Access::ComputeRead);
        // The pair table, the instance, the cluster's material and the material (R186 A3).
        read_scene_tables(context, b, gfx::Access::ComputeRead);
        b.write(out, gfx::Access::ComputeWrite);
        b.write(census_buffer, gfx::Access::ComputeWrite);  // counted by atomics: read and written
        if (light_before.valid()) b.read(light_before, gfx::Access::ComputeRead);
        if (light_now.valid()) b.write(light_now, gfx::Access::ComputeWrite);
        // Each pixel's own state: read, then written in place.
        if (moments.valid()) b.write(moments, gfx::Access::ComputeReadWrite);
      },
      [this, slot, timer = context.timer, bindless = context.bindless](gfx::CommandList cb,
                                                                       gfx::RenderGraph&) {
        cb.bind_pipeline(gfx::BindPoint::Compute, pipeline_.pipeline);
        bindless->bind(cb, gfx::BindPoint::Compute);
        // **The head** (R342, a measurement): each view's first `head_rows` rows of workgroups in
        // a zone of their own ahead of the rest. A wait that comes before the pass's work lands in
        // the head whatever its length; work spread over the pass's reads lands there by the
        // head's share of the rows. Every pixel is still drawn once, from the same inputs and by
        // its own thread alone (no pixel reads what another writes here), so the picture is the
        // same to the byte. Off (0), one dispatch a view and one zone, as before it.
        const u32 head_rows = options_.head_rows;
        if (head_rows > 0) {
          timer->begin(cb, "accumulate head");
          for (u32 v = 0; v < view_count_; ++v) {
            const u32 rows = (view_height_[v] + k_workgroup - 1) / k_workgroup;
            Push push;
            push.params = params_[slot].address + u64{v} * sizeof(AccumulateParams);
            cb.push_constants(pipeline_.layout, gfx::ShaderStage::Compute, 0, sizeof(Push), &push);
            cb.dispatch((view_width_[v] + k_workgroup - 1) / k_workgroup,
                        rows < head_rows ? rows : head_rows, 1);
          }
          timer->end(cb);
        }
        timer->begin(cb, "accumulate");
        for (u32 v = 0; v < view_count_; ++v) {
          const u32 rows = (view_height_[v] + k_workgroup - 1) / k_workgroup;
          if (rows <= head_rows) continue;
          Push push;
          push.params = params_[slot].address + u64{v} * sizeof(AccumulateParams);
          push.first_row = head_rows * k_workgroup;
          cb.push_constants(pipeline_.layout, gfx::ShaderStage::Compute, 0, sizeof(Push), &push);
          cb.dispatch((view_width_[v] + k_workgroup - 1) / k_workgroup, rows - head_rows, 1);
        }
        timer->end(cb);
      });
  // The frame's picture from here on is this image: the encode reads it.
  context.report->color = out;
  context.report->color_sampled = sampled_slots_[current_];
  return true;
}

}  // namespace engine::renderer
