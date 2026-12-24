#pragma once

// **A live grid body's levels fitted to its state, on the card** (roadmap W241;
// docs/experiments/live-grid-levels.md, "The pass, and its switch"; docs/subsystems/water.md, "A
// body drawn from the live state"). The rule is `systems/water/live_levels.h`: every transition of
// the body's cluster DAG takes the larger of the builder's error and the span of heights the
// pool's water stage can stand a vertex at over the transition's sphere, this frame. This is the
// pass that runs it once a frame before the first cull, into the scene's LOD table, under
// `renderer.water.live_levels` (off, read when a scene is read).
//
// The renderer does not depend on the water capability, so what the rule needs of the table is
// found here again, at the load, on the CPU (`build_live_fit_plan`): which transitions there are,
// the texels of the height pyramid each one's sphere covers, and which clusters read it. The card
// is left with no division, no square root and no order between its threads: three shader entries
// (`live_fit.slang`) that add, subtract and take the lesser or the greater. The case that holds
// the two rules to each other is systems/water's `live_fit_tests.cpp`, bit for bit on the CPU and
// value for value on a device.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/water_live_grid.h>

#include <span>
#include <string>

namespace engine::gfx {
class Device;
class GpuTimer;
class ShaderLibrary;
}  // namespace engine::gfx

namespace engine::renderer {

class GpuScene;

// The pyramid's levels a body may have: a side of up to 32,768 cells. A drawn grid body holds at
// most 65,536 cells (`water::k_max_vertices`), at least two a side, so at most 32,768 a side.
inline constexpr u32 k_live_fit_levels_max = 16;
// The levels one pyramid dispatch writes above the one it reads (a group is 16 x 16 texels).
inline constexpr u32 k_live_fit_levels_a_pass = 4;

// Mirrored in live_fit.slang; pinned by the size table. One transition of a body's DAG: every
// cluster whose parent bound it is and every cluster it made (whose own bound it is) read one
// error, and one thread of the pass writes it to all of them.
struct LiveFitTransition {
  // The cover: up to four texels of the pyramid, at `texel`, `texel + step_x`, `texel + step_z`
  // and both (a step of 0 reads one texel twice).
  u32 texel = 0;
  u32 step_x = 0;
  u32 step_z = 0;
  // The builder's error, or a child's where that is larger and no transition of its own fits it
  // (original geometry's, which the builder leaves at 0).
  f32 error = 0.0f;
  // `refs[first ...]`: `below` transitions under this one, then `children` cluster indices (their
  // parent error is this one's), then `made` cluster indices (their own error is).
  u32 first = 0;
  u32 below = 0;
  u32 children = 0;
  u32 made = 0;
};
static_assert(sizeof(LiveFitTransition) == 32);

// Mirrored in live_fit.slang. One body: the addresses of its runs and where each level of its
// pyramid starts in `texels`.
struct LiveFitBody {
  u64 texels = 0;       // f32x2 a texel: the lowest and the highest height under it
  u64 spans = 0;        // f32 a transition: its own error before the ones under it are taken
  u64 transitions = 0;  // LiveFitTransition[]
  u64 refs = 0;         // u32[]
  u32 transition_count = 0;
  u32 level_count = 0;
  u32 first[k_live_fit_levels_max] = {};
};
static_assert(sizeof(LiveFitBody) == 104);

// Mirrored in live_fit.slang: the push block of all three entries.
struct LiveFitPush {
  u64 body = 0;  // LiveFitBody*
  u64 grid = 0;  // gfx::WaterLiveGrid*: this frame place's copy, the one the pool's stage reads
  u64 lods = 0;  // geometry::ClusterLodDesc[]: the scene's table
  u32 base_level = 0;  // the pyramid entry's: the level it reads (0: the cells of the state)
  u32 pad = 0;
};
static_assert(sizeof(LiveFitPush) == 32);

// What a body's plan is made from: the numbers of its grid (the addresses are not read) and its
// slice of the builder's table, which begins at cluster `first_cluster` of the scene's.
struct LiveFitSource {
  gfx::WaterLiveGrid grid;
  std::span<const geometry::ClusterLodDesc> built;
  u32 first_cluster = 0;
  // Every transition is terminal instead of fitted, so the slice draws its finest level at any
  // threshold, as a body does with the switch off (`share_live_fit_sources`).
  bool finest = false;
};

// A body's plan, found once at the load.
struct LiveFitPlan {
  Vector<LiveFitTransition> transitions;
  Vector<u32> refs;
  u32 level_count = 0;
  u32 first[k_live_fit_levels_max] = {};  // per level, its first texel
  u32 texel_count = 0;
};

// The transitions of `source.built` and the texels each covers. A transition is named by the bits
// of its bound (sphere and error), as `water::build_live_level_index` names it, and its value is
// the largest of its own error and those of every transition under it: the same set of floats the
// CPU rule's children-first raise takes the largest of, so the same float, with no order between
// transitions left for the card to keep. A terminal parent and original geometry's own error
// belong to no transition and are never written. False with a sentence for a grid with no cells or
// more levels than `k_live_fit_levels_max`.
bool build_live_fit_plan(const LiveFitSource& source, LiveFitPlan& out,
                         std::string* error = nullptr);

struct LiveFitPipelines {
  gfx::ComputePipeline pyramid;  // live_fit_pyramid_main
  gfx::ComputePipeline spans;    // live_fit_spans_main
  gfx::ComputePipeline write;    // live_fit_write_main
};

// **The scene's LOD table, where a pass writes it at the compute stage.** The frame before's culls
// read it there, and nothing else on the card does; and the frame before's own fit wrote it there,
// which no barrier of that frame made available where it recorded no cull. So both, at the one
// stage, and this frame's first write stands behind them.
inline gfx::RgBuffer import_lod_table(gfx::RenderGraph& graph, const char* name,
                                      const gfx::BufferResource& buffer) {
  return graph.import_buffer(
      name, buffer, gfx::PipelineStage::ComputeShader,
      gfx::MemoryAccess::ShaderStorageRead | gfx::MemoryAccess::ShaderStorageWrite);
}

// The module's embedded SPIR-V into the library, under the name "live_fit".
void add_live_fit_shader(gfx::ShaderLibrary& shaders);

// The bodies' plans on the card and the recording of the pass. Holds nothing and records nothing
// until `create` is given a body.
class LiveFitPass {
 public:
  // Uploads the plans of `sources` and makes the pyramids' scratch. Nothing is made for none.
  bool create(const gfx::Device& device, std::span<const LiveFitSource> sources,
              std::string* error = nullptr);
  void destroy(const gfx::Device& device) noexcept;
  u32 body_count() const noexcept { return bodies_.size(); }
  u64 device_bytes() const noexcept { return tables_.size + records_.size + scratch_.size; }

  struct Frame {
    gfx::RenderGraph* graph = nullptr;
    gfx::GpuTimer* timer = nullptr;  // null: no zone
    LiveFitPipelines pipelines;
    // Per body in `create`'s order: the grid record the pool's stage reads this frame.
    std::span<const u64> grids;
    // The states and beds as the graph imported them, declared as reads (none for a stand-in).
    std::span<const gfx::RgBuffer> reads;
    // The scene's LOD table, and its handle where the frame has imported it already.
    const gfx::BufferResource* lods = nullptr;
    gfx::RgBuffer table;
  };
  // Records the pass and returns the table's handle, which every later reader must declare. What
  // the pass bodies read is kept here until the graph has executed, so a recording allocates
  // nothing and one object records once a graph.
  gfx::RgBuffer record(const Frame& frame);

 private:
  struct Body {
    gfx::WaterLiveGrid grid;  // its numbers; the sides are what the dispatches need
    u32 level_count = 0;
    u32 transition_count = 0;
  };
  void push(gfx::CommandList commands, const gfx::ComputePipeline& pipeline, u32 body,
            u32 base_level) const noexcept;

  Vector<Body> bodies_;
  gfx::BufferResource tables_;   // every body's transitions, then its refs
  gfx::BufferResource records_;  // LiveFitBody[]
  gfx::BufferResource scratch_;  // every body's texels, then its spans: written whole each frame
  // The recording's, read by the pass bodies.
  Vector<u64> grids_;
  LiveFitPipelines pipelines_;
  gfx::GpuTimer* timer_ = nullptr;
  u64 lods_ = 0;
};

// The bodies of `scene` whose levels are fitted: every live body whose mesh the reader left its
// levels (`SceneWater::live_levels`). Appends a source each and the live body's index, in live
// order; either may be null. Returns how many. None is passed over: a body built with levels and
// left with the builder's errors would draw its coarsest cluster at any distance, so a table that
// does not hold its slice stops the process (`ENGINE_VERIFY`; the loader made both).
u32 live_fit_bodies(const GpuScene& scene, Vector<LiveFitSource>* sources, Vector<u32>* live);

// **Bodies that draw one mesh.** One slice of the table cannot be fitted to two states, so a mesh
// more than one live body draws keeps its first body's entry, marked `finest`: both bodies draw at
// their finest level, as they do with the switch off. The water generator makes a mesh a body, so
// this is a scene a host put together. `sources` and `live` are in step and stay so. Returns how
// many meshes are drawn that way; the renderer warns of them at its creation.
u32 share_live_fit_sources(Vector<LiveFitSource>& sources, Vector<u32>& live);

}  // namespace engine::renderer
