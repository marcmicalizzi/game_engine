#pragma once

// **The author's tangents of a scene's meshes, a run a mesh** (roadmap R204;
// docs/subsystems/gfx.md, "The author's tangent frame"). A scene of one mesh read whole hands the
// shaders the mesh's own stream of imported records (`geometry::VertexExtra`, 12 bytes a vertex,
// parallel to the attributes). A scene of several meshes, a tile's mesh and a streamed page have no
// such stream, because a stream parallel to every vertex of the scene pays for the meshes that say
// nothing. They have this instead: one record a mesh, saying where its tangents are, over words of
// `geometry::encode_tangent` alone, 4 bytes a vertex of the meshes that carry them.
//
// material.slang's `authored_tangent_words` is the one reader and mirrors both structs.

#include <core/base/types.h>

namespace engine::gfx {

// One mesh's tangents: vertex v of the scene's vertex space (`ClusterDesc::vertex_offset` plus the
// local index, as every stream is read) has the word at `tangents + 4 * (v - first_vertex)`. A
// `vertex_count` of zero is a mesh that carries none, whose triangles derive their frame.
struct TangentRun {
  u64 tangents = 0;  // device address of `first_vertex`'s word
  u32 first_vertex = 0;
  u32 vertex_count = 0;
};

// What stands in the 16 bytes **before** the address a frame hands as `ResolveParams::extra` (and
// `PathTraceParams::extra`) whenever the pipelines are made with `k_spec_scene_tangent_runs`. In
// front of the stream and not behind it, so that whatever follows the stream's last vertex keeps its
// place, and neither parameter block grows a word.
struct TangentRunHead {
  u64 runs = 0;       // device address of TangentRun[run_count], by scene mesh; 0 with none
  u32 run_count = 0;  // a mesh past it (a hole's null mesh) carries none
  u32 pad = 0;
};

inline constexpr u32 k_tangent_head_bytes = 16u;
static_assert(sizeof(TangentRunHead) == k_tangent_head_bytes, "the shader steps back 16 bytes");

// The specialization constant material.slang's `k_scene_tangent_runs` is. Unset it is 0: no head is
// read, and a triangle's tangents are the three words of the imported stream they always were. Set
// only where the scene was made with `renderer.material.scene_tangents`, whose GPU scene is what
// puts the head there.
inline constexpr u32 k_spec_scene_tangent_runs = 204u;

}  // namespace engine::gfx
