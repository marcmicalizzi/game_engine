// A live grid body's levels fitted to its state, on the card (roadmap W241; live_fit.h has the
// shape of it, systems/water/live_levels.h the rule, live_fit.slang the pass): the plan of each
// body found once at the load, its buffers, the recording, and what the scene renderer asks of it.
// Out of scene_renderer.cpp, so `record_frame` grows by the call alone.

#include <core/base/assert.h>
#include <core/log/log.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/shader_library.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/live_fit.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <renderer_log.h>
#include <shaders/live_fit.spv.h>
#include <string>

namespace engine::renderer {

namespace {

constexpr u32 k_pyramid_group = 16;  // live_fit.slang's groups
constexpr u32 k_transition_group = 64;
constexpr const char* k_zone = "live fit";

// A bound's bits, which name its transition (`water::build_live_level_index`).
struct BoundKey {
  u32 word[5];
};
BoundKey key_of(Vec4 sphere, f32 error) noexcept {
  return BoundKey{{std::bit_cast<u32>(sphere.x), std::bit_cast<u32>(sphere.y),
                   std::bit_cast<u32>(sphere.z), std::bit_cast<u32>(sphere.w),
                   std::bit_cast<u32>(error)}};
}
i32 compare(const BoundKey& a, const BoundKey& b) noexcept {
  for (u32 i = 0; i < 5; ++i)
    if (a.word[i] != b.word[i]) return a.word[i] < b.word[i] ? -1 : 1;
  return 0;
}

// The texels a sphere's heights are read from, `water::live_level_cover` operation for operation:
// the sphere's square grown by a cell a side, clamped to the grid, at the least level whose texel
// is as wide as its longer side, so at most two texels a side.
void cover_of(const gfx::WaterLiveGrid& grid, const LiveFitPlan& plan, Vec4 sphere,
              LiveFitTransition& out) noexcept {
  const auto cell_of = [&grid](f32 v, f32 origin, u32 count, f32 grow) noexcept -> u32 {
    const f32 f = std::floor((v - origin) / grid.cell_m) + grow;
    return static_cast<u32>(std::clamp(f, 0.0f, static_cast<f32>(count - 1)));
  };
  const u32 x0 = cell_of(sphere.x - sphere.w, grid.origin_x, grid.nx, -1.0f);
  const u32 x1 = cell_of(sphere.x + sphere.w, grid.origin_x, grid.nx, 1.0f);
  const u32 z0 = cell_of(sphere.z - sphere.w, grid.origin_z, grid.ny, -1.0f);
  const u32 z1 = cell_of(sphere.z + sphere.w, grid.origin_z, grid.ny, 1.0f);
  const u32 extent = std::max(x1 - x0 + 1, z1 - z0 + 1);
  const u32 top = plan.level_count - 1;
  u32 level = 0;
  while (level < top && (u32{1} << level) < extent)
    ++level;
  const u32 width = (grid.nx + (u32{1} << level) - 1) >> level;
  out.texel = plan.first[level] + (z0 >> level) * width + (x0 >> level);
  out.step_x = (x1 >> level) - (x0 >> level);
  out.step_z = ((z1 >> level) - (z0 >> level)) * width;
}

}  // namespace

bool build_live_fit_plan(const LiveFitSource& source, LiveFitPlan& out, std::string* error) {
  out = LiveFitPlan{};
  const gfx::WaterLiveGrid& grid = source.grid;
  if (grid.nx == 0 || grid.ny == 0 || !(grid.cell_m > 0.0f)) {
    if (error != nullptr) *error = "live fit: the grid has no cells";
    return false;
  }
  // Every index of the plan is a u32; a drawn body holds a few times ten thousand cells.
  if (u64{grid.nx} * u64{grid.ny} > (u64{1} << 28)) {
    if (error != nullptr) *error = "live fit: the grid has more cells than a plan indexes";
    return false;
  }
  for (u32 w = grid.nx, h = grid.ny;; w = (w + 1) / 2, h = (h + 1) / 2) {
    if (out.level_count == k_live_fit_levels_max) {
      if (error != nullptr)
        *error = "live fit: a side of the grid is over " +
                 std::to_string(u32{1} << (k_live_fit_levels_max - 1)) + " cells";
      return false;
    }
    out.first[out.level_count++] = out.texel_count;
    out.texel_count += w * h;
    if (w == 1 && h == 1) break;
  }

  // The clusters by the transition above them, and those a transition made by it: two sorted lists
  // whose equal keys are one transition's two sides.
  const std::span<const geometry::ClusterLodDesc> built = source.built;
  const u32 count = static_cast<u32>(built.size());
  Vector<u32> children;
  Vector<u32> made;
  for (u32 i = 0; i < count; ++i) {
    if (built[i].parent_error < geometry::k_lod_terminal_error) children.push_back(i);
    if (built[i].level != 0 && built[i].own_error < geometry::k_lod_terminal_error)
      made.push_back(i);
  }
  const auto parent_key = [&](u32 c) noexcept {
    return key_of(built[c].parent, built[c].parent_error);
  };
  const auto own_key = [&](u32 c) noexcept { return key_of(built[c].own, built[c].own_error); };
  std::sort(children.begin(), children.end(), [&](u32 a, u32 b) noexcept {
    const i32 order = compare(parent_key(a), parent_key(b));
    return order != 0 ? order < 0 : a < b;
  });
  std::sort(made.begin(), made.end(), [&](u32 a, u32 b) noexcept {
    const i32 order = compare(own_key(a), own_key(b));
    return order != 0 ? order < 0 : a < b;
  });
  struct Run {
    u32 child_first, child_end, made_first, made_end;
    u32 depth;  // the deepest child's level: what the run's order is by
  };
  Vector<Run> runs;
  Vector<u32> made_by(count, ~0u);  // per cluster, the run that made it
  for (u32 c = 0, m = 0; c < children.size() || m < made.size();) {
    // The lesser of the two heads; a run may have one side alone (a table the builder never makes).
    i32 order = 0;
    if (c == children.size()) {
      order = 1;
    } else if (m == made.size()) {
      order = -1;
    } else {
      order = compare(parent_key(children[c]), own_key(made[m]));
    }
    const BoundKey key = order <= 0 ? parent_key(children[c]) : own_key(made[m]);
    Run run{c, c, m, m, 0};
    while (c < children.size() && compare(parent_key(children[c]), key) == 0) {
      run.depth = std::max(run.depth, built[children[c]].level);
      ++c;
    }
    while (m < made.size() && compare(own_key(made[m]), key) == 0)
      made_by[made[m++]] = runs.size();
    run.child_end = c;
    run.made_end = m;
    runs.push_back(run);
  }

  // **Every transition under each**, so the card takes one largest and keeps no order: by the
  // deepest child, as the CPU rule raises them, so a child's own run is always done before.
  Vector<u32> by_depth;
  by_depth.reserve(runs.size());
  for (u32 r = 0; r < runs.size(); ++r)
    by_depth.push_back(r);
  std::stable_sort(by_depth.begin(), by_depth.end(),
                   [&](u32 a, u32 b) noexcept { return runs[a].depth < runs[b].depth; });
  Vector<u32> pool;
  Vector<u32> pool_first(runs.size(), 0u);
  Vector<u32> pool_count(runs.size(), 0u);
  Vector<u32> stamp(runs.size(), ~0u);
  out.transitions.reserve(runs.size());
  for (u32 r = 0; r < runs.size(); ++r) {
    const Run& run = runs[r];
    const bool parent_side = run.child_first != run.child_end;
    const geometry::ClusterLodDesc& named =
        built[parent_side ? children[run.child_first] : made[run.made_first]];
    LiveFitTransition t;
    cover_of(grid, out, parent_side ? named.parent : named.own, t);
    t.error = parent_side ? named.parent_error : named.own_error;
    if (source.finest) t.error = geometry::k_lod_terminal_error;  // over any span
    out.transitions.push_back(t);
  }
  for (const u32 r : by_depth) {
    const u32 first = pool.size();
    stamp[r] = r;
    const auto take = [&](u32 under) {
      if (stamp[under] == r) return;
      stamp[under] = r;
      pool.push_back(under);
    };
    for (u32 k = runs[r].child_first; k < runs[r].child_end; ++k) {
      const u32 c = children[k];
      const u32 own = made_by[c];
      if (own == ~0u) {  // original geometry: its own error is the builder's, 0
        out.transitions[r].error = std::max(out.transitions[r].error, built[c].own_error);
        continue;
      }
      take(own);
      // By index and by value: `take` may move the pool.
      for (u32 j = 0; j < pool_count[own]; ++j) {
        const u32 under = pool[pool_first[own] + j];
        take(under);
      }
    }
    pool_first[r] = first;
    pool_count[r] = pool.size() - first;
  }
  out.refs.reserve(pool.size() + children.size() + made.size());
  for (u32 r = 0; r < runs.size(); ++r) {
    LiveFitTransition& t = out.transitions[r];
    t.first = out.refs.size();
    t.below = pool_count[r];
    t.children = runs[r].child_end - runs[r].child_first;
    t.made = runs[r].made_end - runs[r].made_first;
    for (u32 j = 0; j < pool_count[r]; ++j)
      out.refs.push_back(pool[pool_first[r] + j]);
    for (u32 k = runs[r].child_first; k < runs[r].child_end; ++k)
      out.refs.push_back(source.first_cluster + children[k]);
    for (u32 k = runs[r].made_first; k < runs[r].made_end; ++k)
      out.refs.push_back(source.first_cluster + made[k]);
  }
  return true;
}

void add_live_fit_shader(gfx::ShaderLibrary& shaders) {
  shaders.add_embedded("live_fit", shaders::k_live_fit_spirv, shaders::k_live_fit_spirv_size);
}

bool LiveFitPass::create(const gfx::Device& device, std::span<const LiveFitSource> sources,
                         std::string* error) {
  destroy(device);
  if (sources.empty()) return true;
  Vector<LiveFitTransition> transitions;
  Vector<u32> refs;
  Vector<LiveFitBody> records;
  u32 texels = 0;
  for (const LiveFitSource& source : sources) {
    LiveFitPlan plan;
    if (!build_live_fit_plan(source, plan, error)) {
      destroy(device);
      return false;
    }
    // Offsets for now, in elements of each run; the addresses once the buffers are made.
    LiveFitBody record;
    record.texels = texels;
    record.spans = transitions.size();
    record.transitions = transitions.size();
    record.refs = refs.size();
    record.transition_count = plan.transitions.size();
    record.level_count = plan.level_count;
    std::memcpy(record.first, plan.first, sizeof(record.first));
    texels += plan.texel_count;
    for (const LiveFitTransition& t : plan.transitions)
      transitions.push_back(t);
    for (const u32 r : plan.refs)
      refs.push_back(r);
    bodies_.push_back(Body{source.grid, plan.level_count, plan.transitions.size()});
    records.push_back(record);
  }
  // One element at least of each run, so a table with no transition still names real memory.
  if (transitions.empty()) transitions.push_back(LiveFitTransition{});
  if (refs.empty()) refs.push_back(0u);
  const u64 transition_bytes = u64{transitions.size()} * sizeof(LiveFitTransition);
  const u64 refs_bytes = u64{refs.size()} * sizeof(u32);
  Vector<u8> tables(static_cast<u32>(transition_bytes + refs_bytes), u8{0});
  std::memcpy(tables.data(), transitions.data(), transition_bytes);
  std::memcpy(tables.data() + transition_bytes, refs.data(), refs_bytes);
  const u64 texel_bytes = u64{texels} * 2 * sizeof(f32);
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  if (!gfx::upload_buffer(device, tables.data(), tables.size(), k_usage, tables_, error) ||
      !gfx::create_buffer(device, texel_bytes + u64{transitions.size()} * sizeof(f32), k_usage,
                          false, scratch_, error)) {
    destroy(device);
    return false;
  }
  for (LiveFitBody& record : records) {
    record.texels = scratch_.address + record.texels * 2 * sizeof(f32);
    record.spans = scratch_.address + texel_bytes + record.spans * sizeof(f32);
    record.transitions = tables_.address + record.transitions * sizeof(LiveFitTransition);
    record.refs = tables_.address + transition_bytes + record.refs * sizeof(u32);
  }
  if (!gfx::upload_buffer(device, records.data(), u64{records.size()} * sizeof(LiveFitBody),
                          k_usage, records_, error)) {
    destroy(device);
    return false;
  }
  grids_.resize(bodies_.size());
  ENGINE_LOG_INFO(log_renderer, "live bodies' levels fitted to their state",
                  log::field("bodies", bodies_.size()),
                  log::field("transitions", transitions.size()), log::field("refs", refs.size()),
                  log::field("texels", texels), log::field("bytes", device_bytes()));
  return true;
}

void LiveFitPass::destroy(const gfx::Device& device) noexcept {
  for (gfx::BufferResource* buffer : {&tables_, &records_, &scratch_}) {
    if (buffer->size != 0) gfx::destroy_buffer(device, *buffer);
    *buffer = gfx::BufferResource{};
  }
  bodies_.clear();
  grids_.clear();
  pipelines_ = LiveFitPipelines{};
  timer_ = nullptr;
  lods_ = 0;
}

void LiveFitPass::push(gfx::CommandList commands, const gfx::ComputePipeline& pipeline, u32 body,
                       u32 base_level) const noexcept {
  LiveFitPush block;
  block.body = records_.address + u64{body} * sizeof(LiveFitBody);
  block.grid = grids_[body];
  block.lods = lods_;
  block.base_level = base_level;
  commands.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(block), &block);
}

gfx::RgBuffer LiveFitPass::record(const Frame& frame) {
  if (bodies_.empty()) return frame.table;
  ENGINE_ASSERT(frame.graph != nullptr && frame.lods != nullptr, "live fit: a graph and a table");
  ENGINE_ASSERT(frame.grids.size() == bodies_.size(), "live fit: a grid a body");
  gfx::RenderGraph& graph = *frame.graph;
  for (u32 b = 0; b < bodies_.size(); ++b)
    grids_[b] = frame.grids[b];
  pipelines_ = frame.pipelines;
  timer_ = frame.timer;
  lods_ = frame.lods->address;
  const gfx::RgBuffer table =
      frame.table.valid() ? frame.table : import_lod_table(graph, "scene lods", *frame.lods);
  // One scratch for every frame in flight: written whole before it is read in each, on the one
  // queue, behind the last frame's use of it.
  const gfx::RgBuffer scratch = graph.import_buffer(
      "live fit scratch", scratch_, gfx::PipelineStage::ComputeShader,
      gfx::MemoryAccess::ShaderStorageRead | gfx::MemoryAccess::ShaderStorageWrite);

  // The pyramids, every body's in one pass: level 0 from the state and the four above it, then
  // four more a pass from the last written, until the highest body's one texel.
  u32 levels = 0;
  for (const Body& body : bodies_)
    levels = std::max(levels, body.level_count);
  for (u32 base = 0; base == 0 || base + 1 < levels; base += k_live_fit_levels_a_pass) {
    graph.add_pass(
        "live fit pyramid", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          if (base == 0) {
            for (const gfx::RgBuffer r : frame.reads)
              b.read(r, gfx::Access::ComputeRead);
          }
          b.write(scratch, gfx::Access::ComputeReadWrite);
        },
        [this, base](gfx::CommandList cb, gfx::RenderGraph&) {
          if (base == 0 && timer_ != nullptr) timer_->begin(cb, k_zone);
          cb.bind_pipeline(gfx::BindPoint::Compute, pipelines_.pyramid.pipeline);
          for (u32 b = 0; b < bodies_.size(); ++b) {
            const Body& body = bodies_[b];
            if (base != 0 && base + 1 >= body.level_count) continue;
            push(cb, pipelines_.pyramid, b, base);
            const u32 add = (u32{1} << base) - 1;
            const u32 w = (body.grid.nx + add) >> base;
            const u32 h = (body.grid.ny + add) >> base;
            cb.dispatch((w + k_pyramid_group - 1) / k_pyramid_group,
                        (h + k_pyramid_group - 1) / k_pyramid_group, 1);
          }
        });
  }
  const auto dispatch_transitions = [this](gfx::CommandList cb,
                                           const gfx::ComputePipeline& pipeline) {
    cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
    for (u32 b = 0; b < bodies_.size(); ++b) {
      if (bodies_[b].transition_count == 0) continue;
      push(cb, pipeline, b, 0);
      cb.dispatch((bodies_[b].transition_count + k_transition_group - 1) / k_transition_group, 1,
                  1);
    }
  };
  graph.add_pass(
      "live fit spans", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) { b.write(scratch, gfx::Access::ComputeReadWrite); },
      [this, dispatch_transitions](gfx::CommandList cb, gfx::RenderGraph&) {
        dispatch_transitions(cb, pipelines_.spans);
      });
  graph.add_pass(
      "live fit write", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        b.read(scratch, gfx::Access::ComputeRead);
        b.write(table, gfx::Access::ComputeWrite);
      },
      [this, dispatch_transitions](gfx::CommandList cb, gfx::RenderGraph&) {
        dispatch_transitions(cb, pipelines_.write);
        if (timer_ != nullptr) timer_->end(cb);
      });
  return table;
}

u32 live_fit_bodies(const GpuScene& scene, Vector<LiveFitSource>* sources, Vector<u32>* live) {
  const SceneData& data = scene.data();
  const std::span<const geometry::ClusterLodDesc> table(data.lod.lod.data(), data.lod.lod.size());
  u32 found = 0;
  for (u32 k = 0; k < scene.water_live_count(); ++k) {
    const u32 instance = scene.water_live_instance(k);
    const gfx::WaterLiveGrid* grid = scene.water_live_grid(k);
    ENGINE_VERIFY(grid != nullptr && instance < data.instances.size(),
                  "live fit: a live body has its grid and its instance");
    const u32 mesh = data.instances[instance].mesh;
    // `make_water_live` found the body by this mesh's water, so it has one.
    ENGINE_VERIFY(mesh < data.mesh_info.size() && data.mesh_info[mesh].water.has_value(),
                  "live fit: a live body's mesh has its water");
    if (!data.mesh_info[mesh].water->live_levels) continue;  // built at its finest level
    ENGINE_VERIFY(mesh < data.parts.size(), "live fit: a live body's mesh has its part");
    const geometry::ClusterMeshPart& part = data.parts[mesh];
    ENGINE_VERIFY(u64{part.first_cluster} + part.cluster_count <= table.size(),
                  "live fit: the LOD table holds a live body's slice");
    ++found;
    if (sources != nullptr)
      sources->push_back(LiveFitSource{*grid, table.subspan(part.first_cluster, part.cluster_count),
                                       part.first_cluster});
    if (live != nullptr) live->push_back(k);
  }
  return found;
}

u32 share_live_fit_sources(Vector<LiveFitSource>& sources, Vector<u32>& live) {
  ENGINE_ASSERT(sources.size() == live.size(), "live fit: a live body a source");
  u32 kept = 0;
  u32 shared = 0;
  for (u32 s = 0; s < sources.size(); ++s) {
    u32 at = 0;
    while (at < kept && sources[at].first_cluster != sources[s].first_cluster)
      ++at;
    if (at < kept) {
      shared += sources[at].finest ? 0u : 1u;
      sources[at].finest = true;
      continue;
    }
    if (kept != s) {
      sources[kept] = sources[s];
      live[kept] = live[s];
    }
    ++kept;
  }
  while (sources.size() > kept) {
    sources.pop_back();
    live.pop_back();
  }
  return shared;
}

// The renderer's half: the plans at the load, and a frame's recording.
bool SceneRenderer::create_live_fit(std::string* error) {
  live_fit_of_.clear();
  live_fit_grids_.clear();
  Vector<LiveFitSource> sources;
  if (live_fit_bodies(*scene_, &sources, &live_fit_of_) == 0) return true;
  const u32 shared = share_live_fit_sources(sources, live_fit_of_);
  if (shared != 0) {
    u32 first = 0;  // one of them is marked, or none were counted
    while (!sources[first].finest)
      ++first;
    const SceneData& data = scene_->data();
    const u32 mesh = data.instances[scene_->water_live_instance(live_fit_of_[first])].mesh;
    ENGINE_LOG_WARN(log_renderer, "live bodies that draw one mesh keep their finest level",
                    log::field("meshes", shared), log::field("mesh", mesh),
                    log::field("name", data.mesh_info[mesh].name));
  }
  live_fit_grids_.resize(live_fit_of_.size());
  return live_fit_.create(*device_, {sources.data(), sources.size()}, error);
}

gfx::RgBuffer SceneRenderer::record_live_fit(gfx::RenderGraph& graph, gfx::RgBuffer table) {
  if (live_fit_.body_count() == 0) return table;
  for (u32 b = 0; b < live_fit_of_.size(); ++b)
    live_fit_grids_[b] = scene_->water_live_grid_address(places_.write(), live_fit_of_[b]);
  LiveFitPass::Frame frame;
  frame.graph = &graph;
  frame.timer = &timer_;
  frame.pipelines = {pipelines_.live_fit_pyramid, pipelines_.live_fit_spans,
                     pipelines_.live_fit_write};
  frame.grids = {live_fit_grids_.data(), live_fit_grids_.size()};
  frame.reads = scene_->water_live_reads(&graph);
  frame.lods = &scene_->lods;
  frame.table = table;
  return live_fit_.record(frame);
}

}  // namespace engine::renderer
