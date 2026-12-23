#pragma once

// **The static shape cache is imported naming the frame before's read of it** (R425; renderer.md,
// "A changed shape is told a place at a time"). The cache is one buffer every frame in flight
// reads, in the pool passes at the compute stage, and a changed shape is written over the old one
// where it stands. The graph puts no barrier before a first write behind an import that names no
// last use, and the queue orders nothing between two submissions, so a rebuild could start under
// the frame before's pool pass. Named, the "deform cache" pass waits for it; a frame that rebuilds
// nothing writes nothing here and is given no barrier by it.

#include <domain/gfx/render_graph.h>

namespace engine::renderer {

inline gfx::RgBuffer import_shape_cache(gfx::RenderGraph& graph,
                                        const gfx::BufferResource& cache) {
  return graph.import_buffer("deform static cache", cache, gfx::PipelineStage::ComputeShader,
                             gfx::MemoryAccess::MemoryRead);
}

}  // namespace engine::renderer
