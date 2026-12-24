// A reflection's far field (reflect_far.h; docs/experiments/reflection-reach.md, "The far field";
// roadmap R260): the tunables, the cut, and the build at load.

#include <core/log/log.h>
#include <core/profiling/startup_trace.h>  // stages only: timing, never logic
#include <domain/gfx/cluster_cull.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/reflect_far.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <renderer_log.h>

namespace engine::renderer {

namespace {

tunables::Int far_on{
    "renderer.reflect.far", 0, 0, 1,
    "A smooth surface's reflection ray that meets nothing of the frame's structures inside the "
    "eye's shell goes on against a far field: every rigid instance of a scene read whole at one "
    "coarse cut, built once at the load (0 off, the default: nothing built or kept; 1 on from the "
    "next load; set to 0 while running, the frame stops reading it but what was built stays "
    "resident until the next load) (docs/experiments/reflection-reach.md, The far field; R260)"};
tunables::Float far_reach_m{
    "renderer.reflect.far_reach_m", 4000.0, 0.0, 4000.0,
    "How far along a reflection's ray from its pane the far field answers, metres (4000: the "
    "reflection ray's own reach; R260)"};
tunables::Float far_error_m{
    "renderer.reflect.far_error_m", 0.1, 0.0, 100.0,
    "How coarse a thing a reflection may show past the eye's shell: the far field's cut is every "
    "cluster whose mesh-space error is at most this many metres and whose parent's is over it (0: "
    "the finest level), read at the load (R260)"};
tunables::Int far_mib{
    "renderer.reflect.far_mib", 256, 0, 4096,
    "A ceiling, MiB, on the far field's cut alone, estimated at 1.6 KB a cluster before the build; "
    "past it the meshes whose largest instance is smallest are left out first (0: no ceiling), "
    "read at the load. It does not bound the top level and its records (sized by every instance "
    "slot), the build's transient peak, or the packed size the build reports, and it is outside "
    "renderer.rt.budget_mib: the built line logs each (R260; R276)"};
tunables::Int far_sun{
    "renderer.reflect.far_sun", 1, 0, 1,
    "Whether a reflected hit in the far field takes its sun ray against the far field (1, its "
    "coarse neighbours shadow it) or is lit as if nothing stood beside it (0) (R260)"};
tunables::Int far_keep{
    "renderer.reflect.far_keep", 0, 0, 1,
    "Whether the far field's top level is kept from frame to frame while the eye stays in its 64 m "
    "cell and no instance it holds is written (1), or built every frame (0, the default until a "
    "card has shown that the two draw the same picture: the same structure from the same origin). "
    "Read by a frame, and only with a far field built (R276)"};

constexpr gfx::BufferUsage k_far_address =
    gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
constexpr gfx::BufferUsage k_far_records = k_far_address | gfx::BufferUsage::AccelerationBuildInput;

}  // namespace

ReflectFarSettings reflect_far_settings() noexcept {
  ReflectFarSettings s;
  s.on = far_on.get() != 0;
  s.reach_m = static_cast<f32>(far_reach_m.get());
  s.error_m = static_cast<f32>(far_error_m.get());
  s.mib = static_cast<u32>(far_mib.get());
  s.sun = far_sun.get() != 0;
  s.keep = far_keep.get() != 0;
  return s;
}

void reflect_far_cut(const geometry::ClusterLodMesh& lod, u32 first, u32 count, f32 error_m,
                     Vector<u32>& out) {
  for (u32 i = 0; i < count; ++i) {
    const u32 c = first + i;
    if (c >= lod.lod.size()) break;
    const geometry::ClusterLodDesc& d = lod.lod[c];
    if (d.own_error <= error_m && d.parent_error > error_m) out.push_back(c);
  }
}

gfx::TlasReferenceParams reflect_far_references(const ReflectFar& far, u64 instances,
                                                const gfx::FrameEye& eye) noexcept {
  gfx::TlasReferenceParams p{};
  p.addresses = far.addresses.address;
  p.records = far.records.address;
  p.count = far.record_count;
  p.instances = instances;
  p.eye = reflect_far_origin(eye);
  return p;
}

void set_reflect_far(gfx::ResolveParams& resolve, const ReflectFar& far, f32 shell_m) noexcept {
  const ReflectFarSettings settings = reflect_far_settings();
  resolve.shadow_flags |= gfx::k_shadow_surface_far;
  resolve.far_word =
      (far.tlas_slot & gfx::k_far_word_slot) | (settings.sun ? gfx::k_far_word_sun : 0u);
  resolve.far_from_m = shell_m;
  resolve.far_reach_m = settings.reach_m;
  resolve.far_self_m = reflect_far_self_m(far.error_m);
}

ReflectFarHandles add_reflect_far_passes(gfx::RenderGraph& graph, gfx::GpuTimer& timer,
                                         ReflectFar& far, const gfx::ComputePipeline& refs,
                                         const gfx::TlasReferenceParams& params,
                                         ReflectFarReadScene read_scene, void* user) {
  // Imported as the frame's own chain imports its buffers: every frame in flight shares them.
  const auto import = [&graph](const char* name, const gfx::BufferResource& buffer) {
    return graph.import_buffer(name, buffer,
                               gfx::PipelineStage::AccelerationBuild |
                                   gfx::PipelineStage::ComputeShader |
                                   gfx::PipelineStage::FragmentShader,
                               gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
  };
  ReflectFarHandles out;
  out.tlas = import("far tlas", far.tlas.buffer);
  out.blas = import("far blas", far.blas.data);
  out.clas = import("far clas", far.clas.data);
  // **An ordinary frame ends here** (R276): the structure that stands was built from this eye's
  // cell over records that have not changed, and the resolve traces it.
  if (!reflect_far_rebuild(far.top, params.eye.cell, reflect_far_settings().keep)) return out;
  const gfx::RgBuffer records = import("far tlas instances", far.records);
  const gfx::RgBuffer addresses = import("far blas references", far.addresses);
  const gfx::RgBuffer scratch = import("far scratch", far.scratch);
  gfx::GpuTimer* const clock = &timer;
  ReflectFar* const building = &far;
  const Vec3i cell = params.eye.cell;
  const gfx::ComputePipeline* const pipeline = &refs;
  // **The far field's top level**: its records' transforms from the corner of this eye's cell and
  // their references from the load's table (tlas_references.slang, the frame's own pass over
  // another block), then the build. Nothing below it is ever built again.
  graph.add_pass(
      "far tlas instances", gfx::PassKind::Compute,
      [read_scene, user, addresses, records](gfx::PassBuilder& b) {
        read_scene(user, b);
        b.read(addresses, gfx::Access::ComputeRead);
        b.write(records, gfx::Access::ComputeReadWrite);  // reads its mask word
      },
      [clock, pipeline, params](gfx::CommandList cb, gfx::RenderGraph&) {
        clock->begin(cb, "far tlas instances");
        cb.bind_pipeline(gfx::BindPoint::Compute, pipeline->pipeline);
        cb.push_constants(pipeline->layout, gfx::ShaderStage::Compute, 0,
                          sizeof(gfx::TlasReferenceParams), &params);
        cb.dispatch(
            (params.count + gfx::k_tlas_references_workgroup - 1) / gfx::k_tlas_references_workgroup,
            1, 1);
        clock->end(cb);
      });
  const ReflectFarHandles handles = out;
  graph.add_pass(
      "far tlas", gfx::PassKind::Compute,
      [handles, records, scratch](gfx::PassBuilder& b) {
        b.read(handles.blas, gfx::Access::AccelerationBuildRead);
        b.read(records, gfx::Access::AccelerationBuildRead);
        b.write(handles.tlas, gfx::Access::AccelerationBuildWrite);
        b.write(scratch, gfx::Access::AccelerationBuildWrite);
      },
      [clock, building, cell](gfx::CommandList cb, gfx::RenderGraph&) {
        clock->begin(cb, "far tlas");
        gfx::build_tlas(cb, building->tlas, building->records.address, building->record_count,
                        gfx::k_build_fast_trace, building->scratch);
        clock->end(cb);
        // Said where the build is recorded and not where the pass is declared, so `builds` counts
        // builds: a graph that fails to compile runs no body. That frame is refused, and
        // `ReflectFarTop::forget` drops whatever stood.
        building->top.built(cell);
      });
  return out;
}

void GpuScene::destroy_reflect_far() noexcept {
  if (device_ == nullptr) return;
  const gfx::Device& device = *device_;
  if (reflect_far_.tlas_slot != gfx::BindlessSet::k_invalid_slot) {
    bindless_.release_acceleration_structure(reflect_far_.tlas_slot, 0);
  }
  gfx::destroy_acceleration_structure(device, reflect_far_.tlas);
  gfx::destroy_cluster_set(device, reflect_far_.clas);
  gfx::destroy_cluster_blas_set(device, reflect_far_.blas);
  gfx::destroy_buffer(device, reflect_far_.records);
  gfx::destroy_buffer(device, reflect_far_.addresses);
  gfx::destroy_buffer(device, reflect_far_.scratch);
  reflect_far_ = ReflectFar{};
}

// **The far field at load** (reflect_far.h). Only a scene read whole with a material that may
// reflect, the switch on, cluster structures and 24-bit geometry indices: anything else builds
// nothing and keeps nothing. The instances are the prefix's (a scene whose instances come and go
// keeps its tail out: a tail slot's mesh changes), rigid, traced, and no static form.
bool GpuScene::build_reflect_far(std::string* error) {
  destroy_reflect_far();
  const ReflectFarSettings settings = reflect_far_settings();
  if (!settings.on) return true;
  // **Every refusal says why** in one line, so a walk with the switch on and no far field tells a
  // streamed world from a device or a setting (reflection-reach.md, "The far field").
  const auto refuse = [](const char* reason) {
    ENGINE_LOG_INFO(log_renderer, "reflection far field not built", log::field("reason", reason));
    return true;
  };
  if (!ray_tracing_) return refuse("the scene is not ray traced");
  if (streamed_) return refuse("a streamed scene");
  if (rt_limits_.instantiate) return refuse("cluster templates (renderer.rt.templates)");
  if (!has_reflective_materials_) return refuse("no material that may reflect");
  if (!bindless_.has_acceleration_structures()) {
    return refuse("no acceleration structures in the bindless set");
  }
  const gfx::Device& device = *device_;
  gfx::ClusterAsProperties props;
  if (!gfx::cluster_as_properties(device, props)) return refuse("no cluster structures");
  if (props.max_geometry_index < 0xffffffu) {
    return refuse("geometry indices under 24 bits");  // a far hit's name needs bit 23
  }
  ENGINE_STARTUP_STAGE("reflection far field");
  const auto started = std::chrono::steady_clock::now();
  const SceneData& data = *data_;
  const geometry::ClusterLodMesh& lod = data.lod;
  const u32 mesh_count = static_cast<u32>(data.parts.size());
  const u32 slot_count = static_cast<u32>(
      dynamic_ ? std::min<u64>(static_instances_, instance_table_.size()) : instance_table_.size());
  // Which instances the far field may hold, and each mesh's largest instance (its spheres' bound in
  // mesh space times the instance's largest scale): what the ceiling leaves out first.
  const auto held = [&](const gfx::InstanceDesc& in) {
    return in.deform == gfx::k_invalid_deform && in.mesh < mesh_count &&
           (in.flags & (gfx::k_instance_static_rt | gfx::k_instance_untraced)) == 0;
  };
  Vector<f32> largest(mesh_count, 0.0f);
  for (u32 i = 0; i < slot_count; ++i) {
    const gfx::InstanceDesc& in = instance_table_[i];
    if (held(in)) largest[in.mesh] = std::max(largest[in.mesh], std::max(in.scale_max, 1e-6f));
  }
  // The cut of every mesh an instance may hold.
  Vector<u32> cut;
  Vector<u32> cut_first(mesh_count, 0u);
  Vector<u32> cut_count(mesh_count, 0u);
  u32 too_large = 0;
  for (u32 m = 0; m < mesh_count; ++m) {
    if (!(largest[m] > 0.0f)) continue;
    const geometry::ClusterMeshPart& part = data.parts[m];
    if (part.cluster_count > gfx::k_cluster_cache_max_clusters) {
      ++too_large;
      continue;
    }
    cut_first[m] = static_cast<u32>(cut.size());
    reflect_far_cut(lod, part.first_cluster, part.cluster_count, settings.error_m, cut);
    cut_count[m] = static_cast<u32>(cut.size()) - cut_first[m];
    // The extent: half the diagonal of the box round the cut's spheres, times the largest scale.
    f32 lo[3] = {1e30f, 1e30f, 1e30f};
    f32 hi[3] = {-1e30f, -1e30f, -1e30f};
    for (u32 k = cut_first[m]; k < cut_first[m] + cut_count[m]; ++k) {
      const Vec4 s = lod.lod[cut[k]].own;
      const f32 c[3] = {s.x, s.y, s.z};
      for (u32 a = 0; a < 3; ++a) {
        lo[a] = std::min(lo[a], c[a] - s.w);
        hi[a] = std::max(hi[a], c[a] + s.w);
      }
    }
    f32 d2 = 0.0f;
    for (u32 a = 0; a < 3; ++a)
      d2 += (hi[a] - lo[a]) * (hi[a] - lo[a]);
    largest[m] = cut_count[m] > 0 ? 0.5f * std::sqrt(d2) * largest[m] : 0.0f;
  }
  // **The ceiling**: the meshes by their largest instance, largest first, while the estimate fits.
  Vector<u32> order;
  for (u32 m = 0; m < mesh_count; ++m) {
    if (cut_count[m] > 0) order.push_back(m);
  }
  std::sort(order.begin(), order.end(), [&](u32 a, u32 b) {
    return largest[a] != largest[b] ? largest[a] > largest[b] : a < b;
  });
  Vector<u32> far_of_mesh(mesh_count, ~0u);
  u64 estimate = 0;
  const u64 ceiling = u64{settings.mib} << 20;
  u32 far_count = 0;
  u32 cut_clusters = 0;
  u32 most_per_mesh = 0;
  u32 most_clusters = 0;
  u32 left_out = 0;
  u32 source_clusters = 0;
  for (const u32 m : order) {
    const u64 bytes = u64{cut_count[m]} * k_reflect_far_cluster_estimate;
    if (settings.mib != 0 && estimate + bytes > ceiling) {
      ++left_out;
      continue;
    }
    estimate += bytes;
    far_of_mesh[m] = far_count++;
    cut_clusters += cut_count[m];
    most_per_mesh = std::max(most_per_mesh, cut_count[m]);
    most_clusters = std::max(most_clusters, data.parts[m].cluster_count);
    source_clusters += data.parts[m].leaf_cluster_count;
  }
  if (far_count == 0) {
    ENGINE_LOG_INFO(log_renderer, "reflection far field not built",
                    log::field("reason", "no rigid mesh fits (the ceiling, or a mesh too large)"),
                    log::field("meshes_left_out", left_out), log::field("meshes_too_large", too_large),
                    log::field("ceiling_mib", settings.mib));
    return true;
  }
  // The far meshes in mesh order, so a structure's place is a function of the scene.
  Vector<u32> far_meshes;
  {
    u32 next = 0;
    for (u32 m = 0; m < mesh_count; ++m) {
      if (far_of_mesh[m] == ~0u) continue;
      far_of_mesh[m] = next++;
      far_meshes.push_back(m);
    }
  }
  // One cluster structure a cluster of the cut, named as a cached structure is: its index within
  // its mesh with bit 23, so a far hit decodes through `hit_visible_entry` to its pair, and opaque
  // but where its material is alpha-tested.
  Vector<gfx::ClusterBuildInput> inputs;
  inputs.reserve(cut_clusters);
  Vector<u32> first_of_far;
  for (const u32 m : far_meshes) {
    const geometry::ClusterMeshPart& part = data.parts[m];
    first_of_far.push_back(static_cast<u32>(inputs.size()));
    for (u32 k = cut_first[m]; k < cut_first[m] + cut_count[m]; ++k) {
      const u32 c = cut[k];
      const geometry::ClusterDesc& desc = lod.mesh.clusters[c];
      gfx::ClusterBuildInput in;
      in.cluster_id = (c - part.first_cluster) | gfx::k_cluster_cache_geometry;
      in.triangle_count = desc.triangle_count;
      in.vertex_count = desc.vertex_count;
      in.vertices = vertices.address + u64{desc.vertex_offset} * sizeof(Vec3);
      in.indices = indices8.address + u64{desc.triangle_offset} * 3;
      in.opaque = !(c < reflect_far_masked_.size() && reflect_far_masked_[c] != 0);
      inputs.push_back(in);
    }
  }
  gfx::ClusterSetLimits limits = rt_limits_;
  limits.max_clusters = cut_clusters;
  limits.max_geometry_index = gfx::k_cluster_cache_geometry | (most_clusters - 1);
  limits.instantiate = false;
  limits.opacity_micromaps = false;
  ReflectFar& far = reflect_far_;
  gfx::BufferResource clas_records;
  gfx::BufferResource far_blas_records;
  gfx::BufferResource build_scratch;
  gfx::BufferResource readback;
  bool ok = gfx::create_buffer(device, gfx::k_cluster_build_record_bytes * cut_clusters,
                               k_far_records, true, clas_records, error) &&
            gfx::create_buffer(device, gfx::k_cluster_blas_record_bytes * far_count, k_far_records,
                               true, far_blas_records, error) &&
            gfx::create_buffer(device, sizeof(u64) * far_count, gfx::BufferUsage::TransferDst, true,
                               readback, error);
  if (ok) {
    gfx::write_cluster_build_records(
        std::span<const gfx::ClusterBuildInput>(inputs.data(), inputs.size()), clas_records.mapped);
    ok = gfx::create_packed_cluster_set(device, limits, clas_records.address, far.clas, error) &&
         gfx::create_cluster_blas_set(device, far_count, cut_clusters, most_per_mesh, far.blas,
                                      error, false) &&
         gfx::create_scratch(device, far.blas.build_scratch_bytes, build_scratch, error);
  }
  if (ok) {
    auto* bytes = static_cast<u8*>(far_blas_records.mapped);
    for (u32 f = 0; f < far_count; ++f) {
      const u32 count = cut_count[far_meshes[f]];
      const u32 stride = sizeof(u64);
      const u64 references = far.clas.addresses.address + u64{first_of_far[f]} * sizeof(u64);
      u8* record = bytes + u64{f} * gfx::k_cluster_blas_record_bytes;
      std::memcpy(record, &count, sizeof(count));
      std::memcpy(record + 4, &stride, sizeof(stride));
      std::memcpy(record + 8, &references, sizeof(references));
    }
    // The build, then its addresses back to the host: the per-instance table the frame's top-level
    // records read is written once, here.
    ok = gfx::submit_immediate(
        device,
        [&](gfx::CommandList cb) {
          gfx::build_cluster_blas_set(cb, far.blas, far_blas_records.address, 0, build_scratch);
          gfx::acceleration_build_barrier(cb, gfx::PipelineStage::AllTransfer,
                                          gfx::MemoryAccess::TransferRead);
          gfx::BufferCopy region;
          region.size = sizeof(u64) * far_count;
          cb.copy_buffer(far.blas.addresses.buffer, readback.buffer, region);
        },
        error);
  }
  // The top level: a record a scene instance, its custom index the instance and its mask 0xff
  // where the far field holds it (0, inactive, where it does not); a frame writes its transform
  // from the corner of the eye's cell and its reference from `addresses` (tlas_references.slang),
  // and builds it: the first, and each that finds it stale (`reflect_far_rebuild`). Which slots it
  // holds is kept as bits, here and once, so that a write of any other never makes it stale.
  u32 held_instances = 0;
  if (ok) {
    ok = gfx::create_buffer(device, gfx::k_instance_record_bytes * slot_count, k_far_records, true,
                            far.records, error) &&
         gfx::create_buffer(device, sizeof(u64) * slot_count, k_far_address, true, far.addresses,
                            error) &&
         gfx::create_tlas(device, slot_count, gfx::k_build_fast_trace, far.tlas, error) &&
         gfx::create_scratch(device, far.tlas.build_scratch_bytes, far.scratch, error);
  }
  if (ok) {
    const auto* built = static_cast<const u64*>(readback.mapped);
    auto* table = static_cast<u64*>(far.addresses.mapped);
    Vector<gfx::TlasInstance> tlas_records(slot_count);
    far.held_slots.resize((slot_count + 31u) / 32u, 0u);
    for (u32 i = 0; i < slot_count; ++i) {
      const gfx::InstanceDesc& in = instance_table_[i];
      const u32 f = held(in) ? far_of_mesh[in.mesh] : ~0u;
      tlas_records[i].custom_index = i;
      tlas_records[i].mask = f != ~0u ? 0xffu : 0u;
      tlas_records[i].blas = 0;
      table[i] = f != ~0u ? built[f] : 0u;
      if (f == ~0u) continue;
      ++held_instances;
      far.held_slots[i >> 5] |= 1u << (i & 31u);
    }
    gfx::write_instances(
        std::span<const gfx::TlasInstance>(tlas_records.data(), tlas_records.size()),
        far.records.mapped);
    far.tlas_slot = bindless_.add_acceleration_structure(far.tlas.handle);
    ok = far.tlas_slot != gfx::BindlessSet::k_invalid_slot;
    if (!ok && error != nullptr) *error = "no bindless slot for the far field's top level";
  }
  const u64 build_transient =
      clas_records.size + far_blas_records.size + build_scratch.size + readback.size;
  gfx::destroy_buffer(device, clas_records);
  gfx::destroy_buffer(device, far_blas_records);
  gfx::destroy_buffer(device, build_scratch);
  gfx::destroy_buffer(device, readback);
  if (!ok) {
    destroy_reflect_far();
    return false;
  }
  far.record_count = slot_count;
  far.instances = held_instances;
  far.meshes = far_count;
  far.meshes_left_out = left_out;
  far.clusters = cut_clusters;
  far.source_clusters = source_clusters;
  far.error_m = settings.error_m;
  // What it holds after the build, by part: the cut's structures as packed, the per-mesh bottom
  // levels, the slot-sized top level with its records, table and scratch. The ceiling bounded only
  // the cut's estimate; the build's transient peak (the records, the bottom levels' scratch, the
  // readback) is freed above and logged beside it.
  const u64 cut_bytes = far.clas.data.size + far.clas.addresses.size + far.clas.sizes.size;
  const u64 blas_bytes = far.blas.data.size + far.blas.addresses.size;
  const u64 top_bytes =
      far.records.size + far.addresses.size + far.tlas.buffer.size + far.scratch.size;
  far.bytes = cut_bytes + blas_bytes + top_bytes;
  const f64 seconds =
      std::chrono::duration<f64>(std::chrono::steady_clock::now() - started).count();
  ENGINE_LOG_INFO(log_renderer, "reflection far field built", log::field("meshes", far_count),
                  log::field("meshes_left_out", left_out),
                  log::field("meshes_too_large", too_large),
                  log::field("instances", held_instances), log::field("slots", slot_count),
                  log::field("clusters", cut_clusters),
                  log::field("source_clusters", source_clusters),
                  log::field("error_m", settings.error_m), log::field("bytes", far.bytes),
                  log::field("cut_bytes", cut_bytes), log::field("blas_bytes", blas_bytes),
                  log::field("top_level_bytes", top_bytes),
                  log::field("estimate_bytes", estimate),
                  log::field("build_transient_bytes", build_transient),
                  log::field("ceiling_mib", settings.mib), log::field("seconds", seconds));
  return true;
}

}  // namespace engine::renderer
