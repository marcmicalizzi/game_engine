#pragma once

// Shader modules and pipelines (docs/subsystems/gfx.md, "Shaders", "Raster passes", "Mesh
// shaders"). SPIR-V comes from the build (`engine_shaders()`) or the shader library; a pipeline
// is created once and bound in a pass body with `CommandList::bind_pipeline`.

#include <core/base/assert.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/device.h>
#include <domain/gfx/rhi.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::gfx {

// How a graphics pipeline's colour output meets what the attachment holds. `None` overwrites, what
// every pass of the frame does. `Alpha` is straight-alpha "over" — colour `src * a + dst * (1 -
// a)`, alpha `src + dst * (1 - src)` — which is what an immediate-mode UI's vertices are written
// for: the renderer's overlay pass (systems/renderer, `overlay.h`; ADR-0054) draws with it.
enum class BlendMode : u8 { None, Alpha };

// SPIR-V bytes (4-byte aligned, as the embedded headers provide). Null on failure. Under
// `ENGINE_SHADER_SALT`, read when the device was made, the module is the bytes salted
// (`salt_spirv`), and its size in the pipelines' timings is the salted one.
ShaderModuleHandle create_shader_module(const Device& device, const unsigned char* spirv,
                                        usize bytes, std::string* error = nullptr);

// **A salt for a cold compile** (R377; gfx.md, "A salted compile"; R205's method). `words` with
// one `OpSourceExtension` instruction naming "engine-salt <salt>" inserted at the head of the
// debug section — after the last `OpCapability`, `OpExtension`, `OpExtInstImport`,
// `OpMemoryModel`, `OpEntryPoint`, `OpExecutionMode` and `OpExecutionModeId`, which is where the
// specification's logical layout puts it — and every other word as it was, into `out`. The
// instruction "has no semantic impact and can safely be removed from a module" (the SPIR-V
// specification, `OpSourceExtension`), so what the driver compiles is the same program; but every
// cache keyed by the module's bytes — the engine's pipeline cache and the driver's own disk cache
// — misses, which is the point: a cold compile on demand that deletes nothing in any cache. False,
// with `error`, for words that are not a module or whose instructions overrun it.
bool salt_spirv(std::span<const u32> words, std::string_view salt, Vector<u32>& out,
                std::string* error = nullptr);
void destroy_shader_module(const Device& device, ShaderModuleHandle module) noexcept;

struct ComputePipeline {
  PipelineHandle pipeline;
  PipelineLayoutHandle layout;
};

// **Specialization constants** (gfx.md, "Specialization constants"; R177): a few 32-bit values a
// pipeline gives the module's `[vk::constant_id(id)]` constants, folded by the driver's compiler
// before it allocates registers, so a branch a constant turns off costs the pipeline nothing — the
// same picture and the same price as a module compiled without it, from one SPIR-V and no second
// build. A constant the module does not declare changes nothing (Vulkan's rule); one the pipeline
// does not set keeps the module's default. Every stage of the pipeline is given the same values.
// Sixty-four since 2026-12-24 (R501): the resolve's fullest pipeline set twenty-three that day,
// and the switches of the rows drafted by then, one each that folds out of the program when it is
// off, would have passed thirty-two between them. One past the limit ends the process, in release
// too.
// The arrays ride `GraphicsPipelineDesc` by value, and a creation's key (T417, pipeline_batch.h)
// hashes the `count` pairs that are set and no others, so the limit is cold bytes of a description
// and no more.
inline constexpr u32 k_max_specialization = 64;
struct Specialization {
  u32 ids[k_max_specialization] = {};
  u32 values[k_max_specialization] = {};
  u32 count = 0;
  // Sets `id` to `value`, replacing an earlier value of the same id.
  Specialization& set(u32 id, u32 value) noexcept {
    for (u32 i = 0; i < count; ++i) {
      if (ids[i] == id) {
        values[i] = value;
        return *this;
      }
    }
    ENGINE_VERIFY(count < k_max_specialization, "Specialization: at most k_max_specialization");
    ids[count] = id;
    values[count] = value;
    ++count;
    return *this;
  }
  // The same constants with the same values, set in the same order: what a key of a pipeline
  // compares (R590). The words past `count` are never written, so they are equal zeros.
  bool operator==(const Specialization&) const noexcept = default;
};

// One compute entry point over the given descriptor set layouts and a push-constant block of
// `push_constant_bytes` (0 for none).
bool create_compute_pipeline(const Device& device, ShaderModuleHandle module, const char* entry,
                             std::span<const DescriptorSetLayoutHandle> set_layouts,
                             u32 push_constant_bytes, ComputePipeline& out,
                             std::string* error = nullptr);
// The same with the module's specialization constants set (above).
bool create_compute_pipeline(const Device& device, ShaderModuleHandle module, const char* entry,
                             std::span<const DescriptorSetLayoutHandle> set_layouts,
                             u32 push_constant_bytes, const Specialization& specialization,
                             ComputePipeline& out, std::string* error = nullptr);
void destroy_compute_pipeline(const Device& device, ComputePipeline& pipeline) noexcept;

// A graphics pipeline for dynamic rendering: no vertex input (geometry is pulled through device
// addresses or generated), dynamic viewport and scissor, one color attachment, optional depth.
// A null `fragment` builds a **depth-only** pipeline with no fragment stage at all — what a
// shadow map is drawn with: the rasterizer writes depth and nothing is shaded, so the hardware
// never launches a fragment invocation.
struct GraphicsPipelineDesc {
  ShaderModuleHandle vertex;
  const char* vertex_entry = "vs_main";
  ShaderModuleHandle fragment;  // null: depth only, no fragment stage
  const char* fragment_entry = "fs_main";
  PipelineLayoutHandle layout;
  Format color_format = Format::Undefined;
  Format depth_format = Format::Undefined;
  CullMode cull = CullMode::None;
  bool depth_test = false;
  bool depth_write = false;
  // Reversed-Z: greater-or-equal passes (core/math projections produce near = 1).
  CompareOp depth_compare = CompareOp::GreaterOrEqual;
  BlendMode blend = BlendMode::None;
  Specialization specialization;  // none by default: the modules' own constants
};
bool create_graphics_pipeline(const Device& device, const GraphicsPipelineDesc& desc,
                              PipelineHandle& out, std::string* error = nullptr);
void destroy_pipeline(const Device& device, PipelineHandle pipeline) noexcept;

// A mesh-shader pipeline: optional task stage, mesh stage, fragment stage; no vertex input or
// input assembly state exists for these. Requires DeviceFeatures::mesh_shader.
struct MeshPipelineDesc {
  ShaderModuleHandle task;  // optional
  const char* task_entry = "task_main";
  ShaderModuleHandle mesh;
  const char* mesh_entry = "mesh_main";
  ShaderModuleHandle fragment;  // null: depth only, as GraphicsPipelineDesc
  const char* fragment_entry = "fs_main";
  PipelineLayoutHandle layout;
  Format color_format = Format::Undefined;
  Format depth_format = Format::Undefined;
  CullMode cull = CullMode::None;
  bool depth_test = false;
  bool depth_write = false;
  CompareOp depth_compare = CompareOp::GreaterOrEqual;
};
bool create_mesh_pipeline(const Device& device, const MeshPipelineDesc& desc, PipelineHandle& out,
                          std::string* error = nullptr);

}  // namespace engine::gfx
