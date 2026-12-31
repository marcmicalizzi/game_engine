# gfx: the RHI (ADR-0006). Device discovery, instance and device creation with the feature
# chain the renderer needs, VMA-backed resources, and one-shot command submission. The render
# graph and the renderer systems build on this.
# Shaders every consumer of the RHI may draw with (the cluster path); test-only shaders stay in
# engine_shaders_gfx_tests below.
# No DEPENDS: engine_shaders() walks each source's #include graph itself, so brdf.slang,
# scene.slang, and visibility_resolve.slang (which visibility_resolve_rt.slang includes with the
# shadow rays defined in, and the two _water modules with the water branch) reach exactly the
# shaders that include them (cmake/EngineShaders.cmake).
# The material resolve's modules are LARGE_FUNCTION_SOURCES: slangc inlines each into one
# function of up to 300,000 instructions, and spirv-opt's global redundancy elimination over a
# function that size was the build's largest memory cost (30 GB for the largest variant), so they
# compile with Slang's -O2 with that pass made block-local (roadmap F31, cmake/EngineShaders.cmake,
# docs/experiments/resolve-cold-compile.md). Same call and directory as the rest, so no build tree
# keeps an old header of theirs ahead of the new one.
engine_shaders(NAME gfx SOURCES shaders/cluster_mesh.slang shaders/cluster_cull.slang
                             shaders/cluster_sw_raster.slang
                             shaders/resolve_half_sun.slang
                             # R162: the sun pass with half its rays, drawn only under renderer.shadow.sun_alternate.
                             shaders/sun_alternate.slang
                             # R154: where each pixel's surface was last frame, from the visibility buffer.
                             shaders/motion.slang
                             # R151: the resolve's pixel classes as depth, and the same for a scene with water.
                             shaders/resolve_classify.slang shaders/resolve_classify_water.slang
                             # R69: the world-space radiance cache's sample and fold passes.
                             shaders/gi_update.slang shaders/gi_update_terrain.slang
                             # R564: the sample pass as a tracing and a shading program (renderer.gi.split).
                             shaders/gi_split.slang shaders/gi_split_terrain.slang
                             shaders/path_trace_terrain.slang
                             # R344: the reference path tracer of a scene whose ground water wets.
                             shaders/path_trace_water.slang
                             # W430 (measurement only): the clusters a frame's rays hit, run by
                             # the census under renderer.rt.census_reach.
                             shaders/path_trace_reach.slang
                             shaders/hiz_build.slang shaders/cluster_vertex.slang
                             shaders/cluster_vertex_indexed.slang shaders/vertex_expand.slang
                             shaders/ray_visibility.slang shaders/clas_records.slang
                             shaders/deform.slang shaders/deform_alloc.slang
                             # W222: the three with the walker's trail, drawn only when renderer.trail.enabled is on at load.
                             shaders/deform_trail.slang shaders/deform_alloc_trail.slang shaders/clas_records_trail.slang
                             # R321 (measurement only): the records with the field kinds' drawn entries left out.
                             shaders/clas_records_field_out.slang shaders/clas_records_trail_field_out.slang
                             # R226: a traced frame's drawn-only entries by the mesh rasterizer, drawn only under renderer.trace.raster_drawn_only.
                             shaders/cluster_mesh_drawn_only.slang
                             # T165: folded arguments for the dispatches whose counts the GPU writes.
                             shaders/fold_args.slang
                             shaders/path_trace.slang shaders/pair_expand.slang
                             shaders/sky_luts.slang shaders/tlas_references.slang
                             # R152: each chunk of the frame's cluster set's count.
                             shaders/clas_chunks.slang
                             shaders/overlay.slang shaders/alpha_coverage.slang
                             shaders/opacity_micromap_bake.slang
               LARGE_FUNCTION_SOURCES
                             shaders/visibility_resolve.slang
                             shaders/visibility_resolve_rt.slang
                             shaders/visibility_resolve_water.slang
                             shaders/visibility_resolve_rt_water.slang
                             shaders/visibility_resolve_terrain.slang
                             shaders/visibility_resolve_rt_terrain.slang
                             shaders/visibility_resolve_water_terrain.slang
                             shaders/visibility_resolve_rt_water_terrain.slang
                             # R131: the same eight with stochastic mesh materials, drawn only by a scene that has one.
                             shaders/visibility_resolve_stochastic.slang shaders/visibility_resolve_rt_stochastic.slang
                             shaders/visibility_resolve_water_stochastic.slang
                             shaders/visibility_resolve_rt_water_stochastic.slang
                             shaders/visibility_resolve_terrain_stochastic.slang
                             shaders/visibility_resolve_rt_terrain_stochastic.slang
                             shaders/visibility_resolve_water_terrain_stochastic.slang
                             shaders/visibility_resolve_rt_water_terrain_stochastic.slang
                             # R373: two classes, sky and ground, as modules of their own (the class
                             # folded by slangc, RESOLVE_FOLD_CLASS) for the traced layered-ground
                             # variant with stochastic mesh materials and the traced water variant,
                             # drawn only under renderer.resolve.class_module.
                             shaders/visibility_resolve_rt_terrain_stochastic_sky.slang
                             shaders/visibility_resolve_rt_terrain_stochastic_ground.slang
                             shaders/visibility_resolve_rt_water_sky.slang
                             shaders/visibility_resolve_rt_water_ground.slang
                             # R462: the four untraced water modules with the reflection marched
                             # through the frame's own depth, drawn only under
                             # renderer.water.march_steps.
                             shaders/visibility_resolve_water_march.slang
                             shaders/visibility_resolve_water_terrain_march.slang
                             shaders/visibility_resolve_water_stochastic_march.slang
                             shaders/visibility_resolve_water_terrain_stochastic_march.slang
                             # R380: the water's reflection as a compute pass, over the resolve's own
                             # source; drawn only under renderer.water.reflect_pass. One module for
                             # each traced water variant of the resolve.
                             shaders/water_reflect_pass.slang shaders/water_reflect_pass_terrain.slang
                             shaders/water_reflect_pass_stochastic.slang
                             shaders/water_reflect_pass_terrain_stochastic.slang)
engine_module(NAME gfx LAYER domain
  DEPS base containers memory hash json log math platform schemas io gpu_lock time jobs tunables
  SOURCES src/adapter.cpp src/device.cpp src/device_memory.cpp src/device_caps.cpp
          src/requirements.cpp src/test_profile.cpp src/device_lost.cpp src/vma.cpp
          src/frame.cpp src/render_graph.cpp src/commands.cpp src/rhi_vulkan.cpp
          src/bindless.cpp src/swapchain.cpp src/capture.cpp src/shader_library.cpp src/pipeline_cache.cpp
          src/pipeline_batch.cpp src/pipeline_queue.cpp src/pipeline_runner.cpp src/pipeline_swap.cpp
          src/gpu_timer.cpp src/acceleration.cpp src/cluster_acceleration.cpp src/opacity_micromap.cpp
          src/display_probe.cpp src/rt_keep.cpp src/rt_cache_keep.cpp
          src/image_chunks.cpp src/light_grid.cpp src/decal.cpp src/wind_place.cpp
          # R495: a buffer or an image refused its memory, for a test (memory_refusal.h).
          src/memory_refusal.cpp
          # T417: the record of a run's pipeline requests (pipeline_record.h).
          src/pipeline_record.cpp)
target_link_libraries(engine_gfx PUBLIC engine_shaders_gfx)
# The display probe (display_probe.h, E39) asks DXGI for the outputs' luminances on Windows.
if(WIN32)
  target_link_libraries(engine_gfx PRIVATE dxgi)
endif()

# The Vulkan backend (docs/subsystems/gfx.md, "The RHI surface and the backend surface"). The
# Vulkan headers, volk and VMA are *not* on engine_gfx's public include path: its public headers
# name no Vulkan type, and a module that includes them compiles without ever seeing vulkan_core.h.
# `engine::gfx_vulkan` carries them instead, and only what owns a device, a swapchain or a surface
# links it — gfx itself, its tests, and engine-view, which presents. So the backend-facing header
# set (include/domain/gfx/backend/vulkan/) is confined by the build as well as by the lint
# (`vulkan-backend-include` in tools/lint.ps1): anything else that includes it fails to find
# volk.h. engine_gfx links it PRIVATE, which for a static library still hands volk's library to
# every executable that links gfx (as LINK_ONLY) without handing over its headers.
add_library(engine_gfx_vulkan INTERFACE)
add_library(engine::gfx_vulkan ALIAS engine_gfx_vulkan)
target_link_libraries(engine_gfx_vulkan INTERFACE volk::volk GPUOpen::VulkanMemoryAllocator)
# Third-party headers: the engine's warning policy applies to engine code only.
target_include_directories(engine_gfx_vulkan SYSTEM INTERFACE
  $<TARGET_PROPERTY:Vulkan::Headers,INTERFACE_INCLUDE_DIRECTORIES>
  $<TARGET_PROPERTY:volk,INTERFACE_INCLUDE_DIRECTORIES>
  $<TARGET_PROPERTY:VulkanMemoryAllocator,INTERFACE_INCLUDE_DIRECTORIES>)
target_link_libraries(engine_gfx PRIVATE engine_gfx_vulkan)

# Two CTest tests over the one executable, gfx.1 and gfx.2, dealt as the renderer's parts are (285 s
# in msvc-debug and 543 s on the Titan Xp on gate b57, 929 s in its first run behind other suites'
# holds; docs/ci/what-to-run.md, "Parts dealt by cost"); the files added by target_sources below are
# dealt too, since the deal reads the target's sources at the end of this file. CONFIG_INVARIANT:
# nothing here depends on a capability, so the off-configurations may leave the GPU cases to the
# all-on suite (docs/ci/what-to-run.md, "The off-configurations' GPU cases").
engine_module_tests(NAME gfx PARTS 2 CONFIG_INVARIANT
  SOURCES tests/adapter_tests.cpp tests/device_tests.cpp tests/requirements_tests.cpp
          tests/opacity_micromap_tests.cpp
          tests/size_table.cpp
          # NoContraction read from the modules that claim exact arithmetic (R237); no device.
          tests/exact_arithmetic_tests.cpp
          # The output encode's CPU side (display.h): steps, the noise, the dither's ends, and a
          # 10-bit capture's reduction to 8 bits; no device.
          tests/display_tests.cpp
          # The look's curve (look.h, look_reference.h, R472): its slopes, a grey to the bit, the hue
          # ramps beside the per-channel shoulder's, and the codes of a dark ramp; no device.
          tests/look_tests.cpp
          # A shading rate by region's sides and windows (visibility_resolve.h, R126); no device.
          tests/half_rate_tests.cpp
          # The world-space cache's key, levels and stride (gi_cache.h, R69); no device.
          tests/gi_cache_key_tests.cpp
          # The scene's wind and the sea state it raises (wind.h, W136); no device.
          tests/wind_tests.cpp
          # The wind at a place: the field's sampler and its builders' registry (wind_place.h, W215);
          # no device.
          tests/wind_place_tests.cpp
          # What stands overhead: the map's words and its sampler (overhead.h, W407); no device.
          tests/overhead_tests.cpp
          # Foliage optics' closed forms against a sphere of normals (brdf_reference.h, R164); no
          # device.
          tests/foliage_reference_tests.cpp
          # What the specular lobe returns, integrated, and the fit of it (energy_fit.h, R386); no
          # device.
          tests/energy_fit_tests.cpp
          # The canopy's gap law (canopy.h, canopy_reference.h, G250): the mirror against the
          # grounding page's table and the f32 form the shader runs against the mirror; no device.
          tests/canopy_tests.cpp
          # The sward vertex's own shade (sward_shade.h, sward_shade_reference.h, G245): the f32
          # form the shader runs against the mirror, and whose band ends its fade; no device.
          tests/sward_shade_tests.cpp
          # A sward's card shaded as the blades it stands for (sward_card.h, sward_card_reference.h,
          # G305): the f32 form the shader runs against the leaves summed one by one, the patch's
          # turn, and the near form's mean at the sward's three suns; no device.
          tests/sward_card_tests.cpp
          # The indirect highlight's direction and its own occlusion (highlight_occlusion.h,
          # highlight_occlusion_reference.h, R458): the f32 form the shader runs against the lobe
          # summed over its half vectors; no device.
          tests/highlight_occlusion_tests.cpp
          # The share of a highlight from above the world's horizon (highlight_horizon_reference.h,
          # R539): the lobe summed, and each closed form that could stand for it printed beside it;
          # no device.
          tests/highlight_horizon_tests.cpp
          # That share as the shader runs it (highlight_horizon.h, R539): the f32 form against the
          # chosen one in double, its guards and its ends; no device.
          tests/highlight_horizon_twin_tests.cpp
          # A shadow ray's point on the sun's or the moon's disc (sun_disc.h, sun_disc_reference.h,
          # R455): on the disc, its light's spread and moments over a cycle; no device.
          tests/sun_disc_tests.cpp
          # The sky mirror's direct and diffuse light on level ground against published clear-sky
          # models (sky_reference.h, R182); no device.
          tests/sky_balance_tests.cpp
          # The sky mirror's luminance straight overhead against the standard clear sky of low
          # turbidity (sky_reference.h, R529); no device.
          tests/sky_zenith_tests.cpp
          # A lit region's glow in the sky mirror: thin air's closed form, linearity, a city's dome
          # and the 16 lux switch (sky_reference.h, W350); no device.
          tests/sky_glow_tests.cpp
          # The keep rule of a frame past the ray tracing chain's capacity (rt_keep.h, R174); no
          # device.
          tests/rt_keep_tests.cpp
          # A lost device's names and its test seam's reading (device_lost.h, T212); no device.
          tests/device_lost_tests.cpp
          # The mirror ray's cut by distance and the may-reflect bit's guard by class (reflect_cut.h,
          # visibility_resolve.h, R253); no device.
          tests/reflect_cut_tests.cpp
          # Which lights reach a point (light_grid.h, R87): the grid never leaves out a light that
          # reaches; no device.
          tests/light_grid_tests.cpp
          # What a frame short of its structure cache and its own set keeps (rt_cache_keep.h, R190);
          # no device.
          tests/rt_cache_keep_tests.cpp
          # A ray marched through a frame's own depth: what it meets, what it refuses and how its
          # answer runs out, over made-up depths (depth_march.h, R462); no device.
          tests/depth_march_tests.cpp
          # A decal's box, its block and its blend (decal.h, decal_reference.h, R467); no device.
          tests/decal_tests.cpp
          # The pipeline queue's rules through a fake compiler (pipeline_queue.h, R402); no
          # device.
          tests/pipeline_queue_tests.cpp
          # A settings change's list swapped at a frame's boundary, and the queue's two kinds of
          # region counted apart (pipeline_swap.h, R405); no device.
          tests/pipeline_swap_tests.cpp
          # A live body's flow drawn on its surface, by its reference in double
          # (water_live_detail_reference.h, R274); no device.
          tests/water_live_detail_tests.cpp
          # Glossy reflections: the band's weights, the lobe's sample and its sequence, by their
          # reference in double (glossy_reference.h, R456); no device.
          tests/glossy_tests.cpp
          # The puddles' map as a pixel reads it (standing_water.h, W409): the f32 lookup the shader
          # runs against the lattice in exact arithmetic, its edge from two eyes; no device.
          tests/standing_water_tests.cpp
          # The ground's snow on a boulder, a roof and a log, by its reference in double
          # (snow_cover_reference.h, W410); no device.
          tests/snow_cover_tests.cpp
          # A detail map's fade against its mirror in double: what it draws and what it hands to the
          # roughness sum to the map's mean at every footprint (detail_map_reference.h, R468); no
          # device.
          tests/detail_map_tests.cpp)

# Shaders used by the RHI's own tests: the first .slang through the toolchain.
engine_shaders(NAME gfx_tests
  SOURCES shaders/fill.slang shaders/scale.slang shaders/bindless_copy.slang shaders/bda_fill.slang
          shaders/triangle.slang shaders/sky_probe.slang shaders/reconstruct_probe.slang
          shaders/world_eye_probe.slang shaders/terrain_material_probe.slang shaders/micromap_probe.slang
          shaders/terrain_mask_probe.slang shaders/deform_alloc_reference.slang
          shaders/formation_probe.slang shaders/exact_probe.slang
          # R462: the depth march over a made-up buffer.
          shaders/depth_march_probe.slang
          shaders/gi_key_probe.slang
          # W408: a wet surface's term and what it reads of the material table.
          shaders/wet_surface_probe.slang
          shaders/standing_water_probe.slang  # W409
          # W410: snow_cover.slang's arithmetic alone, held to its reference in double.
          shaders/snow_cover_probe.slang
          # R468: the detail map's share, slope and roughness, the shader's own functions.
          shaders/detail_map_probe.slang
          # R303: the pool pass at its old group width, held to the shipped module's bytes.
          shaders/deform_group128.slang
          # R190: the structure cache's overflow kept by a key of the scene, with its two instance
          # lookups. No frame records them; the one a frame takes moves to the module's own list.
          shaders/clas_records_cache_keyed.slang shaders/clas_records_cache_keyed_runs.slang
  # R384: the layered ground's parts as measurement folds, a resolve module no engine binary
  # embeds or draws; a flight swaps its SPIR-V in by a --shaders manifest. Compiled as the resolve's
  # own are (LARGE_FUNCTION_SOURCES), so it is the drawn variant's program at word 0.
  LARGE_FUNCTION_SOURCES shaders/visibility_resolve_rt_terrain_stochastic_parts.slang)
if(TARGET engine_gfx_tests)
  target_sources(engine_gfx_tests PRIVATE tests/compute_tests.cpp tests/frame_tests.cpp
                                          tests/device_memory_tests.cpp tests/image_chunks_tests.cpp
                                          tests/pipeline_cache_tests.cpp
                                          # T417: a creation's key with no device, and on one the
                                          # log's line and the record of slow creations; the record
                                          # of requests, mostly without a device.
                                          tests/pipeline_key_tests.cpp tests/pipeline_log_tests.cpp
                                          tests/pipeline_record_tests.cpp
                                          # R501: the constants a pipeline may set, and one more.
                                          tests/specialization_tests.cpp
                                          # T448: a full timer counts the zones it drops.
                                          tests/gpu_timer_tests.cpp
                                          # R495: an allocation refused on asking.
                                          tests/memory_refusal_tests.cpp
                                          # R536: the validation layer's synchronization checks and
                                          # the count of its messages; two cases need a device.
                                          tests/validation_tests.cpp
                                          # T527: a device's creation over a made-up driver whose
                                          # device list fails, shrinks or grows; no device.
                                          tests/device_enumeration_tests.cpp
                                          tests/render_graph_tests.cpp tests/bindless_tests.cpp
                                          tests/raster_tests.cpp tests/mesh_shader_tests.cpp
                                          tests/capture_tests.cpp tests/swapchain_tests.cpp
                                          tests/shader_library_tests.cpp tests/cull_tests.cpp
                                          tests/visibility_tests.cpp tests/occlusion_tests.cpp tests/occlusion_lod_tests.cpp
                                          tests/shading_tests.cpp tests/attributes_tests.cpp
                                          tests/highlight_resolve_tests.cpp
                                          tests/highlight_fade_tests.cpp
                                          # R539: the horizon in it, a wall's and a level floor's.
                                          tests/highlight_horizon_resolve_tests.cpp
                                          tests/dielectric_specular_tests.cpp
                                          tests/transmission_tests.cpp
                                          # R469: a clear coat; its last case alone needs a device.
                                          tests/clear_coat_tests.cpp
                                          tests/authored_tangent_tests.cpp tests/tangent_convention_tests.cpp
                                          tests/vertex_path_tests.cpp tests/cone_tests.cpp
                                          tests/rt_tests.cpp tests/rt_cluster_tests.cpp
                                          tests/clas_records_tests.cpp tests/scene_tests.cpp
                                          tests/rt_cache_keyed_tests.cpp
                                          tests/deform_tests.cpp tests/skin_tests.cpp tests/morph_deform_tests.cpp
                                          tests/flora_deform_tests.cpp tests/deform_alloc_tests.cpp
                                          tests/sampling_tests.cpp tests/stream_tests.cpp
                                          tests/ground_detail_tests.cpp
                                          tests/ground_detail_preview_tests.cpp
                                          tests/sky_tests.cpp tests/reconstruct_tests.cpp
                                          tests/world_eye_tests.cpp
                                          # R583: a cached structure's hit and the pool's table, by
                                          # the sources with no device and by a probe on one.
                                          tests/cached_hit_tests.cpp
                                          # R463: the bounce cache's key, the shader's against
                                          # gi_cache.h's by value.
                                          tests/gi_key_probe_tests.cpp
                                          tests/water_shading_tests.cpp tests/terrain_material_tests.cpp
                                          tests/water_live_ground_tests.cpp
                                          tests/wet_ground_tests.cpp tests/wet_surface_tests.cpp
                                          tests/standing_water_probe_tests.cpp
                                          tests/snow_cover_probe_tests.cpp
                                          tests/stochastic_material_tests.cpp
                                          tests/formation_tests.cpp
                                          # R462: the depth march on a card against its mirror.
                                          tests/depth_march_probe_tests.cpp
                                          tests/detail_map_shading_tests.cpp)
  # ENGINE_SOURCE_DIR is where the morph test looks for the Khronos samples tools/fetch-samples.ps1
  # fetches into content/samples (through tests/support/test_paths.h, so a bundle made with
  # -WithSamples finds its own copy); without them that case says so and passes.
  target_compile_definitions(engine_gfx_tests PRIVATE
    ENGINE_SHADER_MANIFEST="${CMAKE_BINARY_DIR}/shaders/manifest.json"
    ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  # engine::anim is the CPU reference the skinning test holds `deform.slang` to; engine::assets
  # imports the morph samples for the chain's real-file case. Tests only: gfx itself reads neither.
  # engine::gfx_vulkan: the RHI's own tests reach behind it through the backend set, as its
  # sources do (descriptor sets, raw barriers, image copies the RHI does not wrap).
  target_link_libraries(engine_gfx_tests PRIVATE engine_shaders_gfx_tests engine::geometry
                                                 engine::anim engine::assets engine::window
                                                 engine::image engine::gfx_vulkan)
  # A process that sets one specialization constant past the limit, which ends it, for the case that
  # reads how it died (R501). Named engine_* so tools/package-tests.ps1 carries it into a bundle.
  add_executable(engine_gfx_specialization_probe tests/specialization_probe_main.cpp)
  target_link_libraries(engine_gfx_specialization_probe PRIVATE engine::gfx engine::platform)
  engine_apply_warnings(engine_gfx_specialization_probe)
  add_dependencies(engine_gfx_tests engine_gfx_specialization_probe)
  target_compile_definitions(engine_gfx_tests PRIVATE
    ENGINE_GFX_SPECIALIZATION_PROBE_PATH="$<TARGET_FILE:engine_gfx_specialization_probe>")
endif()

# The occupancy reference loads (roadmap R286; docs/experiments/occupancy-reference-loads.md): the
# same work with little and with much live state, for arithmetic, dependent reads and ray queries.
# The bench opens a device, so its smoke run is a `gpu` test and takes the GPU lock per device as a
# test does (the bench main does not set the switch; its environment here does), with no pipeline
# cache, like every test. R290 adds the instruction kind, one module a step of its hot path's
# footprint (occupancy_icache.slang says why its path is written in blocks), and the control that
# caps occupancy by shared memory alone. The 4,096-copy step is built only on asking: slangc peaks
# at 1.1 GB on it and the driver takes two minutes an entry to create its pipeline (bench.md,
# "The occupancy reference loads").
option(ENGINE_GFX_BENCH_ICACHE_4096 "Build the occupancy bench's 4,096-copy instruction step" OFF)
engine_module_bench(NAME gfx SOURCES bench/occupancy_bench.cpp)
if(TARGET engine_gfx_bench)
  set(_gfx_bench_icache_large)
  if(ENGINE_GFX_BENCH_ICACHE_4096)
    set(_gfx_bench_icache_large bench/shaders/occupancy_icache_k4096.slang)
    target_compile_definitions(engine_gfx_bench PRIVATE ENGINE_GFX_BENCH_ICACHE_4096=1)
  endif()
  engine_shaders(NAME gfx_bench
    SOURCES bench/shaders/occupancy_loads.slang bench/shaders/occupancy_rays.slang
            bench/shaders/occupancy_icache_k64.slang bench/shaders/occupancy_icache_k256.slang
            bench/shaders/occupancy_icache_k1024.slang ${_gfx_bench_icache_large})
  target_link_libraries(engine_gfx_bench PRIVATE engine_shaders_gfx_bench)
  engine_test_waits_for_gpu(bench.gfx)
  if(TEST bench.gfx)
    set_property(TEST bench.gfx APPEND PROPERTY ENVIRONMENT "ENGINE_GPU_LOCK_ON_DEVICE=1"
                                                            "ENGINE_PIPELINE_CACHE=0")
  endif()
endif()
