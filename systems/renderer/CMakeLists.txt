# renderer: the engine's renderer (docs/plan/02-architecture.md §2.3 L3, docs/plan/04-renderer.md).
# Not OPTIONAL: like gfx, the renderer is the engine's, not a capability a game adds — a build
# without it could not draw at all, and every consumer (engine-view, engine-host's render.*)
# would have to be switched off with it.
#
# No `window` dependency, on purpose and enforced here: engine-host renders offscreen with no
# display, and `systems/renderer/tests/renderer_tests.cpp` fails to compile if that header ever
# becomes reachable.
#
# `anim` is here for one type: `anim::JointMatrix`, the 48-byte 3x4 record `deform.slang` reads
# and the frame uploads a span of. It is a domain module and not a capability, so depending on it
# costs nothing and cannot be switched off — and copying the record here instead would be exactly
# the drift `domain/anim` took its own `geometry` dependency to avoid. What the renderer does not
# depend on is `systems/animation`: the capability that *produces* the matrices stays above it,
# and the contract between them is a span and a per-instance offset (docs/subsystems/animation.md).
#
# `schema` and `schemas` are the scene format's (schemas/scene.schema): a scene file, a camera
# path and a landmark overlay are read through the generated types, and a flythrough's records
# are written as them, so `engine-cli schema.describe` explains every one of them.
#
# `scene_gen` is the scene-generator registry (ADR-0046; docs/subsystems/scene_gen.md), and the
# renderer names no generator. A scene's terrain is drawn by the ground provider it names — the
# waves are the renderer's own, registered by `src/terrain.cpp`, and the terrain capability's dunes
# register themselves from their own module — and a scene's placement entries (its `ruins`, its
# `placements`) are expanded by the placement generators they name, the ruins capability's among
# them. A host links the capabilities its configuration has; without one the renderer builds, draws
# everything else as it always did, and the scene reader refuses a scene naming it with the
# registry's sentence, which the minimal presets prove. ADR-0037's conditional link to `ruins`, and
# the second one to `terrain` it grew, ended here.
set(_renderer_deps base containers hash math time jobs log platform io image geometry materials anim assets
                   gfx json texture tunables content_build content_class schema schemas scene_gen profiling)
engine_module(NAME renderer LAYER systems
  DEPS ${_renderer_deps}
  SOURCES src/settings.cpp src/view_set.cpp src/motion_pass.cpp src/accumulation_pass.cpp src/reconstruction.cpp src/reconstruction_pass.cpp src/scene.cpp src/gpu_scene.cpp src/gpu_scene_meshes.cpp src/gpu_scene_place.cpp src/gpu_scene_textures.cpp src/gpu_scene_texture_bound.cpp src/gpu_scene_rt_step.cpp src/gpu_scene_rt_cache.cpp src/gpu_scene_relayout.cpp src/gpu_scene_runs.cpp src/scene_renderer_runs.cpp src/scene_renderer_ties.cpp src/scene_renderer_drawn_only.cpp src/scene_renderer_queue.cpp src/scene_renderer_water_reflect.cpp src/scene_renderer_gi_split.cpp
          src/lighting.cpp
          src/settings_swap.cpp src/scene_renderer_swap.cpp
          src/page_source.cpp src/page_sward.cpp src/streaming.cpp src/scene_renderer.cpp src/cull_instances.cpp src/cull_nodes.cpp src/node_layout.cpp src/reference.cpp
          src/capture.cpp src/named_parts.cpp src/coverage_census.cpp src/terrain.cpp src/terrain_materials.cpp src/camera_path.cpp src/flythrough.cpp
          src/rt_capacity.cpp src/shadow_cascades.cpp src/lamp_shadow_maps.cpp src/caster_volume.cpp src/eye_shell.cpp src/crown_priors.cpp src/tile_layout.cpp src/pair_shift.cpp
          src/pair_account.cpp src/ground_sample.cpp src/ring_forms.cpp src/scene_admission.cpp
          # W430: what a frame reaches, by mesh and by page, and the census's own rays for it.
          src/reach_census.cpp src/reach_rays.cpp
          # R268: when the cluster structure cache grows and how far (rt_cache_growth.h).
          src/rt_cache_growth.cpp
          # R550: the device's memory at a step of the ray tracing chain (rt_memory_sample.h).
          src/rt_memory_sample.cpp
          src/terrain_time.cpp
          # R440: a frame's geometry copies, one command a pair of buffers (geometry_copies.h).
          src/geometry_copies.cpp
          src/terrain_rings.cpp src/terrain_tiles.cpp src/sky.cpp src/request.cpp
          src/overlay.cpp src/scene_leaves.cpp src/scene_water.cpp src/water_surf.cpp src/scene_wind.cpp src/wind_places.cpp src/scene_flora.cpp src/flora_motion.cpp src/flora_water.cpp src/trail_field.cpp
          src/flora_poser.cpp src/flora_census.cpp src/motion_census.cpp src/sway_lod.cpp src/scene_fire.cpp src/far_forest.cpp src/far_tile.cpp src/far_offered.cpp src/water_reflect.cpp
          # R441: a range given back takes its pending copies with it (pending_copies.h).
          src/pending_copies.cpp
          src/water_refract.cpp src/surface_reflect.cpp src/reflect_far.cpp
          # R455: the sun's shadow by a point of its disc, its switch and the frame's word.
          src/sun_disc.cpp
          # R456: the glossy reflections' blocks, one a view a frame, behind the resolve's.
          src/glossy_frames.cpp
          # R459: the picture a lamp throws, read from the scene, its image built, its record written.
          src/lamp_picture.cpp
          # R330: the wet ground's reach table, built as a scene's shore records are uploaded.
          src/water_reach.cpp
          # W370: what an eye under a body's surface sees, its switch and its constant.
          src/water_eye.cpp
          # R462: the water's reflection through the frame's own depth, where nothing is traced.
          src/water_march.cpp
          # R244: the meshes' vertex colours, collected at the load and uploaded behind the streams.
          src/vertex_colors.cpp
          # W410: the ground's snow on the scene's meshes: the switch, a mesh's word and the record.
          src/snow_cover.cpp
          # R467: a scene's projected decals, read, checked and written behind a frame's lights.
          src/scene_decals.cpp
          # R468: a detail map on a mesh material: its declaration and its images, and its records.
          src/material_detail.cpp src/gpu_scene_detail.cpp
          # W133: whitecaps and wind streaks on open water: the switch and the pipelines' constant.
          src/water_caps.cpp
          # W387: the baked channels' wave held to a flume's table, a switch on the water modules.
          src/water_channel_flume.cpp
          src/scene_ground_plan.cpp src/sway_forms.cpp src/source_images.cpp
          # W216: a wind field's built tiles, kept under the derived-data root and read back.
          src/wind_tile_cache.cpp
          # W365: a live body's lobe by a flume's runs, its switch and its constant.
          src/water_live_slope.cpp
          # R274: a live body's flow drawn, its switch and its constant.
          src/water_live_detail.cpp
          # R458: the indirect highlight's own occlusion, its switch and its constant.
          src/highlight_occlusion.cpp
          # R585: the resolve's ambient by one probe a level, its switch and its constant.
          src/gi_read_one.cpp
          # W445: the least width a ray's hit samples at, and the density the bound takes with it.
          src/texture_hit_floor.cpp
          # W408: a surface the rain has wet: the kinds, the record in the table, the constant.
          src/wet_surfaces.cpp
          # R576: what lights a dark room, a term out at a time: a diagnosis's mask, its constant.
          src/dark_room.cpp
          src/resolve_classes.cpp src/early_pipelines.cpp src/temporal_change.cpp src/texture_feedback.cpp
          src/exposure_pass.cpp
          # R162: the sun's ray on alternating pixels, under renderer.shadow.sun_alternate.
          src/sun_alternate.cpp
          # R495: what the accumulation falls to where the device has no memory for it.
          src/accumulation_fallback.cpp
          # R495: what it takes of the device, part by part, and whether the card's budget has it.
          src/accumulation_need.cpp
          # R496: the accumulation switched in a running session.
          src/accumulation_switch.cpp
          # R391: the white balance, a frame pass under renderer.display.white.
          src/white_balance_pass.cpp
          # R473: a lens's scattered light, a frame pass under renderer.display.glare.
          src/glare_pass.cpp
          # R478: the edge filter's views to the encode, a frame pass under renderer.edge_filter.
          src/edge_filter_pass.cpp
          # R377: a scene's pipelines as one list, the resolve chosen once (scene_pipeline_list.h).
          src/scene_pipeline_list.cpp
          # R383: the list as descriptions, what create_pipelines creates (scene_pipeline_descs.h).
          src/scene_pipeline_descs.cpp
          # R381: the list as the name of its pipeline cache's file (scene_pipeline_cache.h).
          src/scene_pipeline_cache.cpp
          # R378: the scene's facts, a derived node written at the content build (scene_facts.h).
          src/scene_facts.cpp
          # R252: the frame steps' registration, call and commit (frame_step.h, ADR-0081).
          src/frame_step.cpp
          # R227: the bytes a frame writes for the card and copies back, by path (frame_transfer.h).
          src/frame_transfer.cpp
          # W241: a live water body's levels fitted to its state on the card (live_fit.h).
          src/live_fit.cpp
          # R450: whether a sky's light can reach anything a frame shades (light_reach.h).
          src/light_reach.cpp
          # G246: a mesh's own hand-off band by its declared size (handoff_band.h).
          src/handoff_band.cpp
          # W407: what stands overhead round the eye, made by whoever reads it (overhead_map.h).
          src/overhead_map.cpp
          # W202: how large a streamed scene's page pool is, arithmetic only (page_pool.h).
          src/page_pool.cpp
          # R222: the mesh room's arena compacts: the plan's arithmetic, and the move and its passes.
          src/mesh_moves.cpp src/gpu_scene_mesh_moves.cpp
          # R207: the micromaps' bake keyed, stored and read back (micromap_cache.h).
          src/gpu_scene_micromaps.cpp src/micromap_cache.cpp
          # R425: the static morph weights, told to a frame place when its turn comes.
          src/gpu_scene_morph.cpp src/static_shapes.cpp
          # R25: what a morphing instance's spheres are padded by, from the weights set, and which
          # instances hold a static shape cache.
          src/morph_bound.cpp src/shape_cache.cpp
          # W409: the ground's hollows, the water that stands in them and its map (standing_water.h).
          src/standing_water.cpp)
# The renderer's own shader: the output encode after the frame passes (frame_pass.h,
# shaders/frame_encode.slang), which includes domain/gfx's display.slang by its path; the texture
# feedback (R172), which includes material.slang the same way; the eye's adaptation (R168), which
# includes sky.slang for the sky's blocks; a live water body's fitted levels (W241), which includes
# nothing. frame_encode_edges.slang is the encode compiled again with the edge filter in it (R478);
# frame_encode_look.slang the encode with a look (R472), which includes look.slang, and
# frame_encode_look_edges.slang that one compiled again with the filter in it.
engine_shaders(NAME renderer SOURCES shaders/frame_encode.slang shaders/frame_encode_edges.slang
               shaders/frame_encode_look.slang shaders/frame_encode_look_edges.slang
               shaders/accumulate.slang
               shaders/texture_feedback.slang shaders/exposure.slang shaders/white_balance.slang
               shaders/live_fit.slang shaders/glare.slang)
if(TARGET engine_shaders_renderer)
  target_link_libraries(engine_renderer PRIVATE engine_shaders_renderer)
endif()
target_include_directories(engine_renderer PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

set(_renderer_tests tests/renderer_tests.cpp tests/reference_tests.cpp tests/streaming_tests.cpp
                    # T187: counts a scene or a camera path states, refused past their bounds.
                    tests/hostile_scene_tests.cpp
                    # W202: what a page pool over thousands of small meshes holds, counted.
                    tests/page_pool_tests.cpp
                    tests/atlas_lod_tests.cpp tests/vertex_id_tests.cpp
                    tests/shadow_caster_tests.cpp tests/flythrough_tests.cpp
                    tests/table_room_tests.cpp
                    # R473: a lens's scattered light, its law, its chain and its pass.
                    tests/glare_tests.cpp
                    tests/visibility_tie_tests.cpp tests/rt_capacity_tests.cpp
                    # R577: the memory sample on the chain's routes beside the worker's.
                    tests/rt_memory_path_tests.cpp
                    tests/world_translation_tests.cpp tests/hdr_output_tests.cpp
                    # R478: the edge filter's rule on the CPU over words drawn by hand, no device;
                    # and drawn, held to that rule pixel by pixel.
                    tests/edge_filter_tests.cpp tests/edge_filter_frame_tests.cpp
                    # R154: sampling over time's inputs (the offset, the motion pass, off is exact).
                    tests/motion_tests.cpp tests/accumulation_tests.cpp
                    # R425: a changed static shape, told a frame place at a time.
                    tests/static_shapes_tests.cpp
                    # R25: a morphing instance's spheres hold every vertex its weights move, and the
                    # nearest hold the static shape caches.
                    tests/morph_bound_tests.cpp tests/shape_cache_tests.cpp
                    # R495: each of the accumulation's allocations refused, at the load and at a resize.
                    tests/accumulation_memory_tests.cpp
                    # R495: the card's budget asked before any of them is, and the rule on the CPU.
                    tests/accumulation_budget_tests.cpp
                    # R496: the accumulation switched on and off in a running renderer.
                    tests/accumulation_switch_tests.cpp
                    # R194: the trail a mover leaves under the accumulation, by kind of motion.
                    tests/trail_tests.cpp
                    # R272: light that moves over a still surface under the accumulation.
                    tests/light_trail_tests.cpp
                    # R162: the sun's ray on alternating pixels under the accumulation.
                    tests/sun_alternate_tests.cpp
                    tests/shadow_map_tests.cpp tests/texture_tests.cpp tests/imported_streams_tests.cpp tests/imported_stochastic_tests.cpp tests/named_parts_tests.cpp
                    # R244: a mesh's vertex colour, collected, uploaded and drawn.
                    tests/vertex_color_tests.cpp
                    # R417: what the chain builds for what owns no pixel, counted with no device.
                    tests/coverage_census_tests.cpp
                    # W430: what a frame reaches, counted with no device.
                    tests/reach_census_tests.cpp
                    # T242: a capture's metres and eye-relative points against a wall that is known.
                    tests/measured_capture_tests.cpp
                    # R236: a material mapped by its surface's own facing.
                    tests/projected_material_tests.cpp
                    # R261: an instance's tint, in every reader of a surface's colour.
                    tests/instance_tint_tests.cpp
                    # W408: a surface the rain has wet, in every reader, and a dry scene's bytes.
                    tests/wet_surfaces_tests.cpp
                    # W410: the ground's snow on the scene's meshes, and nothing without the switch.
                    tests/snow_on_things_tests.cpp
                    # R467: projected decals, read, refused, and drawn alike by every reader.
                    tests/decal_scene_tests.cpp
                    # R468: a detail map on a mesh material, declared, loaded and drawn.
                    tests/material_detail_tests.cpp
                    tests/dynamic_instances_tests.cpp tests/fire_tests.cpp tests/lamp_tests.cpp tests/lamp_shadow_map_tests.cpp
                    # R389: a lamp's photometric web, read, carried and drawn.
                    tests/lamp_web_tests.cpp
                    # R464: a lamp's temperature, and one that casts no shadow; no device.
                    tests/lamp_kelvin_shadow_tests.cpp
                    # R459: a lamp's picture, read, carried and drawn.
                    tests/lamp_picture_tests.cpp
                    # R347: the lamps at the bounce's and the reflection's hits.
                    tests/hit_lamps_tests.cpp
                    # R346: the reference path tracer lights the frame's lamps.
                    tests/reference_lamps_tests.cpp
                    # R463: a lamp's light kept out of the room beside it and the one above it.
                    tests/gi_leak_tests.cpp
                    # R71: a smooth surface reflects the scene (content/test-scenes/glass-street).
                    tests/surface_reflect_tests.cpp
                    # R253: the mirror cut's switch, and the least of an image; no device.
                    tests/reflect_switch_tests.cpp
                    # R456: and one between a mirror and a matte (the switch; the band on a card).
                    tests/glossy_reflect_tests.cpp
                    # R257: what a reflection can see when the eye cannot (content/test-scenes/glass-reach).
                    tests/reflect_reach_tests.cpp
                    # R276: the far field's top level kept from frame to frame, from a cell's corner.
                    tests/reflect_far_tests.cpp
                    # R264: a city of unique facades along a walk (reflection-reach.md).
                    tests/reflect_city_tests.cpp
                    tests/surface_transmit_tests.cpp
                    tests/scene_georeference_tests.cpp
                    tests/tile_layout_tests.cpp tests/node_layout_tests.cpp tests/alpha_mask_tests.cpp
                    # R438: a ray meets a cluster its frame's cull did not list.
                    tests/fade_word_tests.cpp
                    # R207: the micromaps' stored bake's key and bytes on the CPU; no device.
                    tests/micromap_cache_tests.cpp
                    # W169: what a frame may use under a texture ceiling, as arithmetic; no device.
                    tests/texture_bound_reserve_tests.cpp
                    # W170: what the texture bound learns of a tile's mesh; no device.
                    tests/texture_arrival_tests.cpp
                    tests/sun_arc_tests.cpp
                    # The sun's masks by region and by distance (R139).
                    tests/sun_region_tests.cpp
                    # R440: a frame's geometry copies by runs land the same bytes; no device.
                    tests/geometry_copies_tests.cpp
                    # The serialized frame: the pass audit's guard check 3 (R186, R189).
                    tests/serialized_frame_tests.cpp
                    # The caster policy's untraced species under a traced picture (R110).
                    tests/untraced_tests.cpp
                    # The caster policy a scene's mesh says itself (T151).
                    tests/mesh_caster_policy_tests.cpp
                    # A traced frame's drawn-only instances by the rasterizer (R226).
                    tests/raster_drawn_only_tests.cpp
                    tests/handoff_tests.cpp
                    # G246: a mesh's own band by its declared size, on the CPU and through a load.
                    tests/handoff_band_tests.cpp
                    # The pairs the keep drops whole leave the cut and change no picture (G285).
                    tests/sward_cut_tests.cpp
                    # A streamed page's section 41 records, against the whole scene's (G313); no device.
                    tests/page_sward_tests.cpp
                    # The steps between the sward's levels, measured (G236).
                    tests/sward_steps_tests.cpp
                    # A sward patch's base on ground past its tilt cap: the record's shear and the
                    # pool's stand-up on the CPU (G301).
                    tests/sward_lift_tests.cpp
                    # The far field at rest: past a distance the sward stands still, takes no pool
                    # block and references the chain's resident structures (R152).
                    tests/field_rest_tests.cpp
                    # The walker's trail in the cover (W222): the field on the CPU, and a sward
                    # patch walked, recovered and moved under on the card.
                    tests/trail_field_tests.cpp
                    # A swaying mesh's form by ring: its motion measured, and where it stands still
                    # (G204; sway_forms.h), on the CPU; and the load's forms of a swaying mesh, over
                    # a generator and a container of the test's own.
                    tests/sway_forms_tests.cpp tests/sway_forms_load_tests.cpp
                    # The off-frustum shadow casters' volumes against a brute-force membership, on
                    # the CPU (caster_volume.h).
                    tests/caster_volume_tests.cpp
                    # W407: the overhead map's fill against a ray up from every sub-cell, by the way
                    # the eye came and a world moved by whole cells; no device (overhead_map.h).
                    tests/overhead_map_tests.cpp
                    # The frame-pass registration point: a null pass, its context, and the frame
                    # without one to the byte (frame_pass.h).
                    tests/frame_pass_tests.cpp
                    # R252: the frame-step registration point: a step recorded once and committed
                    # once a handed-over frame, and the frame's bytes without it (frame_step.h).
                    tests/frame_step_tests.cpp
                    # R227: the bytes a frame writes for the card and copies back, by path: the
                    # counter, the record and the summary, no device (motion_tests.cpp has the rest).
                    tests/frame_transfer_tests.cpp
                    # T448: the fullest frame this module can make fits the GPU timer, and a timer
                    # one zone too small says so in the frame's record and the summary.
                    tests/timer_capacity_tests.cpp
    tests/overlay_tests.cpp
                    # One request, two hosts: every RenderSettings and FrameDesc field named with
                    # the protocol field that reaches it or the reason none does, by a structured
                    # binding that stops compiling when a field is added; no device.
                    tests/request_tests.cpp
                    # C64: content classes decided at the load, on the CPU, over neutral fixtures
                    # of the test's own (a made-up category on a grid and a box).
                    tests/content_class_load_tests.cpp
                    # G346: a glTF in parts loads into the container the content build writes; no device.
                    tests/part_borders_load_tests.cpp
                    # G348: strips laid edge to edge over a floor, their joints drawn on every
                    # rasterizer and the ray path.
                    tests/open_borders_gpu_tests.cpp
                    # C72: what the class read at the load reads, counted by kind, on a scene of
                    # many recipes over a pack; no device.
                    tests/class_read_cost_tests.cpp
                    # The types the renderer mirrors on the GPU itself (ADR-0019); no device.
                    tests/size_table.cpp
                    # The reader through the registry with generators of the test's own, in every
                    # configuration: with no capability linked, the minimal one included.
                    tests/scene_gen_scene_tests.cpp
                    # G201 stage 2: trees seated by their footprints over a bank of the test's
                    # own, at one thread and many, and the drawn ground asked (ground_sample.h).
                    tests/seat_scene_tests.cpp
                    # F64: the host's cap on a load's workers reaches the read's pool and the
                    # load's, and moves nothing of the scene; no device, in every configuration.
                    tests/load_workers_tests.cpp
                    # The sand's detail on the renderer's own ground, the waves.
                    tests/ground_detail_tests.cpp
                    # R384: the layered ground's parts reach the resolve's word, and are compiled
                    # into the measurement module alone.
                    tests/ground_parts_tests.cpp
                    # The world's tiles on the CPU: the first fill, a tile's mesh and its seams,
                    # the set's keys, rebuilds and windows, from a tile source of the test's own.
                    tests/terrain_tiles_tests.cpp
                    # A terrain's holes (W87): a tile's and the grid's meshes without the hole's
                    # cells, the rim locked, the far level closing it, keys and hash kept; and on a
                    # GPU the opening every rasterizer and the ray path draw alike.
                    tests/terrain_holes_tests.cpp
                    tests/terrain_materials_tests.cpp
                    # R136: the far ground's reads cut by footprint, against the full reads.
                    tests/terrain_footprint_tests.cpp
                    # The world formation on the ground (W85): bands across the dip, none without.
                    tests/formation_scene_tests.cpp
                    # Puddles (W409): the hollows of a lattice of heights, the level in each and the
                    # default without them, no device; then a cambered street drawn, on a card.
                    tests/standing_water_tests.cpp
                    # A scene's `.flora.json` mesh through the mesh-generator registry: built and
                    # read back where the flora capability is, refused with its sentence where not.
                    tests/flora_scene_tests.cpp tests/authored_scene_tests.cpp tests/cooked_load_tests.cpp
                    # The far forest (R111): the load's per-tile meshes, their cache entries and
                    # their bytes at any job count, the hand-off, and on a GPU the trees past the ring.
                    tests/far_forest_tests.cpp
                    # R537: a coarsest form held to the hand-off's distance, counted, and the ring
                    # form that stands in for one that fails; no device.
                    tests/far_forest_fit_tests.cpp
                    # The far tile (G198): an imported mesh's far forms as one rigid mesh, CPU only.
                    tests/far_tile_tests.cpp
                    # A tree's impostor chain drawn, against the full tree from a baked view (R89).
                    tests/impostor_view_tests.cpp
                    # Trees move: the flora stage's poses on the CPU, and a palm drawn through it.
                    tests/flora_motion_tests.cpp
                    # The trees in a storm: the streamlining law, the bend's cap, the lag (W154).
                    tests/flora_storm_tests.cpp
                    # Plants under water move with it: the water's load, its wet share, the waves (W182).
                    tests/flora_water_tests.cpp
                    # The trees posed on a pool: every worker count the serial loop's bytes.
                    tests/flora_poser_tests.cpp
                    tests/wind_places_tests.cpp
                    # W216: a wind field's built tiles kept and read back, on the CPU; no device.
                    tests/wind_tile_cache_tests.cpp
                    # The streamed trees' budget: records counted once, the nearest tiles first (R137).
                    tests/tail_budget_tests.cpp
                    # What a frame poses and builds by mover and ring: the arithmetic, no device (R413).
                    tests/motion_census_tests.cpp tests/mesh_room_tests.cpp tests/mesh_texture_tests.cpp
                    # The mesh room's compaction, planned: arithmetic, no device (R222).
                    tests/mesh_moves_tests.cpp
                    # R69: indirect light from the world-space cache; three files over one rig (T476).
                    tests/gi_cache_tests.cpp tests/gi_cache_grain_tests.cpp
                    tests/gi_cache_fill_tests.cpp
                    # R431: the sample pass's terms out reach its pipeline alone; no device.
                    tests/gi_diagnose_tests.cpp
                    # R171 leg 4: the change between displayed frames, by luma band, on the CPU.
                    tests/temporal_change_tests.cpp
                    # T146: a crown's leaf measured from its cards' own masks, on the CPU.
                    tests/crown_prior_measure_tests.cpp
                    # R151: the resolve drawn once per pixel class is the one draw's bytes.
                    tests/resolve_class_tests.cpp
                    # R205: the resolve's pipeline started from the scene file, taken at creation.
                    tests/early_pipelines_tests.cpp
                    # R377: the device's creations are the scene's list, and none after the first
                    # frame but a late registration's.
                    tests/scene_pipeline_list_tests.cpp tests/settings_swap_tests.cpp
                    # R381: the list as the name of its pipeline cache's file.
                    tests/scene_pipeline_cache_tests.cpp
                    # R527: a shader reload waits for the runners that compile from its modules.
                    tests/shader_reload_tests.cpp
                    # R378: the scene's facts record: its bytes, its key, a load that opens no mesh
                    # file with it, and a tile's undeclared fact counted and made the next load.
                    tests/scene_facts_tests.cpp
                    # R4 stage 1: the Hi-Z and the depth image made only for a frame that reads them.
                    tests/frame_targets_tests.cpp
                    # R455: the frame's word of the sun's disc and its switch; no device.
                    tests/sun_disc_word_tests.cpp
                    # R168: the eye's adaptation's model on the CPU (exposure.h); no device.
                    tests/exposure_model_tests.cpp)
if(TARGET engine::ruins)
  # A scene with a `ruins` entry read over a terrain: kits, meshes, instances and determinism; and,
  # where the terrain capability is too, the same buildings over the dunes a year apart.
  list(APPEND _renderer_tests tests/ruins_scene_tests.cpp)
endif()
if(TARGET engine::terrain)
  # A scene whose terrain names the dune generator: fields, hash, sampler against mesh, the ground,
  # and the time-lapse's cadence and blend; and on a GPU, the moving terrain's pool pass.
  # R317 leg 2: the light's witnesses ask a still dune field drawn as levels.
  list(APPEND _renderer_tests tests/light_terrain_tests.cpp)
  list(APPEND _renderer_tests tests/terrain_generator_tests.cpp tests/terrain_motion_tests.cpp
       tests/terrain_clock_tests.cpp tests/terrain_crest_tests.cpp
       # The rings' chunks on the CPU: at their corners, their DAGs from them, their rests on the
       # rings' lattices.
       tests/terrain_rings_tests.cpp
       # The sand's detail across the rings' and their chunks' borders, and the dunes' wind.
       tests/ground_detail_rings_tests.cpp
       # The ripples' motion against the clock: the block on the CPU at four rates, and on a
       # GPU the displacement between two pictures read back by correlation.
       tests/ground_motion_tests.cpp
       # The world's tiles on a GPU: the grid's picture, the seams by the visibility buffer, the
       # time-lapse across tiles, a tile set built ahead, and a long flight.
       tests/terrain_tiles_gpu_tests.cpp
       # A streamed tail beside the world's tiles: placements that come and go on the dunes,
       # traced like the prefix. Built on the dunes, so only where the terrain capability is: the
       # minimal build resolves no world tiles (batch 17's gate found it).
       tests/streamed_tail_tests.cpp
       # The dunes behind the camera casting traced shadows into the view under a low sun: every
       # terrain level is a deformed instance, and the caster run gives it pool blocks.
       tests/terrain_shadow_tests.cpp)
endif()
if(TARGET engine::terrain AND TARGET engine::flora)
  # R295: the pools over the dense list of deforming entries are the runs' bytes, over the dunes, a
  # palm, a skinned bar and a rigid one.
  list(APPEND _renderer_tests tests/deform_dense_tests.cpp)
endif()
if(TARGET engine::sky)
  # A scene naming a sky: the entry read and checked through the registry, the lights, the sky the
  # resolve and the reference draw against the CPU mirror, the stand-in kept without one, and — where
  # the terrain capability is too — the one clock over a terrain's time.
  list(APPEND _renderer_tests tests/sky_scene_tests.cpp
       # Where the sky's bands come from and what the output encode's dither leaves of them: the
       # erg's sky at its slowest hours in float, 8- and 10-bit targets, measured along its lines.
       tests/banding_tests.cpp
       # R455: the penumbra a sampled disc settles to, against the reference and in closed form.
       tests/sun_disc_scene_tests.cpp
       # R168: the eye's adaptation walked from noon into a room with one door and out again.
       tests/exposure_tests.cpp
       # R391: the white balance, off, declared and from the sky.
       tests/white_balance_tests.cpp
       # R450: which lights of a sky reach what a frame shades, against the shaders' own test over
       # the earth's hours and other planets, and a night drawn with the sun's queries left out.
       tests/light_reach_tests.cpp
       # R586: a bounce's hit with too little stored light asks the sky by a ray.
       tests/gi_hit_sky_tests.cpp
       # R472: the look: whose it is, off and unnamed the frame to the byte, and the encode's
       # picture against the CPU mirror's (gfx's look_tests.cpp holds the curve itself).
       tests/look_tests.cpp
       # W350: a lit region's glow through the renderer, and its switch's elevation on the mirror
       # held to domain/sky's constant.
       tests/sky_glow_scene_tests.cpp
       # W350: a scene with no glow draws the bytes the commit before the glow drew.
       tests/sky_no_glow_bytes_tests.cpp
       # R576: what lights a sealed room at noon, reported term by term, and black with the bounce
       # and every term out.
       tests/gi_dark_room_tests.cpp)
endif()
# Ten CTest tests over the one executable (renderer.1 to renderer.10, the files dealt by
# cmake/test-costs.txt's seconds and the rest by name): the whole suite outgrew one test's GPU work
# budget on the Titan Xp on 2026-11-09 (docs/ci/remote-linux.md; docs/subsystems/renderer.md,
# "Testing"), four parts outgrew the 600 s a part has when R304's case came in (609 s each,
# 2026-12-04), five did on 2026-12-22, when a gate met a night of changed shaders with nothing in
# the driver's cache (T416: seven), and one of seven timed out on 2026-12-25, dealt by rows two
# merges old and compiling again what it had already compiled. By the rows of that gate and of the
# one on the morning of 2026-12-24, the larger a file, nine parts are 607 s, so ten, 546 (T476;
# docs/ci/parts-and-the-line.md, "The renderer's suite in ten parts").
# CONFIG_INVARIANT: the library is the same code in every
# configuration (every capability conditional below is about the tests), so the off-configurations
# may leave its GPU cases to the all-on suite (docs/ci/what-to-run.md, "The off-configurations' GPU
# cases").
engine_module_tests(NAME renderer SOURCES ${_renderer_tests} PARTS 10 CONFIG_INVARIANT)
# The terrain resolve with every read R136 cuts made again (tests/shaders/terrain_full_reads.slang)
# and with only its four footprint rules (terrain_footprint_reads.slang), which
# terrain_footprint_tests.cpp loads through a manifest to draw beside the engine's own module.
# And the far field's probe (R276): rays against the kept top level and one from the eye itself.
engine_shaders(NAME renderer_tests SOURCES tests/shaders/terrain_full_reads.slang
                                           tests/shaders/terrain_footprint_reads.slang
                                           tests/shaders/far_field_probe.slang)
if(TARGET engine_renderer_tests AND TARGET engine_shaders_renderer_tests)
  target_link_libraries(engine_renderer_tests PRIVATE engine_shaders_renderer_tests)
endif()
# R224: the resolve's measurement module (domain/gfx's gfx_tests set), which gi_cache_tests.cpp puts
# in the drawn module's place to hold the count of the bounce's read. A test binary only.
if(TARGET engine_renderer_tests AND TARGET engine_shaders_gfx_tests)
  target_link_libraries(engine_renderer_tests PRIVATE engine_shaders_gfx_tests)
endif()
# What posing the trees costs on the frame's thread and on the poser's pool (flora_poser.h).
engine_module_bench(NAME renderer SOURCES bench/flora_bench.cpp bench/scene_read_bench.cpp
                                          bench/authored_params_bench.cpp bench/lamps_bench.cpp
                                          bench/wind_places_bench.cpp  # W231: a turn of the wind
                                          bench/terrain_tiles_bench.cpp)
# R404: what a live pipeline holds, by entry (docs/experiments/pipelines-before-the-first-frame.md,
# "What a live pipeline holds"). It opens a device, so its smoke run is a test of its own,
# bench.renderer.gpu, labelled `gpu` and taking the GPU lock per device as bench.gfx does; the
# module's other rows open none and stay in bench.renderer, outside the GPU chains, where this
# bench's cases say so and return. The modules are read through the build's manifest, as the shader
# library's test does.
if(TARGET engine_renderer_bench)
  target_sources(engine_renderer_bench PRIVATE bench/pipeline_hold_bench.cpp)
  target_compile_definitions(engine_renderer_bench PRIVATE
    ENGINE_SHADER_MANIFEST="${CMAKE_BINARY_DIR}/shaders/manifest.json")
  add_test(NAME bench.renderer.gpu
    COMMAND engine_renderer_bench --smoke --quiet --no-pin --filter=renderer.pipeline_hold)
  set_tests_properties(bench.renderer.gpu PROPERTIES LABELS "bench")
  # Its name is no module's bench, so what it runs is said here (T279; tools.affected checks it).
  engine_test_starts(bench.renderer.gpu engine_renderer_bench)
  engine_test_waits_for_gpu(bench.renderer.gpu)
  set_property(TEST bench.renderer.gpu APPEND PROPERTY ENVIRONMENT "ENGINE_GPU_LOCK_ON_DEVICE=1"
                                                                   "ENGINE_PIPELINE_CACHE=0")
endif()
if(TARGET engine_renderer_tests AND TARGET engine::sky AND TARGET engine::terrain)
  target_compile_definitions(engine_renderer_tests PRIVATE ENGINE_SKY_TESTS_TERRAIN=1)
endif()
# The HDR output test draws its second case under the sky capability's sky (E39).
if(TARGET engine_renderer_tests AND TARGET engine::sky)
  target_compile_definitions(engine_renderer_tests PRIVATE ENGINE_HDR_TESTS_SKY=1 ENGINE_FRAME_PASS_TESTS_SKY=1)
  target_compile_definitions(engine_renderer_tests PRIVATE ENGINE_WIND_PLACES_TESTS_SKY=1)
endif()
# The sand's detail is held to its CPU mirror in double precision, which lives beside the BSDF's
# in domain/gfx's tests (ground_detail_reference.h, brdf_reference.h): one mirror for both modules.
if(TARGET engine_renderer_tests)
  target_include_directories(engine_renderer_tests PRIVATE "${CMAKE_SOURCE_DIR}/domain/gfx/tests")
endif()
# The generators reach the scene reader through the registry, so the tests that read a scene naming
# one link its capability as a host does: its registrar is what makes the name one the reader knows.
engine_test_generators(engine_renderer_tests authored ruins sky terrain)
# The wind at a place's cases build a field through the capability's builder (W215). Where it is
# linked the cases require it in the registry: one that was refused for want of room left them
# passing with nothing checked (T406).
engine_test_generators(engine_renderer_tests wind_field)
if(TARGET engine_renderer_tests AND TARGET engine::wind_field)
  target_compile_definitions(engine_renderer_tests PRIVATE ENGINE_WIND_PLACES_TESTS_FIELD=1)
endif()
# The flora capability the same way (docs/subsystems/flora.md, "In a scene"): linked for its mesh
# generator's registrar, and the oasis scene's capture where the dunes it stands on are built too.
if(TARGET engine_renderer_tests AND TARGET engine::flora)
  engine_test_generators(engine_renderer_tests flora)
  target_compile_definitions(engine_renderer_tests PRIVATE ENGINE_RENDERER_TESTS_FLORA=1)
  if(TARGET engine::terrain)
    target_compile_definitions(engine_renderer_tests PRIVATE ENGINE_RENDERER_TESTS_FLORA_TERRAIN=1)
  endif()
  # A tree seated on a tread's edge and a cutting's lip (G201 stage 2) stands on a tile set's
  # edited ground: the tile-set capability linked for its `tiles` provider, as a host links it.
  if(TARGET engine::tileset)
    engine_test_generators(engine_renderer_tests tileset)
    target_compile_definitions(engine_renderer_tests PRIVATE ENGINE_RENDERER_TESTS_TILESET=1)
  endif()
endif()
# ENGINE_SOURCE_DIR is where the shadow caster measurement looks for the Khronos samples
# tools/fetch-samples.ps1 fetches into content/samples (through tests/support/test_paths.h). That
# case is skipped by default, and says so for a sample that is not there.
target_compile_definitions(engine_renderer_tests PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
# R527: the build's manifest, for the path of the compiler shader_reload_tests.cpp recompiles with.
target_compile_definitions(engine_renderer_tests PRIVATE
  ENGINE_SHADER_MANIFEST="${CMAKE_BINARY_DIR}/shaders/manifest.json")
