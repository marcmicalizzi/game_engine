#pragma once

// The buffers one frame hands the next, imported into the frame's graph naming their last use
// (R421, R424; docs/subsystems/renderer.md, "The frames in flight share the chain"). The graph
// puts no barrier before a first use behind an import that names none, and the queue orders
// nothing between two submissions, so the first use of such a buffer stood behind the frame
// before's last use of it only by whichever other buffers' barriers happened to chain. Each
// function here says what that last use was, for `SceneRenderer::record_frame`; the cases in
// `motion_tests.cpp` hold the barriers they give, with no device.

#include <domain/gfx/render_graph.h>

namespace engine::renderer {

// **A buffer whose last use was a read**: the visibility buffer, the motion buffer and its depths.
// With sampling over time's inputs on, the visibility buffer a frame draws into is the one the
// frame before read as last frame's (the accumulation and the reconstruction at the compute
// stage), and the frame before that one's resolve read it at the fragment stage, which at three
// frames in flight may not be done; the motion buffer and its depths are swapped likewise (R421).
// Without the inputs there is one visibility buffer: the frame before's resolve read it at the
// fragment stage, and after that resolve the texture feedback and the frame passes a host
// registers (the fog) read it at the compute stage (R424). So both stages, in every renderer.
// The first write is the "reset" pass's fill, or in a traced frame the "trace" pass; the motion
// buffer's and the depths' is the "motion" pass.
inline gfx::RgBuffer import_kept(gfx::RenderGraph& graph, const char* name,
                                 const gfx::BufferResource& buffer) {
  return graph.import_buffer(
      name, buffer, gfx::PipelineStage::ComputeShader | gfx::PipelineStage::FragmentShader,
      gfx::MemoryAccess::MemoryRead);
}

// **One of the two occlusion flags buffers**, which swap a frame. `filled` is the one this frame
// fills and writes: the frame before's cull read it as last frame's, and nothing has since. The
// other is the one this frame's cull reads as last frame's: the frame before's cull wrote it, and
// a write has to be named as one, or the graph takes the first read behind it to need nothing.
inline gfx::RgBuffer import_flags(gfx::RenderGraph& graph, const char* name,
                                  const gfx::BufferResource& buffer, bool filled) {
  return graph.import_buffer(
      name, buffer, gfx::PipelineStage::ComputeShader,
      filled ? gfx::MemoryAccess::ShaderStorageRead : gfx::MemoryAccess::ShaderStorageWrite);
}

// **The Hi-Z**: the frame before's last build wrote it at the compute stage, and this frame's
// first cull reads it. `resolve_read` is two-pass occlusion, where the resolve then read the
// coverage mask in the same buffer at the fragment stage, which this frame's build writes over;
// under the term's Hi-Z (R118) no resolve reads it, and a traced frame's cull waits for no
// fragment work on its account.
inline gfx::RgBuffer import_hiz(gfx::RenderGraph& graph, const gfx::BufferResource& buffer,
                                bool resolve_read) {
  return graph.import_buffer("hiz", buffer,
                             resolve_read ? gfx::PipelineStage::ComputeShader |
                                                gfx::PipelineStage::FragmentShader
                                          : gfx::PipelineStage::ComputeShader,
                             gfx::MemoryAccess::ShaderStorageWrite);
}

}  // namespace engine::renderer
