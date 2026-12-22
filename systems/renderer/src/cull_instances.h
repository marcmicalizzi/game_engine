#pragma once

// **The cull culls instances first** (R16, R173; docs/subsystems/renderer.md, "The cull culls
// instances first"): the buffers and passes `SceneRenderer::record_frame` puts in front of each
// cull run, kept here so the hub grows by its calls alone. A run's instance pass
// (`cull_instances_main`, cluster_cull.slang) writes its survivors' items and their count, a fold
// turns the count into the folded dispatch, and the run's pair pass (`cull_items_main`) is that
// dispatch, indirect. The meshes' spheres the instance pass tests are measured on the GPU from the
// cluster table (`mesh_bounds_main`) on the frames that write the mesh table, and on the first.
//
// **R188 stages 0 and 2** (docs/experiments/instance-hierarchy.md, "Stages 0 and 2 as written"):
// the passes are timed in zones of their own (`CullZones`), with `renderer.cull.census` each run's
// counts are copied out and summed (`SceneRenderer::cull_census`), and with `renderer.cull.retest`
// a view's second occlusion pass tests only what its first listed (`CullRetest`).

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/dispatch.h>
#include <domain/gfx/frame.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/render_graph.h>
#include <systems/renderer/scene_renderer.h>

#include <cull_nodes.h>
#include <string>

namespace engine::renderer {

// The timer zones of a group of cull runs' instance passes (R188 stage 0): until then the folds
// and the node passes were timed under the instance pass's name, so a flight could not say which
// of them the 0.236 ms was. The frame record's buckets sum all four (`cull_zones_ms`), so `cull`
// and `shadow_cull` are what they were; a flight with `renderer.frame.zones` reads them apart.
struct CullZones {
  const char* instances;  // the instance pass, or with nodes the instance pass over node items
  const char* fold;       // the folds of the items' counts and of the retest list's
  const char* nodes;      // the node pass and the fold of its survivors
  const char* measure;    // the nodes' measure, in the first group of the frame that runs one
};
inline constexpr CullZones k_cull_zones{"cull instances", "cull instances fold", "cull nodes",
                                        "cull node measure"};
inline constexpr CullZones k_shadow_cull_zones{"shadow cull instances",
                                               "shadow cull instances fold", "shadow cull nodes",
                                               "shadow cull node measure"};
inline f64 cull_zones_ms(const gfx::GpuTimer& timer, const CullZones& zones) noexcept {
  return timer.ms(zones.instances) + timer.ms(zones.fold) + timer.ms(zones.nodes) +
         timer.ms(zones.measure);
}

// A group's part in the second pass's retest (R188 stage 2): a camera's first occlusion block
// writes each view's list, its second reads it, and every other group (a single pass, the
// cascades) has none.
enum class CullRetest : u8 { none, write, read };

struct CullInstances {
  gfx::BufferResource items;   // per run: a u32 count, a pad word, `capacity` u32x2 items
  gfx::BufferResource args;    // gfx::DispatchIndirectArgs per run, 16 bytes apart
  gfx::BufferResource bounds;  // float4 per mesh
  u32 capacity = 0;            // items a run
  u32 runs = 0;
  u32 views = 0;          // this frame's camera views: runs 0 to 2 * views - 1, two a view
  u32 bound_meshes = 0;   // meshes `bounds` holds
  u64 bounded_table = 0;  // the mesh table they were measured from
  bool active = false;    // this frame culls instances first
  bool bounds_due =
      false;           // this frame measures the meshes' spheres, before its first instance pass
  u32 mesh_count = 0;  // this frame's
  u32 instance_count = 0;  // this frame's
  gfx::RgBuffer rg_items, rg_args, rg_bounds;
  // **The retest** (R188 stage 2, `renderer.cull.retest`): a list a view — a u32 count, a pad
  // word, `retest_capacity` u32 ids — and the folded dispatch of its count, 64 ids a workgroup.
  gfx::BufferResource retest;
  gfx::BufferResource retest_args;
  u32 retest_capacity = 0;
  bool retest_on = false;  // this frame: occlusion's two passes, and the switch on
  gfx::RgBuffer rg_retest, rg_retest_args;
  // **The census** (R188 stage 0, `renderer.cull.census`): a host-visible buffer a frame slot that
  // each group's copy fills — a run's items header and node items header, 16 bytes a run, then a
  // view's retest count — read back when the slot comes round again and summed into `totals`.
  struct CensusFrame {
    bool recorded = false;
    bool nodes = false;
    bool retest = false;
    u32 runs = 0;
    u32 views = 0;
    u32 instance_count = 0;
    u32 node_count = 0;
    u64 ran = 0;  // a bit a run whose counts the copy took (runs past 64 are not counted)
  };
  bool census_on = false;  // this frame
  u32 census_slot = 0;
  Vector<gfx::BufferResource> census;
  Vector<CensusFrame> census_frames;
  SceneRenderer::CullCensus totals;
  gfx::RgBuffer rg_census;
  // `renderer.cull.kept_unlisted` at `on` (R435): the camera runs carry `k_cull_kept_unlisted`.
  bool kept_unlisted = false;
  // The renderer's, bound once (`bind`): they outlive every frame.
  const gfx::ComputePipeline* instances_pipeline = nullptr;
  const gfx::ComputePipeline* fold_pipeline = nullptr;
  const gfx::ComputePipeline* bounds_pipeline = nullptr;
  const gfx::DeviceCaps* caps = nullptr;
  gfx::GpuTimer* timer = nullptr;
  // **Nodes before instances** (R188 stage 1, `renderer.cull.nodes`; src/cull_nodes.h): when
  // active, each instance pass is the node pass, its fold and the instance pass over the surviving
  // nodes' slots.
  CullNodes nodes;

  void bind(const gfx::ComputePipeline& instances, const gfx::ComputePipeline& fold,
            const gfx::ComputePipeline& mesh_bounds, const gfx::DeviceCaps& device_caps,
            gfx::GpuTimer& gpu_timer) noexcept {
    instances_pipeline = &instances;
    fold_pipeline = &fold;
    bounds_pipeline = &mesh_bounds;
    caps = &device_caps;
    timer = &gpu_timer;
  }
  void bind_nodes(const gfx::ComputePipeline& node_pass, const gfx::ComputePipeline& node_instances,
                  const gfx::ComputePipeline& measure, const gfx::ComputePipeline& guard) noexcept {
    nodes.nodes_pipeline = &node_pass;
    nodes.instances_pipeline = &node_instances;
    nodes.measure_pipeline = &measure;
    nodes.guard_pipeline = &guard;
  }
  // After `prepare`: the nodes for this frame, when the instance pass is on and `want` (src/
  // cull_nodes.h), then the retest lists (sized by the nodes when they are on) and the census: the
  // frame slot's last census is summed before this frame's is laid out. `bounds_due` is read before
  // the first instance pass clears it.
  bool prepare_nodes(const gfx::Device& device, gfx::FrameContext& frames, bool want,
                     const GpuScene& scene, const GpuScene::TableUpdate& tables,
                     const GpuScene::RecordUpdate& records, u32 frame_slot, bool guard,
                     std::string* error);
  // Sizes the buffers for a frame of `view_count` views' two runs each and `cascade_runs` runs
  // behind them (in the order of the frame's parameter blocks) over `instance_count` instances,
  // `pair_count` pairs and the mesh table, `meshes` its address and `table_bytes` its size — every
  // `gfx::MeshDesc` in it is a mesh an instance may name, the scene's, a ring's or the room's slots
  // and a dynamic scene's null mesh alike — and `meshes_written` whether this frame writes it.
  // `retest_wanted`: the frame draws occlusion's two passes and the second may read the first's
  // list. Off (`want` false, or more meshes than a row of a folded dispatch) leaves every run the
  // pass over pairs. A buffer outgrown goes to `frames`, to be freed when the frames in flight are
  // done.
  bool prepare(const gfx::Device& device, gfx::FrameContext& frames, bool want, u32 view_count,
               u32 cascade_runs, bool retest_wanted, u32 instances_now, u32 pair_count,
               u64 table_bytes, u64 meshes, bool meshes_written, std::string* error);
  // Run `run`'s fields of its block: the items, their arguments, the spheres, the census flag and
  // a camera run's retest list; 0 when off.
  void fill(gfx::CullParams& params, u32 run) const noexcept;
  // The frame's buffers in the graph and their count words zeroed, before any pass that names them.
  void import_and_reset(gfx::RenderGraph& graph);
  // Before a cull pass: the meshes' spheres if the frame measures them and has not yet, the
  // instance pass of `count` runs, `first_run` on and `run_stride` apart, whose blocks are
  // `sizeof(gfx::CullParams)` apart from `params` on, and the fold of their counts into their
  // dispatches, timed in `zones`; then, with the census, the copy of their counts. `role` is the
  // group's part in the retest (a camera's two occlusion blocks are a view's runs in order, one
  // group each). `read_tables` is a callable `(gfx::PassBuilder&)` declaring the reads of the
  // instance, mesh and cluster tables a frame may write; `hiz`, when valid, the Hi-Z the runs test
  // against.
  template <class ReadTables>
  void add_instance_pass(gfx::RenderGraph& graph, const CullZones& zones, CullRetest role,
                         u64 params, u32 first_run, u32 run_stride, u32 count, gfx::RgBuffer hiz,
                         ReadTables& read_tables);
  // With nodes: the frame's measure and guard if not yet recorded, then the node pass of the same
  // runs, its fold and the instance pass over the survivors' slots (R188 stage 1).
  template <class ReadTables>
  void add_node_passes(gfx::RenderGraph& graph, const CullZones& zones, CullRetest role, u64 params,
                       u32 first_run, u32 run_stride, u32 count, gfx::RgBuffer hiz,
                       ReadTables& read_tables);
  // A cull pass's reads of the items and their dispatch.
  void declare_items(gfx::PassBuilder& b) const {
    if (!active) return;
    b.read(rg_items, gfx::Access::ComputeRead);
    b.read(rg_args, gfx::Access::IndirectRead);
  }
  // Where run `run`'s count and items start.
  u64 run_items(u32 run) const noexcept {
    return items.address + u64{run} * (u64{capacity} + 1u) * 8u;
  }
  // The bytes from one view's retest list to the next.
  u64 retest_stride() const noexcept { return ((u64{retest_capacity} + 2u) * 4u + 15u) & ~u64{15}; }
  // In a cull pass's body: run `run`'s pair pass, indirect.
  void dispatch_items(gfx::CommandList cb, u32 run) const noexcept {
    cb.dispatch_indirect(args.buffer, u64{run} * 16u);
  }
  // The retest is this group's to write or read this frame.
  bool retests(CullRetest role) const noexcept { return retest_on && role != CullRetest::none; }
  // In a pass body: the census copy of `count` runs from `first_run` on, `run_stride` apart, and
  // with `lists` the views' retest counts.
  void record_census_copy(gfx::CommandList cb, u32 first_run, u32 run_stride, u32 count,
                          bool lists) const noexcept;
  void destroy(const gfx::Device& device) noexcept;
};

void record_cull_fold(gfx::CommandList cb, const gfx::ComputePipeline& fold, u64 counts, u64 args,
                      u32 count_stride, u32 args_stride, u32 n, u32 group_shift = 0) noexcept;

template <class ReadTables>
void CullInstances::add_instance_pass(gfx::RenderGraph& graph, const CullZones& zones,
                                      CullRetest role, u64 params, u32 first_run, u32 run_stride,
                                      u32 count, gfx::RgBuffer hiz, ReadTables& read_tables) {
  if (!active || count == 0) return;
  if (bounds_due) {
    bounds_due = false;
    const u64 block = params + sizeof(gfx::CullParams) * first_run;
    graph.add_pass(
        "mesh bounds", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          read_tables(b);
          b.write(rg_bounds, gfx::Access::ComputeWrite);
        },
        [this, block](gfx::CommandList cb, gfx::RenderGraph&) {
          timer->begin(cb, "mesh bounds");
          cb.bind_pipeline(gfx::BindPoint::Compute, bounds_pipeline->pipeline);
          cb.push_constants(bounds_pipeline->layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                            &block);
          cb.dispatch(mesh_count, 1, 1);
          timer->end(cb);
        });
  }
  const bool listed = retests(role);
  if (nodes.active) {
    add_node_passes(graph, zones, role, params, first_run, run_stride, count, hiz, read_tables);
  } else {
    graph.add_pass(
        "cull instances", gfx::PassKind::Compute,
        [&, hiz, listed, role](gfx::PassBuilder& b) {
          read_tables(b);
          b.read(rg_bounds, gfx::Access::ComputeRead);
          if (hiz.valid()) b.read(hiz, gfx::Access::ComputeRead);
          if (listed && role == CullRetest::write) {
            b.write(rg_retest, gfx::Access::ComputeReadWrite);
          } else if (listed) {
            b.read(rg_retest, gfx::Access::ComputeRead);
            b.read(rg_retest_args, gfx::Access::IndirectRead);
          }
          b.write(rg_items, gfx::Access::ComputeReadWrite);
        },
        [this, zones, params, first_run, run_stride, count,
         read_list = listed && role == CullRetest::read](gfx::CommandList cb, gfx::RenderGraph&) {
          timer->begin(cb, zones.instances);
          cb.bind_pipeline(gfx::BindPoint::Compute, instances_pipeline->pipeline);
          const u64 groups =
              (u64{instance_count} + gfx::k_cull_workgroup_size - 1) / gfx::k_cull_workgroup_size;
          for (u32 k = 0; k < count; ++k) {
            const u64 block = params + sizeof(gfx::CullParams) * (first_run + k * run_stride);
            cb.push_constants(instances_pipeline->layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                              &block);
            // R188 stage 2: a second pass that reads its view's list runs a thread a listed id.
            if (read_list)
              cb.dispatch_indirect(retest_args.buffer, u64{k} * 16u);
            else
              gfx::dispatch_folded(cb, groups, *caps);
          }
          timer->end(cb);
        });
  }
  graph.add_pass(
      "cull items fold", gfx::PassKind::Compute,
      [&, listed, role](gfx::PassBuilder& b) {
        b.read(rg_items, gfx::Access::ComputeRead);
        b.write(rg_args, gfx::Access::ComputeWrite);
        if (listed && role == CullRetest::write) {
          b.read(rg_retest, gfx::Access::ComputeRead);
          b.write(rg_retest_args, gfx::Access::ComputeWrite);
        }
      },
      [this, zones, first_run, run_stride, count, fold_list = listed && role == CullRetest::write](
          gfx::CommandList cb, gfx::RenderGraph&) {
        timer->begin(cb, zones.fold);
        record_cull_fold(
            cb, *fold_pipeline, run_items(first_run), args.address + u64{first_run} * 16u,
            static_cast<u32>((u64{capacity} + 1u) * 8u * run_stride), run_stride * 16u, count);
        // The views' lists into the second pass's dispatches, 64 ids a workgroup (R188 stage 2).
        if (fold_list) {
          record_cull_fold(cb, *fold_pipeline, retest.address, retest_args.address,
                           static_cast<u32>(retest_stride()), 16u, count, 6u);
        }
        timer->end(cb);
      });
  if (!census_on) return;
  // The census (R188 stage 0): this group's counts, copied once its passes have written them.
  CensusFrame& frame = census_frames[census_slot];
  for (u32 k = 0; k < count; ++k) {
    const u32 run = first_run + k * run_stride;
    if (run < 64u) frame.ran |= u64{1} << run;
  }
  graph.add_pass(
      "cull census copy", gfx::PassKind::Transfer,
      [&, listed, role](gfx::PassBuilder& b) {
        b.read(rg_items, gfx::Access::TransferRead);
        if (nodes.active) b.read(nodes.rg_items, gfx::Access::TransferRead);
        if (listed && role == CullRetest::write) b.read(rg_retest, gfx::Access::TransferRead);
        b.write(rg_census, gfx::Access::TransferWrite);
      },
      [this, first_run, run_stride, count, lists = listed && role == CullRetest::write](
          gfx::CommandList cb, gfx::RenderGraph&) {
        record_census_copy(cb, first_run, run_stride, count, lists);
      });
}

template <class ReadTables>
void CullInstances::add_node_passes(gfx::RenderGraph& graph, const CullZones& zones,
                                    CullRetest role, u64 params, u32 first_run, u32 run_stride,
                                    u32 count, gfx::RgBuffer hiz, ReadTables& read_tables) {
  const u64 first_block = params + sizeof(gfx::CullParams) * first_run;
  const bool listed = retests(role);
  // The frame's measure, after its table copies and its meshes' spheres (both declared reads), and
  // before any node pass reads the table.
  if (nodes.measure_due) {
    nodes.measure_due = false;
    graph.add_pass(
        "cull node measure", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          read_tables(b);
          b.read(rg_bounds, gfx::Access::ComputeRead);
          b.read(nodes.rg_list, gfx::Access::ComputeRead);
          b.write(nodes.rg_table, gfx::Access::ComputeWrite);
        },
        [this, zones, first_block](gfx::CommandList cb, gfx::RenderGraph&) {
          timer->begin(cb, zones.measure);
          cb.bind_pipeline(gfx::BindPoint::Compute, nodes.measure_pipeline->pipeline);
          cb.push_constants(nodes.measure_pipeline->layout, gfx::ShaderStage::Compute, 0,
                            sizeof(u64), &first_block);
          gfx::dispatch_folded(cb, nodes.list_count, *caps);
          timer->end(cb);
        });
  }
  // The guard, once a frame, untimed: it is the debug builds' and the tests'.
  if (nodes.guard_due) {
    nodes.guard_due = false;
    graph.add_pass(
        "cull node guard", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          read_tables(b);
          b.read(rg_bounds, gfx::Access::ComputeRead);
          b.read(nodes.rg_table, gfx::Access::ComputeRead);
          b.write(nodes.rg_guard, gfx::Access::ComputeReadWrite);
        },
        [this, first_block](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Compute, nodes.guard_pipeline->pipeline);
          cb.push_constants(nodes.guard_pipeline->layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                            &first_block);
          gfx::dispatch_folded(cb, nodes.node_count, *caps);
        });
  }
  graph.add_pass(
      "cull nodes", gfx::PassKind::Compute,
      [&, hiz, listed, role](gfx::PassBuilder& b) {
        read_tables(b);
        b.read(nodes.rg_table, gfx::Access::ComputeRead);
        if (hiz.valid()) b.read(hiz, gfx::Access::ComputeRead);
        // R188 stage 2: the first pass lists its nodes, the second reads them.
        if (listed && role == CullRetest::write) {
          b.write(rg_retest, gfx::Access::ComputeReadWrite);
        } else if (listed) {
          b.read(rg_retest, gfx::Access::ComputeRead);
          b.read(rg_retest_args, gfx::Access::IndirectRead);
        }
        b.write(nodes.rg_items, gfx::Access::ComputeReadWrite);
      },
      [this, zones, params, first_run, run_stride, count,
       read_list = listed && role == CullRetest::read](gfx::CommandList cb, gfx::RenderGraph&) {
        timer->begin(cb, zones.nodes);
        cb.bind_pipeline(gfx::BindPoint::Compute, nodes.nodes_pipeline->pipeline);
        const u64 groups =
            (u64{nodes.node_count} + gfx::k_cull_workgroup_size - 1) / gfx::k_cull_workgroup_size;
        for (u32 k = 0; k < count; ++k) {
          const u64 block = params + sizeof(gfx::CullParams) * (first_run + k * run_stride);
          cb.push_constants(nodes.nodes_pipeline->layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                            &block);
          if (read_list)
            cb.dispatch_indirect(retest_args.buffer, u64{k} * 16u);
          else
            gfx::dispatch_folded(cb, groups, *caps);
        }
        timer->end(cb);
      });
  graph.add_pass(
      "cull nodes fold", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        b.read(nodes.rg_items, gfx::Access::ComputeRead);
        b.write(nodes.rg_args, gfx::Access::ComputeWrite);
      },
      [this, zones, first_run, run_stride, count](gfx::CommandList cb, gfx::RenderGraph&) {
        timer->begin(cb, zones.nodes);
        record_cull_fold(cb, *fold_pipeline, nodes.run_items(first_run),
                         nodes.args.address + u64{first_run} * 16u,
                         static_cast<u32>(nodes.run_stride() * run_stride), run_stride * 16u,
                         count);
        timer->end(cb);
      });
  graph.add_pass(
      "cull node instances", gfx::PassKind::Compute,
      [&, hiz](gfx::PassBuilder& b) {
        read_tables(b);
        b.read(rg_bounds, gfx::Access::ComputeRead);
        b.read(nodes.rg_table, gfx::Access::ComputeRead);
        b.read(nodes.rg_args, gfx::Access::IndirectRead);
        if (hiz.valid()) b.read(hiz, gfx::Access::ComputeRead);
        // The census adds the slots it tested to the node items' pad words (R188 stage 0).
        b.write(nodes.rg_items, gfx::Access::ComputeReadWrite);
        b.write(rg_items, gfx::Access::ComputeReadWrite);
      },
      [this, zones, params, first_run, run_stride, count](gfx::CommandList cb, gfx::RenderGraph&) {
        timer->begin(cb, zones.instances);
        cb.bind_pipeline(gfx::BindPoint::Compute, nodes.instances_pipeline->pipeline);
        for (u32 k = 0; k < count; ++k) {
          const u32 run = first_run + k * run_stride;
          const u64 block = params + sizeof(gfx::CullParams) * run;
          cb.push_constants(nodes.instances_pipeline->layout, gfx::ShaderStage::Compute, 0,
                            sizeof(u64), &block);
          cb.dispatch_indirect(nodes.args.buffer, u64{run} * 16u);
        }
        timer->end(cb);
      });
}

}  // namespace engine::renderer
