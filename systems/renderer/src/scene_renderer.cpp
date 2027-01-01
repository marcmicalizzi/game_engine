#include <core/base/assert.h>
#include <core/containers/small_vector.h>
#include <core/jobs/job_system.h>
#include <core/platform/process.h>
#include <core/platform/thread.h>
#include <core/profiling/frame_capture.h>
#include <core/profiling/startup_trace.h>
#include <core/time/time.h>
#include <domain/geometry/cluster.h>
#include <domain/gfx/canopy.h>
#include <domain/gfx/capture.h>
#include <domain/gfx/dispatch.h>
#include <domain/gfx/display.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/lamp_picture.h>
#include <domain/gfx/light_grid.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/water_swash.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/caster_volume.h>
#include <systems/renderer/crown_priors.h>
#include <systems/renderer/dark_room.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/eye_shell.h>
#include <systems/renderer/gi_preroll.h>
#include <systems/renderer/lamp_picture.h>
#include <systems/renderer/light_reach.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/look.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/standing_water.h>
#include <systems/renderer/surface_reflect.h>
#include <systems/renderer/water_caps.h>
#include <systems/renderer/water_reflect.h>
#include <systems/renderer/water_refract.h>
#include <systems/renderer/wet_surfaces.h>

#include <accumulation_need.h>
#include <accumulation_pass.h>
#include <accumulation_switch.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <cull_instances.h>
#include <edge_filter_pass.h>
#include <exposure_pass.h>
#include <geometry_copies.h>
#include <glare_pass.h>
#include <glossy_frames.h>
#include <memory>
#include <mesh_mover.h>
#include <motion_pass.h>
#include <reconstruction_pass.h>
#include <renderer_log.h>
#include <resolve_classes.h>
#include <scene_decals.h>
#include <shader_reload.h>
#include <shaders/alpha_coverage.spv.h>
#include <shaders/clas_chunks.spv.h>
#include <shaders/clas_records.spv.h>
#include <shaders/clas_records_field_out.spv.h>
#include <shaders/clas_records_trail.spv.h>
#include <shaders/clas_records_trail_field_out.spv.h>
#include <shaders/cluster_cull.spv.h>
#include <shaders/cluster_mesh.spv.h>
#include <shaders/cluster_sw_raster.spv.h>
#include <shaders/cluster_vertex.spv.h>
#include <shaders/cluster_vertex_indexed.spv.h>
#include <shaders/deform.spv.h>
#include <shaders/deform_alloc.spv.h>
#include <shaders/deform_alloc_trail.spv.h>
#include <shaders/deform_trail.spv.h>
#include <shaders/fold_args.spv.h>
#include <shaders/frame_encode.spv.h>
#include <shaders/frame_encode_edges.spv.h>
#include <shaders/frame_encode_look.spv.h>
#include <shaders/frame_encode_look_edges.spv.h>
#include <shaders/gi_split.spv.h>
#include <shaders/gi_split_terrain.spv.h>
#include <shaders/gi_update.spv.h>
#include <shaders/gi_update_terrain.spv.h>
#include <shaders/hiz_build.spv.h>
#include <shaders/motion.spv.h>
#include <shaders/opacity_micromap_bake.spv.h>
#include <shaders/overlay.spv.h>
#include <shaders/pair_expand.spv.h>
#include <shaders/ray_visibility.spv.h>
#include <shaders/resolve_classify.spv.h>
#include <shaders/resolve_classify_water.spv.h>
#include <shaders/resolve_half_sun.spv.h>
#include <shaders/tlas_references.spv.h>
#include <shaders/vertex_expand.spv.h>
#include <shape_import.h>
#include <sun_alternate.h>
#include <texture_feedback.h>
#include <timer_room.h>
#include <white_balance_pass.h>

namespace engine::renderer {

namespace detail {
gfx::Format built_texture_format(const texture::TextureData& t) noexcept;  // gpu_scene.cpp's
}  // namespace detail

namespace {

constexpr u32 k_view_lights = k_frame_lights;  // the warm and cool point lights (lighting.h)
// Per view: three indirect blocks of three u32, then the vertex path's indexed draw's cursor
// and fallback count for each of its two runs (gfx::VertexDrawHeader).
constexpr u32 k_stat_words = 16;
// View 0's words 13 and 14: the frame's appends its runs had no room for, the camera runs' and the
// cascades' (GpuScene::run_drops_offset; W51-5). Every other view leaves them zero.
constexpr u32 k_run_drop_word = 13;
// View 0's word 15: the pixels whose lights' shadow rays stopped at the cap with its bound unmet
// (R213, `gfx::ResolveParams::light_cap_count`), counted behind the visible list's drop counts.
constexpr u32 k_light_cap_word = 15;
u64 light_cap_offset(const GpuScene& scene) noexcept {
  return scene.run_drops_offset() + 2 * sizeof(u32);
}
// The cap on the lights' shadow rays in a view's resolve params (R213; renderer.md): the frame's
// word (`shadow_light_cap_tunable`, read once a frame), the share, and the pixels counted behind
// the visible list's drop counts (`k_light_cap_word`), which the frame zeroes and reads back.
void set_light_cap(gfx::ResolveParams& resolve, u32 word, bool cull,
                   const GpuScene& scene) noexcept {
  resolve.light_cap_rays = word;
  resolve.light_cap_share = shadow_light_cap_share_tunable();
  resolve.light_cap_count = cull ? scene.visible.address + light_cap_offset(scene) : 0;
}
// The grass's own shadows in the resolve, read once a frame: the sun's contact shadow (G249
// candidate c; renderer.sward.contact_*), a length of 0, the default, asking nothing; and the
// canopy's own attenuation (G250; renderer.sward.canopy_lai), whose leaf area of 0, the default,
// writes its words as zeros, which the resolve reads as off (`set_sward_canopy`), read from the
// scene's motion vertex stream; and the vertices' own shade (G245), zeros where the load kept none.
// `areas`: the uploaded table of the meshes' own canopies (G304), 0 for none; `ray_path`: the frame
// traces its picture, so its rays meet the blades inside `renderer.sward.caster_m`.
void set_sward_light(gfx::ResolveParams& resolve, const GpuScene& scene, u64 areas,
                     bool ray_path) noexcept {
  resolve.sward_shade = scene.sward_shade();
  resolve.sward_shade_vertices = scene.sward_shade_vertices();
  const SwardContact contact = sward_contact_tunables();
  resolve.sward_contact_m = contact.length_m;
  resolve.sward_contact_steps = contact.steps;
  resolve.sward_contact_thickness_m = contact.thickness_m;
  resolve.sward_contact_reach_m = contact.reach_m;
  set_sward_canopy(resolve, scene.flora_motion_address(), scene.flora_motion_vertices(), areas,
                   static_cast<u32>(scene.canopy_areas().size()), ray_path);
}
// The deformed-vertex pool's allocation record, copied in behind every view's block: it is one
// record for the frame, not one per view, because the pool's budget is the frame's.
constexpr u32 k_alloc_words = sizeof(gfx::DeformAlloc) / sizeof(u32);
// The ray tracing chain's record count block, behind that: built, wanted, and the instances that
// lost their drawn clusters and their casters to the capacity (gfx::ClusterRecordParams).
constexpr u32 k_rt_words = gfx::k_cluster_record_count_words;
// The resident cluster structure cache's build of the frame's misses: with two slot classes the
// small class's is a build and a zone of its own (renderer.md, "The cache's slots by size"), and
// both are counted here alone (R444). A zone no pass began reads 0, so one class adds nothing.
f64 clas_cache_ms(const gfx::GpuTimer& timer) {
  return timer.ms("clas cache") + timer.ms("clas cache small");
}

// The cache's passes and its build (renderer.md, "The resident cluster structure cache"), all
// inside the chain's milliseconds.
f64 cache_ms(const gfx::GpuTimer& timer) { return timer.ms("cache") + clas_cache_ms(timer); }
// The pass audit's guard check 3 (R186; gfx.md, "Render graph v0"): a full barrier before every
// pass. A test draws a frame with it and without it and holds the two to the same bytes.
tunables::Bool graph_serialize{
    "renderer.graph.serialize", false,
    "Record a full barrier before every render graph pass, so nothing runs beside anything: a "
    "picture that differs with it on has a dependency no pass declared (R186's guard check 3)"};
// **The pass labels** (R219; gfx.md, "Render graph v0"): every render graph
// pass inside a command-buffer label of its name, so a Vulkan capture can split the frame by pass.
tunables::Bool graph_labels{
    "renderer.graph.labels", false,
    "Wrap every render graph pass in a VK_EXT_debug_utils label of its name, for a Vulkan capture "
    "(Nsight Systems' Vulkan trace); nothing where the instance lacks the extension (R219)"};
// **The frame's thread above the machine's other work, when asked** (R228;
// frame-waits-on-the-card.md, "Where the standing frame waits"): on a machine whose cores are busy,
// a frame thread at normal priority waits for a core after its slot wait and again while it
// records, and the card waits with it. The host owns the thread and says (`Desc::frame_priority`);
// named, this overrides it either way, and -1 is the host's.
tunables::Int frame_priority{
    "renderer.frame.priority", -1, -1, 2,
    "Scheduling priority of the thread that begins the renderer's frames: -1 the host's "
    "(SceneRenderer::Desc::frame_priority), 0 the thread's own, 1 above normal, 2 highest "
    "(Windows; elsewhere an unprivileged thread keeps its own)"};
// **A zone a view, or one a pass** (R195; renderer.md, "Per-view statistics, and what the
// milliseconds mean"): every zone's two timestamps are written at ALL_COMMANDS, which was taken to
// hold a pass's views apart on the queue. Off, a pass with more than one view times them as one
// zone, the first view's, so nothing between them can; the frame's buckets keep their meaning and
// `Stats::views` carries the pass's time on view 0. Measured at 11520 x 2160 it changed nothing
// that shows, so it stays on, the comparison for another card or driver.
tunables::Bool timer_view_zones{
    "renderer.timing.view_zones", true,
    "Time each view of a multi-view frame (a surround) in a GPU timer zone of its own; off, a "
    "multi-view pass is one zone, the first view's, and nothing between its views can order them"};
// **Each zone's start, in the frame record** (R285; bench.md, "The read by starts"): off, a frame
// publishes no zones and its record carries none, the frame's thread doing exactly what it did
// before; on, `FrameGpu::zones` names the timer's zones and `frame_record` carries them (three
// lists of integers, the names once a file: R289). Read once, when the renderer is made.
// `gpu-pass-metrics.ps1 record` turns it on.
// **The pools over the deforming entries alone** (R295; docs/experiments/deform-dispatch.md): on,
// the allocator lists the entries it gives a block and the deform and motion pools dispatch a group
// per entry of that list; off, a group per entry of every run, a rigid one's leaving at once. The
// pools' bytes are the same either way (deform_dense_tests.cpp). On by default since R302 (the
// fold past 65,535 groups held in both states; the page has the pairs and what they owe).
tunables::Bool deform_dense{"renderer.deform.dense", true,
                            "Dispatch the deform and motion pools over the entries the allocator "
                            "gave a block (R295); off, over every visible entry, the same bytes"};
tunables::Bool frame_zones{"renderer.frame.zones", false,
                           "Put every GPU timer zone of a frame, with its start from the frame's "
                           "first mark, in the frame record (FrameGpu.zones_ns), for "
                           "tools/gpu-pass-metrics.ps1's read by starts (R285)"};
// **The tail's CPU table grows into room made ahead** (W155; renderer.md, "The tail's CPU table
// grows into room made ahead"): bytes of the next growth's block faulted in a frame, between frames,
// once the table is three quarters full. 0 grows it as the container always did, on the frame.
tunables::Int table_room_kib{
    "renderer.tiles.table_room_kib", 1024, 0, 1 << 20,
    "KiB a frame of the streamed tail's next CPU table block faulted in ahead of its growth, so the "
    "hand-over that passes the table's capacity copies into resident pages; 0 grows it on the frame"};
// The graph's lifetimes as a report (R4 stage 2; gfx.md, "Render graph v0"): every resource of a
// frame's graph with the first and the last pass that declares it, what a transient heap would be
// packed from. Logged once each time the tunable is turned on, so a flight is not a log a frame.
tunables::Bool graph_lifetimes{
    "renderer.graph.lifetimes", false,
    "Log the render graph's resources of the next recorded frame, each with the first and last "
    "pass that uses it and its bytes (R4's lifetimes), once each time this is turned on"};
// Per shadow cascade, behind the chain's block: its indirect block's three words, then the
// vertex path's indexed-draw cursor and fallback count for its region.
constexpr u32 k_shadow_stat_words = 5;
// The smooth surfaces' reflection rays (R71), one word behind the chain's block, in words.
constexpr u64 reflect_stat_word(u32 views) noexcept {
  return u64{k_stat_words} * views + k_alloc_words + k_rt_words;
}
// Where the cascades' blocks start, in words.
constexpr u64 shadow_stat_base(u32 views) noexcept { return reflect_stat_word(views) + 1; }
// Where the sky's sums start, in bytes: behind every cascade's block, on a 16-byte boundary.
constexpr u64 sky_stat_offset(u32 views, u32 cascades) noexcept {
  return (sizeof(u32) * (shadow_stat_base(views) + u64{k_shadow_stat_words} * cascades) + 15) &
         ~u64{15};
}
// Where the world-space cache's counts start (R69 stage 2; `gfx::k_gi_stat_*`), in bytes: behind
// the sky's sums, copied from the cache's header behind its fold.
constexpr u64 gi_stat_offset(u32 views, u32 cascades) noexcept {
  return sky_stat_offset(views, cascades) + ((sizeof(gfx::SkyFrame) + 15) & ~u64{15});
}
// Where a slot's `gfx::SkyParams` is in its resolve buffer: behind the views' blocks, the lights,
// the shadow maps' block and the ground's detail.
constexpr u64 sky_params_offset(u32 views) noexcept {
  return sizeof(gfx::ResolveParams) * views + k_view_lights * sizeof(gfx::ResolveLight) +
         sizeof(gfx::ShadowMapParams) + sizeof(gfx::GroundDetailParams);
}
// Where a slot's light grid is (gfx/light_grid.h; R87): behind the sky's block, on a 16-byte
// boundary, its header and then at most `gfx::k_light_grid_words` words of cells.
constexpr u64 light_grid_offset(u32 views) noexcept {
  return (sky_params_offset(views) + sizeof(gfx::SkyParams) + 15) & ~u64{15};
}
constexpr u64 k_light_grid_room = sizeof(gfx::LightGrid) + u64{gfx::k_light_grid_words} * 4;
// Where a slot's decals are (decals.h; R467): behind the grid, where the buffer has room for them.
// From the lights it is `k_resolve_decals_offset` however many views there are, which is what a
// pipeline is made with; a block added behind the grid goes behind the decals, or moves both.
constexpr u64 decals_offset(u32 views) noexcept {
  return light_grid_offset(views) + k_light_grid_room;
}
static_assert(sizeof(gfx::ResolveParams) % 16 == 0);
static_assert(decals_offset(0) == k_resolve_decals_offset);
static_assert(decals_offset(k_max_views) ==
              sizeof(gfx::ResolveParams) * k_max_views + k_resolve_decals_offset);
// **Where a slot's shadow maps' block is** (`gfx::ShadowMapParams`): behind the views' blocks and
// the lights, as it has always been; and where lamps may have maps (R461) behind the light grid
// and the decals' room (`decal_room`, 0 for a scene with none) instead, because the lamps' block
// has to follow it and the ground's detail follows the first place. With `lamp_maps` 0 it is where
// it was.
constexpr u64 shadow_maps_offset(u32 views, u32 lamp_maps, u64 decal_room) noexcept {
  if (lamp_maps != 0) return (decals_offset(views) + decal_room + 15) & ~u64{15};
  return sizeof(gfx::ResolveParams) * views + k_view_lights * sizeof(gfx::ResolveLight);
}
// The bytes of a slot's resolve buffer before the lamps' pictures (R459): a block put behind the
// others moves this one sum, and the pictures and the buffer's size follow it.
constexpr u64 resolve_block_bytes(u32 views, u32 lamp_maps, u64 decal_room) noexcept {
  if (lamp_maps == 0) return decals_offset(views) + decal_room;
  return shadow_maps_offset(views, lamp_maps, decal_room) + sizeof(gfx::ShadowMapParams) +
         sizeof(gfx::LampMapParams);
}
// Where a slot's lamps' pictures are (gfx/lamp_picture.h; R459): behind every other block, a whole
// number of lights past the light array's head, since a light says where its record is in steps of
// one. The room is a record a lamp, and is there only in a scene whose lamps throw pictures.
constexpr u64 lamp_picture_steps_to(u32 views, u32 lamp_maps, u64 decal_room) noexcept {
  const u64 lights = sizeof(gfx::ResolveParams) * u64{views};
  const u64 behind = resolve_block_bytes(views, lamp_maps, decal_room) - lights;
  return (behind + sizeof(gfx::ResolveLight) - 1) / sizeof(gfx::ResolveLight);
}
constexpr u64 lamp_picture_offset(u32 views, u32 lamp_maps, u64 decal_room) noexcept {
  return sizeof(gfx::ResolveParams) * u64{views} +
         lamp_picture_steps_to(views, lamp_maps, decal_room) * sizeof(gfx::ResolveLight);
}
// The bytes of a slot's resolve buffer with them, and the end behind which the glossy reflections'
// blocks stand where the load made room for those (R456; glossy_frames.h).
constexpr u64 resolve_slot_bytes(u32 views, u32 lamp_maps, u64 decal_room,
                                 bool pictured) noexcept {
  return pictured ? lamp_picture_offset(views, lamp_maps, decal_room) +
                        u64{k_max_lamps} * sizeof(gfx::LampPicture)
                  : resolve_block_bytes(views, lamp_maps, decal_room);
}
// The records start past the grid's last word, past the decals' room (R467) where the scene has any
// and, where lamps may have maps, past their block; the furthest is within what a light's word
// counts. `k_most_decal_room` is `gfx::decal_block_room` of the most boxes a scene holds.
constexpr u64 k_most_decal_room =
    sizeof(gfx::DecalHeader) + u64{gfx::k_max_decals} * sizeof(gfx::DecalBox) +
    sizeof(gfx::LightGrid) + u64{gfx::k_decal_grid_words} * sizeof(u32);
static_assert(lamp_picture_offset(1, 0, 0) >= light_grid_offset(1) + k_light_grid_room);
static_assert(lamp_picture_offset(k_max_views, 0, 0) >=
              light_grid_offset(k_max_views) + k_light_grid_room);
static_assert(lamp_picture_offset(k_max_views, 0, k_most_decal_room) >=
              decals_offset(k_max_views) + k_most_decal_room);
static_assert(lamp_picture_offset(k_max_views, 1, k_most_decal_room) >=
              shadow_maps_offset(k_max_views, 1, k_most_decal_room) +
                  sizeof(gfx::ShadowMapParams) + sizeof(gfx::LampMapParams));
static_assert(lamp_picture_steps_to(k_max_views, 1, k_most_decal_room) + k_max_lamps <=
              gfx::k_lamp_picture_max_steps);
// **Lamps in the maps** (R461; lamp_shadow_maps.h): this frame's maps fit to the last `lamps` of
// `lighting`'s array, and their block written behind `block`, where the caller writes `maps`. With
// the switch off, nothing.
void fit_lamp_maps(const ResolvedSettings& resolved, const FrameLighting& lighting, u32 lamps,
                   LampShadowMaps& fitted, gfx::ShadowMapParams& maps, u8* block, Stats& stats,
                   TransferCounter& transfer) noexcept {
  if (resolved.lamp_maps == 0) return;
  fit_lamp_shadow_maps(std::span<const gfx::ResolveLight>(lighting.lights, lighting.light_count),
                       lighting.light_count - lamps, resolved.lamp_maps, resolved.shadow_cascades,
                       resolved.settings.shadow_map, fitted);
  gfx::LampMapParams params;
  lamp_map_params(fitted, maps, params);
  std::memcpy(block + sizeof(maps), &params, sizeof(params));
  transfer.add(TransferPath::Params, sizeof(params));
  stats.lamp_maps = fitted.count;
  stats.lamp_maps_too_wide = fitted.too_wide;
}
// **Lights by reach** (renderer.md, "Lights by reach"; R87): off, no grid is built and every pixel
// walks the whole light array, which is the same picture; the comparison's other side.
tunables::Bool light_grid_on{
    "renderer.lights.grid", true,
    "Cull the frame's lights by reach: each pixel walks only the lights whose reach covers its "
    "cell of a grid in the frame's space (R87); off, every pixel walks every light, the same "
    "picture"};
// **The lights by reach** (gfx/light_grid.h; renderer.md, "Lights by reach"; R87): builds the
// frame's grid over `lighting`'s array — which of its lights reach each cell — on the CPU into
// `cells`, from the array just written, and copies it behind the slot's sky block, which every
// view's resolve reads beside the lights; returns the bytes from the array to it
// (`gfx::ResolveParams::light_grid`), 0 for no grid.
u32 write_light_grid(const FrameLighting& lighting, Vector<u32>& cells, u8* resolve_bytes,
                     u32 views, u32& grid_cells, u32& grid_refs) noexcept {
  grid_cells = 0;
  grid_refs = 0;
  gfx::LightGrid grid;
  // Only where it culls at the eye, the frame's origin (R214, over R87's mend and R217): a grid
  // that leaves no light out where the eye stands culls little that a pixel near it would skip, so
  // its walk costs more than the whole array's (four fires over a street: 0.04 ms of the resolve at
  // 4K). The whole array then, which is the same picture, and no cell is filled.
  const std::span<const gfx::ResolveLight> lights(lighting.lights, lighting.light_count);
  if (!light_grid_on.get() ||
      !gfx::build_light_grid_at(lights, Vec3{}, std::span<u32>(cells.data(), cells.size()), grid)) {
    return 0;
  }
  const u64 offset = light_grid_offset(views);
  std::memcpy(resolve_bytes + offset, &grid, sizeof(grid));
  std::memcpy(resolve_bytes + offset + sizeof(grid), cells.data(),
              gfx::light_grid_bytes(grid) - sizeof(grid));
  grid_cells = grid.cells;
  grid_refs = grid.refs;
  return static_cast<u32>(offset - sizeof(gfx::ResolveParams) * views);
}
// **What `record_frame` wrote for the card, counted** (R227; renderer.md, "What a frame writes for
// the card and copies back"): the sums that take more than a line, each called behind its write.
// The bone matrices and a skinned scene's deform records.
void count_skin_writes(TransferCounter& transfer, u32 joints, usize records) noexcept {
  transfer.add(TransferPath::Deform,
               u64{joints} * sizeof(anim::JointMatrix) + u64{records} * sizeof(gfx::DeformDesc));
}
// The morph weights the frame wrote (`GpuScene::write_morph_weights`), and the records, none where a
// skinned scene has counted them already.
void count_morph_writes(TransferCounter& transfer, u64 weights, usize records) noexcept {
  transfer.add(TransferPath::Deform,
               weights * sizeof(f32) + u64{records} * sizeof(gfx::DeformDesc));
}
// The light array, and its grid as `write_light_grid` just wrote it, where it wrote one.
void count_light_writes(TransferCounter& transfer, const u8* resolve_bytes, u32 views, u32 lights,
                        bool with_grid) noexcept {
  if (!transfer.on()) return;
  u64 bytes = sizeof(gfx::ResolveLight) * u64{lights};
  if (with_grid) {
    gfx::LightGrid grid;
    std::memcpy(&grid, resolve_bytes + light_grid_offset(views), sizeof(grid));
    bytes += gfx::light_grid_bytes(grid);
  }
  transfer.add(TransferPath::Lights, bytes);
}
// The frame's blocks, each a view's or a cascade's, or one a frame where it has one.
void count_block_writes(TransferCounter& transfer, u32 views, bool ray_path, bool csm, u32 cascades,
                        bool sky, bool ground_detail) noexcept {
  u64 view_bytes = sizeof(gfx::ResolveParams) + 2 * sizeof(gfx::CullParams);
  if (ray_path) view_bytes += sizeof(gfx::RayVisibilityParams);
  u64 bytes = views * view_bytes;
  if (csm) bytes += cascades * sizeof(gfx::CullParams) + sizeof(gfx::ShadowMapParams);
  if (sky) bytes += sizeof(gfx::SkyParams);
  if (ground_detail) bytes += sizeof(gfx::GroundDetailParams);
  transfer.add(TransferPath::Params, bytes);
}
// The copies of one pass into a buffer the CPU reads: records each, and counts them all at its end.
class CountedCopies {
 public:
  CountedCopies(gfx::CommandList cb, gfx::BufferHandle to, TransferCounter& transfer) noexcept
      : cb_(cb), to_(to), transfer_(transfer) {}
  ~CountedCopies() { transfer_.add(TransferPath::Statistics, bytes_); }
  ENGINE_NON_COPYABLE(CountedCopies);
  void operator()(gfx::BufferHandle from, const gfx::BufferCopy& region) {
    cb_.copy_buffer(from, to_, region);
    bytes_ += region.size;
  }

 private:
  gfx::CommandList cb_;
  gfx::BufferHandle to_;
  TransferCounter& transfer_;
  u64 bytes_ = 0;
};
// The depth atlas's format: 32-bit float, because a cascade's depth range is the scene's extent
// along the light — kilometres on the desert overlook — and 16 bits of that is 8 cm.
constexpr gfx::Format k_shadow_format = k_shadow_depth_format;  // scene_pipeline_descs.h

// The sky is `renderer::k_sky` in `lighting.h`, and there are now **three** things that have to
// be the same number rather than two. The resolve pass's clear value and `ResolveParams::sky`,
// because `sky_is_clear` makes the shader discard an empty pixel instead of writing a colour the
// clear already put there — two spellings would make an uncovered pixel take whichever the clear
// said, silently. And the reference path tracer's background, which is quantized on the CPU from
// the same constant (04 §4.8): a third spelling would put a one-byte difference on every empty
// pixel of every comparison, which is a mistake this project has already made once and measured
// (docs/subsystems/renderer.md, "Reference renderer").

// The stand-in sky's flat colour in the target's encoding (E39). `k_sky` is an SDR picture's
// encoded value, cleared into the target as it is; an HDR target takes the luminance the SDR
// picture shows it at, put at paper white through the same curve and encode as a shaded pixel (a
// scene with no sky has no shoulder, so its knee is 1). Exactly `encoded` for SDR, so the clear,
// `ResolveParams::sky` and the reference's background stay one number there; for HDR only the clear
// takes it, since `ResolveParams::sky` is also the stand-in's ambient light.
Vec4 stand_in_sky(const Vec4& encoded, gfx::DisplayEncoding display,
                  const RenderSettings& settings) {
  if (display == gfx::DisplayEncoding::Sdr) return encoded;
  const DisplayLevels levels = display_levels(settings);
  const f32 linear[3] = {gfx::sdr_decode(encoded.x), gfx::sdr_decode(encoded.y),
                         gfx::sdr_decode(encoded.z)};
  f32 out[3];
  gfx::display_encode_hdr(linear, 1.0f, display, levels.paper_white_nits, levels.peak_nits, out);
  return Vec4{out[0], out[1], out[2], encoded.w};
}

// The GPU timer keys zones by name and sums equal names, so a view's own milliseconds need a name
// of their own. View 0 keeps the bare name, so a single-view frame records exactly the zones it
// always has, and the per-pass totals are the sum over the views' names.
enum ZoneKind : u32 {
  k_zone_cull = 0,
  k_zone_hw,
  k_zone_sw,
  k_zone_hiz,
  k_zone_resolve,
  k_zone_deform,
  k_zone_trace,
  k_zone_kinds
};
constexpr const char* k_zone_names[k_zone_kinds][k_max_views] = {
    {"cull", "cull.1", "cull.2", "cull.3", "cull.4", "cull.5", "cull.6", "cull.7"},
    {"hw", "hw.1", "hw.2", "hw.3", "hw.4", "hw.5", "hw.6", "hw.7"},
    {"sw", "sw.1", "sw.2", "sw.3", "sw.4", "sw.5", "sw.6", "sw.7"},
    {"hiz", "hiz.1", "hiz.2", "hiz.3", "hiz.4", "hiz.5", "hiz.6", "hiz.7"},
    {"resolve", "resolve.1", "resolve.2", "resolve.3", "resolve.4", "resolve.5", "resolve.6",
     "resolve.7"},
    {"deform", "deform.1", "deform.2", "deform.3", "deform.4", "deform.5", "deform.6", "deform.7"},
    {"trace", "trace.1", "trace.2", "trace.3", "trace.4", "trace.5", "trace.6", "trace.7"},
};
// A pass's view loop opens and closes its zones through this (`renderer.timing.view_zones`,
// above): one zone a view, or one for the pass under the first view's name.
struct ViewZones {
  gfx::GpuTimer& timer;
  bool per_view = true;
  u32 views = 1;
  void begin(gfx::CommandList cb, u32 kind, u32 v) const {
    if (per_view || v == 0) timer.begin(cb, k_zone_names[kind][v]);
  }
  void end(gfx::CommandList cb, u32 v) const {
    if (per_view || v + 1 == views) timer.end(cb);
  }
};

// The viewport a pass draws one view through, with the renderer's y flip (clip space is y-up like
// core/math, so the height is negative and the origin moves to the bottom of the rectangle).
void set_view_viewport(gfx::CommandList commands, u32 x, u32 y, u32 width, u32 height) {
  gfx::Viewport viewport{};
  viewport.x = static_cast<f32>(x);
  viewport.y = static_cast<f32>(y + height);
  viewport.width = static_cast<f32>(width);
  viewport.height = -static_cast<f32>(height);
  viewport.min_depth = 0.0f;
  viewport.max_depth = 1.0f;
  commands.set_viewport(viewport);
  const gfx::Rect2D scissor{{static_cast<i32>(x), static_cast<i32>(y)}, {width, height}};
  commands.set_scissor(scissor);
}

// Copies a device buffer into host memory through a staging buffer and a blocking submission.
// Only a capture does this; a frame never reads anything back.
bool read_buffer(const gfx::Device& device, const gfx::BufferResource& source, u64 bytes,
                 Vector<u8>& out, std::string* error) {
  gfx::BufferResource staging;
  if (!gfx::create_buffer(device, bytes, gfx::BufferUsage::TransferDst, true, staging, error))
    return false;
  const bool ok = gfx::submit_immediate(
      device,
      [&](gfx::CommandList cb) {
        const gfx::BufferCopy copy{0, 0, bytes};
        cb.copy_buffer(source.buffer, staging.buffer, copy);
      },
      error);
  if (ok) {
    out.resize(static_cast<u32>(bytes));
    std::memcpy(out.data(), staging.mapped, bytes);
  }
  gfx::destroy_buffer(device, staging);
  return ok;
}

// The resolve module a pipeline is made from: the shadow rays where the device traces them, and
// the water branch only where the scene has a water material (water.md, "Shading"). The branch
// raises the fragment shader's register allocation for every pixel, water or not — 0.48 ms of
// resolve on a ray-traced surround frame with no water in it (2026-10-18) — so a scene without
// water draws with the module that has none, which is the bytes the resolve was before water.
// The stochastic mesh materials (R131; renderer.md, "Stochastic mesh materials") are the same kind
// of branch: three reads a map in the kernel cost every pixel registers, so only a scene with a
// flagged material draws with the `_stochastic` module of its combination.
const char* resolve_module(bool shadows, bool water, bool terrain, bool stochastic) noexcept {
  static const char* const k_modules[2][2][2][2] = {
      {{{"visibility_resolve", "visibility_resolve_rt"},
        {"visibility_resolve_water", "visibility_resolve_rt_water"}},
       {{"visibility_resolve_terrain", "visibility_resolve_rt_terrain"},
        {"visibility_resolve_water_terrain", "visibility_resolve_rt_water_terrain"}}},
      {{{"visibility_resolve_stochastic", "visibility_resolve_rt_stochastic"},
        {"visibility_resolve_water_stochastic", "visibility_resolve_rt_water_stochastic"}},
       {{"visibility_resolve_terrain_stochastic", "visibility_resolve_rt_terrain_stochastic"},
        {"visibility_resolve_water_terrain_stochastic",
         "visibility_resolve_rt_water_terrain_stochastic"}}}};
  return k_modules[stochastic ? 1 : 0][terrain ? 1 : 0][water ? 1 : 0][shadows ? 1 : 0];
}

// **A cascade's caster volumes** (R49; renderer.md, "Cascaded shadow maps"): every view's frustum
// swept towards the key light, widened by what the resolve reads beside a receiver — the 3x3
// bilinear filter's 4x4 texels, two each side, and the normal offset — so a pair outside all of
// them shadows no pixel any view draws. All or none: a view whose volume cannot be fit, or more
// views than the cull block holds, leaves the cascade its whole box, since a view left out would
// lose its casters. Never with water: its refracted floor and the sun's exit through the surface
// read the maps at points off the frustum. Nor without the light-view cull, whose switch is the
// test that culling never changes the shadow.
void set_cascade_caster_volumes(const ViewSet& views, const RenderSettings& settings, bool water,
                                Vec3 key_light, const CasterBounds& bounds, f32 texel_world,
                                gfx::CullParams& cull) noexcept {
  if (!settings.shadow_frustum || water || !shadow_cascade_volume_tunable()) return;
  if (views.size() > gfx::k_max_caster_volumes) return;
  const f32 offset = settings.shadow_normal_offset >= 0.0f ? settings.shadow_normal_offset
                                                           : k_shadow_normal_offset_texels;
  const f32 margin = (3.0f + offset) * texel_world;
  CasterVolume volumes[gfx::k_max_caster_volumes];
  for (u32 v = 0; v < views.size(); ++v) {
    if (!fit_directional_caster_volume(views[v].view_proj, key_light, settings.shadow_distance,
                                       bounds, volumes[v]))
      return;
    widen_caster_volume(volumes[v], margin);
  }
  set_caster_volumes(cull, std::span<const CasterVolume>(volumes, views.size()));
}

}  // namespace

// The same table for the split's pipelines (R151; resolve_classes.cpp).
const char* resolve_module_name(bool shadows, bool water, bool terrain, bool stochastic) noexcept {
  return resolve_module(shadows, water, terrain, stochastic);
}

// R177: one SPIR-V, the foliage lines folded out by the driver where the scene has none.
gfx::Specialization resolve_specialization(bool foliage, bool light_cap, bool specular,
                                           bool reflect, bool transmit, bool projection) noexcept {
  gfx::Specialization spec;
  if (!foliage) spec.set(gfx::k_spec_scene_foliage, 0u);
  if (!light_cap) spec.set(gfx::k_spec_scene_light_cap, 0u);  // R213
  if (!specular) spec.set(gfx::k_spec_scene_specular, 0u);    // R234
  if (reflect) spec.set(gfx::k_spec_scene_reflect, 1u);        // R71
  if (reflect && surface_glossy_enabled()) spec.set(gfx::k_spec_scene_glossy, 1u);  // R456
  if (transmit) spec.set(gfx::k_spec_scene_transmit, 1u);      // R235
  if (!projection) spec.set(gfx::k_spec_scene_projection, 0u);  // R236
  return spec;
}
u32 resolve_diagnose_word(bool shadows) noexcept {
  // R316: the measurement form wherever the switch is on; its rays' terms do nothing untraced.
  // G250: the canopy's term in the pipeline only where its leaf area is above 0, on every tier.
  const u32 sweep = (resolve_sweep_tunable() ? gfx::k_resolve_diagnose_sweep : 0u) |
                    (sward_canopy_term() ? gfx::k_resolve_diagnose_canopy : 0u);
  // R330's count asks no ray, so it is the one measurement kept on the untraced tier.
  if (!shadows) return sweep | (resolve_diagnose_tunable() & gfx::k_resolve_diagnose_wet_count);
  const u32 measured = gfx::k_resolve_diagnose_measure | gfx::k_resolve_diagnose_ground_parts;
  return (resolve_diagnose_tunable() & measured) |  // R384: the ground's parts as well
         (sun_pass_tunable() ? gfx::k_resolve_diagnose_sun_pass : 0u) | sweep |
         water_reflect_lite_word();  // R325, by halves since R329
}
u32 resolve_diagnose_of(const ResolvedSettings& resolved) noexcept {
  return resolved.direct ? 0u : resolve_diagnose_word(resolved.shadows);
}
gfx::Specialization resolve_diagnosed(gfx::Specialization spec, u32 diagnose) noexcept {
  if (diagnose != 0u) spec.set(gfx::k_spec_resolve_diagnose, diagnose);  // R283
  // R389: the lamps' webs read in material.slang's `light_sample`; unset, folded out.
  if ((diagnose & gfx::k_resolve_diagnose_webs) != 0u) spec.set(gfx::k_spec_scene_webs, 1u);
  return spec;
}
namespace {
// R361: what the renderer will light of the file's fires, lamps and props — all of them, or with
// `RenderSettings::scene_lights` off (`--no-lights`) none, since the frame then adds none of them
// to the light array (`record_frame`, "The fires").
struct LitScene {
  u64 fires = 0;
  u64 lamps = 0;
  bool props_light = false;
};
LitScene lit_scene(bool scene_lights, std::span<const FireDesc> fires,
                   std::span<const FireDesc> lamps, std::span<const SceneProp> props) noexcept {
  LitScene lit;
  if (!scene_lights) return lit;
  lit.fires = fires.size();
  lit.lamps = lamps.size();
  for (const SceneProp& prop : props)
    lit.props_light = lit.props_light || prop.fire.has_value() || prop.lamp.has_value();
  return lit;
}
}  // namespace

bool scene_light_cap(bool scene_lights, std::span<const FireDesc> fires,
                     std::span<const FireDesc> lamps, std::span<const SceneProp> props) noexcept {
  const LitScene lit = lit_scene(scene_lights, fires, lamps, props);
  return shadow_light_cap_compiled(lit.fires, lit.lamps, lit.props_light);
}
u32 scene_hit_lamps(bool traced, bool scene_lights, std::span<const FireDesc> fires,
                    std::span<const FireDesc> lamps, std::span<const SceneProp> props) noexcept {
  const LitScene lit = lit_scene(scene_lights, fires, lamps, props);
  return hit_lamps_compiled(traced, lit.fires, lit.lamps, lit.props_light)
             ? gfx::k_resolve_diagnose_hit_lamps
             : 0u;
}
namespace {
SceneLightBits light_bits(const ResolvedSettings& resolved, std::span<const FireDesc> fires,
                          std::span<const FireDesc> lamps,
                          std::span<const SceneProp> props) noexcept {
  const bool lit = resolved.settings.scene_lights;
  SceneLightBits bits;
  bits.light_cap = scene_light_cap(lit, fires, lamps, props);
  bits.hit_lamps = scene_hit_lamps(resolved.shadows && !resolved.direct, lit, fires, lamps, props);
  // R389: a lamp's web, the scene's or a prop's, wherever the frame lights them. `web` is an
  // index on a scene read and on a loaded one alike (`bind_webs` changes the fire set's copy), so
  // the two forms agree, as the early compile needs.
  bool webbed = false;
  bool unshadowed = false;  // R464: read over the same lamps
  for (const FireDesc& lamp : lamps) {
    webbed = webbed || lamp.web != 0u;
    unshadowed = unshadowed || !lamp.shadow;
  }
  for (const SceneProp& prop : props) {
    webbed = webbed || (prop.lamp.has_value() && prop.lamp->web != 0u);
    unshadowed = unshadowed || (prop.lamp.has_value() && !prop.lamp->shadow);
  }
  bits.webs = lit && webbed ? gfx::k_resolve_diagnose_webs : 0u;
  bits.unshadowed = lit && unshadowed;

  // R459: a lamp's picture, read alike from the two forms for the same reason.
  bool pictured = false;
  for (const FireDesc& lamp : lamps)
    pictured = pictured || lamp.picture != 0u;
  for (const SceneProp& prop : props)
    pictured = pictured || (prop.lamp.has_value() && prop.lamp->picture != 0u);
  bits.pictures = lit && pictured;
  return bits;
}
}  // namespace

SceneLightBits scene_light_bits(const ResolvedSettings& resolved, const SceneDesc& desc) noexcept {
  return light_bits(resolved, std::span<const FireDesc>(desc.fires.data(), desc.fires.size()),
                    std::span<const FireDesc>(desc.lamps.data(), desc.lamps.size()),
                    std::span<const SceneProp>(desc.props.data(), desc.props.size()));
}
SceneLightBits scene_light_bits(const ResolvedSettings& resolved, const SceneData& data) noexcept {
  return light_bits(resolved, std::span<const FireDesc>(data.fires.data(), data.fires.size()),
                    std::span<const FireDesc>(data.lamps.data(), data.lamps.size()),
                    std::span<const SceneProp>(data.props.data(), data.props.size()));
}

// **The retired set is freed on a worker** (R128; renderer.md, "A resize is swapped in, not waited
// for"). A swapped resize hands the old buffers back, and until R128 they went to the slot's
// deferred frees, which the frame's thread runs when the slot comes round: freeing a 1.6-2 GB CLAS
// set there was 30-70 ms of `begin_frame` two frames after every large growth on the replay of the
// owner's walk, the largest CPU cost a step had left once R116 and R130 swapped it. The buffers
// wait in the slot's `pending` list for the same moment — the slot's last frame complete, so every
// frame that could have imported them is — and a job frees them while the frame records. VMA's
// allocator is internally synchronized, and nothing else names these buffers once they are retired.
struct RtFreer {
  struct Batch {
    const gfx::Device* device = nullptr;
    Vector<gfx::BufferResource> pending;  // retired while this slot's frame was recorded
    Vector<gfx::BufferResource> freeing;  // the worker's, until `done`
    jobs::Counter done;
  };
  static jobs::JobSystemConfig config() noexcept {
    jobs::JobSystemConfig out;
    out.performance_workers = 1;
    out.efficiency_workers = 1;  // never used; 0 would be one a CPU
    out.pin_threads = false;     // a free is the driver's, not a kernel's: let the OS place it
    return out;
  }
  static void run(void* data) {
    Batch& batch = *static_cast<Batch*>(data);
    for (gfx::BufferResource& buffer : batch.freeing)
      gfx::destroy_buffer(*batch.device, buffer);
    batch.freeing.clear();
  }
  // **A step is made here too** (R152; renderer.md, "A step is made on the worker"): the buffers a
  // step of the capacity needs, from a copy of what the scene was when the policy asked, while the
  // frames go on recording into the chain they have. One at a time, on the one thread that frees,
  // so an allocation never runs beside a free (R128 measured the two contending in the driver) and
  // the memory a free returns is there for the step behind it. `made` is the frame's thread's to
  // read once `done` is.
  struct Step {
    const gfx::Device* device = nullptr;
    GpuScene::RtStep step;
    bool pending = false;  // asked for and not yet taken or dropped
    bool made = false;
    i64 asked_ns = 0;
    u32 from = 0;         // the capacity the scene held when it was asked for
    u64 used_before = 0;  // and what the device had in use, 0 when it did not say (R550)
    jobs::Counter done;
  };
  static void make(void* data) {
    Step& s = *static_cast<Step*>(data);
    const GpuScene::RtStepInputs inputs = s.step.inputs;
    s.made = GpuScene::make_rt_step(*s.device, inputs, s.step, nullptr);
  }
  // **And a larger cluster cache** (R268; renderer.md, "The cache grown from use"), on the same one
  // thread, so it waits behind a chain's step that was asked for first and never beside a free.
  struct CacheStep {
    const gfx::Device* device = nullptr;
    RtCacheStep step;
    bool pending = false;  // asked for and not yet taken or dropped
    bool made = false;
    jobs::Counter done;
  };
  static void make_cache(void* data) {
    CacheStep& s = *static_cast<CacheStep*>(data);
    const RtCacheStepInputs inputs = s.step.inputs;
    s.made = make_rt_cache_step(*s.device, inputs, s.step, nullptr);
  }
  RtFreer(const gfx::Device& device, u32 slots)
      : jobs(config()), batches(std::make_unique<Batch[]>(slots)), slot_count(slots) {
    cache.device = &device;
    step.device = &device;
    for (u32 s = 0; s < slots; ++s) {
      batches[s].device = &device;
      batches[s].pending.reserve(2 * GpuScene::RtRetired::k_buffers);
      batches[s].freeing.reserve(2 * GpuScene::RtRetired::k_buffers);
    }
  }
  // Every job done and everything still pending freed here: the device is idle.
  ~RtFreer() {
    step.done.wait_blocking();
    if (step.pending && step.made) GpuScene::drop_rt_step(*step.device, step.step);
    cache.done.wait_blocking();
    if (cache.pending && cache.made) drop_rt_cache_step(*cache.device, cache.step);
    for (u32 s = 0; s < slot_count; ++s) {
      batches[s].done.wait_blocking();
      for (gfx::BufferResource& buffer : batches[s].pending)
        gfx::destroy_buffer(*batches[s].device, buffer);
    }
  }
  jobs::JobSystem jobs;
  std::unique_ptr<Batch[]> batches;
  u32 slot_count = 0;
  Step step;
  CacheStep cache;
};

void SceneRenderer::Pipelines::destroy(const gfx::Device& device) noexcept {
  if (direct.valid()) gfx::destroy_pipeline(device, direct);
  if (hardware.valid()) gfx::destroy_pipeline(device, hardware);
  if (vertex.valid()) gfx::destroy_pipeline(device, vertex);
  if (vertex_fallback.valid()) gfx::destroy_pipeline(device, vertex_fallback);
  if (shadow.valid()) gfx::destroy_pipeline(device, shadow);
  if (shadow_fallback.valid()) gfx::destroy_pipeline(device, shadow_fallback);
  if (hardware_masked.valid()) gfx::destroy_pipeline(device, hardware_masked);
  if (drawn_only.valid()) gfx::destroy_pipeline(device, drawn_only);  // R226's two
  if (drawn_only_masked.valid()) gfx::destroy_pipeline(device, drawn_only_masked);
  if (vertex_masked.valid()) gfx::destroy_pipeline(device, vertex_masked);
  if (vertex_fallback_masked.valid()) gfx::destroy_pipeline(device, vertex_fallback_masked);
  if (shadow_masked.valid()) gfx::destroy_pipeline(device, shadow_masked);
  if (shadow_fallback_masked.valid()) gfx::destroy_pipeline(device, shadow_fallback_masked);
  if (resolve.valid()) gfx::destroy_pipeline(device, resolve);
  if (resolve_linear.valid()) gfx::destroy_pipeline(device, resolve_linear);
  if (encode.valid()) gfx::destroy_pipeline(device, encode);
  if (classify.valid()) gfx::destroy_pipeline(device, classify);
  for (u32 f = 0; f < 2; ++f) {
    if (resolve_class[f].valid()) gfx::destroy_pipeline(device, resolve_class[f]);
    if (resolve_class_plain[f].valid()) gfx::destroy_pipeline(device, resolve_class_plain[f]);
    resolve_class[f] = resolve_class_plain[f] = {};
    for (gfx::PipelineHandle& folded : resolve_class_folded[f]) {  // R287
      if (folded.valid()) gfx::destroy_pipeline(device, folded);
      folded = {};
    }
  }
  classify = {};
  gfx::destroy_compute_pipeline(device, software);
  gfx::destroy_compute_pipeline(device, fold);
  gfx::destroy_compute_pipeline(device, cull);
  gfx::destroy_compute_pipeline(device, cull_instances);
  gfx::destroy_compute_pipeline(device, cull_items);
  gfx::destroy_compute_pipeline(device, mesh_bounds);
  gfx::destroy_compute_pipeline(device, cull_nodes);
  gfx::destroy_compute_pipeline(device, cull_node_instances);
  gfx::destroy_compute_pipeline(device, cull_node_measure);
  gfx::destroy_compute_pipeline(device, cull_node_guard);
  gfx::destroy_compute_pipeline(device, expand);
  gfx::destroy_compute_pipeline(device, deform);
  gfx::destroy_compute_pipeline(device, deform_cache);
  gfx::destroy_compute_pipeline(device, deform_alloc_tiles);
  gfx::destroy_compute_pipeline(device, deform_alloc_scan);
  gfx::destroy_compute_pipeline(device, deform_alloc_place);
  gfx::destroy_compute_pipeline(device, live_fit_pyramid);
  gfx::destroy_compute_pipeline(device, live_fit_spans);
  gfx::destroy_compute_pipeline(device, live_fit_write);
  gfx::destroy_compute_pipeline(device, hiz);
  gfx::destroy_compute_pipeline(device, records);
  for (u32 v = 0; v < 2; ++v) {
    gfx::destroy_compute_pipeline(device, record_count[v]);
    gfx::destroy_compute_pipeline(device, record_ranges[v]);
    gfx::destroy_compute_pipeline(device, record_keep_cut[v]);
    gfx::destroy_compute_pipeline(device, record_keep_ties[v]);
    gfx::destroy_compute_pipeline(device, record_keep_fine[v]);
    gfx::destroy_compute_pipeline(device, record_kept_count[v]);
    gfx::destroy_compute_pipeline(device, record_kept[v]);
    gfx::destroy_compute_pipeline(device, record_emit[v]);
  }
  for (gfx::ComputePipeline& pass : cache)
    gfx::destroy_compute_pipeline(device, pass);
  gfx::destroy_compute_pipeline(device, tlas_references);
  gfx::destroy_compute_pipeline(device, blas_compact);
  gfx::destroy_compute_pipeline(device, clas_chunks);
  gfx::destroy_compute_pipeline(device, trace);
  gfx::destroy_compute_pipeline(device, half_sun);
  gfx::destroy_compute_pipeline(device, motion);
  gfx::destroy_compute_pipeline(device, gi_sample);
  gfx::destroy_compute_pipeline(device, gi_shade);
  gfx::destroy_compute_pipeline(device, sun_pass);
  gfx::destroy_compute_pipeline(device, water_reflect);  // R380
  gfx::destroy_compute_pipeline(device, gi_fold);
  gfx::destroy_compute_pipeline(device, pair_expand);
  gfx::destroy_compute_pipeline(device, pair_shift);
  gfx::destroy_compute_pipeline(device, pair_expand_runs);
  direct = hardware = vertex = vertex_fallback = shadow = shadow_fallback = resolve = {};
  resolve_linear = encode = {};
}

// TRANSFER_SRC on the visibility buffer is what a capture's id and depth channels read back;
// nothing in a frame ever copies from it.
constexpr gfx::BufferUsage k_target_buffer_usage =
    gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress |
    gfx::BufferUsage::TransferDst | gfx::BufferUsage::TransferSrc;

// The views' visibility regions and Hi-Z pyramids, packed back to back into one buffer each. A
// view's region is as big as the rectangle it rasterizes, so for a single view the two buffers are
// exactly the size and layout they have always been. The pyramid and the depth image are laid out
// here and made only when wanted (`ensure`).
bool SceneRenderer::Targets::create(const gfx::Device& device, const ViewSet& set, bool want_hiz,
                                    bool want_depth, bool want_sun_mask, bool want_water_reflect,
                                    std::string* error) {
  destroy(device);
  width = set.source_width();
  height = set.source_height();
  depth_width = set.width();
  depth_height = set.height();
  views.resize(set.size());
  u64 vis_elements = 0;
  u32 hiz_elements = 0;
  u32 level_base = 0;
  for (u32 v = 0; v < set.size(); ++v) {
    ViewTarget& target = views[v];
    target.width = set[v].source_width;
    target.height = set[v].source_height;
    target.vis_offset = vis_elements;
    target.hiz_mips = gfx::hiz_mip_count(target.width, target.height);
    target.hiz_dispatches = gfx::hiz_dispatch_count(target.hiz_mips);
    const u32 pyramid = gfx::hiz_layout(target.width, target.height, target.hiz_offsets);
    // The offsets are into the shared pyramid buffer, so the cull pass reads its own view's mips
    // without knowing there are others.
    for (u32 m = 0; m < gfx::k_hiz_max_mips; ++m)
      target.hiz_offsets[m] += hiz_elements;
    target.level_base = level_base;
    level_base += target.hiz_dispatches * 2;
    hiz_elements += pyramid;
    vis_elements += u64{target.width} * target.height;
  }
  // The coverage masks live behind the pyramids in the same buffer, because they *are* the Hi-Z
  // build's by-product: one word per 32 x 32 tile of a view's region, which is one word per
  // workgroup of the build's first dispatch. 97 KB for a 11520 x 2160 view against the 100 MB of
  // pyramid in front of it, and one allocation rather than two.
  for (u32 v = 0; v < set.size(); ++v) {
    ViewTarget& target = views[v];
    target.coverage_pitch = gfx::hiz_coverage_pitch(target.width);
    target.coverage_offset = hiz_elements;
    hiz_elements += target.coverage_pitch * gfx::hiz_coverage_pitch(target.height);
  }
  // The half pass's answers (R126): a word per 2x2 block of each view's region, back to back. Only
  // the offsets here; the buffer is made by the first frame that records the pass.
  half_words = 0;
  for (u32 v = 0; v < set.size(); ++v) {
    views[v].half_offset = half_words;
    // R283, R288: and behind them the sun pass's mask, a bit a pixel, where the renderer runs the
    // sun pass, so a frame that runs both keeps both answers (`sun_pass_mask` in
    // visibility_resolve.slang finds it from the region); without the switch, the blocks alone.
    half_words += gfx::half_rate_blocks(views[v].width, views[v].height);
    if (want_sun_mask || want_water_reflect)
      half_words += gfx::sun_pass_words(views[v].width, views[v].height);
    // R380: the water reflection's planes behind the mask, whose words are there for either switch
    // so that the shader finds the planes from the region alone (`water_reflect_texel`).
    if (want_water_reflect)
      half_words += gfx::water_reflect_plane_words(views[v].width, views[v].height);
  }
  hiz_levels.resize(level_base);
  hiz_words = hiz_elements;
  hiz_dirty = true;
  return gfx::create_buffer(device, vis_elements * sizeof(u64), k_target_buffer_usage, false, vis,
                            error) &&
         ensure(device, want_hiz, want_depth, error);
}

bool SceneRenderer::Targets::ensure(const gfx::Device& device, bool want_hiz, bool want_depth,
                                    std::string* error) {
  if (want_hiz && !hiz.buffer.valid()) {
    if (!gfx::create_buffer(device, hiz_words * sizeof(f32), k_target_buffer_usage, false, hiz,
                            error)) {
      return false;
    }
    hiz_dirty = true;  // its first frame clears it: everything far, nothing hidden
  }
  // The depth image is the direct path's depth buffer, and on every other path the resolve's
  // pixel classes (R151; resolve_classes.cpp), which a census reads back: TRANSFER_SRC.
  if (want_depth && !depth.image.valid()) {
    return gfx::create_image_2d(
               device, depth_width, depth_height, gfx::Format::D32Sfloat,
               gfx::ImageUsage::DepthStencilAttachment | gfx::ImageUsage::TransferSrc, depth,
               error) &&
           gfx::create_image_view(device, depth, depth_view, error);  // the graph's (F34)
  }
  return true;
}

bool SceneRenderer::targets_hiz_wanted() const noexcept {
  return resolved_.occlusion || (!resolved_.direct && lod_occluded_active_tunable());
}

bool SceneRenderer::targets_depth_wanted() const noexcept {
  return resolved_.direct ||
         (pipelines_.classify.valid() &&
          resolve_class_mode_for(resolve_classes_tunable(), scene_->has_masked()) !=
              ResolveClassMode::Off);
}

void SceneRenderer::Targets::destroy(const gfx::Device& device) noexcept {
  gfx::destroy_image_view(device, depth_view);
  depth_view = {};
  if (depth.image.valid()) gfx::destroy_image(device, depth);
  gfx::destroy_buffer(device, vis);
  gfx::destroy_buffer(device, hiz);
  gfx::destroy_buffer(device, half);
  depth = gfx::ImageResource{};
  vis = gfx::BufferResource{};
  hiz = gfx::BufferResource{};
  half = gfx::BufferResource{};
  half_words = 0;
  views.clear();
  hiz_levels.clear();
}

SceneRenderer::~SceneRenderer() { destroy(); }

bool SceneRenderer::create(const gfx::Device& device, GpuScene& scene,
                           const ResolvedSettings& requested, const Desc& desc,
                           std::string* error) {
  const ResolvedSettings& resolved = scene.resolved();
  if (requested.casters != resolved.casters || requested.ray_path != resolved.ray_path ||
      requested.rt_chain != resolved.rt_chain || requested.static_forms != resolved.static_forms ||
      requested.caster_index_fallback != resolved.caster_index_fallback) {
    ENGINE_LOG_INFO(log_renderer, "scene settings resolved",
                    log::field("reason", resolved.caster_index_fallback ? "the pair account"
                                                                        : "scene resolution"),
                    log::field("requested_casters", requested.casters),
                    log::field("resolved_casters", resolved.casters),
                    log::field("requested_ray_path", requested.ray_path),
                    log::field("resolved_ray_path", resolved.ray_path),
                    log::field("requested_rt_chain", requested.rt_chain),
                    log::field("resolved_rt_chain", resolved.rt_chain),
                    log::field("requested_static_forms", requested.static_forms),
                    log::field("resolved_static_forms", resolved.static_forms),
                    log::field("requested_caster_index_fallback", requested.caster_index_fallback),
                    log::field("resolved_caster_index_fallback", resolved.caster_index_fallback));
  }
  destroy();
  device_ = &device;
  scene_ = &scene;
  // The scene's fires (fire.h): its own, and the props' that a tail may place.
  fires_.reset(scene.data());
  // R389: the lamps' webs as images, and the fire set's lamps bound to their slots.
  if (!create_lamp_webs(error)) return false;
  if (!create_lamp_slides(error)) return false;  // R459: the pictures' images, the same way
  if (!decals_.reset(scene.data(), scene, error)) return false;  // R467
  // R213 and R347: the cap and the hits' lamp walk compiled into the resolve or not, from the
  // lights the frame will load (R361), by the reading the early compile predicts
  // (`scene_light_bits`)
  const SceneLightBits lights_read = scene_light_bits(resolved, scene.data());
  light_cap_ = lights_read.light_cap;
  unshadowed_lamps_ = lights_read.unshadowed;  // R464
  lamp_pictures_ = lights_read.pictures;  // R459
  sun_disc_on_ = sun_disc_tunable() != SunDisc::Off;  // R455: read here and at no later frame
  far_forest_.reset(&scene.data().far_forest);
  frame_fires_.clear();
  frame_fires_.reserve(k_max_fires);
  frame_lamps_.clear();
  frame_lamps_.reserve(k_max_lamps);
  light_grid_cells_.resize(gfx::k_light_grid_words);
  resolved_ = resolved;
  desc_ = desc;
  frame_zones_ = frame_zones.get();  // R285: read once, here
  width_ = desc.width;
  // R283: the resolve's diagnostic word, and the sun pass wherever the resolve traces the sun's ray
  // (the rays, or the rays near and the maps far); refused, said once, where it traces none.
  resolve_diagnose_ = resolve_diagnose_of(resolved);
  // R273: a scene with a live body reads its film on the ground; every other folds it away.
  if (scene.water_live_count() != 0) resolve_diagnose_ |= gfx::k_resolve_diagnose_water_live;
  resolve_diagnose_ |= lights_read.hit_lamps;  // R347: only where a traced hit can meet a lamp
  resolve_diagnose_ |= lights_read.webs;       // R389: only where a lamp names a profile
  if (sun_pass_tunable() && (resolve_diagnose_ & gfx::k_resolve_diagnose_sun_pass) == 0u) {
    ENGINE_LOG_INFO(log_renderer, "sun pass refused: this resolve traces no sun ray",
                    log::field("shadows", resolved.shadows), log::field("direct", resolved.direct));
  }
  if (sward_canopy_lai_tunable() > 0.0f && sward_canopy_lai() == 0.0f) {  // G250: said once
    // G304: under the casters a mesh that states its leaf area keeps the law; `stated` counts them.
    ENGINE_LOG_WARN(log_renderer, "canopy attenuation refused beside the near casters",
                    log::field("caster_m", sward_caster_m_tunable()),
                    log::field("contact_m", sward_contact_tunables().length_m),
                    log::field("stated", sward_canopy_term() ? scene.canopy_area_count() : 0u));
  }
  const u32 measured = gfx::k_resolve_diagnose_measure | gfx::k_resolve_diagnose_sweep |  // R316
                       gfx::k_resolve_diagnose_ground_parts;                              // R384
  if ((resolve_diagnose_ & measured) != 0u) {  // R283 M5: said once
    ENGINE_LOG_WARN(log_renderer, "resolve diagnostic word: a wrong picture by design",
                    log::field("word", resolve_diagnose_));
  }
  if (resolved.trace_field_out) {  // R321: said once, as the word is
    ENGINE_LOG_WARN(log_renderer,
                    "field kinds out of the drawn structures: a wrong picture by design",
                    log::field("switch", "renderer.trace.field_out"));
  }
  if (resolved.gi_diagnose != 0u) {  // R431: said once, as the word is
    ENGINE_LOG_WARN(log_renderer, "terms out of the bounce's sample pass: a wrong picture by design",
                    log::field("renderer.gi.diagnose", resolved.gi_diagnose));
  }
  if (const u32 terms = dark_room_terms_tunable(); terms != 0u) {  // R576: said once, as above
    ENGINE_LOG_WARN(log_renderer, "terms out of what lights a surface: a wrong picture by design",
                    log::field("renderer.debug.dark_room_terms", terms));
  }
  height_ = desc.height;
  // R283 S2: a Panini view samples its source off the pixel's centre, which the pass cannot know,
  // so the switch is refused under one (below, once the views are built).

  // An HDR encoding writes PQ codes or scRGB's linear light, which only its own target holds
  // (gfx/display.h): PQ a 10-bit packed format, scRGB half floats.
  if (desc.display != gfx::DisplayEncoding::Sdr) {
    const bool pq_ok = desc.display == gfx::DisplayEncoding::Pq &&
                       (desc.color_format == gfx::Format::A2B10G10R10Unorm ||
                        desc.color_format == gfx::Format::A2R10G10B10Unorm);
    const bool scrgb_ok = (desc.display == gfx::DisplayEncoding::ScRgb ||
                           desc.display == gfx::DisplayEncoding::Linear) &&
                          desc.color_format == gfx::Format::R16G16B16A16Sfloat;
    if (!pq_ok && !scrgb_ok) {
      if (error != nullptr) {
        *error = std::string("the ") + gfx::display_encoding_name(desc.display) +
                 " output encode needs " +
                 (desc.display == gfx::DisplayEncoding::Pq ? "a 10-bit packed" : "a half-float") +
                 " colour target, not " + gfx::format_name(desc.color_format);
      }
      destroy();
      return false;
    }
  }

  if (!views_.build(desc.views, width_, height_, error)) {
    destroy();
    return false;
  }
  if ((resolve_diagnose_ & gfx::k_resolve_diagnose_sun_pass) != 0u && views_.resample()) {
    resolve_diagnose_ &= ~gfx::k_resolve_diagnose_sun_pass;
    ENGINE_LOG_INFO(log_renderer, "sun pass refused: a Panini view samples off the pixel's centre");
  }
  latch_water_reflect_pass(scene);  // R380: before any pipeline is chosen or a target sized
  // The scene's per-frame working set was sized by `resolve_settings`' view count, so a renderer
  // whose layout disagrees would index past the end of the visible list. Say so rather than draw.
  if (views_.size() != scene.view_count()) {
    if (error != nullptr) {
      *error =
          "the view layout does not match the one the scene was built with; pass the same "
          "RenderSettings to resolve_settings and the renderer";
    }
    destroy();
    return false;
  }
  const u32 views = views_.size();
  // The same for the shadow cascades: each has a run of the scene's visible list, so a renderer
  // that draws maps needs a scene built for them; and each lamp that may have one (R461).
  if (resolved.csm && (scene.shadow_cascades() != resolved.shadow_cascades ||
                       scene.shadow_runs() != resolved.shadow_runs())) {
    if (error != nullptr) {
      *error =
          "the shadow cascades do not match the ones the scene was built with; pass the same "
          "RenderSettings to resolve_settings, the scene and the renderer";
    }
    destroy();
    return false;
  }

  // The joint buffer holds `k_joint_slots` frames' worth of bone matrices, one region per frame
  // place (frame_places.h), which is what makes the host write safe with no staging copy and no
  // barrier. A renderer with more frames in flight than regions would write a region the GPU is
  // still reading, so it is refused here rather than discovered as a twitching character.
  if (scene.skinned() && desc.frames_in_flight > k_joint_slots) {
    if (error != nullptr) {
      *error = "a skinned scene supports at most " + std::to_string(k_joint_slots) +
               " frames in flight; the joint buffer has one region per frame place";
    }
    destroy();
    return false;
  }
  // The terrain levels' table is per frame slot for the same reason (GpuScene::terrain_prepare).
  if (scene.terrain_level_count() > 0 && desc.frames_in_flight > k_joint_slots) {
    if (error != nullptr) {
      *error = "a scene whose terrain moves supports at most " + std::to_string(k_joint_slots) +
               " frames in flight; its level table has one region per frame slot";
    }
    destroy();
    return false;
  }
  // And the trees' part-pose table (GpuScene::flora_frame).
  if ((scene.flora() || scene.flora_tail()) && desc.frames_in_flight > k_joint_slots) {
    if (error != nullptr) {
      *error = "a scene whose trees sway supports at most " + std::to_string(k_joint_slots) +
               " frames in flight; its part-pose table has one region per frame place";
    }
    destroy();
    return false;
  }
  // And every other table kept by the frame's place (frame_places.h): a morphed mesh's weights, a
  // lifted or a live water body's records and grid copies. A recording writes the place the third
  // recording before it wrote, and with more frames in flight than places that frame may still be
  // on the card reading it.
  if ((scene.has_frame_table() || scene.morphed() || scene.water_live_count() > 0) &&
      !FramePlaces::fits(desc.frames_in_flight)) {
    if (error != nullptr) {
      *error = "a scene with a per-frame deform table supports at most " +
               std::to_string(FramePlaces::k_places) +
               " frames in flight; its tables have one region per frame place";
    }
    destroy();
    return false;
  }
  // The frame's place starts again with the renderer: nothing committed, so the first frame reads
  // no last frame, and the count decides whether last frame's place is ever handed over.
  places_.reset(desc.frames_in_flight);

  // A streamed world's tables: one set per frame in flight, so a change is written into a set no
  // frame in flight reads and never waits for the device (GpuScene, "Instances that come and go").
  if (!scene.reserve_table_sets(desc.frames_in_flight, error)) {
    destroy();
    return false;
  }
  // And the records a frame uploads in a scene read whole (or a ring slot's): one staging per frame
  // slot, so a move written between frames waits for nothing (GpuScene::prepare_records).
  if (!scene.reserve_record_staging(desc.frames_in_flight, error)) {
    destroy();
    return false;
  }
  // Geometry residency, when the scene was built streamed. It owns the page manager, the staging
  // ring's bookkeeping and the per-slot feedback buffers; the frame owns the passes that clear the
  // feedback, copy the pages in, and copy the feedback out.
  if (!streamer_.create(device, scene, desc.frames_in_flight, desc.page_source, error)) {
    destroy();
    return false;
  }
  // The ray tracing chain's capacity policy starts from what the scene allocated and grows or
  // shrinks it from what the frames build (rt_capacity.h). The tunables are read here, once.
  if (resolved_.rt_chain) {
    RtCapacityConfig config;
    config.limit = scene.rt_capacity_limit();
    config.headroom_pct = rt_headroom_pct_tunable();
    config.shrink_seconds = rt_shrink_seconds_tunable();
    config.peak_seconds = rt_peak_seconds_tunable();
    config.floor_pct = rt_floor_pct_tunable();
    config.shrink_frames = rt_shrink_frames_tunable();
    config.peak_frames = rt_peak_frames_tunable();
    config.step = rt_step_tunable();
    config.slope_frames = rt_slope_frames_tunable();
    config.slope_trend = rt_slope_trend_tunable();  // R599
    // A first capacity under the union is a guess, judged by its first frames (R81; renderer.md,
    // "A guess is not a demand"); the whole union is a guarantee and is held as before.
    config.first_seconds = rt_first_seconds_tunable();
    // The policy's clock is wall time (R116): seconds on the monotonic clock.
    const f64 now = static_cast<f64>(time::monotonic_ns()) / 1.0e9;
    rt_capacity_.reset(config, scene.rt_capacity(), now);
    rt_capacity_.first_is_guess(scene.rt_capacity() < scene.rt_union_clusters());
    reset_rt_cache_growth();  // R268: whether the cache may grow from use, and how far
    // The cache's references: the same arithmetic against their own ceiling.
    RtCapacityConfig references = config;
    references.limit = scene.rt_reference_limit();
    rt_reference_policy_.reset(references, scene.rt_reference_capacity(), now);
    rt_reference_policy_.first_is_guess(scene.rt_reference_capacity() < scene.rt_union_clusters());
    rt_guess_estimate_ = scene.rt_frame_estimate() + scene.rt_reference_estimate();
    note_rt_bytes();
    rt_memory_.arm(rt_memory_sample_tunable(), rt_memory_sample_frames_tunable(),
                   desc.frames_in_flight, scene.rt_held());  // R550
  }
  // **The room the timer has for a frame's zones** (T448): the sum, its terms and why none of it is
  // to spare are timer_room.h's. A row that adds a timed pass adds its zones there.
  const u32 timer_zones =
      desc.timer_zones != 0 ? desc.timer_zones : timer_room(views, frame_zones_);
  if (!frames_.create(device, desc.frames_in_flight, error) ||
      !timer_.create(device, desc.frames_in_flight, timer_zones, error)) {
    destroy();
    return false;
  }
  stats_.timer = TimerStats{};
  stats_.timer.capacity = timer_zones;
  const u32 cascades = resolved.csm ? scene.shadow_runs() : 0u;  // the lamps' among them (R461)
  params_.resize(desc.frames_in_flight);
  resolves_.resize(desc.frames_in_flight);
  stat_blocks_.resize(desc.frames_in_flight);
  ray_params_.resize(desc.frames_in_flight);
  slot_frame_.assign(desc.frames_in_flight, 0);
  slot_submission_.assign(desc.frames_in_flight, 0);
  slot_capture_.assign(desc.frames_in_flight, 0);
  slot_pairs_.assign(desc.frames_in_flight, 0);
  slot_instances_.assign(desc.frames_in_flight, 0);
  slot_holes_.assign(desc.frames_in_flight, 0);
  slot_table_slots_.assign(desc.frames_in_flight, 0);
  slot_table_pairs_.assign(desc.frames_in_flight, 0);
  slot_rt_cache_.assign(desc.frames_in_flight, u8{0});
  slot_counted_.assign(desc.frames_in_flight, u8{1});
  rt_drop_folded_.assign(desc.frames_in_flight, ~u64{0});
  slot_rt_capacity_.assign(desc.frames_in_flight, 0);
  slot_rt_references_.assign(desc.frames_in_flight, 0);
  slot_water_.assign(desc.frames_in_flight, SlotWater{});
  slot_gi_frame_.assign(desc.frames_in_flight, 0u);  // R327
  slot_cascades_.assign(desc.frames_in_flight, 0u);  // R461
  scene.transfer().arm(frame_transfer_tunable());  // R227: read once, here; off keeps no slots
  slot_transfer_.assign(scene.transfer().on() ? desc.frames_in_flight : 0u, FrameTransferCounts{});
  slot_terrain_bytes_.assign(desc.frames_in_flight, 0);
  slot_cpu_.assign(desc.frames_in_flight, FrameCpu{});
  slot_submit_ns_.assign(desc.frames_in_flight, i64{0});
  runs_retired_.reserve(4);  // what a lay-out of the runs retires, at most (F45)
  slot_visibility_.assign(desc.frames_in_flight, -1.0f);
  constexpr gfx::BufferUsage k_address =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  // The statistics block ends with the sky's sums (`gfx::SkyFrame`), copied there after the
  // frame, for a scene with a sky.
  const u64 stat_bytes = gi_stat_offset(views, cascades) + sizeof(u32) * gfx::k_gi_stat_block_words;
  bool ok = true;
  for (u32 slot = 0; slot < desc.frames_in_flight && ok; ++slot) {
    // Two cull blocks per view and one per shadow cascade behind them, one resolve block per view
    // with the frame's lights behind the last, the shadow maps' block behind those, the ground's
    // detail behind that, the sky's block, the light grid's room, the decals' (R467) where the
    // scene has any and the lamps' maps (R461) where they may have some, and one statistics block
    // per view. The cull blocks end with the occlusion term's debug counters, one set per view
    // (R118), which the GPU counts into where the CPU reads them, the buffer being host-visible.
    ok = gfx::create_buffer(device,
                            sizeof(gfx::CullParams) * (2 * views + cascades) +
                                u64{views} * gfx::k_hidden_words * sizeof(u32),
                            k_address, true, params_[slot], error) &&
         gfx::create_buffer(device,
                            resolve_slot_bytes(views, resolved_.lamp_maps, decals_.room(),
                                               lamp_pictures_) +
                                glossy_room(views),
                            k_address, true, resolves_[slot], error) &&
         gfx::create_buffer(device, stat_bytes, gfx::BufferUsage::TransferDst, true,
                            stat_blocks_[slot], error);
    if (ok) std::memset(stat_blocks_[slot].mapped, 0, stat_bytes);
    if (ok && resolved_.ray_path) {
      // Behind every view's parameters, every view's R298 count words (scene_renderer_ties.cpp).
      ok = gfx::create_buffer(
          device,
          (sizeof(gfx::RayVisibilityParams) + sizeof(u32) * gfx::k_tie_count_words) * u64{views},
          k_address, true, ray_params_[slot], error);
      if (ok) std::memset(ray_params_[slot].mapped, 0, ray_params_[slot].size);
    }
  }
  if (!ok) {
    destroy();
    return false;
  }

  // Shaders: the embedded copies always work; the build's manifest, when found, loads the same
  // shaders from their files and recompiles them when the .slang sources change while running.
  if (!shaders_.create(&device, error)) {
    destroy();
    return false;
  }
  shaders_.add_embedded("cluster_mesh", shaders::k_cluster_mesh_spirv,
                        shaders::k_cluster_mesh_spirv_size);
  shaders_.add_embedded("cluster_cull", shaders::k_cluster_cull_spirv,
                        shaders::k_cluster_cull_spirv_size);
  shaders_.add_embedded("cluster_sw_raster", shaders::k_cluster_sw_raster_spirv,
                        shaders::k_cluster_sw_raster_spirv_size);
  shaders_.add_embedded("hiz_build", shaders::k_hiz_build_spirv, shaders::k_hiz_build_spirv_size);
  shaders_.add_embedded("cluster_vertex", shaders::k_cluster_vertex_spirv,
                        shaders::k_cluster_vertex_spirv_size);
  shaders_.add_embedded("cluster_vertex_indexed", shaders::k_cluster_vertex_indexed_spirv,
                        shaders::k_cluster_vertex_indexed_spirv_size);
  shaders_.add_embedded("vertex_expand", shaders::k_vertex_expand_spirv,
                        shaders::k_vertex_expand_spirv_size);
  shaders_.add_embedded("fold_args", shaders::k_fold_args_spirv, shaders::k_fold_args_spirv_size);
  add_resolve_modules(shaders_);  // the sixteen, as the early compile has them (early_pipelines.h)
  add_resolve_class_modules(shaders_);  // R373: named only; loaded under class_module alone
  shaders_.add_embedded("clas_records", shaders::k_clas_records_spirv,
                        shaders::k_clas_records_spirv_size);
  shaders_.add_embedded("tlas_references", shaders::k_tlas_references_spirv,
                        shaders::k_tlas_references_spirv_size);
  shaders_.add_embedded("clas_chunks", shaders::k_clas_chunks_spirv,
                        shaders::k_clas_chunks_spirv_size);
  shaders_.add_embedded("overlay", shaders::k_overlay_spirv, shaders::k_overlay_spirv_size);
  shaders_.add_embedded("frame_encode", shaders::k_frame_encode_spirv,
                        shaders::k_frame_encode_spirv_size);
  if (resolved_.edge_filter) {  // the encode's second module (R478)
    shaders_.add_embedded("frame_encode_edges", shaders::k_frame_encode_edges_spirv,
                          shaders::k_frame_encode_edges_spirv_size);
  }
  shaders_.add_embedded("frame_encode_look", shaders::k_frame_encode_look_spirv,
                        shaders::k_frame_encode_look_spirv_size);  // R472: loaded with a look alone
  if (resolved_.look && resolved_.edge_filter) {  // the look's second module: the two together
    shaders_.add_embedded("frame_encode_look_edges", shaders::k_frame_encode_look_edges_spirv,
                          shaders::k_frame_encode_look_edges_spirv_size);
  }
  shaders_.add_embedded("ray_visibility", shaders::k_ray_visibility_spirv,
                        shaders::k_ray_visibility_spirv_size);
  shaders_.add_embedded("resolve_half_sun", shaders::k_resolve_half_sun_spirv,
                        shaders::k_resolve_half_sun_spirv_size);
  embed_sun_alternate();
  AccumulationPass::embed(shaders_);  // R496: named at every load, loaded where one is drawn
  shaders_.add_embedded("resolve_classify", shaders::k_resolve_classify_spirv,
                        shaders::k_resolve_classify_spirv_size);
  shaders_.add_embedded("resolve_classify_water", shaders::k_resolve_classify_water_spirv,
                        shaders::k_resolve_classify_water_spirv_size);
  shaders_.add_embedded("gi_split", shaders::k_gi_split_spirv, shaders::k_gi_split_spirv_size);
  shaders_.add_embedded("gi_split_terrain", shaders::k_gi_split_terrain_spirv,
                        shaders::k_gi_split_terrain_spirv_size);
  shaders_.add_embedded("gi_update", shaders::k_gi_update_spirv, shaders::k_gi_update_spirv_size);
  shaders_.add_embedded("gi_update_terrain", shaders::k_gi_update_terrain_spirv,
                        shaders::k_gi_update_terrain_spirv_size);
  shaders_.add_embedded("deform", shaders::k_deform_spirv, shaders::k_deform_spirv_size);
  shaders_.add_embedded("deform_alloc", shaders::k_deform_alloc_spirv,
                        shaders::k_deform_alloc_spirv_size);
  // W222: the three with the walker's trail, which a session loads only with it on (trail_field.h).
  shaders_.add_embedded("deform_trail", shaders::k_deform_trail_spirv,
                        shaders::k_deform_trail_spirv_size);
  shaders_.add_embedded("deform_alloc_trail", shaders::k_deform_alloc_trail_spirv,
                        shaders::k_deform_alloc_trail_spirv_size);
  shaders_.add_embedded("clas_records_trail", shaders::k_clas_records_trail_spirv,
                        shaders::k_clas_records_trail_spirv_size);
  // R321: the bucketing pass without the field kinds, loaded only with renderer.trace.field_out.
  shaders_.add_embedded("clas_records_field_out", shaders::k_clas_records_field_out_spirv,
                        shaders::k_clas_records_field_out_spirv_size);
  shaders_.add_embedded("clas_records_trail_field_out",
                        shaders::k_clas_records_trail_field_out_spirv,
                        shaders::k_clas_records_trail_field_out_spirv_size);
  shaders_.add_embedded("pair_expand", shaders::k_pair_expand_spirv,
                        shaders::k_pair_expand_spirv_size);
  shaders_.add_embedded("motion", shaders::k_motion_spirv, shaders::k_motion_spirv_size);
  shaders_.add_embedded("alpha_coverage", shaders::k_alpha_coverage_spirv,
                        shaders::k_alpha_coverage_spirv_size);
  shaders_.add_embedded("opacity_micromap_bake", shaders::k_opacity_micromap_bake_spirv,
                        shaders::k_opacity_micromap_bake_spirv_size);
  add_drawn_only_shader();  // R226's module, loaded only under its switch
  add_water_reflect_shaders();  // R380's four, one of them loaded only under its switch
  add_live_fit_shader(shaders_);  // W241's, loaded only for a scene with a fitted body
  const std::string manifest = resolve_manifest_path(desc.shader_manifest);
  if (!manifest.empty()) {
    ENGINE_STARTUP_STAGE_DETAIL("shader manifest", manifest);
    if (!shaders_.load_manifest(manifest, error)) {
      destroy();
      return false;
    }
    ENGINE_LOG_INFO(log_renderer, "shader manifest", log::field("path", manifest));
  }
  // **The load's one batch** (R377; renderer.md, "Where pipelines are created"): the sky's tables,
  // everything `create_pipelines` makes and the overlay's two are recorded and compiled together at
  // its end, on the device's pool, where the sky's five and the overlay's two were made one at a
  // time before. `create_pipelines`' own batch nests in it. Nothing between here and the end uses a
  // pipeline; the bakes, which use theirs at once, run after it, and the frame passes'
  // registrations (`create_motion`) after them, because a nested registration's `valid()` guard
  // would see a recorded creation's null handle and record it twice.
  gfx::PipelineBatch load_batch(device);
  // The device's first-frame mark is the load's (pipeline_batch.h): a renderer made on a device
  // that has drawn frames counts its own load before its own first frame.
  gfx::begin_pipeline_load(device);
  // The scene's sky, when it names one (sky.h): its provider made through the registry, its tables'
  // buffers and pipelines, its stars. Nothing for a scene that names none.
  profiling::TraceStage sky_stage("sky");
  if (!sky_.create(device, scene.data(), shaders_, error)) {
    destroy();
    return false;
  }
  sky_stage.end();
  // The ground's surface time, which the GPU scene keeps for a terrain with a detail block and a
  // moving terrain's motion updates every frame: a terrain with neither starts it here, at the
  // scene's own time, so a summary reads the ground's hour. The sky no longer stands on it — it
  // stands at the frame's own hour (clocks.h) — but whoever reports the ground's time still does.
  if (sky_.active() && scene.data().terrain.enabled && !scene.ground_detail()) {
    scene.set_ground_time(scene.data().terrain.time_s);
  }

  graph_ = new gfx::RenderGraph(device);  // shared by the slots: its views retire by slot (F34)
  graph_->set_frames(&frames_);
  bool recorded = create_pipelines(error, /*take_early=*/false) &&
                  overlay_.create(device, scene.bindless(), shaders_, desc_.color_format,
                                  desc_.frames_in_flight, error);
  if (recorded) {
    // The compile itself, a stage of its own: "pipelines" is now the recording. The early resolve
    // is taken after it, so the batch compiled beside the early compile (renderer.md, "Where
    // pipelines are created").
    ENGINE_STARTUP_STAGE("pipelines compile");
    recorded = load_batch.end(error) && take_early_resolve(error);
  }
  // R402: the pipeline queue, after the load's own list, for what a tile's mesh brings in play.
  if (recorded) recorded = create_pipeline_queue(error);
  if (!recorded || !scene.bake_shadow_coverage(shaders_, error) ||
      !scene.bake_micromaps(shaders_, error) ||
      !targets_.create(device, views_, targets_hiz_wanted(), targets_depth_wanted(),
                       (resolve_diagnose_ & gfx::k_resolve_diagnose_sun_pass) != 0u,
                       water_reflect_pass_, error) ||
      !create_color_target(error) || !create_shadow_maps(error) || !create_motion(error)) {
    destroy();
    return false;
  }
  // The world-space cache (R69): made here, once, at the size `renderer.gi.cache_mib` gives, so no
  // frame allocates for it; its first frame's fold clears it.
  if (pipelines_.gi_sample.pipeline.valid()) {
    gi_count_ = gfx::gi_cell_count(resolved_.gi_cache_bytes);
    // R331's diagnostic: a pad first, so the cache's allocation follows it (frame-waits-on-the-
    // card.md §14); with `renderer.gi.cache_pad_mib` 0 nothing is made and the load is as it was.
    if (resolved_.gi_cache_pad_bytes > 0 &&
        !gfx::create_buffer(device, resolved_.gi_cache_pad_bytes, gfx::BufferUsage::Storage, false,
                            gi_pad_, error)) {
      destroy();
      return false;
    }
    // The split's hits behind the cells and the guides (gi_cache.h, "The bounce in two passes").
    const u64 gi_bytes =
        gfx::gi_buffer_bytes(gi_count_, resolved_.gi_guide) + resolved_.gi_tail_bytes(view_count());
    gfx::BufferUsage gi_usage = gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
    if (resolved_.gi_split) gi_usage = gi_usage | gfx::BufferUsage::Indirect;
    if (!gfx::create_buffer(device, gi_bytes, gi_usage, false, gi_cache_, error)) {
      destroy();
      return false;
    }
    // Where the cache lies, so a flight's level can be read beside it (R331).
    ENGINE_LOG_INFO(log_renderer, "gi cache made", log::field("cells", u64{gi_count_}),
                    log::field("bytes", gi_cache_.size),
                    log::field("hit_list_bytes",
                               resolved_.gi_split ? gi_cache_.size - gi_hit_block_at(0) : u64{0}),
                    log::field("address", gi_cache_.address),
                    log::field("pad_bytes", resolved_.gi_cache_pad_bytes));
    gi_reset_ = true;
    // The crowns' priors (stage 7): each mesh's own shade, from its own leaves, once.
    // Measured by the scene at its upload (T138), so a host that released the float positions
    // since still has them; built here only where the scene's settings did not ask for them.
    CrownPriorTable built_here;
    if (resolved_.gi_crown_prior && !scene.crown_priors_built())
      build_crown_priors(scene.data(), built_here);
    if (resolved_.gi_crown_prior &&
        !upload_crown_priors(device, scene.crown_priors_built() ? scene.crown_priors() : built_here,
                             gi_crowns_, gi_crown_count_, error)) {
      destroy();
      return false;
    }
  }
  // The surfaces that face the sky (S105; renderer.md, "The ground takes the picture's cut in every
  // cascade"): measured once from the load's cones, for whichever frame cuts its cascades by their
  // texels (a word a mesh, so it is made whatever the settings are now). The scene measured it at
  // its upload (T138), before a host could release the positions it is measured from.
  {
    const std::span<const u32> sky = scene.sky_facing();
    const u32 meshes = scene.sky_facing_count();
    ENGINE_LOG_INFO(log_renderer, "meshes that face the sky", log::field("meshes", meshes),
                    log::field("of", static_cast<u64>(sky.size())));
    if (meshes > 0) {
      if (!gfx::upload_buffer(device, sky.data(), u64{sky.size()} * sizeof(u32),
                              gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress,
                              sky_facing_, error)) {
        destroy();
        return false;
      }
      sky_facing_count_ = static_cast<u32>(sky.size());
    }
  }
  // The caster rungs (G274; flora_motion.h, `caster_rung_meshes`): a float a mesh, uploaded only
  // where a mesh carries one, and read only by a frame with G269's coarser cut.
  if (scene.caster_rung_count() > 0) {
    const std::span<const f32> rungs = scene.caster_rungs();
    if (!gfx::upload_buffer(device, rungs.data(), u64{rungs.size()} * sizeof(f32),
                            gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress,
                            caster_rungs_, error)) {
      destroy();
      return false;
    }
    caster_rung_count_ = static_cast<u32>(rungs.size());
  }
  // Each mesh's own canopy (G304; flora_motion.h, `canopy_area_meshes`): two floats each, uploaded
  // only where a mesh states one and the pipelines carry the law's term.
  if (scene.canopy_area_count() > 0 && sward_canopy_term()) {
    const std::span<const gfx::CanopyArea> areas = scene.canopy_areas();
    if (!gfx::upload_buffer(device, areas.data(), u64{areas.size()} * sizeof(gfx::CanopyArea),
                            gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress,
                            canopy_areas_, error)) {
      destroy();
      return false;
    }
  }
  cull_instances_ = new CullInstances;  // R16, R173: its buffers come with the first frame
  cull_instances_->bind(pipelines_.cull_instances, pipelines_.fold, pipelines_.mesh_bounds,
                        device.caps(), timer_);
  cull_instances_->bind_nodes(pipelines_.cull_nodes, pipelines_.cull_node_instances,
                              pipelines_.cull_node_measure, pipelines_.cull_node_guard);
  if (!create_live_fit(error)) {  // W241: nothing for a scene with no fitted body
    destroy();
    return false;
  }
  fill_view_layout();
  sample_gpu_memory();
  return true;
}

bool SceneRenderer::device_memory(gfx::MemoryBudget& out) const noexcept {
  out = gfx::MemoryBudget{};
  return device_ != nullptr && read_device_memory(*device_, {}, out);
}

// A driver query, so it is not in the frame path: the caller samples it around a run. It
// survives reset_stats() being called between runs only because every caller samples again.
void SceneRenderer::sample_gpu_memory() noexcept {
  gfx::MemoryBudget budget;
  if (!device_memory(budget)) return;
  constexpr u64 k_mib = 1024 * 1024;
  stats_.gpu_memory.valid = budget.valid;
  stats_.gpu_memory.budget_mib = budget.budget_bytes / k_mib;
  stats_.gpu_memory.used_mib = budget.used_bytes / k_mib;
  stats_.gpu_memory.device_local_total_mib = budget.device_local_bytes / k_mib;
}

// The sun's depth atlas, its view, and the sampler the resolve gathers it through, registered in
// the scene's bindless set. Nearest filtering and clamping: the resolve reads texels, never a
// filtered value, because it compares every texel of its footprint against its own reference
// (visibility_resolve.slang, `cascade_visibility`).
bool SceneRenderer::create_shadow_maps(std::string* error) {
  if (!resolved_.csm) return true;
  const gfx::Device& device = *device_;
  const u32 cascades = scene_->shadow_cascades();
  const u32 tiles = shadow_atlas_tiles(cascades, resolved_.lamp_maps);  // the lamps' square (R461)
  const u32 map = resolved_.settings.shadow_map;
  gfx::BindlessSet& bindless = scene_->bindless();
  if (!gfx::create_image_2d(device, map * tiles, map, k_shadow_format,
                            gfx::ImageUsage::DepthStencilAttachment | gfx::ImageUsage::Sampled,
                            shadow_atlas_, error) ||
      !gfx::create_image_view(device, shadow_atlas_, shadow_view_, error) ||
      !gfx::create_sampler(device, gfx::Filter::Nearest, shadow_sampler_, error)) {
    return false;
  }
  shadow_texture_slot_ = bindless.add_sampled_image(shadow_view_, gfx::ImageLayout::ShaderReadOnly);
  shadow_sampler_slot_ = bindless.add_sampler(shadow_sampler_);
  if (shadow_texture_slot_ == gfx::BindlessSet::k_invalid_slot ||
      shadow_sampler_slot_ == gfx::BindlessSet::k_invalid_slot) {
    if (error != nullptr) *error = "no bindless slot for the shadow atlas";
    return false;
  }
  ENGINE_LOG_INFO(log_renderer, "cascaded shadow maps", log::field("cascades", cascades),
                  log::field("texels", map), log::field("lamp_maps", resolved_.lamp_maps),
                  log::field("atlas_bytes", u64{map} * map * tiles * sizeof(f32)));
  return true;
}

// R405 (scene_renderer_swap.cpp): each slot's cull block and statistics block, which `create`
// sized by the cascades, made again for `cascades`, every new one before any old one goes; the
// device is idle. A statistics block starts zeroed, as at `create`, so a frame recorded before the
// swap and folded after it folds zeros.
bool SceneRenderer::make_cascade_blocks(u32 cascades, std::string* error) {
  const gfx::Device& device = *device_;
  const u32 views = views_.size();
  constexpr gfx::BufferUsage k_address =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  const u64 stat_bytes = gi_stat_offset(views, cascades) + sizeof(u32) * gfx::k_gi_stat_block_words;
  const u32 slots = static_cast<u32>(params_.size());
  Vector<gfx::BufferResource> params(slots, gfx::BufferResource{});
  Vector<gfx::BufferResource> stats(slots, gfx::BufferResource{});
  bool ok = true;
  for (u32 slot = 0; slot < slots && ok; ++slot) {
    ok = gfx::create_buffer(device,
                            sizeof(gfx::CullParams) * (2 * views + cascades) +
                                u64{views} * gfx::k_hidden_words * sizeof(u32),
                            k_address, true, params[slot], error) &&
         gfx::create_buffer(device, stat_bytes, gfx::BufferUsage::TransferDst, true, stats[slot],
                            error);
    if (ok) std::memset(stats[slot].mapped, 0, stat_bytes);
  }
  for (u32 slot = 0; slot < slots; ++slot) {
    gfx::destroy_buffer(device, ok ? params_[slot] : params[slot]);
    gfx::destroy_buffer(device, ok ? stat_blocks_[slot] : stats[slot]);
    if (ok) {
      params_[slot] = params[slot];
      stat_blocks_[slot] = stats[slot];
    }
  }
  return ok;
}

// The GPU is idle (destroy waits), so the slots are released as of now.
void SceneRenderer::destroy_shadow_maps() noexcept {
  if (device_ == nullptr) return;
  if (scene_ != nullptr && scene_->valid()) {
    gfx::BindlessSet& bindless = scene_->bindless();
    if (shadow_texture_slot_ != gfx::BindlessSet::k_invalid_slot)
      bindless.release_sampled_image(shadow_texture_slot_, 0);
    if (shadow_sampler_slot_ != gfx::BindlessSet::k_invalid_slot)
      bindless.release_sampler(shadow_sampler_slot_, 0);
    bindless.recycle(0);
  }
  shadow_texture_slot_ = shadow_sampler_slot_ = gfx::BindlessSet::k_invalid_slot;
  gfx::destroy_sampler(*device_, shadow_sampler_);
  gfx::destroy_image_view(*device_, shadow_view_);
  if (shadow_atlas_.image.valid()) gfx::destroy_image(*device_, shadow_atlas_);
  shadow_sampler_ = {};
  shadow_view_ = {};
  shadow_atlas_ = gfx::ImageResource{};
  cascades_ = ShadowCascades{};
  // R461: with the switch off nothing writes these again, and a frame records a run a lamp in them.
  lamp_maps_ = LampShadowMaps{};
  stats_.lamp_maps = stats_.lamp_maps_too_wide = 0;
}

// ---- frame passes (frame_pass.h, renderer.md "Frame passes") ------------------------------------

// The resolve into the linear image — the same module and entry point as the frame's own resolve,
// for a float target — and the encode out of it into the frame's target's format.
bool SceneRenderer::create_frame_pass_pipelines(std::string* error) {
  const gfx::Device& device = *device_;
  if (pipelines_.resolve_linear.valid()) gfx::destroy_pipeline(device, pipelines_.resolve_linear);
  if (pipelines_.encode.valid()) gfx::destroy_pipeline(device, pipelines_.encode);
  pipelines_.resolve_linear = pipelines_.encode = {};
  gfx::GraphicsPipelineDesc resolve_desc;
  gfx::GraphicsPipelineDesc encode_desc;
  if (!describe_frame_pass_pipelines(resolve_desc, encode_desc, error)) return false;
  gfx::PipelineBatch batch(device);  // the two side by side (pipeline_batch.h)
  return gfx::create_graphics_pipeline(device, resolve_desc, pipelines_.resolve_linear, error) &&
         gfx::create_graphics_pipeline(device, encode_desc, pipelines_.encode, error) &&
         batch.end(error);
}

// The two as described, for the creation above and for the switch in play, which makes them on a
// thread of its own (R496): the library is asked here, on the frame's thread, for both.
bool SceneRenderer::describe_frame_pass_pipelines(gfx::GraphicsPipelineDesc& resolve_desc,
                                                  gfx::GraphicsPipelineDesc& encode_desc,
                                                  std::string* error) {
  const ResolvePipelineChoice resolve_choice =  // R377: the frame's own resolve's choice
      resolve_pipeline_choice(pipeline_facts(), resolved_.shadows, resolve_diagnose_);
  const gfx::Shader* resolve = shaders_.get(resolve_choice.module, error);
  const char* const encode_module =
      resolved_.look ? "frame_encode" : frame_encode_module(resolved_);
  const gfx::Shader* encode = resolve != nullptr ? shaders_.get(encode_module, error) : nullptr;
  if (encode == nullptr) return false;
  gfx::BindlessSet& bindless = scene_->bindless();
  resolve_desc = resolve_desc_of(*resolve, resolve_choice.specialization, k_frame_pass_format,
                                 bindless.pipeline_layout());
  encode_desc.vertex = encode->module;
  encode_desc.vertex_entry = "vs_encode";
  encode_desc.fragment = encode->module;
  encode_desc.fragment_entry = "fs_encode";
  encode_desc.layout = bindless.pipeline_layout();
  encode_desc.color_format = desc_.color_format;
  // R472: with a look the fragment stage is the look's module (the one that filters too, with the
  // edge filter on), its numbers constants of it; without one this description is what it was.
  if (resolved_.look) {
    const gfx::Shader* look = shaders_.get(frame_encode_look_module(resolved_), error);
    if (look == nullptr) return false;
    encode_desc.fragment = look->module;
    encode_desc.fragment_entry = "fs_encode_look";
    encode_desc.specialization = look_specialization(gfx::look_terms(resolved_.look_numbers));
  }
  return true;
}

// The target's size, a colour attachment for the resolve, a storage image for the passes and a
// sampled one for the encode; registered in the scene's bindless set at both bindings.
bool SceneRenderer::create_linear_target(std::string* error) {
  destroy_linear_target();
  linear_refusal_ = MemoryRefusal{};
  const gfx::Device& device = *device_;
  AccumulationExtent extent;  // R495: its bytes are the accumulation's too (accumulation_need.h)
  extent.width = width_;
  extent.height = height_;
  extent.linear = true;
  const AccumulationMemory image = accumulation_memory(AccumulationPart::Linear, extent);
  if (!gfx::create_image_2d(
          device, image.width, image.height, image.format,
          gfx::ImageUsage::ColorAttachment | gfx::ImageUsage::Storage | gfx::ImageUsage::Sampled,
          linear_, error)) {
    linear_refusal_ = MemoryRefusal{image.name, image.bytes};
    return false;
  }
  if (!gfx::create_image_view(device, linear_, linear_view_, error)) return false;
  gfx::BindlessSet& bindless = scene_->bindless();
  linear_storage_slot_ = bindless.add_storage_image(linear_view_);
  linear_sampled_slot_ = bindless.add_sampled_image(linear_view_, gfx::ImageLayout::ShaderReadOnly);
  if (linear_storage_slot_ == gfx::BindlessSet::k_invalid_slot ||
      linear_sampled_slot_ == gfx::BindlessSet::k_invalid_slot) {
    if (error != nullptr) *error = "no bindless slot for the frame passes' colour image";
    return false;
  }
  return true;
}

// The device is idle (every caller waits first), so the slots are released as of now.
void SceneRenderer::destroy_linear_target() noexcept {
  if (device_ == nullptr) return;
  if (scene_ != nullptr && scene_->valid()) {
    gfx::BindlessSet& bindless = scene_->bindless();
    if (linear_storage_slot_ != gfx::BindlessSet::k_invalid_slot)
      bindless.release_storage_image(linear_storage_slot_, 0);
    if (linear_sampled_slot_ != gfx::BindlessSet::k_invalid_slot)
      bindless.release_sampled_image(linear_sampled_slot_, 0);
    bindless.recycle(0);
  }
  linear_storage_slot_ = linear_sampled_slot_ = gfx::BindlessSet::k_invalid_slot;
  gfx::destroy_image_view(*device_, linear_view_);
  if (linear_.image.valid()) gfx::destroy_image(*device_, linear_);
  linear_view_ = {};
  linear_ = gfx::ImageResource{};
}

// The overlay's UI layer (overlay.h): the target's size in the layer's format, a colour attachment
// the overlay draws into and a sampled image the encode reads, at one bindless slot.
bool SceneRenderer::create_ui_layer(std::string* error) {
  destroy_ui_layer();
  const gfx::Device& device = *device_;
  if (!gfx::create_image_2d(device, width_, height_, k_overlay_layer_format,
                            gfx::ImageUsage::ColorAttachment | gfx::ImageUsage::Sampled, ui_layer_,
                            error) ||
      !gfx::create_image_view(device, ui_layer_, ui_layer_view_, error)) {
    destroy_ui_layer();
    return false;
  }
  ui_layer_slot_ =
      scene_->bindless().add_sampled_image(ui_layer_view_, gfx::ImageLayout::ShaderReadOnly);
  if (ui_layer_slot_ == gfx::BindlessSet::k_invalid_slot) {
    if (error != nullptr) *error = "no bindless slot for the overlay's UI layer";
    destroy_ui_layer();
    return false;
  }
  return true;
}

// Every caller has waited for the device, or the layer was never drawn.
void SceneRenderer::destroy_ui_layer() noexcept {
  if (device_ == nullptr) return;
  if (ui_layer_slot_ != gfx::BindlessSet::k_invalid_slot && scene_ != nullptr && scene_->valid()) {
    scene_->bindless().release_sampled_image(ui_layer_slot_, 0);
    scene_->bindless().recycle(0);
  }
  ui_layer_slot_ = gfx::BindlessSet::k_invalid_slot;
  gfx::destroy_image_view(*device_, ui_layer_view_);
  if (ui_layer_.image.valid()) gfx::destroy_image(*device_, ui_layer_);
  ui_layer_view_ = {};
  ui_layer_ = gfx::ImageResource{};
}

// R389: the scene's webs as images, one each at its own bindless slot, and the fire set's lamps
// bound to them. A texel is the half `resample_web` rounded, widened to a float exactly — the RHI
// names no single-channel 16-bit format, and the 64 KiB a fixture this costs over the halves'
// 32 KiB buys the same values. Nothing in flight reads them (they did not exist).
bool SceneRenderer::create_lamp_webs(std::string* error) {
  destroy_lamp_webs();
  const Vector<LampWeb>& webs = scene_->data().lamp_webs;
  if (webs.empty()) return true;
  constexpr u32 k_texels = gfx::k_web_rows * gfx::k_web_columns;
  Vector<f32> texels;
  texels.resize(k_texels, 0.0f);
  lamp_web_images_.reserve(webs.size());
  lamp_web_slots_.reserve(webs.size());
  for (const LampWeb& web : webs) {
    if (web.image.halves.size() != k_texels) {
      if (error != nullptr) *error = web.path + ": a web's image is not 129 x 128";
      destroy_lamp_webs();
      return false;
    }
    for (u32 i = 0; i < k_texels; ++i)
      texels[i] = geometry::f16_to_f32(web.image.halves[i]);
    lamp_web_images_.push_back(LampWebImage{});
    LampWebImage& made = lamp_web_images_.back();
    const u64 bytes = u64{k_texels} * sizeof(f32);
    if (!gfx::upload_image_2d(*device_, gfx::k_web_columns, gfx::k_web_rows, gfx::Format::R32Sfloat,
                              texels.data(), bytes, made.image, error) ||
        !gfx::create_image_view(*device_, made.image, made.view, error)) {
      destroy_lamp_webs();
      return false;
    }
    made.slot = scene_->bindless().add_sampled_image(made.view, gfx::ImageLayout::ShaderReadOnly);
    if (made.slot == gfx::BindlessSet::k_invalid_slot || made.slot > gfx::k_web_max_slot) {
      if (error != nullptr) *error = web.path + ": no bindless slot for a lamp's web";
      destroy_lamp_webs();
      return false;
    }
    lamp_web_slots_.push_back(made.slot);
  }
  fires_.bind_webs(std::span<const u32>(lamp_web_slots_.data(), lamp_web_slots_.size()));
  return true;
}

// Every caller has waited for the device, or no frame read the webs.
void SceneRenderer::destroy_lamp_webs() noexcept {
  if (device_ != nullptr) {
    const bool bound = scene_ != nullptr && scene_->valid();
    bool released = false;
    for (LampWebImage& made : lamp_web_images_) {
      if (made.slot != gfx::BindlessSet::k_invalid_slot && bound) {
        scene_->bindless().release_sampled_image(made.slot, 0);
        released = true;
      }
      gfx::destroy_image_view(*device_, made.view);
      if (made.image.image.valid()) gfx::destroy_image(*device_, made.image);
    }
    if (released) scene_->bindless().recycle(0);
  }
  lamp_web_images_.clear();
  lamp_web_slots_.clear();
}

// **The images the lamps throw** (R459; renderer.md, "A lamp's picture"): one sampled image a slide
// of the scene's `lamp_slides`, its whole mip chain, and a sampler for each of the two ways a slide
// ends at its border, made only where one is read. Nothing in flight reads them.
bool SceneRenderer::create_lamp_slides(std::string* error) {
  destroy_lamp_slides();
  const Vector<LampSlide>& slides = scene_->data().lamp_slides;
  if (slides.empty()) return true;
  gfx::BindlessSet& bindless = scene_->bindless();
  lamp_slide_images_.reserve(slides.size());
  lamp_slide_slots_.reserve(slides.size());
  for (const LampSlide& slide : slides) {
    const u32 levels = slide.texture.levels.size();
    if (levels == 0) {
      if (error != nullptr) *error = "picture.image: " + slide.path + ": was not built at the load";
      destroy_lamp_slides();
      return false;
    }
    LampSampler& sampler = lamp_slide_samplers_[slide.repeat ? 1 : 0];
    if (sampler.slot == gfx::BindlessSet::k_invalid_slot) {
      gfx::SamplerDesc how;
      how.address_u = slide.repeat ? gfx::SamplerAddressMode::Repeat
                                   : gfx::SamplerAddressMode::ClampToEdge;
      how.address_v = how.address_u;
      if (!gfx::create_sampler(*device_, how, sampler.sampler, error)) {
        destroy_lamp_slides();
        return false;
      }
      sampler.slot = bindless.add_sampler(sampler.sampler);
    }
    Vector<gfx::ImageLevelData> chain;
    chain.reserve(levels);
    for (u32 level = 0; level < levels; ++level) {
      const std::span<const u8> bytes = slide.texture.level_bytes(level);
      chain.push_back(gfx::ImageLevelData{bytes.data(), bytes.size()});
    }
    lamp_slide_images_.push_back(LampWebImage{});
    LampWebImage& made = lamp_slide_images_.back();
    if (!gfx::upload_image_2d_levels(
            *device_, slide.texture.width, slide.texture.height,
            detail::built_texture_format(slide.texture),
            std::span<const gfx::ImageLevelData>(chain.data(), chain.size()), made.image, error) ||
        !gfx::create_image_view(*device_, made.image, made.view, error)) {
      destroy_lamp_slides();
      return false;
    }
    made.slot = bindless.add_sampled_image(made.view, gfx::ImageLayout::ShaderReadOnly);
    if (made.slot == gfx::BindlessSet::k_invalid_slot ||
        sampler.slot == gfx::BindlessSet::k_invalid_slot) {
      if (error != nullptr)
        *error = "picture.image: " + slide.path + ": no bindless slot for a lamp's picture";
      destroy_lamp_slides();
      return false;
    }
    lamp_slide_slots_.push_back(LampSlideSlots{made.slot, sampler.slot});
  }
  return true;
}

// Every caller has waited for the device, or no frame read the slides.
void SceneRenderer::destroy_lamp_slides() noexcept {
  if (device_ != nullptr) {
    const bool bound = scene_ != nullptr && scene_->valid();
    bool released = false;
    for (LampWebImage& made : lamp_slide_images_) {
      if (made.slot != gfx::BindlessSet::k_invalid_slot && bound) {
        scene_->bindless().release_sampled_image(made.slot, 0);
        released = true;
      }
      gfx::destroy_image_view(*device_, made.view);
      if (made.image.image.valid()) gfx::destroy_image(*device_, made.image);
    }
    for (LampSampler& made : lamp_slide_samplers_) {
      if (made.slot != gfx::BindlessSet::k_invalid_slot && bound) {
        scene_->bindless().release_sampler(made.slot, 0);
        released = true;
      }
      gfx::destroy_sampler(*device_, made.sampler);
    }
    if (released) scene_->bindless().recycle(0);
  }
  for (LampSampler& made : lamp_slide_samplers_)
    made = LampSampler{};
  lamp_slide_images_.clear();
  lamp_slide_slots_.clear();
}

// The frame's lamps into the light array (`add_lamp_lights`), and behind the array's grid the
// records of the pictures they throw at the world's clock (R459). Without a pictured lamp in the
// scene it is the one call it was, and the slot has no room behind the grid to write.
u32 SceneRenderer::light_lamps(const FrameDesc& frame, FrameLighting& lighting, u8* resolve_bytes,
                               u32 views) noexcept {
  const u32 first = lighting.light_count;
  const u32 added = add_lamp_lights(frame_lamps_, frame.camera.position, lighting);
  if (!lamp_pictures_ || added == 0u) return added;
  const SceneData& data = scene_->data();
  void* behind = resolve_bytes + lamp_picture_offset(views, resolved_.lamp_maps, decals_.room());
  auto* records = static_cast<gfx::LampPicture*>(behind);
  const u32 written = write_lamp_pictures(
      std::span<const FrameFire>(frame_lamps_.data(), frame_lamps_.size()),
      std::span<const LampPictureDesc>(data.lamp_pictures.data(), data.lamp_pictures.size()),
      std::span<const LampSlide>(data.lamp_slides.data(), data.lamp_slides.size()),
      std::span<const LampSlideSlots>(lamp_slide_slots_.data(), lamp_slide_slots_.size()),
      frame.world_time_s, first,
      static_cast<u32>(lamp_picture_steps_to(views, resolved_.lamp_maps, decals_.room())), lighting,
      std::span<gfx::LampPicture>(records, k_max_lamps));
  scene_->transfer().add(TransferPath::Lights, u64{written} * sizeof(gfx::LampPicture));
  return added;
}

// The first HDR frame with an overlay makes what its composite needs: the UI layer, and the frame
// passes' linear image and pipelines when no pass made them. Nothing in flight reads any of them
// (they did not exist), so nothing waits; every later frame finds them made.
bool SceneRenderer::ensure_ui_layer(std::string* error) {
  if (!pipelines_.encode.valid() &&
      (!create_frame_pass_pipelines(error) || !create_resolve_class_pipelines(true, error))) {
    return false;
  }
  if (!linear_.image.valid() && !create_linear_target(error)) {
    destroy_linear_target();
    return false;
  }
  return ui_layer_.image.valid() || create_ui_layer(error);
}

bool SceneRenderer::add_frame_pass(FramePassStage stage, FramePassFn fn, void* user,
                                   const char* zone, std::string* error) {
  ENGINE_ASSERT(!recording_, "add_frame_pass between begin_frame and submit_frame");
  if (fn == nullptr || zone == nullptr) {
    if (error != nullptr) *error = "a frame pass needs a function and a timer zone";
    return false;
  }
  if (frame_pass_count_ >= k_max_frame_passes) {
    if (error != nullptr) *error = "the renderer holds no more frame passes";
    return false;
  }
  if (frame_pass_count_ == 0 && !linear_.image.valid()) {
    frames_.wait_idle();
    if (!create_frame_pass_pipelines(error) || !create_resolve_class_pipelines(true, error) ||
        !create_linear_target(error)) {
      destroy_linear_target();
      return false;
    }
  }
  // Kept in the stages' order, and in the order registered within one: a pass that composites
  // light registered after the reconstruction still runs before it.
  u32 at = frame_pass_count_++;
  for (; at > 0 && frame_passes_[at - 1].stage > stage; --at)
    frame_passes_[at] = frame_passes_[at - 1];
  frame_passes_[at] = FramePassEntry{stage, fn, user, zone};
  return true;
}

void SceneRenderer::remove_frame_pass(FramePassFn fn, void* user) noexcept {
  ENGINE_ASSERT(!recording_, "remove_frame_pass between begin_frame and submit_frame");
  for (u32 i = 0; i < frame_pass_count_; ++i) {
    if (frame_passes_[i].fn != fn || frame_passes_[i].user != user) continue;
    frames_.wait_idle();
    for (u32 j = i + 1; j < frame_pass_count_; ++j)
      frame_passes_[j - 1] = frame_passes_[j];
    --frame_pass_count_;
    if (!linear_wanted()) destroy_linear_target();
    return;
  }
}

// **Sampling over time's inputs** (motion_pass.h; renderer.md, "Sampling over time: the inputs"):
// made only under `renderer.reconstruction.inputs`, so a renderer without it holds a null pointer
// and nothing else of this.
// The texture residency's feedback (R172 stage 2; texture_feedback.h): one pixel in sixteen of
// every view's visibility buffer, recorded after the resolve and never through the linear image, so
// a frame that registers no frame pass still draws straight into its target.
bool SceneRenderer::record_texture_residency(gfx::RenderGraph& graph, u32 slot, u64 frame_index,
                                             gfx::RgBuffer visibility, u32 view_count,
                                             const FramePassView* views, const gfx::FrameEye& eye,
                                             std::string* error) {
  FramePassContext sparse;
  sparse.graph = &graph;
  sparse.timer = &timer_;
  sparse.bindless = &scene_->bindless();
  sparse.slot = slot;
  sparse.frame_index = frame_index;
  sparse.visibility = visibility;
  sparse.view_count = view_count;
  sparse.views = views;
  sparse.gpu_eye = eye;
  return texture_residency_->record(sparse, error);
}

bool SceneRenderer::create_motion(std::string* error) {
  // R377: the passes the load registers compile in one batch — the exposure's two, the feedback's,
  // the residency's, `accumulate`, and the first registration's linear resolve, encode and class
  // twins — where `accumulate` and the rest were made one at a time before. Safe because each
  // creation below runs once: only the first registration makes the frame passes' pipelines
  // (`add_frame_pass`), and nothing here uses a pipeline before a frame records. A provider's
  // creation (`create_reconstruction`) is its own and runs after the end.
  gfx::PipelineBatch batch(*device_);
  // **The look** (renderer.md, "The look"; R472): no pass, so nothing registers it; the linear image
  // and the two pipelines a frame pass would have made are made here, and a pass registered after
  // finds them. The class twins of the linear resolve are `create_pipelines`' (`linear_wanted`).
  if (resolved_.look) {
    if (!create_frame_pass_pipelines(error) || !create_linear_target(error)) return false;
    const gfx::LookNumbers& n = resolved_.look_numbers;
    ENGINE_LOG_INFO(log_renderer, "look", log::field("toe", n.toe),
                    log::field("contrast", n.contrast), log::field("shoulder", n.shoulder),
                    log::field("fade", n.fade));
  }
  // **The eye's adaptation** (exposure_pass.h; renderer.md, "Exposure: the eye's adaptation"): a
  // frame pass of the renderer's own when the tunable or the scene's sky asks for it, and nothing
  // otherwise.
  if (const ExposureOptions options = exposure_options_from_tunables();
      options.adapt || (sky_.active() && sky_.entry().exposure == scene::SkyExposure::Adapted)) {
    exposure_ = new ExposurePass;
    if (!exposure_->create(*device_, *scene_, shaders_, desc_.frames_in_flight, options, error) ||
        !add_frame_pass(FramePassStage::Exposure, &ExposurePass::record_thunk, exposure_,
                        "exposure", error)) {
      return false;
    }
  }
  // **White balance** (white_balance_pass.h; renderer.md, "White balance"; R391, R400): a frame
  // pass of the renderer's own where the run or the scene names a white, and nothing at all where
  // neither does.
  if (resolved_.white != gfx::DisplayWhite::Off) {
    white_balance_ = new WhiteBalancePass;
    if (!white_balance_->create(*device_, *scene_, shaders_, desc_.frames_in_flight,
                                resolved_.white, resolved_.white_degree,
                                white_balance_reads_sky(resolved_, sky_.active()), error) ||
        !add_frame_pass(FramePassStage::Exposure, &WhiteBalancePass::record_thunk, white_balance_,
                        "white balance", error)) {
      return false;
    }
  }
  // **Glare** (glare_pass.h; renderer.md, "Glare"; R473): the last frame pass whatever is
  // registered after it, by its stage, and nothing at all where `renderer.display.glare` is off.
  if (resolved_.glare != Glare::Off) {
    glare_ = new GlarePass;
    if (!glare_->create(*device_, *scene_, shaders_, views_, desc_.frames_in_flight,
                        resolved_.glare_surfaces, error) ||
        !add_frame_pass(FramePassStage::Finished, &GlarePass::record_thunk, glare_, "glare",
                        error)) {
      return false;
    }
  }
  // **The edge filter** (edge_filter_pass.h; renderer.md, "The edge filter"; R478): a frame pass
  // that names the views to the encode and draws nothing itself.
  if (resolved_.edge_filter) {
    edge_filter_ = new EdgeFilterPass;
    if (!edge_filter_->create(*device_, desc_.frames_in_flight, error) ||
        !add_frame_pass(FramePassStage::Exposure, &EdgeFilterPass::record_thunk, edge_filter_,
                        "edge filter", error)) {
      return false;
    }
  }
  // The texture feedback (texture_feedback.h; texture.md, "Levels resident by what the frame
  // samples"): a measurement, a frame pass of its own, only when the tunable names a file.
  if (const std::string feedback = TextureFeedback::path_wanted(); !feedback.empty()) {
    texture_feedback_ = new TextureFeedback;
    if (!texture_feedback_->create(*device_, *scene_, shaders_, desc_.frames_in_flight, feedback,
                                   error) ||
        !add_frame_pass(FramePassStage::AfterResolve, &TextureFeedback::record_thunk,
                        texture_feedback_, "texture feedback", error)) {
      return false;
    }
  }
  // The residency's own (R172 stage 2): whenever the scene's textures have a ceiling, at every
  // frame and not only over it, so the history is there when the pressure comes.
  if (u32 first = 0, count = 0; scene_->texture_residency_run(first, count)) {
    texture_residency_ = new TextureFeedback;
    if (!texture_residency_->create_residency(*device_, *scene_, shaders_, desc_.frames_in_flight,
                                              error)) {
      return false;
    }
  }
  if (!resolved_.reconstruction_inputs) return batch.end(error);
  // **The engine's own accumulation** (accumulation_pass.h; renderer.md, "Sampling over time: the
  // accumulation"), only under `renderer.reconstruction.accumulation`; where the card's budget or
  // the device has no room for it the renderer goes on without it (R495; accumulation_off.h). The
  // batch ends first whatever was refused: it holds the address of the pass's own pipeline until
  // then.
  if (resolved_.accumulation != Accumulation::Off) {
    std::string why;
    const bool made = accumulation_fits(resolved_, false, &why) && create_accumulation(&why);
    return batch.end(error) && (made || fall_from_accumulation(why, error));
  }
  if (!create_inputs(error)) return false;
  // **A provider named outright** (reconstruction_pass.h; renderer.md, "Sampling over time: a
  // reconstruction provider"; R159), through the same stage as the engine's own.
  if (resolved_.reconstruction_provider[0] != '\0')
    return batch.end(error) && create_reconstruction(error);
  return batch.end(error);
}

bool SceneRenderer::create_inputs(std::string* error) {
  motion_ = new MotionPass;
  if (!motion_->create(*device_, *scene_, views_, desc_.frames_in_flight, error)) return false;
  // What the inputs keep on the device, said once at load (renderer.md, "Sampling over time: the
  // inputs"), so a host's log carries the figure its summary does not.
  ENGINE_LOG_INFO(log_renderer, "sampling over time's inputs",
                  log::field("device_bytes", motion_->device_bytes()),
                  log::field("pool_bytes", scene_->deform_pool.size));
  return true;
}

// The inputs, the accumulation as a frame pass of the renderer's own after every pass that
// composites light, and the sun's alternating rays where they are asked for. Inside
// `create_motion`'s batch, and false with whatever was made still made (`fall_from_accumulation`).
bool SceneRenderer::create_accumulation(std::string* error) {
  linear_refusal_ = MemoryRefusal{};
  if (!create_inputs(error)) return false;
  motion_->set_phases(resolved_.reconstruction_phases);
  AccumulationPass::Options options;
  options.mean = resolved_.accumulation == Accumulation::Mean;
  options.weight = resolved_.accumulation_weight;
  options.clip_still = resolved_.accumulation_clip_still;
  options.clip_moving = resolved_.accumulation_clip_moving;
  options.motion_match = resolved_.accumulation_motion_match;
  options.filter = resolved_.accumulation_filter;
  options.reactive_weight = resolved_.accumulation_reactive_weight;
  options.census = resolved_.accumulation_census;
  options.light_follow = resolved_.accumulation_light_follow;
  options.light_margin = resolved_.accumulation_light_margin;
  options.light_moments = resolved_.accumulation_light_moments;
  options.witness_view = resolved_.accumulation_witness_view;
  options.head_rows = resolved_.accumulation_head_rows;
  motion_->set_fade_turn(resolved_.accumulation_fade_turn);
  accumulation_ = new AccumulationPass;
  if (switch_ != nullptr) accumulation_->take_pipeline(switch_->accumulate);  // R496: made ahead
  if (!motion_->keep_motion(*device_, views_, error) ||
      !motion_->keep_depth(*device_, views_, error) ||
      !accumulation_->create(*device_, *scene_, *motion_, shaders_, width_, height_,
                             desc_.frames_in_flight, options, error) ||
      !add_frame_pass(FramePassStage::Reconstruction, &AccumulationPass::record_thunk,
                      accumulation_, "accumulate", error)) {
    return false;
  }
  ENGINE_LOG_INFO(log_renderer, "sampling over time's accumulation",
                  log::field("mean", options.mean),
                  log::field("phases", resolved_.reconstruction_phases),
                  log::field("device_bytes", accumulation_->device_bytes()),
                  log::field("linear_bytes", u64{width_} * height_ * 8),
                  log::field("inputs_bytes", motion_->device_bytes()));
  return create_sun_alternate(error);  // R162: nothing without its switch
}

bool SceneRenderer::exposure_state(ExposureState& out) {
  if (exposure_ == nullptr) return false;
  frames_.wait_idle();
  out = exposure_->latest();
  return true;
}

bool SceneRenderer::white_balance_state(WhiteBalanceBlock& out) {
  if (white_balance_ == nullptr) return false;
  frames_.wait_idle();
  out = white_balance_->latest();
  return true;
}

bool SceneRenderer::move_white(gfx::DisplayWhite white, f32 degree) noexcept {
  if (white_balance_ == nullptr || !resolved_.white_by_scene) return false;
  if (!(degree >= 0.0f && degree <= 1.0f)) return false;  // a NaN too
  white_balance_->move(white, degree);
  return true;
}

Reconstruction SceneRenderer::reconstruction() const noexcept {
  Reconstruction state;
  if (accumulation_ != nullptr) state.provider = ReconstructionProvider::Engine;
  if (reconstruction_ != nullptr) {
    state.provider = ReconstructionProvider::Registered;
    state.registered = reconstruction_->name();
  }
  state.inputs = motion_ != nullptr;
  // What the views are rasterized at and what the target holds: one size until a ratio (R160).
  state.internal_width = state.output_width = width_;
  state.internal_height = state.output_height = height_;
  return state;
}

void SceneRenderer::reset_history() noexcept {
  if (motion_ != nullptr) motion_->reset();
}

u64 SceneRenderer::motion_bytes() const noexcept {
  return motion_ != nullptr ? motion_->device_bytes() : 0;
}

bool SceneRenderer::motion_reads_last_inputs() const noexcept {
  return motion_ != nullptr && motion_->reads_last_inputs();
}

const gfx::BufferResource* SceneRenderer::motion_pool() const noexcept {
  return motion_ != nullptr && motion_->has_pool() ? &motion_->prev_pool() : nullptr;
}

u64 SceneRenderer::accumulation_bytes() const noexcept {
  return accumulation_ != nullptr ? accumulation_->device_bytes() : 0;
}

// The motion buffer of the frame last drawn, in the target's pixels as `read_visibility` reads the
// ids: two floats a pixel, zero where no view covers it or the word is `gfx::k_motion_invalid`.
bool SceneRenderer::read_motion(CapturedFrame& out, std::string* error) {
  if (motion_ == nullptr) {
    if (error != nullptr) {
      *error =
          "the motion channel needs renderer.reconstruction.inputs=true: without it the "
          "renderer writes no motion";
    }
    return false;
  }
  Vector<u8> bytes;
  if (!read_buffer(*device_, motion_->output(), motion_->output().size, bytes, error)) return false;
  scene_->transfer().add(TransferPath::Captures, bytes.size());
  const auto* words = reinterpret_cast<const u32*>(bytes.data());
  out.motion.assign(static_cast<u32>(u64{width_} * height_ * 2), 0.0f);
  for (u32 v = 0; v < views_.size(); ++v) {
    const View& view = views_[v];
    const ViewTarget& target = targets_.views[v];
    for (u32 y = 0; y < view.rect.height; ++y) {
      for (u32 x = 0; x < view.rect.width; ++x) {
        u32 sx = x;
        u32 sy = y;
        if (views_.resample() && !panini_source_pixel(views_, view, x, y, sx, sy)) continue;
        const u32 p = (view.rect.y + y) * width_ + view.rect.x + x;
        f32 mx = 0.0f;
        f32 my = 0.0f;
        if (!gfx::unpack_motion(words[target.vis_offset + u64{sy} * target.width + sx], mx, my))
          continue;
        out.motion[p * 2] = mx;
        out.motion[p * 2 + 1] = my;
      }
    }
  }
  return true;
}

bool SceneRenderer::create_color_target(std::string* error) {
  if (!desc_.offscreen) return true;
  gfx::destroy_image_view(*device_, color_view_);
  color_view_ = {};
  if (color_.image.valid()) gfx::destroy_image(*device_, color_);
  color_ = gfx::ImageResource{};
  return gfx::create_image_2d(*device_, width_, height_, desc_.color_format,
                              gfx::ImageUsage::ColorAttachment | gfx::ImageUsage::TransferSrc,
                              color_, error) &&
         gfx::create_image_view(*device_, color_, color_view_, error);  // the graph's (F34)
}

bool SceneRenderer::create_pipelines(std::string* error, bool take_early) {
  ENGINE_STARTUP_STAGE("pipelines");
  const gfx::Device& device = *device_;
  // **Every creation below is recorded and compiled at once, in parallel, at `batch.end`**
  // (pipeline_batch.h; gfx.md, "Pipelines created in parallel"): nothing here uses a pipeline
  // before the end, and an early return compiles nothing.
  gfx::PipelineBatch batch(device);
  // R383: **what is created is `describe_scene_pipelines`' list** (scene_pipeline_descs.h), a
  // function of the facts and the settings alone, so a worker that compiles it before the upload
  // asks for these very pipelines. The mesh-shader pipelines are in it only for a path that draws
  // with them, and `cluster_mesh` is not even loaded otherwise. On a device without
  // VK_EXT_mesh_shader `resolve_settings` has already moved hw, direct and auto to the vertex path,
  // and building a mesh pipeline anyway fails `create_mesh_pipeline` — and with it the whole
  // renderer, whatever path was resolved. The first GPU run on the Pascal server found this: 13 of
  // the renderer's cases and every `render.*` capture failed there, while the settings said
  // "vertex" (docs/ci/self-hosted-runners.md, "The first run on the Titan Xp").
  ScenePipelineOptions options;
  options.diagnose = resolve_diagnose_;
  options.classes = resolve_classes_tunable();
  const ScenePipelineFacts facts = pipeline_facts();
  const Vector<ScenePipelineDesc> list =
      describe_scene_pipelines(facts, resolved_, options, desc_.color_format);
  const ScenePipelineDesc* resolve_entry = nullptr;
  for (const ScenePipelineDesc& entry : list) {
    if (entry.slot == ScenePipelineSlot::resolve) {
      resolve_entry = &entry;  // below: it may come from the early compile
      continue;
    }
    if (!create_described(entry, error)) return false;
  }
  // The one draw's pipeline, unless the renderer is made to draw by class (R151): the same module
  // twice in one batch is the driver compiling it twice. Started on a worker when the scene file
  // was read (early_pipelines.h; R205): taken after the batch, so the rest compiles beside it.
  const bool one_draw = resolve_entry != nullptr;
  gfx::GraphicsPipelineDesc resolve_desc;
  const gfx::Shader* resolve = nullptr;
  if (one_draw) {
    resolve = shaders_.get(resolve_entry->module, error);
    if (resolve == nullptr || !graphics_desc_from(*resolve_entry, resolve_desc, error))
      return false;
  }
  const ResolveKey key = one_draw ? early_resolve_key(*resolve) : ResolveKey{};
  const bool early = one_draw && desc_.early != nullptr && desc_.early->has(key);
  // Asked only where a compile was started and not taken: another key is then a wrong guess, and
  // is counted as one (a re-create after the take, or nothing started, is not).
  if (one_draw && desc_.early != nullptr && !early && desc_.early->stats().started)
    (void)desc_.early->take(key, pipelines_.resolve);
  // R377: at a load the take waits for the load's batch to end (`create`), so that batch compiles
  // on the pool while the early compile runs on its own thread, and the take waits only for what
  // is left of it.
  early_take_pending_ = early && !take_early;
  if (early_take_pending_) early_resolve_desc_ = resolve_desc;
  return (!one_draw || early ||
          gfx::create_graphics_pipeline(device, resolve_desc, pipelines_.resolve, error)) &&
         create_resolve_class_pipelines(linear_wanted(), error) &&  // R151: in this batch
         batch.end(error) &&
         (!early || !take_early || desc_.early->take(key, pipelines_.resolve) ||
          gfx::create_graphics_pipeline(device, resolve_desc, pipelines_.resolve, error));
}

// R383: the renderer's pipeline a description fills.
SceneRenderer::PipelineSlotRef SceneRenderer::pipeline_slot(ScenePipelineSlot slot,
                                                            u8 index) noexcept {
  return slot_in(pipelines_, slot, index);
}

// R405: the same slot in any table, the pending one a settings change is made into among them.
SceneRenderer::PipelineSlotRef SceneRenderer::slot_in(Pipelines& p, ScenePipelineSlot slot,
                                                      u8 index) noexcept {
  ENGINE_ASSERT(index < 4, "a slot's index is a records variant (2) or a cache pass (4)");
  const u32 v = index < 2 ? index : 0u;  // `record_*` hold two
  PipelineSlotRef out;
  switch (slot) {
    case ScenePipelineSlot::deform: out.compute = &p.deform; break;
    case ScenePipelineSlot::deform_cache: out.compute = &p.deform_cache; break;
    case ScenePipelineSlot::deform_alloc_tiles: out.compute = &p.deform_alloc_tiles; break;
    case ScenePipelineSlot::deform_alloc_scan: out.compute = &p.deform_alloc_scan; break;
    case ScenePipelineSlot::deform_alloc_place: out.compute = &p.deform_alloc_place; break;
    case ScenePipelineSlot::live_fit_pyramid: out.compute = &p.live_fit_pyramid; break;
    case ScenePipelineSlot::live_fit_spans: out.compute = &p.live_fit_spans; break;
    case ScenePipelineSlot::live_fit_write: out.compute = &p.live_fit_write; break;
    case ScenePipelineSlot::motion: out.compute = &p.motion; break;
    case ScenePipelineSlot::clas_chunks: out.compute = &p.clas_chunks; break;
    case ScenePipelineSlot::tlas_references: out.compute = &p.tlas_references; break;
    case ScenePipelineSlot::blas_compact: out.compute = &p.blas_compact; break;
    case ScenePipelineSlot::records: out.compute = &p.records; break;
    case ScenePipelineSlot::record_count: out.compute = &p.record_count[v]; break;
    case ScenePipelineSlot::record_ranges: out.compute = &p.record_ranges[v]; break;
    case ScenePipelineSlot::record_keep_cut: out.compute = &p.record_keep_cut[v]; break;
    case ScenePipelineSlot::record_keep_ties: out.compute = &p.record_keep_ties[v]; break;
    case ScenePipelineSlot::record_keep_fine: out.compute = &p.record_keep_fine[v]; break;
    case ScenePipelineSlot::record_kept_count: out.compute = &p.record_kept_count[v]; break;
    case ScenePipelineSlot::record_kept: out.compute = &p.record_kept[v]; break;
    case ScenePipelineSlot::record_emit: out.compute = &p.record_emit[v]; break;
    case ScenePipelineSlot::cache: out.compute = &p.cache[index]; break;
    case ScenePipelineSlot::pair_expand: out.compute = &p.pair_expand; break;
    case ScenePipelineSlot::pair_shift: out.compute = &p.pair_shift; break;
    case ScenePipelineSlot::pair_expand_runs: out.compute = &p.pair_expand_runs; break;
    case ScenePipelineSlot::trace: out.compute = &p.trace; break;
    case ScenePipelineSlot::half_sun: out.compute = &p.half_sun; break;
    case ScenePipelineSlot::sun_pass: out.compute = &p.sun_pass; break;
    case ScenePipelineSlot::water_reflect: out.compute = &p.water_reflect; break;
    case ScenePipelineSlot::gi_sample: out.compute = &p.gi_sample; break;
    case ScenePipelineSlot::gi_shade: out.compute = &p.gi_shade; break;
    case ScenePipelineSlot::gi_fold: out.compute = &p.gi_fold; break;
    case ScenePipelineSlot::vertex_fallback: out.pipeline = &p.vertex_fallback; break;
    case ScenePipelineSlot::expand: out.compute = &p.expand; break;
    case ScenePipelineSlot::direct: out.pipeline = &p.direct; break;
    case ScenePipelineSlot::hardware: out.pipeline = &p.hardware; break;
    case ScenePipelineSlot::shadow: out.pipeline = &p.shadow; break;
    case ScenePipelineSlot::shadow_fallback: out.pipeline = &p.shadow_fallback; break;
    case ScenePipelineSlot::hardware_masked: out.pipeline = &p.hardware_masked; break;
    case ScenePipelineSlot::drawn_only: out.pipeline = &p.drawn_only; break;
    case ScenePipelineSlot::drawn_only_masked: out.pipeline = &p.drawn_only_masked; break;
    case ScenePipelineSlot::shadow_masked: out.pipeline = &p.shadow_masked; break;
    case ScenePipelineSlot::vertex_fallback_masked: out.pipeline = &p.vertex_fallback_masked; break;
    case ScenePipelineSlot::vertex_masked: out.pipeline = &p.vertex_masked; break;
    case ScenePipelineSlot::shadow_fallback_masked: out.pipeline = &p.shadow_fallback_masked; break;
    case ScenePipelineSlot::vertex: out.pipeline = &p.vertex; break;
    case ScenePipelineSlot::software: out.compute = &p.software; break;
    case ScenePipelineSlot::fold: out.compute = &p.fold; break;
    case ScenePipelineSlot::cull: out.compute = &p.cull; break;
    case ScenePipelineSlot::cull_instances: out.compute = &p.cull_instances; break;
    case ScenePipelineSlot::cull_items: out.compute = &p.cull_items; break;
    case ScenePipelineSlot::mesh_bounds: out.compute = &p.mesh_bounds; break;
    case ScenePipelineSlot::cull_nodes: out.compute = &p.cull_nodes; break;
    case ScenePipelineSlot::cull_node_instances: out.compute = &p.cull_node_instances; break;
    case ScenePipelineSlot::cull_node_measure: out.compute = &p.cull_node_measure; break;
    case ScenePipelineSlot::cull_node_guard: out.compute = &p.cull_node_guard; break;
    case ScenePipelineSlot::hiz: out.compute = &p.hiz; break;
    case ScenePipelineSlot::resolve: out.pipeline = &p.resolve; break;
  }
  return out;
}

// R383: a graphics description's stages from the library, over the scene's set's layout.
bool SceneRenderer::graphics_desc_from(const ScenePipelineDesc& entry,
                                       gfx::GraphicsPipelineDesc& out, std::string* error) {
  const gfx::Shader* stage = shaders_.get(entry.module, error);
  const gfx::Shader* fragment = entry.fragment_module != nullptr && stage != nullptr
                                    ? shaders_.get(entry.fragment_module, error)
                                    : nullptr;
  if (stage == nullptr || (entry.fragment_module != nullptr && fragment == nullptr)) return false;
  out = gfx::GraphicsPipelineDesc{};
  out.vertex = stage->module;
  out.vertex_entry = entry.entry;
  if (fragment != nullptr) out.fragment = fragment->module;
  if (entry.fragment_entry != nullptr) out.fragment_entry = entry.fragment_entry;
  out.layout = scene_->bindless().pipeline_layout();
  out.color_format = entry.color_format;
  out.depth_format = entry.depth_format;
  out.depth_test = entry.depth_test;
  out.depth_write = entry.depth_write;
  out.specialization = entry.specialization;
  return true;
}

// R383: one description created into its slot, inside the caller's batch.
bool SceneRenderer::create_described(const ScenePipelineDesc& entry, std::string* error) {
  const gfx::Device& device = *device_;
  const PipelineSlotRef slot = pipeline_slot(entry.slot, entry.index);
  switch (entry.kind) {
    case ScenePipelineKind::compute: {
      ENGINE_ASSERT(slot.compute != nullptr, "a compute description fills a compute slot");
      const gfx::Shader* shader = shaders_.get(entry.module, error);
      if (shader == nullptr || slot.compute == nullptr) return false;
      const gfx::DescriptorSetLayoutHandle set_layout = scene_->bindless().layout();
      const std::span<const gfx::DescriptorSetLayoutHandle> sets =
          entry.bindless_set ? std::span<const gfx::DescriptorSetLayoutHandle>(&set_layout, 1)
                             : std::span<const gfx::DescriptorSetLayoutHandle>();
      return gfx::create_compute_pipeline(device, shader->module, entry.entry, sets,
                                          entry.push_bytes, entry.specialization, *slot.compute,
                                          error);
    }
    case ScenePipelineKind::graphics: {
      ENGINE_ASSERT(slot.pipeline != nullptr, "a graphics description fills a pipeline slot");
      gfx::GraphicsPipelineDesc desc;
      return slot.pipeline != nullptr && graphics_desc_from(entry, desc, error) &&
             gfx::create_graphics_pipeline(device, desc, *slot.pipeline, error);
    }
    case ScenePipelineKind::mesh: {
      ENGINE_ASSERT(slot.pipeline != nullptr, "a mesh description fills a pipeline slot");
      const gfx::Shader* stage = shaders_.get(entry.module, error);
      const gfx::Shader* fragment = entry.fragment_module != nullptr && stage != nullptr
                                        ? shaders_.get(entry.fragment_module, error)
                                        : nullptr;
      if (stage == nullptr || (entry.fragment_module != nullptr && fragment == nullptr) ||
          slot.pipeline == nullptr)
        return false;
      gfx::MeshPipelineDesc desc;
      desc.mesh = stage->module;
      desc.mesh_entry = entry.entry;
      if (fragment != nullptr) {
        desc.fragment = fragment->module;
        desc.fragment_entry = entry.fragment_entry;
      }
      desc.layout = scene_->bindless().pipeline_layout();
      desc.color_format = entry.color_format;
      desc.depth_format = entry.depth_format;
      desc.depth_test = entry.depth_test;
      desc.depth_write = entry.depth_write;
      return gfx::create_mesh_pipeline(device, desc, *slot.pipeline, error);
    }
  }
  return false;
}

ResolveKey SceneRenderer::early_resolve_key(const gfx::Shader& resolve) const {
  // By name: neighbours of one type, filled by position, would compile in a swapped order.
  return ResolveKey{.module = resolve.name,
                    .hash = resolve.hash,
                    .color_format = desc_.color_format,
                    .foliage = scene_->has_foliage_materials(),
                    .light_cap = light_cap_,
                    .specular = scene_->has_specular_materials(),
                    .layout = scene_->bindless().capacity(),
                    .reflect = scene_->has_reflective_materials(),
                    .transmit = scene_->has_transmitting_materials(),
                    .pane_share = scene_->gives_transmitted_share(),  // R270
                    .projection = scene_->has_projected_materials(),
                    .diagnose = resolve_diagnose_,                       // R283
                    .wet_reach = scene_->water_reach().width != 0u,      // R330
                    .water_reflect_pass = water_reflect_pass_,           // R380
                    .vertex_color = scene_->data().vertex_colors.any(),  // R244
                    .tint = scene_->data().tinted,                       // R261
                    .whitecaps = water_whitecaps_held(scene_->data()),   // W133
                    .coat = scene_->has_coated_materials(),              // R469
                    .unshadowed = resolved_.shadows && unshadowed_lamps_,   // R464
                    .lamp_pictures = lamp_pictures_,                     // R459
                    .sun_disc = resolved_.shadows && sun_disc_on_,       // R455
                    .wet = wet_surfaces_held(scene_->data()),            // W408
                    .standing_water = standing_water_stated(scene_->data().terrain),  // W409
                    .snow = scene_->has_snow_cover(),                    // W410
                    .decals = decals_.any(),                             // R467
                    .detail_map = scene_->has_detail_maps(),             // R468
                    .dark_room = dark_room_terms_tunable(),              // R576
                    .constants = resolve_pipeline_choice(pipeline_facts(), resolved_.shadows,
                                                         resolve_diagnose_)
                                     .specialization};  // R590
}

// R377: the early resolve taken after the load's batch (`create_pipelines`' `take_early`), or made
// here, outside any batch, when the take finds nothing.
bool SceneRenderer::take_early_resolve(std::string* error) {
  if (!early_take_pending_) return true;
  early_take_pending_ = false;
  const gfx::Shader* resolve = shaders_.get(
      resolve_pipeline_choice(pipeline_facts(), resolved_.shadows, resolve_diagnose_).module,
      error);
  if (resolve == nullptr) return false;
  return desc_.early->take(early_resolve_key(*resolve), pipelines_.resolve) ||
         gfx::create_graphics_pipeline(*device_, early_resolve_desc_, pipelines_.resolve, error);
}

void SceneRenderer::destroy() noexcept {
  restore_frame_priority();  // R228: what it changed of a thread, put back
  if (device_ == nullptr) return;
  const gfx::Device& device = *device_;
  // R402: the queue's thread ends first: it creates on this device and reads the scene's set, and
  // the gate goes with it. The set is let go before the wait, so the wait is for the one job in
  // flight, never for a cold compile nobody needs (renderer.md, "A tile's mesh waits for its
  // pipelines").
  drop_fact_set();
  runner_.reset();
  end_accumulation_switch();  // R496: and for the accumulation's
  drop_settings_swap();  // R405: the same for a settings change's runner
  swap_runner_.reset();
  swap_.reset();
  swap_broken_ = false;
  swap_failed_ = false;
  if (scene_ != nullptr) scene_->set_fact_gate(GpuScene::FactGate{});
  // A streamed world's changes since the last reset, once: what a run's changes cost the renderer
  // on the CPU and the GPU, which no per-frame record says whole.
  if (stats_.tiles.changes > 0 && scene_ != nullptr) {
    const TileStats& t = stats_.tiles;
    const f64 frames = t.table_frames > 0 ? static_cast<f64>(t.table_frames) : 1.0;
    ENGINE_LOG_INFO(log_renderer, "tile changes", log::field("changes", t.changes),
                    log::field("change_ms_mean", t.change_ns / 1.0e6 / static_cast<f64>(t.changes)),
                    log::field("change_ms_max", t.change_ns_max / 1.0e6),
                    log::field("kept", t.kept), log::field("rewritten", t.rewritten),
                    log::field("reused", t.reused), log::field("appended", t.appended),
                    log::field("freed", t.freed), log::field("compactions", t.compactions),
                    log::field("grows", t.grows), log::field("table_frames", t.table_frames),
                    log::field("table_slots", t.table_slots),
                    log::field("table_pairs", t.table_pairs),
                    log::field("tables_ms_mean", t.gpu_tables / frames),
                    log::field("pair_expand_ms_mean", t.gpu_pair_expand / frames),
                    log::field("table_sets", scene_->table_sets()),
                    log::field("hole_pairs", scene_->tile_layout().hole_pairs()),
                    log::field("free_pairs", scene_->tile_layout().free_pairs()),
                    log::field("pairs", scene_->pair_count()));
  }
  frames_.wait_idle();
  // The chain's retired buffers: the worker's finished, the rest freed now (the device is idle).
  delete rt_freer_;
  rt_freer_ = nullptr;
  free_retired_tlas(true);
  destroy_sun_alternate();
  if (accumulation_ != nullptr) {
    accumulation_->destroy();
    delete accumulation_;
    accumulation_ = nullptr;
  }
  if (reconstruction_ != nullptr) {
    reconstruction_->destroy();
    delete reconstruction_;
    reconstruction_ = nullptr;
  }
  if (exposure_ != nullptr) {
    exposure_->destroy();
    delete exposure_;
    exposure_ = nullptr;
  }
  if (white_balance_ != nullptr) {
    white_balance_->destroy();
    delete white_balance_;
    white_balance_ = nullptr;
  }
  if (glare_ != nullptr) {
    glare_->destroy();
    delete glare_;
    glare_ = nullptr;
  }
  if (edge_filter_ != nullptr) {
    edge_filter_->destroy();
    delete edge_filter_;
    edge_filter_ = nullptr;
  }
  if (texture_feedback_ != nullptr) {
    texture_feedback_->destroy();
    delete texture_feedback_;
    texture_feedback_ = nullptr;
  }
  if (texture_residency_ != nullptr) {
    texture_residency_->destroy();
    delete texture_residency_;
    texture_residency_ = nullptr;
  }
  if (motion_ != nullptr) {
    motion_->destroy(device);
    delete motion_;
    motion_ = nullptr;
  }
  if (cull_instances_ != nullptr) {
    cull_instances_->destroy(device);
    delete cull_instances_;
    cull_instances_ = nullptr;
  }
  live_fit_.destroy(device);  // W241
  if (graph_ != nullptr) {
    graph_->reset();
    delete graph_;
    graph_ = nullptr;
  }
  destroy_ui_layer();
  destroy_lamp_webs();    // R389
  destroy_lamp_slides();  // R459
  destroy_linear_target();
  accumulation_refusal_ = linear_refusal_ = MemoryRefusal{};  // R495: a load asks again
  accumulation_fit_ = AccumulationFit{};
  accumulation_screen_bytes_ = 0;
  frame_pass_count_ = 0;
  frame_step_count_ = 0;
  targets_.destroy(device);
  if (retired_held_) retired_set_.destroy(device);  // R402: a swap's, after the wait above
  retired_held_ = false;
  retiring_table_.destroy(device);  // R405: a settings swap's, after the same wait
  retiring_table_ = Pipelines{};
  pipelines_.destroy(device);
  // The overlay's textures and sampler live in the scene's bindless set; a scene destroyed first
  // took them with it (as `destroy_shadow_maps` allows for).
  if (scene_ == nullptr || !scene_->valid()) overlay_.detach_bindless();
  overlay_.destroy();
  drawn_ = false;
  last_own_target_ = false;
  sky_.destroy();
  frame_sky_ = FrameSky{};
  sky_params_address_ = 0;
  destroy_shadow_maps();
  gfx::destroy_buffer(device, gi_cache_);
  gfx::destroy_buffer(device, gi_pad_);
  gfx::destroy_buffer(device, gi_crowns_);
  gi_crown_count_ = 0;
  gfx::destroy_buffer(device, sky_facing_);
  sky_facing_count_ = 0;
  gfx::destroy_buffer(device, caster_rungs_);
  caster_rung_count_ = 0;
  gfx::destroy_buffer(device, canopy_areas_);
  gi_count_ = 0;
  gi_reset_ = true;
  shaders_.destroy();
  gfx::destroy_image_view(device, color_view_);
  color_view_ = {};
  if (color_.image.valid()) gfx::destroy_image(device, color_);
  color_ = gfx::ImageResource{};
  for (gfx::BufferResource& b : params_)
    gfx::destroy_buffer(device, b);
  for (gfx::BufferResource& b : resolves_)
    gfx::destroy_buffer(device, b);
  for (gfx::BufferResource& b : stat_blocks_)
    gfx::destroy_buffer(device, b);
  for (gfx::BufferResource& b : ray_params_)
    gfx::destroy_buffer(device, b);
  streamer_.destroy();
  params_.clear();
  resolves_.clear();
  stat_blocks_.clear();
  ray_params_.clear();
  timer_.destroy();
  frames_.destroy();
  device_ = nullptr;
  scene_ = nullptr;
  width_ = height_ = 0;
  submitted_ = 0;
  first_frame_marked_ = false;  // the next load clears the device's mark (pipeline_batch.h)
  early_take_pending_ = false;
  rt_observed_ = false;
  run_policy_set_ = false;
  run_deferral_.clear();
  run_mark_allocations_ = run_mark_buffers_ = ~u64{0};
  recorded_ = 0;
  collected_ = 0;
  flags_dirty_ = true;
  recording_ = false;
  rt_cache_growth_ = RtCacheGrowth{};
  rt_cache_grow_to_ = 0;
  rt_capacity_ = RtCapacity{};
  rt_reference_policy_ = RtCapacity{};
  rt_memory_ = RtMemorySampler{};
  rt_overflow_warned_ = 0;
  stats_.rt = RtStats{};
}

// The warm-up counter goes back with the numbers. A slot's per-frame statistics block survives a
// resize and a settings change, so without this the first frames of a new run would fold in the
// visible counts of the last one — which is how a benchmark of a 640x480 scene came back with
// the 320x240 capture's minimum.
void SceneRenderer::reset_stats() noexcept {
  const TimerStats timer = stats_.timer;  // T448: since the renderer was made, not the reset
  stats_ = Stats{};
  stats_.timer = timer;
  streamer_.reset_stats();
  stats_.stream = streamer_.stats();
  note_rt_bytes();  // what the chain holds is state, not a count: it survives a reset
  fill_view_layout();
  submitted_ = 0;
  // Submissions are numbered from zero again, so a slot's last folded number means nothing now.
  for (u64& folded : rt_drop_folded_)
    folded = ~u64{0};
  // The cache's sums the same (R444): a slot whose number after the reset is the one it last folded
  // was left out of the run's sums while its record carried it.
  for (u64& folded : rt_cache_folded_)
    folded = ~u64{0};
  // And the runs' drops, summed under the same guard.
  for (u64& folded : run_drop_folded_)
    folded = ~u64{0};
  // A frame's evictions are the sum less what the last fold saw of it, and the sum is zero again:
  // kept, the first record after a reset held the difference wrapped below zero.
  rt_evictions_folded_ = 0;
  // R268: every slot is recorded again, against the cache as it is, before one is folded.
  rt_cache_grown_at_ = 0;
  rt_observed_ = false;
  run_policy_set_ = false;
  // A step asked of the policy before goes with it (F45).
  run_deferral_.clear();
  sample_gpu_memory();  // a reset must not leave a summary with no memory figure at all
}

bool SceneRenderer::resize(u32 width, u32 height, std::string* error) {
  if (width == 0 || height == 0 || (width == width_ && height == height_)) return true;
  frames_.wait_idle();
  width_ = width;
  height_ = height;
  flags_dirty_ = true;  // last frame's visible set no longer matches the Hi-Z
  // The layout is a function of the target, so it is laid out again; the *count* cannot change,
  // because the scene's working set is sized by it, and no layout changes its count with size.
  views_ahead_ = true;  // T242: no frame has been drawn through these, built or refused
  if (!views_.build(desc_.views, width_, height_, error)) return false;
  fill_view_layout();
  // The accumulation's images at the old size go before anything is asked for at the new one, so
  // what refuses here would refuse with the accumulation off as well (R495).
  if (resolved_.accumulation != Accumulation::Off) release_accumulation_screen();
  // What the current settings read (a frame that asks for more makes it then: `Targets::ensure`).
  if (!targets_.create(*device_, views_, targets_hiz_wanted(), targets_depth_wanted(),
                       (resolve_diagnose_ & gfx::k_resolve_diagnose_sun_pass) != 0u,
                       water_reflect_pass_, error) ||
      !create_color_target(error)) {
    return false;
  }
  if (resolved_.accumulation != Accumulation::Off) {
    std::string why;  // R495: a size it has no room at is drawn without it, from the next frame on
    if (!resize_accumulation(&why) && !fall_from_accumulation(why, error)) return false;
  } else if (motion_ != nullptr && !motion_->resize(*device_, views_, error)) {
    return false;
  }
  if (reconstruction_ != nullptr && !reconstruction_->resize(width_, height_, error)) return false;
  if (glare_ != nullptr && !glare_->resize(views_, error)) return false;
  // The frame passes' linear image and the overlay's UI layer are the target's size (frame_pass.h).
  if (ui_layer_.image.valid() && !create_ui_layer(error)) return false;
  // The accumulation's resize has made the linear image already, unless it fell (R495).
  if (accumulation_ != nullptr) return true;
  return !linear_wanted() || create_linear_target(error);
}

// A tile's mesh, in and out (renderer.md, "Meshes that come and go"): the scene stages the copies
// and the records, and the next frame's "terrain upload" and "record upload" passes write them.
bool SceneRenderer::admit_mesh(u32 mesh, const PlacementMeshData& data, std::string* error) {
  if (scene_ == nullptr) return false;
  if (recording_) {
    if (error != nullptr) *error = "a mesh is admitted between frames, not inside one";
    return false;
  }
  if (runner_ == nullptr) return scene_->admit_mesh(mesh, data, error);
  // R402: a mesh held for its pipelines is held again without its materials being read.
  if (mesh_held(mesh, data)) {
    if (error != nullptr) *error = data.source.path + ": held until its pipelines are made";
    return false;
  }
  const bool admitted = scene_->admit_mesh(mesh, data, error);
  const u32 first = scene_->mesh_room().first_mesh;
  if (mesh >= first && mesh - first < held_.size()) {
    held_[mesh - first] = (admitted || scene_->admit_held() == 0)
                              ? HeldMesh{}
                              : HeldMesh{data.source.source_hash, scene_->admit_held()};
  }
  return admitted;
}

bool SceneRenderer::retire_mesh(u32 mesh, std::string* error) {
  if (scene_ == nullptr) return false;
  if (recording_) {
    if (error != nullptr) *error = "a mesh is retired between frames, not inside one";
    return false;
  }
  const u32 first = scene_->mesh_room().first_mesh;
  if (mesh >= first && mesh - first < held_.size()) held_[mesh - first] = HeldMesh{};  // R402
  scene_->retire_mesh(mesh);
  return true;
}

MeshRun SceneRenderer::make_mesh_run(u32 clusters, u32 materials, u64 reserved_clusters,
                                     u64 reserved_materials) {
  if (scene_ == nullptr || recording_) return MeshRun::none;
  return MeshMover::make_run(*scene_, clusters, materials, reserved_clusters, reserved_materials);
}

// A tile's mesh's texture, in and out (texture.md, "Textures that arrive after the load"): the
// scene makes the image and stages its levels, and the next frame's "terrain upload" pass copies
// them, before the mesh that names it is drawn.
GpuScene::TextureAdmit SceneRenderer::acquire_texture(const PlacementTexture& texture,
                                                      std::string* why) {
  if (scene_ == nullptr || recording_) {
    if (why != nullptr) *why = "a texture is admitted between frames of a scene, not inside one";
    return GpuScene::TextureAdmit::refused;
  }
  return scene_->acquire_texture(texture, why);
}

void SceneRenderer::release_texture(u64 key) noexcept {
  if (scene_ != nullptr && !recording_) scene_->release_texture(key);
}

bool SceneRenderer::texture_resident(u64 key) const {
  return scene_ != nullptr && scene_->texture_resident(key);
}

bool SceneRenderer::textures_ready(std::span<const SceneInstance> instances) noexcept {
  return scene_ == nullptr || recording_ || scene_->texture_bound_ready(instances);
}

bool SceneRenderer::set_dynamic_instances(std::span<const SceneInstance> tail,
                                          std::span<const DynamicBlock> blocks, std::string* error,
                                          bool compact) {
  if (scene_ == nullptr) return false;
  if (recording_) {
    if (error != nullptr) *error = "instances change between frames, not inside one";
    return false;
  }
  // **No wait for the device.** The change goes into the CPU's table and is marked for every table
  // set; the next frame flips to a set no frame in flight reads and brings it up to date on the GPU
  // before anything reads it (record_frame). Until 2026-09-25 this waited for every frame in flight
  // and rewrote the one set of tables in place: E35's 3.2 ms a change with a kit of boxes and
  // 15–17 ms with the ashlar kit, a frame's latency every time.
  const i64 started = time::monotonic_ns();
  GpuScene::TileChange change;
  retired_.clear();
  scene_->set_first_runs(first_runs());  // W156: a tail's runs start at a bound, not its stride
  if (!scene_->set_dynamic_instances(tail, blocks, change, &retired_, error, compact)) {
    for (const gfx::BufferResource& buffer : retired_)
      frames_.defer_destroy(buffer);
    retired_.clear();
    return false;
  }
  runs_measure_ = runs_measure_ || scene_->runs_unmeasured();  // W156-2: `submit_frame` measures
  // What the change outgrew may still be read by a frame in flight: it goes when that frame's slot
  // comes round, which is the one wait there is, and nothing waits for it.
  for (const gfx::BufferResource& buffer : retired_)
    frames_.defer_destroy(buffer);
  retired_.clear();
  // The props' fires stand where the tail now places them (fire.h): a game lights a fire by placing
  // the prop. The whole tail, block by block, since a block may name its own instances (W81).
  // The blocks the change placed: past the streamed trees' budget the farthest are withheld, and
  // whatever follows the tail sees them as not drawn (R137) — the far forest keeps their stand-ins.
  blocks = scene_->admitted_blocks(blocks);
  const i64 fires_started = time::monotonic_ns();
  fires_.place(tail, blocks);
  if (fires_.lamps_refused() > 0) {  // past the frame's room, said (fire.h, k_max_lamps; R86)
    ENGINE_LOG_WARN(log_renderer, "placed lamps past the frame's room are not lit",
                    log::field("refused", fires_.lamps_refused()), log::field("room", k_max_lamps));
  }
  const i64 far_started = time::monotonic_ns();
  stats_.tiles.fires_ns += static_cast<f64>(far_started - fires_started);
  // **The far forest's hand-off** (renderer.md, "The far forest"): every world tile the tail now
  // draws parks its far instance, every other one stands at its corner. The moves ride the same
  // flip as the tail's change, so no frame draws a tile twice or not at all. A refusal leaves the
  // far tiles as they were drawn, which is the old hand-off over the new tail: said, not hidden.
  if (far_forest_.active() && far_forest_.hand_over(blocks) > 0) {
    std::string why;
    const i64 place_started = time::monotonic_ns();
    const bool placed =
        scene_->place_instances(far_forest_.indices(), far_forest_.placements(), &why);
    stats_.tiles.place_ns += static_cast<f64>(time::monotonic_ns() - place_started);
    if (placed) {
      // Each moved far instance jumped between its tile's corner and its parking place under the
      // ground: new where it now stands, as a written slot's instance is (R194 leg 2), so the frame
      // after holds it to its depth and a name of it from last frame to nothing. Not the moved
      // table: a jump has no path to follow, and that table's membership is for good.
      scene_->mark_instances_new(far_forest_.indices());
      far_forest_.commit();
    } else {
      ENGINE_LOG_WARN(log_renderer, "far forest hand-off refused", log::field("error", why));
    }
  }
  stats_.tiles.far_ns += static_cast<f64>(time::monotonic_ns() - far_started);
  // A change that grew the stride or the instance capacity of a scene with the deformed-vertex pool
  // or the ray tracing chain, or the trees' tables past their room, makes those buffers again,
  // which every frame in flight reads by address (renderer.md, "Instances that come and go").
  // **Swapped in, not waited for** (T152; renderer.md, "A relayout is swapped in"): made beside the
  // old ones, which go to the slot of the frame submitted last and are freed when it comes round,
  // as a resize of the chain is (R116). Until T152 this waited for the device and remade the whole
  // chain: 71-97 ms on the engine's streamed forest, then a 52-75 ms slot wait two frames later.
  // A device that cannot hold the chain's new half beside the old still waits.
  // **A swapped relayout that fails part way** (a step out of memory: `rt_relayout_fits` is an
  // estimate) hands back what it had already replaced, which goes to the same release as on
  // success, and stays pending with the chain marked to be laid out whole; the waited call then
  // makes a whole layout, counted in `relayout_waits`, and only its failure is returned (the review
  // of T154, 2026-11-16: until then the retired half leaked and the chain stood half replaced).
  if (scene_->relayout_pending()) {
    const i64 waited = time::monotonic_ns();
    relayout_retired_.clear();
    const bool swapped = scene_->relayout(error, &relayout_retired_);
    for (const gfx::BufferResource& buffer : relayout_retired_.buffers)
      frames_.defer_destroy(buffer);
    for (u32 i = 0; i < relayout_retired_.chain.count; ++i)
      retire_rt_buffer(relayout_retired_.chain.buffers[i]);
    if (relayout_retired_.tlas.handle.valid()) {
      retired_tlas_.push_back(
          RetiredTlas{relayout_retired_.tlas, relayout_retired_.tlas_slot, frames_.frame_index()});
    }
    const bool must_wait = relayout_retired_.must_wait;
    relayout_retired_.clear();
    // Every swapped failure stays pending since T163; one that did not would be returned.
    if (!swapped && !scene_->relayout_pending()) return false;
    if (!swapped) {
      const std::string why = error != nullptr ? *error : std::string();
      ENGINE_LOG_WARN(log_renderer, "a swapped relayout failed; waiting to lay it out whole",
                      log::field("error", why));
      if (error != nullptr) error->clear();
    }
    if (must_wait || !swapped) {
      frames_.wait_idle();
      ++stats_.tiles.relayout_waits;
      if (!scene_->relayout(error)) return false;
    }
    // The chain's union grew with the stride, and with it the ceiling the capacity policy may grow
    // to (`rt_capacity_limit`, the budget or the union, whichever is less). Until 2026-10-18 the
    // policy kept the ceiling it was created with — the load's prefix's union — so a tail whose
    // frames wanted more than the prefix ever could was dropped instance by instance, every frame,
    // even from a frame drawn complete. A world on tile ground never showed it: its prefix, every
    // tile slot, is the larger part of any frame.
    // A relayout keeps the policy's window and the capacities it held (R116).
    if (resolved_.rt_chain) {
      const f64 now = static_cast<f64>(time::monotonic_ns()) / 1.0e9;
      rt_capacity_.relimit(scene_->rt_capacity_limit(), scene_->rt_capacity(), now);
      rt_reference_policy_.relimit(scene_->rt_reference_limit(), scene_->rt_reference_capacity(),
                                   now);
      rt_memory_.step(*device_, scene_->rt_held());  // R550: the capacities kept, the buffers not
    }
    ++stats_.tiles.relayouts;
    stats_.tiles.relayout_ns += static_cast<f64>(time::monotonic_ns() - waited);
  }
  // **The first capacity from what the scene knows** (renderer.md, "The ray tracing chain's
  // memory"): until a frame has said what it builds, a tail that brings more than the chain was
  // sized for at create — a streamed world's first tiles — sizes it again, before any frame wants
  // it, so a scene inside the budget draws its first frame complete instead of growing over its
  // first frames. One past the budget starts at the floor (`renderer.rt.initial_clusters`, W51-6:
  // "A guess past the budget is not made at it"), and its first frames in flight may record short
  // of their demand, counted, until the read-back's growth lands. Not a growth when no frame has
  // been submitted, since nothing waited for it.
  if (resolved_.rt_chain && !rt_observed_) {
    const u32 first = first_rt_capacity(scene_->rt_capacity_limit(), scene_->rt_union_clusters(),
                                        scene_->rt_frame_estimate(), rt_initial_clusters_tunable());
    const u32 first_references =
        scene_->rt_cache()
            ? first_rt_references(scene_->rt_reference_limit(), scene_->rt_union_clusters(),
                                  rt_initial_clusters_tunable())
            : 0u;
    if (first > scene_->rt_capacity() || first_references > scene_->rt_reference_capacity()) {
      const u32 capacity = std::max(first, scene_->rt_capacity());
      const u32 references = std::max(first_references, scene_->rt_reference_capacity());
      if (submitted_ > 0) {
        if (!apply_rt_capacity(capacity, error, false, references)) return false;
      } else {
        frames_.wait_idle();
        if (!scene_->resize_ray_tracing(capacity, error, false, references)) return false;
        const f64 now = static_cast<f64>(time::monotonic_ns()) / 1.0e9;
        rt_capacity_.resized(scene_->rt_capacity(), now);
        rt_reference_policy_.resized(scene_->rt_reference_capacity(), now);
        rt_memory_.step(*device_, scene_->rt_held());  // R550: no frame yet, so not a counted step
      }
    }
    // The tail changed the union, and with it whether what the chain holds is all of it (R81).
    rt_capacity_.first_is_guess(scene_->rt_capacity() < scene_->rt_union_clusters());
    rt_reference_policy_.first_is_guess(scene_->rt_reference_capacity() <
                                        scene_->rt_union_clusters());
  }
  // **A world still arriving has not shown its frames what it holds** (R81; renderer.md, "A guess
  // is not a demand"): while what a frame could build keeps rising by more than the headroom, the
  // guess's first window starts again, so a load that outlasts `renderer.rt.first_seconds` is not
  // judged by its own fast, empty frames (R116's v25 walk). A walk's tiles come and go and the
  // estimate stays about where it was; a load's only come.
  if (resolved_.rt_chain && (rt_capacity_.provisional() || rt_reference_policy_.provisional())) {
    const u64 could = scene_->rt_frame_estimate() + scene_->rt_reference_estimate();
    const u64 headroom = rt_guess_estimate_ * rt_capacity_.config().headroom_pct / 100;
    if (could > rt_guess_estimate_ + headroom) {
      rt_guess_estimate_ = could;
      const f64 now = static_cast<f64>(time::monotonic_ns()) / 1.0e9;
      rt_capacity_.scene_grew(now);
      rt_reference_policy_.scene_grew(now);
    }
  }
  // The static forms' instances the tail now holds, and the chain's bytes after any relayout.
  note_rt_bytes();
  // Made again, the flags hold whatever the allocator left: the next frame fills both, which is
  // what a first frame does. Every block that did not move keeps its pairs and so its history, and
  // a pair whose block is new has a flag that only decides which occlusion pass tests it (the
  // picture is the same either way: pass 2 tests everything pass 1 did not draw).
  if (change.grew) flags_dirty_ = true;
  TileStats& tiles = stats_.tiles;
  ++tiles.changes;
  tiles.kept += change.layout.kept;
  tiles.rewritten += change.layout.rewritten;
  tiles.reused += change.layout.reused;
  tiles.appended += change.layout.appended;
  tiles.freed += change.layout.freed;
  tiles.compactions += change.layout.compacted ? 1u : 0u;
  tiles.tight += change.layout.tight ? 1u : 0u;
  tiles.grows += change.grew ? 1u : 0u;
  tiles.slots_written += change.slots_written;
  tiles.compared += change.compared;
  tiles.told += change.told_instances;
  tiles.compare_ns += static_cast<f64>(change.compare_ns);
  tiles.layout_ns += static_cast<f64>(change.layout_ns);
  tiles.write_ns += static_cast<f64>(change.write_ns);
  tiles.after_ns += static_cast<f64>(change.after_ns);
  const f64 ns = static_cast<f64>(time::monotonic_ns() - started);
  tiles.change_ns += ns;
  tiles.change_ns_max = ns > tiles.change_ns_max ? ns : tiles.change_ns_max;
  return true;
}

bool SceneRenderer::poll_shaders(Vector<std::string>& changed, std::string* error) {
  // R402b, R496, R527: the queue's thread, the settings swap's and the accumulation switch's
  // compile from the modules a poll replaces, so a poll that finds any at work leaves the library
  // alone and returns; a changed source is still changed at the next one (shader_reload.h).
  const gfx::PipelineRunner* accumulation = switch_ != nullptr ? switch_->runner.get() : nullptr;
  if (poll_shader_changes(shaders_, runner_.get(), swap_runner_.get(), accumulation, changed,
                          error) == 0)
    return true;
  return reload_pipelines(error);
}

bool SceneRenderer::reload_pipelines(std::string* error) {
  // R377: a developer's reload, counted apart from a pipeline made in play.
  const gfx::PipelineReloadScope reloading;
  drop_fact_set();  // R402: a set being made is made from the modules a reload replaces
  drop_settings_swap();  // R405: so is a settings change's
  drop_accumulation_switch();  // R496: and the accumulation's, begun again at the next frame
  frames_.wait_idle();
  if (retired_held_) retired_set_.destroy(*device_);
  retired_held_ = false;
  retiring_table_.destroy(*device_);  // R405: the frames that drew it are done (the wait above)
  retiring_table_ = Pipelines{};
  pipelines_.destroy(*device_);
  return create_pipelines(error) && (!linear_wanted() || create_frame_pass_pipelines(error));
}

ScenePipelineFacts SceneRenderer::pipeline_facts() const {
  ScenePipelineFacts facts;
  facts.water = scene_->has_water();
  facts.terrain = scene_->has_terrain_materials();
  facts.stochastic = scene_->has_stochastic_materials();
  facts.foliage = scene_->has_foliage_materials();
  facts.light_cap = light_cap_;
  facts.specular = scene_->has_specular_materials();
  facts.reflect = scene_->has_reflective_materials();
  facts.transmit = scene_->has_transmitting_materials();
  facts.pane_share = scene_->gives_transmitted_share();  // R270
  facts.projection = scene_->has_projected_materials();
  facts.masked = scene_->has_masked();
  facts.morphed = scene_->morphed();
  facts.dynamic = scene_->dynamic();
  facts.trail = scene_->trail().on();
  facts.rt_cache = scene_->rt_cache();
  facts.sky = sky_.active();
  facts.sky_adapted = sky_.active() && sky_.entry().exposure == scene::SkyExposure::Adapted;
  facts.sky_glow = sky_.active() && sky_.has_glow();
  facts.wet_reach = scene_->water_reach().width != 0u;
  facts.water_reflect_pass = water_reflect_pass_;
  facts.vertex_color = scene_->data().vertex_colors.any();
  facts.tint = scene_->data().tinted;
  facts.lamp_pictures = lamp_pictures_;  // R459
  facts.whitecaps = water_whitecaps_held(scene_->data());
  facts.live_fit = live_fit_bodies(*scene_, nullptr, nullptr) != 0u;
  facts.coat = scene_->has_coated_materials();  // R469
  facts.unshadowed_lamps = unshadowed_lamps_;   // R464
  facts.sun_disc = sun_disc_on_;                // R455
  facts.wet = wet_surfaces_held(scene_->data());  // W408
  facts.standing_water = standing_water_stated(scene_->data().terrain);  // W409
  facts.snow = scene_->has_snow_cover();
  facts.decals = decals_.any();
  facts.detail_map = scene_->has_detail_maps();
  return facts;
}

// The settings `create_motion` reads, read the same way (R377): what the load registers.
Vector<ScenePipeline> SceneRenderer::pipeline_list() const {
  const ScenePipelineFacts facts = pipeline_facts();
  ScenePipelineOptions options;
  options.diagnose = resolve_diagnose_;
  options.classes = resolve_classes_tunable();
  options.class_fold = resolve_class_fold_tunable();
  options.frame_passes = linear_wanted();
  options.exposure = exposure_options_from_tunables().adapt || facts.sky_adapted;
  options.white_sky = white_balance_reads_sky(resolved_, facts.sky);
  options.texture_feedback = !TextureFeedback::path_wanted().empty();
  u32 first = 0;
  u32 count = 0;
  options.texture_residency = scene_->texture_residency_run(first, count);
  options.accumulation = resolved_.reconstruction_inputs &&
                         resolved_.reconstruction_provider[0] == '\0' &&
                         resolved_.accumulation != Accumulation::Off;
  return scene_pipeline_list(facts, resolved_, options);
}

// The visible-pair counts of the frame that last used `slot`, per view and summed. The three
// indirect blocks of each view were copied into that view's nine words of the statistics block,
// in the order pass 1, pass 2, software.
// The rectangles and the tiers into the statistics, so a summary can say which monitor a row
// belongs to. They are the layout's and not a frame's, so they are copied when the layout is laid
// out — a capture is one or two frames and would otherwise report a run of zeros.
void SceneRenderer::fill_view_layout() noexcept {
  stats_.view_count = views_.size();
  for (u32 v = 0; v < views_.size(); ++v) {
    const View& source = views_[v];
    ViewStats& view = stats_.views[v];
    view.x = source.rect.x;
    view.y = source.rect.y;
    view.width = source.rect.width;
    view.height = source.rect.height;
    view.source_width = source.source_width;
    view.source_height = source.source_height;
    view.lod_scale = source.quality.lod_scale;
    view.shading_rate = source.quality.shading_rate;
  }
}

void SceneRenderer::fold_visible(u32 slot) {
  if (!resolved_.settings.cull) return;
  const auto* stats = static_cast<const u32*>(stat_blocks_[slot].mapped);
  stats_.visible_hw = 0;
  stats_.visible_pass2 = 0;
  stats_.visible_sw = 0;
  stats_.shadow_casters = 0;
  stats_.horizon_casters = 0;
  stats_.triangles_hw = 0;
  stats_.vertex_fallback = 0;
  for (u32 v = 0; v < view_count(); ++v) {
    const u32* block = stats + v * k_stat_words;
    ViewStats& view = stats_.views[v];
    view.visible_hw = block[resolved_.vertex_path ? 1 : 0];
    view.visible_pass2 = block[resolved_.vertex_path ? 4 : 3];
    // The software block counts the software rasterizer's survivors, or — in a frame that traces
    // shadows, which has no software pass — the shadow casters, which are not visible pairs.
    view.visible_sw = resolved_.casters ? 0u : block[6];
    view.shadow_casters = resolved_.casters ? block[6] : 0u;
    // The casters past the horizon, in the software block's second word, which the frame fills
    // with 1 and never dispatches when it has casters.
    view.horizon_casters = resolved_.caster_horizon && block[7] > 0 ? block[7] - 1u : 0u;
    stats_.visible_hw += view.visible_hw;
    stats_.visible_pass2 += view.visible_pass2;
    stats_.visible_sw += view.visible_sw;
    stats_.shadow_casters += view.shadow_casters;
    stats_.horizon_casters += view.horizon_casters;
    stats_.rt.horizon_casters = stats_.horizon_casters;
    if (resolved_.vertex_indexed) {
      view.triangles_hw = block[9] + block[11];
      view.vertex_fallback = block[10] + block[12];
    }
    stats_.triangles_hw += view.triangles_hw;
    stats_.vertex_fallback += view.vertex_fallback;
  }
  // Said once, because it is a budget question and not a per-frame event: those clusters drew the
  // same triangles through the capacity draw, whose raster pass was 1.8 times the indexed draw's on
  // the TITAN Xp's helmet grid.
  if (stats_.vertex_fallback > 0 && !vertex_fallback_warned_) {
    vertex_fallback_warned_ = true;
    ENGINE_LOG_WARN(log_renderer, "the vertex path's index budget overflowed",
                    log::field("clusters", stats_.vertex_fallback),
                    log::field("index_capacity", scene_->vertex_index_capacity()),
                    log::field("remedy", "raise renderer::k_vertex_index_budget"));
  }
  // The shadow cascades' cuts, behind the allocation record: what each cascade drew, and on the
  // indexed draw what its index budget sent to the fallback.
  stats_.shadow_pairs = 0;
  stats_.shadow_fallback = 0;
  stats_.lamp_map_pairs = 0;
  u32 lamp_high = 0;  // the fullest of the lamps' runs, for the runs' capacity below
  for (u32& pairs : stats_.shadow_pairs_per_cascade)
    pairs = 0;
  // R405's invariant, which every reader of the count here and in `record_frame` rests on: the
  // cull and statistics blocks, `resolved_` and the scene agree on the count of cascades, or the
  // maps are off (`resolved_.csm` false) and nothing sizes a write or a read by it; a settings swap
  // that cannot keep the three together turns the maps off (scene_renderer_swap.cpp).
  if (resolved_.csm) {
    const u32* shadow = stats + shadow_stat_base(view_count());
    const u32 count_word = resolved_.vertex_path ? 1u : 0u;
    // The lamps' runs (R461) begin at the count of cascades that slot's frame drew.
    const u32 lamps_from =
        resolved_.lamp_maps != 0 ? slot_cascades_[slot] : scene_->shadow_cascades();
    for (u32 c = 0; c < scene_->shadow_runs(); ++c) {
      const u32* block = shadow + u64{c} * k_shadow_stat_words;
      stats_.shadow_pairs += block[count_word];
      if (c >= lamps_from) {
        stats_.lamp_map_pairs += block[count_word];
        lamp_high = std::max(lamp_high, block[count_word]);
      } else {
        stats_.shadow_pairs_per_cascade[c] = block[count_word];
      }
      if (resolved_.vertex_indexed) stats_.shadow_fallback += block[4];
    }
    if (stats_.shadow_fallback > 0 && !shadow_fallback_warned_) {
      shadow_fallback_warned_ = true;
      ENGINE_LOG_WARN(log_renderer, "a shadow cascade's index budget overflowed",
                      log::field("clusters", stats_.shadow_fallback),
                      log::field("index_capacity", scene_->vertex_index_capacity()),
                      log::field("remedy", "raise renderer::k_vertex_index_budget"));
    }
  }
  // The fullest run and the drops (W51-5): what the runs' capacity is sized by.
  u32 high = lamp_high;
  for (u32 v = 0; v < view_count(); ++v) {
    const ViewStats& view = stats_.views[v];
    high =
        std::max({high, view.visible_hw, view.visible_pass2, view.visible_sw, view.shadow_casters});
  }
  for (u32 c = 0; resolved_.csm && c < scene_->shadow_cascades(); ++c)
    high = std::max(high, stats_.shadow_pairs_per_cascade[c]);
  stats_.run_high = high;
  stats_.run_drops = stats[k_run_drop_word];
  stats_.cascade_run_drops = stats[k_run_drop_word + 1];
  stats_.light_cap_pixels = stats[k_light_cap_word];  // R213
  stats_.surface_reflect_rays = stats[reflect_stat_word(view_count())];  // R71
  const u32 dropped = stats_.run_drops + stats_.cascade_run_drops;
  // Each submitted frame once, as the chain's sums (G133): a waited frame is folded when it finishes
  // and again when its slot comes round, which counted a redrawn attempt twice (W156-2).
  const u64 drop_submission = slot < slot_submission_.size() ? slot_submission_[slot] : 0;
  if (run_drop_folded_.size() <= slot) run_drop_folded_.resize(slot + 1, ~u64{0});
  const bool drops_fresh = run_drop_folded_[slot] != drop_submission;
  run_drop_folded_[slot] = drop_submission;
  stats_.run_drops_total += drops_fresh ? dropped : 0u;
  stats_.run_drop_frames += drops_fresh && dropped != 0 ? 1u : 0u;
  const u32 total = stats_.visible_pairs();
  stats_.visible_min = total < stats_.visible_min ? total : stats_.visible_min;
  stats_.visible_max = total > stats_.visible_max ? total : stats_.visible_max;
  if (resolved_.rt_chain) {
    const u32* rt = stats + u64{k_stat_words} * view_count() + k_alloc_words;
    RtStats& chain = stats_.rt;
    chain.built = rt[0];
    chain.wanted = rt[1];
    chain.peak_wanted = std::max(chain.peak_wanted, chain.wanted);
    // The bottom-level structures the frame built: the instances that referenced anything (R143).
    chain.blas_built = rt[gfx::k_cluster_record_count_blas];
    chain.peak_blas_built = std::max(chain.peak_blas_built, chain.blas_built);
    // The cache's words (gfx::k_cluster_record_count_words; renderer.md, "The resident cluster
    // structure cache"): the frame's references, its misses, what it built into the cache, what it
    // had no room for, and what it evicted.
    chain.cache_frame_overflow = scene_->rt_cache() ? rt[8] : 0u;  // the record's (R444), and
    chain.cache_frame_unbuilt = scene_->rt_cache() ? rt[11] : 0u;  // what the sums below add
    if (scene_->rt_cache()) {
      chain.references = rt[4];
      chain.references_wanted = rt[5];
      chain.peak_references_wanted = std::max(chain.peak_references_wanted, rt[5]);
      chain.cache_misses = rt[6];
      chain.cache_built = rt[7];
      // A frame that recorded none of the cache's passes (its scene had no instance for it) knows
      // nothing of the slots: the occupancy stays the last such frame's.
      if (slot < slot_rt_cache_.size() && slot_rt_cache_[slot] != 0) chain.cache_occupied = rt[10];
      // The sums take each submitted frame once: a frame somebody waited for is folded when it
      // finishes and again when its slot comes round, from the same words.
      const u64 submission = slot < slot_submission_.size() ? slot_submission_[slot] : 0;
      if (rt_cache_folded_.size() <= slot) rt_cache_folded_.resize(slot + 1, ~u64{0});
      const bool fresh = rt_cache_folded_[slot] != submission;
      rt_cache_folded_[slot] = submission;
      if (fresh) {
        chain.cache_built_total += rt[7];
        chain.cache_build_frames += rt[7] > 0 ? 1u : 0u;
        chain.cache_overflow += chain.cache_frame_overflow;
        chain.cache_unbuilt += chain.cache_frame_unbuilt;
        chain.cache_unbuilt_frames += chain.cache_frame_unbuilt > 0 ? 1u : 0u;
        chain.cache_evictions += rt[9];
      }
      // R268: a frame's overflow to the growth, once a frame, and none a frame recorded against
      // the cache before the last growth: the smaller one's shortage is answered already.
      if (rt_cache_growth_.on() && fresh && submission >= rt_cache_grown_at_)
        rt_cache_grow_to_ = rt_cache_growth_.observe(rt[8]);
      // Said once: a cost, not a change of the picture since R114 — those misses were built in the
      // frame's own set, which is the per-frame build the cache exists to save — unless the frame's
      // set had no room for them either (word 11), which is the chain's budget question.
      if (fresh && rt[8] > 0 && !rt_cache_overflow_warned_) {
        rt_cache_overflow_warned_ = true;
        ENGINE_LOG_WARN(log_renderer,
                        "the cluster structure cache had no room for a frame's misses; the frame "
                        "built them itself",
                        log::field("misses", rt[6]), log::field("frame_built", rt[8] - rt[11]),
                        log::field("unbuilt", rt[11]),
                        log::field("slots", scene_->rt_cache_slots()),
                        log::field("ceiling_mib", scene_->rt_cache_ceiling_mib()),
                        log::field("remedy",
                                   "raise the renderer.rt.cache_mib tunable, or let the cache "
                                   "grow with renderer.rt.cache_grow_mib"));
      }
    }
    if (rt[2] + rt[3] > 0) {
      // The sums take each submitted frame once, as the cache's do: a frame somebody waited for
      // (`render_offscreen`, a capture) is folded when it finishes and again when its slot comes
      // round, from the same words — which counted every blocking frame twice (G133). And only a
      // frame the caller counts (`count_frames`): a flight's warm-up is not its run.
      const u64 submission = slot < slot_submission_.size() ? slot_submission_[slot] : 0;
      const bool fresh = slot >= rt_drop_folded_.size() || rt_drop_folded_[slot] != submission;
      if (slot < rt_drop_folded_.size()) rt_drop_folded_[slot] = submission;
      if (fresh && (slot >= slot_counted_.size() || slot_counted_[slot] != 0)) {
        ++chain.overflow_frames;
        chain.dropped_instances += rt[2];
        chain.dropped_caster_instances += rt[3];
      }
      // Said once, because it is a capacity question: those instances cast no shadow this frame
      // (and under the ray path were not in the picture), the casters' lost only the shadows of
      // what faces away from the camera. Frames before a growth lands can do it; a run that keeps
      // doing it is past its budget.
      //
      // **And it names its bound** (R143; renderer.md, "The warning names its bound"): the
      // capacities are the ones this frame was recorded against, not the scene's now — a growth
      // lands between the two — and the bound says whether a budget was met or a growth was in
      // flight. Said once per bound, so a run whose first drop was a growth still says when it
      // meets its budget. `wanted` holds the cache's misses the frame had to build itself.
      const u32 built_capacity = slot < slot_rt_capacity_.size() ? slot_rt_capacity_[slot] : 0u;
      const u32 built_references =
          slot < slot_rt_references_.size() ? slot_rt_references_[slot] : 0u;
      const bool cached = scene_->rt_cache();
      const u32 bound =
          rt_drop_bound(chain.wanted, built_capacity, scene_->rt_capacity_limit(),
                        cached ? rt[5] : 0u, built_references, scene_->rt_reference_limit());
      if (fresh) {
        if (chain.first_drop_bound == 0) chain.first_drop_bound = bound;
        chain.last_drop_bound = bound;
      }
      const u32 bound_bit = 1u << (bound & 15u);
      if ((rt_overflow_warned_ & bound_bit) == 0) {
        rt_overflow_warned_ |= bound_bit;
        ENGINE_LOG_WARN(log_renderer, "the ray tracing chain dropped instances' structures",
                        log::field("bound", rt_bound_name(bound)),
                        log::field("unit", "cluster structures"),
                        log::field("wanted", chain.wanted), log::field("built", chain.built),
                        log::field("capacity", built_capacity),
                        log::field("limit", scene_->rt_capacity_limit()),
                        log::field("from_cache", cached ? rt[8] : 0u),
                        log::field("references_wanted", cached ? rt[5] : 0u),
                        log::field("references", cached ? rt[4] : 0u),
                        log::field("reference_capacity", built_references),
                        log::field("reference_limit", scene_->rt_reference_limit()),
                        log::field("instances", rt[2]), log::field("caster_instances", rt[3]),
                        log::field("drawn_first", resolved_.ray_path),
                        log::field("budget_mib", scene_->rt_budget_mib()),
                        log::field("remedy", rt_bound_remedy(bound)));
      }
    }
  }
  if (resolved_.deform_pass) {
    const u32* alloc = stats + u64{k_stat_words} * view_count();
    stats_.deform_vertices = alloc[0];
    stats_.deform_entries = alloc[1];
    stats_.deform_overflow_entries = alloc[2];
    stats_.deform_overflow_vertices = alloc[3];
    stats_.deform_peak_vertices = stats_.deform_vertices > stats_.deform_peak_vertices
                                      ? stats_.deform_vertices
                                      : stats_.deform_peak_vertices;
    // Said once, because it is a budget question and not a per-frame event: those pairs drew
    // their rest pose, which is visible on a character and invisible in a frame time.
    if (stats_.deform_overflow_entries > 0 && !deform_overflow_warned_) {
      deform_overflow_warned_ = true;
      ENGINE_LOG_WARN(log_renderer, "the deformed-vertex pool overflowed",
                      log::field("entries", stats_.deform_overflow_entries),
                      log::field("vertices", stats_.deform_overflow_vertices),
                      log::field("pool_vertices", scene_->deform_pool_vertices()),
                      log::field("remedy", "raise RenderSettings::deform_pool_mib"));
    }
  }
}

namespace {
// The frame capture's frame numbers: one sequence for every renderer of the process.
std::atomic<u64> g_capture_frames{0};
}  // namespace

// The frame that last used `slot` into the frame capture, when it began with the capture on:
// every GPU timer zone under its own name, and the frame's CPU spans (`FrameCpu`), against the
// number the frame began with (renderer.md, "The frame capture"). Nothing when the capture is off.
// A nested zone (a resolve class's) carries its depth, so the trace lays it inside its holder.
void SceneRenderer::record_capture(u32 slot) const {
  const u64 frame = slot < slot_capture_.size() ? slot_capture_[slot] : 0;
  if (frame == 0 || !profiling::capture_enabled()) return;
  for (const gfx::GpuTimer::Zone& zone : timer_.results())
    profiling::capture_value(profiling::CaptureTrack::gpu, zone.name, frame, zone.ms, zone.depth);
  if (slot >= slot_cpu_.size()) return;
  const FrameCpu& cpu = slot_cpu_[slot];
  const struct {
    const char* name;
    f64 ms;
  } spans[] = {{"renderer.wait", cpu.wait_ms},     {"renderer.begin", cpu.begin_ms},
               {"renderer.tables", cpu.tables_ms}, {"renderer.terrain", cpu.terrain_ms},
               {"renderer.passes", cpu.passes_ms}, {"renderer.compile", cpu.compile_ms},
               {"renderer.record", cpu.record_ms}, {"renderer.submit", cpu.submit_ms}};
  for (const auto& span : spans)
    profiling::capture_value(profiling::CaptureTrack::cpu, span.name, frame, span.ms);
}

void SceneRenderer::collect_slot(u32 slot) {
  fold_visible(slot);
  // The page feedback of the frame that last used this slot, read now that the slot has come
  // around and the GPU is known to be done with it. This is the whole of §4.9's "the CPU reads it
  // back N frames later without stalling": N is `frames_in_flight`.
  const StreamStats before = stats_.stream;
  streamer_.consume(slot);
  stats_.stream = streamer_.stats();
  // The frame on its own, beside the sums: which one it was, its visible counts (just folded),
  // its zones, and what streaming did since the last fold.
  FrameStats& last = stats_.last;
  last = FrameStats{};
  last.frame = slot < slot_frame_.size() ? slot_frame_[slot] : 0;
  last.submission = slot < slot_submission_.size() ? slot_submission_[slot] : 0;
  last.pairs = slot < slot_pairs_.size() ? slot_pairs_[slot] : 0;
  last.instances = slot < slot_instances_.size() ? slot_instances_[slot] : 0;
  last.hole_pairs = slot < slot_holes_.size() ? slot_holes_[slot] : 0;
  last.table_slots = slot < slot_table_slots_.size() ? slot_table_slots_[slot] : 0;
  last.table_pairs = slot < slot_table_pairs_.size() ? slot_table_pairs_[slot] : 0;
  if (last.table_slots > 0) {
    ++stats_.tiles.table_frames;
    stats_.tiles.table_slots += last.table_slots;
    stats_.tiles.table_pairs += last.table_pairs;
  }
  last.visible_hw = stats_.visible_hw;
  last.visible_pass2 = stats_.visible_pass2;
  last.visible_sw = stats_.visible_sw;
  last.shadow_casters = stats_.shadow_casters;
  last.shadow_pairs = stats_.shadow_pairs;
  last.uploads = static_cast<u32>(stats_.stream.uploads - before.uploads);
  last.upload_bytes = stats_.stream.uploads_bytes - before.uploads_bytes;
  last.evictions = static_cast<u32>(stats_.stream.evictions - before.evictions);
  last.requests = static_cast<u32>(stats_.stream.requests - before.requests);
  last.pages_resident = stats_.stream.pages_resident;
  last.pending = stats_.stream.pending;
  last.loads_in_flight = stats_.stream.loads_in_flight;
  last.pool_pages = stats_.stream.pool_pages;
  last.rt_built = stats_.rt.built;
  last.rt_wanted = stats_.rt.wanted;
  last.rt_capacity = scene_->rt_capacity();
  // The capacity the frame was recorded against (R128): `rt_capacity` is the scene's when the
  // frame is folded, which a growth between the two has already moved, so a frame short of its
  // demand read against it looked short of a capacity it never had.
  last.rt_built_capacity = slot < slot_rt_capacity_.size() ? slot_rt_capacity_[slot] : 0u;
  rt_memory_.folded(slot);  // R550
  last.rt_references = stats_.rt.references;
  last.rt_cache_built = stats_.rt.cache_built;
  last.rt_cache_overflow = stats_.rt.cache_frame_overflow;  // R444
  last.rt_cache_unbuilt = stats_.rt.cache_frame_unbuilt;
  last.rt_micromaps = rt_micromaps_;
  if (slot < slot_water_.size()) {
    const SlotWater& water = slot_water_[slot];
    last.water_reflect = water.reflect;
    last.water_reflect_views = water.reflect_views;
    last.water_reflect_level_m = water.reflect_level_m;
    last.water_refract = water.refract;
    last.water_refract_views = water.refract_views;
    last.water_refract_floor_m = water.refract_floor_m;
  }
  // The words the frame's resolve drew under (T70), from its own index as `record_frame` took
  // them: the tunables are measurement switches set before a run, never moved inside one.
  // What the frame's accumulation took from its history (R194 leg 2; the record's `history_*`).
  if (accumulation_ != nullptr) {
    const AccumulationPass::Census census = accumulation_->census(slot);
    last.history_pixels = census.pixels;
    last.history_taken = census.taken;
    last.history_trusted = census.trusted;
    last.history_fresh = census.fresh;
    last.history_runs = census.runs;
    last.history_whole = census.whole;
    last.history_witnessed = census.witnessed;
  }
  last.resolve_stop = resolve_stop_tunable(last.frame);
  last.resolve_sweep = resolve_sweep_word(last.frame);  // R316
  last.light_cap_pixels = stats_.light_cap_pixels;  // R213
  last.surface_reflect = stats_.surface_reflect;  // R71
  last.surface_reflect_views = stats_.surface_reflect_views;
  last.surface_reflect_rays = stats_.surface_reflect_rays;
  last.sun_ray_rule = shadow_ray_rule(last.frame, resolved_.shadow_opaque_coverage).index;
  last.rt_cache_evicted = static_cast<u32>(stats_.rt.cache_evictions - rt_evictions_folded_);
  rt_evictions_folded_ = stats_.rt.cache_evictions;
  ++stats_.folded;
  if (!timer_.results().empty()) {
    last.timed = true;
    for (u32 v = 0; v < view_count(); ++v) {
      last.gpu_cull += timer_.ms(k_zone_names[k_zone_cull][v]);
      last.gpu_hw += timer_.ms(k_zone_names[k_zone_hw][v]);
      last.gpu_sw += timer_.ms(k_zone_names[k_zone_sw][v]);
      last.gpu_hiz += timer_.ms(k_zone_names[k_zone_hiz][v]);
      last.gpu_resolve += timer_.ms(k_zone_names[k_zone_resolve][v]);
      last.gpu_deform += timer_.ms(k_zone_names[k_zone_deform][v]);
      last.gpu_trace += timer_.ms(k_zone_names[k_zone_trace][v]);
    }
    last.gpu_deform_alloc = timer_.ms("deform alloc");
    // The static shape caches' rebuilds (R124): one dispatch per cached instance on a frame whose
    // morph weights changed, zero on every other.
    // And the live bodies' fitted levels (W241), as much a step before the frame's cut that only a
    // deforming body has; no zone, and nothing added, where no body is fitted.
    last.gpu_deform_cache = timer_.ms("deform cache") + timer_.ms("live fit");
    last.gpu_rt_records = timer_.ms("records");
    last.gpu_rt_ranges = timer_.ms("ranges");
    last.gpu_rt_drop = timer_.ms("ranges drop");
    last.gpu_rt_emit = timer_.ms("emit");
    last.gpu_rt_cache = timer_.ms("cache");
    last.gpu_tlas = timer_.ms("tlas");
    last.gpu_clas = timer_.ms("clas");
    last.gpu_clas_cache = clas_cache_ms(timer_);  // R444: both slot classes' builds
    last.gpu_blas = timer_.ms("blas");
    // R260, R276: the reflections' far field's top level, 0 in a frame that keeps the one it has.
    last.gpu_rt = last.gpu_rt_records + last.gpu_rt_ranges + last.gpu_rt_drop + last.gpu_rt_emit +
                  last.gpu_clas + last.gpu_blas + last.gpu_tlas + cache_ms(timer_) +
                  timer_.ms("far tlas instances") + timer_.ms("far tlas");
    // The instance passes and the meshes' spheres are the cull's (R16, R173): counted in its zones.
    last.gpu_cull += cull_zones_ms(timer_, k_cull_zones) + timer_.ms("mesh bounds");  // R188 s0
    last.gpu_shadow_cull = timer_.ms("shadow cull") + cull_zones_ms(timer_, k_shadow_cull_zones);
    last.gpu_shadow = last.gpu_shadow_cull + timer_.ms("shadow");
    last.gpu_pair_expand = timer_.ms("pair expand");
    last.gpu_tables = timer_.ms("table carry") + timer_.ms("pair shift") + timer_.ms("table copy") +
                      last.gpu_pair_expand;
    last.gpu_terrain_upload = timer_.ms("terrain upload");
    last.gpu_sky = timer_.ms("sky");
    // R380: with the water's reflection pass, another pass before the resolve that takes rays out
    // of it; each zone has its own name in the frame's zones.
    last.gpu_half_sun = timer_.ms("half sun") + timer_.ms("water reflect");
    last.gpu_motion = timer_.ms("motion") + timer_.ms("motion pool");
    last.gpu_resolve_classify = timer_.ms("resolve classify");
    last.gpu_gi_trace = timer_.ms("gi sample") + timer_.ms("gi hits");
    last.gpu_gi_fold = timer_.ms("gi fold");
    last.gpu_frame_steps = frame_step_zones_ms();  // R252: every registered step's zone
    for (u32 p = 0; p < frame_pass_count_; ++p)
      last.gpu_frame_passes += timer_.ms(frame_passes_[p].zone);
    last.gpu_frame_passes += timer_.ms("frame encode") + timer_.ms("accumulate head");  // R342
    // The texture residency's feedback (R172 stage 2) is no bucket's: its own account has it.
    if (texture_residency_ != nullptr)
      scene_->texture_residency_feedback_ms(timer_.ms("texture residency"));
    last.gpu_total = timer_.total_ms();
    // What no bucket names (R130): the record's buckets are disjoint — `clas`, `blas` and the
    // chain's other zones inside `rt`, `shadow_cull` inside `shadow` — so the total less the
    // top-level ones (the pass list's `top`) is what the timer measured and the record would
    // otherwise fold into none.
    f64 named = 0.0;
#define ENGINE_RENDERER_PASS_NAMED(name, top) \
  if constexpr (top) named += last.gpu_##name;
    ENGINE_RENDERER_PASS_BUCKETS(ENGINE_RENDERER_PASS_NAMED)
#undef ENGINE_RENDERER_PASS_NAMED
    last.gpu_unbucketed = std::max(0.0, last.gpu_total - named);
    // The run's sums, bucket by bucket from the same list (T85): each is the frame's own.
#define ENGINE_RENDERER_PASS_FOLD(name, top) stats_.gpu_##name += last.gpu_##name;
    ENGINE_RENDERER_PASS_BUCKETS(ENGINE_RENDERER_PASS_FOLD)
#undef ENGINE_RENDERER_PASS_FOLD
    ++stats_.timed_frames;
    stats_.tiles.gpu_tables += last.gpu_tables;
    stats_.tiles.gpu_pair_expand += last.gpu_pair_expand;
  }
  record_capture(slot);
  // What sampled the frame over time (ADR-0064): its record's block, and whether its times are a
  // cost.
  last.reconstruction = reconstruction();
  last.terrain_upload_bytes = slot < slot_terrain_bytes_.size() ? slot_terrain_bytes_[slot] : 0;
  last.cpu = slot < slot_cpu_.size() ? slot_cpu_[slot] : FrameCpu{};
  // The frame on the GPU's own clock (W155): its marks, and with a calibrated clock where they fell
  // against its submission and the frame before it.
  if (const gfx::GpuTimer::FrameSpan& span = timer_.frame_span(); span.valid) {
    last.gpu.valid = true;
    last.gpu.span_ms = span.span_ms;
    last.gpu.first_ns = span.first_ns;  // R285: the zones' starts are from this mark
    if (frame_zones_) last.gpu.zones = timer_.results();
    const i64 submitted = slot < slot_submit_ns_.size() ? slot_submit_ns_[slot] : 0;
    if (span.first_ns != 0 && submitted != 0) {
      last.gpu.calibrated = true;
      last.gpu.queued_ms = std::max(0.0, static_cast<f64>(span.first_ns - submitted) / 1.0e6);
      const i64 free_from = std::max(submitted, gpu_last_ns_);
      last.gpu.elsewhere_ms = std::max(0.0, static_cast<f64>(span.first_ns - free_from) / 1.0e6);
      // R228: the card between our frames, and the part of it it waited for our submission.
      if (gpu_last_ns_ != 0) {
        last.gpu.idle_ms = std::max(0.0, static_cast<f64>(span.first_ns - gpu_last_ns_) / 1.0e6);
        const i64 handed = std::min(submitted, span.first_ns);
        last.gpu.starved_ms = std::max(0.0, static_cast<f64>(handed - gpu_last_ns_) / 1.0e6);
      }
    }
    gpu_last_ns_ = span.last_ns;
  }
  last.visibility_m = slot < slot_visibility_.size() ? slot_visibility_[slot] : -1.0f;
  last.gi = frame_gi(slot);  // R327: the bounce's counts, the same frame's as its zones
  if (slot < slot_transfer_.size()) last.gpu.transfer = slot_transfer_[slot];  // R227
  // T448: what the frame asked of the timer, counted whether or not its timestamps came back.
  last.gpu.timer_zones = timer_.zones_opened();
  last.gpu.timer_zones_lost = timer_.zones_dropped();
  stats_.timer.most_zones = std::max(stats_.timer.most_zones, last.gpu.timer_zones);
  stats_.timer.most_lost = std::max(stats_.timer.most_lost, last.gpu.timer_zones_lost);
  stats_.terrain_upload_bytes += last.terrain_upload_bytes;
  if (!timer_.results().empty()) {
    for (u32 v = 0; v < view_count(); ++v) {
      ViewStats& view = stats_.views[v];
      view.gpu_cull += timer_.ms(k_zone_names[k_zone_cull][v]);
      view.gpu_hw += timer_.ms(k_zone_names[k_zone_hw][v]);
      view.gpu_sw += timer_.ms(k_zone_names[k_zone_sw][v]);
      view.gpu_hiz += timer_.ms(k_zone_names[k_zone_hiz][v]);
      view.gpu_resolve += timer_.ms(k_zone_names[k_zone_resolve][v]);
      view.gpu_deform += timer_.ms(k_zone_names[k_zone_deform][v]);
      view.gpu_trace += timer_.ms(k_zone_names[k_zone_trace][v]);
    }
  }
  fold_sky(slot);
  // The cache's counts too (R69 stage 4): until then only `render_offscreen`'s collect folded
  // them, so a pipelined flight (engine-view's camera paths) never filled `Stats::gi` and
  // `renderer.gi.log` printed nothing there (stages 2 and 3 both met it).
  fold_gi(slot);
  // T378: the fold is whole; whoever records frames takes it now (`set_fold_listener`).
  if (fold_listener_ != nullptr) fold_listener_(fold_context_, *this);
}

// The sky's sums of the frame that last used this slot (gfx::SkyFrame): the exposure it was drawn
// at and what it was metered from.
void SceneRenderer::fold_sky(u32 slot) {
  if (!sky_.active() || resolved_.direct) return;
  const u32 cascades = resolved_.csm ? scene_->shadow_runs() : 0u;
  gfx::SkyFrame sums;
  std::memcpy(
      &sums,
      static_cast<const u8*>(stat_blocks_[slot].mapped) + sky_stat_offset(view_count(), cascades),
      sizeof(sums));
  stats_.sky.exposure = sums.exposure.x;
  stats_.sky.ev100 = sums.exposure.y;
  stats_.sky.lux = sums.exposure.z;
  stats_.sky.sky_lux = sums.exposure.w;
}

// The world-space cache's counts of the frame that last used this slot (R69 stage 2), and with
// `renderer.gi.log` one log line a frame of them: how a walk fills the cache is read from these.
void SceneRenderer::fold_gi(u32 slot) {
  if (!gi_cache_.buffer.valid()) return;
  // R327: only a frame that ran the bounce copied its counts into the slot's block; any other
  // frame's block holds an older frame's words, which are not this frame's to fold.
  const u32 counted = slot < slot_gi_frame_.size() ? slot_gi_frame_[slot] : 0u;
  if (counted == 0) return;
  const u32 cascades = resolved_.csm ? scene_->shadow_runs() : 0u;
  u32 words[gfx::k_gi_stat_block_words];
  std::memcpy(
      words,
      static_cast<const u8*>(stat_blocks_[slot].mapped) + gi_stat_offset(view_count(), cascades),
      sizeof(words));
  GiStats& gi = stats_.gi;
  gi.rays = words[gfx::k_gi_stat_rays];
  gi.samples = words[gfx::k_gi_stat_samples];
  gi.young = words[gfx::k_gi_stat_young];
  gi.dropped = words[gfx::k_gi_stat_dropped];
  gi.cells = words[gfx::k_gi_stat_cells];
  gi.young_cells = words[gfx::k_gi_stat_young_cells];
  gi.evicted = words[gfx::k_gi_stat_evicted];
  gi.expired = words[gfx::k_gi_stat_expired];
  gi.shell = words[gfx::k_gi_stat_shell];
  gi.shell_hits = words[gfx::k_gi_stat_shell_hits];
  gi.shell_near = words[gfx::k_gi_stat_shell_near];
  gi.shell_kept = words[gfx::k_gi_stat_shell_kept];
  gi.let_go = words[gfx::k_gi_stat_let_go];
  gi.followed = words[gfx::k_gi_stat_followed];
  gi.guided = words[gfx::k_gi_stat_guided];
  gi.hits = words[gfx::k_gi_stat_hits];
  gi.sky_rays = resolved_.gi_hit_sky_ray ? words[gfx::k_gi_stat_sky_rays] : 0u;
  if (resolved_.gi_log) {
    ENGINE_LOG_INFO(log_renderer, "gi cache", log::field("frame", gi_frame_),
                    log::field("rays", gi.rays), log::field("samples", gi.samples),
                    log::field("young", gi.young), log::field("dropped", gi.dropped),
                    log::field("cells", gi.cells), log::field("young_cells", gi.young_cells),
                    log::field("evicted", gi.evicted), log::field("expired", gi.expired),
                    log::field("shell", gi.shell), log::field("shell_hits", gi.shell_hits),
                    log::field("shell_near", gi.shell_near),
                    log::field("shell_kept", gi.shell_kept), log::field("let_go", gi.let_go),
                    log::field("followed", gi.followed), log::field("guided", gi.guided),
                    log::field("hits", gi.hits),          // R564: 0 without the split
                    log::field("sky_rays", gi.sky_rays),  // R586: 0 without its setting
                    log::field("counted", counted));      // R327: the frame the counts are of
  }
}

void SceneRenderer::collect_visible() {
  fold_visible(frames_.slot());
  fold_sky(frames_.slot());
  fold_gi(frames_.slot());
}

// R327 (the record's `gi`): the bounce's counts of the frame that last used this slot, put in that
// frame's own `FrameStats` beside its zones. A frame that ran no bounce copied nothing into its
// block, so nothing is read: `cache_frame` 0, and the record carries none.
FrameGiCounts SceneRenderer::frame_gi(u32 slot) const noexcept {
  FrameGiCounts out;
  if (!gi_cache_.buffer.valid() || slot >= slot_gi_frame_.size() || slot_gi_frame_[slot] == 0)
    return out;
  const u32 cascades = resolved_.csm ? scene_->shadow_runs() : 0u;
  u32 words[gfx::k_gi_stat_block_words];
  std::memcpy(
      words,
      static_cast<const u8*>(stat_blocks_[slot].mapped) + gi_stat_offset(view_count(), cascades),
      sizeof(words));
  out.cache_frame = slot_gi_frame_[slot];
  out.rays = words[gfx::k_gi_stat_rays];
  out.samples = words[gfx::k_gi_stat_samples];
  out.young = words[gfx::k_gi_stat_young];
  out.dropped = words[gfx::k_gi_stat_dropped];
  out.cells = words[gfx::k_gi_stat_cells];
  out.young_cells = words[gfx::k_gi_stat_young_cells];
  out.evicted = words[gfx::k_gi_stat_evicted];
  out.expired = words[gfx::k_gi_stat_expired];
  out.shell = words[gfx::k_gi_stat_shell];
  out.shell_hits = words[gfx::k_gi_stat_shell_hits];
  out.shell_near = words[gfx::k_gi_stat_shell_near];
  out.shell_kept = words[gfx::k_gi_stat_shell_kept];
  out.let_go = words[gfx::k_gi_stat_let_go];
  out.followed = words[gfx::k_gi_stat_followed];
  out.guided = words[gfx::k_gi_stat_guided];
  out.sky_rays = resolved_.gi_hit_sky_ray ? words[gfx::k_gi_stat_sky_rays] : 0u;
  return out;
}

// R228 (Desc::frame_priority): a call a frame costs a tunable read and a thread index; the OS is
// asked only when the level or the thread changes. A thread's own priority is read before the
// renderer first changes it, and given back through a hold, from whichever thread is running.
void SceneRenderer::apply_frame_priority() noexcept {
  const i64 named = frame_priority.get();
  const i64 wanted = named >= 0 ? named : static_cast<i64>(desc_.frame_priority);
  const u32 thread = platform::current_thread_index();
  if (thread == frame_thread_ && wanted == frame_priority_applied_) return;
  if (thread != frame_thread_) {
    restore_frame_priority();  // the thread the frames leave gets its own back
    frame_thread_ = thread;
    frame_priority_applied_ = 0;
    if (wanted == 0) return;
  }
  if (frame_thread_hold_ == 0) {
    frame_thread_prior_ = static_cast<u8>(platform::current_thread_priority());
    frame_thread_hold_ = platform::hold_current_thread();
  }
  platform::ThreadPriority level = static_cast<platform::ThreadPriority>(frame_thread_prior_);
  if (wanted == 1) level = platform::ThreadPriority::AboveNormal;
  if (wanted >= 2) level = platform::ThreadPriority::High;
  (void)platform::set_current_thread_priority(level);
  frame_priority_applied_ = wanted;
}

void SceneRenderer::restore_frame_priority() noexcept {
  if (frame_thread_hold_ != 0) {
    (void)platform::set_held_thread_priority(
        frame_thread_hold_, static_cast<platform::ThreadPriority>(frame_thread_prior_));
    platform::release_held_thread(frame_thread_hold_);
  }
  frame_thread_hold_ = 0;
  frame_thread_ = ~0u;
  frame_priority_applied_ = 0;
}

void SceneRenderer::begin_frame() {
  // The frame capture's mark (profiling.md, "The frame capture"; renderer.md, "The frame
  // capture"): a frame begins with its wait for the slot, under a number no other renderer of the
  // process gives a frame, so two scenes' frames in one capture stay apart.
  capture_frame_ = 0;
  if (profiling::capture_enabled()) {
    capture_frame_ = g_capture_frames.fetch_add(1, std::memory_order_relaxed) + 1;
    profiling::capture_frame(capture_frame_);
  }
  // R377 (gfx.md, "Pipelines after the first frame"): a frame has been recorded and submitted, so
  // what its first use made is behind the mark; every pipeline made from here on is counted late.
  if (!first_frame_marked_ && submitted_ > 0) {
    gfx::mark_first_frame(*device_);
    first_frame_marked_ = true;
  }
  // The wait for the slot first, on its own clock: it is the GPU's time, and what follows it — the
  // slot's deferred frees, its timestamps, the fold, a step of the chain's capacity — is the CPU's
  // (`FrameCpu`).
  apply_frame_priority();  // R228: the host's, or the named tunable's
  device_waits_begun_ = gfx::device_waits_on_thread();
  const i64 wait_started = time::monotonic_ns();
  // R228: whether the wait stops at all.
  bool blocked = false;
  if (const u64 value = frames_.next_slot_value(); value != 0) {
    blocked = frames_.completed() < value;
    if (blocked) (void)frames_.wait(value);
  }
  const i64 begin_started = time::monotonic_ns();
  frame_cpu_ = FrameCpu{};
  frame_cpu_.wait_ms = static_cast<f64>(begin_started - wait_started) / 1.0e6;
  frame_cpu_.wait_blocked = blocked;
  // Between frames: a little of the tail's next CPU table block, ahead of its growth (W155).
  if (scene_ != nullptr && scene_->dynamic())
    scene_->prepare_table_room(static_cast<usize>(table_room_kib.get()) * 1024u);
  // R405: a settings change made since, in at this frame's start, before its first command.
  // No string here: a debug build's heap proxy would make every frame after a change allocate.
  if (swap_ != nullptr) adopt_settings_swap();
  if (switch_ != nullptr) adopt_accumulation_switch();  // R496: the same for a game's own switch
  if (edge_filter_ != nullptr) edge_filter_->begin_frame(accumulation_ == nullptr);  // R478
  commands_ = frames_.begin_frame();
  // The slot's last frame has completed: the chain's buffers retired while it was recorded go to
  // the worker (R128), as the slot's deferred frees did in `begin_frame` above.
  release_rt_retired(frames_.slot());
  free_retired_tlas(false);
  adopt_fact_set();  // R402: a tile's pipelines made since, in at this frame's boundary
  timer_.begin_frame(commands_, frames_.slot());
  // **The wait by what the GPU was doing** (W155; renderer.md, "What a slot wait was"): the frame
  // waited for is the one whose marks the timer just read, so its first and last commands on the
  // host's clock split this frame's wait into the GPU inside it, before it started, and after it.
  if (const gfx::GpuTimer::FrameSpan& awaited = timer_.frame_span();
      awaited.valid && awaited.last_ns != 0) {
    const i64 lo = std::max(wait_started, awaited.first_ns);
    const i64 hi = std::min(begin_started, awaited.last_ns);
    const i64 inside = hi > lo ? hi - lo : 0;
    const i64 late = begin_started - std::max(wait_started, awaited.last_ns);
    const i64 wait = begin_started - wait_started;
    const i64 late_clamped = std::clamp<i64>(late, 0, wait - inside);
    frame_cpu_.wait_split = true;
    frame_cpu_.wait_gpu_ms = static_cast<f64>(inside) / 1.0e6;
    frame_cpu_.wait_late_ms = static_cast<f64>(late_clamped) / 1.0e6;
    frame_cpu_.wait_before_ms = static_cast<f64>(wait - inside - late_clamped) / 1.0e6;
  }
  // The frame that last used this slot has completed: its statistics are readable.
  if (submitted_ >= frames_.frames_in_flight()) {
    collect_slot(frames_.slot());
    // What it built is what the ray tracing chain is sized by (rt_capacity.h). A resize waits for
    // the device, so it happens here — before this frame records anything — and only when the
    // demand crossed a threshold, never as a matter of course.
    if (resolved_.rt_chain && !rt_hold_) {
      rt_observed_ = true;
      const f64 now = static_cast<f64>(begin_started) / 1.0e9;
      const u32 next = rt_capacity_.observe(stats_.rt.wanted, now);
      const bool gives_back = rt_capacity_.guess_given_back() == scene_->rt_capacity();
      if (gives_back && next < scene_->rt_capacity() && !rt_step_pending()) {
        ENGINE_LOG_INFO(log_renderer, "the ray tracing chain's first capacity was a guess",
                        log::field("held", scene_->rt_capacity()), log::field("fit", next),
                        log::field("wanted", stats_.rt.wanted),
                        log::field("union_clusters", scene_->rt_union_clusters()));
      }
      // The cache's references by a policy of their own, the same arithmetic (rt_capacity.h).
      const u32 next_references =
          scene_->rt_cache() ? rt_reference_policy_.observe(stats_.rt.references_wanted, now) : 0u;
      const bool references_moved =
          scene_->rt_cache() && next_references != scene_->rt_reference_capacity();
      const i64 resize_started = time::monotonic_ns();
      // **A step is made on the worker and taken when it is ready** (R152; renderer.md, "A step is
      // made on the worker"): the policy's answer starts the making, the frames go on recording
      // into the chain they have, and the frame that finds the step made takes it, which is a
      // handful of assignments. Only a frame whose read-back demand is already past what the
      // chain holds waits for it: that frame would drop structures, and the wait is the
      // allocation alone, never a free or the device.
      const bool short_now =
          stats_.rt.wanted > scene_->rt_capacity() ||
          (scene_->rt_cache() && stats_.rt.references_wanted > scene_->rt_reference_capacity());
      bool stepped = take_rt_step(short_now);
      const bool step = next != scene_->rt_capacity() || references_moved;
      // Not in the frame that took one: the policy answered for the capacity before it.
      if (step && !stepped && !rt_step_pending()) {
        if (rt_step_on_worker_tunable() && rt_swap_resize_tunable() &&
            start_rt_step(next, next_references)) {
          if (short_now) stepped = take_rt_step(true);
        } else {
          stepped = true;
          if (!apply_rt_capacity(next, nullptr, false, next_references)) {
            // The allocation failed: the device is out of memory. Say so and fall back to the
            // smallest step, which a frame can still record into, rather than drawing with nothing.
            ENGINE_LOG_ERROR(log_renderer, "the ray tracing chain could not be resized",
                             log::field("capacity", next));
            if (apply_rt_capacity(rt_capacity_.config().step, nullptr)) rt_memory_.fell_back();
          }
        }
      }
      // The step's own share of `begin_ms` (R130): an unswapped step's wait for the device lands
      // here, never in `wait_ms`, which is the slot's.
      if (stepped)
        frame_cpu_.resize_ms = static_cast<f64>(time::monotonic_ns() - resize_started) / 1.0e6;
      // R268: the cluster cache grown from use, behind the chain's own step and never beside it.
      if (rt_cache_growth_.on() && !stepped) step_rt_cache();
    }
    step_runs(begin_started);  // the visible list's runs by the frame's fill (W51-5)
  }
  rt_memory_.frame(*device_);  // R550: the sparse sample, inside `begin_ms` as a step's is
  frame_cpu_.begin_ms = static_cast<f64>(time::monotonic_ns() - begin_started) / 1.0e6;
  recording_ = true;
}

void SceneRenderer::retire_rt_buffer(const gfx::BufferResource& buffer) {
  if (!rt_free_on_worker_tunable()) {
    frames_.defer_destroy(buffer);
    return;
  }
  if (rt_freer_ == nullptr) rt_freer_ = new RtFreer(*device_, frames_.frames_in_flight());
  rt_freer_->batches[frames_.slot()].pending.push_back(buffer);
}

// The top-level structures a swapped relayout retired (T152), each once the last frame submitted
// before it has completed, and its bindless slot with it; `all` with the device idle.
void SceneRenderer::free_retired_tlas(bool all) noexcept {
  if (retired_tlas_.empty()) return;
  const u64 completed = all ? ~u64{0} : frames_.completed();
  u32 kept = 0;
  bool released = false;
  for (u32 i = 0; i < retired_tlas_.size(); ++i) {
    RetiredTlas& retired = retired_tlas_[i];
    if (retired.after > completed) {
      retired_tlas_[kept++] = retired;
      continue;
    }
    if (retired.slot != gfx::BindlessSet::k_invalid_slot && scene_ != nullptr && scene_->valid()) {
      scene_->bindless().release_acceleration_structure(retired.slot, 0);
      released = true;
    }
    gfx::destroy_acceleration_structure(*device_, retired.tlas);
  }
  retired_tlas_.resize(kept);
  if (released) scene_->bindless().recycle(0);
}

void SceneRenderer::release_rt_retired(u32 slot) {
  if (rt_freer_ == nullptr || slot >= rt_freer_->slot_count) return;
  RtFreer::Batch& batch = rt_freer_->batches[slot];
  if (batch.pending.empty()) return;
  batch.done.wait_blocking();  // the last batch of this slot, frames_in_flight frames ago
  for (const gfx::BufferResource& buffer : batch.pending)
    batch.freeing.push_back(buffer);
  batch.pending.clear();
  batch.done.add(1);
  rt_freer_->jobs.schedule(jobs::Pool::Performance, jobs::Job{&RtFreer::run, &batch, &batch.done});
}

bool SceneRenderer::apply_rt_capacity(u32 capacity, std::string* error, bool beyond_budget,
                                      u32 references) {
  GpuScene& scene = *scene_;
  const u32 before = scene.rt_capacity();
  const u32 references_before = scene.rt_reference_capacity();
  if (references == 0) references = references_before;
  // A step still being made on the worker was asked for another capacity: this one supersedes it.
  cancel_rt_step();
  if (capacity == before && references == references_before) return true;
  const i64 started = time::monotonic_ns();
  // **A free still running on the worker finishes first** (R128): on the replay, a growth made
  // while the worker freed the set two steps back took 272 ms in the driver's allocation where the
  // same step without the overlap took 7-20 — the two contend there — and the memory the free
  // returns is what the room below is asked of. So a step waits for the frees it would contend
  // with; a frame with no step never does.
  if (rt_freer_ != nullptr) {
    for (u32 s = 0; s < rt_freer_->slot_count; ++s)
      rt_freer_->batches[s].done.wait_blocking();
  }
  const i64 freed = time::monotonic_ns();
  // **Swapped at the frame boundary, not waited for** (R116, renderer.md "The ray tracing chain's
  // memory"): the new buffers are made while the frames in flight still read the old ones, which
  // this slot's deferred frees release once the frame recorded next has completed — so a resize
  // costs the allocation and no wait. Until 2026-11-02 every resize waited for the device first,
  // 30 to 153 ms on the owner's v25 walk. Since 2026-11-03 a step of the cache's references swaps
  // too (R130: each slot reads its own copy of the cache's table; until then such a step waited,
  // 180-190 ms on the owner's v27 walk). A resize the device cannot hold beside the old set waits,
  // as before, and so does a references step under `renderer.rt.swap_references` false.
  bool swapped = false;
  // Both sets at once must fit what the device lets this process hold: past that the driver makes
  // room by evicting, which made one swapped growth on the replay 524 ms where the waited one was
  // 37 (the experiment) — so a device without the room waits and frees first.
  // **Asked for what the step makes** (R152): the chunks the new capacity lacks and the references
  // when they move, not the whole capacity. Until then a step of the references alone asked for the
  // capacity's 3.1 GB on the owner's v41 walk, was refused on a card the forest fills, and then
  // freed and remade the cluster set it had no reason to touch: 13 of that walk's 15 slow steps.
  gfx::MemoryBudget budget;
  const bool room =
      !device_->memory_budget(budget) || !budget.valid ||
      budget.used_bytes + scene.rt_step_bytes(capacity, references) <= budget.budget_bytes;
  rt_memory_.before(budget.used_bytes);  // R550
  if (rt_swap_resize_tunable() && room) {
    GpuScene::RtRetired retired;
    if (scene.resize_ray_tracing(capacity, nullptr, beyond_budget, references, &retired)) {
      for (u32 i = 0; i < retired.count; ++i)
        retire_rt_buffer(retired.buffers[i]);
      swapped = true;
    }
  }
  i64 waited = 0;
  if (!swapped) {
    // Every frame in flight imports the chain's buffers by handle; none may still be reading them.
    frames_.wait_idle();
    waited = time::monotonic_ns() - freed;
    if (!scene.resize_ray_tracing(capacity, error, beyond_budget, references)) return false;
  }
  // A resize makes the chain's buffers again, and without the swap waits for the device first: a
  // hitch in a window, named when it is one (the slow frames' line, submit_frame), with what it was
  // slow at.
  if (time::monotonic_ns() - started > k_slow_frame_ns) {
    const GpuScene::RtResizeCost& cost = scene.rt_resize_cost();
    ENGINE_LOG_WARN(log_renderer, "the ray tracing chain's resize was slow",
                    log::field("from", before), log::field("to", scene.rt_capacity()),
                    log::field("ms", static_cast<f64>(time::monotonic_ns() - started) / 1.0e6),
                    log::field("swapped", swapped),
                    log::field("free_wait_ms", static_cast<f64>(freed - started) / 1.0e6),
                    log::field("wait_ms", static_cast<f64>(waited) / 1.0e6),
                    log::field("free_ms", static_cast<f64>(cost.free_ns) / 1.0e6),
                    log::field("records_ms", static_cast<f64>(cost.records_ns) / 1.0e6),
                    log::field("clas_ms", static_cast<f64>(cost.clas_ns) / 1.0e6),
                    log::field("references_ms", static_cast<f64>(cost.references_ns) / 1.0e6),
                    log::field("blas_ms", static_cast<f64>(cost.blas_ns) / 1.0e6),
                    log::field("scratch_ms", static_cast<f64>(cost.scratch_ns) / 1.0e6));
  }
  note_rt_step(before, references_before);
  return true;
}

// The policies, the counts and the log after a step, however it was made.
void SceneRenderer::note_rt_step(u32 before, u32 references_before) {
  GpuScene& scene = *scene_;
  const f64 now = static_cast<f64>(time::monotonic_ns()) / 1.0e9;
  rt_capacity_.resized(scene.rt_capacity(), now);
  rt_reference_policy_.resized(scene.rt_reference_capacity(), now);
  RtStats& chain = stats_.rt;
  if (scene.rt_capacity() > before) {
    ++chain.grows;
  } else if (scene.rt_capacity() < before) {
    ++chain.shrinks;
  }
  if (scene.rt_reference_capacity() > references_before) {
    ++chain.reference_grows;
  } else if (scene.rt_reference_capacity() < references_before) {
    ++chain.reference_shrinks;
  }
  note_rt_bytes();
  rt_memory_.step(*device_, scene.rt_held());  // R550
  ENGINE_LOG_INFO(log_renderer, "ray tracing chain resized", log::field("from", before),
                  log::field("to", scene.rt_capacity()), log::field("wanted", chain.wanted),
                  log::field("chunks", scene.rt_chunk_count()),
                  log::field("bytes", scene.rt_bytes()));
}

bool SceneRenderer::rt_step_pending() const noexcept {
  return rt_freer_ != nullptr && rt_freer_->step.pending;
}

// **A step, asked of the worker** (R152; renderer.md, "A step is made on the worker"). False when
// there is nothing to make or the step cannot be swapped (a references step under
// `renderer.rt.swap_references` false), and the caller makes it itself.
bool SceneRenderer::start_rt_step(u32 capacity, u32 references) {
  GpuScene::RtStepInputs inputs;
  if (!scene_->rt_step_inputs(capacity, references, false, true, inputs, nullptr)) return false;
  if (inputs.capacity == scene_->rt_capacity() &&
      inputs.references == scene_->rt_reference_capacity()) {
    return false;
  }
  // **A step made past the device's budget is counted and said** (R133; renderer.md, "What a step
  // made ahead holds"): the worker makes it beside the old set whether or not the device has the
  // room, where a step on the frame's thread asks first and waits instead. Which is better on a
  // full card was not measured, so the step is made as before and a recording says when it happens.
  gfx::MemoryBudget budget;
  const u64 step_bytes = scene_->rt_step_bytes(inputs.capacity, inputs.references);
  if (device_->memory_budget(budget) && budget.valid &&
      budget.used_bytes + step_bytes > budget.budget_bytes) {
    ++stats_.rt.worker_steps_past_budget;
    ENGINE_LOG_INFO(log_renderer, "the ray tracing chain's step is made past the device's budget",
                    log::field("from", scene_->rt_capacity()), log::field("to", inputs.capacity),
                    log::field("step_bytes", step_bytes), log::field("used", budget.used_bytes),
                    log::field("budget", budget.budget_bytes));
  }
  if (rt_freer_ == nullptr) rt_freer_ = new RtFreer(*device_, frames_.frames_in_flight());
  RtFreer::Step& s = rt_freer_->step;
  s.step.inputs = inputs;
  s.pending = true;
  s.made = false;
  s.asked_ns = time::monotonic_ns();
  s.from = scene_->rt_capacity();
  s.used_before = budget.used_bytes;
  s.done.add(1);
  rt_freer_->jobs.schedule(jobs::Pool::Performance, jobs::Job{&RtFreer::make, &s, &s.done});
  return true;
}

// **And taken** by the frame's thread once it is made — or, with `wait`, now: the frame cannot
// record into less than it is about to ask for. The buffers the step replaces go to this slot's
// retired list, as a swapped resize's do; a step made for a chain that has since been laid out
// again is dropped. True when the scene holds a new capacity.
bool SceneRenderer::take_rt_step(bool wait) {
  if (!rt_step_pending()) return false;
  RtFreer::Step& s = rt_freer_->step;
  if (!s.done.done()) {
    if (!wait) return false;
    s.done.wait_blocking();
  }
  s.pending = false;
  GpuScene& scene = *scene_;
  if (!s.made) {
    // The allocation failed: the device is out of memory. The chain keeps what it holds, which the
    // frames go on recording into; the policy asks again when the demand next says so.
    ENGINE_LOG_ERROR(log_renderer, "the ray tracing chain could not be resized",
                     log::field("capacity", s.step.inputs.capacity));
    return false;
  }
  if (!scene.rt_step_current(s.step.inputs)) {
    GpuScene::drop_rt_step(*device_, s.step);
    return false;
  }
  const u32 before = scene.rt_capacity();
  const u32 references_before = scene.rt_reference_capacity();
  const GpuScene::RtResizeCost cost = s.step.cost;
  GpuScene::RtRetired retired;
  scene.take_rt_step(s.step, &retired);
  for (u32 i = 0; i < retired.count; ++i)
    retire_rt_buffer(retired.buffers[i]);
  ++stats_.rt.worker_steps;
  const f64 made_ms = static_cast<f64>(cost.records_ns + cost.clas_ns + cost.references_ns +
                                       cost.blas_ns + cost.scratch_ns) /
                      1.0e6;
  stats_.rt.worker_step_ms = made_ms;
  stats_.rt.peak_worker_step_ms = std::max(stats_.rt.peak_worker_step_ms, made_ms);
  // What the worker spent, said where a step on the frame's thread says it was slow: it is the
  // time the chain went on at its old capacity, not a frame's.
  if (cost.records_ns + cost.clas_ns + cost.references_ns + cost.blas_ns + cost.scratch_ns >
      k_slow_frame_ns) {
    ENGINE_LOG_INFO(
        log_renderer, "the ray tracing chain's step took the worker a while",
        log::field("from", before), log::field("to", scene.rt_capacity()),
        log::field("ms", made_ms),
        log::field("asked_ms", static_cast<f64>(time::monotonic_ns() - s.asked_ns) / 1.0e6),
        log::field("waited", wait),
        log::field("records_ms", static_cast<f64>(cost.records_ns) / 1.0e6),
        log::field("clas_ms", static_cast<f64>(cost.clas_ns) / 1.0e6),
        log::field("references_ms", static_cast<f64>(cost.references_ns) / 1.0e6),
        log::field("blas_ms", static_cast<f64>(cost.blas_ns) / 1.0e6),
        log::field("scratch_ms", static_cast<f64>(cost.scratch_ns) / 1.0e6));
  }
  rt_memory_.before(s.used_before);  // R550
  note_rt_step(before, references_before);
  return true;
}

// A step being made that nothing will take: waited for and dropped. For the callers that resize
// on their own thread (a frame somebody waits for, the first capacity, the comparison).
void SceneRenderer::cancel_rt_step() {
  if (!rt_step_pending()) return;
  RtFreer::Step& s = rt_freer_->step;
  s.done.wait_blocking();
  s.pending = false;
  if (s.made) GpuScene::drop_rt_step(*device_, s.step);
}

// ---- the cluster cache grown from use (R268; renderer.md, "The cache grown from use") ----

// What a scene's cache may grow to, read once: off — `RtCacheGrowth::on` false, a test where a
// frame is folded and one where the next begins — at the default `renderer.rt.cache_grow_mib`,
// without a cache, with a slot count named (a cache of a known size, for a measurement or a test),
// and where the chain's own steps are not made on the worker and swapped, since a growth has no
// other way: it never waits for the device.
void SceneRenderer::reset_rt_cache_growth() {
  rt_cache_growth_ = RtCacheGrowth{};
  rt_cache_grow_to_ = 0;
  rt_cache_grown_at_ = 0;
  const u32 asked_mib = rt_cache_grow_mib_tunable();
  if (asked_mib == 0 || !scene_->rt_cache() || rt_cache_slots_tunable() != 0 ||
      !rt_step_on_worker_tunable() || !rt_swap_resize_tunable()) {
    return;
  }
  gfx::MemoryBudget memory;
  (void)device_->memory_budget(memory);
  RtCacheGrowthConfig config;
  config.held_mib = scene_->rt_cache_ceiling_mib();
  config.cap_mib = rt_cache_grow_cap_mib(asked_mib, memory.device_local_bytes);
  config.step_mib = rt_cache_grow_step_mib_tunable();
  config.sustain_frames = rt_cache_grow_frames_tunable();
  config.headroom_pct = rt_headroom_pct_tunable();
  rt_cache_growth_.reset(config, 0, 0);
  note_rt_cache_grown();
  ENGINE_LOG_INFO(log_renderer, "the cluster structure cache may grow from use",
                  log::field("held_mib", config.held_mib), log::field("cap_mib", config.cap_mib),
                  log::field("asked_mib", asked_mib), log::field("step_mib", config.step_mib),
                  log::field("frames", config.sustain_frames));
}

// The policy told what the scene's cache is now. A slot's bytes are the mean over both classes
// where there are two, which is the size a growth shares out by the load's need.
void SceneRenderer::note_rt_cache_grown() noexcept {
  const u64 small = scene_->rt_cache_small_slots();
  const u64 slots = scene_->rt_cache_slots() + small;
  const u64 bytes = u64{scene_->rt_cache_slots()} * scene_->rt_cache_slot_bytes() +
                    small * scene_->rt_cache_small_slot_bytes();
  rt_cache_growth_.grown(scene_->rt_cache_ceiling_mib(), static_cast<u32>(slots),
                         slots != 0 ? bytes / slots : 0);
}

// **One turn of it**, by a `begin_frame` that took no step of the chain: a growth the frames asked
// for is asked of the worker, or one the worker has made is taken. Neither while a step of the
// chain is pending, which would find the build scratch it was sized against replaced. Nothing here
// waits, and nothing is freed before what replaces it stands: a device without the room for both
// caches refuses the growth, and the scene goes on as it was, evicting and building the rest.
void SceneRenderer::step_rt_cache() {
  if (rt_step_pending()) return;
  GpuScene& scene = *scene_;
  RtStats& chain = stats_.rt;
  if (rt_freer_ == nullptr || !rt_freer_->cache.pending) {
    if (rt_cache_grow_to_ == 0) return;
    const u32 target_mib = rt_cache_grow_to_;
    // Asked: another ask, whatever comes of this one, takes a run of its own.
    rt_cache_grow_to_ = 0;
    rt_cache_growth_.forget();
    RtCacheStepInputs inputs;
    if (!scene.rt_cache_step_inputs(target_mib, inputs)) return;
    gfx::MemoryBudget budget;
    if (device_->memory_budget(budget) && budget.valid &&
        budget.used_bytes + inputs.bytes() > budget.budget_bytes) {
      if (++chain.cache_grows_refused == 1) {
        ENGINE_LOG_WARN(log_renderer,
                        "the cluster structure cache has no room on the device to grow beside "
                        "itself",
                        log::field("held_mib", scene.rt_cache_ceiling_mib()),
                        log::field("to_mib", target_mib), log::field("bytes", inputs.bytes()),
                        log::field("used", budget.used_bytes),
                        log::field("budget", budget.budget_bytes));
      }
      return;
    }
    if (rt_freer_ == nullptr) rt_freer_ = new RtFreer(*device_, frames_.frames_in_flight());
    RtFreer::CacheStep& s = rt_freer_->cache;
    s.step.inputs = inputs;
    s.pending = true;
    s.made = false;
    s.done.add(1);
    rt_freer_->jobs.schedule(jobs::Pool::Performance,
                             jobs::Job{&RtFreer::make_cache, &s, &s.done});
    return;
  }
  RtFreer::CacheStep& s = rt_freer_->cache;
  if (!s.done.done()) return;
  s.pending = false;
  if (!s.made) {
    ++chain.cache_grows_refused;
    ENGINE_LOG_WARN(log_renderer, "a larger cluster structure cache could not be made",
                    log::field("held_mib", scene.rt_cache_ceiling_mib()),
                    log::field("slots", scene.rt_cache_slots()));
    return;
  }
  const i64 started = time::monotonic_ns();
  const u32 held_mib = scene.rt_cache_ceiling_mib();
  const u32 slots = scene.rt_cache_slots() + scene.rt_cache_small_slots();
  const f64 made_ms = static_cast<f64>(s.step.made_ns) / 1.0e6;
  GpuScene::RtRetired retired;
  if (!scene.take_rt_cache_step(s.step, commands_, retired)) {
    drop_rt_cache_step(*device_, s.step);
    return;
  }
  for (u32 i = 0; i < retired.count; ++i)
    retire_rt_buffer(retired.buffers[i]);
  rt_cache_grown_at_ = submitted_;  // the number the frame being recorded is submitted under
  rt_cache_grow_to_ = 0;
  note_rt_cache_grown();
  ++chain.cache_grows;
  note_rt_bytes();
  frame_cpu_.resize_ms += static_cast<f64>(time::monotonic_ns() - started) / 1.0e6;
  ENGINE_LOG_INFO(log_renderer, "cluster structure cache grown", log::field("from_mib", held_mib),
                  log::field("to_mib", scene.rt_cache_ceiling_mib()),
                  log::field("cap_mib", rt_cache_growth_.config().cap_mib),
                  log::field("from_slots", slots),
                  log::field("slots", scene.rt_cache_slots() + scene.rt_cache_small_slots()),
                  log::field("bytes", scene.rt_cache_bytes()), log::field("made_ms", made_ms));
}

void SceneRenderer::note_rt_bytes() noexcept {
  if (scene_ == nullptr || !resolved_.rt_chain) return;
  RtStats& chain = stats_.rt;
  chain.capacity = scene_->rt_capacity();
  chain.chunks = scene_->rt_chunk_count();
  chain.caster_index_fallbacks = resolved_.caster_index_fallback ? 1u : 0u;
  chain.frame_estimate = scene_->rt_frame_estimate();
  chain.bytes_per_cluster = scene_->rt_bytes_per_cluster();
  chain.budget_mib = scene_->rt_budget_mib();
  chain.budget_source = scene_->rt_budget_source();
  chain.geometry_index_max = chain.capacity == 0 ? 0 : chain.capacity - 1;
  chain.geometry_index_required = rt_max_geometry_index(
      resolved_.pairs.frame_pairs(resolved_.ray_path), resolved_.view_count, resolved_.casters);
  chain.geometry_index_limit = device_->features().cluster_max_geometry_index;
  chain.limit = scene_->rt_capacity_limit();
  chain.union_clusters = scene_->rt_union_clusters();
  chain.bytes = scene_->rt_bytes();
  chain.peak_capacity = std::max(chain.peak_capacity, chain.capacity);
  chain.cache_meshes = scene_->rt_cache_meshes();
  chain.cache_clusters = scene_->rt_cache_clusters();
  chain.cache_slots = scene_->rt_cache_slots();
  chain.cache_slot_bytes = scene_->rt_cache_slot_bytes();
  chain.cache_bytes = scene_->rt_cache_bytes();
  chain.cache_ceiling_mib = scene_->rt_cache_ceiling_mib();
  chain.reference_capacity = scene_->rt_reference_capacity();
  chain.reference_limit = scene_->rt_reference_limit();
  chain.bytes_per_reference = scene_->rt_bytes_per_reference();
  chain.peak_bytes = std::max(chain.peak_bytes, chain.bytes);
  chain.static_forms = scene_->static_meshes();
  chain.static_clusters = scene_->static_clusters();
  chain.static_bytes = scene_->static_bytes();
  chain.static_reserved_bytes = scene_->static_reserved_bytes();
  chain.instance_slots = scene_->rt_instance_slots();
  chain.static_instances = scene_->static_instances();
  chain.static_pairs = scene_->static_pairs();
}

// `submit_frame`'s one recorded frame (W156-2: `submit_frame` itself, in scene_renderer_runs.cpp,
// measures a frame drawn at runs no frame has sized yet before it hands one back).
u64 SceneRenderer::submit_recorded(const FrameDesc& frame, std::string* error) {
  ENGINE_ASSERT(recording_, "SceneRenderer::submit_frame: begin_frame was not called");
  const i64 started = time::monotonic_ns();
  const u32 slot = frames_.slot();
  const bool own_color = !frame.color.image.valid();
  const gfx::ImageResource& color = own_color ? color_ : frame.color;
  if (!color.image.valid()) {
    if (error != nullptr) *error = "the frame names no color target and the renderer owns none";
    frames_.end_frame();
    recording_ = false;
    return 0;
  }
  // A caller's target comes with the view its owner keeps (`FrameDesc::set_color`; F34): one made
  // a frame is the cost the import with a view removed, so a target without one is refused.
  if (!own_color && !frame.color_view) {
    if (error != nullptr) *error = "the frame names a color target without its view (set_color)";
    frames_.end_frame();
    recording_ = false;
    return 0;
  }
  graph_->reset();
  graph_->set_serialize(graph_serialize.get());  // the pass audit's guard check 3 (R186)
  graph_->set_labels(graph_labels.get() && device_->features().debug_labels);  // R219
  // The target's own view, kept by its owner, so that a steady frame makes none (F34).
  const gfx::RgImage color_handle =
      graph_->import_image("color", color, own_color ? color_view_ : frame.color_view);
  const u32 gi_before = gi_frame_;  // R327: the bounce ran this frame if its count moved
  if (!record_frame(frame, color_handle, error)) {
    sky_.forget_frame_tables();  // R284: this frame's sky tables are never written (sky.h)
    scene_->reflect_far().top.forget();  // R276: nor is its far top level known to be built
    scene_->morph_submitted(false);      // nor the paddings it took (R425)
    views_ahead_ = true;                 // T242: the visibility buffer is the frame before's
    frames_.end_frame();
    recording_ = false;
    return 0;
  }
  if (!graph_lifetimes.get()) {
    lifetimes_logged_ = false;
  } else if (!lifetimes_logged_) {
    log_graph_lifetimes();
  }
  u64 value = 0;
  // The frame's last mark, after its last command (W155), and when it is handed to the queue: no
  // command of it can run before that.
  timer_.end_frame(commands_);
  if (slot < slot_submit_ns_.size()) slot_submit_ns_[slot] = time::monotonic_ns();
  if (frame.wait.valid() || frame.signal.valid()) {
    gfx::FrameContext::PresentSync sync;
    sync.wait = frame.wait;
    sync.signal = frame.signal;
    value = frames_.end_frame(sync);
  } else {
    value = frames_.end_frame();
  }
  recording_ = false;
  // Accepted: the frame's place steps here and nowhere else (frame_places.h), so a recording that
  // failed above, or that the queue refused, is written again where it was.
  if (value != 0) places_.commit();
  if (value != 0) scene_->trail().committed();  // else its rows are taken again (R423)
  scene_->morph_submitted(value != 0);          // refused: its caches and paddings again (R425)
  if (value != 0) commit_frame_steps(slot, frame.frame_index, value);  // accepted (frame_step.h)
  if (value == 0) sky_.forget_frame_tables();  // R284: refused, so its sky tables never ran
  if (value == 0) scene_->reflect_far().top.forget();  // R276: nor its far top level's build
  rt_memory_.submitted(slot);  // R550
  views_ahead_ = value == 0;   // T242: accepted, so the views are the visibility buffer's
  if (value != 0) last_eye_ = views_.eye();
  if (slot < slot_frame_.size()) {
    slot_frame_[slot] = frame.frame_index;
    slot_submission_[slot] = submitted_;
    if (slot < slot_capture_.size()) slot_capture_[slot] = capture_frame_;
    slot_pairs_[slot] = scene_->pair_count();
    slot_instances_[slot] = scene_->instance_count();
    slot_holes_[slot] = scene_->dynamic() ? scene_->tile_layout().hole_pairs() : 0u;
    slot_table_slots_[slot] = tables_.write ? tables_.slots : 0u;
    slot_table_pairs_[slot] = tables_.write ? static_cast<u32>(tables_.pairs) : 0u;
    slot_rt_cache_[slot] = rt_cache_recording_ ? u8{1} : u8{0};
    slot_counted_[slot] = count_frames_ ? u8{1} : u8{0};
    slot_rt_capacity_[slot] = resolved_.rt_chain ? scene_->rt_capacity() : 0u;
    slot_gi_frame_[slot] = gi_frame_ != gi_before ? gi_frame_ : 0u;  // R327
    if (slot < slot_transfer_.size()) slot_transfer_[slot] = scene_->transfer().take();  // R227
    if (slot < slot_rt_references_.size()) {
      slot_rt_references_[slot] = resolved_.rt_chain ? scene_->rt_reference_capacity() : 0u;
    }
  }
  ++recorded_;
  ++submitted_;
  ++frames_ever_;
  ++stats_.frames;
  targets_.hiz_dirty = false;
  flags_dirty_ = false;
  const i64 finished = time::monotonic_ns();
  stats_.cpu_ns += static_cast<f64>(finished - started);
  // **Where the frame's time went** (`FrameCpu`), kept with the slot and folded into
  // `Stats::last` with the rest of the frame's numbers when the slot comes around: the tables, the
  // terrain's copies and slot records, the passes' setup, the graph's compile and its recording —
  // with the pass whose recording took longest — and the submission.
  const auto ms = [](i64 a, i64 b) { return static_cast<f64>(b - a) / 1.0e6; };
  frame_cpu_.tables_ms = ms(started, phase_ns_[0]);
  frame_cpu_.terrain_ms = ms(phase_ns_[0], phase_ns_[1]);
  frame_cpu_.passes_ms = ms(phase_ns_[1], phase_ns_[2]);
  frame_cpu_.compile_ms = ms(phase_ns_[2], phase_ns_[3]);
  frame_cpu_.record_ms = ms(phase_ns_[3], phase_ns_[4]);
  frame_cpu_.submit_ms = ms(phase_ns_[4], finished);
  i64 slowest = 0;
  for (u32 p = 0; p < graph_->pass_count(); ++p) {
    if (graph_->pass_cpu_ns(p) <= slowest) continue;
    slowest = graph_->pass_cpu_ns(p);
    frame_cpu_.slowest_pass = graph_->pass_name(p);
  }
  frame_cpu_.slowest_pass_ms = static_cast<f64>(slowest) / 1.0e6;
  frame_cpu_.device_waits = static_cast<u32>(gfx::device_waits_on_thread() - device_waits_begun_);
  if (slot < slot_cpu_.size()) slot_cpu_[slot] = frame_cpu_;
  if (capture_frame_ != 0) profiling::capture_frame_end(capture_frame_);
  // **A frame whose recording took long says where** (renderer.md, "What a frame waits for"): the
  // same parts, in the log, for a host that keeps no frame records. The flight of 2026-09-30 had
  // 46–457 ms frames and no way to name the part; this line is how the next one is named.
  if (finished - started > k_slow_frame_ns) {
    ENGINE_LOG_WARN(log_renderer, "a frame's recording was slow",
                    log::field("frame", frame.frame_index),
                    log::field("total_ms", ms(started, finished)),
                    log::field("tables_ms", frame_cpu_.tables_ms),
                    log::field("terrain_ms", frame_cpu_.terrain_ms),
                    log::field("passes_ms", frame_cpu_.passes_ms),
                    log::field("compile_ms", frame_cpu_.compile_ms),
                    log::field("record_ms", frame_cpu_.record_ms),
                    log::field("slowest_pass", frame_cpu_.slowest_pass),
                    log::field("slowest_pass_ms", frame_cpu_.slowest_pass_ms),
                    log::field("submit_ms", frame_cpu_.submit_ms));
  }
  mark_run_frame();  // the next frame starts here, for the runs' step (F45)
  return value;
}

void SceneRenderer::log_graph_lifetimes() {
  lifetimes_logged_ = true;
  const gfx::RenderGraph& graph = *graph_;
  graph.lifetimes(lifetimes_);
  u32 unused = 0;
  u64 unused_bytes = 0;
  for (const gfx::RenderGraph::Lifetime& life : lifetimes_) {
    const bool used = life.first != gfx::RenderGraph::k_unused;
    if (!used) {
      ++unused;
      unused_bytes += life.bytes;
    }
    ENGINE_LOG_INFO(log_renderer, "graph lifetime", log::field("resource", life.name),
                    log::field("kind", life.image ? "image" : "buffer"),
                    log::field("imported", life.imported),
                    log::field("first", used ? graph.pass_name(life.first) : ""),
                    log::field("last", used ? graph.pass_name(life.last) : ""),
                    log::field("first_pass", used ? static_cast<i64>(life.first) : i64{-1}),
                    log::field("last_pass", used ? static_cast<i64>(life.last) : i64{-1}),
                    log::field("first_writes", life.first_writes), log::field("bytes", life.bytes));
  }
  ENGINE_LOG_INFO(log_renderer, "graph lifetimes", log::field("passes", graph.pass_count()),
                  log::field("resources", static_cast<u32>(lifetimes_.size())),
                  log::field("unused", unused), log::field("unused_bytes", unused_bytes));
}

void SceneRenderer::abort_frame() {
  if (!recording_) return;
  frames_.end_frame();
  recording_ = false;
}

bool SceneRenderer::render_offscreen(const FrameDesc& frame, std::string* error) {
  // At most three times: once; once more if the frame's ray tracing structures did not fit or a
  // run of the visible list filled; and, if a run filled again, a last time with every run as long
  // as the pair stride, which no frame can overfill. While a redraw is drawn the chain's capacity
  // policy holds still: that frame's own `begin_frame` folds an older frame's demand, which must
  // not undo the growth before the frame that asked for it is drawn.
  bool ok = true;
  bool runs_refused = false;
  for (u32 attempt = 0; attempt < 3 && ok; ++attempt) {
    begin_frame();
    const u64 value = submit_frame(frame, error);
    if (value == 0) {
      ok = false;
      break;
    }
    if (!frames_.wait(value)) {
      if (error != nullptr) *error = "the GPU did not finish the frame";
      ok = false;
      break;
    }
    collect_visible();
    // **A blocking frame is drawn complete.** The capacity policy sizes the chain from frames that
    // have already finished, so the first frame of a large scene, a camera cut, or the reference
    // renderer's finest cut can want more than it holds. A frame drawn in flight lives with that
    // for the frames a growth takes to land; a frame somebody waits for — a capture, the
    // reference, a test — is the picture they asked for, so it grows the chain to fit (within the
    // budget) and is drawn again. Past the budget there is nothing to grow into, and the frame
    // keeps what the stated rule kept — except a frame that asked to be complete (the reference
    // renderer's), which may go past the budget up to the scene's whole union; the next ordinary
    // frame's policy brings the chain back under it.
    const u32 ceiling =
        frame.rt_complete ? scene_->rt_union_clusters() : scene_->rt_capacity_limit();
    // The cache's references the same way, against their own ceiling.
    const u32 reference_ceiling =
        frame.rt_complete ? scene_->rt_union_clusters() : scene_->rt_reference_limit();
    const bool short_built = stats_.rt.wanted > stats_.rt.built && scene_->rt_capacity() < ceiling;
    const bool short_references = scene_->rt_cache() &&
                                  stats_.rt.references_wanted > stats_.rt.references &&
                                  scene_->rt_reference_capacity() < reference_ceiling;
    const bool short_chain =
        attempt == 0 && resolved_.rt_chain && (short_built || short_references);
    // **The runs the same way** (W51-5b): a run that filled turned pairs away from the picture, so
    // the runs grow to hold what the frame drew and what it turned away — the policy's growth, or
    // exactly that with no policy — and the frame is drawn again; a second filling (an occlusion
    // pass that drew more the second time) takes the stride. The turned-away appends stay in the
    // run's totals (`run_drops_total`, `run_drop_frames`); `run_redraws` counts the redraws.
    const u32 dropped = stats_.run_drops + stats_.cascade_run_drops;
    const bool short_runs = dropped != 0 && scene_->run_capacity() < scene_->pair_stride();
    if (attempt == 2 || (!short_chain && !short_runs)) break;
    const f64 now = static_cast<f64>(time::monotonic_ns()) / 1.0e9;
    if (short_runs) {
      const u32 wanted = stats_.run_high + dropped;
      u32 runs = scene_->pair_stride();
      if (attempt == 0) runs = run_policy_set_ ? run_policy_.grow_to(wanted, now) : wanted;
      ++stats_.run_redraws;
      // Refused (the device's memory): the frame stands at the runs it had, its drops counted and
      // the refusal said (`resize_runs`); there is nothing else to draw it with.
      if (!resize_runs(std::max(runs, wanted), now)) runs_refused = true;
    }
    if (!short_chain) {
      if (runs_refused) break;
      continue;
    }
    u32 capacity = scene_->rt_capacity();
    if (short_built) {
      capacity = rt_capacity_.grow_to(stats_.rt.wanted, now);
      if (frame.rt_complete) capacity = std::max(capacity, std::min(stats_.rt.wanted, ceiling));
    }
    u32 references = 0;
    if (short_references) {
      references = rt_reference_policy_.grow_to(stats_.rt.references_wanted, now);
      if (frame.rt_complete) {
        references = std::max(references, std::min(stats_.rt.references_wanted, reference_ceiling));
      }
    }
    ok = apply_rt_capacity(capacity, error, frame.rt_complete, references);
    rt_hold_ = true;
  }
  rt_hold_ = false;
  return ok;
}

namespace {

// **Folded arguments from counts the GPU wrote** (T165; gfx.md, "A dispatch that grows with the
// scene"): `n` u32 counts `count_stride` bytes apart into `DispatchIndirectArgs` `args_stride`
// apart, for a dispatch whose count is a survivor count other passes read as `{n, 1, 1}`. One
// dispatch of `fold_args.slang` where a transfer copied the counts before.
void record_fold_args(gfx::CommandList cb, const gfx::ComputePipeline& fold, u64 counts,
                      u32 count_stride, u64 args, u32 args_stride, u32 n) {
  gfx::FoldArgsParams params;
  params.counts = counts;
  params.args = args;
  params.count_stride = count_stride;
  params.args_stride = args_stride;
  params.n = n;
  cb.bind_pipeline(gfx::BindPoint::Compute, fold.pipeline);
  cb.push_constants(fold.layout, gfx::ShaderStage::Compute, 0, sizeof(params), &params);
  cb.dispatch((n + gfx::k_fold_args_workgroup - 1) / gfx::k_fold_args_workgroup, 1, 1);
}

// The pool pass over allocator dispatch `dispatch`'s dense list (R295;
// gfx::k_deform_dense_entries): `run`'s block with the list's region for its count and entries, the
// whole visible list for its pairs and the dispatch's capacity. Returns the region, which the
// allocator writes.
u64 dense_list(const GpuScene& scene, const gfx::DeformParams& run, u32 dispatch, u32 first,
               u32 capacity, gfx::DeformParams& out) {
  const u64 region = scene.deform_slots.address + scene.deform_dense_offset(dispatch, first);
  out = run;
  out.visible = scene.visible.address;
  out.visible_count = region;
  out.visible_offset = 0;
  out.max_entries = capacity | gfx::k_deform_dense_entries;
  return region;
}

}  // namespace

// One frame, from the cull pass to the resolve, for every view of the set. Every parameter block
// here is referenced by a pass body and therefore has to outlive the execute() at the bottom,
// which is why declaring, compiling, and executing are one function rather than three: the render
// graph stores bodies in an arena and requires them to capture by reference.
//
// **Every stage is one graph pass with a loop over the views inside it**, not one pass per view.
// The views write disjoint slices of the same buffers, and the render graph tracks whole buffers,
// so a pass per view would make the graph insert a barrier between views that have no hazard at
// all. The exception is the Hi-Z build, whose mips must be barriered anyway and whose views are
// therefore built one after another so that a view's pyramid is one timer zone.
//
// **What the per-view timings mean.** A zone's timestamps are written at ALL_COMMANDS on both
// ends, so bracketing each view separately orders the views on the queue. The per-view numbers are
// therefore what each view costs on its own, and their sum is what the frame costs measured this
// way — an upper bound on what the views would cost if the driver were free to overlap them.
namespace {

// **The walker's trail** (W222; trail_field.h): the rows of this slot's region the field changed,
// from the slot's staging into the slot's device-local region the pool pass reads, before it. The
// slot's region is read by its own frame and, for the motion pool's last-frame pose, by the next
// one, which may still be in flight: on a frame that copies, the buffer is imported as last read
// everywhere, as the record upload's are, so the copy's first barrier waits for them. A frame
// with no row changed copies nothing; the pool pass declares the read of what this returns.
gfx::RgBuffer add_trail_upload(gfx::RenderGraph& graph, GpuScene& scene) {
  if (!scene.trail().cells().buffer.valid()) return gfx::RgBuffer{};
  const bool copies = !scene.trail().copies().empty();
  const gfx::RgBuffer cells =
      copies ? graph.import_buffer("trail cells", scene.trail().cells(),
                                   gfx::PipelineStage::AllCommands, gfx::MemoryAccess::MemoryRead)
             : graph.import_buffer("trail cells", scene.trail().cells());
  if (!copies) return cells;
  const gfx::RgBuffer staging =
      graph.import_buffer("trail staging", scene.trail().staging(), gfx::PipelineStage::Host,
                          gfx::MemoryAccess::HostWrite);
  graph.add_pass(
      "trail upload", gfx::PassKind::Transfer,
      [cells, staging](gfx::PassBuilder& b) {
        b.read(staging, gfx::Access::TransferRead);
        b.write(cells, gfx::Access::TransferWrite);
      },
      [&scene](gfx::CommandList cb, gfx::RenderGraph&) {
        cb.copy_buffer(scene.trail().staging().buffer, scene.trail().cells().buffer,
                       scene.trail().copies());
      });
  return cells;
}

// **The pairs the keep drops whole** (G285; renderer.md, "The hand-off by distance";
// `gfx::CullParams::field_cut`): a camera view's blocks carry the deform records and the motion
// records the pool pass reads, so the cull leaves out a field pair every part of which the pool
// pass would collapse. Only in a frame whose pool pass poses the field — the pass on (`deform`),
// the field's records and a field block (`flora`, the frame's part-pose region, which the pool pass
// keeps every part without) — and only while the renderer's switch is on, which a test clears to
// draw the same frame without the cut. A cascade's block never: it may draw an entry at rest.
void set_field_cut(gfx::CullParams& cull, bool on, u64 deform, u64 motion, u64 flora) noexcept {
  const bool cut = on && deform != 0 && motion != 0 && flora != 0;
  cull.field_cut = cut ? 1u : 0u;
  cull.field_deform = cut ? deform : 0u;
  cull.field_motion = cut ? motion : 0u;
}

// **The meshes the room moved** (R222; mesh_mover.h), in front of "terrain upload": with the
// frame's handles of the buffers that pass writes, `Geometry` being `record_frame`'s own struct.
template <class Geometry>
void add_mesh_moves(gfx::RenderGraph& graph, const GpuScene& scene, const Geometry& tg,
                    gfx::GpuTimer& timer) {
  if (!MeshMover::handed_over(scene)) return;
  const gfx::RgBuffer streams[] = {tg.clusters,  tg.lods,     tg.quantized, tg.attributes,
                                   tg.triangles, tg.vertices, tg.indices8,  tg.cluster_materials};
  add_mesh_move_passes(graph, scene, timer, std::span<const gfx::RgBuffer>(streams));
}

}  // namespace

// R347's run-time word (`ResolveParams::light_cap_rays`' upper half, `gfx::hit_lamps_word`): the
// tunable as it stands this frame (a renderer made with it on and turned off since keeps its
// pipeline and lights no hit), the first light a hit reads — the one behind this frame's fires and
// lamps, which `record_frame` appends last — and the frame's seed; 0 where the pipelines lack the
// bit.
u32 SceneRenderer::hit_lamps_word(u64 frame_index) const noexcept {
  const HitLamps mode = hit_lamps_tunable();
  if (mode == HitLamps::Off || (resolve_diagnose_ & gfx::k_resolve_diagnose_hit_lamps) == 0u)
    return 0u;
  const u32 first = frame_lighting_.light_count - stats_.fire_lights - stats_.lamp_lights;
  return gfx::hit_lamps_word(first, mode == HitLamps::Shadowed, frame_index);
}

bool SceneRenderer::record_frame(const FrameDesc& frame, gfx::RgImage color_handle,
                                 std::string* error) {
  GpuScene& scene = *scene_;
  const SceneData& data = scene.data();
  const RenderSettings& settings = resolved_.settings;
  const u32 slot = frames_.slot();
  // **The overlay** (overlay.h; renderer.md "The overlay"). On an SDR target it composites into the
  // encoded picture, after everything else, as it always did. On an HDR target a shaded frame with
  // a visibility buffer draws it into the UI layer and the encode composites that at paper white,
  // between the curve and the transfer (`ui_layer_on`), which takes the frame passes' linear path
  // whether or not a pass is registered; a frame with no linear path (the direct path, a debug
  // view) draws it onto the target with its colours encoded for it. What that needs is made here,
  // on the first such frame, before anything is recorded, so a failure records nothing.
  const bool overlay_on = frame.overlay != nullptr && !frame.overlay->commands.empty();
  const u32 frame_view_mode = frame.view_mode == ~u32{0} ? settings.view_mode : frame.view_mode;
  const bool ui_layer_on = overlay_on && desc_.display != gfx::DisplayEncoding::Sdr &&
                           !resolved_.direct &&
                           frame_view_mode == static_cast<u32>(gfx::ResolveMode::Shaded);
  if (ui_layer_on && !ensure_ui_layer(error)) return false;
  // The wind's moved wave tables (W136; gfx.md, "The water reads the wind"), before the records.
  const std::span<const WaterWindUpload> water_wind =
      scene.water_wind_frame(scene.epoch_s() + frame.sky_time_s, frame.wind, frame.world_time_s);
  // The trees' padding ladder (W154-2): its records ride this frame's record upload below.
  scene.flora_padding_frame(frame.flora, scene.epoch_s() + frame.sky_time_s, frame.wind,
                            frame.world_time_s);
  scene.morph_padding_frame(frame.morph_weights);  // the morphs' likewise (R25)
  // A streamed world's tables, before anything reads their addresses: after a change the frame
  // flips `scene.instances` and `scene.pair_table` to the next table set, which no frame in flight
  // reads, and stages that set's changed slots in this slot's staging for the passes below to copy
  // and expand (GpuScene::prepare_tables). Nothing for a scene read whole or a frame with no
  // change.
  if (!scene.prepare_tables(slot, tables_, error)) return false;
  phase_ns_[0] = time::monotonic_ns();
  const bool write_tables = tables_.write;
  // A moving terrain's levels (docs/subsystems/renderer.md, "The dunes in time-lapse"): this frame
  // slot's table of what each level draws, which the cull pass and the pool pass read, and the
  // fields the host handed over since the last frame, which this frame copies onto the device
  // before either pass runs. Nothing for a scene whose terrain does not move. First the levels the
  // texture bound brings in (R172), which hand over with the rest.
  scene.texture_bound_frame(frame.camera.position, frame.camera.fov_y, frame.camera.znear, width_,
                            height_, frame.history_reset, frame.dt_s);
  scene.terrain_prepare(slot, terrain_frame_);
  ready_geometry_copies(terrain_frame_.geometry.capacity(), geometry_order_, geometry_regions_);
  // The instance records moved since the last frame (`move_instances` in a scene read whole) and
  // the ring slots' records, staged in this slot's own staging for the "record upload" pass below,
  // which copies them into the tables before anything reads them (GpuScene::prepare_records).
  if (!scene.prepare_records(slot, records_, error)) return false;
  phase_ns_[1] = time::monotonic_ns();
  const u64 terrain_table = terrain_frame_.table;
  // The pairs there are, which is what the cull dispatches over and bounds-checks against, and the
  // run length every per-pair buffer is laid out by, which is what every offset into one uses. The
  // two are one number for a scene read whole; a scene whose instances come and go keeps a stride
  // above its count so a tile's instances can arrive without moving a run (GpuScene).
  const u32 pair_count = scene.pair_count();
  const u32 pair_stride = scene.pair_stride();
  // The entries a run of the visible list holds, which every reader of a run is bounded by and
  // offsets its runs with: the stride until the frames have sized it (GpuScene::fit_runs, W51-5).
  const u32 run_length = scene.run_capacity();
  const u32 instance_count = scene.instance_count();
  const u32 cluster_count = scene.cluster_count();
  const u32 leaf_count = scene.leaf_count();
  const u32 triangles_per_cluster = scene.triangles_per_cluster();
  const u32 views = views_.size();
  const u64 rendered = frame.frame_index;
  // Geometry residency for this frame: evict to the budget, admit what this frame's upload budget
  // allows, stage the payloads into this slot's region of the ring, and write this slot's residency
  // words. Nothing here touches the device — the copies are recorded by the "page upload" pass
  // below, and the words are in a host-visible region no frame in flight is reading.
  const u64 stream_params = streamer_.prepare(slot);
  const bool streaming = scene.streamed();

  // This frame's one camera through the layout: N view-projection matrices sharing one eye and
  // one near plane, differing in orientation and in the shape of the frustum. With sampling over
  // time's inputs on (motion_pass.h) the frame is drawn at its phase's sub-pixel offset, into the
  // visibility buffer the frame before last drew into, and last frame's is kept.
  f32 sample_x = 0.0f;
  f32 sample_y = 0.0f;
  if (motion_ != nullptr) {
    if (frame.history_reset) motion_->reset();
    motion_->swap_visibility(targets_.vis);
    motion_->frame_offset(sample_x, sample_y);
  }
  views_.update(frame.camera, sample_x, sample_y);

  // **The frame's origin is its eye** (ADR-0053; renderer.md, "The frame's origin"). Every pass is
  // given it as a `gfx::FrameEye` and works relative to it, and every view's eye is at the origin
  // of that space (`eye`), because the views of a set share the camera's. Nothing below this line
  // holds an absolute position in a float.
  const WorldEye frame_origin = frame_eye(frame.camera);
  const gfx::FrameEye gpu_eye = gfx::frame_eye(frame_origin);
  const Vec3 eye{};
  const f32 znear = frame.camera.znear;
  const bool direct = resolved_.direct;
  // **The frame passes** (frame_pass.h, renderer.md "Frame passes"): with one registered, a shaded
  // frame of a path with a visibility buffer is resolved into the linear image, the passes draw
  // into it, and the encode quantizes it into `color`. Every other frame is exactly what it was.
  const u32 shade_mode = frame.view_mode == ~u32{0} ? settings.view_mode : frame.view_mode;
  const bool frame_passes_on = (frame_pass_count_ > 0 || ui_layer_on || resolved_.look) &&
                               !direct && linear_.image.valid() &&
                               shade_mode == static_cast<u32>(gfx::ResolveMode::Shaded);
  const bool vertex_path = resolved_.vertex_path;
  const bool ray_path = resolved_.ray_path;
  const bool shadows = resolved_.shadows;
  const bool occlusion = resolved_.occlusion;
  const bool rt_chain = resolved_.rt_chain;
  // **The occlusion term of the LOD threshold** (R118; renderer.md, "Occlusion-aware LOD"): this
  // frame's k, and whether a frame without two-pass occlusion culling — the ray path, ray-traced
  // shadows — builds a Hi-Z at its end, which the next frame's one cull pass reads for the term
  // alone. Neither costs a frame anything while k is 0 and the counters are off.
  const f32 occluded_k = lod_occluded_scale_tunable(frame.frame_index);
  const bool occluded_hist = lod_occluded_histogram_tunable();
  const bool hiz_lod = !occlusion && settings.cull && !direct && lod_occluded_active_tunable();
  const bool cull_table = cull_pair_table_tunable();  // W6's table read, off: every run searches
  const bool use_hw = settings.raster != RasterMode::Software && !ray_path;
  const bool use_sw = !direct && !ray_path && settings.raster != RasterMode::Hardware &&
                      settings.raster != RasterMode::Vertex && settings.cull;
  // The shadow casters live in the software rasterizer's run and are counted in its argument
  // block, which a frame that traces shadows never fills (gfx::k_caster_run).
  const bool casters = resolved_.casters;
  // The casters in top-level records of their own (R140), where the scene laid them out.
  const bool caster_instances = casters && resolved_.caster_instances && scene.rt_caster_records();
  // R226 (off): the untraced instances rasterized after the trace (scene_renderer_drawn_only.cpp).
  const bool drawn_only =
      drawn_only_frame(ray_path && settings.cull, frame.rt_complete, caster_instances);
  // The top-level records a frame builds and the threads its two record passes take: the frame's
  // instances, or with the casters' own records the scene's slots and then a caster record each.
  const u32 tlas_record_count =
      caster_instances ? scene.rt_instance_slots() + instance_count : instance_count;
  ENGINE_ASSERT(!caster_instances || scene.rt_instance_slots() >= instance_count,
                "the casters' half starts past every instance slot");
  ENGINE_ASSERT(!casters || (!use_sw && !occlusion && rt_chain),
                "the caster run is the software run of a frame with neither a software pass nor "
                "occlusion culling");
  // The sun's cascaded shadow maps: a run of the visible list per cascade behind every view's
  // three, culled from the light, drawn depth-only into the atlas, and filtered by the resolve.
  const bool csm = resolved_.csm;
  // **Alpha-tested clusters** (renderer.md, "Alpha-tested geometry"): a scene with a masked
  // material draws each rasterizer's masked variant after its opaque draw, over the same run, and
  // its cull and ray blocks carry the mask tables. False — no masked material, or a path that built
  // no masked pipeline — and the frame is the one it always was.
  const bool masked_frame = scene.has_masked() && (pipelines_.hardware_masked.valid() ||
                                                   pipelines_.vertex_masked.valid());
  const bool masked_shadows = masked_frame && pipelines_.shadow_masked.valid();
  // The tables every masked reader is given (gfx::MaskTables): set in a scene with a masked
  // material whatever the path, because the ray chain builds a masked pair non-opaque and the ray
  // loops test it even where no rasterizer draws it.
  gfx::MaskTables mask_tables;
  if (scene.has_masked()) {
    mask_tables.materials = scene.materials.address;
    mask_tables.cluster_materials = scene.cluster_materials.address;
    mask_tables.attributes = scene.attributes.address;
  }
  const u32 cascade_runs = csm ? scene.shadow_runs() : 0u;  // and the lamps' behind them (R461)
  if (!cull_instances_->prepare(*device_, frames_, cull_instances_tunable() && settings.cull, views,
                                cascade_runs, cull_retest_tunable() && occlusion, instance_count,
                                pair_count, scene.meshes.size, scene.meshes.address,
                                !records_.meshes.empty(), error) ||  // R16, R173, R188 stage 2
      !cull_instances_->prepare_nodes(*device_, frames_, cull_nodes_tunable(), scene, tables_,
                                      records_, slot, cull_node_guard_tunable(), error))  // R188
    return false;
  ENGINE_ASSERT(!csm || ((!shadows || resolved_.hybrid) && !use_sw && !ray_path && !direct),
                "cascaded shadow maps are drawn on the hw and vertex paths, beside rays only in "
                "the hybrid");
  // A negative override means "what the settings say", which is every caller but the reference.
  const f32 frame_lod_px = frame.lod_px >= 0.0f ? frame.lod_px : settings.lod_px;
  // **The foliage threshold** (renderer.md, "The foliage threshold"; R91) follows a frame's
  // override in proportion — the finest cut (0) is the finest foliage too, the chain's root (huge)
  // its root — and the cross-fade runs only where a mesh carries coverage errors and the frame
  // allows it (the reference tracer's rays have no fade table).
  const f32 frame_foliage_px =
      frame.lod_px >= 0.0f
          ? frame.lod_px * (settings.lod_px > 0.0f ? settings.foliage_px / settings.lod_px : 1.0f)
          : settings.foliage_px;
  const f32 frame_fade = scene.has_coverage() && frame.lod_fade ? settings.lod_fade : 0.0f;
  // The fade's turn with the phase, under the accumulation (motion_pass.h, `fade_turn`; R158).
  const u32 fade_turn = motion_ != nullptr && frame_fade > 0.0f ? motion_->fade_turn() : 0u;
  const u64 coverage_address = scene.has_coverage() ? scene.lod_coverage.address : 0u;
  // The occlusion history ping-pongs on the renderer's own count of frames recorded, **not** on
  // the caller's frame number: that number drives the lights, and a caller may repeat it — a
  // benchmark's warm-up holds frame 0, `render.capture` asks for the same frame twice — and a
  // repeated parity made pass 1 read the flags buffer written two frames earlier, or never. The
  // picture was right either way (pass 2 catches what pass 1 missed), and the visible pairs and
  // the timings were not those of the frame before it (found by the flythrough's warm-up,
  // docs/subsystems/renderer.md "Scenes, camera paths and flythroughs").
  const u32 cur_flags = static_cast<u32>(recorded_ % 2);
  const u32 prev_flags = 1 - cur_flags;
  const u32 count_index = vertex_path ? 1u : 0u;
  // The vertex path's culled draw, indexed (cluster_vertex_indexed.slang): per view and hardware
  // run a header the reset starts from and the expansion's push block.
  const bool vertex_indexed = resolved_.vertex_indexed;
  const gfx::VertexDrawHeader vertex_reset =
      gfx::vertex_draw_reset(scene.vertex_index_capacity(), triangles_per_cluster);
  gfx::VertexExpandParams expand_params[k_max_views][2];
  const f32 raster_mode =
      direct || settings.raster == RasterMode::Hardware || vertex_path || ray_path
          ? gfx::k_raster_hardware
      : settings.raster == RasterMode::Software ? gfx::k_raster_software
                                                : gfx::k_raster_split;

  // What one view needs that the frame cannot share: its region of the visibility buffer, its
  // three runs of the visible list, its indirect blocks, and the addresses of its parameter
  // blocks in the per-slot buffers.
  struct ViewFrame {
    u32 width = 0;
    u32 height = 0;
    u64 vis_address = 0;
    u64 run_address[k_visible_runs] = {};
    u32 run_base[k_visible_runs] = {};
    u64 args_offset = 0;
    u64 block_address[2] = {};
    u64 resolve_address = 0;
    u64 ray_address = 0;
  };
  ViewFrame view_frames[k_max_views];
  gfx::ClusterDrawParams draws[k_max_views][k_visible_runs];
  gfx::DeformParams deform_params[k_max_views][k_visible_runs];
  // One allocation block per run, not per view: the allocator's three passes cover every view of
  // the run in a fixed order, because the pool's budget is the frame's and the order the blocks
  // are handed out in has to be a function of the cut and not of the GPU's scheduling.
  gfx::DeformAllocParams alloc_params[k_visible_runs];
  // The pool pass over the deforming entries alone (R295), a block per allocator dispatch.
  const bool dense = deform_dense.get();
  gfx::DeformParams dense_params[k_visible_runs + 1];
  auto* cull_blocks = static_cast<gfx::CullParams*>(params_[slot].mapped);
  auto* resolve_bytes = static_cast<u8*>(resolves_[slot].mapped);
  const u64 lights_address = resolves_[slot].address + sizeof(gfx::ResolveParams) * views;
  const f32 deform_time = static_cast<f32>(rendered) / 60.0f;

  // ---- the tick's bone matrices (docs/subsystems/animation.md, "The renderer contract") -------
  //
  // One memcpy of the whole population's matrices into the frame's place (frame_places.h: never
  // the frame slot's region, which the frame after would write under the next frame's second pool
  // write, R419), then one pass over the deform table rewriting the two words that change.
  // Everything else about the pool pass is exactly what a procedural deformer already does.
  const FramePlace place = places_.write();
  scene.shape_cache_frame(frame_origin);  // before the table below is copied (R25)
  TransferCounter& transfer = scene.transfer();  // R227: the bytes written, by path; off by default
  u64 deform_table_address = scene.deform_table.address;
  // **The trees' poses** (renderer.md, "The flora stage"): every swaying instance's parts posed
  // from the frame's wind and walker into the frame's place's region (T383), on the CPU and in
  // place, before the pool pass reads them. Zero, and nothing written, in a scene with no tree.
  // The frame's clocks (clocks.h): the sky's hour, the scene's epoch plus the frame's sky seconds.
  const f64 sky_time_s = scene.epoch_s() + frame.sky_time_s;
  const u64 flora_table =
      scene.flora_frame(slot, place, frame.flora, frame.frame_index, frame.world_time_s, sky_time_s,
                        frame_origin, frame.wind, views_[0].proj_scale);
  // **The far field at rest** (renderer.md, "The far field at rest"; R152): the frame's field
  // block, which the pool's allocator and the chain's records ask whether an instance rests.
  const u64 field_block =
      flora_table != 0 && scene.field_rest() ? flora_table - gfx::k_flora_field_frame_bytes : 0;
  if (scene.skinned()) {
    const u32 span = static_cast<u32>(frame.joints.size());
    const u32 uploaded = span < scene.max_joints() ? span : scene.max_joints();
    if (span > scene.max_joints() && !joint_overflow_warned_) {
      joint_overflow_warned_ = true;
      ENGINE_LOG_WARN(log_renderer, "more bone matrices than the scene was sized for",
                      log::field("joints", span), log::field("max_joints", scene.max_joints()));
    }
    if (uploaded > 0) {
      std::memcpy(scene.joint_slot(place), frame.joints.data(),
                  u64{uploaded} * sizeof(anim::JointMatrix));
    }
    gfx::DeformDesc* table = scene.deform_frame(place);
    const std::span<const gfx::DeformDesc> statics = scene.deform_descs();
    const std::span<const u32> owners = scene.deform_instances();
    const u64 base = scene.joint_slot_address(place);
    for (u32 d = 0; d < statics.size(); ++d) {
      gfx::DeformDesc desc = statics[d];
      const u32 instance = owners[d];
      if ((desc.stages & gfx::k_deform_stage_skin) != 0 &&
          instance < frame.instance_joints.size()) {
        const InstanceJoints& run = frame.instance_joints[instance];
        // A run that is not wholly inside what was uploaded leaves the instance at rest rather
        // than reading past the end: bad offsets are the caller's bug, and a bind-pose character
        // is a visible one where a wild address is a crash.
        if (run.count > 0 && run.first + run.count <= uploaded) {
          desc.joints = base + u64{run.first} * sizeof(anim::JointMatrix);
          desc.joint_count = run.count;
        }
      }
      table[d] = desc;
      if (const u64 grid = scene.water_live_cache(place, d)) table[d].cache = grid;  // W192
    }
    deform_table_address = scene.deform_frame_address(place);
    count_skin_writes(transfer, uploaded, statics.size());
  }
  // **The water's clock in the pool's records** (S100; water.md, "The mesh"): a lifted body's
  // record carries the frame's water clock and the tide's phase as float bits in this place's copy
  // of the table — the clock reduced in double as the resolve's is (`water_clock`), the tide's
  // phase the world clock over M2's period — so the pool lifts the mesh to the waves the resolve
  // shades.
  if (scene.water_lifted() && scene.has_frame_table()) {
    gfx::DeformDesc* table = scene.deform_frame(place);
    const f32 clock = gfx::water_clock(frame.world_time_s);
    const f32 tide_phase = gfx::water_tide_phase(frame.world_time_s);
    for (const u32 d : scene.water_deforms()) {
      table[d].first_part = std::bit_cast<u32>(clock);
      table[d].first_channel = std::bit_cast<u32>(tide_phase);
    }
    transfer.add(TransferPath::Deform, u64{scene.water_deforms().size()} * 2u * sizeof(u32));
    deform_table_address = scene.deform_frame_address(place);
  }

  // The **pose** morph weights, on the same contract as the joint matrices: one span in, one
  // write into this place's region, and each deformed instance's record pointed at its own run of
  // it. The static half is the scene's: this place's is written only where a change since its last
  // turn left it behind (R425), so a frame after no change writes the pose half alone.
  //
  // A scene with no morph channels reaches none of this and its records keep the addresses the
  // scene uploaded, so a non-morphed frame is the instructions it always was.
  u32 cache_rebuilds = 0;
  if (scene.morphed()) {
    const u32 channels = scene.morph_channel_count();
    const std::span<const gfx::DeformDesc> statics = scene.deform_descs();
    const u32 weighted = scene.load_deform_count();
    count_morph_writes(transfer, scene.write_morph_weights(place, frame.morph_weights),
                       scene.skinned() ? 0u : statics.size());  // R227
    // A morphed scene always has a per-frame table, because the pose weights live in a per-place
    // region and each record has to point at this place's.
    gfx::DeformDesc* table = scene.deform_frame(place);
    const u64 weights_base = scene.morph_weight_slot_address(place);
    for (u32 d = 0; d < statics.size(); ++d) {
      if (!scene.skinned()) table[d] = statics[d];
      if (const u64 grid = scene.water_live_cache(place, d)) table[d].cache = grid;  // W192
      // A field record's `weights` is the scene's paint pool (G308), never a place's weights.
      if (d < weighted && (table[d].stages & gfx::k_deform_flora_field) == 0)
        table[d].weights = weights_base + u64{d} * 2 * channels * sizeof(f32);
    }
    deform_table_address = scene.deform_frame_address(place);
    // The cached entries whose static weights changed since the last frame (all of them after a
    // scene-wide change, one after an instance's; renderer.md, "Morphed instances").
    if (scene.static_cache_dirty()) cache_rebuilds = scene.take_static_cache_rebuilds();
  }

  // The frame's lights, shared by every view and living behind the last view's params block in
  // one buffer. They come out of `frame_lighting` rather than being built here, because the
  // reference path tracer has to light the same scene with the same numbers at the same frame
  // index or a comparison between the two measures the lights (04 §4.8, lighting.h). The sun is
  // where the caller's day has put it (`FrameDesc::sky_time_s` past the epoch; 0 is the sun it
  // always had).
  //
  // **With a sky** the lights are the sky's (lighting.h, sky.h): its provider's sun and moon at the
  // sky's hour (clocks.h) — never the ground's surface time, so a dune time-lapse at any rate
  // leaves the sun where the sky's hour says — and the frame's `gfx::SkyParams` behind the ground's
  // detail in the same buffer.
  const bool sky_on = sky_.active();
  frame_sky_ = FrameSky{};
  u64 sky_address = 0;
  // The sky passes' pushes, read when the graph records: the block and the frame's glow (W350),
  // zeros where there is none, and the glow's transfer's, which names the table whatever the lamps.
  gfx::SkyPush sky_push{};
  gfx::SkyPush transfer_push{};
  bool sky_tables = false;  // R284: this frame records the view, aerial and frame tables (sky.h)
  // What the encode after the frame passes needs of the sky: its shoulder (the knee of the
  // display's curve, 1 for the stand-in), and the sun's light for the passes.
  f32 frame_knee = 1.0f;
  Vec3 frame_sun_light{1.0f, 1.0f, 1.0f};
  FrameLighting& lighting = frame_lighting_;  // made again below, in place (R217)
  if (sky_on) {
    sky_.evaluate(sky_time_s, frame_sky_);
    frame_lighting(data, frame_sky_, lighting, frame.camera.position);
    // The run's exposure (settings) under the frame's own (keys): a frame's fixed value wins, then
    // the run's, and the compensations add.
    ExposureRequest exposure = frame.exposure;
    exposure.compensation_ev += settings.exposure_ev;
    if (!exposure.fixed && settings.exposure_ev100.has_value()) {
      exposure.fixed = true;
      exposure.ev100 = *settings.exposure_ev100;
    }
    gfx::SkyParams block;
    sky_.fill(frame_sky_, views_, frame.camera, exposure, block);
    sky_.fill_glow(frame_sky_, sky_push.glow);
    // The direct path draws no sky passes.
    sky_tables = !direct && sky_.take_frame_tables(block, sky_push.glow);
    frame_knee = block.shoulder;
    frame_sun_light = block.sun_illuminance.xyz();
    std::memcpy(resolve_bytes + sky_params_offset(views), &block, sizeof(block));
    sky_address = resolves_[slot].address + sky_params_offset(views);
    sky_push.params = sky_address;
    transfer_push.params = sky_address;
    transfer_push.glow.table = sky_.glow.address;
    SkyStats& s = stats_.sky;
    s.active = true;
    s.time_s = frame_sky_.time_s;
    s.day_of_year = frame_sky_.state.day_of_year;
    s.hour = frame_sky_.state.hour;
    const Vec3 sun = normalize(frame_sky_.state.sun);
    const Vec3 moon = normalize(frame_sky_.state.moon);
    s.sun_elevation_deg = degrees(std::asin(std::clamp(sun.y, -1.0f, 1.0f)));
    s.sun_azimuth_deg = degrees(std::atan2(sun.z, sun.x));
    s.moon_elevation_deg = degrees(std::asin(std::clamp(moon.y, -1.0f, 1.0f)));
    s.moon_azimuth_deg = degrees(std::atan2(moon.z, moon.x));
    s.moon_lit = frame_sky_.state.moon_lit;
    s.moon_illuminance = frame_sky_.moon ? frame_sky_.state.moon_illuminance : 0.0f;
    s.moon_key = frame_sky_.moon_key;
  } else {
    frame_lighting(data, rendered, lighting_options(settings, frame.sky_time_s), lighting,
                   frame.camera.position);
  }
  sky_params_address_ = sky_address;
  // **The fires** (fire.h, renderer.md "Fires"): burnt at the world clock (clocks.h) — their
  // flicker is motion, which runs at the world's rate and not the day's — and every one appended
  // to the light array after the stand-in's or the sky's lights (R87: the four nearest before), so
  // a frame with none fills the array as it always did.
  // A fire's intensity is candela, and a sky's light is in sun units of 128,000 lux (sky.h).
  fires_.burn(frame.world_time_s, sky_on ? 1.0f / gfx::k_sky_sun_lux : 1.0f, frame_fires_);
  stats_.fires = static_cast<u32>(frame_fires_.size());
  const bool lit = settings.scene_lights;  // off: `--no-lights` (R239); the flames still burn
  stats_.fire_lights = lit ? add_fire_lights(frame_fires_, frame.camera.position, lighting) : 0;
  // **The lamps** (R86, renderer.md "Lamps"): steady, every one behind the fires.
  fires_.burn_lamps(sky_on ? 1.0f / gfx::k_sky_sun_lux : 1.0f, frame_lamps_);
  stats_.lamp_lights = lit ? light_lamps(frame, lighting, resolve_bytes, views) : 0;
  stats_.lamps_refused = fires_.lamps_refused();
  frame_lamps_address_ =
      lights_address + sizeof(gfx::ResolveLight) *  // R346: R347's first light
                           (lighting.light_count - stats_.fire_lights - stats_.lamp_lights);
  std::memcpy(resolve_bytes + sizeof(gfx::ResolveParams) * views, lighting.lights,  // by count:
              sizeof(gfx::ResolveLight) * lighting.light_count);  // no reader passes light_count
  const u32 lights_grid = write_light_grid(lighting, light_grid_cells_, resolve_bytes, views,
                                           stats_.light_grid_cells, stats_.light_grid_refs);  // R87
  count_light_writes(transfer, resolve_bytes, views, lighting.light_count, lights_grid != 0);
  if (decals_.any())  // R467, beside the lights they lie behind
    transfer.add(TransferPath::Lights,
                 decals_.write(frame_origin, resolve_bytes + decals_offset(views)));

  // ---- the sun's cascades (shadow_cascades.h) -------------------------------------------------
  //
  // Fit on the CPU from this frame's camera and layout, and written behind the lights for the
  // resolve. The cascades' cut is **the camera's cut over each cascade's box**: the cull pass runs
  // with the cascade's six planes and the camera's own LOD — its eye, its projection scale and
  // its threshold, the finest of the views' — so the LOD test, which does not look at the frustum,
  // makes exactly the decision it makes for the picture. A shadow is cast by the picture's LOD,
  // which is what makes a receiver's own triangle land in the map at the depth the resolve's
  // receiver plane predicts, and a caster outside the frustum by the LOD the camera would draw it
  // at from where it stands.
  const u64 shadow_maps_at = shadow_maps_offset(views, resolved_.lamp_maps, decals_.room());
  const u64 shadow_maps_address = resolves_[slot].address + shadow_maps_at;
  // ---- the sand's detail (renderer.md, "The sand close up") -----------------------------------
  //
  // One block for every view, behind the shadow maps': the scene's numbers and the wind its ground
  // says blows at the time the surface stands at. Zero for a scene that draws none, which is every
  // scene without a terrain detail block: the resolve then reads exactly what it read before.
  u64 ground_detail_address = 0;
  if (scene.ground_detail()) {
    gfx::GroundDetailParams detail = scene.ground_detail_params();
    // Its frame at this frame's eye, which is every view's `camera` (gfx.md, "Far from the
    // origin"): the pattern's lattices are counted from a corner near it, in double.
    gfx::ground_detail_frame(detail, frame.camera.position, frame.camera.position);
    const u64 offset =
        sizeof(gfx::ResolveParams) * views + sizeof(lighting.lights) + sizeof(gfx::ShadowMapParams);
    std::memcpy(resolve_bytes + offset, &detail, sizeof(detail));
    ground_detail_address = resolves_[slot].address + offset;
  }
  // The view whose cut is finest: the largest projection scale over threshold. The cascades take
  // their LOD from it, and so does every view of a frame that builds acceleration structures
  // (below, "the cull pass's two blocks").
  u32 shadow_lod_view = 0;
  {
    f32 finest = -1.0f;
    for (u32 v = 0; v < views; ++v) {
      const f32 threshold = frame_lod_px * views_[v].quality.lod_scale;
      const f32 ratio = threshold > 0.0f ? views_[v].proj_scale / threshold : 3.0e38f;
      if (ratio > finest) {
        finest = ratio;
        shadow_lod_view = v;
      }
    }
  }
  if (csm) {
    ShadowFit fit;
    fit.cascades = scene.shadow_cascades();
    fit.resolution = settings.shadow_map;
    fit.distance = settings.shadow_distance;
    // Under the hybrid no surface nearer than the ray distance reads the maps, so with
    // `renderer.shadow.hybrid_fit` the cascades begin there (R103; renderer.md, "Rays near, maps
    // far"), off until the hybrid's test has a reference drawn from the same fit.
    fit.begin_distance =
        resolved_.hybrid && shadow_hybrid_fit_tunable() ? settings.shadow_ray_distance_m : 0.0f;
    fit.ground_reach_m = scene.sweep_ground_m();  // ground past the load's bounds (R436); 0 none
    // The maps follow the key light: the sun, or on a sky's night the moon, the array's light 0
    // (`gfx::ShadowMapParams::light` is its index plus one).
    const Vec3 key =
        frame_sky_.moon_key ? lighting.lights[0].position_radius.xyz() : lighting.sun.xyz();
    fit_shadow_cascades(views_, frame.camera, key, data.center, data.radius, fit, cascades_);
    gfx::ShadowMapParams maps;
    const u32 tiles = shadow_atlas_tiles(fit.cascades, resolved_.lamp_maps);
    shadow_map_params(cascades_, shadow_texture_slot_, tiles, shadow_sampler_slot_, maps);
    if (settings.shadow_normal_offset >= 0.0f) maps.normal_offset = settings.shadow_normal_offset;
    maps.light = frame_sky_.moon_key ? 1u : 0u;
    fit_lamp_maps(resolved_, lighting, stats_.lamp_lights, lamp_maps_, maps,
                  resolve_bytes + shadow_maps_at, stats_, transfer);  // R461
    std::memcpy(resolve_bytes + shadow_maps_at, &maps, sizeof(maps));
  }

  // ---- the off-frustum shadow casters (caster_volume.h, renderer.md "Shadows") -----------------
  //
  // What every view's volume is swept towards: the key light the maps would follow — the sun, or
  // on a sky's night the moon, light 0 — unless it has set: a sun past the end of its twilight
  // lights nothing a shadow could take away, and its volume would be all ground. The bounds, from
  // the eye, close each frustum and cap each sweep; the key light's hold the drawn ground (R436).
  const Vec3 key_light =
      frame_sky_.moon_key ? lighting.lights[0].position_radius.xyz() : lighting.sun.xyz();
  const bool key_light_casts =
      frame_sky_.moon_key ||
      (sky_on ? normalize(lighting.sun.xyz()).y >
                    -static_cast<f32>(std::sin(k_sun_twilight_deg * 3.14159265358979323846 / 180.0))
              : lighting.sun.w > 0.0f);
  const CasterBounds caster_bounds{relative(data.center, frame.camera.position), data.radius};
  const CasterBounds sweep_bounds = bounds_about_eye(caster_bounds, scene.sweep_ground_m());

  // ---- the water reflects the scene (R129; water_reflect.h, water.md "Shading") ----------------
  //
  // Where the resolve traces (its ray-traced water module) and the scene has water, the water's
  // pixels trace their reflection; and where the frame keeps casters, every view's cull carries one
  // more caster volume, its frustum reflected in the plane `GpuScene::water_reflect_level` picks,
  // so what that mirrored camera sees is built into the structures the rays meet.
  const bool water_reflect =
      shadows && scene.has_water() && water_reflect_tunable(frame.frame_index);
  f32 water_level = 0.0f;
  const bool water_mirror = water_reflect && casters && water_reflect_volume_tunable() &&
                            scene.water_reflect_level(frame_origin, water_level);
  stats_.water_reflect = water_reflect;
  stats_.water_reflect_views = 0;
  stats_.water_reflect_level_m = water_mirror ? water_level : 0.0f;
  // ---- a smooth surface reflects the scene (R71; surface_reflect.h, renderer.md) ---------------
  //
  // Where the resolve traces and the scene has a material under the reflection's roughness: the
  // bits its pixels read, and, where the frame keeps casters, the eye's shell for their rays.
  const u32 surface_reflect_bits =
      shadows && scene.has_reflective_materials() ? surface_reflect_flags(frame.frame_index) : 0u;
  // A pane seen through (R235; renderer.md, "Glass seen through"): its bit, and the same shell for
  // its through rays, which meet what a reflection's meet.
  const u32 surface_transmit_bits =
      shadows && scene.has_transmitting_materials() ? surface_transmit_flags() : 0u;
  const f32 surface_shell_m = (surface_reflect_bits | surface_transmit_bits) != 0u && casters
                                  ? surface_reflect_shell_m()
                                  : 0.0f;
  stats_.surface_reflect = surface_reflect_bits != 0u;
  stats_.surface_reflect_views = 0;
  // And past the shell, the far field the load built behind its switch (R260; reflect_far.h).
  const bool reflect_far_on = rt_chain &&
                              (surface_reflect_bits & gfx::k_shadow_surface_reflect) != 0u &&
                              scene.reflect_far().built() && reflect_far_settings().on;
  // ---- what is under the water (S86; water_refract.h, water.md "What is under the water") ------
  //
  // The same frames, at the volume tier: the water's pixels trace their refracted view to the
  // ground, and where the frame keeps casters every view's cull carries one more caster volume —
  // what that view's refraction reaches under the water outside its frustum.
  const bool water_refract = shadows && scene.has_water() &&
                             settings.water_quality == WaterQuality::High &&
                             water_refract_tunable(frame.frame_index);
  f32 refract_level = 0.0f;
  f32 refract_floor = 0.0f;
  f32 refract_path = 0.0f;
  const bool water_submerged =
      water_refract && casters && water_refract_volume_tunable() &&
      scene.water_refract_body(frame_origin, refract_level, refract_floor, refract_path);
  stats_.water_refract = water_refract;
  stats_.water_refract_views = 0;
  stats_.water_refract_floor_m = water_submerged ? refract_floor : 0.0f;
  stats_.gi_shell_views = 0;  // the views given the volume round the eye (R69 stage 4)

  // The occlusion term's debug counters (gfx::k_hidden_*; `renderer.lod.occluded_histogram`),
  // behind this slot's cull blocks: what the frame that last had the slot counted — the slot is the
  // GPU's no longer — logged and zeroed for this frame, whose number goes in the last word.
  const u64 hidden_bytes = u64{gfx::k_hidden_words} * sizeof(u32);
  const u64 hidden_offset = params_[slot].size - u64{views} * hidden_bytes;
  if (occluded_hist) {
    for (u32 v = 0; v < views; ++v) {
      auto* counts = reinterpret_cast<u32*>(static_cast<u8*>(params_[slot].mapped) + hidden_offset +
                                            v * hidden_bytes);
      if (counts[gfx::k_hidden_frame] != 0) {
        std::string bins;
        std::string finer;
        for (u32 b = 0; b < gfx::k_hidden_bins; ++b) {
          bins += std::to_string(counts[b]) + (b + 1 < gfx::k_hidden_bins ? "," : "");
          finer += std::to_string(counts[gfx::k_hidden_bins + b]) +
                   (b + 1 < gfx::k_hidden_bins ? "," : "");
        }
        ENGINE_LOG_INFO(log_renderer, "occlusion lod counters",
                        log::field("frame", counts[gfx::k_hidden_frame] - 1u),
                        log::field("view", v), log::field("hidden_tenths", bins),
                        log::field("hidden_tenths_finer", finer),
                        log::field("unknown", counts[gfx::k_hidden_undefined]),
                        log::field("casters", counts[gfx::k_hidden_casters]),
                        log::field("band", counts[gfx::k_hidden_band]),
                        log::field("coarser", counts[gfx::k_hidden_coarser]),
                        log::field("finer", counts[gfx::k_hidden_finer]),
                        log::field("hidden_at_root", counts[gfx::k_hidden_reach]),
                        log::field("hidden_within_2", counts[gfx::k_hidden_reach + 1]),
                        log::field("hidden_within_5", counts[gfx::k_hidden_reach + 2]),
                        log::field("hidden_farther", counts[gfx::k_hidden_reach + 3]));
      }
      std::memset(counts, 0, hidden_bytes);
      counts[gfx::k_hidden_frame] = static_cast<u32>(frame.frame_index) + 1u;
    }
  }
  fold_tie_counts(slot, frame.frame_index);  // R298's count, as the occlusion counters above

  // ---- a shading rate by region (R126; renderer.md, "A shading rate by region") --------------
  // The sun's ray once per 2x2 block of one pair in the frame's sides, by a quarter-size pass
  // before the resolve: wherever the resolve traces the sun (the rays, or the rays near and the
  // maps far), in the shaded picture and the shadow view. Sides 0 and no centre — the default on a
  // frame no wider than 2.5:1 — records no pass, and the frame is the one it was.
  const f32 half_sides =
      gfx::half_rate_sides(half_rate_sides_tunable(frame.frame_index), width_, height_);
  const bool half_centre = half_rate_centre_tunable();
  gfx::HalfRateWindow half_windows[k_max_views];
  gfx::RgBuffer rg_half{};  // the answers, in the graph while the pass is recorded
  gfx::RgBuffer rg_gi{};  // the world-space cache (R69), in the graph while its passes are recorded
  // R283: the sun pass, every frame whose resolve was made to read it and shades (the shaded
  // picture or the shadow view, the two that ask the sun). R288: the half pass keeps its columns
  // beside it — first, in a pass of its own — and the sun pass leaves the blocks it took alone, so
  // the switch moves no pixel of a wide frame's sides (`sun_pass_said_blocked`).
  const bool sun_on = !direct && (resolve_diagnose_ & gfx::k_resolve_diagnose_sun_pass) != 0u &&
                      pipelines_.sun_pass.pipeline.valid() &&
                      (shade_mode == static_cast<u32>(gfx::ResolveMode::Shaded) ||
                       shade_mode == static_cast<u32>(gfx::ResolveMode::Shadow));
  bool half_on = !direct && shadows && (!csm || resolved_.hybrid) &&
                 pipelines_.half_sun.pipeline.valid() && (half_sides > 0.0f || half_centre) &&
                 (shade_mode == static_cast<u32>(gfx::ResolveMode::Shaded) ||
                  shade_mode == static_cast<u32>(gfx::ResolveMode::Shadow));
  if (half_on) {
    bool any = false;
    for (u32 v = 0; v < views; ++v) {
      half_windows[v] = gfx::half_rate_window(half_sides, half_centre, width_, views_[v].rect.x,
                                              views_[v].rect.width, targets_.views[v].width);
      any = any || half_windows[v].columns > 0;
    }
    half_on = any;
  }
  const bool water_reflect_on = water_reflect_pass_frame(shade_mode);  // R380, off
  // The answers' buffer, made once by the first frame that wants it and kept with the targets.
  if ((half_on || sun_on || water_reflect_on) && !targets_.half.buffer.valid()) {
    if (!gfx::create_buffer(*device_, targets_.half_words * sizeof(u32),
                            gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress,
                            false, targets_.half, error)) {
      return false;
    }
  }
  // The resolve by pixel class (R151; resolve_classes.cpp), planned before the imports, since it
  // decides whether the frame reads the depth image. Off, the plan is empty.
  const ResolveClassPlan class_plan =
      direct ? ResolveClassPlan{} : plan_frame_classes(frame.frame_index, frame_passes_on);
  // **The targets a frame reads** (R4 stage 1; renderer.md): the Hi-Z under two-pass occlusion or
  // the occlusion term, the depth image for the direct path or the pixel classes. A target is made
  // at the frame that first reads it and kept to the next resize; a frame that reads neither —
  // traced shadows on the defaults — imports neither.
  const bool hiz_on = occlusion || hiz_lod;
  const bool depth_on = direct || class_plan.classes != 0;
  if (!targets_.ensure(*device_, hiz_on, depth_on, error)) return false;

  // ---- indirect light: the world-space cache (R69; renderer.md, "Indirect light: the world-space
  // cache") ---------------------------------------------------------------------------------------
  // Its sample pass traces the shadow rays' query, so wherever they are traced, in the shaded
  // picture; one pixel in every `gi_stride` of every view, so the frame's rays are at most
  // `renderer.gi.rays_per_frame`. The frame's own count turns the sample pattern and stamps the
  // cells.
  const bool gi_on = !direct && shadows && (!csm || resolved_.hybrid) &&
                     pipelines_.gi_sample.pipeline.valid() && gi_cache_.buffer.valid() &&
                     shade_mode == static_cast<u32>(gfx::ResolveMode::Shaded);
  u32 gi_stride = 0;
  u32 gi_flags = 0;
  u32 gi_shell_rays = 0;
  // Stage 5: the frame's steps. One sample pass and one fold, and `renderer.gi.preroll` pairs
  // before them on the cache's first frame and on a frame whose eye jumped (`gi_cut`), so the
  // picture after a load or a cut is lit by a cache that has had its samples (gi_preroll.h).
  u32 gi_steps = 0;
  u32 gi_first_frame = 0;
  bool gi_hold = false;
  const bool gi_clear = gi_on && gi_reset_;
  if (gi_on) {
    u64 gi_pixels = 0;
    for (u32 v = 0; v < views; ++v)
      gi_pixels += u64{targets_.views[v].width} * targets_.views[v].height;
    // Stage 4: each view's samples round its eye, two rays a direction. With the young half
    // (`renderer.gi.young_rays`) they come out of it, every view's together at most half of it, so
    // the young cells in view keep the rest; without it they come off the trickle's budget, at
    // most a quarter of it (renderer.md, "Stage 4").
    u64 trickle_rays = resolved_.gi_rays_per_frame;
    if (resolved_.gi_shell_rays > 0) {
      const u64 half = resolved_.gi_rays_per_frame - resolved_.gi_rays_per_frame / 2;
      const u64 room = half / 2 / (gfx::gi_shell_ray_cost(1) * views);
      gi_shell_rays = static_cast<u32>(std::min<u64>(resolved_.gi_shell_rays, room));
      if (!resolved_.gi_young_rays) trickle_rays -= gfx::gi_shell_ray_cost(gi_shell_rays) * views;
    }
    gi_stride = resolved_.gi_young_rays
                    ? gfx::gi_trickle_stride(gi_pixels, resolved_.gi_rays_per_frame)
                    : gfx::gi_stride(gi_pixels, trickle_rays);
    gi_flags = gi_frame_flags(resolved_);
    const bool gi_cut = gi_reset_ || gi_eye_jumped(gi_eye_known_, gi_last_eye_,
                                                   frame.camera.position, resolved_.gi_cut_m);
    gi_last_eye_ = frame.camera.position;
    gi_eye_known_ = true;
    gi_steps = gi_preroll_steps(gi_cut, resolved_.gi_preroll);
    gi_hold = gi_memory_holds(gi_cut, gi_hold_frames_);  // R171's fifth leg (gi_preroll.h)
    stats_.gi_preroll_steps = gi_steps - 1;
    gi_first_frame = gi_frame_ + 1;
    gi_frame_ += gi_steps;
  }
  const u32 gi_shell_columns = gfx::gi_shell_columns(gi_shell_rays);
  // R213: the cap's word, once a frame for every view's params and the resolve's; R347's above it.
  const u32 light_cap_word = shadow_light_cap_tunable() | hit_lamps_word(frame.frame_index);

  for (u32 v = 0; v < views; ++v) {
    const View& view = views_[v];
    const ViewTarget& target = targets_.views[v];
    ViewFrame& vf = view_frames[v];
    vf.width = target.width;
    vf.height = target.height;
    vf.vis_address = targets_.vis.address + target.vis_offset * sizeof(u64);
    for (u32 run = 0; run < k_visible_runs; ++run) {
      vf.run_base[run] = scene.visible_base(v, run);
      vf.run_address[run] = scene.visible.address + u64{vf.run_base[run]} * 2 * sizeof(u32);
    }
    vf.args_offset = scene.args_offset(v);
    vf.block_address[0] = params_[slot].address + sizeof(gfx::CullParams) * 2 * v;
    vf.block_address[1] = vf.block_address[0] + sizeof(gfx::CullParams);
    vf.resolve_address = resolves_[slot].address + sizeof(gfx::ResolveParams) * v;

    // ---- the rasterizers' push blocks, one per run -----------------------------------------
    for (u32 run = 0; run < k_visible_runs; ++run) {
      gfx::ClusterDrawParams& draw = draws[v][run];
      draw = gfx::ClusterDrawParams{};
      draw.view_proj = view.view_proj;
      draw.clusters = scene.clusters.address;
      draw.mesh = scene.meshes.address;
      draw.instances = scene.instances.address;
      draw.triangles = scene.triangles.address;
      // The frame's origin, read out of this view's first cull block (`CullParams::eye`).
      draw.eye = vf.block_address[0] + gfx::k_cull_params_eye_offset;
      // Run 0 with culling off draws every leaf in index order, which is what a null list means.
      draw.visible = run == 0 && !settings.cull ? 0 : vf.run_address[run];
      // The indexed draw and its fallback read the run's records, which carry the entry.
      if (vertex_indexed && run < 2) {
        draw.visible = scene.vertex_records.address + scene.vertex_records_offset(v, run);
      }
      draw.visible_offset = vf.run_base[run];
      draw.visibility = vf.vis_address;
      draw.extent = gfx::draw_extent(vf.width, vf.height);
    }

    // ---- the cull pass's two blocks ----------------------------------------------------------
    gfx::CullParams cull{};
    gfx::set_frustum(cull, frustum_from_view_proj(view.view_proj));
    cull.view_proj = view.view_proj;
    cull.camera = Vec4{eye, znear};
    cull.eye = gpu_eye;
    cull.handoff_tick = scene.handoff_tick();  // the hand-off's clock (G136)
    // A view's block: the software rasterizer reads its run's count through the eye (T165).
    cull.eye.masks = gfx::k_eye_software_count;
    // The mask tables right after the eye, which the rasterizers read through it.
    if (scene.has_masked()) {
      cull.eye.masks |= gfx::k_eye_mask_tables;
      cull.masks = mask_tables;
      if (frame_fade > 0.0f) cull.masks.fade = scene.fade_address(v);
    }
    // The LOD threshold is this view's: a peripheral view lets a cluster be `lod_scale` times as
    // wrong in screen space before the parent group is drawn instead (04 §4.6, foveation). A
    // frame may override the settings' threshold — `FrameDesc::lod_px`, which the reference
    // renderer sets to 0 to make the frame's cut the finest clusters (04 §4.8).
    //
    // **Except in a frame that builds acceleration structures, where every view takes the finest
    // view's** (renderer.md, "One cut for every view"). The structures hold every view's runs in
    // one bottom-level structure per instance, so two views that chose different levels for the
    // same ground — a surround's side monitors stand at another distance from the eye than the
    // centre one, so their projection scale is another, and a frustum test on a far cluster's
    // sphere keeps it in both views across a wide band — put both levels in it, and a shadow ray
    // from one surface met the other from below: the far ground's shards. The same scale and
    // threshold in every view make the views' cuts parts of one cut, bit for bit. `lod.x` is also
    // the software split's and a streamed page's priority scale; such a frame has no software pass.
    const View& cut_view = rt_chain ? views_[shadow_lod_view] : view;
    cull.lod = Vec4{cut_view.proj_scale, frame_lod_px * cut_view.quality.lod_scale, 1.0f, 1.0f};
    cull.coverage = coverage_address;
    cull.foliage_px = frame_foliage_px * cut_view.quality.lod_scale;
    cull.fade = frame_fade;
    cull.fade_turn = fade_turn;
    cull.raster = sward_cull_raster(settings.sw_px, raster_mode, ray_path && caster_instances);
    set_sward_caster_rungs(cull, caster_rungs_.address, caster_rung_count_);  // G274
    cull.cluster_count = cluster_count;
    cull.count_index = count_index;
    cull.cone_cull = settings.cone ? 1u : 0u;
    cull.clusters = scene.clusters.address;
    cull.lods = scene.lods.address;
    cull.visible = vf.run_address[0];
    cull.draw_args = scene.draw_args[0].address + vf.args_offset;
    cull.sw_visible = vf.run_address[2];
    cull.sw_args = scene.sw_args.address + vf.args_offset;
    // The way back from a pixel's pair to the entry this frame drew it as (gfx.md, "The tie rule"):
    // this view's table, and where each run the pass appends to starts in the whole list.
    cull.pair_entries = scene.pair_entries_address(v);
    cull.visible_base = vf.run_base[0];
    cull.sw_visible_base = vf.run_base[2];
    cull.instances = scene.instances.address;
    cull.meshes = scene.meshes.address;
    cull.instance_count = instance_count;
    cull.pair_count = pair_count;
    // A run holds what the frame's runs were sized for (W51-5); a full run counts its drops.
    cull.run_capacity = run_length;
    cull.run_drops = scene.visible.address + scene.run_drops_offset();
    scene.set_sway_lod(slot, cull);  // the cut is the calm one in a gale (R206)
    set_field_cut(cull, field_cut_ && resolved_.deform_pass, deform_table_address,
                  scene.flora_motion_address(), flora_table);  // the pairs dropped whole (G285)
    // A pair's instance in one load (W6), under `renderer.cull.pair_table`; 0 searches, as main.
    cull.pairs = cull_table ? scene.pair_table.address : 0;
    cull.terrain = terrain_table;
    // Geometry streaming: the drawing rule, and the feedback it writes. Null for a scene uploaded
    // whole, and the pass then runs exactly the instructions it always ran.
    cull.streaming = stream_params;
    cull.page_count = scene.page_count();
    cull.max_requests = scene.max_requests();
    if (vertex_indexed) {
      cull.vertex_draw = scene.vertex_headers.address + scene.vertex_header_offset(v, 0);
      cull.vertex_records = scene.vertex_records.address + scene.vertex_records_offset(v, 0);
      for (u32 run = 0; run < 2; ++run) {
        gfx::VertexExpandParams& e = expand_params[v][run];
        e = gfx::VertexExpandParams{};
        e.header = scene.vertex_headers.address + scene.vertex_header_offset(v, run);
        e.records = scene.vertex_records.address + scene.vertex_records_offset(v, run);
        e.indices = scene.vertex_indices.address + scene.vertex_indices_offset(v, run);
        e.clusters = scene.clusters.address;
        e.triangles = scene.triangles.address;
        e.count = scene.draw_args[run].address + vf.args_offset + u64{count_index} * sizeof(u32);
      }
    }
    f32 view_shell_m = 0.0f;  // the eye's shell this view was given, if any (R260's hand-off)
    // What the cone test rejects, kept for the shadows: this view's caster run, counted in this
    // view's software argument block (docs/subsystems/renderer.md, "Shadows").
    if (casters) {
      cull.casters = vf.run_address[gfx::k_caster_run];
      cull.caster_count = scene.sw_args.address + vf.args_offset;
      // The caster horizon: none farther from the eye than the shadows' distance (R94).
      // With the hybrid, none past the rays' reach (R102).
      cull.caster_horizon = resolved_.caster_horizon ? resolved_.caster_horizon_m : 0.0f;
      // And what its frustum rejects but a ray towards a shadowed light could still meet:
      // this view's caster volumes (caster_volume.h), fit from its own frustum, since every view's
      // cull run has its own planes.
      CasterVolume volumes[gfx::k_max_caster_volumes];
      u32 count = 0;
      if (settings.off_frustum_casters) {
        if (key_light_casts &&
            fit_directional_caster_volume(view.view_proj, key_light, settings.shadow_distance,
                                          sweep_bounds, volumes[count])) {
          ++count;
        }
        // A point or spot light of the array casts a traced shadow too, so its caster outside the
        // frustum is the same gap: its volume is the hull of the frustum and the light, within the
        // light's reach — none for a light inside the frustum, nor for one that casts no shadow
        // (R464). The array's directional light (the moon) is the key light's volume or casts no
        // off-frustum shadow. At most four, the block's room behind the key light's.
        for (u32 l = 0; l < lighting.light_count && count < gfx::k_max_caster_volumes; ++l) {
          const gfx::ResolveLight& light = lighting.lights[l];
          if (light.direction_type.w == gfx::k_light_directional) continue;
          if (!(light.color_intensity.w > 0.0f) || light.spot.z < 0.0f) continue;
          if (fit_point_caster_volume(view.view_proj, light.position_radius.xyz(),
                                      light.position_radius.w, caster_bounds, volumes[count])) {
            ++count;
          }
        }
      }
      // The water's mirrored frustum (R129), behind the lights' volumes: a block they fill leaves
      // the reflection what the frame's cut holds.
      if (water_mirror && count < gfx::k_max_caster_volumes &&
          fit_water_reflect_volume(view.view_proj, water_level, gfx::k_water_reflect_m,
                                   caster_bounds, volumes[count])) {
        ++count;
        ++stats_.water_reflect_views;
      }
      // What its refraction reaches under the water outside the frustum (S86), behind them all.
      if (water_submerged && count < gfx::k_max_caster_volumes) {
        const f32 spread_by_depth = k_water_refract_spread * (refract_level - refract_floor);
        const f32 spread_by_path = k_water_refract_path_spread * refract_path;
        if (fit_water_refract_volume(
                view.view_proj, refract_level, refract_floor,
                spread_by_depth < spread_by_path ? spread_by_depth : spread_by_path,
                gfx::k_water_reflect_m, caster_bounds, volumes[count])) {
          ++count;
          ++stats_.water_refract_views;
        }
      }
      // The geometry round the eye for the world-space cache's rays (R69 stage 4, eye_shell.h),
      // behind every other volume: a block the lights and the water fill leaves the cache what
      // the frame's cut holds, since a missing shadow is worse than a slower fill. Wherever the
      // cache is made, so in the resolve's debug modes too (which is how its test holds the direct
      // picture the same).
      // The smooth surfaces' reflections take the same volume (R71, surface_reflect.h): one shell,
      // the larger of the two radii, since a shell holds every smaller one.
      const f32 gi_shell_m = gi_cache_.buffer.valid() ? resolved_.gi_shell_m : 0.0f;
      const f32 shell_m = surface_shell_m > gi_shell_m ? surface_shell_m : gi_shell_m;
      if (shell_m > 0.0f && count < gfx::k_max_caster_volumes &&
          fit_eye_shell_volume(eye, shell_m, volumes[count])) {
        ++count;
        view_shell_m = shell_m;
        if (gi_shell_m > 0.0f) ++stats_.gi_shell_views;
        if (surface_shell_m > 0.0f) ++stats_.surface_reflect_views;
      }
      if (count > 0) set_caster_volumes(cull, std::span<const CasterVolume>(volumes, count));
    }
    if (occlusion) {
      // This view's own pyramid, at its own mip offsets into the shared buffer, and its own slice
      // of the drawn-last-frame flags: a cluster may be occluded in one view and visible in
      // another, so the two-pass state cannot be shared.
      cull.hiz = targets_.hiz.address;
      cull.prev_flags = scene.flags[prev_flags].address + u64{v} * pair_stride * sizeof(u32);
      cull.flags = scene.flags[cur_flags].address + u64{v} * pair_stride * sizeof(u32);
      cull.hiz_width = vf.width;
      cull.hiz_height = vf.height;
      cull.hiz_mips = target.hiz_mips;
      std::memcpy(cull.hiz_offsets, target.hiz_offsets, sizeof(cull.hiz_offsets));
      cull.pass = 1;
      cull.occluded_scale = occluded_k;  // pass 1 reads last frame's pyramid, pass 2 pass 1's
    } else if (hiz_lod) {
      // **The term's own Hi-Z** (R118): last frame's, built at the end of its visibility writes
      // (below, after the trace), read for the term alone — culling against it here would drop a
      // pair that moved into view since, and a pair hidden from the eye must still cast. In a frame
      // that builds acceleration structures every view reads the cut view's pyramid through its
      // projection, so one sphere has one hidden share in every view and the views' cuts stay one
      // cut ("One cut for every view", above). Nothing here reads `view_proj` but the Hi-Z tests.
      const u32 hv = rt_chain ? shadow_lod_view : v;
      const ViewTarget& lod_target = targets_.views[hv];
      cull.view_proj = views_[hv].view_proj;
      cull.hiz = targets_.hiz.address;
      cull.hiz_width = lod_target.width;
      cull.hiz_height = lod_target.height;
      cull.hiz_mips = lod_target.hiz_mips;
      std::memcpy(cull.hiz_offsets, lod_target.hiz_offsets, sizeof(cull.hiz_offsets));
      cull.hiz_flags = gfx::k_cull_hiz_lod_only;
      cull.occluded_scale = occluded_k;
    }
    cull.hiz_flags |= lod_occluded_bias_tunable() << gfx::k_cull_hiz_bias_shift;
    if (lod_occluded_foliage_only_tunable()) cull.hiz_flags |= gfx::k_cull_hiz_term_foliage;
    if (occluded_hist)
      cull.hidden_counts = params_[slot].address + hidden_offset + v * hidden_bytes;
    cull_instances_->fill(cull, v * 2);
    cull_blocks[v * 2] = cull;
    gfx::CullParams& cull_pass2 = cull_blocks[v * 2 + 1];
    cull_pass2 = cull;
    cull_pass2.pass = 2;
    cull_instances_->fill(cull_pass2, v * 2 + 1);
    cull_pass2.visible = vf.run_address[1];
    cull_pass2.visible_base = vf.run_base[1];
    cull_pass2.draw_args = scene.draw_args[1].address + vf.args_offset;
    if (vertex_indexed) {
      cull_pass2.vertex_draw = scene.vertex_headers.address + scene.vertex_header_offset(v, 1);
      cull_pass2.vertex_records = scene.vertex_records.address + scene.vertex_records_offset(v, 1);
    }

    // ---- the resolve's block ------------------------------------------------------------------
    gfx::ResolveParams resolve{};
    // `frame_lighting`'s sky, which is `k_sky` — one spelling, because the clear below writes it
    // too and the reference path tracer reads it as its background (04 §4.8, lighting.h).
    // It is also the stand-in's ambient sky (linear light, `ambient_radiance`), so an HDR target
    // keeps it as it is: there only the clear is the HDR-encoded colour (`stand_in_sky`), and the
    // empty pixel the shader discards keeps that.
    resolve.sky = lighting.sky;
    // Both raster paths clear the colour target to exactly this before they draw, so an empty
    // pixel is a fragment whose value is already in the target: the shader discards it instead.
    // With a sky no clear is the sky, and every uncovered pixel is written (sky_pixel).
    resolve.sky_is_clear = sky_on ? 0u : 1u;
    resolve.sky_params = sky_address;
    resolve.sky_view = v;
    // The output encode's dither and its codes (gfx/display.h, ADR-0052): the steps of the target
    // the pipelines draw into — 255 at 8 bits, 1023 at 10, none for a float target — so the picture
    // is quantized once, by the encode, at the depth the target holds, dithered or not.
    resolve.dither_steps = gfx::display_target_word(settings.dither, desc_.color_format);
    // The display the encode is for (E39): SDR, or an HDR encoding at the run's paper white and
    // peak (`display_levels`: the setting, the tunable, what the display reports, the default).
    if (desc_.display != gfx::DisplayEncoding::Sdr) {
      const DisplayLevels levels = display_levels(settings);
      resolve.display_encoding = static_cast<u32>(desc_.display);
      resolve.display_paper_white_nits = levels.paper_white_nits;
      resolve.display_peak_nits = levels.peak_nits;
    }
    // Into the frame passes' linear image: the exposed radiance with no curve and no dither, which
    // the encode after the passes quantizes once (frame_pass.h).
    if (frame_passes_on) {
      resolve.display_encoding = static_cast<u32>(gfx::DisplayEncoding::Linear);
      resolve.dither_steps = 0;
    }
    // Skip the visibility read for a 32 x 32 tile with nothing in it. The mask is exact **only**
    // when the last write to the visibility buffer happened before the last Hi-Z build, and that
    // is exactly when two-pass occlusion culling is on: `resolve_settings` allows it only under
    // `--raster hw` and `--raster vertex`, which are the two modes with no software-raster pass
    // and no ray trace after the Hi-Z. Add a pass that writes the buffer after `add_hiz(1)` and
    // this must go off with it.
    if (occlusion) {
      resolve.coverage = targets_.hiz.address + u64{target.coverage_offset} * 4;
      resolve.coverage_pitch = target.coverage_pitch;
    }
    // The deformed shading normals the chain wrote beside the positions. Null for a scene with no
    // morph channels, and the resolve then reads the rest attribute stream exactly as it did.
    resolve.normal_pool = scene.frame_normal_pool_address();
    resolve.sun = lighting.sun;
    // The water's clock (water.slang, `ResolveParams::water_time_s`): the world clock (clocks.h),
    // which the waves move on whatever the day's length, wrapped by `water_clock` so a long
    // session's phase never jumps. The sun's glitter on them is the sun's place at the sky's hour.
    resolve.water_time_s = gfx::water_clock(frame.world_time_s);
    // The open sea past its body's outline (water.md, "To the horizon"), which only the water
    // modules read.
    resolve.water_open_instance = scene.water_open_instance();
    resolve.water_open_material = scene.water_open_material();
    resolve.water_shores = scene.water_shores_address();
    resolve.water_shore_count = scene.water_shore_count();
    resolve.water_live = scene.water_live_grid_address(place, 0);  // R273: this place's grids
    resolve.water_live_count = resolve.water_live != 0 ? scene.water_live_count() : 0u;
    resolve.water_live_flags = scene.water_live_relief() ? gfx::k_water_live_relief : 0u;
    eye_water_resolve(frame.eye_water, frame.camera.position.y, resolve);  // W370 (water_eye.h)
    resolve.water_ground_mesh = scene.water_ground_mesh();  // W369: the refraction's ground
    // The tide's phase (S94; water.md, "The shore").
    resolve.water_tide_phase = gfx::water_tide_phase(frame.world_time_s);
    // The resolve's split (R115; renderer.md, "Where the resolve's time goes"): 0, the picture,
    // unless `renderer.resolve.stop_after` measures a stage.
    resolve.resolve_stop = resolve_stop_word(frame.frame_index);  // and R316's sweep above it
    // The ground below the hemisphere's horizon: the scene's, shared with the reference like the
    // sun and the sky, so its escaped rays see the ground this term stands for.
    resolve.ground = lighting.ground;
    resolve.camera = Vec4{eye, 0.0f};
    resolve.eye = gpu_eye;
    resolve.view_proj = view.view_proj;
    resolve.visibility = vf.vis_address;
    resolve.clusters = scene.clusters.address;
    resolve.mesh = scene.meshes.address;
    resolve.instances = scene.instances.address;
    resolve.visible = settings.cull ? scene.visible.address : 0;
    resolve.hit_entries = scene.hit_entries.address;
    // A pixel's id is the scene's pair: the scene's pair table decodes it, and this view's
    // pair-to-entry table says which entry the frame drew it as, which only a deformed instance's
    // pool block needs. Without culling the list is null and the pair is the entry.
    resolve.pairs = scene.pair_table.address;
    resolve.pair_entries = settings.cull ? scene.pair_entries_address(v) : 0;
    // The shadow rays' share of the cross-fade: this view's table (alpha_mask.slang).
    resolve.fade = frame_fade > 0.0f && scene.has_masked() ? scene.fade_address(v) : 0u;
    resolve.fade_meshes = scene.meshes.address;
    resolve.triangles = scene.triangles.address;
    resolve.materials = scene.materials.address;
    resolve.cluster_materials = scene.cluster_materials.address;
    resolve.attributes = scene.attributes.address;
    resolve.extra = scene.extra.address;
    resolve.extra_vertices = scene.extra_vertices;
    resolve.width = vf.width;
    resolve.height = vf.height;
    resolve.mode = frame.view_mode == ~u32{0} ? settings.view_mode : frame.view_mode;
    resolve.lights = lights_address;
    resolve.light_count = lighting.light_count;
    resolve.light_grid = lights_grid;
    // Where this view's picture goes in the target, and — for a Panini view — the map from an
    // output pixel back into the wider rectilinear source the rasterizers filled.
    resolve.view_x = view.rect.x;
    resolve.view_y = view.rect.y;
    resolve.out_width = view.rect.width;
    resolve.out_height = view.rect.height;
    if (views_.resample()) {
      resolve.panini_d = views_.panini_d();
      resolve.panini_x = views_.panini_half_width();
      resolve.source_x = views_.source_half_width();
    }
    // Shadows: every light traces against this frame's top-level structure, which holds the same
    // visible list the rasterizer drew from, so a shadow can only come from geometry the picture
    // has. The offset a ray leaves its surface by is `FrameLighting::shadow_bias` plus
    // `shadow_bias_steps` of the surface's own grid, shared with the reference for the same reason
    // the lights are.
    resolve.scene = shadows ? scene.tlas_slot() : gfx::k_no_scene;
    resolve.shadow_flags = traced_shadow_flags(shadows);
    // A masked caster is built non-opaque, so the shadow rays test masks (renderer.md,
    // "Alpha-tested geometry").
    // `renderer.shadow.opaque_rays` (measurement only) leaves the masks out and every caster solid.
    // The rule is the tunables', or under `renderer.shadow.sweep` one of the measurement's fixed
    // rules for this frame (R115 stage 2; `shadow_ray_rule`).
    const ShadowRayRule rule = shadow_ray_rule(frame.frame_index, resolved_.shadow_opaque_coverage);
    if (shadows && scene.has_masked() && !rule.opaque)
      resolve.shadow_flags |= gfx::k_shadow_alpha_masks;
    // The shadow rays' two-state micromaps (R120 stage 3; renderer.md, "Opacity micromaps"):
    // only where the scene baked them, so a device without the extension never sees the flag.
    if ((resolve.shadow_flags & gfx::k_shadow_alpha_masks) != 0 && resolved_.micromap_2state &&
        scene.micromap_tables_address() != 0)
      resolve.shadow_flags |= gfx::k_shadow_micromap_2state;
    if ((resolve.shadow_flags & gfx::k_shadow_alpha_masks) != 0 &&
        scene.shadow_coverage_clusters() > 0) {
      // **The opaque shadow proxy** (R109; renderer.md, "The opaque shadow proxy"): a masked
      // cluster whose baked coverage is at or above the threshold is solid to the rays without its
      // mask. The sweep bakes the table for its proxy rules, so a threshold of 0 hands none over.
      if (rule.opaque_coverage > 0.0f) {
        resolve.shadow_coverage = scene.shadow_coverage.address;
        resolve.shadow_coverage_count = scene.shadow_coverage_clusters();
        const u32 byte = static_cast<u32>(std::ceil(rule.opaque_coverage * 255.0f));
        resolve.shadow_opaque_coverage = byte < 1u ? 1u : (byte > 255u ? 255u : byte);
      }
    }
    // The stop word's counting bit (R115 stage 2): the sun ray's candidates and masks, as codes.
    if (rule.count) resolve.resolve_stop |= gfx::k_resolve_count_rays;
    // ---- R139: the sun's casters solid by region and by distance (renderer.md, "The sun's masks
    // by region and by distance"). Only where the masks are tested: the far rule's distance is
    // this view's, from its pixels per radian, so a pixel past it covers `far_factor` of the
    // sun's penumbrae under the canopy. The sides are R126's columns where its half pass has any
    // (`half_sides`), so the two regions coincide to the column, and otherwise the sides' own
    // share, a surround's outer thirds on any frame (`gfx::k_sun_solid_sides_share`) — so the rule
    // does not depend on whether another tunable is on. The sides' distance is in metres as set.
    // Either off sets no bit.
    if ((resolve.shadow_flags & gfx::k_shadow_alpha_masks) != 0) {
      const SunRegionRule region = sun_region_rule(frame.frame_index);
      const f32 far_m =
          gfx::sun_solid_distance(region.far_factor, region.canopy_m, views_[v].proj_scale);
      if (far_m > 0.0f) {
        resolve.shadow_flags |= gfx::k_shadow_sun_solid_far;
        resolve.sun_solid_distance = far_m;
      }
      if (region.side_m >= 0.0f) {
        const f32 share = half_sides > 0.0f ? half_sides : gfx::k_sun_solid_sides_share;
        const gfx::HalfRateWindow sides = gfx::half_rate_window(
            share, false, width_, views_[v].rect.x, views_[v].rect.width, targets_.views[v].width);
        if (sides.columns > 0) {
          resolve.shadow_flags |= gfx::k_shadow_sun_solid_sides;
          resolve.sun_solid_side_distance = region.side_m;
          resolve.sun_solid_x0 = sides.x0;
          resolve.sun_solid_x1 = sides.x1;
        }
      }
    }
    resolve.shadow_bias = lighting.shadow_bias;
    resolve.shadow_bias_steps = lighting.shadow_bias_steps;
    // A light too faint to test (R115), read only while lights' shadows are traced; 0: every light.
    resolve.light_tolerance = shadow_light_tolerance_tunable();
    set_light_cap(resolve, light_cap_word, settings.cull, scene);  // R213
    set_sward_light(resolve, scene, canopy_areas_.address, ray_path);
    fill_sun_disc(resolve, frame, v, sample_x, sample_y);  // R455 (off): 0, the disc's middle
    resolve.water_white_tier = water_white_tier_tunable();  // W139
    if (resolved_.hybrid) {
      // **Rays near, maps far** (R102): every light is traced as above within the ray distance of
      // this view's eye, and past it plus the band the maps answer for the light they follow and
      // every other light is lit, as under the maps alone (renderer.md, "Rays near, maps far").
      resolve.shadow_flags |= gfx::k_shadow_cascades | gfx::k_shadow_hybrid;
      resolve.shadow_maps = shadow_maps_address;
      resolve.shadow_ray_distance = settings.shadow_ray_distance_m;
      resolve.shadow_ray_band = settings.shadow_ray_band_m;
    } else if (csm) {
      // Or the sun's cascaded maps: the same query, filtered out of the atlas, and the sun alone.
      // On a sky's night the maps are the moon's, a light of the array, which the query then asks.
      // So are the lamps, where any has a map of its own (R461).
      resolve.shadow_flags = mapped_shadow_flags(frame_sky_.moon_key || lamp_maps_.count != 0);
      resolve.shadow_maps = shadow_maps_address;
    }
    // The water's reflection rays (R129; water_reflect.slang), and the rate their hits' shadow
    // rays are traced at. Only the ray-traced water modules read the bits.
    if (water_reflect && resolve.scene != gfx::k_no_scene)
      resolve.shadow_flags |=
          gfx::k_shadow_water_reflect | water_reflect_shadow_flags(frame.frame_index);
    // A smooth surface's reflection rays (R71; surface_reflect.slang).
    if (resolve.scene != gfx::k_no_scene) resolve.shadow_flags |= surface_reflect_bits;
    // R260: past the shell this view was given (none: from the pane), the far field.
    if (reflect_far_on && resolve.scene != gfx::k_no_scene)
      set_reflect_far(resolve, scene.reflect_far(), view_shell_m);
    // And a pane's through rays (R235; surface_reflect.slang, `surface_through`).
    if (resolve.scene != gfx::k_no_scene) resolve.shadow_flags |= surface_transmit_bits;
    // And the volume tier's refraction rays (S86; water_refract.slang).
    if (water_refract && resolve.scene != gfx::k_no_scene)
      resolve.shadow_flags |= gfx::k_shadow_water_refract;
    // The wet ground's film (S99; water.md, "The shore") and its banks, unless a measurement turned
    // one off this frame.
    resolve.shadow_flags |= wet_ground_flags(frame.frame_index);
    // And no wet class, under the split's own measurement switch (R151; resolve_class.slang).
    if (resolve_class_measure_tunables().wet_plain)
      resolve.shadow_flags |= gfx::k_shadow_wet_class_off;
    if (slot < slot_water_.size()) {
      slot_water_[slot] =
          SlotWater{stats_.water_reflect, stats_.water_reflect_views, stats_.water_reflect_level_m,
                    stats_.water_refract, stats_.water_refract_views, stats_.water_refract_floor_m};
    }
    resolve.ground_detail = ground_detail_address;
    // The scene grid's UV frame, which a world tile's material lookup places the tile's corner in
    // (its UVs are from the corner; `terrain_uv_frame` keeps the numbers inside 32 bits).
    resolve.terrain_uv_x0_mm = static_cast<i32>(scene.terrain_uv().x0_mm);
    resolve.terrain_uv_z0_mm = static_cast<i32>(scene.terrain_uv().z0_mm);
    resolve.terrain_uv_per_mm =
        static_cast<f32>(1.0 / static_cast<f64>(scene.terrain_uv().size_mm));
    // A shading rate by region (R126): this view's full-rate columns and its blocks' answers, which
    // the half pass writes from this same block before the resolve reads them.
    if (half_on && half_windows[v].columns > 0) {
      resolve.half_sun = targets_.half.address + target.half_offset * sizeof(u32);
      resolve.half_x0 = half_windows[v].x0;
      resolve.half_x1 = half_windows[v].x1;
    }
    if (sun_on || water_reflect_on) {
      resolve.half_sun = targets_.half.address + target.half_offset * sizeof(u32);  // R283, R380
      // R288: a view the half pass leaves at full rate names every column full rate, so neither
      // the sun pass nor the resolve reads a block of it (`half_sun_answer`).
      if (!half_on || half_windows[v].columns == 0) {
        resolve.half_x0 = 0;
        resolve.half_x1 = target.width;
      }
    }
    // The world-space cache (R69): what its passes and the ambient (`scene_ambient`) read here.
    if (gi_on) {
      resolve.gi_cells = gi_cache_.address;
      resolve.gi_flags = gi_flags;
      resolve.gi_frame = gi_first_frame;  // the frame's first step's; step s is this plus s
      resolve.gi_count = gi_count_;
      resolve.gi_stride = gi_stride;
      resolve.gi_cell_scale = resolved_.gi_cell_scale;
      resolve.gi_rays = resolved_.gi_rays_per_frame;
      // Stage 4's samples round the eye, and what every view's take out of the young half.
      resolve.gi_shell_rays = gi_shell_rays;
      resolve.gi_shell_columns = gi_shell_columns;
      resolve.gi_shell_cost = static_cast<u32>(gfx::gi_shell_ray_cost(gi_shell_rays) * views);
      resolve.gi_shell_word =
          gfx::gi_shell_word(resolved_.gi_shell_clip ? resolved_.gi_shell_m : 0.0f,
                             resolved_.gi_shell_refresh, resolved_.gi_shell_first) |
          (resolved_.gi_guide ? gfx::k_gi_guide : 0u);
      resolve.gi_crowns = gi_crowns_.address;
      resolve.gi_crown_count = gi_crown_count_;
      if ((gi_flags & gfx::k_gi_read) != 0u && foliage_backlit_tier_tunable() == 0u)
        resolve.shadow_flags |= gfx::k_shadow_foliage_backlit_estimate;  // R177's low tier
    }
    drop_unreaching_sun(resolve, sky_, frame_sky_, scene, frame.camera.position.y);  // R450
    std::memcpy(resolve_bytes + sizeof(gfx::ResolveParams) * v, &resolve, sizeof(resolve));

    // ---- the deformed-vertex pool, one block per run ------------------------------------------
    // The pass reads that run's count word out of the cull's own arguments and dispatches one
    // group per visible cluster from a copy of it, so the pool pass costs the cut and nothing
    // else. Two views that both draw a cluster get a block each, written with the same value.
    for (u32 run = 0; run < k_visible_runs; ++run) {
      gfx::DeformParams& d = deform_params[v][run];
      d = gfx::DeformParams{};
      d.clusters = scene.clusters.address;
      d.instances = scene.instances.address;
      d.meshes = scene.meshes.address;
      d.attributes = scene.attributes.address;
      d.visible = vf.run_address[run];
      d.visible_count =
          run == 2 ? scene.sw_args.address + vf.args_offset
                   : scene.draw_args[run].address + vf.args_offset + u64{count_index} * sizeof(u32);
      d.pool = scene.deform_pool.address;
      // This frame's table for a skinned scene, the static one otherwise; the two differ only in
      // `joints`/`joint_count`, which nothing but this pass reads.
      d.deform = deform_table_address;
      d.slots = scene.deform_slots.address;
      d.morph = scene.morph_params_address();
      d.normal_pool = scene.frame_normal_pool_address();
      d.time = deform_time;
      d.amplitude = settings.deform_amplitude;
      d.max_entries = run_length;
      d.visible_offset = vf.run_base[run];
      d.terrain = terrain_table;
      d.motion = scene.flora_motion_address();
      d.flora = flora_table;
    }

    if (ray_path) {
      gfx::RayVisibilityParams ray{};
      ray.view_proj = view.view_proj;
      ray.clip_to_ray = view.clip_to_ray;
      ray.camera = Vec4{eye, 0.0f};
      ray.output = vf.vis_address;
      ray.instance_base = 0;  // a CLAS record's base geometry index is the visible entry
      ray.width = vf.width;
      ray.height = vf.height;
      ray.scene = scene.tlas_slot();
      // The id the pass writes is the entry's pair (gfx.md, "The tie rule"), and its second look
      // at a tied distance leaves the shadow casters' run out.
      ray.visible = scene.visible.address;
      ray.hit_entries = scene.hit_entries.address;
      ray.instances = scene.instances.address;
      ray.meshes = scene.meshes.address;
      ray.clusters = scene.clusters.address;
      ray.triangles = scene.triangles.address;
      ray.masks = mask_tables;  // zero without a masked material: the culled query it always took
      if (frame_fade > 0.0f && scene.has_masked()) ray.masks.fade = scene.fade_address(v);
      ray.caster_base = casters ? scene.visible_base(0, gfx::k_caster_run) : ~u32{0};
      ray.flags = resolved_.trace_tie_scan ? 0u : gfx::k_ray_visibility_no_tie_scan;  // R293
      set_tie_count(ray, slot, v);                                                    // R298
      vf.ray_address = ray_params_[slot].address + sizeof(gfx::RayVisibilityParams) * v;
      std::memcpy(static_cast<u8*>(ray_params_[slot].mapped) + sizeof(gfx::RayVisibilityParams) * v,
                  &ray, sizeof(ray));
    }
  }

  // The motion pass's blocks and its moved table, in this slot's buffers (motion_pass.h).
  if (motion_ != nullptr) {
    MotionPass::Frame mf;
    mf.slot = slot;
    mf.eye = frame.camera.position;
    mf.gpu_eye = gpu_eye;
    mf.visibility = targets_.vis.address;
    for (u32 v = 0; v < views; ++v) {
      mf.vis_offset[v] = targets_.views[v].vis_offset;
      mf.pair_entries[v] = settings.cull ? scene.pair_entries_address(v) : 0;
    }
    mf.pairs = scene.pair_table.address;
    mf.visible = scene.visible.address;
    mf.instances = scene.instances.address;
    mf.meshes = scene.meshes.address;
    mf.clusters = scene.clusters.address;
    mf.triangles = scene.triangles.address;
    mf.instance_count = instance_count;
    mf.deform_table = deform_table_address;
    mf.deform_time = deform_time;
    mf.flora = flora_table;
    // Not every table write: a frame whose only change was a move keeps last frame's names and
    // inputs readable (R194; GpuScene::TableUpdate::layout).
    mf.tables_changed =
        write_tables && tables_.layout && (tables_.whole || !resolved_.accumulation_layout_follow);
    if (write_tables && !tables_.whole) mf.fresh = tables_.fresh;  // R194 leg 2
    motion_->prepare(mf, views_, scene, places_);
  }
  write_glossy_frames(resolves_[slot],
                      resolve_slot_bytes(views, resolved_.lamp_maps, decals_.room(),
                                         lamp_pictures_),
                      views_, resolved_, motion_, frame_passes_on ? accumulation_ : nullptr, scene,
                      frame.frame_index);  // R456
  count_block_writes(transfer, views, ray_path, csm, cascades_.count + lamp_maps_.count, sky_on,
                     ground_detail_address != 0);

  // ---- the shadow cascades' cull blocks, draws, index expansions and pool passes ---------------
  //
  // One cull block per cascade behind the views' pairs: the cascade's planes, the camera's LOD, no
  // normal cones (a caster's facing to the camera says nothing about the light), no occlusion
  // (there is no Hi-Z from the light) and no pair-to-entry table (the resolve decodes the picture's
  // pairs, never a cascade's). Everything goes to the hardware run, which the cascade's own draw
  // reads. **A lamp's map is one more turn of the loop** (R461): its view for the cascade's, its
  // tile for the cascade's, the camera's cut, and the caster policy of the nearest cascade.
  const u32 cascades_drawn = csm ? cascades_.count : 0u;
  const u32 runs_drawn = csm ? cascades_drawn + lamp_maps_.count : 0u;
  slot_cascades_[slot] = cascades_drawn;
  gfx::ClusterDrawParams shadow_draws[k_max_shadow_runs];
  gfx::VertexExpandParams shadow_expand[k_max_shadow_runs];
  gfx::DeformParams shadow_deform[k_max_shadow_runs];
  gfx::DeformAllocParams shadow_alloc{};
  const u32 shadow_map = settings.shadow_map;
  for (u32 c = 0; c < runs_drawn; ++c) {
    const gfx::ShadowCascade cascade = shadow_run_view(cascades_, lamp_maps_, c);
    const View& lod_view = views_[shadow_lod_view];
    const u32 base = scene.cascade_base(c);
    const u64 run_address = scene.visible.address + u64{base} * 2 * sizeof(u32);
    const u64 args_address = scene.shadow_args.address + scene.shadow_args_offset(c);
    gfx::CullParams cull{};
    gfx::set_frustum(cull, frustum_from_view_proj(cascade.view_proj));
    cull.view_proj = cascade.view_proj;
    cull.camera = Vec4{eye, znear};
    cull.eye = gpu_eye;
    cull.handoff_tick = scene.handoff_tick();  // the hand-off's clock (G136)
    // The mask tables right after the eye, which the rasterizers read through it.
    if (scene.has_masked()) {
      cull.eye.masks = 1;
      cull.masks = mask_tables;
      if (frame_fade > 0.0f) cull.masks.fade = scene.fade_address(scene.fade_cascade_block());
    }
    cull.lod = Vec4{lod_view.proj_scale,
                    frame_lod_px * lod_view.quality.lod_scale * settings.shadow_lod_scale, 1.0f,
                    settings.shadow_frustum ? 1.0f : 0.0f};
    cull.coverage = coverage_address;
    cull.foliage_px = frame_foliage_px * lod_view.quality.lod_scale * settings.shadow_lod_scale;
    cull.fade = frame_fade;
    cull.fade_turn = fade_turn;
    if (resolved_.shadow_texel_lod) {
      // **The cascade's own texels** (R103; renderer.md, "Cascaded shadow maps"): a transition the
      // camera's test refuses is still acceptable here when its world error is at most
      // `shadow_texel_error` texels of this cascade (its coverage error at most
      // `shadow_texel_cover` texels), so the cascade draws the coarser of the picture's cut and its
      // texels', never a finer one than the picture.
      const f32 texel_m = cascade.texel_world * settings.shadow_lod_scale;
      cull.cascade_error_m = texel_m * resolved_.shadow_texel_error;
      cull.cascade_cover_m = texel_m * resolved_.shadow_texel_cover;
      // Except a mesh that faces the sky everywhere (S105), which takes the camera's cut.
      cull.sky_facing = sky_facing_.address;
      cull.sky_facing_count = sky_facing_count_;
      // The cascades' fade table is one per pair for all of them (`fade_cascade_block`), which
      // holds while every cascade takes the camera's cut. Cut by its own texels each cascade has
      // its own transitions, and the last cull would overwrite the others' splits; so a cascade
      // switches a transition at once. The picture's own fade is untouched.
      cull.fade = 0.0f;
      cull.masks.fade = 0;
    }
    cull.raster = Vec4{settings.sw_px, gfx::k_raster_hardware, 0.0f, 0.0f};
    cull.cluster_count = cluster_count;
    cull.count_index = count_index;
    cull.cone_cull = 0;
    // The caster policy's nearest cascades (renderer.md, "The caster policy").
    cull.cascade = c < cascades_drawn ? c + 1 : 1u;
    if (c < cascades_drawn)  // the volumes are swept towards the key light, never a lamp
      set_cascade_caster_volumes(views_, settings, scene.has_water(), key_light, sweep_bounds,
                                 cascade.texel_world, cull);  // only what can shadow a pixel (R49)
    cull.clusters = scene.clusters.address;
    cull.lods = scene.lods.address;
    cull.visible = run_address;
    cull.draw_args = args_address;
    cull.sw_visible = run_address;  // never appended to: the raster mode is hardware
    cull.sw_args = args_address;
    cull.visible_base = base;
    cull.sw_visible_base = base;
    cull.instances = scene.instances.address;
    cull.meshes = scene.meshes.address;
    cull.instance_count = instance_count;
    cull.pair_count = pair_count;
    cull.run_capacity = run_length;  // W51-5, as the camera's runs, counted apart
    cull.run_drops = scene.visible.address + scene.run_drops_offset() + sizeof(u32);
    scene.set_sway_lod(slot, cull);  // the camera's cut, so the camera's caps (R206)
    cull.pairs = cull_table ? scene.pair_table.address : 0;  // W6, as the camera's runs
    cull.terrain = terrain_table;
    cull.streaming = stream_params;
    cull.page_count = scene.page_count();
    cull.max_requests = scene.max_requests();
    if (vertex_indexed) {
      cull.vertex_draw = scene.vertex_headers.address + scene.shadow_vertex_header_offset(c);
      cull.vertex_records = scene.vertex_records.address + scene.shadow_vertex_records_offset(c);
      gfx::VertexExpandParams& e = shadow_expand[c];
      e = gfx::VertexExpandParams{};
      e.header = cull.vertex_draw;
      e.records = cull.vertex_records;
      e.indices = scene.vertex_indices.address + scene.shadow_vertex_indices_offset(c);
      e.clusters = scene.clusters.address;
      e.triangles = scene.triangles.address;
      e.count = cull.draw_args + u64{count_index} * sizeof(u32);
    }
    cull_instances_->fill(cull, views * 2 + c);
    cull_blocks[views * 2 + c] = cull;

    gfx::ClusterDrawParams& draw = shadow_draws[c];
    draw = gfx::ClusterDrawParams{};
    draw.view_proj = cascade.view_proj;
    draw.clusters = scene.clusters.address;
    draw.mesh = scene.meshes.address;
    draw.instances = scene.instances.address;
    draw.triangles = scene.triangles.address;
    draw.eye = params_[slot].address + sizeof(gfx::CullParams) * (views * 2 + c) +
               gfx::k_cull_params_eye_offset;
    draw.visible = vertex_indexed ? cull.vertex_records : run_address;
    draw.visible_offset = base;
    draw.visibility = 0;  // depth only: no fragment stage reads it
    const u32 tile_side = shadow_run_tile(cascades_, lamp_maps_, shadow_map, c).side;
    draw.extent = gfx::draw_extent(tile_side, tile_side);

    if (resolved_.deform_pass) {
      gfx::DeformParams& d = shadow_deform[c];
      d = deform_params[0][0];
      d.visible = run_address;
      d.visible_count = args_address + u64{count_index} * sizeof(u32);
      d.visible_offset = base;
    }
  }
  if (resolved_.deform_pass && runs_drawn > 0) {
    // The cascades' runs, in one dispatch after the camera's three have been allocated, carrying
    // the frame's cursor on: every cascade entry of a deformed instance gets its own block.
    shadow_alloc.clusters = scene.clusters.address;
    shadow_alloc.instances = scene.instances.address;
    shadow_alloc.visible = scene.visible.address;
    shadow_alloc.visible_counts = scene.shadow_args.address + u64{count_index} * sizeof(u32);
    shadow_alloc.slots = scene.deform_slots.address;
    shadow_alloc.alloc = scene.deform_alloc.address;
    shadow_alloc.pool_vertices = scene.deform_pool_vertices();
    shadow_alloc.pair_count = run_length;
    shadow_alloc.views = runs_drawn;
    shadow_alloc.first_entry = scene.cascade_base(0);
    shadow_alloc.reset = 0;
    // **The cascades at rest** (renderer.md, "The caster policy"): a species whose policy says so
    // always, and with `renderer.flora.rest_pose_cascades_m` every deformed instance past it, cast
    // from the grid and take no pool block for it.
    shadow_alloc.rest_beyond_m = flora_rest_pose_cascades_m_tunable();
    // **Far casters at rest, per cascade** (R103; renderer.md, "Cascaded shadow maps"): past the
    // nearest cascade, a deformed instance whose reach from its rest pose is under
    // `renderer.shadow.rest_texels` of the cascade's texels draws its rest pose there, since the
    // pose it leaves out would move its shadow by less than a texel. Never a terrain level, whose
    // rest heights are not its field (`deform_alloc.slang`).
    const f32 rest_texels = shadow_rest_texels_tunable();
    for (u32 c = 1; c < cascades_drawn && c < gfx::k_max_shadow_cascades; ++c)
      shadow_alloc.rest_padding_m[c] = cascades_.cascades[c].texel_world * rest_texels;
    shadow_alloc.eye = params_[slot].address + sizeof(gfx::CullParams) * (views * 2) +
                       gfx::k_cull_params_eye_offset;
    shadow_alloc.blocks = scene.deform_blocks.address;
    shadow_alloc.groups = gfx::deform_alloc_group_count(runs_drawn, run_length);
    shadow_alloc.field = field_block;
    if (dense)
      shadow_alloc.dense =
          dense_list(scene, shadow_deform[0], k_visible_runs, shadow_alloc.first_entry,
                     runs_drawn * run_length, dense_params[k_visible_runs]);
  }

  // ---- the pool's allocator, one block per run ------------------------------------------------
  //
  // The budget is the *frame's*, so the runs share one cursor: run 0 resets it and the later runs
  // carry it forward across the barriers the render graph already puts between them. Each block
  // covers every view of its run in the allocator's three passes (R104: the tiles' scans, the
  // tiles' cursors in one workgroup, the blocks), which keep the cursor advancing by what was
  // actually placed rather than by what was asked for. While the cut fits the
  // budget the order the blocks come out in does not reach the picture — every entry reads its
  // own block — and a capture is byte-identical; past the budget it does, and it is the cull
  // pass's atomics, so it is not reproducible (`deform_alloc.slang` says so at length).
  if (resolved_.deform_pass) {
    for (u32 run = 0; run < k_visible_runs; ++run) {
      gfx::DeformAllocParams& a = alloc_params[run];
      a = gfx::DeformAllocParams{};
      a.clusters = scene.clusters.address;
      a.instances = scene.instances.address;
      a.visible = scene.visible.address;
      a.visible_counts = run == 2 ? scene.sw_args.address
                                  : scene.draw_args[run].address + u64{count_index} * sizeof(u32);
      a.slots = scene.deform_slots.address;
      a.alloc = scene.deform_alloc.address;
      a.pool_vertices = scene.deform_pool_vertices();
      a.pair_count = run_length;
      a.views = views;
      a.first_entry = scene.visible_base(0, run);
      a.reset = run == 0 ? 1u : 0u;
      a.blocks = scene.deform_blocks.address;
      a.groups = gfx::deform_alloc_group_count(views, run_length);
      a.field = field_block;
      if (dense)
        a.dense = dense_list(scene, deform_params[0][run], run, a.first_entry, views * run_length,
                             dense_params[run]);
    }
  }

  // The records pass turns this frame's visible list into CLAS build records and the builds
  // follow on the GPU. The ray path then traces the picture against them; a raster mode with
  // shadows on runs the same chain and the resolve traces the lights against them. With more than
  // one view the geometry is the **union** of the views' cuts: the visible list is run-major, so
  // every view's first run is one contiguous range at the front and one dispatch covers them all.
  gfx::ClusterRecordParams record_params{};
  gfx::ClusterKeepTables keep_block{};  // written into the scene's keep block every frame (R174)
  gfx::TlasReferenceParams tlas_references{};  // the BLAS addresses into the top-level records
  // **The cache, on this frame** (renderer.md, "The resident cluster structure cache"; R106): only
  // when the scene has an instance it serves. Without one — every instance deformed, untraced or a
  // static form — the frame records none of its passes and the records chain's plain variants, the
  // chain as it was before the cache, and the cache's tables and slots wait for an instance that
  // needs them.
  // A field instance past its rest distance is one too (R152), which only the frame's eye says.
  const bool rt_cache = rt_chain && scene.rt_cache() &&
                        (scene.rt_cache_instances() > 0 ||
                         (field_block != 0 && scene.flora_stats().field_instances > 0));
  rt_cache_recording_ = rt_cache;
  if (rt_chain) {
    tlas_references.addresses = scene.blas_set.addresses.address;
    tlas_references.records = scene.rt_instances.address;
    tlas_references.count = instance_count;
    // And each record's transform, from the instance's cell and this frame's eye (ADR-0053).
    tlas_references.instances = scene.instances.address;
    tlas_references.eye = gpu_eye;
    sward_casters(tlas_references, ray_path && caster_instances);  // G249 (d), G268's cut, G269's
    // A rigid form's instance takes its mesh's structure, built once (renderer.md, "Static
    // structures for rigid forms"): one u64 per mesh, 0 for a mesh with none.
    tlas_references.static_addresses = scene.static_addresses();
    // The bottom-level build is over the instances that reference anything (R143; renderer.md,
    // "The bottom-level build is over what the frame drew"): the ranges' records, compacted.
    tlas_references.blas_records = scene.blas_records.address;
    tlas_references.blas_dense = scene.blas_dense.address;
    tlas_references.blas_slots = scene.blas_slots.address;
    tlas_references.blas_count =
        scene.record_count.address + u64{gfx::k_cluster_record_count_blas} * sizeof(u32);
    record_params.clusters = scene.clusters.address;
    record_params.vertices = scene.vertices.address;
    record_params.indices8 = scene.indices8.address;
    record_params.instances = scene.instances.address;
    record_params.meshes = scene.meshes.address;
    record_params.visible = scene.visible.address;
    // Where the cull pass counted each view's survivors: the mesh path's group count is the first
    // word of the view's indirect block, the vertex path's instance count the second, and the
    // views' blocks are `k_draw_args_bytes` apart.
    record_params.visible_count = scene.draw_args[0].address + u64{count_index} * sizeof(u32);
    record_params.slots = scene.slots.address;
    record_params.instance_counts = scene.instance_counts.address;
    // The shadow casters' count words, in the software argument blocks the cull pass counted them
    // in; the runs themselves are `gfx::k_caster_run` of every view, where the shader looks.
    record_params.caster_count = casters ? scene.sw_args.address : 0;
    record_params.records = scene.records.address;
    record_params.hit_entries = scene.hit_entries.address;
    record_params.record_count = scene.record_count.address;
    record_params.blas_records = scene.blas_records.address;
    record_params.clas_addresses = scene.clas_set.addresses.address;
    record_params.instance_count = instance_count;
    record_params.pair_count = pair_stride;
    record_params.run_length = run_length;  // its runs; the slots stay by the stride (W51-5)
    // A template is built once, opaque, and an instantiation cannot clear the flag, so a scene with
    // an
    // alpha-tested material builds records (renderer.md, "Alpha-tested geometry"), as one with
    // shadow casters does.
    //
    // **The caster policy's untraced instances** (renderer.md, "The caster policy"; R110): kept
    // out of the records where the picture is rasterized, and built from their drawn entries where
    // the structures are what camera rays see — the ray path, and the reference renderer's frame
    // (`rt_complete`), whose path tracer's first ray is a camera ray. No light's ray meets them in
    // either: their top-level masks have no caster bit (`tlas_references`).
    // R226: unless this frame's rasterizer draws them over the trace (`drawn_only`, below).
    const bool untraced_drawn = (ray_path && !drawn_only) || frame.rt_complete;
    // **Past the capacity a traced picture keeps its drawn structures before any caster** (R143;
    // renderer.md, "What a frame past its capacity keeps"): there a dropped drawn instance is a
    // hole in the picture, and a dropped caster the far side of a shadow.
    // **The casters in structures of their own** (R140; renderer.md, "The casters in instances of
    // their own"): the ranges cut each instance's record where its drawn run ends, the casters'
    // half after every slot, and a caster is built as a drawn entry.
    record_params.mode =
        gfx::cluster_records_mode(views, settings.rt_templates && !scene.has_masked(),
                                  untraced_drawn, ray_path, caster_instances);
    record_params.caster_offset = caster_instances ? scene.rt_instance_slots() : 0u;
    tlas_references.caster_records = record_params.caster_offset;
    // What the frame's structures hold room for: the records pass keeps no more, dropping whole
    // instances past it (gfx::ClusterRecordParams). The top-level instance records — one per scene
    // instance, the world transform and the instance as the custom index, shared by every view —
    // were written once with the scene; the frame only copies each instance's bottom-level address
    // into them after the one build that decides it.
    record_params.capacity = scene.rt_capacity();
    record_params.mask_materials = mask_tables.materials;  // a masked pair is built non-opaque
    record_params.mask_cluster_materials = mask_tables.cluster_materials;
    // Past the capacity, what the frame keeps: a prefix of the keep keys (renderer.md, "Past the
    // capacity, by size on screen"), through the keep block the "keep clear" pass writes below.
    record_params.keep = scene.rt_keep_tables.address;
    keep_block.eye = gpu_eye;
    keep_block.mesh_bounds = cull_instances_->active ? cull_instances_->bounds.address : 0u;
    keep_block.keys =
        scene.instance_counts.address + gfx::cluster_ranges_keys_offset(instance_count);
    keep_block.cut = scene.rt_keep_tables.address + k_rt_keep_cut_at;
    keep_block.histograms = scene.rt_keep_tables.address + k_rt_keep_histograms_at;
    keep_block.slot_count = instance_count;
    // A rigid instance references the cache's structures and builds none of its own (renderer.md,
    // "The resident cluster structure cache"); the stamp is this frame's for the eviction.
    if (rt_cache) {
      record_params.cache = scene.rt_cache_tables_address(slot);  // this slot's copy (R130)
      record_params.frame = scene.next_rt_cache_frame();
    }
    record_params.field = field_block;  // a field instance at rest references the cache (R152)
    rt_micromaps_ = false;
    // A drawn alpha-tested pair's record names the scene's micromap (R120; renderer.md, "Opacity
    // micromaps"), but not a pair inside a cross-fade band, whose hits the loops keep by the pixel.
    if (mask_tables.materials != 0) {
      record_params.omm = scene.micromap_tables_address();
      rt_micromaps_ = record_params.omm != 0;
      if (record_params.omm != 0 && frame_fade > 0.0f && scene.fade.address != 0) {
        record_params.omm_fade = scene.fade_address(0);
        record_params.fade_stride = 0;  // the views share the first block (fade_table_address)
      }
    }
  }

  gfx::RenderGraph& graph = *graph_;
  gfx::GpuTimer& timer = timer_;
  const ViewZones zones{timer, views == 1 || timer_view_zones.get(), views};  // R195
  Pipelines& pipelines = pipelines_;
  Targets& targets = targets_;
  gfx::BindlessSet& bindless = scene.bindless();
  // The frame steps (frame_step.h, ADR-0081) before the first pass, in every frame mode.
  if (!record_frame_steps(graph, bindless, slot, frame.frame_index, error)) return false;
  const gfx::RgImage color = color_handle;
  const gfx::RgImage depth_target =
      depth_on ? graph.import_image("depth", targets.depth, targets.depth_view) : gfx::RgImage{};
  const gfx::RgBuffer rg_args[2] = {graph.import_buffer("draw_args", scene.draw_args[0]),
                                    graph.import_buffer("draw_args2", scene.draw_args[1])};
  const gfx::RgBuffer rg_visible = graph.import_buffer("visible", scene.visible);
  const gfx::RgBuffer rg_pair_entries = graph.import_buffer("pair entries", scene.pair_entries);
  // The cross-fade's tables (renderer.md, "The cross-fade"): written by the cull passes, read by
  // the masked rasterizers, the ray path and the resolve's shadow rays.
  const bool fading = frame_fade > 0.0f && scene.has_masked() && scene.fade.address != 0;
  gfx::RgBuffer rg_fade{};
  if (fading) rg_fade = graph.import_buffer("fade", scene.fade);
  gfx::RgBuffer rg_vertex_headers{};
  gfx::RgBuffer rg_vertex_records{};
  gfx::RgBuffer rg_vertex_indices{};
  if (vertex_indexed) {
    rg_vertex_headers = graph.import_buffer("vertex draw headers", scene.vertex_headers);
    rg_vertex_records = graph.import_buffer("vertex draw records", scene.vertex_records);
    rg_vertex_indices = graph.import_buffer("vertex draw indices", scene.vertex_indices);
  }
  const gfx::RgBuffer rg_flags[2] = {graph.import_buffer("flags0", scene.flags[0]),
                                     graph.import_buffer("flags1", scene.flags[1])};
  const gfx::RgBuffer rg_sw_args = graph.import_buffer("sw_args", scene.sw_args);
  // The cascades' argument blocks and the depth atlas. The atlas is cleared every frame, so its
  // old contents are discarded; what is carried in is that the previous frame's resolve sampled
  // it, which the first write of this frame has to wait for.
  gfx::RgBuffer rg_shadow_args{};
  gfx::RgImage rg_atlas{};
  if (csm) {
    rg_shadow_args = graph.import_buffer("shadow args", scene.shadow_args);
    // With frame passes registered a compute pass may have read it last (frame_pass.h).
    rg_atlas =
        graph.import_image("shadow atlas", shadow_atlas_, shadow_view_, gfx::ImageLayout::Undefined,
                           frame_pass_count_ > 0 ? gfx::PipelineStage::FragmentShader |
                                                       gfx::PipelineStage::ComputeShader
                                                 : gfx::PipelineStage::FragmentShader,
                           gfx::MemoryAccess::ShaderSampledRead);
  }
  // The frame passes' linear image: the resolve clears it, the passes read and write it, and the
  // encode samples it last, which this frame's clear has to wait for.
  gfx::RgImage rg_linear{};
  if (frame_passes_on) {
    // (Under the accumulation its last reader was that pass's compute read, not the encode.)
    rg_linear =
        graph.import_image("frame pass color", linear_, linear_view_, gfx::ImageLayout::Undefined,
                           accumulation_ != nullptr ? gfx::PipelineStage::FragmentShader |
                                                          gfx::PipelineStage::ComputeShader
                                                    : gfx::PipelineStage::FragmentShader,
                           gfx::MemoryAccess::ShaderSampledRead);
  }
  const gfx::RgBuffer rg_vis = import_kept(graph, "visibility", targets.vis, motion_ != nullptr);
  const gfx::RgBuffer rg_hiz = hiz_on ? graph.import_buffer("hiz", targets.hiz) : gfx::RgBuffer{};
  const gfx::RgBuffer rg_stats = graph.import_buffer("stats", stat_blocks_[slot]);
  // A streamed world's table set, on the frame that brings it up to date: the changed instance
  // slots copied out of this slot's staging, then their pairs expanded from them. Every pass that
  // reads a table says so (`read_scene`), so the graph orders them after the writes; on any other
  // frame nothing writes the tables and nothing is declared.
  gfx::RgBuffer rg_instances{};
  gfx::RgBuffer rg_pair_table{};
  gfx::RgBuffer rg_table_staging{};
  PairExpandParams pair_expand{};
  // **One handle a buffer** (R186 A2): the instance table is written by a table set's copies and
  // by the record upload, and one import serves both, as last read everywhere when the record
  // upload writes it (below) — a frame that does both orders the two copies, which two handles
  // did not.
  const bool instance_records = !records_.instances.empty();
  if (write_tables) {
    // A set an earlier frame's carry read (T167): this frame's first write waits for that read,
    // since the frame may still be in flight (GpuScene::prepare_tables, `after_carry_read`).
    const gfx::PipelineStage last_stage =
        tables_.after_carry_read ? gfx::PipelineStage::AllTransfer : gfx::PipelineStage::None;
    const gfx::MemoryAccess last_access =
        tables_.after_carry_read ? gfx::MemoryAccess::TransferRead : gfx::MemoryAccess::None;
    rg_instances =
        instance_records
            ? graph.import_buffer("instances", scene.instances, gfx::PipelineStage::AllCommands,
                                  gfx::MemoryAccess::MemoryRead)
            : graph.import_buffer("instances", scene.instances, last_stage, last_access);
    rg_pair_table = graph.import_buffer("pair table", scene.pair_table, last_stage, last_access);
    rg_table_staging = graph.import_buffer("table staging", tables_.staging);
    pair_expand.instances = scene.instances.address;
    pair_expand.meshes = scene.meshes.address;
    pair_expand.list = tables_.list_address;
    pair_expand.pairs = scene.pair_table.address;
    pair_expand.count = tables_.expand;
  }
  gfx::RgBuffer rg_pool{};
  gfx::RgBuffer rg_slots{};
  gfx::RgBuffer rg_alloc{};
  gfx::RgBuffer rg_blocks{};  // the allocator's tile scratch (R104)
  gfx::RgBuffer rg_deform_args{};
  gfx::RgBuffer rg_normals{};
  gfx::RgBuffer rg_static_cache{};
  if (resolved_.deform_pass) {
    rg_pool = graph.import_buffer("deform pool", scene.deform_pool);
    rg_slots = graph.import_buffer("deform slots", scene.deform_slots);
    rg_alloc = graph.import_buffer("deform alloc", scene.deform_alloc);
    rg_blocks = graph.import_buffer("deform blocks", scene.deform_blocks);
    rg_deform_args = graph.import_buffer("deform args", scene.deform_args);
    // Each under its own name (R186 D2, D3): the normals the pool pass writes beside the pool and
    // the resolve family reads, and the static shape cache "deform cache" writes and the pool
    // passes read, which the pool had stood in for.
    if (scene.deform_normals.buffer.valid())
      rg_normals = graph.import_buffer("deform normals", scene.deform_normals);
    if (scene.static_cache.buffer.valid())
      rg_static_cache = import_shape_cache(graph, scene.static_cache);
  }
  // Sampling over time's inputs (motion_pass.h): the motion buffer, and the second pool the pool
  // pass writes from last frame's inputs.
  const bool motion_on = motion_ != nullptr && !direct;
  const bool motion_pool = motion_on && resolved_.deform_pass && motion_->has_pool();
  gfx::RgBuffer rg_motion{};
  gfx::RgBuffer rg_prev_pool{};
  if (motion_on) rg_motion = import_kept(graph, "motion", motion_->output(), true);  // R421
  // The points' depths a frame ago, beside the vectors, where the accumulation asked (R194).
  gfx::RgBuffer rg_motion_depth{};
  if (motion_on && motion_->depth().buffer.valid())
    rg_motion_depth = import_kept(graph, "motion depth", motion_->depth(), true);
  gfx::RgBuffer rg_before{};  // last frame's visibility, once the resolve has imported it (R456)
  if (motion_pool) rg_prev_pool = graph.import_buffer("deform pool before", motion_->prev_pool());
  // The terrain levels' fields: every field buffer this frame's table names, which the pool pass
  // reads, and the ones the host handed over, which this frame copies in from their staging. A
  // field slot is written only once no table still to be recorded names it, but frames already
  // submitted may still read it, so the import says it was last read everywhere: the copy's barrier
  // then waits for them (docs/subsystems/renderer.md, "The dunes in time-lapse").
  gfx::RgBuffer rg_terrain_fields[2 * GpuScene::k_terrain_field_slots * 4]{};
  u32 terrain_field_count = 0;
  struct TerrainCopy {
    gfx::RgBuffer staging, field;
  };
  // Every copy handed over since the last frame, one a slot (GpuScene::terrain_prepare): a frame
  // that shows a slot copies it in first.
  const u32 terrain_copies = terrain_frame_.copies.size();
  SmallVector<TerrainCopy, 16> rg_terrain_copies(terrain_copies);
  for (u32 c = 0; c < terrain_copies; ++c) {
    const GpuScene::TerrainUpdate::Copy& copy = terrain_frame_.copies[c];
    rg_terrain_copies[c].staging = graph.import_buffer(
        "terrain staging", copy.staging, gfx::PipelineStage::Host, gfx::MemoryAccess::HostWrite);
    rg_terrain_copies[c].field =
        graph.import_buffer("terrain field", copy.field, gfx::PipelineStage::AllCommands,
                            gfx::MemoryAccess::MemoryRead);
  }
  for (const gfx::BufferResource& field : terrain_frame_.fields) {
    if (terrain_field_count >= std::size(rg_terrain_fields)) break;
    gfx::RgBuffer handle{};
    for (u32 c = 0; c < terrain_copies; ++c) {
      if (terrain_frame_.copies[c].field.buffer == field.buffer)
        handle = rg_terrain_copies[c].field;
    }
    if (!handle.valid()) {
      handle = graph.import_buffer("terrain field", field, gfx::PipelineStage::AllCommands,
                                   gfx::MemoryAccess::MemoryRead);
    }
    rg_terrain_fields[terrain_field_count++] = handle;
  }
  auto read_terrain = [&, terrain_field_count](gfx::PassBuilder& b) {
    for (u32 f = 0; f < terrain_field_count; ++f)
      b.read(rg_terrain_fields[f], gfx::Access::ComputeRead);
  };
  // The rings' chunk uploads (GpuScene::terrain_chunk_upload) and the frame's record upload — the
  // instance records moved since the last frame, a ring slot's records (GpuScene::prepare_records):
  // copies into buffers that every pass reads and that the frames in flight may still be reading.
  // On such a frame each buffer written is imported as last read everywhere, so the copy's first
  // barrier waits for every command submitted before it on the queue — the frames in flight
  // included, which is the write-after-read the copy has against them (renderer.md, "Moving an
  // instance") — and every pass that reads one declares it (`read_scene`), so
  // the graph orders it after the copies. Every other frame declares nothing, as a scene read whole
  // never has.
  const bool terrain_geometry = !terrain_frame_.geometry.empty() || MeshMover::handed_over(scene);
  const bool mesh_records = !records_.meshes.empty();
  struct TerrainGeometry {
    gfx::RgBuffer clusters, lods, quantized, attributes, triangles, meshes, vertices, indices8;
    gfx::RgBuffer instances;  // an instance moved, or a slot turned on at its chunk's corner
    gfx::RgBuffer staging;    // this frame slot's record staging
    // An admitted mesh's material indices and materials (R142; "Meshes that come and go").
    gfx::RgBuffer cluster_materials, materials;
    gfx::RgBuffer water_surfaces;  // W136: a body's surface the wind redrew
  } tg{};
  const auto import_read = [&](const char* name, const gfx::BufferResource& buffer) {
    return buffer.buffer.valid()
               ? graph.import_buffer(name, buffer, gfx::PipelineStage::AllCommands,
                                     gfx::MemoryAccess::MemoryRead)
               : gfx::RgBuffer{};
  };
  if (terrain_geometry) {
    tg.clusters = import_read("ring clusters", scene.clusters);
    tg.lods = import_read("ring lods", scene.lods);
    tg.quantized = import_read("ring quantized", scene.quantized);
    tg.attributes = import_read("ring attributes", scene.attributes);
    tg.triangles = import_read("ring triangles", scene.triangles);
    if (rt_chain) {
      tg.vertices = import_read("ring vertices", scene.vertices);
      tg.indices8 = import_read("ring indices8", scene.indices8);
    }
    // A scene with a mesh room copies an admitted mesh's material indices and materials too, and
    // the texture bound the records of a promoted texture's materials (R172).
    if (scene.mesh_room().slots != 0 || scene.texture_bound_active()) {
      tg.cluster_materials = import_read("mesh cluster materials", scene.cluster_materials);
      tg.materials = import_read("mesh materials", scene.materials);
    }
  }
  if (mesh_records) tg.meshes = import_read("mesh records", scene.meshes);
  if (!water_wind.empty()) {  // W136: the wave tables are in the materials, the surfaces beside
    if (!tg.materials.valid()) tg.materials = import_read("mesh materials", scene.materials);
    tg.water_surfaces = import_read("water surfaces", scene.water_surfaces());
  }
  if (instance_records) {
    tg.instances =
        rg_instances.valid() ? rg_instances : import_read("instance records", scene.instances);
  }
  if (instance_records || mesh_records) {
    tg.staging = graph.import_buffer("record staging", records_.staging, gfx::PipelineStage::Host,
                                     gfx::MemoryAccess::HostWrite);
  }
  tg.lods = record_live_fit(graph, tg.lods);  // W241: the live bodies' errors, before any cull
  // The streamed scene's page pool and its feedback. The pool buffers have to be *declared*, not
  // only written: a page upload is a transfer into the same `clusters`, `quantized`, `attributes`
  // and `triangles` the cull pass, the rasterizers, the resolve and the CLAS builds read, and the
  // render graph is where a hazard between two passes is turned into a barrier (AGENTS.md).
  struct StreamBuffers {
    gfx::RgBuffer pool_clusters, pool_quantized, pool_attributes, pool_triangles;
    gfx::RgBuffer pool_vertices, pool_indices8, stage;
    gfx::RgBuffer used, requests, request_count, request_mask, feedback;
  } sb{};
  // A buffer the rings' copies write too keeps their handle (R186 A2: one import a buffer).
  const auto import_pool = [&](const char* name, const gfx::BufferResource& buffer,
                               gfx::RgBuffer ring) {
    return ring.valid() ? ring : graph.import_buffer(name, buffer);
  };
  if (streaming) {
    sb.pool_clusters = import_pool("page clusters", scene.clusters, tg.clusters);
    sb.pool_quantized = import_pool("page quantized", scene.quantized, tg.quantized);
    sb.pool_attributes = import_pool("page attributes", scene.attributes, tg.attributes);
    sb.pool_triangles = import_pool("page triangles", scene.triangles, tg.triangles);
    sb.stage = graph.import_buffer("page stage", scene.page_stage);
    sb.used = graph.import_buffer("page used", scene.page_used);
    sb.requests = graph.import_buffer("page requests", scene.page_requests);
    sb.request_count = graph.import_buffer("page request count", scene.request_count);
    sb.request_mask = graph.import_buffer("page request mask", scene.request_mask);
    sb.feedback = graph.import_buffer("page feedback", streamer_.feedback(slot));
    if (rt_chain) {
      sb.pool_vertices = import_pool("page vertices", scene.vertices, tg.vertices);
      sb.pool_indices8 = import_pool("page indices8", scene.indices8, tg.indices8);
    }
  }
  // **The one scene-read helper** (R186 A2): every pass handed a scene address declares, with the
  // access its own stage uses, every scene table and geometry buffer this frame writes — the
  // table set's instances and (with `pairs`) pair table, the rings' and the records' copies, the
  // page pool — once each, so the transfers and dispatches that wrote them are made visible to
  // it. On a frame that writes none of them it declares nothing, as a scene read whole never has.
  // The list, once a frame: the pair table only for a pass that asks for it, the page pool's
  // float vertices and indices only for a build (the rings' are read wherever they are copied).
  enum : u8 { k_read_always, k_read_pairs, k_read_build };
  struct SceneRead {
    gfx::RgBuffer handle;
    u8 when;
  };
  SceneRead scene_reads[24];
  gfx::RgBuffer scene_tables[24];  // what a frame pass is handed: every one but the build-only
  u32 scene_read_count = 0;
  u32 scene_table_count = 0;
  const auto add_scene_read = [&](gfx::RgBuffer handle, u8 when) {
    if (!handle.valid()) return;
    for (u32 i = 0; i < scene_read_count; ++i) {
      if (scene_reads[i].handle.index == handle.index) return;
    }
    ENGINE_ASSERT(scene_read_count < std::size(scene_reads), "record_frame: scene reads");
    scene_reads[scene_read_count++] = {handle, when};
    if (when != k_read_build) scene_tables[scene_table_count++] = handle;
  };
  if (write_tables) {
    add_scene_read(rg_instances, k_read_always);
    add_scene_read(rg_pair_table, k_read_pairs);
  }
  for (const gfx::RgBuffer handle :
       {tg.clusters, tg.lods, tg.quantized, tg.attributes, tg.triangles, tg.meshes, tg.vertices,
        tg.indices8, tg.instances, tg.cluster_materials, tg.materials, tg.water_surfaces}) {
    add_scene_read(handle, k_read_always);
  }
  if (streaming) {
    for (const gfx::RgBuffer handle :
         {sb.pool_clusters, sb.pool_quantized, sb.pool_attributes, sb.pool_triangles}) {
      add_scene_read(handle, k_read_always);
    }
    if (rt_chain) {
      add_scene_read(sb.pool_vertices, k_read_build);
      add_scene_read(sb.pool_indices8, k_read_build);
    }
  }
  auto read_scene = [&](gfx::PassBuilder& b, gfx::Access access, bool pairs) {
    for (u32 i = 0; i < scene_read_count; ++i) {
      const SceneRead& r = scene_reads[i];
      if (r.when == k_read_pairs && !pairs) continue;
      if (r.when == k_read_build && access != gfx::Access::AccelerationBuildRead) continue;
      b.read(r.handle, access);
    }
  };
  struct RtBuffers {
    gfx::RgBuffer records, record_count, slots, instance_counts, blas_records, hit_entries, keep;
    gfx::RgBuffer blas_dense, blas_slots;  // R143: the records the build reads, and their places
    gfx::RgBuffer scratch;  // R186 D1: one scratch for every build of the chain, in turn
    gfx::RgBuffer clas_addresses, clas_sizes, blas_data, blas_addresses, tlas, instances;
    // The frame's cluster set, a buffer and a build a chunk, and each chunk's count (R152).
    gfx::RgBuffer clas_chunks[GpuScene::k_rt_chunks_max], clas_chunk_counts;
    // The resident cluster structure cache (renderer.md, "The resident cluster structure cache").
    gfx::RgBuffer cache_keys, cache_owners, cache_stamps, cache_free, cache_misses,
        cache_miss_records, cache_miss_destinations, cache_scratch, cache_slots, cache_references,
        cache_reference_keys, cache_args;
  } rt{};
  // **The frame's set stands in chunks** (R152; renderer.md, "The frame's set stands in chunks"):
  // a buffer and a build a chunk, and for more than one the dispatch that cuts the one built count
  // into each chunk's.
  const u32 clas_chunks = rt_chain ? scene.rt_chunk_count() : 0u;
  const auto read_clas = [&rt, clas_chunks](gfx::PassBuilder& b, gfx::Access access) {
    for (u32 k = 0; k < clas_chunks; ++k)
      b.read(rt.clas_chunks[k], access);
  };
  gfx::ClusterChunkParams chunk_params{};
  if (rt_chain) {
    chunk_params.record_count = scene.record_count.address;
    chunk_params.counts = scene.clas_chunk_counts.address;
    chunk_params.chunks = clas_chunks;
    chunk_params.chunk_clusters = scene.rt_chunk_clusters();
    chunk_params.capacity = scene.rt_capacity();
  }
  // **The chain's buffers are one set for every frame in flight** (R186, R189): the frame before
  // may still be building into them or tracing through them (the resolve's shadow rays at the
  // fragment stage, the ray path and the bounce in compute) when this one starts, and the queue
  // orders nothing between two submissions. So each is imported naming that last use — every
  // stage the chain is used at, every access — and its first use this frame gets the barrier
  // behind it, as the uploads' imports do (renderer.md, "The frames in flight share the chain").
  const auto import_chain = [&](const char* name, const gfx::BufferResource& buffer) {
    return graph.import_buffer(name, buffer,
                               gfx::PipelineStage::AccelerationBuild |
                                   gfx::PipelineStage::ComputeShader |
                                   gfx::PipelineStage::FragmentShader,
                               gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
  };
  if (rt_cache) {
    const GpuScene::RtCacheBuffers& c = scene.rt_cache_buffers;
    rt.cache_keys = import_chain("cache keys", c.keys);
    rt.cache_owners = import_chain("cache owners", c.owners);
    rt.cache_stamps = import_chain("cache stamps", c.stamps);
    rt.cache_free = import_chain("cache free list", c.free_list);
    rt.cache_misses = import_chain("cache misses", c.misses);
    rt.cache_miss_records = import_chain("cache miss records", c.miss_records);
    rt.cache_miss_destinations = import_chain("cache miss destinations", c.miss_destinations);
    rt.cache_scratch = import_chain("cache scratch", c.scratch);
    rt.cache_slots = import_chain("cache slots", c.slots);
    rt.cache_references = import_chain("cache references", c.references);
    rt.cache_reference_keys = import_chain("cache reference keys", c.reference_keys);
    rt.cache_args = import_chain("cache args", c.args);
  }
  if (rt_chain) {
    rt.records = import_chain("clas records", scene.records);
    rt.hit_entries = import_chain("clas hit entries", scene.hit_entries);
    rt.record_count = import_chain("clas record count", scene.record_count);
    rt.slots = import_chain("clas slots", scene.slots);
    rt.instance_counts = import_chain("clas instance counts", scene.instance_counts);
    // Named by its last use, so the reset's rewrite waits for the frame before (R174).
    rt.keep = graph.import_buffer("rt keep", scene.rt_keep_tables, gfx::PipelineStage::AllCommands,
                                  gfx::MemoryAccess::MemoryWrite);
    rt.blas_records = import_chain("cluster blas records", scene.blas_records);
    rt.blas_dense = import_chain("cluster blas records built", scene.blas_dense);
    rt.blas_slots = import_chain("cluster blas places", scene.blas_slots);
    for (u32 k = 0; k < clas_chunks; ++k)
      rt.clas_chunks[k] = import_chain("clas", scene.rt_chunk(k).data);
    rt.clas_chunk_counts = import_chain("clas chunk counts", scene.clas_chunk_counts);
    rt.clas_addresses = import_chain("clas addresses", scene.clas_set.addresses);
    rt.clas_sizes = import_chain("clas sizes", scene.clas_set.sizes);
    rt.blas_data = import_chain("cluster blas", scene.blas_set.data);
    rt.blas_addresses = import_chain("cluster blas addresses", scene.blas_set.addresses);
    rt.tlas = import_chain("tlas", scene.tlas.buffer);
    rt.instances = import_chain("tlas instances", scene.rt_instances);
    // R186 D1: every build of the chain starts its scratch at the same address.
    rt.scratch = import_chain("rt scratch", scene.rt_scratch);
  }
  ReflectFarHandles far_rg;  // R260: the far field's, added with the chain's passes below
  gfx::ClearColor sky{};
  const Vec4 clear_sky = stand_in_sky(k_sky, desc_.display, resolved_.settings);
  sky.float32[0] = clear_sky.x;
  sky.float32[1] = clear_sky.y;
  sky.float32[2] = clear_sky.z;
  sky.float32[3] = clear_sky.w;
  // The frame passes' image is cleared to the stand-in sky's light — the SDR clear decoded, which
  // is what every encoding shows it at — with alpha 0, the mark the encode writes `sky` for.
  gfx::ClearColor linear_clear{};
  linear_clear.float32[0] = gfx::sdr_decode(k_sky.x);
  linear_clear.float32[1] = gfx::sdr_decode(k_sky.y);
  linear_clear.float32[2] = gfx::sdr_decode(k_sky.z);
  linear_clear.float32[3] = 0.0f;
  // The sky's tables and sums (sky.h). The star table is written once at create and read here only.
  struct SkyBuffers {
    gfx::RgBuffer transmittance, multiscatter, view, aerial, frame, glow;
  } sb_sky{};
  if (sky_on) {
    sb_sky.transmittance = graph.import_buffer("sky transmittance", sky_.transmittance);
    sb_sky.multiscatter = graph.import_buffer("sky multiscatter", sky_.multiscatter);
    // A frame that records none of the three (R284) reads what an earlier one wrote: named by that
    // write, so its first reader here waits for it.
    const gfx::PipelineStage kept_stage =
        sky_tables ? gfx::PipelineStage::None : gfx::PipelineStage::ComputeShader;
    const gfx::MemoryAccess kept_access =
        sky_tables ? gfx::MemoryAccess::None : gfx::MemoryAccess::ShaderWrite;
    sb_sky.view = graph.import_buffer("sky view", sky_.sky_view, kept_stage, kept_access);
    sb_sky.aerial = graph.import_buffer("sky aerial", sky_.aerial, kept_stage, kept_access);
    sb_sky.frame = graph.import_buffer("sky frame", sky_.frame, kept_stage, kept_access);
    // The glow's table (W350): its rows are written in every frame that reads them, but its
    // transfer only in the frame that builds the scene's tables, so any later frame names that
    // write, as the three tables above do.
    if (sky_.has_glow()) {
      const bool built = sky_.tables_built();
      sb_sky.glow =
          graph.import_buffer("sky glow", sky_.glow,
                              built ? gfx::PipelineStage::ComputeShader : gfx::PipelineStage::None,
                              built ? gfx::MemoryAccess::ShaderWrite : gfx::MemoryAccess::None);
    }
  }
  // The term's Hi-Z (R118) starts empty — everything far, nothing hidden — on a frame whose last
  // one built none, so its first frame reads no stale pyramid.
  const bool fill_hiz =
      (occlusion && targets.hiz_dirty) || (hiz_lod && (targets.hiz_dirty || !hiz_lod_built_));
  const bool fill_flags = occlusion && flags_dirty_;
  const bool cull_on = settings.cull;
  // **A traced frame does not clear its visibility buffer** (R284; renderer.md, "The ray path
  // writes every word"). The trace writes every word of every view's region, a miss as 0, and the
  // regions tile the buffer exactly; between the reset and the trace no pass of a traced frame
  // names the buffer (no rasterizer, no two-pass occlusion, the term's Hi-Z built after the trace).
  // The fill was a write nobody read, and the trace's write is the frame's first use of the buffer.
  const bool fill_vis = !direct && !ray_path;
  const bool deform_on = resolved_.deform_pass;
  const u32 raster_width = targets.width;
  const u32 raster_height = targets.height;
  cull_instances_->import_and_reset(graph);  // R16, R173: the instance passes' items and counts

  graph.add_pass(
      "reset", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) {
        if (cull_on) {
          b.write(rg_args[0], gfx::Access::TransferWrite);
          b.write(rg_args[1], gfx::Access::TransferWrite);
          b.write(rg_sw_args, gfx::Access::TransferWrite);
          b.write(rg_visible, gfx::Access::TransferWrite);  // the runs' drop counts (W51-5)
        }
        if (csm) b.write(rg_shadow_args, gfx::Access::TransferWrite);
        if (fill_vis) b.write(rg_vis, gfx::Access::TransferWrite);
        if (occlusion) b.write(rg_flags[cur_flags], gfx::Access::TransferWrite);
        if (fill_flags) b.write(rg_flags[prev_flags], gfx::Access::TransferWrite);
        if (fill_hiz) b.write(rg_hiz, gfx::Access::TransferWrite);
        if (rt_chain) b.write(rt.instance_counts, gfx::Access::TransferWrite);
        if (rt_chain) b.write(rt.keep, gfx::Access::TransferWrite);
        if (rt_chain && scene.dynamic()) b.write(rt.blas_records, gfx::Access::TransferWrite);
        if (deform_on) b.write(rg_deform_args, gfx::Access::TransferWrite);
        if (vertex_indexed) b.write(rg_vertex_headers, gfx::Access::TransferWrite);
        if (streaming) {  // the page feedback is per frame, so it starts every frame empty
          b.write(sb.used, gfx::Access::TransferWrite);
          b.write(sb.request_mask, gfx::Access::TransferWrite);
          b.write(sb.request_count, gfx::Access::TransferWrite);
        }
      },
      [&](gfx::CommandList cb, gfx::RenderGraph&) {
        if (cull_on) {
          for (u32 v = 0; v < views; ++v) {
            const u64 at = view_frames[v].args_offset;
            for (u32 i = 0; i < 2; ++i) {
              if (vertex_path) {  // {vertexCount, instanceCount = 0, firstVertex, firstInstance}
                cb.fill_buffer(scene.draw_args[i].buffer, at, sizeof(u32),
                               triangles_per_cluster * 3);
                cb.fill_buffer(scene.draw_args[i].buffer, at + sizeof(u32), sizeof(u32) * 3, 0);
              } else {  // {groups = 0, 1, 1}
                cb.fill_buffer(scene.draw_args[i].buffer, at, sizeof(u32), 0);
                cb.fill_buffer(scene.draw_args[i].buffer, at + sizeof(u32), sizeof(u32) * 2, 1);
              }
            }
            cb.fill_buffer(scene.sw_args.buffer, at, sizeof(u32), 0);
            cb.fill_buffer(scene.sw_args.buffer, at + sizeof(u32), sizeof(u32) * 2, 1);
          }
          // The frame's two drop counts behind the list's last entry (GpuScene::run_drops_offset).
          // And the resolve's capped pixels behind them (R213), and its smooth surfaces' rays (R71).
          cb.fill_buffer(scene.visible.buffer, scene.run_drops_offset(), sizeof(u32) * 4, 0);
        }
        // Each cascade's block, in the shape its draw reads: the vertex path's
        // {vertexCount, instanceCount = 0, ...} or the mesh path's {groups = 0, 1, 1}.
        for (u32 c = 0; c < cascade_runs; ++c) {
          const u64 at = scene.shadow_args_offset(c);
          if (vertex_path) {
            cb.fill_buffer(scene.shadow_args.buffer, at, sizeof(u32), triangles_per_cluster * 3);
            cb.fill_buffer(scene.shadow_args.buffer, at + sizeof(u32), sizeof(u32) * 3, 0);
          } else {
            cb.fill_buffer(scene.shadow_args.buffer, at, sizeof(u32), 0);
            cb.fill_buffer(scene.shadow_args.buffer, at + sizeof(u32), sizeof(u32) * 2, 1);
          }
        }
        if (fill_vis) cb.fill_buffer(targets.vis.buffer, 0, gfx::k_whole_size, 0);
        if (vertex_indexed) {
          for (u32 v = 0; v < views; ++v) {
            for (u32 run = 0; run < 2; ++run) {
              cb.update_buffer(scene.vertex_headers.buffer, scene.vertex_header_offset(v, run),
                               sizeof(vertex_reset), &vertex_reset);
            }
          }
          for (u32 c = 0; c < cascade_runs; ++c) {
            cb.update_buffer(scene.vertex_headers.buffer, scene.shadow_vertex_header_offset(c),
                             sizeof(vertex_reset), &vertex_reset);
          }
          scene.transfer().add(TransferPath::Params,
                               (u64{2} * views + cascade_runs) * sizeof(vertex_reset));
        }
        if (occlusion) cb.fill_buffer(scene.flags[cur_flags].buffer, 0, gfx::k_whole_size, 0);
        if (fill_flags) cb.fill_buffer(scene.flags[prev_flags].buffer, 0, gfx::k_whole_size, 0);
        if (fill_hiz) cb.fill_buffer(targets.hiz.buffer, 0, gfx::k_whole_size, 0);
        // The drawn and caster counts the bucketing pass adds into; the rest of the buffer is the
        // ranges' scratch, which they write before they read (R106), so it is not cleared.
        if (rt_chain && instance_count > 0) {
          cb.fill_buffer(scene.instance_counts.buffer, 0, u64{2} * instance_count * sizeof(u32), 0);
        }
        // The keep block written, its cut words and histograms zeroed (renderer.md, "The cut's
        // tables are cleared every frame").
        if (rt_chain) {
          cb.update_buffer(scene.rt_keep_tables.buffer, 0, sizeof(keep_block), &keep_block);
          scene.transfer().add(TransferPath::Params, sizeof(keep_block));
          cb.fill_buffer(scene.rt_keep_tables.buffer, k_rt_keep_cut_at, gfx::k_whole_size, 0);
        }
        // A dynamic scene builds its bottom-level set over every slot of its capacity, and the
        // records pass writes the frame's instances' only: the rest are empty structures.
        if (rt_chain && scene.dynamic())
          cb.fill_buffer(scene.blas_records.buffer, 0, gfx::k_whole_size, 0);
        if (deform_on) {  // {groups = 0, 1, 1}; the copy below fills in the count
          for (u32 i = 0; i < views * k_visible_runs + cascade_runs; ++i) {
            const u64 at = u64{i} * gfx::k_draw_args_bytes;
            cb.fill_buffer(scene.deform_args.buffer, at, sizeof(u32), 0);
            cb.fill_buffer(scene.deform_args.buffer, at + sizeof(u32), sizeof(u32) * 2, 1);
          }
        }
        if (streaming) {
          cb.fill_buffer(scene.page_used.buffer, 0, gfx::k_whole_size, 0);
          cb.fill_buffer(scene.request_mask.buffer, 0, gfx::k_whole_size, 0);
          cb.fill_buffer(scene.request_count.buffer, 0, gfx::k_whole_size, 0);
        }
      });

  // The pages this frame admitted, copied out of the staging ring into their pool slots. It is the
  // first thing the frame does after the reset, so everything below reads a pool that already has
  // them — which is what makes a page arriving and a page being drawn the same frame rather than
  // the next one.
  if (streaming && streamer_.has_uploads()) {
    graph.add_pass(
        "page upload", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(sb.stage, gfx::Access::TransferRead);
          b.write(sb.pool_clusters, gfx::Access::TransferWrite);
          b.write(sb.pool_quantized, gfx::Access::TransferWrite);
          b.write(sb.pool_attributes, gfx::Access::TransferWrite);
          b.write(sb.pool_triangles, gfx::Access::TransferWrite);
          if (rt_chain) {
            b.write(sb.pool_vertices, gfx::Access::TransferWrite);
            b.write(sb.pool_indices8, gfx::Access::TransferWrite);
          }
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) { streamer_.record_uploads(cb); });
  }

  // A moving terrain's fields the host evaluated since the last frame, copied out of their staging
  // into their field slots before the cull pass and the pool pass read them. The staging buffers go
  // to the frame context once this frame is recorded, and are freed when it is done.
  // The textures admitted since the last frame go in the same pass (`GpuScene::acquire_texture`):
  // images the graph never sees, their barriers recorded with their copies.
  add_mesh_moves(graph, scene, tg, timer);  // R222: an admission may land where one was
  if (terrain_copies > 0 || terrain_geometry || !terrain_frame_.images.empty()) {
    graph.add_pass(
        "terrain upload", gfx::PassKind::Transfer,
        [&, terrain_copies, terrain_geometry](gfx::PassBuilder& b) {
          for (u32 c = 0; c < terrain_copies; ++c) {
            b.read(rg_terrain_copies[c].staging, gfx::Access::TransferRead);
            b.write(rg_terrain_copies[c].field, gfx::Access::TransferWrite);
          }
          if (terrain_geometry) {
            for (const gfx::RgBuffer handle :
                 {tg.clusters, tg.lods, tg.quantized, tg.attributes, tg.triangles, tg.vertices,
                  tg.indices8, tg.cluster_materials, tg.materials}) {
              if (handle.valid()) b.write(handle, gfx::Access::TransferWrite);
            }
          }
        },
        [&, terrain_copies](gfx::CommandList cb, gfx::RenderGraph&) {
          timer.begin(cb, "terrain upload");
          for (u32 c = 0; c < terrain_copies; ++c) {
            const GpuScene::TerrainUpdate::Copy& copy = terrain_frame_.copies[c];
            cb.copy_buffer(copy.staging.buffer, copy.field.buffer,
                           gfx::BufferCopy{copy.offset, copy.offset, copy.bytes});
          }
          record_geometry_copies(cb, terrain_frame_.geometry, geometry_order_, geometry_regions_);
          for (const GpuScene::TerrainUpdate::ImageUpload& upload : terrain_frame_.images) {
            gfx::record_image_levels_upload(
                cb, upload.image, upload.staging,
                std::span<const u64>(upload.offsets, upload.image.levels));
          }
          timer.end(cb);
        });
  }
  // **The record upload** (renderer.md, "Moving an instance"): the instance records moved since the
  // last frame and the ring slots' records, out of this frame slot's staging into the one instance
  // table and the mesh table, a region per run of consecutive records. The tables were imported as
  // last read everywhere, so the barrier in front of this pass waits for the frames in flight to
  // finish reading the records it overwrites; every reader below declares them, so none runs
  // before it. Untimed: a few hundred bytes, which no zone would resolve.
  if (instance_records || mesh_records) {
    graph.add_pass(
        "record upload", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(tg.staging, gfx::Access::TransferRead);
          if (tg.instances.valid()) b.write(tg.instances, gfx::Access::TransferWrite);
          if (tg.meshes.valid()) b.write(tg.meshes, gfx::Access::TransferWrite);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          if (!records_.instances.empty()) {
            cb.copy_buffer(records_.staging.buffer, scene.instances.buffer,
                           std::span<const gfx::BufferCopy>(records_.instances.data(),
                                                            records_.instances.size()));
          }
          if (!records_.meshes.empty()) {
            cb.copy_buffer(
                records_.staging.buffer, scene.meshes.buffer,
                std::span<const gfx::BufferCopy>(records_.meshes.data(), records_.meshes.size()));
          }
        });
  }

  const gfx::RgBuffer rg_trail = add_trail_upload(graph, scene);  // W222 (trail_field.h)
  // **The water's wind** (W136; scene_wind.h): each moved body's wave table into its material
  // entries and its surface into its record, written inline (half a kilobyte each). Like the
  // record upload, the buffers were imported as last read everywhere, so the barrier waits for the
  // frames in flight, and every reader of the geometry declares them.
  if (!water_wind.empty()) {
    graph.add_pass(
        "water wind", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.write(tg.materials, gfx::Access::TransferWrite);
          if (tg.water_surfaces.valid()) b.write(tg.water_surfaces, gfx::Access::TransferWrite);
        },
        [&, water_wind](gfx::CommandList cb, gfx::RenderGraph&) {
          for (const WaterWindUpload& up : water_wind) {
            const gfx::BufferResource& to = up.surface ? scene.water_surfaces() : scene.materials;
            if (to.buffer.valid()) cb.update_buffer(to.buffer, up.offset, up.bytes, up.data);
            scene.transfer().add(TransferPath::Params, to.buffer.valid() ? up.bytes : 0u);
          }
        });
  }

  // A streamed world's change, into the table set this frame flipped to and nothing else: the
  // slots the change wrote (every change since this set was last current), then one workgroup per
  // live instance among them writing its pairs (pair_expand.slang). The frames in flight read the
  // other sets, so nothing here waits for them.
  // With the ray tracing chain the same slots' top-level records go with them (the fields the load
  // writes: a hole's inactive), before the frame's `tlas_references` writes their transforms and
  // addresses; and a set written whole takes the terrain levels' slots' pairs, which no expansion
  // writes (GpuScene::prepare_tables).
  // **A set made again, carried over on the GPU first** (T167; GpuScene::prepare_tables): the set
  // it is copied from, before the numbering and the copies that bring it up to date. A growth's old
  // set is freed once this frame has completed.
  if (write_tables) {
    for (const gfx::BufferResource& old : tables_.retire)
      frames_.defer_destroy(old);
  }
  // The old top-level records, likewise, before this frame's runs are copied over them.
  if (write_tables && rt_chain && tables_.carry_records.buffer.valid()) {
    const gfx::RgBuffer carry_records =
        graph.import_buffer("carried records", tables_.carry_records);
    graph.add_pass(
        "record carry", gfx::PassKind::Transfer,
        [&, carry_records](gfx::PassBuilder& b) {
          b.read(carry_records, gfx::Access::TransferRead);
          b.write(rt.instances, gfx::Access::TransferWrite);
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          const gfx::BufferCopy records_copy{0, 0, tables_.carry_record_bytes};
          cb.copy_buffer(tables_.carry_records.buffer, scene.rt_instances.buffer,
                         std::span<const gfx::BufferCopy>(&records_copy, 1));
        });
  }
  if (write_tables && tables_.carry_instances.buffer.valid()) {
    const gfx::RgBuffer carry_instances =
        graph.import_buffer("carried instances", tables_.carry_instances);
    const bool carry_pairs = tables_.carry_pair_bytes > 0;
    const gfx::RgBuffer carried_pairs =
        carry_pairs ? graph.import_buffer("carried pairs", tables_.carry_pairs) : gfx::RgBuffer{};
    graph.add_pass(
        "table carry", gfx::PassKind::Transfer,
        [&, carry_instances, carried_pairs, carry_pairs](gfx::PassBuilder& b) {
          b.read(carry_instances, gfx::Access::TransferRead);
          b.write(rg_instances, gfx::Access::TransferWrite);
          if (carry_pairs) {
            b.read(carried_pairs, gfx::Access::TransferRead);
            b.write(rg_pair_table, gfx::Access::TransferWrite);
          }
        },
        [&, carry_pairs](gfx::CommandList cb, gfx::RenderGraph&) {
          timer.begin(cb, "table carry");
          const gfx::BufferCopy instances_copy{0, 0, tables_.carry_instance_bytes};
          cb.copy_buffer(tables_.carry_instances.buffer, scene.instances.buffer,
                         std::span<const gfx::BufferCopy>(&instances_copy, 1));
          if (carry_pairs) {
            const gfx::BufferCopy pairs_copy{0, 0, tables_.carry_pair_bytes};
            cb.copy_buffer(tables_.carry_pairs.buffer, scene.pair_table.buffer,
                           std::span<const gfx::BufferCopy>(&pairs_copy, 1));
          }
          timer.end(cb);
        });
  }
  const bool rt_records = write_tables && rt_chain && !tables_.rt_copies.empty();
  const bool level_pairs = write_tables && !tables_.pair_copies.empty();
  gfx::RgBuffer rg_level_pairs{};
  if (level_pairs) rg_level_pairs = graph.import_buffer("level pairs", tables_.pair_source);
  // The set's first pairs numbered again by runs before the copies, which then win (T154).
  if (write_tables && tables_.shift_runs > 0) {
    PairExpandParams shift = pair_expand;
    shift.list = tables_.shift_address;
    shift.count = tables_.shift_runs;
    graph.add_pass(
        "pair shift", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          b.read(rg_table_staging, gfx::Access::ComputeRead);
          b.write(rg_instances, gfx::Access::ComputeReadWrite);  // first_pair += shift
        },
        [&, shift](gfx::CommandList cb, gfx::RenderGraph&) {
          timer.begin(cb, "pair shift");
          cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.pair_shift.pipeline);
          cb.push_constants(pipelines.pair_shift.layout, gfx::ShaderStage::Compute, 0,
                            sizeof(PairExpandParams), &shift);
          gfx::dispatch_folded(cb, shift.count, device_->caps());
          timer.end(cb);
        });
  }
  if (write_tables) {
    graph.add_pass(
        "table copy", gfx::PassKind::Transfer,
        [&, rt_records, level_pairs](gfx::PassBuilder& b) {
          b.read(rg_table_staging, gfx::Access::TransferRead);
          b.write(rg_instances, gfx::Access::TransferWrite);
          if (rt_records) b.write(rt.instances, gfx::Access::TransferWrite);
          if (level_pairs) {
            b.read(rg_level_pairs, gfx::Access::TransferRead);
            b.write(rg_pair_table, gfx::Access::TransferWrite);
          }
        },
        [&, rt_records, level_pairs](gfx::CommandList cb, gfx::RenderGraph&) {
          timer.begin(cb, "table copy");
          // A frame that only numbers pairs again copies no record (T154).
          if (!tables_.copies.empty()) {
            cb.copy_buffer(
                tables_.staging.buffer, scene.instances.buffer,
                std::span<const gfx::BufferCopy>(tables_.copies.data(), tables_.copies.size()));
          }
          if (rt_records) {
            cb.copy_buffer(tables_.staging.buffer, scene.rt_instances.buffer,
                           std::span<const gfx::BufferCopy>(tables_.rt_copies.data(),
                                                            tables_.rt_copies.size()));
          }
          if (level_pairs) {
            cb.copy_buffer(tables_.pair_source.buffer, scene.pair_table.buffer,
                           std::span<const gfx::BufferCopy>(tables_.pair_copies.data(),
                                                            tables_.pair_copies.size()));
          }
          timer.end(cb);
        });
    if (tables_.expand > 0 || tables_.expand_runs > 0) {
      graph.add_pass(
          "pair expand", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.read(rg_table_staging, gfx::Access::ComputeRead);  // the list of instances
            b.read(rg_instances, gfx::Access::ComputeRead);
            // The mesh records it reads each instance's cluster count from, when this frame wrote
            // any (a mesh admitted with the tile whose instances are being expanded).
            if (tg.meshes.valid()) b.read(tg.meshes, gfx::Access::ComputeRead);
            b.write(rg_pair_table, gfx::Access::ComputeWrite);
          },
          [&](gfx::CommandList cb, gfx::RenderGraph&) {
            timer.begin(cb, "pair expand");
            if (tables_.expand > 0) {
              cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.pair_expand.pipeline);
              cb.push_constants(pipelines.pair_expand.layout, gfx::ShaderStage::Compute, 0,
                                sizeof(PairExpandParams), &pair_expand);
              gfx::dispatch_folded(cb, tables_.expand, device_->caps());
            }
            // The slots numbered again and not copied (T154): disjoint from the list's.
            if (tables_.expand_runs > 0) {
              PairExpandParams runs = pair_expand;
              runs.list = tables_.expand_runs_address;
              runs.count = tables_.expand_runs;
              runs.slots = tables_.expand_run_slots;
              cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.pair_expand_runs.pipeline);
              cb.push_constants(pipelines.pair_expand_runs.layout, gfx::ShaderStage::Compute, 0,
                                sizeof(PairExpandParams), &runs);
              gfx::dispatch_folded(cb, runs.slots, device_->caps());
            }
            timer.end(cb);
          });
    }
  }

  auto cull_reads = [&](gfx::PassBuilder& b) {  // an instance pass's (R16, R173)
    read_scene(b, gfx::Access::ComputeRead, false);
  };
  auto add_cull = [&](u32 block, u32 list) {
    cull_instances_->add_instance_pass(  // R188 stage 2: pass 1 lists, pass 2 reads
        graph, k_cull_zones, block == 0 ? CullRetest::write : CullRetest::read,
        params_[slot].address, block, 2, views, occlusion ? rg_hiz : gfx::RgBuffer{}, cull_reads);
    graph.add_pass(
        "cull", gfx::PassKind::Compute,
        [&, list](gfx::PassBuilder& b) {
          cull_instances_->declare_items(b);
          b.write(rg_args[list], gfx::Access::ComputeReadWrite);
          b.write(rg_visible, gfx::Access::ComputeWrite);
          b.write(rg_pair_entries, gfx::Access::ComputeWrite);
          if (fading) b.write(rg_fade, gfx::Access::ComputeWrite);
          if (vertex_indexed) {
            b.write(rg_vertex_headers, gfx::Access::ComputeReadWrite);
            b.write(rg_vertex_records, gfx::Access::ComputeWrite);
          }
          if (use_sw || casters) {  // the software run's counter, or the casters'
            b.write(rg_sw_args, gfx::Access::ComputeReadWrite);
          }
          if (occlusion) {
            b.read(rg_hiz, gfx::Access::ComputeRead);
            b.read(rg_flags[prev_flags], gfx::Access::ComputeRead);
            b.write(rg_flags[cur_flags], gfx::Access::ComputeReadWrite);
          } else if (hiz_lod) {
            b.read(rg_hiz, gfx::Access::ComputeRead);  // last frame's, for the term (R118)
          }
          read_scene(b, gfx::Access::ComputeRead, cull_table);  // the pair table (W6)
          if (streaming) {  // the feedback: what the cut used, and what it could not refine into
            b.write(sb.used, gfx::Access::ComputeWrite);
            b.write(sb.requests, gfx::Access::ComputeWrite);
            b.write(sb.request_count, gfx::Access::ComputeReadWrite);
            b.write(sb.request_mask, gfx::Access::ComputeReadWrite);
          }
        },
        [&, block](gfx::CommandList cb, gfx::RenderGraph&) {
          const bool items = cull_instances_->active;  // the survivors' pairs alone (R16, R173)
          const gfx::ComputePipeline& cull = items ? pipelines.cull_items : pipelines.cull;
          cb.bind_pipeline(gfx::BindPoint::Compute, cull.pipeline);
          for (u32 v = 0; v < views; ++v) {
            zones.begin(cb, k_zone_cull, v);
            cb.push_constants(cull.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                              &view_frames[v].block_address[block]);
            if (items)
              cull_instances_->dispatch_items(cb, v * 2 + block);
            else
              gfx::dispatch_folded(cb, gfx::cull_group_count(pair_count), device_->caps());
            zones.end(cb, v);
          }
        });
  };
  // The deformed-vertex pool for one run of every view's visible list: copy each run's survivor
  // count into an indirect dispatch block, then one workgroup per surviving cluster. Two runs when
  // occlusion culling splits the cut, because pass 2's entries are not known until its cull has
  // run and the pool has to hold pass 1's positions before pass 1 draws.
  // The static shape stage, on the frames where it has anything to do. It runs over each cached
  // instance's **whole mesh** rather than over the cut, because a cache the next frame's cut can
  // start from has to cover every cluster the cut might name — which is also why it is a cost
  // measured in "a weights change" and not in "a frame".
  auto add_static_cache = [&]() {
    if (cache_rebuilds == 0) return;
    graph.add_pass(
        "deform cache", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          b.write(rg_static_cache, gfx::Access::ComputeWrite);  // R186 D3: not the pool
          read_scene(b, gfx::Access::ComputeRead, false);  // the instance it rebuilds, and its mesh
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          timer.begin(cb, "deform cache");
          cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.deform_cache.pipeline);
          const std::span<const gfx::DeformDesc> statics = scene.deform_descs();
          const std::span<const u32> owners = scene.deform_instances();
          for (u32 d = 0; d < statics.size(); ++d) {
            if (statics[d].cache == 0 || !scene.static_cache_rebuild(d)) continue;
            gfx::DeformParams p = deform_params[0][0];
            // `deform_cache_main` reads these two with a different meaning, and says so where it
            // uses them: the instance to rebuild, and how many clusters its mesh has.
            p.visible_offset = owners[d];
            p.max_entries = scene.deform_mesh_clusters(d);
            if (p.max_entries == 0) continue;
            cb.push_constants(pipelines.deform_cache.layout, gfx::ShaderStage::Compute, 0,
                              sizeof(gfx::DeformParams), &p);
            cb.dispatch(p.max_entries, 1, 1);
          }
          timer.end(cb);
        });
  };
  // Run 2 is the software rasterizer's, or with shadow casters the casters' (gfx::k_caster_run):
  // either way counted in the software argument blocks, so the allocator and the pass read the
  // same word for both.
  // **The pool's allocator** (`deform_alloc.slang`, R104): three passes over tiles of 256 entries
  // — each tile's scan in parallel, the tiles' cursors in one workgroup, each entry's block in
  // parallel — with the graph's barriers between them, under one timer zone that opens in the
  // first and closes in the third. `params` lives as long as the graph's recording.
  auto add_alloc = [&](const char* zone, gfx::RgBuffer rg_source,
                       const gfx::DeformAllocParams* params) {
    const auto record = [params](gfx::CommandList cb, const gfx::ComputePipeline& pipeline,
                                 u32 groups) {
      cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
      cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0,
                        sizeof(gfx::DeformAllocParams), params);
      cb.dispatch(groups, 1, 1);
    };
    graph.add_pass(
        "deform alloc tiles", gfx::PassKind::Compute,
        [&, rg_source](gfx::PassBuilder& b) {
          b.read(rg_source, gfx::Access::ComputeRead);
          b.read(rg_visible, gfx::Access::ComputeRead);
          b.write(rg_slots, gfx::Access::ComputeWrite);
          b.write(rg_blocks, gfx::Access::ComputeWrite);
          read_scene(b, gfx::Access::ComputeRead, false);
        },
        [&, zone, record, params](gfx::CommandList cb, gfx::RenderGraph&) {
          timer.begin(cb, zone);
          record(cb, pipelines.deform_alloc_tiles, params->groups);
        });
    graph.add_pass(
        "deform alloc scan", gfx::PassKind::Compute,
        [&, rg_source](gfx::PassBuilder& b) {
          b.read(rg_source, gfx::Access::ComputeRead);
          if (dense) {  // it zeroes the dense list's count (R295)
            b.write(rg_slots, gfx::Access::ComputeReadWrite);
          } else {
            b.read(rg_slots, gfx::Access::ComputeRead);
          }
          b.write(rg_blocks, gfx::Access::ComputeReadWrite);
          b.write(rg_alloc, gfx::Access::ComputeReadWrite);
        },
        [&, record](gfx::CommandList cb, gfx::RenderGraph&) {
          record(cb, pipelines.deform_alloc_scan, 1);
        });
    graph.add_pass(
        "deform alloc place", gfx::PassKind::Compute,
        [&, rg_source](gfx::PassBuilder& b) {
          b.read(rg_source, gfx::Access::ComputeRead);
          b.read(rg_blocks, gfx::Access::ComputeRead);
          b.write(rg_slots, gfx::Access::ComputeReadWrite);
          b.write(rg_alloc, gfx::Access::ComputeReadWrite);
        },
        [&, record, params](gfx::CommandList cb, gfx::RenderGraph&) {
          record(cb, pipelines.deform_alloc_place, params->groups);
          timer.end(cb);
        });
  };
  auto add_deform = [&](u32 run) {
    const u64 source_offset = run == 2 ? 0 : u64{count_index} * sizeof(u32);
    const gfx::RgBuffer rg_source = run == 2 ? rg_sw_args : rg_args[run];
    // Each view's count folded into the pool pass's arguments (T165), first after the cull (W147;
    // gfx.md, "A dispatch that grows with the scene": behind the allocator it read the reset's 0).
    // Over the dense list (R295) it is the list's one count, behind the allocator that wrote it.
    const auto add_args = [&, rg_source, run, source_offset]() {
      graph.add_pass(
          "deform args", gfx::PassKind::Compute,
          [&, rg_source](gfx::PassBuilder& b) {
            b.read(dense ? rg_slots : rg_source, gfx::Access::ComputeRead);
            b.write(rg_deform_args, gfx::Access::ComputeWrite);
          },
          [&, run, source_offset](gfx::CommandList cb, gfx::RenderGraph&) {
            const u64 source = run == 2 ? scene.sw_args.address : scene.draw_args[run].address;
            const u64 args = scene.deform_args.address + scene.deform_args_offset(0, run);
            if (dense) {
              record_fold_args(cb, pipelines.fold, dense_params[run].visible_count,
                               gfx::k_draw_args_bytes, args, gfx::k_draw_args_bytes, 1);
              return;
            }
            record_fold_args(
                cb, pipelines.fold, source + view_frames[0].args_offset + source_offset,
                gfx::k_draw_args_bytes, args, k_visible_runs * gfx::k_draw_args_bytes, views);
          });
    };
    if (!dense) add_args();
    // Suballocate the pool for this run of every view before the pool pass: a prefix sum over the
    // entries' vertex counts in three passes, one `deform_slots` word per entry saying where its
    // block is (or that it did not fit), in its own zone, since the passes cover every view.
    add_alloc("deform alloc", rg_source, &alloc_params[run]);
    if (dense) add_args();
    graph.add_pass(
        "deform", gfx::PassKind::Compute,
        [&, rg_source](gfx::PassBuilder& b) {
          b.read(rg_source, gfx::Access::ComputeRead);  // the run's count word
          b.read(rg_deform_args, gfx::Access::IndirectRead);
          b.read(rg_visible, gfx::Access::ComputeRead);
          b.read(rg_slots, gfx::Access::ComputeRead);
          b.write(rg_pool, gfx::Access::ComputeReadWrite);
          if (rg_static_cache.valid()) b.read(rg_static_cache, gfx::Access::ComputeRead);  // D3
          if (rg_normals.valid()) b.write(rg_normals, gfx::Access::ComputeReadWrite);      // D2
          if (motion_pool) b.write(rg_prev_pool, gfx::Access::ComputeWrite);
          for (const gfx::RgBuffer r : scene.water_live_reads(&graph))  // W192: a live body's state
            b.read(r, gfx::Access::ComputeRead);
          if (rg_trail.valid()) b.read(rg_trail, gfx::Access::ComputeRead);  // W222
          read_terrain(b);
          read_scene(b, gfx::Access::ComputeRead, false);
        },
        [&, run](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.deform.pipeline);
          // Over the dense list, one dispatch for every view of the run, in view 0's zone (R295).
          const u32 dispatches = dense ? 1u : views;
          for (u32 v = 0; v < dispatches; ++v) {
            zones.begin(cb, k_zone_deform, v);
            cb.push_constants(pipelines.deform.layout, gfx::ShaderStage::Compute, 0,
                              sizeof(gfx::DeformParams),
                              dense ? &dense_params[run] : &deform_params[v][run]);
            cb.dispatch_indirect(scene.deform_args.buffer, scene.deform_args_offset(v, run));
            zones.end(cb, dense ? views - 1 : v);
          }
          // **Each vertex twice** (motion_pass.h; renderer.md, "Sampling over time: the inputs"):
          // the same blocks of the second pool, from last frame's inputs, for the motion pass.
          if (!motion_pool) return;
          timer.begin(cb, "motion pool");
          for (u32 v = 0; v < dispatches; ++v) {
            const gfx::DeformParams before =
                motion_->previous(dense ? dense_params[run] : deform_params[v][run]);
            cb.push_constants(pipelines.deform.layout, gfx::ShaderStage::Compute, 0,
                              sizeof(gfx::DeformParams), &before);
            cb.dispatch_indirect(scene.deform_args.buffer, scene.deform_args_offset(v, run));
          }
          timer.end(cb);
        });
  };
  // The indexed draw's indices, between the cull pass that allocated them and the draw that reads
  // them: one workgroup per survivor, dispatched from the count the cull kept in the header
  // (vertex_expand.slang). Timed as the raster pass's, because it is what drawing indexed costs.
  auto add_expand = [&](u32 run) {
    graph.add_pass(
        "expand", gfx::PassKind::Compute,
        [&, run](gfx::PassBuilder& b) {
          // Its own dispatch, then the index count it finishes. The order is load-bearing: the
          // render graph leaves a buffer in the state of the pass's *last* use of it, and it has to
          // be the write, or the draw's read of the count gets no barrier and sees the reset's
          // zero.
          b.read(rg_vertex_headers, gfx::Access::IndirectRead);
          b.read(rg_args[run], gfx::Access::ComputeRead);  // the survivors: the folded bound
          b.write(rg_vertex_headers, gfx::Access::ComputeReadWrite);
          b.read(rg_vertex_records, gfx::Access::ComputeRead);
          b.write(rg_vertex_indices, gfx::Access::ComputeWrite);
          read_scene(b, gfx::Access::ComputeRead, false);
        },
        [&, run](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.expand.pipeline);
          for (u32 v = 0; v < views; ++v) {
            zones.begin(cb, k_zone_hw, v);
            cb.push_constants(pipelines.expand.layout, gfx::ShaderStage::Compute, 0,
                              sizeof(gfx::VertexExpandParams), &expand_params[v][run]);
            cb.dispatch_indirect(scene.vertex_headers.buffer, scene.vertex_header_offset(v, run) +
                                                                  gfx::k_vertex_draw_expand_offset);
            zones.end(cb, v);
          }
        });
  };
  // One raster pass, one draw per view, each through a viewport at the origin of its own source
  // rectangle: a view rasterizes into its own region of the visibility buffer, in view-local
  // pixels, which is why none of the three rasterizers needed a line changed for multi-view.
  auto add_hw_draw = [&](u32 list, u32 run) {
    graph.add_pass(
        "hardware", gfx::PassKind::Raster,
        [&, list](gfx::PassBuilder& b) {
          b.render_area(raster_width, raster_height);
          b.write(rg_vis, gfx::Access::FragmentReadWrite);
          if (vertex_indexed) {  // arguments, records and indices, each one way
            b.read(rg_vertex_headers, gfx::Access::IndirectRead);
            b.read(rg_vertex_records, gfx::Access::VertexRead);
            b.read(rg_vertex_indices, gfx::Access::IndexRead);
          } else if (cull_on) {
            b.read(rg_args[list], gfx::Access::IndirectRead);
            b.read(rg_visible, vertex_path ? gfx::Access::VertexRead : gfx::Access::MeshRead);
          }
          {
            const gfx::Access stage = vertex_path ? gfx::Access::VertexRead : gfx::Access::MeshRead;
            if (deform_on) {
              b.read(rg_pool, stage);
              b.read(rg_slots, stage);
            }
            read_scene(b, stage, false);
            if (fading) b.read(rg_fade, gfx::Access::FragmentRead);  // the masked variants
            // whose fragment stage reads the mask tables too (R186 A4)
            if (masked_frame) read_scene(b, gfx::Access::FragmentRead, false);
          }
        },
        [&, list, run](gfx::CommandList cb, gfx::RenderGraph&) {
          // The opaque draw, then — in a frame with an alpha-tested material — the masked variants
          // over the same runs (renderer.md, "Alpha-tested geometry"): each keeps the pairs the
          // other collapses, so the two together draw every pair once.
          for (u32 variant = 0; variant < (masked_frame ? 2u : 1u); ++variant) {
            const bool masked = variant == 1;
            const gfx::PipelineHandle main_pipeline =
                vertex_path ? (masked ? pipelines.vertex_masked : pipelines.vertex)
                            : (masked ? pipelines.hardware_masked : pipelines.hardware);
            const gfx::PipelineHandle fallback_pipeline =
                masked ? pipelines.vertex_fallback_masked : pipelines.vertex_fallback;
            cb.bind_pipeline(gfx::BindPoint::Graphics, main_pipeline);
            bindless.bind(cb, gfx::BindPoint::Graphics);
            for (u32 v = 0; v < views; ++v) {
              zones.begin(cb, k_zone_hw, v);  // both draws are the view's hw time
              set_view_viewport(cb, 0, 0, view_frames[v].width, view_frames[v].height);
              cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0,
                                sizeof(gfx::ClusterDrawParams), &draws[v][run]);
              if (vertex_indexed) {
                // The run's triangles, indexed, then whatever its index budget had no room for
                // through the capacity draw — an empty draw unless something overflowed.
                const u64 header = scene.vertex_header_offset(v, run);
                cb.bind_index_buffer(scene.vertex_indices.buffer,
                                     scene.vertex_indices_offset(v, run), gfx::IndexType::Uint32);
                cb.draw_indexed_indirect(scene.vertex_headers.buffer, header, 1,
                                         sizeof(gfx::DrawIndexedIndirectArgs));
                cb.bind_pipeline(gfx::BindPoint::Graphics, fallback_pipeline);
                cb.draw_indirect(scene.vertex_headers.buffer,
                                 header + gfx::k_vertex_draw_fallback_offset, 1,
                                 sizeof(gfx::DrawIndirectArgs));
                if (v + 1 < views) {
                  cb.bind_pipeline(gfx::BindPoint::Graphics, main_pipeline);
                }
              } else if (vertex_path) {
                if (cull_on) {
                  cb.draw_indirect(scene.draw_args[list].buffer, view_frames[v].args_offset, 1,
                                   sizeof(u32) * 4);
                } else {
                  cb.draw(triangles_per_cluster * 3, leaf_count, 0, 0);
                }
              } else if (cull_on) {
                cb.draw_mesh_tasks_indirect(scene.draw_args[list].buffer,
                                            view_frames[v].args_offset, 1, sizeof(u32) * 3);
              } else {
                cb.draw_mesh_tasks(leaf_count, 1, 1);
              }
              zones.end(cb, v);
            }
          }
        });
  };
  // A view's whole pyramid, a dispatch at a time: one workgroup folds a 32 x 32 tile into six
  // mips through shared memory (hiz_build.slang), so a 15-mip pyramid is three dispatches rather
  // than fifteen, and only the boundaries between them need a barrier. The views are still built
  // one after another so that a view's Hi-Z is one timer zone.
  auto add_hiz = [&](u32 set) {
    for (u32 v = 0; v < views; ++v) {
      const ViewTarget& target = targets.views[v];
      for (u32 d = 0; d < target.hiz_dispatches; ++d) {
        gfx::HizParams* level =
            &targets.hiz_levels[target.level_base + set * target.hiz_dispatches + d];
        const u32 src_mip = gfx::hiz_dispatch_src_mip(d);
        const bool first = d == 0;
        const bool last = d + 1 == target.hiz_dispatches;
        *level = gfx::HizParams{};
        level->from_visibility = first ? 1u : 0u;
        level->src = first ? view_frames[v].vis_address
                           : targets.hiz.address + u64{target.hiz_offsets[src_mip]} * 4;
        level->pyramid = targets.hiz.address;
        level->width = target.width;
        level->height = target.height;
        level->src_mip = src_mip;
        level->src_offset = target.hiz_offsets[src_mip];
        level->levels = gfx::hiz_dispatch_levels(target.hiz_mips, d);
        // Only the dispatch that reads the visibility buffer can say what a tile holds, and its
        // workgroup is exactly a tile — and only the **last** build of the frame says it about
        // the buffer the resolve will read, so the build after pass 1 (`set` 0) writes no mask at
        // all rather than one nothing looks at.
        level->coverage =
            first && set == 1 ? targets.hiz.address + u64{target.coverage_offset} * 4 : 0;
        const u32 src_w = gfx::hiz_mip_extent(target.width, src_mip);
        const u32 src_h = gfx::hiz_mip_extent(target.height, src_mip);
        graph.add_pass(
            "hiz", gfx::PassKind::Compute,
            [&, first](gfx::PassBuilder& b) {
              if (first) b.read(rg_vis, gfx::Access::ComputeRead);
              b.write(rg_hiz, gfx::Access::ComputeReadWrite);
            },
            [&, level, first, last, v, src_w, src_h](gfx::CommandList cb, gfx::RenderGraph&) {
              if (first) timer.begin(cb, k_zone_names[k_zone_hiz][v]);
              cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.hiz.pipeline);
              cb.push_constants(pipelines.hiz.layout, gfx::ShaderStage::Compute, 0, sizeof(*level),
                                level);
              cb.dispatch(gfx::hiz_group_count(src_w), gfx::hiz_group_count(src_h), 1);
              if (last) timer.end(cb);
            });
      }
    }
  };

  // **The sun's cascaded shadow maps** (docs/subsystems/renderer.md, "Shadows"): each cascade's
  // light-view cull into its own run, the pool and the index expansion for those runs where the
  // path has them, and one depth-only raster pass that draws every cascade into its tile of the
  // atlas through the picture's own rasterizer. They run after the picture's passes and before the
  // resolve, which reads the atlas. Each stage is one graph pass with a loop over the cascades, as
  // the views' stages are, because the cascades write disjoint slices of the same buffers.
  auto add_shadow_maps = [&]() {
    const u32 count = runs_drawn;
    if (count == 0) return;
    cull_instances_->add_instance_pass(graph, k_shadow_cull_zones, CullRetest::none,
                                       params_[slot].address, views * 2, 1, count, gfx::RgBuffer{},
                                       cull_reads);
    graph.add_pass(
        "shadow cull", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          cull_instances_->declare_items(b);
          b.write(rg_shadow_args, gfx::Access::ComputeReadWrite);
          b.write(rg_visible, gfx::Access::ComputeWrite);
          read_scene(b, gfx::Access::ComputeRead, cull_table);  // the pair table (W6)
          if (fading) b.write(rg_fade, gfx::Access::ComputeWrite);
          if (vertex_indexed) {
            b.write(rg_vertex_headers, gfx::Access::ComputeReadWrite);
            b.write(rg_vertex_records, gfx::Access::ComputeWrite);
          }
          if (streaming) {  // a caster the camera cannot see still asks for its pages
            b.write(sb.used, gfx::Access::ComputeWrite);
            b.write(sb.requests, gfx::Access::ComputeWrite);
            b.write(sb.request_count, gfx::Access::ComputeReadWrite);
            b.write(sb.request_mask, gfx::Access::ComputeReadWrite);
          }
        },
        [&, count](gfx::CommandList cb, gfx::RenderGraph&) {
          const bool items = cull_instances_->active;  // R16, R173, as the camera's runs
          const gfx::ComputePipeline& cull = items ? pipelines.cull_items : pipelines.cull;
          cb.bind_pipeline(gfx::BindPoint::Compute, cull.pipeline);
          timer.begin(cb, "shadow cull");
          for (u32 c = 0; c < count; ++c) {
            const u64 block = params_[slot].address + sizeof(gfx::CullParams) * (views * 2 + c);
            cb.push_constants(cull.layout, gfx::ShaderStage::Compute, 0, sizeof(u64), &block);
            if (items)
              cull_instances_->dispatch_items(cb, views * 2 + c);
            else
              gfx::dispatch_folded(cb, gfx::cull_group_count(pair_count), device_->caps());
          }
          timer.end(cb);
        });
    if (deform_on) {
      // Over the dense list (R295) the one count, behind the allocator that wrote it.
      const auto add_args = [&, count]() {
        graph.add_pass(
            "shadow deform args",
            gfx::PassKind::Compute,  // folded (T165), first after the cull (W147)
            [&](gfx::PassBuilder& b) {
              b.read(dense ? rg_slots : rg_shadow_args, gfx::Access::ComputeRead);
              b.write(rg_deform_args, gfx::Access::ComputeWrite);
            },
            [&, count](gfx::CommandList cb, gfx::RenderGraph&) {
              const u64 args = scene.deform_args.address + scene.shadow_deform_args_offset(0);
              const u64 counts = dense ? dense_params[k_visible_runs].visible_count
                                       : scene.shadow_args.address + scene.shadow_args_offset(0) +
                                             u64{count_index} * sizeof(u32);
              record_fold_args(cb, pipelines.fold, counts, gfx::k_draw_args_bytes, args,
                               gfx::k_draw_args_bytes, dense ? 1u : count);
            });
      };
      if (!dense) add_args();
      // The cascades' entries of a deformed instance get pool blocks of their own, allocated after
      // the camera's and deformed by the same pass, so a moving character casts its pose.
      add_alloc("shadow", rg_shadow_args, &shadow_alloc);
      if (dense) add_args();
      graph.add_pass(
          "shadow deform", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.read(rg_shadow_args, gfx::Access::ComputeRead);
            b.read(rg_deform_args, gfx::Access::IndirectRead);
            b.read(rg_visible, gfx::Access::ComputeRead);
            b.read(rg_slots, gfx::Access::ComputeRead);
            b.write(rg_pool, gfx::Access::ComputeReadWrite);
            if (rg_static_cache.valid()) b.read(rg_static_cache, gfx::Access::ComputeRead);  // D3
            if (rg_normals.valid()) b.write(rg_normals, gfx::Access::ComputeReadWrite);      // D2
            for (const gfx::RgBuffer r : scene.water_live_reads(&graph))  // W192: as the pool's
              b.read(r, gfx::Access::ComputeRead);
            read_terrain(b);
            read_scene(b, gfx::Access::ComputeRead, false);
          },
          [&, count](gfx::CommandList cb, gfx::RenderGraph&) {
            cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.deform.pipeline);
            timer.begin(cb, "shadow");
            for (u32 c = 0; c < (dense ? 1u : count); ++c) {  // one over the dense list (R295)
              cb.push_constants(pipelines.deform.layout, gfx::ShaderStage::Compute, 0,
                                sizeof(gfx::DeformParams),
                                dense ? &dense_params[k_visible_runs] : &shadow_deform[c]);
              cb.dispatch_indirect(scene.deform_args.buffer, scene.shadow_deform_args_offset(c));
            }
            timer.end(cb);
          });
    }
    if (vertex_indexed) {
      graph.add_pass(
          "shadow expand", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            // The dispatch's arguments, then the count it finishes: the write is declared last so
            // the draw's read of the count gets its barrier (see add_expand).
            b.read(rg_vertex_headers, gfx::Access::IndirectRead);
            b.read(rg_shadow_args, gfx::Access::ComputeRead);  // the folded bound (T165)
            b.write(rg_vertex_headers, gfx::Access::ComputeReadWrite);
            b.read(rg_vertex_records, gfx::Access::ComputeRead);
            b.write(rg_vertex_indices, gfx::Access::ComputeWrite);
            read_scene(b, gfx::Access::ComputeRead, false);
          },
          [&, count](gfx::CommandList cb, gfx::RenderGraph&) {
            cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.expand.pipeline);
            timer.begin(cb, "shadow");
            for (u32 c = 0; c < count; ++c) {
              cb.push_constants(pipelines.expand.layout, gfx::ShaderStage::Compute, 0,
                                sizeof(gfx::VertexExpandParams), &shadow_expand[c]);
              cb.dispatch_indirect(
                  scene.vertex_headers.buffer,
                  scene.shadow_vertex_header_offset(c) + gfx::k_vertex_draw_expand_offset);
            }
            timer.end(cb);
          });
    }
    graph.add_pass(
        "shadow raster", gfx::PassKind::Raster,
        [&](gfx::PassBuilder& b) {
          // Reversed depth: the clear is the far end, 0, and the nearest caster to the light wins.
          b.depth_attachment(rg_atlas, gfx::LoadOp::Clear, 0.0f);
          if (vertex_indexed) {
            b.read(rg_vertex_headers, gfx::Access::IndirectRead);
            b.read(rg_vertex_records, gfx::Access::VertexRead);
            b.read(rg_vertex_indices, gfx::Access::IndexRead);
          } else {
            b.read(rg_shadow_args, gfx::Access::IndirectRead);
            b.read(rg_visible, vertex_path ? gfx::Access::VertexRead : gfx::Access::MeshRead);
          }
          const gfx::Access stage = vertex_path ? gfx::Access::VertexRead : gfx::Access::MeshRead;
          if (deform_on) {
            b.read(rg_pool, stage);
            b.read(rg_slots, stage);
          }
          read_scene(b, stage, false);
          if (fading) b.read(rg_fade, gfx::Access::FragmentRead);  // the masked variants
          // whose fragment stage reads the mask tables too (R186 A4)
          if (masked_shadows) read_scene(b, gfx::Access::FragmentRead, false);
        },
        [&, count](gfx::CommandList cb, gfx::RenderGraph&) {
          timer.begin(cb, "shadow");
          // The opaque casters, then the alpha-tested ones through the masked depth-only variants,
          // which write depth only where the mask keeps the pixel (renderer.md, "Alpha-tested
          // geometry").
          for (u32 variant = 0; variant < (masked_shadows ? 2u : 1u); ++variant) {
            const bool masked = variant == 1;
            const gfx::PipelineHandle main_pipeline =
                masked ? pipelines.shadow_masked : pipelines.shadow;
            const gfx::PipelineHandle fallback_pipeline =
                masked ? pipelines.shadow_fallback_masked : pipelines.shadow_fallback;
            cb.bind_pipeline(gfx::BindPoint::Graphics, main_pipeline);
            bindless.bind(cb, gfx::BindPoint::Graphics);
            for (u32 c = 0; c < count; ++c) {
              // Run c's tile of the atlas, flipped like every raster pass's viewport.
              const ShadowTile tile = shadow_run_tile(cascades_, lamp_maps_, shadow_map, c);
              set_view_viewport(cb, tile.x, tile.y, tile.side, tile.side);
              cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0,
                                sizeof(gfx::ClusterDrawParams), &shadow_draws[c]);
              if (vertex_indexed) {
                const u64 header = scene.shadow_vertex_header_offset(c);
                cb.bind_index_buffer(scene.vertex_indices.buffer,
                                     scene.shadow_vertex_indices_offset(c), gfx::IndexType::Uint32);
                cb.draw_indexed_indirect(scene.vertex_headers.buffer, header, 1,
                                         sizeof(gfx::DrawIndexedIndirectArgs));
                cb.bind_pipeline(gfx::BindPoint::Graphics, fallback_pipeline);
                cb.draw_indirect(scene.vertex_headers.buffer,
                                 header + gfx::k_vertex_draw_fallback_offset, 1,
                                 sizeof(gfx::DrawIndirectArgs));
                if (c + 1 < count) {
                  cb.bind_pipeline(gfx::BindPoint::Graphics, main_pipeline);
                }
              } else if (vertex_path) {
                cb.draw_indirect(scene.shadow_args.buffer, scene.shadow_args_offset(c), 1,
                                 sizeof(u32) * 4);
              } else {
                cb.draw_mesh_tasks_indirect(scene.shadow_args.buffer, scene.shadow_args_offset(c),
                                            1, sizeof(u32) * 3);
              }
            }
          }
          timer.end(cb);
        });
  };

  if (cull_on) add_cull(0, 0);
  if (deform_on) add_static_cache();
  if (deform_on) add_deform(0);
  // **The shadow casters' pool blocks** (renderer.md, "Shadows"): a deformed instance outside the
  // frustum — a skinned character, a `--deform` mesh, every terrain level — is a caster since
  // 2026-10-18, so the caster run (the software run, which a frame with casters never draws) is
  // allocated and deformed like a drawn run, behind run 0 on the same cursor, and its entries' CLAS
  // records read their own blocks. An entry the budget has no room for is not built at all
  // (`clas_records.slang`): a rest pose would cast where the pose does not.
  if (deform_on && casters) add_deform(gfx::k_caster_run);
  if (direct) {
    // The direct path is single-view by construction: it draws mesh shaders straight to color.
    const gfx::ClusterDrawParams* params = &draws[0][0];
    graph.add_pass(
        "direct", gfx::PassKind::Raster,
        [&](gfx::PassBuilder& b) {
          b.color_attachment(color, gfx::LoadOp::Clear, sky);
          b.depth_attachment(depth_target, gfx::LoadOp::Clear,
                             0.0f);  // reversed Z: far is 0
          if (cull_on) {
            b.read(rg_args[0], gfx::Access::IndirectRead);
            b.read(rg_visible, gfx::Access::MeshRead);
          }
          if (deform_on) {
            b.read(rg_pool, gfx::Access::MeshRead);
            b.read(rg_slots, gfx::Access::MeshRead);
          }
          read_scene(b, gfx::Access::MeshRead, false);
          if (fading) b.read(rg_fade, gfx::Access::FragmentRead);  // the masked variants
        },
        [&, params](gfx::CommandList cb, gfx::RenderGraph&) {
          timer.begin(cb, k_zone_names[k_zone_hw][0]);
          cb.bind_pipeline(gfx::BindPoint::Graphics, pipelines.direct);
          bindless.bind(cb, gfx::BindPoint::Graphics);
          cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0, sizeof(*params),
                            params);
          if (cull_on) {
            cb.draw_mesh_tasks_indirect(scene.draw_args[0].buffer, 0, 1, sizeof(u32) * 3);
          } else {
            cb.draw_mesh_tasks(leaf_count, 1, 1);
          }
          timer.end(cb);
        });
  } else {
    if (use_hw) {
      if (vertex_indexed) add_expand(0);
      add_hw_draw(0, 0);
    }
    if (occlusion) {
      add_hiz(0);
      add_cull(1, 1);
      if (deform_on) add_deform(1);
      if (vertex_indexed) add_expand(1);
      add_hw_draw(1, 1);
      add_hiz(1);
    }
    if (use_sw) {
      if (deform_on) add_deform(2);
      // Each view's block `{count, 1, 1, -}` becomes `{count, folded args}` (T165): the dispatch
      // reads its arguments one word on, and every reader of the count reads it where it was.
      graph.add_pass(
          "software args", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) { b.write(rg_sw_args, gfx::Access::ComputeReadWrite); },
          [&](gfx::CommandList cb, gfx::RenderGraph&) {
            const u64 at = scene.sw_args.address + view_frames[0].args_offset;
            record_fold_args(cb, pipelines.fold, at, gfx::k_draw_args_bytes, at + sizeof(u32),
                             gfx::k_draw_args_bytes, views);
          });
      graph.add_pass(
          "software", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.write(rg_vis, gfx::Access::ComputeReadWrite);
            b.read(rg_sw_args, gfx::Access::IndirectRead);
            b.read(rg_visible, gfx::Access::ComputeRead);
            if (deform_on) {
              b.read(rg_pool, gfx::Access::ComputeRead);
              b.read(rg_slots, gfx::Access::ComputeRead);
            }
            read_scene(b, gfx::Access::ComputeRead, false);
          },
          [&](gfx::CommandList cb, gfx::RenderGraph&) {
            cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.software.pipeline);
            for (u32 v = 0; v < views; ++v) {
              zones.begin(cb, k_zone_sw, v);
              cb.push_constants(pipelines.software.layout, gfx::ShaderStage::Compute, 0,
                                sizeof(gfx::ClusterDrawParams), &draws[v][2]);
              cb.dispatch_indirect(scene.sw_args.buffer, view_frames[v].args_offset + sizeof(u32));
              zones.end(cb, v);
            }
          });
    }
    if (rt_chain) {
      // The frame's cut becomes the frame's ray tracing geometry with no CPU in between: bucket
      // the visible entries by instance, prefix-sum the per-instance counts, emit the dense CLAS
      // records, build every CLAS in one command, build one cluster bottom-level structure per
      // instance, and top-level over them. The picture is traced against it under the ray path
      // and the shadow rays are traced against it whenever shadows are on, so the chain is the
      // same passes in the same order for both. Its dispatches cover every view's first run, and
      // with shadow casters every view's caster run as well — the bucketing pass reads both, the
      // emit pass covers the pair slots, which the casters share with the drawn pairs.
      // The bucketing; the ranges (R106) and past the capacity the cut and the kept scan (R174),
      // dispatched from words the ranges write, so a fitting frame runs no thread of them; the
      // emit pass. Cached variants (`record_*[1]`) on a frame that has the cache.
      const u32 variant = rt_cache ? 1u : 0u;
      constexpr u32 k_record_passes = 9;
      const gfx::ComputePipeline* record_passes[k_record_passes] = {
          &pipelines.records,
          &pipelines.record_count[variant],
          &pipelines.record_ranges[variant],
          &pipelines.record_keep_cut[variant],
          &pipelines.record_keep_ties[variant],
          &pipelines.record_keep_fine[variant],
          &pipelines.record_kept_count[variant],
          &pipelines.record_kept[variant],
          &pipelines.record_emit[variant]};
      const char* record_names[k_record_passes] = {"records",           "ranges count", "ranges",
                                                   "keep cut",          "keep ties",    "keep fine",
                                                   "ranges kept count", "ranges kept",  "emit"};
      const u32 union_groups = (views * pair_stride + gfx::k_cluster_records_workgroup - 1) /
                               gfx::k_cluster_records_workgroup;
      const u32 bucket_groups =
          ((casters ? 2u : 1u) * views * pair_stride + gfx::k_cluster_records_workgroup - 1) /
          gfx::k_cluster_records_workgroup;
      const u32 range_groups = gfx::cluster_ranges_groups(instance_count);
      const u32 record_groups[k_record_passes] = {
          bucket_groups, range_groups, range_groups, 0, 0, 0, 0, 0, union_groups};
      // Where the cut's and the kept passes' dispatches are (0 groups unless past the capacity).
      const u64 drop_args = gfx::cluster_ranges_drop_args(instance_count);
      const u64 kept_args = gfx::cluster_ranges_kept_args(instance_count);
      const bool keep_bounds = cull_instances_->active;
      for (u32 p = 0; p < k_record_passes; ++p) {
        const bool past = p >= 3 && p <= 7;  // dispatched from the drop words
        graph.add_pass(
            record_names[p], gfx::PassKind::Compute,
            [&, p, past](gfx::PassBuilder& b) {
              b.read(rg_args[0], gfx::Access::ComputeRead);
              if (casters) b.read(rg_sw_args, gfx::Access::ComputeRead);  // the casters' counts
              b.read(rg_visible, gfx::Access::ComputeRead);
              // A deformed entry's block: the emit pass points its record at it, and the bucketing
              // pass leaves out a caster the pool had no room for.
              if (deform_on) b.read(rg_slots, gfx::Access::ComputeRead);
              b.write(rt.slots, gfx::Access::ComputeReadWrite);
              // The cut and the kept passes take their sizes from it; the write is declared last.
              if (past) b.read(rt.instance_counts, gfx::Access::IndirectRead);
              b.write(rt.instance_counts, gfx::Access::ComputeReadWrite);
              if (p != 0) b.write(rt.records, gfx::Access::ComputeWrite);
              if (p == 8) b.write(rt.hit_entries, gfx::Access::ComputeWrite);
              // The cross-fade's splits, which keep a fading pair's record free of its micromap.
              if (p == 8 && record_params.omm_fade != 0) b.read(rg_fade, gfx::Access::ComputeRead);
              // The ranges' first dispatch clears the cache's words of the record count, the
              // rest write the others and the bottom-level records.
              if (p >= 1 && p <= 7) b.write(rt.record_count, gfx::Access::ComputeReadWrite);
              if (p == 2 || p == 7) b.write(rt.blas_records, gfx::Access::ComputeWrite);
              // The keep block (R174): the ranges key into it past the capacity, from the meshes'
              // spheres the instance pass measured; the cut reads and writes its histograms and cut
              // words, and the kept passes read the cut.
              if (p == 2 && keep_bounds)
                b.read(cull_instances_->rg_bounds, gfx::Access::ComputeRead);
              if (p >= 2 && p <= 7) {
                b.read(rt.keep, gfx::Access::ComputeRead);
                b.write(rt.keep, gfx::Access::ComputeReadWrite);
              }
              // The cache's look-ups: the ranges' first dispatch clears its counters and empties
              // its passes' dispatches; the emit pass addresses the resident references, lists the
              // pending ones, claims its misses and stamps what it draws, counting into the record
              // count's words and growing the dispatches.
              if (rt_cache && p == 1) {
                b.write(rt.cache_scratch, gfx::Access::ComputeReadWrite);
                b.write(rt.cache_args, gfx::Access::ComputeWrite);
              }
              if (rt_cache && p == 8) {
                b.write(rt.record_count, gfx::Access::ComputeReadWrite);
                b.write(rt.cache_keys, gfx::Access::ComputeReadWrite);
                b.write(rt.cache_stamps, gfx::Access::ComputeWrite);
                b.write(rt.cache_misses, gfx::Access::ComputeWrite);
                b.write(rt.cache_reference_keys, gfx::Access::ComputeWrite);
                b.write(rt.cache_references, gfx::Access::ComputeWrite);
                b.write(rt.cache_args, gfx::Access::ComputeReadWrite);
                b.write(rt.cache_scratch, gfx::Access::ComputeReadWrite);  // the misses' two ends
              }
              read_scene(b, gfx::Access::ComputeRead, false);
            },
            [&, p, past, record_passes, record_names, record_groups, drop_args, kept_args](
                gfx::CommandList cb, gfx::RenderGraph&) {
              // The cut and the kept scan after it are their own zone, "ranges drop" (R130: one
              // zone over every pass past the ranges could not say where a frame past its
              // capacity spent its time; the name stays, R174, over the passes that replaced the
              // walk).
              if (p == 0 || p == 1 || p == 3 || p == 8)
                timer.begin(cb, p == 1 ? "ranges" : p == 3 ? "ranges drop" : record_names[p]);
              cb.bind_pipeline(gfx::BindPoint::Compute, record_passes[p]->pipeline);
              cb.push_constants(record_passes[p]->layout, gfx::ShaderStage::Compute, 0,
                                sizeof(record_params), &record_params);
              if (past) {
                cb.dispatch_indirect(scene.instance_counts.buffer,
                                     p == 3 || p == 5 ? drop_args : kept_args);
              } else if (p == 0 || p == 8) {  // a thread an entry: folded (T160)
                gfx::dispatch_folded(cb, record_groups[p], device_->caps());
              } else {
                cb.dispatch(record_groups[p], 1, 1);
              }
              // "ranges" ends with its scan, "ranges drop" with the kept scan.
              if (p == 0 || p == 2 || p == 7 || p == 8) timer.end(cb);
            });
      }  // **The resident cluster structure cache** (renderer.md, "The resident cluster structure
      // cache"; clas_records.slang): the slot scan and the eviction, the misses' slots and records
      // — and, for a miss the cache has no slot for, its record in the frame's own set (R114) —
      // three dispatches, a pass each so the graph orders them, each taking its size from the args
      // block the emit pass grew (R106), so a frame that misses nothing walks no slot; timed as one
      // zone, "cache" — and then the misses' build, into their slots, whose count is the record
      // count's word 7: zero on a frame that drew nothing new. The pending references' addresses
      // come after the frame's own build, below, which decides where the misses built there are.
      static constexpr const char* k_cache_names[4] = {"cache scan", "cache evict", "cache assign",
                                                       "cache references"};
      static constexpr u32 k_cache_args[4] = {
          gfx::k_cluster_cache_args_scan, gfx::k_cluster_cache_args_evict,
          gfx::k_cluster_cache_args_assign, gfx::k_cluster_cache_args_references};
      // **The small slot class** (R268; renderer.md, "The cache's slots by size"): the same passes
      // over its own block, the same buffers past the first block's, so the graph's declarations
      // are the first's; its push block names its block. 0 with one class: nothing more recorded.
      const u64 small_cache = rt_cache ? scene.rt_cache_small_tables_address(slot) : 0;
      const bool two_classes = small_cache != 0;
      static constexpr const char* k_cache_small_names[4] = {
          "cache scan small", "cache evict small", "cache assign small", "cache references small"};
      const auto add_cache_pass = [&](u32 k, bool small_class) {
        const u64 args_offset = small_class ? scene.rt_cache_small_args_offset : 0;
        graph.add_pass(
            small_class ? k_cache_small_names[k] : k_cache_names[k], gfx::PassKind::Compute,
            [&, k](gfx::PassBuilder& b) {
              b.read(rt.cache_args, gfx::Access::IndirectRead);
              if (k == 3) {
                b.read(rt.cache_args, gfx::Access::ComputeRead);  // the pending count
                // The addresses of the misses the frame built itself (R114).
                b.read(rt.clas_addresses, gfx::Access::ComputeRead);
              }
              b.write(rt.record_count, gfx::Access::ComputeReadWrite);
              b.write(rt.cache_scratch, gfx::Access::ComputeReadWrite);
              b.write(rt.cache_keys, gfx::Access::ComputeReadWrite);
              b.write(rt.cache_owners, gfx::Access::ComputeReadWrite);
              b.write(rt.cache_stamps, gfx::Access::ComputeReadWrite);
              b.write(rt.cache_free, gfx::Access::ComputeReadWrite);
              b.read(rt.cache_misses, gfx::Access::ComputeRead);
              if (k == 2) {
                b.write(rt.cache_miss_records, gfx::Access::ComputeWrite);
                b.write(rt.cache_miss_destinations, gfx::Access::ComputeWrite);
                // A miss without a slot is appended to the frame's own records (R114).
                b.write(rt.records, gfx::Access::ComputeWrite);
                read_scene(b, gfx::Access::ComputeRead, false);  // the cluster table (R186 A2)
              }
              if (k == 3) {
                b.read(rt.cache_reference_keys, gfx::Access::ComputeRead);
                b.write(rt.cache_references, gfx::Access::ComputeReadWrite);
              }
            },
            // By value: the body runs at the graph's execute, after these locals' block has closed.
            [&, k, small_class, args_offset, small_cache, two_classes](gfx::CommandList cb,
                                                                       gfx::RenderGraph&) {
              gfx::ClusterRecordParams params = record_params;
              if (small_class) params.cache = small_cache;
              // The "cache" zones as before, over both classes' passes where there are two (R268):
              // the first opens each, the last of the class order closes it.
              const bool begins = !small_class && (k == 0 || k == 3);
              const bool ends = (k == 2 || k == 3) && (small_class || !two_classes);
              if (begins) timer.begin(cb, "cache");
              cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.cache[k].pipeline);
              cb.push_constants(pipelines.cache[k].layout, gfx::ShaderStage::Compute, 0,
                                sizeof(params), &params);
              cb.dispatch_indirect(scene.rt_cache_buffers.args.buffer,
                                   args_offset + u64{k_cache_args[k]} * sizeof(u32));
              if (ends) timer.end(cb);
            });
      };
      if (rt_cache) {
        // R268: the scans, then the evictions, of both classes before either assign pass, which
        // reads both blocks' free counts to place the misses past the slots in the frame's set;
        // the first block's assign writes the frame's totals, the small one's after it.
        for (u32 k = 0; k < 3; ++k) {
          add_cache_pass(k, false);
          if (two_classes) add_cache_pass(k, true);
        }
        graph.add_pass(
            "clas cache", gfx::PassKind::Compute,
            [&](gfx::PassBuilder& b) {
              b.read(rt.cache_miss_records, gfx::Access::AccelerationBuildRead);
              b.read(rt.cache_miss_destinations, gfx::Access::AccelerationBuildRead);
              b.read(rt.record_count, gfx::Access::AccelerationBuildRead);
              if (two_classes) b.read(rt.cache_scratch, gfx::Access::AccelerationBuildRead);
              b.write(rt.cache_slots, gfx::Access::AccelerationBuildWrite);
              b.write(rt.scratch, gfx::Access::AccelerationBuildWrite);  // R186 D1
              read_scene(b, gfx::Access::AccelerationBuildRead, false);
            },
            [&, two_classes](gfx::CommandList cb, gfx::RenderGraph&) {
              // Explicit destinations: each miss into the slot `cache assign` gave it, the count
              // the record count's word 7, which is zero on a frame that drew nothing new — with
              // two classes, the first block's own (R268), word 7 being both classes'.
              timer.begin(cb, "clas cache");
              gfx::build_cluster_set_explicit(
                  cb, scene.rt_cache_limits, scene.rt_cache_buffers.miss_records.address,
                  two_classes ? scene.rt_cache_first_count
                              : scene.record_count.address + 7 * sizeof(u32),
                  scene.rt_cache_buffers.miss_destinations.address, scene.rt_scratch,
                  scene.rt_cache_alignment);
              timer.end(cb);
            });
        // The small class's misses (R268): its own build, under its own limits — a cluster of it
        // is built as the driver sizes a set of that most, which is what its slot holds — its own
        // pass, since the two builds share the scratch and the graph orders them.
        if (two_classes) {
          graph.add_pass(
              "clas cache small", gfx::PassKind::Compute,
              [&](gfx::PassBuilder& b) {
                b.read(rt.cache_miss_records, gfx::Access::AccelerationBuildRead);
                b.read(rt.cache_miss_destinations, gfx::Access::AccelerationBuildRead);
                b.read(rt.cache_scratch, gfx::Access::AccelerationBuildRead);
                b.write(rt.cache_slots, gfx::Access::AccelerationBuildWrite);
                b.write(rt.scratch, gfx::Access::AccelerationBuildWrite);
                read_scene(b, gfx::Access::AccelerationBuildRead, false);
              },
              [&](gfx::CommandList cb, gfx::RenderGraph&) {
                timer.begin(cb, "clas cache small");
                gfx::build_cluster_set_explicit(
                    cb, scene.rt_cache_small_limits, scene.rt_cache_small_records,
                    scene.rt_cache_small_count, scene.rt_cache_small_destinations, scene.rt_scratch,
                    scene.rt_cache_alignment);
                timer.end(cb);
              });
        }
      }
      // Each chunk's count, after every pass that moves the built count (the cache's assign pass
      // raises it for the misses the frame builds itself). One chunk reads the built count itself.
      if (clas_chunks > 1) {
        graph.add_pass(
            "clas chunks", gfx::PassKind::Compute,
            [&](gfx::PassBuilder& b) {
              b.read(rt.record_count, gfx::Access::ComputeRead);
              b.write(rt.clas_chunk_counts, gfx::Access::ComputeWrite);
            },
            [&](gfx::CommandList cb, gfx::RenderGraph&) {
              cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.clas_chunks.pipeline);
              cb.push_constants(pipelines.clas_chunks.layout, gfx::ShaderStage::Compute, 0,
                                sizeof(chunk_params), &chunk_params);
              cb.dispatch(1, 1, 1);
            });
      }
      for (u32 k = 0; k < clas_chunks; ++k) {
        graph.add_pass(
            "clas", gfx::PassKind::Compute,
            [&, k](gfx::PassBuilder& b) {
              b.read(rt.records, gfx::Access::AccelerationBuildRead);
              b.read(rt.record_count, gfx::Access::AccelerationBuildRead);
              if (clas_chunks > 1) b.read(rt.clas_chunk_counts, gfx::Access::AccelerationBuildRead);
              // After the cache's build and the chunk before, which share the scratch: declared,
              // so the barrier between two builds names its read and write (R186 D1).
              if (rt_cache) b.read(rt.cache_slots, gfx::Access::AccelerationBuildRead);
              b.write(rt.scratch, gfx::Access::AccelerationBuildWrite);
              if (deform_on) {
                b.read(rg_pool, gfx::Access::AccelerationBuildRead);
                b.read(rg_slots, gfx::Access::AccelerationBuildRead);
              }
              b.write(rt.clas_chunks[k], gfx::Access::AccelerationBuildWrite);
              b.write(rt.clas_addresses, gfx::Access::AccelerationBuildWrite);
              b.write(rt.clas_sizes, gfx::Access::AccelerationBuildWrite);
              read_scene(b, gfx::Access::AccelerationBuildRead, false);
            },
            [&, k](gfx::CommandList cb, gfx::RenderGraph&) {
              // The same command either way: a set created with `instantiate` runs the instantiate
              // op over the template records the emit pass wrote. Chunk k's records are the dense
              // ones from `k * chunk_clusters` on, and its addresses the same entries of the set's.
              if (k == 0) timer.begin(cb, "clas");
              const gfx::ClusterSet& chunk = scene.rt_chunk(k);
              const u64 stride = chunk.limits.instantiate ? gfx::k_cluster_instantiate_record_bytes
                                                          : gfx::k_cluster_build_record_bytes;
              const u32 first = k * chunk_params.chunk_clusters;
              gfx::build_cluster_chunk(
                  cb, chunk, scene.clas_set, first, scene.records.address + u64{first} * stride,
                  clas_chunks > 1 ? scene.clas_chunk_counts.address + u64{k} * sizeof(u32)
                                  : scene.record_count.address,
                  scene.rt_scratch);
              if (k + 1 == clas_chunks) timer.end(cb);
            });
      }
      // Every pending reference's address — a slot's, or for a miss the frame built itself the
      // address its build just wrote (R114) — before the bottom-level build reads them; timed with
      // the cache's other passes.
      if (rt_cache) {
        add_cache_pass(3, false);
        if (two_classes) add_cache_pass(3, true);  // the small class's pending references (R268)
      }
      // **Only the instances that reference anything are built** (R143; tlas_references.slang,
      // `blas_compact_main`): the ranges' per-instance records, without the empty ones, and their
      // count in the record count's word 12, which the build reads. Timed with the build, as
      // "blas": it is part of what the build costs now.
      graph.add_pass(
          "blas compact", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.read(rt.blas_records, gfx::Access::ComputeRead);
            b.write(rt.blas_dense, gfx::Access::ComputeWrite);
            b.write(rt.blas_slots, gfx::Access::ComputeWrite);
            b.write(rt.record_count, gfx::Access::ComputeReadWrite);
          },
          [&](gfx::CommandList cb, gfx::RenderGraph&) {
            timer.begin(cb, "blas");
            cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.blas_compact.pipeline);
            cb.push_constants(pipelines.blas_compact.layout, gfx::ShaderStage::Compute, 0,
                              sizeof(gfx::TlasReferenceParams), &tlas_references);
            cb.dispatch((tlas_record_count + gfx::k_tlas_references_workgroup - 1) /
                            gfx::k_tlas_references_workgroup,
                        1, 1);
          });
      graph.add_pass(
          "blas", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.read(rt.blas_dense, gfx::Access::AccelerationBuildRead);
            b.read(rt.record_count, gfx::Access::AccelerationBuildRead);
            b.read(rt.clas_addresses, gfx::Access::AccelerationBuildRead);
            read_clas(b, gfx::Access::AccelerationBuildRead);
            if (rt_cache) {
              b.read(rt.cache_references, gfx::Access::AccelerationBuildRead);
              b.read(rt.cache_slots, gfx::Access::AccelerationBuildRead);
            }
            b.write(rt.blas_data, gfx::Access::AccelerationBuildWrite);
            b.write(rt.blas_addresses, gfx::Access::AccelerationBuildWrite);
            b.write(rt.scratch, gfx::Access::AccelerationBuildWrite);  // R186 D1
          },
          [&](gfx::CommandList cb, gfx::RenderGraph&) {
            // Every instance's structure in **one** build, packed into one buffer by the driver
            // (gfx::ClusterBlasSet). It used to be a build per instance, each waiting for the last
            // because they shared the scratch — 90 of them a frame on the desert overlook.
            gfx::build_cluster_blas_set(
                cb, scene.blas_set, scene.blas_dense.address,
                scene.record_count.address + u64{gfx::k_cluster_record_count_blas} * sizeof(u32),
                scene.rt_scratch);
            timer.end(cb);
          });
      // Each instance's bottom-level address, which the build just decided, into the reference
      // field of its top-level record: one dispatch, a thread an instance (tlas_references.slang).
      // Until 2026-10-04 it was one copy of `instance_count` eight-byte regions, which the driver
      // encodes region by region on this thread — 47,849 of them on the endless desert, 3 ms of a
      // 3.5 ms frame and every spike past 8 ms
      // (docs/experiments/frame-thread-spikes-2026-10-04.md).
      graph.add_pass(
          "tlas instances", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.read(rt.blas_addresses, gfx::Access::ComputeRead);
            b.read(rt.blas_slots, gfx::Access::ComputeRead);  // an instance's place in the build
            // The scene's instance records, which a frame that turns a terrain slot on, moves a
            // record or writes a table set writes (R186 A2).
            read_scene(b, gfx::Access::ComputeRead, false);
            b.write(rt.instances, gfx::Access::ComputeReadWrite);  // reads its mask word
          },
          [&](gfx::CommandList cb, gfx::RenderGraph&) {
            cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.tlas_references.pipeline);
            cb.push_constants(pipelines.tlas_references.layout, gfx::ShaderStage::Compute, 0,
                              sizeof(gfx::TlasReferenceParams), &tlas_references);
            cb.dispatch((tlas_record_count + gfx::k_tlas_references_workgroup - 1) /
                            gfx::k_tlas_references_workgroup,
                        1, 1);
          });
      graph.add_pass(
          "tlas", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.read(rt.blas_data, gfx::Access::AccelerationBuildRead);
            b.read(rt.instances, gfx::Access::AccelerationBuildRead);
            b.write(rt.tlas, gfx::Access::AccelerationBuildWrite);
            b.write(rt.scratch, gfx::Access::AccelerationBuildWrite);  // R186 D1
          },
          [&](gfx::CommandList cb, gfx::RenderGraph&) {
            timer.begin(cb, "tlas");
            gfx::build_tlas(cb, scene.tlas, scene.rt_instances.address, tlas_record_count,
                            gfx::k_build_fast_trace, scene.rt_scratch);
            timer.end(cb);
          });
    }
    if (reflect_far_on) {  // R260: the far field's top level, built when stale (R276)
      far_rg = add_reflect_far_passes(
          graph, timer, scene.reflect_far(), pipelines.tlas_references,
          reflect_far_references(scene.reflect_far(), scene.instances.address, gpu_eye),
          [](void* user, gfx::PassBuilder& b) {
            (*static_cast<decltype(read_scene)*>(user))(b, gfx::Access::ComputeRead, false);
          },
          &read_scene);
    }
    if (ray_path) {
      graph.add_pass(
          "trace", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.read(rt.tlas, gfx::Access::RayQueryRead);
            b.read(rt.hit_entries, gfx::Access::ComputeRead);
            b.read(rt.blas_data, gfx::Access::RayQueryRead);
            read_clas(b, gfx::Access::RayQueryRead);
            if (rt_cache) b.read(rt.cache_slots, gfx::Access::RayQueryRead);
            b.read(rg_visible, gfx::Access::ComputeRead);  // a hit's entry -> its pair, the id
            if (fading) b.read(rg_fade, gfx::Access::ComputeRead);
            b.write(rg_vis, gfx::Access::ComputeWrite);
            read_scene(b, gfx::Access::ComputeRead, false);
          },
          [&](gfx::CommandList cb, gfx::RenderGraph&) {
            cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.trace.pipeline);
            bindless.bind(cb, gfx::BindPoint::Compute);
            for (u32 v = 0; v < views; ++v) {
              zones.begin(cb, k_zone_trace, v);
              cb.push_constants(pipelines.trace.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                                &view_frames[v].ray_address);
              cb.dispatch(gfx::ray_visibility_group_count(view_frames[v].width),
                          gfx::ray_visibility_group_count(view_frames[v].height), 1);
              zones.end(cb, v);
            }
          });
    }
    if (drawn_only) {  // R226: the untraced entries by the rasterizer, over the trace's words
      const DrawnOnlyInputs in{&draws[0][0], k_visible_runs, views,     rg_vis,
                               rg_args[0],   rg_visible,     rg_pool,   rg_slots,
                               rg_fade,      deform_on,      fading,
                               [](void* user, gfx::PassBuilder& b, gfx::Access access) {
                                 (*static_cast<decltype(read_scene)*>(user))(b, access, false);
                               },
                               &read_scene};
      add_drawn_only_pass(graph, in);
    }
    // **The occlusion term's Hi-Z** (R118): from the frame's finished visibility buffer — traced,
    // rasterized, or both — for the next frame's cull pass, as the two-pass scheme's second build
    // is. It writes no tile mask: the resolve reads one only under two-pass occlusion culling.
    if (hiz_lod) add_hiz(0);
    hiz_lod_built_ = hiz_lod;
    if (csm) add_shadow_maps();
    // The sky (sky.h, sky_luts.slang): the scene's two tables on its first frame, then on a frame
    // whose block moved the sky from the eye and the air to a surface, and the frame's sums: all
    // four under one zone, "sky", the frame's and no view's. One small compute dispatch each. A sky
    // with a glow (W350) adds its transfer to the first frame and its rows before the view.
    if (sky_on) {
      // `reads_back`: the pass reads what it writes (the glow's rows read its transfer).
      auto add_sky = [&](const char* name, const gfx::SkyPush* push,
                         const gfx::ComputePipeline& pipeline, u32 gx, u32 gy, gfx::RgBuffer write,
                         gfx::RgBuffer read_a, gfx::RgBuffer read_b, gfx::RgBuffer read_c,
                         bool reads_back) {
        graph.add_pass(
            name, gfx::PassKind::Compute,
            [&, write, read_a, read_b, read_c, reads_back](gfx::PassBuilder& b) {
              if (read_a.valid()) b.read(read_a, gfx::Access::ComputeRead);
              if (read_b.valid()) b.read(read_b, gfx::Access::ComputeRead);
              if (read_c.valid()) b.read(read_c, gfx::Access::ComputeRead);
              b.write(write,
                      reads_back ? gfx::Access::ComputeReadWrite : gfx::Access::ComputeWrite);
            },
            [&, gx, gy, push, p = &pipeline](gfx::CommandList cb, gfx::RenderGraph&) {
              timer.begin(cb, "sky");
              cb.bind_pipeline(gfx::BindPoint::Compute, p->pipeline);
              cb.push_constants(p->layout, gfx::ShaderStage::Compute, 0, sizeof(gfx::SkyPush),
                                push);
              cb.dispatch(gx, gy, 1);
              timer.end(cb);
            });
      };
      auto groups = [](u32 extent) { return (extent + 7) / 8; };
      if (!sky_.tables_built()) {  // a zone a table: `k_sky_load_table_zones` (timer_room.h)
        add_sky("sky transmittance", &sky_push, sky_.transmittance_pipeline,
                groups(gfx::k_sky_transmittance_width), groups(gfx::k_sky_transmittance_height),
                sb_sky.transmittance, {}, {}, {}, false);
        add_sky("sky multiscatter", &sky_push, sky_.multiscatter_pipeline,
                groups(gfx::k_sky_multiscatter_size), groups(gfx::k_sky_multiscatter_size),
                sb_sky.multiscatter, sb_sky.transmittance, {}, {}, false);
        if (sky_.has_glow())
          add_sky("sky glow transfer", &transfer_push, sky_.glow_transfer_pipeline, 1, 1,
                  sb_sky.glow, sb_sky.transmittance, {}, {}, false);
        sky_.set_tables_built();
      }
      if (sky_tables) {  // R284: only when their block moved (sky.h, `take_frame_tables`)
        if (sky_push.glow.table != 0)
          add_sky("sky glow", &sky_push, sky_.glow_pipeline,
                  (gfx::k_sky_glow_threads + gfx::k_sky_glow_group - 1) / gfx::k_sky_glow_group, 1,
                  sb_sky.glow, sb_sky.transmittance, {}, {}, true);
        add_sky("sky view", &sky_push, sky_.view_pipeline, groups(gfx::k_sky_view_width),
                groups(gfx::k_sky_view_height), sb_sky.view, sb_sky.transmittance,
                sb_sky.multiscatter, sb_sky.glow, false);
        add_sky("sky aerial", &sky_push, sky_.aerial_pipeline, groups(gfx::k_sky_aerial_width),
                groups(gfx::k_sky_aerial_height), sb_sky.aerial, sb_sky.transmittance,
                sb_sky.multiscatter, sb_sky.glow, false);
        add_sky("sky frame", &sky_push, sky_.frame_pipeline, 1, 1, sb_sky.frame, sb_sky.view,
                sb_sky.transmittance, {}, false);
      }
    }
    // **The motion pass** (motion_pass.h; gfx.md, "Motion from the visibility buffer"; R154): one
    // thread a pixel over the finished visibility buffer. Its body is the pass's own; what it reads
    // is named here, where the frame's buffers are. `renderer.motion.place` (R343, R359; a
    // diagnostic, today's order by default; frame-waits-on-the-card.md §16) records it after the
    // indirect light's section or after the resolve instead, which draws the same bytes: it reads
    // the visibility, the pair-to-entry table, the pools, the scene and (with no pair table) the
    // visible list's entries, and writes only the motion buffer and its depth, which nothing reads
    // before the frame's registered passes. Between its places the half sun pass and the cache's
    // write only `rg_half`, `rg_gi` and `rg_stats`; the resolve's classes write only their depth,
    // and the resolve its colour target and, of the visible list, only the counts behind its last
    // entry (`light_cap_offset`, the reflection rays' word), which the motion pass never reads.
    auto add_motion = [&] {
      graph.add_pass(
          "motion", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.read(rg_vis, gfx::Access::ComputeRead);
            if (cull_on) b.read(rg_pair_entries, gfx::Access::ComputeRead);
            // `motion.slang` reads the list's entries only where the scene has no pair table.
            if (scene.pair_table.address == 0) b.read(rg_visible, gfx::Access::ComputeRead);
            if (motion_pool) {
              b.read(rg_pool, gfx::Access::ComputeRead);
              b.read(rg_prev_pool, gfx::Access::ComputeRead);
              b.read(rg_slots, gfx::Access::ComputeRead);
            }
            read_scene(b, gfx::Access::ComputeRead, true);
            b.write(rg_motion, gfx::Access::ComputeWrite);
            if (rg_motion_depth.valid()) b.write(rg_motion_depth, gfx::Access::ComputeWrite);
          },
          [&](gfx::CommandList cb, gfx::RenderGraph&) {
            motion_->record(cb, pipelines.motion, timer, slot);
          });
    };
    const MotionPlace motion_place = resolved_.motion_place;
    const bool motion_after_gi = motion_on && gi_on && motion_place == MotionPlace::AfterLight;
    const bool motion_after_resolve = motion_on && motion_place == MotionPlace::AfterResolve;
    if (motion_on && !motion_after_gi && !motion_after_resolve) add_motion();
    // **The half-rate sun pass** (R126; renderer.md, "A shading rate by region"): one thread per
    // 2x2 block of each view's half-rate columns, reading the view's own resolve block, tracing the
    // sun's ray from the block's top-left pixel where the block holds one pair, and writing an
    // answer per block that the resolve takes instead of tracing. A pass of its own, not three
    // lanes of a quad masked off, because a masked lane saves no warp time. **The sun pass** (R283,
    // docs/experiments/resolve-in-passes.md) is the same pass at every pixel, a thread a pixel and
    // a bit a pixel, recorded here in its place, timed in the same bucket — or, where the half pass
    // also runs (R288), after it.
    // What both passes, and the water's reflection (R380), read: the visibility, what a receiver's
    // reconstruction reads, and the frame's structures. Called by each setup, which runs here; no
    // body holds it.
    const auto sun_reads = [&](gfx::PassBuilder& b) {
      b.read(rg_vis, gfx::Access::ComputeRead);
      if (cull_on && deform_on) b.read(rg_pair_entries, gfx::Access::ComputeRead);
      if (occlusion) b.read(rg_hiz, gfx::Access::ComputeRead);  // the tiles' coverage
      if (deform_on) {
        b.read(rg_pool, gfx::Access::ComputeRead);
        b.read(rg_slots, gfx::Access::ComputeRead);
      }
      // A deformed receiver's normals (D2), which the reconstruction reads as the resolve does:
      // undeclared, the pass read them before the frame's normal pass had finished (R283).
      if (rg_normals.valid()) b.read(rg_normals, gfx::Access::ComputeRead);
      read_scene(b, gfx::Access::ComputeRead, true);
      if (fading) b.read(rg_fade, gfx::Access::ComputeRead);
      b.read(rg_visible, gfx::Access::ComputeRead);  // a masked candidate's pair (R186 A1)
      b.read(rt.tlas, gfx::Access::RayQueryRead);
      b.read(rt.hit_entries, gfx::Access::ComputeRead);
      b.read(rt.blas_data, gfx::Access::RayQueryRead);
      read_clas(b, gfx::Access::RayQueryRead);
      if (rt_cache) b.read(rt.cache_slots, gfx::Access::RayQueryRead);
    };
    if (half_on || sun_on || water_reflect_on)
      rg_half = graph.import_buffer("half sun", targets_.half);
    const bool alternate = sun_on && sun_alternate_ != nullptr;  // R162
    if (alternate)
      sun_alternate_->begin(graph, slot, motion_on && !motion_after_gi && !motion_after_resolve);
    if (half_on || sun_on) {
      // The half pass where it runs; else the sun pass alone, R283's frame as it was.
      graph.add_pass(
          "half sun", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            sun_reads(b);
            if (alternate && !half_on) sun_alternate_->declare(b, rg_motion, rg_motion_depth);
            b.write(rg_half, gfx::Access::ComputeWrite);
          },
          [&](gfx::CommandList cb, gfx::RenderGraph&) {
            const gfx::ComputePipeline& pass = half_on ? pipelines.half_sun : pipelines.sun_pass;
            cb.bind_pipeline(gfx::BindPoint::Compute, pass.pipeline);
            bindless.bind(cb, gfx::BindPoint::Compute);
            timer.begin(cb, "half sun");
            for (u32 v = 0; v < views && !half_on; ++v)
              dispatch_sun_pass(cb, v, view_frames[v].resolve_address, view_frames[v].width,
                                view_frames[v].height);
            for (u32 v = 0; v < views && half_on; ++v) {
              if (half_windows[v].columns == 0) continue;
              cb.push_constants(pipelines.half_sun.layout, gfx::ShaderStage::Compute, 0,
                                sizeof(u64), &view_frames[v].resolve_address);
              const u32 rows = (view_frames[v].height + 1) / 2;
              cb.dispatch((half_windows[v].columns + gfx::k_half_sun_workgroup - 1) /
                              gfx::k_half_sun_workgroup,
                          (rows + gfx::k_half_sun_workgroup - 1) / gfx::k_half_sun_workgroup, 1);
            }
            timer.end(cb);
          });
      // **The sun pass beside the half pass** (R288): a pass of its own after it, because it reads
      // the blocks the half pass wrote (`half_sun_answer`) to leave the pixels they answer alone,
      // and the graph orders that read behind the write; it writes only the mask behind the
      // blocks. Timed in the same bucket, so `gpu_half_sun` is the two together.
      if (half_on && sun_on) {
        graph.add_pass(
            "sun pass", gfx::PassKind::Compute,
            [&](gfx::PassBuilder& b) {
              sun_reads(b);
              if (alternate) sun_alternate_->declare(b, rg_motion, rg_motion_depth);
              b.write(rg_half, gfx::Access::ComputeReadWrite);
            },
            [&](gfx::CommandList cb, gfx::RenderGraph&) {
              cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.sun_pass.pipeline);
              bindless.bind(cb, gfx::BindPoint::Compute);
              timer.begin(cb, "half sun");
              for (u32 v = 0; v < views; ++v)
                dispatch_sun_pass(cb, v, view_frames[v].resolve_address, view_frames[v].width,
                                  view_frames[v].height);
              timer.end(cb);
            });
      }
    }
    // **Indirect light: the world-space cache** (R69; renderer.md, "Indirect light: the
    // world-space cache"): every view's sample pass — its sampled pixels touch their cells and
    // trace a ray each against this frame's structures, adding to the cells' frame sums — then one
    // fold over the cells, before the resolve reads them. A section of its own: nothing else in
    // the frame reads or writes the cache.
    if (gi_on) {
      rg_gi = graph.import_buffer("gi cache", gi_cache_);
      // The fold over the cells, as one step's push block gives it: the cache's first frame clears
      // with it, every step folds with it, and the frame's last counts what it keeps.
      // **Every pass here reads what the one before wrote, and declares the read**: a barrier
      // orders a write before the accesses it names and no others (renderer.md, "Main's three").
      auto fold_pass = [&](const char* name, u32 step, u32 step_flags, bool timed) {
        graph.add_pass(
            name, gfx::PassKind::Compute,
            [&](gfx::PassBuilder& b) { b.write(rg_gi, gfx::Access::ComputeReadWrite); },
            [&, step, step_flags, timed](gfx::CommandList cb, gfx::RenderGraph&) {
              cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.gi_fold.pipeline);
              bindless.bind(cb, gfx::BindPoint::Compute);
              if (timed) timer.begin(cb, "gi fold");
              const gfx::GiStepPush push{view_frames[0].resolve_address, step, step_flags};
              cb.push_constants(pipelines.gi_fold.layout, gfx::ShaderStage::Compute, 0,
                                sizeof(push), &push);
              const u64 groups = (u64{gi_count_} + gfx::k_gi_workgroup - 1) / gfx::k_gi_workgroup;
              cb.dispatch(static_cast<u32>(std::min<u64>(groups, gfx::k_gi_dispatch_pitch)),
                          static_cast<u32>((groups + gfx::k_gi_dispatch_pitch - 1) /
                                           gfx::k_gi_dispatch_pitch),
                          1);
              if (timed) timer.end(cb);
            });
      };
      if (gi_clear) fold_pass("gi clear", 0, gfx::k_gi_step_reset, false);
      // The frame's steps (stage 5): the pre-roll's pairs, untimed, then the frame's own, which
      // `gi sample` and `gi fold` time as they always did.
      for (u32 step = 0; step < gi_steps; ++step) {
        const bool last_step = step + 1 == gi_steps;
        // What the sample pass reads, and the pass over its hits (R564) with it.
        const auto gi_reads = [&](gfx::PassBuilder& b) {
          b.read(rg_vis, gfx::Access::ComputeRead);
          if (cull_on && deform_on) b.read(rg_pair_entries, gfx::Access::ComputeRead);
          if (occlusion) b.read(rg_hiz, gfx::Access::ComputeRead);
          if (deform_on) {
            b.read(rg_pool, gfx::Access::ComputeRead);
            b.read(rg_slots, gfx::Access::ComputeRead);
          }
          read_scene(b, gfx::Access::ComputeRead, true);
          if (fading) b.read(rg_fade, gfx::Access::ComputeRead);
          b.read(rg_visible, gfx::Access::ComputeRead);  // every hit's pair (R186 A1)
          if (rg_normals.valid()) b.read(rg_normals, gfx::Access::ComputeRead);  // D2
          if (sky_on) {
            // The transmittance too: the hits' sky light reads it (R186 A5).
            b.read(sb_sky.transmittance, gfx::Access::ComputeRead);
            b.read(sb_sky.view, gfx::Access::ComputeRead);
            b.read(sb_sky.frame, gfx::Access::ComputeRead);
          }
          b.read(rt.tlas, gfx::Access::RayQueryRead);
          b.read(rt.hit_entries, gfx::Access::ComputeRead);
          b.read(rt.blas_data, gfx::Access::RayQueryRead);
          read_clas(b, gfx::Access::RayQueryRead);
          if (rt_cache) b.read(rt.cache_slots, gfx::Access::RayQueryRead);
        };
        if (resolved_.gi_tail()) add_gi_list_reset(graph, rg_gi, views);
        graph.add_pass(
            last_step ? "gi sample" : "gi preroll sample", gfx::PassKind::Compute,
            [&](gfx::PassBuilder& b) {
              gi_reads(b);
              b.write(rg_gi, gfx::Access::ComputeReadWrite);
            },
            [&, step, last_step](gfx::CommandList cb, gfx::RenderGraph&) {
              cb.bind_pipeline(gfx::BindPoint::Compute, pipelines.gi_sample.pipeline);
              bindless.bind(cb, gfx::BindPoint::Compute);
              if (last_step) timer.begin(cb, "gi sample");
              for (u32 v = 0; v < views; ++v) {
                const gfx::GiStepPush push{
                    view_frames[v].resolve_address, step,
                    gi_sample_step_flags(resolved_, sward_gi_step_flags(tlas_references)) |
                        (v << gfx::k_gi_step_view_shift)};
                stats_.gi_sample_flags = push.flags;
                cb.push_constants(pipelines.gi_sample.layout, gfx::ShaderStage::Compute, 0,
                                  sizeof(push), &push);
                const u64 pixels = u64{view_frames[v].width} * view_frames[v].height;
                u64 threads = (pixels + gi_stride - 1) / gi_stride;
                // Stage 4: the shell's directions, in whole workgroups of their own — before the
                // windows' (stage 8) or behind them (gi_cache.h, `gi_shell_base`).
                if (gi_shell_rays > 0) {
                  threads = u64{gfx::gi_shell_base(static_cast<u32>(threads))} +
                            gfx::gi_shell_base(gi_shell_rays);
                }
                const u64 groups = (threads + gfx::k_gi_workgroup - 1) / gfx::k_gi_workgroup;
                cb.dispatch(static_cast<u32>(std::min<u64>(groups, gfx::k_gi_dispatch_pitch)),
                            static_cast<u32>((groups + gfx::k_gi_dispatch_pitch - 1) /
                                             gfx::k_gi_dispatch_pitch),
                            1);
              }
              if (last_step) timer.end(cb);
            });
        if (resolved_.gi_split) {
          GiHitsInputs in{rg_gi, views, step, sward_gi_step_flags(tlas_references), last_step};
          for (u32 v = 0; v < views; ++v)
            in.params[v] = view_frames[v].resolve_address;
          in.read_as(gi_reads);
          add_gi_hits_pass(graph, in);
        }
        fold_pass(last_step ? "gi fold" : "gi preroll fold", step,
                  (last_step ? gfx::k_gi_step_count : 0u) | (gi_hold ? gfx::k_gi_step_hold : 0u),
                  last_step);
      }
      // What the two passes counted into the cache's header, into this slot's statistics block,
      // and the header cleared for the next frame's counts and ray budget (stage 2).
      {
        const gfx::BufferResource* stat_target = &stat_blocks_[slot];
        const u64 at = gi_stat_offset(views, cascade_runs);
        graph.add_pass(
            "gi stats", gfx::PassKind::Transfer,
            [&](gfx::PassBuilder& b) {
              b.read(rg_gi, gfx::Access::TransferRead);
              b.write(rg_stats, gfx::Access::TransferWrite);
            },
            [&, stat_target, at](gfx::CommandList cb, gfx::RenderGraph&) {
              const gfx::BufferCopy copy{0, at, sizeof(u32) * gfx::k_gi_stat_copy_words};
              if (resolved_.gi_tail()) {
                copy_gi_tail_counts(cb, stat_target->buffer, at);
              } else {
                cb.copy_buffer(gi_cache_.buffer, stat_target->buffer, copy);
              }
              scene.transfer().add(TransferPath::Statistics, copy.size);
            });
        // The clear after the copy, a pass of its own so the graph orders the two (R186 P1).
        graph.add_pass(
            "gi stats clear", gfx::PassKind::Transfer,
            [&](gfx::PassBuilder& b) { b.write(rg_gi, gfx::Access::TransferWrite); },
            [&](gfx::CommandList cb, gfx::RenderGraph&) {
              cb.fill_buffer(gi_cache_.buffer, 0, gfx::k_gi_header_bytes, 0u);
            });
      }
      gi_reset_ = false;
    }
    if (motion_after_gi) add_motion();  // `renderer.motion.place=after_light`
    // R380 (`renderer.water.reflect_pass`, off): the water's reflection, before the resolve that
    // reads it and after the fold whose cells light its hits (scene_renderer_water_reflect.cpp).
    if (water_reflect_on) {
      WaterReflectInputs in{rg_half,
                            views,
                            {sb_sky.transmittance, sb_sky.view, sb_sky.aerial, sb_sky.frame, rg_gi},
                            {far_rg.tlas, far_rg.blas, far_rg.clas}};
      for (u32 v = 0; v < views; ++v)
        in.params[v] = view_frames[v].resolve_address;
      in.read_as(sun_reads);
      add_water_reflect_pass(graph, in);
    }
    // The resolve by pixel class, as planned before the imports (`class_plan`, above).
    resolve_classes_drawn_ = class_plan.classes;
    resolve_classes_plain_ = class_plan.plain;
    if (class_plan.classes != 0) {
      graph.add_pass(
          "resolve classify", gfx::PassKind::Raster,
          [&](gfx::PassBuilder& b) {
            b.depth_attachment(depth_target, gfx::LoadOp::Clear, 1.0f);  // no class's depth
            b.read(rg_vis, gfx::Access::FragmentRead);
            if (cull_on && deform_on) b.read(rg_pair_entries, gfx::Access::FragmentRead);
            if (occlusion) b.read(rg_hiz, gfx::Access::FragmentRead);  // the coverage mask
            read_scene(b, gfx::Access::FragmentRead, true);
          },
          [&, class_plan](gfx::CommandList cb, gfx::RenderGraph&) {
            cb.bind_pipeline(gfx::BindPoint::Graphics, class_plan.classify);
            bindless.bind(cb, gfx::BindPoint::Graphics);
            timer.begin(cb, "resolve classify");
            for (u32 v = 0; v < views; ++v) {
              const View& view = views_[v];
              set_view_viewport(cb, view.rect.x, view.rect.y, view.rect.width, view.rect.height);
              cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0, sizeof(u64),
                                &view_frames[v].resolve_address);
              cb.draw(3, 1, 0, 0);
            }
            timer.end(cb);
          });
    }
    // One resolve pass, one fullscreen draw per view through that view's rectangle of the target.
    // The clear covers the whole target once, so a pixel no view owns keeps the sky.
    graph.add_pass(
        "resolve", gfx::PassKind::Raster,
        [&](gfx::PassBuilder& b) {
          // With frame passes, into their linear image, cleared to the stand-in sky's light with
          // alpha 0: the encode writes such a pixel as the clear itself (frame_pass.h).
          if (frame_passes_on) {
            b.color_attachment(rg_linear, gfx::LoadOp::Clear, linear_clear);
          } else {
            b.color_attachment(color, gfx::LoadOp::Clear, sky);
          }
          // The classes' depth, tested and not written (R151).
          if (class_plan.classes != 0) b.depth_attachment(depth_target, gfx::LoadOp::Load);
          b.read(rg_vis, gfx::Access::FragmentRead);
          if (sky_on) {
            b.read(sb_sky.transmittance, gfx::Access::FragmentRead);
            b.read(sb_sky.view, gfx::Access::FragmentRead);
            b.read(sb_sky.aerial, gfx::Access::FragmentRead);
            b.read(sb_sky.frame, gfx::Access::FragmentRead);
          }
          if (csm && runs_drawn > 0) b.read(rg_atlas, gfx::Access::SampledRead);
          // A pixel's pair decodes through the scene's pair table, which no pass writes; the entry
          // it was drawn as is read only for a deformed instance's pool block.
          if (cull_on && deform_on) b.read(rg_pair_entries, gfx::Access::FragmentRead);
          // The per-tile coverage mask the last Hi-Z build left behind it, in the same buffer.
          if (occlusion) b.read(rg_hiz, gfx::Access::FragmentRead);
          if (deform_on) {
            b.read(rg_pool, gfx::Access::FragmentRead);
            b.read(rg_slots, gfx::Access::FragmentRead);
          }
          // R273: the ground's reading of thin live water, the live body's depth and the traced hit
          // read the live step's state and bed through the grids' addresses.
          if (scene.water_live_count() != 0)
            for (const gfx::RgBuffer r : scene.water_live_reads(&graph))
              b.read(r, gfx::Access::FragmentRead);
          read_scene(b, gfx::Access::FragmentRead, true);
          rg_before = read_glossy_frames(graph, b, rg_motion, views_, resolved_, motion_,
                                         frame_passes_on ? accumulation_ : nullptr, scene);
          if (fading) b.read(rg_fade, gfx::Access::FragmentRead);  // the shadow rays
          // A masked candidate's pair (R186 A1), and the capped pixels' count behind the list
          // (R213), which the cap's atomics read and write.
          // And the smooth surfaces' rays (R71), counted in the word behind it.
          if ((shadows && light_cap_ && (light_cap_word & 0xffu) != 0u) ||
              surface_reflect_bits != 0u) {
            b.write(rg_visible, gfx::Access::FragmentReadWrite);
          } else {
            b.read(rg_visible, gfx::Access::FragmentRead);
          }
          if (rg_normals.valid()) b.read(rg_normals, gfx::Access::FragmentRead);  // D2
          if (shadows) {  // the shadow rays traverse them from the fragment stage
            b.read(rt.tlas, gfx::Access::FragmentRayQueryRead);
            b.read(rt.hit_entries, gfx::Access::FragmentRead);
            b.read(rt.blas_data, gfx::Access::FragmentRayQueryRead);
            read_clas(b, gfx::Access::FragmentRayQueryRead);
            if (rt_cache) b.read(rt.cache_slots, gfx::Access::FragmentRayQueryRead);
          }
          if (reflect_far_on) {  // R260: the reflections' far field
            b.read(far_rg.tlas, gfx::Access::FragmentRayQueryRead);
            b.read(far_rg.blas, gfx::Access::FragmentRayQueryRead);
            b.read(far_rg.clas, gfx::Access::FragmentRayQueryRead);
          }
          if (half_on || sun_on || water_reflect_on)
            b.read(rg_half, gfx::Access::FragmentRead);  // their answers
          if (gi_on) b.read(rg_gi, gfx::Access::FragmentRead);  // the cache's cells (R69)
        },
        [&, class_plan](gfx::CommandList cb, gfx::RenderGraph&) {
          if (class_plan.classes == 0) {
            cb.bind_pipeline(gfx::BindPoint::Graphics,
                             frame_passes_on ? pipelines.resolve_linear : pipelines.resolve);
          }
          bindless.bind(cb, gfx::BindPoint::Graphics);
          for (u32 v = 0; v < views; ++v) {
            zones.begin(cb, k_zone_resolve, v);
            const View& view = views_[v];
            set_view_viewport(cb, view.rect.x, view.rect.y, view.rect.width, view.rect.height);
            cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0, sizeof(u64),
                              &view_frames[v].resolve_address);
            if (class_plan.classes != 0) {  // a draw per class, depth-equal (R151)
              record_resolve_class_draws(cb, class_plan, view.rect.x, view.rect.y, view.rect.width,
                                         view.rect.height, frame_zones_ ? &timer : nullptr, v);
            } else {
              cb.draw(3, 1, 0, 0);
            }
            zones.end(cb, v);
          }
        });
    if (motion_after_resolve) add_motion();  // `renderer.motion.place=after_resolve`
  }
  // ---- the frame passes (frame_pass.h, renderer.md "Frame passes") ---------------------------
  //
  // Each registered pass adds its passes to the graph over the linear image the resolve just wrote,
  // declaring what it reads and writes; then one encode pass quantizes that image into the frame's
  // target through the output encode the resolve would have applied (display.slang), once, with the
  // dither at the view's own pixel — so a pass that changes nothing draws the frame the resolve
  // would have, to the half's precision. The overlay composites after it, as before.
  FramePassView pass_views[k_max_views];
  FramePassReport pass_report;
  struct FrameEncodePush {
    u32 view_x = 0;
    u32 view_y = 0;
    u32 texture = 0;
    u32 encoding = 0;
    u32 steps = 0;
    f32 knee = 1.0f;
    f32 paper_white_nits = 0.0f;
    f32 peak_nits = 0.0f;
    u32 ui_texture = ~u32{0};  // the overlay's UI layer, or none
    u32 pad = 0;
    u64 exposure = 0;  // the eye's adaptation's scale (FramePassReport::exposure), or none
    u64 white = 0;     // the white balance's rows (FramePassReport::white, R391), or none
    u64 edges = 0;     // the view's EdgeView (FramePassReport::edges_address, R478), or none
  };
  static_assert(sizeof(FrameEncodePush) == 64, "frame_encode.slang's FrameEncodePush");
  FrameEncodePush encode_push[k_max_views];
  for (u32 v = 0; v < views && (frame_passes_on || texture_residency_ != nullptr); ++v) {
    const View& view = views_[v];
    FramePassView& out = pass_views[v];
    out.x = view.rect.x;
    out.y = view.rect.y;
    out.width = view.rect.width;
    out.height = view.rect.height;
    out.source_width = view_frames[v].width;
    out.source_height = view_frames[v].height;
    out.visibility = view_frames[v].vis_address;
    out.view_proj = view.view_proj;
    out.clip_to_eye = inverse(view.view_proj);
    out.clip_to_ray = view.clip_to_ray;
    out.panini = views_.resample();
    out.resolve = view_frames[v].resolve_address;
  }
  // The texture residency's feedback (R172 stage 2; texture_feedback.h), in any view mode.
  if (texture_residency_ != nullptr && !direct &&
      !record_texture_residency(graph, slot, frame.frame_index, rg_vis, views, pass_views, gpu_eye,
                                error)) {
    return false;
  }
  if (frame_passes_on) {
    FramePassContext context;
    context.graph = &graph;
    context.timer = &timer;
    context.bindless = &bindless;
    context.device = device_;
    context.scene = &data;
    context.slot = slot;
    context.frames_in_flight = desc_.frames_in_flight;
    context.frame_index = frame.frame_index;
    context.dt_s = frame.dt_s;
    context.color = rg_linear;
    context.color_storage = linear_storage_slot_;
    context.color_sampled = linear_sampled_slot_;
    context.width = width_;
    context.height = height_;
    context.visibility = rg_vis;
    context.visibility_before = rg_before;
    context.motion = rg_motion;
    context.motion_depth = rg_motion_depth;
    context.scene_tables = scene_tables;  // R186 A3
    context.scene_table_count = scene_table_count;
    // What a pass that asks the resolve's shadow query declares (R465), as `sun_reads` above does.
    if (shadows)
      context.traced = {{rg_visible, rt.hit_entries, rg_fade},
                        {rt.tlas, rt.blas_data, rt.cache_slots},
                        rt.clas_chunks, clas_chunks, true};
    context.view_count = views;
    context.views = pass_views;
    context.camera = &frame.camera;
    context.eye = frame_origin;
    context.eye_world = frame.camera.position;
    context.gpu_eye = gpu_eye;
    context.znear = znear;
    context.world_time_s = frame.world_time_s;
    context.sky_time_s = scene.epoch_s() + frame.sky_time_s;
    context.sun_direction = lighting.sun.xyz();
    context.sun_light =
        sky_on ? frame_sun_light : Vec3{lighting.sun.w, lighting.sun.w, lighting.sun.w};
    // The stand-in's upper hemisphere is 0.35 of its sky (renderer.md, "The sky above").
    if (!sky_on) context.ambient = lighting.sky.xyz() * 0.35f;
    context.sky_params = sky_address;
    context.sky = FramePassSky{sb_sky.transmittance, sb_sky.multiscatter, sb_sky.view,
                               sb_sky.aerial, sb_sky.frame};
    context.cascades = csm && cascades_drawn > 0;
    context.shadow_atlas = rg_atlas;
    context.shadow_maps = csm ? shadow_maps_address : 0;
    context.fit = &cascades_;
    context.report = &pass_report;
    context.fires = frame_fires_.data();
    context.fire_count = static_cast<u32>(frame_fires_.size());
    context.lights = lights_address;  // W407
    context.light_count = lighting.light_count;
    context.light_grid = lights_grid;
    const DisplayLevels levels = display_levels(settings);
    const bool sdr = desc_.display == gfx::DisplayEncoding::Sdr;
    const bool hdr = !sdr && desc_.display != gfx::DisplayEncoding::Linear;
    context.display_ceiling = sdr   ? 1.0f
                              : hdr ? std::max(levels.peak_nits / levels.paper_white_nits, 1.0f)
                                    : 65504.0f;
    context.display_knee = hdr || sdr ? frame_knee : context.display_ceiling;
    // In the stages' order (`add_frame_pass` keeps them so): the reconstruction after the rest.
    for (u32 p = 0; p < frame_pass_count_; ++p) {
      if (!frame_passes_[p].fn(context, frame_passes_[p].user, error)) return false;
    }
    // A reconstruction's picture is an image of its own (`FramePassReport::color`).
    if (pass_report.color.valid()) rg_linear = pass_report.color;
    for (u32 v = 0; v < views; ++v) {
      FrameEncodePush& push = encode_push[v];
      push.view_x = views_[v].rect.x;
      push.view_y = views_[v].rect.y;
      push.texture = pass_report.color.valid() ? pass_report.color_sampled : linear_sampled_slot_;
      push.encoding = static_cast<u32>(desc_.display);
      push.steps = gfx::display_target_word(settings.dither, desc_.color_format);
      push.knee = frame_knee;
      push.paper_white_nits = levels.paper_white_nits;
      push.peak_nits = levels.peak_nits;
      if (ui_layer_on) push.ui_texture = ui_layer_slot_;
      push.exposure = pass_report.exposure_address;
      push.white = pass_report.white_address;
      push.edges = edge_view_address(pass_report.edges_address, v);
    }
    if (exposure_ != nullptr) stats_.exposure = exposure_->reported();
    // **The overlay into its UI layer** (overlay.h, an HDR frame's): cleared to nothing, drawn with
    // its colours in linear light, and read by the encode below, which composites it at paper
    // white.
    gfx::RgImage rg_ui{};
    if (ui_layer_on) {
      if (!overlay_.stage(slot, *frame.overlay, frames_, error)) return false;
      rg_ui = graph.import_image("overlay layer", ui_layer_, ui_layer_view_,
                                 gfx::ImageLayout::Undefined, gfx::PipelineStage::FragmentShader,
                                 gfx::MemoryAccess::ShaderSampledRead);
      const OverlayDrawData* overlay = frame.overlay;
      const u32 overlay_width = width_;
      const u32 overlay_height = height_;
      gfx::ClearColor nothing{};
      graph.add_pass(
          "overlay", gfx::PassKind::Raster,
          [&, rg_ui, nothing](gfx::PassBuilder& b) {
            b.color_attachment(rg_ui, gfx::LoadOp::Clear, nothing);
          },
          [&, overlay, slot, overlay_width, overlay_height](gfx::CommandList cb,
                                                            gfx::RenderGraph&) {
            scene.bindless().bind(cb, gfx::BindPoint::Graphics);
            overlay_.record(cb, slot, *overlay, overlay_width, overlay_height,
                            OverlayEncoding::Layer);
          });
    }
    graph.add_pass(
        "frame encode", gfx::PassKind::Raster,
        [&, rg_ui](gfx::PassBuilder& b) {
          b.color_attachment(color, gfx::LoadOp::Clear, sky);
          b.read(rg_linear, gfx::Access::SampledRead);
          if (ui_layer_on) b.read(rg_ui, gfx::Access::SampledRead);
          if (pass_report.exposure.valid()) b.read(pass_report.exposure, gfx::Access::FragmentRead);
          if (pass_report.white.valid()) b.read(pass_report.white, gfx::Access::FragmentRead);
          if (pass_report.edges_address != 0) b.read(rg_vis, gfx::Access::FragmentRead);  // R478
        },
        [&](gfx::CommandList cb, gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Graphics, pipelines.encode);
          bindless.bind(cb, gfx::BindPoint::Graphics);
          timer.begin(cb, "frame encode");
          for (u32 v = 0; v < views; ++v) {
            const View& view = views_[v];
            set_view_viewport(cb, view.rect.x, view.rect.y, view.rect.width, view.rect.height);
            cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0,
                              sizeof(FrameEncodePush), &encode_push[v]);
            cb.draw(3, 1, 0, 0);
          }
          timer.end(cb);
        });
  }
  if (slot < slot_visibility_.size()) slot_visibility_[slot] = pass_report.visibility_m;
  stats_.visibility_m = pass_report.visibility_m;
  if (cull_on) {
    const gfx::BufferResource* stat_target = &stat_blocks_[slot];
    graph.add_pass(
        "stats", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(rg_args[0], gfx::Access::TransferRead);
          b.read(rg_args[1], gfx::Access::TransferRead);
          b.read(rg_sw_args, gfx::Access::TransferRead);
          b.read(rg_visible, gfx::Access::TransferRead);  // the runs' drop counts (W51-5)
          if (deform_on) b.read(rg_alloc, gfx::Access::TransferRead);
          if (vertex_indexed) b.read(rg_vertex_headers, gfx::Access::TransferRead);
          if (rt_chain) b.read(rt.record_count, gfx::Access::TransferRead);
          if (csm) b.read(rg_shadow_args, gfx::Access::TransferRead);
          b.write(rg_stats, gfx::Access::TransferWrite);
        },
        [&, stat_target](gfx::CommandList cb, gfx::RenderGraph&) {
          const gfx::BufferResource* arg_blocks[3] = {&scene.draw_args[0], &scene.draw_args[1],
                                                      &scene.sw_args};
          CountedCopies copy_stat(cb, stat_target->buffer, scene.transfer());  // R227
          for (u32 v = 0; v < views; ++v) {
            for (u32 i = 0; i < 3; ++i) {
              const gfx::BufferCopy copy{view_frames[v].args_offset,
                                         sizeof(u32) * (u64{v} * k_stat_words + 3 * i),
                                         sizeof(u32) * 3};
              copy_stat(arg_blocks[i]->buffer, copy);
            }
            // The indexed draw's cursor and fallback count, words 5 and 15 of each run's header.
            for (u32 run = 0; vertex_indexed && run < 2; ++run) {
              const u64 header = scene.vertex_header_offset(v, run);
              const u64 at = sizeof(u32) * (u64{v} * k_stat_words + 9 + 2 * run);
              const gfx::BufferCopy cursor{header + offsetof(gfx::VertexDrawHeader, cursor), at,
                                           sizeof(u32)};
              const gfx::BufferCopy overflow{header + offsetof(gfx::VertexDrawHeader, overflow),
                                             at + sizeof(u32), sizeof(u32)};
              copy_stat(scene.vertex_headers.buffer, cursor);
              copy_stat(scene.vertex_headers.buffer, overflow);
            }
          }
          {  // the frame's drop counts and the resolve's capped pixels, into view 0's last three
            const gfx::BufferCopy drops{scene.run_drops_offset(), sizeof(u32) * k_run_drop_word,
                                        sizeof(u32) * 3};
            copy_stat(scene.visible.buffer, drops);
            // The smooth surfaces' rays (R71), the list's fourth word, behind the chain's block.
            const gfx::BufferCopy rays{scene.run_drops_offset() + sizeof(u32) * 3,
                                       sizeof(u32) * reflect_stat_word(views), sizeof(u32)};
            copy_stat(scene.visible.buffer, rays);
          }
          if (deform_on) {
            const gfx::BufferCopy copy{0, sizeof(u32) * u64{k_stat_words} * views,
                                       sizeof(gfx::DeformAlloc)};
            copy_stat(scene.deform_alloc.buffer, copy);
          }
          // What the ray tracing chain built and wanted, which is what its capacity is sized by.
          if (rt_chain) {
            const gfx::BufferCopy copy{0, sizeof(u32) * (u64{k_stat_words} * views + k_alloc_words),
                                       sizeof(u32) * k_rt_words};
            copy_stat(scene.record_count.buffer, copy);
          }
          // Each shadow cascade's block and, on the indexed draw, its cursor and fallback count,
          // behind the chain's.
          for (u32 c = 0; c < cascade_runs; ++c) {
            const u64 at = sizeof(u32) * (shadow_stat_base(views) + u64{k_shadow_stat_words} * c);
            const gfx::BufferCopy args{scene.shadow_args_offset(c), at, sizeof(u32) * 3};
            copy_stat(scene.shadow_args.buffer, args);
            if (vertex_indexed) {
              const u64 header = scene.shadow_vertex_header_offset(c);
              const gfx::BufferCopy cursor{header + offsetof(gfx::VertexDrawHeader, cursor),
                                           at + 3 * sizeof(u32), sizeof(u32)};
              const gfx::BufferCopy overflow{header + offsetof(gfx::VertexDrawHeader, overflow),
                                             at + 4 * sizeof(u32), sizeof(u32)};
              copy_stat(scene.vertex_headers.buffer, cursor);
              copy_stat(scene.vertex_headers.buffer, overflow);
            }
          }
        });
  }
  // The sky's sums into this slot's statistics block, behind everything else there: the exposure
  // the frame was drawn at and the light it was metered from, read one frame late (SkyStats).
  if (sky_on && !direct) {
    const gfx::BufferResource* stat_target = &stat_blocks_[slot];
    const u64 at = sky_stat_offset(views, cascade_runs);
    graph.add_pass(
        "sky stats", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(sb_sky.frame, gfx::Access::TransferRead);
          b.write(rg_stats, gfx::Access::TransferWrite);
        },
        [&, stat_target, at](gfx::CommandList cb, gfx::RenderGraph&) {
          const gfx::BufferCopy copy{0, at, sizeof(gfx::SkyFrame)};
          cb.copy_buffer(sky_.frame.buffer, stat_target->buffer, copy);
          scene.transfer().add(TransferPath::Statistics, copy.size);
        });
  }
  // The page feedback into this slot's host-visible buffer, read when the slot comes around again.
  // It is one copy of three ranges rather than a readback: the frame never waits, and the manager
  // acts on what the frame `frames_in_flight` ago asked for, which is what §4.9's "the CPU streams
  // them" costs in latency and what the drawing rule's fallback covers in the meantime.
  if (streaming) {
    const gfx::BufferResource* target = &streamer_.feedback(slot);
    graph.add_pass(
        "page feedback", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(sb.request_count, gfx::Access::TransferRead);
          b.read(sb.requests, gfx::Access::TransferRead);
          b.read(sb.used, gfx::Access::TransferRead);
          b.write(sb.feedback, gfx::Access::TransferWrite);
        },
        [&, target](gfx::CommandList cb, gfx::RenderGraph&) {
          const u64 request_bytes = u64{scene.max_requests()} * sizeof(geometry::PageRequest);
          const gfx::BufferCopy count{0, 0, sizeof(u32)};
          cb.copy_buffer(scene.request_count.buffer, target->buffer, count);
          const gfx::BufferCopy requests{0, sizeof(u32), request_bytes};
          cb.copy_buffer(scene.page_requests.buffer, target->buffer, requests);
          const gfx::BufferCopy used{0, sizeof(u32) + request_bytes,
                                     u64{scene.page_count()} * sizeof(u32)};
          cb.copy_buffer(scene.page_used.buffer, target->buffer, used);
          scene.transfer().add(TransferPath::Pages, count.size + requests.size + used.size);
        });
  }
  // The overlay (overlay.h, ADR-0054): the tools UI, over everything the frame drew, as its last
  // raster pass — on an SDR target as it always was, and on an HDR one whose frame has no linear
  // path with its colours encoded for the target at paper white (an HDR frame that has one drew it
  // into the UI layer above). Its lists are copied into this slot's own buffers now, so the
  // caller's spans need not outlive `submit_frame`.
  if (overlay_on && !ui_layer_on) {
    if (!overlay_.stage(slot, *frame.overlay, frames_, error)) return false;
    const OverlayDrawData* overlay = frame.overlay;
    const u32 overlay_width = width_;
    const u32 overlay_height = height_;
    const OverlayEncoding encoding =
        desc_.display == gfx::DisplayEncoding::Pq       ? OverlayEncoding::Pq
        : desc_.display == gfx::DisplayEncoding::ScRgb  ? OverlayEncoding::ScRgb
        : desc_.display == gfx::DisplayEncoding::Linear ? OverlayEncoding::Linear
                                                        : OverlayEncoding::Encoded;
    const f32 paper_white =
        encoding == OverlayEncoding::Encoded ? 0.0f : display_levels(settings).paper_white_nits;
    graph.add_pass(
        "overlay", gfx::PassKind::Raster,
        [&](gfx::PassBuilder& b) { b.color_attachment(color, gfx::LoadOp::Load); },
        [&, overlay, slot, overlay_width, overlay_height, encoding, paper_white](
            gfx::CommandList cb, gfx::RenderGraph&) {
          scene.bindless().bind(cb, gfx::BindPoint::Graphics);
          overlay_.record(cb, slot, *overlay, overlay_width, overlay_height, encoding, paper_white);
        });
  }
  graph.set_final_layout(color, frame.final_layout);
  phase_ns_[2] = time::monotonic_ns();
  const bool compiled = graph.compile(error);
  phase_ns_[3] = time::monotonic_ns();
  if (compiled) graph.execute(commands_);
  phase_ns_[4] = time::monotonic_ns();
  // A field's staging comes back to the scene once this frame is done (GpuScene::terrain_staging),
  // and the staging ring's share with it; what the frame frees is the buffers a staging the ring
  // had no room for made, recorded or not: nothing else will.
  u64 terrain_bytes = terrain_frame_.geometry_bytes;
  for (u32 c = 0; c < terrain_copies; ++c)
    terrain_bytes += terrain_frame_.copies[c].bytes;
  for (const gfx::BufferResource& staging : terrain_frame_.retire)
    frames_.defer_destroy(staging);
  terrain_frame_.retire.clear();
  if (slot < slot_terrain_bytes_.size()) slot_terrain_bytes_[slot] = terrain_bytes;
  drawn_ = drawn_ || compiled;
  // T378: whether `read_last_frame` may read this frame's colour: drawn into the own target.
  last_own_target_ =
      compiled && !frame.color.image.valid() && frame.final_layout == gfx::ImageLayout::TransferSrc;
  return compiled;
}

bool SceneRenderer::read_last_frame(const CaptureChannels& channels, CapturedFrame& out,
                                    std::string* error) {
  // T378: the colour and the light too, where the last frame drew into the renderer's own target
  // and left it to be read (an offscreen run's frame); a presented frame's colour is the
  // swapchain's. The normals are a frame of their own (`capture`), never a read.
  const bool picture = channels.color || channels.light;
  if (channels.normals || (picture && !last_own_target_)) {
    if (error != nullptr) {
      *error = channels.normals ? "the normals take a frame of their own: capture them"
                                : "the last frame's ids and depth only: its colour was presented";
    }
    return false;
  }
  if (picture) {
    if (!drawn_) {
      if (error != nullptr) *error = "no frame has been drawn yet";
      return false;
    }
    if (channels.any_visibility() && resolved_.direct) {
      if (error != nullptr) *error = "the direct raster path writes no visibility buffer";
      return false;
    }
    // One target and one visibility buffer, written by every frame: once the device is idle they
    // hold the last one, which is what `capture` reads after its own draw.
    frames_.wait_idle();
    out = CapturedFrame{};
    out.width = width_;
    out.height = height_;
    out.eye = last_eye_;
    if (!read_color(channels, out, error)) return false;
    if (channels.any_visibility() && !read_visibility(out, channels, error)) return false;
    return !channels.motion || read_motion(out, error);
  }
  if (resolved_.direct) {
    if (error != nullptr) *error = "the direct raster path writes no visibility buffer";
    return false;
  }
  if (!drawn_) {
    if (error != nullptr) *error = "no frame has been drawn yet";
    return false;
  }
  // One visibility buffer, written by every frame: once the device is idle it holds the last one.
  frames_.wait_idle();
  out = CapturedFrame{};
  out.width = width_;
  out.height = height_;
  out.eye = last_eye_;
  return read_visibility(out, channels, error);
}

bool SceneRenderer::move_instances(std::span<const u32> indices,
                                   std::span<const SceneInstance> placements, std::string* error) {
  ENGINE_ASSERT(!recording_, "SceneRenderer::move_instances: between begin_frame and submit_frame");
  // Nothing waits (renderer.md, "Moving an instance"). A dynamic scene's table sets take the move
  // as they take a tail's change: into the set the next frame flips to, which no frame in flight
  // reads ("Instances that come and go"). A scene read whole has one table, which every frame in
  // flight reads: the move rides the next frame's record upload, whose copy the render graph orders
  // after those frames and before that frame's readers. Until 2026-10-22 this waited for the device
  // here and wrote the table with a blocking submission, which made a host that moves actors every
  // frame pay its CPU and GPU time one after the other (docs/experiments/forest-cpu-2026-10-21.md).
  // Where each stands now is where the motion pass says it was (motion_pass.h), read before the
  // scene writes the new placements.
  if (motion_ != nullptr) (void)motion_->note_moves(*scene_, indices);
  return scene_->place_instances(indices, placements, error);
}

bool SceneRenderer::set_instance_morph_weights(u32 instance, std::span<const f32> weights,
                                               std::string* error) {
  ENGINE_ASSERT(!recording_,
                "SceneRenderer::set_instance_morph_weights: between begin_frame and submit_frame");
  // Kept on the CPU, and written into a frame place's region by the recording whose place it is, so
  // no frame on the card reads a region this writes (renderer.md, "A changed shape is told a place
  // at a time"; R425); the next frame rebuilds this instance's shape cache and nothing else.
  return scene_->set_instance_static_weights(instance, weights, error);
}

bool SceneRenderer::capture(const FrameDesc& frame, const CaptureChannels& channels,
                            CapturedFrame& out, std::string* error) {
  if (channels.any_visibility() && resolved_.direct) {
    if (error != nullptr) {
      *error =
          "the direct raster path writes no visibility buffer, so it has no ids, depth, depth_m "
          "or position_from_eye channel; use hw, vertex, sw, auto, or rt";
    }
    return false;
  }
  out = CapturedFrame{};
  out.width = width_;
  out.height = height_;
  out.eye = frame.camera.position;
  FrameDesc first = frame;
  first.color = gfx::ImageResource{};  // the renderer's own target
  first.final_layout = gfx::ImageLayout::TransferSrc;
  first.wait = {};
  first.signal = {};
  // **The accumulation's `mean` mode: a capture is one whole cycle** (renderer.md, "Sampling over
  // time: the accumulation"): the frame drawn at every offset of the cycle from a reset, so the
  // picture is the mean of those frames, a function of the scene and the camera. Every other
  // renderer's capture is the one frame it always was.
  if (accumulation_ != nullptr && accumulation_->mean()) {
    FrameDesc cycle = first;
    cycle.history_reset = true;
    for (u32 k = 1; k < motion_->phases(); ++k) {
      if (!render_offscreen(cycle, error)) return false;
      cycle.history_reset = false;
    }
    first.history_reset = motion_->phases() == 1;
  }
  if (!render_offscreen(first, error)) return false;
  // `renderer.resolve.class_census` (R151, a measurement switch): what the frame's classify pass
  // gave each class, read back and logged.
  if (resolve_classes_drawn_ != 0 && resolve_class_measure_tunables().census) {
    log_resolve_class_census();
  }
  if ((channels.color || channels.light) && !read_color(channels, out, error)) return false;
  if (channels.any_visibility() && !read_visibility(out, channels, error)) return false;
  if (channels.motion && !read_motion(out, error)) return false;
  if (channels.normals) {
    // The normal is what the resolve reconstructs, and only the resolve knows it: a second
    // frame in the normals view mode is the honest way to read one back, and it costs exactly
    // one more frame.
    FrameDesc second = first;
    second.view_mode = 4;  // gfx::ResolveMode::Normals
    if (!render_offscreen(second, error)) return false;
    gfx::Capture shot;
    Vector<u8> rgba;
    if (!gfx::capture_image(*device_, color_, gfx::ImageLayout::TransferSrc, shot, error) ||
        !gfx::capture_to_rgba8(shot, rgba)) {
      if (error != nullptr && error->empty()) *error = "unsupported color format";
      return false;
    }
    out.normals.resize(shot.width * shot.height * 3);
    for (u32 i = 0; i < shot.width * shot.height; ++i) {
      out.normals[i * 3 + 0] = rgba[i * 4 + 0];
      out.normals[i * 3 + 1] = rgba[i * 4 + 1];
      out.normals[i * 3 + 2] = rgba[i * 4 + 2];
    }
  }
  return true;
}

// The colour and the light of the renderer's own target, as the frame that last drew into it left
// it at `TransferSrc`: `capture`'s after its draw, and `read_last_frame`'s after a wait (T378).
bool SceneRenderer::read_color(const CaptureChannels& channels, CapturedFrame& out,
                               std::string* error) {
  if (channels.color && desc_.display != gfx::DisplayEncoding::Sdr) {
    // PQ codes or half floats reduced to 8 bits would be a picture of nothing (E39): an HDR or
    // linear picture is read back as its light.
    if (error != nullptr) {
      *error = std::string("a ") + gfx::display_encoding_name(desc_.display) +
               " picture has no 8-bit color channel; capture its light (an EXR)";
    }
    return false;
  }
  if (channels.color || channels.light) {
    gfx::Capture shot;
    if (!gfx::capture_image(*device_, color_, gfx::ImageLayout::TransferSrc, shot, error)) {
      return false;
    }
    scene_->transfer().add(TransferPath::Captures, shot.bytes.size());
    if (channels.color && !gfx::capture_to_rgba8(shot, out.color)) {
      if (error != nullptr && error->empty()) *error = "unsupported color format";
      return false;
    }
    if (channels.light &&
        !capture_light(shot, desc_.display, display_levels(resolved_.settings).paper_white_nits,
                       out, error)) {
      return false;
    }
    out.width = shot.width;
    out.height = shot.height;
    out.edge_filter = edge_filtered();
  }
  return true;
}

bool SceneRenderer::edge_filtered() const noexcept {
  return edge_filter_ != nullptr && edge_filter_->filtered();
}

// The visibility buffer holds `depth << 32 | (pair << 8 | triangle)`, and the pair is the scene's
// (docs/subsystems/gfx.md, "The tie rule"), so it decodes into the {instance, cluster} it names
// with nothing but the scene: `GpuScene::pair_cluster`, the inverse of the cull pass's arithmetic.
// That is what a capture reports — the pair, not an index into a list that will not exist a frame
// later — and it needs no readback of the frame's list. The no-cull case, where the list is null
// and the rasterizers draw instance 0's clusters in index order, names cluster i as pair i.
//
// **A capture is in the target's pixels, whatever the layout.** Each view owns a rectangle of the
// target and a region of the visibility buffer, so the walk is per view: a pixel inside a view's
// rectangle reads that view's region, a pixel no view covers is empty, and a view whose source is
// wider than its rectangle — a Panini view — is sampled through the same map the resolve used, so
// an id in a capture names what is under that pixel of the picture.
bool SceneRenderer::read_visibility(CapturedFrame& out, const CaptureChannels& channels,
                                    std::string* error) {
  if (channels.measured() && views_ahead_) {
    if (error != nullptr) {
      *error =
          "the views have moved past the last frame (update_views or a resize), so its depth "
          "cannot be read in metres; read it before, or capture";
    }
    return false;
  }
  Vector<u8> vis_bytes;
  if (!read_buffer(*device_, targets_.vis, targets_.vis.size, vis_bytes, error)) return false;
  scene_->transfer().add(TransferPath::Captures, vis_bytes.size());
  const bool has_list = resolved_.settings.cull && scene_->visible_run_bytes() > 0;
  const auto* values = reinterpret_cast<const u64*>(vis_bytes.data());
  const u32 pixel_count = static_cast<u32>(u64{width_} * height_);
  if (channels.ids) out.ids.resize(pixel_count * k_id_words);
  if (channels.depth) out.depth.resize(pixel_count);
  if (channels.depth_m) out.depth_m.assign(pixel_count, k_no_surface_m);
  if (channels.position_from_eye) out.position_from_eye.assign(pixel_count * 3, k_no_surface_m);
  if (channels.ids) {
    for (u32 p = 0; p < pixel_count; ++p) {
      out.ids[p * k_id_words + 0] = k_no_id;
      out.ids[p * k_id_words + 1] = k_no_id;
      out.ids[p * k_id_words + 2] = k_no_id;
    }
  }
  f32 lo = 0.0f;
  f32 hi = 0.0f;
  for (u32 v = 0; v < views_.size(); ++v) {
    const View& view = views_[v];
    const ViewTarget& target = targets_.views[v];
    for (u32 y = 0; y < view.rect.height; ++y) {
      for (u32 x = 0; x < view.rect.width; ++x) {
        const u32 p = (view.rect.y + y) * width_ + view.rect.x + x;
        u32 sx = x;
        u32 sy = y;
        if (views_.resample() && !panini_source_pixel(views_, view, x, y, sx, sy)) continue;
        const u64 value = values[target.vis_offset + u64{sy} * target.width + sx];
        if (value == 0) continue;
        ++out.covered;
        const u32 id = static_cast<u32>(value & 0xffffffffu);
        if (channels.depth) {
          const u32 bits = static_cast<u32>(value >> 32);
          f32 depth = 0.0f;
          std::memcpy(&depth, &bits, sizeof(depth));
          out.depth[p] = depth;
          if (out.covered == 1) {
            lo = hi = depth;
          } else {
            lo = depth < lo ? depth : lo;
            hi = depth > hi ? depth : hi;
          }
        }
        if (channels.measured()) {
          // On the CPU, from the word the frame wrote and the view it wrote it through: the point
          // is from the eye, and no pass makes a position for it (ADR-0053).
          const u32 bits = static_cast<u32>(value >> 32);
          f32 clip_depth = 0.0f;
          std::memcpy(&clip_depth, &bits, sizeof(clip_depth));
          const SeenPoint seen = seen_point(view, sx, sy, clip_depth);
          if (channels.depth_m) out.depth_m[p] = seen.depth_m;
          if (channels.position_from_eye) {
            out.position_from_eye[p * 3 + 0] = seen.from_eye.x;
            out.position_from_eye[p * 3 + 1] = seen.from_eye.y;
            out.position_from_eye[p * 3 + 2] = seen.from_eye.z;
          }
        }
        if (!channels.ids) continue;
        const u32 pair = id >> 8;
        u32 instance = 0;
        u32 cluster = pair;
        if (has_list && !scene_->pair_cluster(pair, instance, cluster)) {
          instance = k_no_id;  // a pair past the scene's: the frame and the scene disagree
          cluster = k_no_id;
        }
        out.ids[p * k_id_words + 0] = instance;
        out.ids[p * k_id_words + 1] = cluster;
        out.ids[p * k_id_words + 2] = id & 0xffu;
      }
    }
  }
  out.depth_min = lo;
  out.depth_max = hi;
  return true;
}

}  // namespace engine::renderer
