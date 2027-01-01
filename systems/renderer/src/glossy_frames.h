#pragma once

// **The glossy reflections' blocks, a frame** (roadmap R456; docs/subsystems/renderer.md, "Glossy
// reflections between a mirror and a matte"; gfx/glossy_reflect.h): one `gfx::GlossyFrame` a view
// behind the resolve buffer's other blocks, which says whether the frame's pixels draw a sample of
// the lobe or its middle, at which phase, and where the pass finds what last frame drew. With
// `renderer.reflect.glossy` off there is no room, no block and no read.

#include <core/base/types.h>
#include <domain/gfx/glossy_reflect.h>

namespace engine::gfx {
struct BufferResource;
class PassBuilder;
class RenderGraph;
struct RgBuffer;
}  // namespace engine::gfx

namespace engine::renderer {

class AccumulationPass;
class GpuScene;
class MotionPass;
class ViewSet;
struct ResolvedSettings;

// The bytes the blocks take behind a resolve buffer's others, the round up to a block's alignment
// included: 0 with the switch off, when the buffer holds the others and no more.
u64 glossy_room(u32 views) noexcept;

// What the frame just prepared (`MotionPass::prepare`) knows of its history. `motion` is null where
// the settings ask for no inputs, and `accumulation` where it will not draw this frame (off, or a
// debug view). The history's length is the accumulation's own, which starts again after a debug
// view though the motion pass's phase runs on through it.
gfx::GlossyHistory glossy_history(const ResolvedSettings& resolved, const ViewSet& views,
                                  const MotionPass* motion, const AccumulationPass* accumulation,
                                  const GpuScene& scene) noexcept;

// Writes the frame's blocks behind the first `used` bytes of the slot's resolve buffer, and each
// view's word to its block. After the views' resolve blocks and after `MotionPass::prepare`.
// Nothing where the load made no room, the switch is off, or the scene has no material that may
// reflect: the word is then 0 and the shader draws the mirror's ray and the ambient past it.
void write_glossy_frames(const gfx::BufferResource& resolves, u64 used, const ViewSet& views,
                         const ResolvedSettings& resolved, const MotionPass* motion,
                         const AccumulationPass* accumulation, const GpuScene& scene,
                         u64 frame_index) noexcept;

// What the resolve pass reads for them: this frame's motion and last frame's visibility, only on a
// frame whose blocks say `gfx::k_glossy_tracked`. Returns the handle it imported last frame's
// visibility as, invalid where it read none: the accumulation reads the same buffer later in the
// frame and must take this handle (`FramePassContext::visibility_before`), since the graph refuses
// a second import of one buffer.
gfx::RgBuffer read_glossy_frames(gfx::RenderGraph& graph, gfx::PassBuilder& pass,
                                 gfx::RgBuffer motion_words, const ViewSet& views,
                                 const ResolvedSettings& resolved, const MotionPass* motion,
                                 const AccumulationPass* accumulation, const GpuScene& scene);

}  // namespace engine::renderer
