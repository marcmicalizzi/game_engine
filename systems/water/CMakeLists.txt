# water capability (ADR-0027; docs/subsystems/water.md; roadmap S63): a scene's water bodies
# (`engine.scene.WaterBody`) as surfaces — a mesh per body with the depth under every vertex,
# through the placement generator "water" the renderer's scene reader expands the block by — and
# the depth at a point a walker wades by.
#
# OPTIONAL creates ENGINE_WITH_WATER (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module and its tests from the build, and the rest of the tree
# still builds and passes — the renderer then refuses a scene with a `water` block with a sentence.
# WHOLE_ARCHIVE keeps the registrar (src/scene_generator.cpp), which nothing references, from being
# dropped by the linker.
#
# `scene_gen` for the registry and the ground; `schemas` for the block's type, which is the scene
# format's; `geometry` for the derived-data root the meshes are written under; `io` to write them.
# No renderer: the water material and the resolve's branch are the renderer's and gfx's.
engine_module(NAME water LAYER systems OPTIONAL WHOLE_ARCHIVE
  GENERATOR placement:water placement:water_channel
  DEPS base containers math hash json schema schemas io log geometry scene_gen
  SOURCES src/water.cpp src/fill.cpp src/outline_mesh.cpp src/channel.cpp src/scene_generator.cpp src/query.cpp
          src/outline_index.cpp src/live_levels.cpp)

# water_tests.cpp: the shapes, the mesh and its depths over a synthetic ground, `depth_at`, the
# GLB, the generator through the registry, and the renderer's material packing; no device.
# water_scene_tests.cpp: the renderer's reader over a scene with a `water` block (meshes, instances,
# materials, the collision mark), and on a GPU the oasis pool's captures with and without it.
#
# PARTS 6 (T454; five since T416, four since T386): the suite's work is mostly the driver's first
# compiles of the water resolve's pipelines, so it swings with what the driver's cache kept. On
# 2026-12-21, after a night of changes to those shaders, it was 1,913 s in msvc-debug, three parts
# of 638 s against a GPU test's 600 s of work, which a configure refuses; four were 479, 478, 478
# and 478 s (docs/ci/parts-and-the-line.md, "The water suite in four parts"). A day on, with the
# estimates of files not yet measured, the rows are 2,179 s and four parts 545 s, one new test file
# from the line; five are 453 s at the most, which is one file ("The renderer's suite in seven
# parts, the water's in five", the same page). By the rows of 2026-12-24 five are 573 s, ten
# rows of them estimates and one measured row from a refusal; six are 477 s at the most, and no file
# is more than 305 s ("The water's three long files, split", the same page).
engine_module_tests(NAME water PARTS 6
  SOURCES tests/water_tests.cpp tests/query_tests.cpp tests/water_scene_tests.cpp tests/fill_tests.cpp tests/shore_scene_tests.cpp tests/size_table.cpp tests/swash_tests.cpp tests/swash_scene_tests.cpp
          tests/channel_tests.cpp tests/channel_scene_tests.cpp tests/reflect_scene_tests.cpp
          tests/wet_ground_scene_tests.cpp
          tests/refract_scene_tests.cpp
          # T454: the cases that compile pipelines of their own on a cold card, a file each: the
          # reflected bank of sand, the eye under the water, and a coloured bed under it; R467: a
          # decal on what stands there.
          tests/reflect_bank_tests.cpp tests/water_eye_scene_tests.cpp
          tests/vertex_colour_bed_tests.cpp tests/decal_bed_tests.cpp
          # S107: ground outside an outline is dry ground, whatever its height.
          tests/dry_bank_scene_tests.cpp
          # R151: the resolve by pixel class on a basin, the ground by the module without water.
          tests/resolve_class_water_tests.cpp
          # W370, R316: the same from under the water, and the resolve's measurement words and the
          # reflection's shortcut (T454: apart, for the pipelines each compiles).
          tests/resolve_class_under_water_tests.cpp tests/resolve_sweep_water_tests.cpp
          # W136: the "water wind" pass and the lift's bound, on a GPU.
          tests/wind_scene_tests.cpp
          # W161: a channel's water lit as the scene lets it, and shaded by its vertices.
          tests/channel_light_scene_tests.cpp
          # W172: the surface over a channel's clasts, its limits and its packing, and on a GPU
          # a riffle 12 cm deep over flat ground with and without them.
          tests/channel_relief_tests.cpp
          # W387: that surface's wave held to a flume's table, behind its switch; a probe on a GPU.
          tests/channel_flume_tests.cpp
          # W188: a harbour's outline of any shape, as a polygon and as a fill bounded by one.
          tests/outline_tests.cpp
          # W192: a live body drawn by every rasterizer and the ray path, which agree.
          tests/live_body_scene_tests.cpp
          # W233: a live body's drawn waterline on a shallow bank lies on its depth's zero.
          tests/live_body_shore_tests.cpp
          # W338: ripples under a light wind, the onset and the capillary-gravity bands; no device.
          tests/ripple_tests.cpp
          # W338 stage 2: cat's paws, the gust field and its word; and on a GPU the resolve's
          # reading of the ripples' bit and the word, by a compute probe.
          tests/gust_tests.cpp
          # W234: many channels' stretches by place answer as the scan of every stretch; no device.
          tests/channel_index_tests.cpp
          # W246: a body's outline bounded by place answers as without it; no device.
          tests/outline_index_tests.cpp
          # W249: the meshes the rings' plan lays, pinned by a hash; no device.
          tests/mesh_pin_tests.cpp
          # W227: a read whose host cannot run a live domain draws its start body; no device.
          tests/live_claim_trial_tests.cpp
          # W241: a live grid body's levels fit to its state, on the CPU; no device.
          tests/live_levels_tests.cpp
          # W241: the pass that fits them on the card, against that rule, and a scene drawn with it.
          tests/live_fit_tests.cpp
          # W360: a fall's foot at a live domain's edge is the grid body's plunge, drawn on its state.
          tests/live_plunge_tests.cpp
          # W190: an open body's plane meets its outline and its depth map's square as one surface.
          tests/open_seam_scene_tests.cpp
          # W373: still water drawn baked and live over one hollow, compared term by term.
          tests/still_pool_pair_tests.cpp
          # R329: the reflection shortcut's ambient half over a shaded bank, with the bounce's cache on.
          tests/reflect_ambient_scene_tests.cpp
          # R330: the wet ground's reach table, on the CPU and drawn.
          tests/wet_reach_tests.cpp tests/wet_reach_scene_tests.cpp
          # W370: an eye under a body's surface: the window, the path's light, the switch; no device.
          tests/water_eye_tests.cpp
          # R380: the water's reflection from a pass of its own is the resolve's own bytes.
          tests/water_reflect_pass_tests.cpp
          # R462: the reflection through the frame's own depth, where nothing is traced.
          tests/water_march_tests.cpp
          # W133: whitecaps and wind streaks, their cover counted over the double mirror; no device.
          tests/whitecap_tests.cpp
          # R344: the reference path tracer's wet ground against the resolve's.
          tests/wet_reference_scene_tests.cpp
          # W408: the wet band a body states on a wall that stands in it, read, laid and drawn.
          tests/wet_wall_tests.cpp
          # W408: a wet slab seen under the pool's water, from over it and from in it.
          tests/wet_slab_tests.cpp
  DEPS renderer gfx tunables)
if(TARGET engine_water_tests)
  target_compile_definitions(engine_water_tests PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  # refract_scene_tests.cpp and water_eye_scene_tests.cpp hold the light under the water to gfx's
  # double-precision water reference (S86, W370), and decal_bed_tests.cpp a decal to its decals'
  # (R467), which live with gfx's tests;
  # wind_scene_tests.cpp opens its device through the renderer's test profile (test_device.h).
  target_include_directories(engine_water_tests PRIVATE ${CMAKE_SOURCE_DIR}/domain/gfx/tests
                                                        ${CMAKE_SOURCE_DIR}/systems/renderer/tests)
endif()
# W172: water.slang's waves over the clasts, read back from a compute probe and held to their
# double mirror in channel.h (channel_relief_tests.cpp and W387's channel_flume_tests.cpp;
# tests/shaders/clast_probe.slang). W338 stage 2: its reading of the ripples' bit and the gust word
# (gust_tests.cpp; gust_probe.slang).
engine_shaders(NAME water_tests SOURCES tests/shaders/clast_probe.slang
                                        tests/shaders/gust_probe.slang)
if(TARGET engine_water_tests AND TARGET engine_shaders_water_tests)
  target_link_libraries(engine_water_tests PRIVATE engine_shaders_water_tests)
endif()
# W215: the wind street's trees and pools read the wind at their places; no device. Its scene
# (content/test-scenes/wind-street) stands on the dunes under the earth's sky and asks for a wind
# field, which are three capabilities', none of them one the water requires (T508): each is linked
# where it is built, as a host links it, and the cases that read the scene are compiled only where
# all three are, because the read is refused without any one of them. The definition is for the one
# such case of early_variant_tests.cpp, whose other case needs none of the three.
engine_test_generators(engine_water_tests terrain sky wind_field)
if(TARGET engine_water_tests AND TARGET engine::terrain AND TARGET engine::sky
   AND TARGET engine::wind_field)
  target_sources(engine_water_tests PRIVATE tests/wind_street_tests.cpp)
  target_compile_definitions(engine_water_tests PRIVATE ENGINE_WATER_TESTS_WIND_STREET=1)
endif()
# W67: the native authored source and water's ground view must describe the same bottom.
if(TARGET engine_water_tests AND TARGET engine::tileset)
  target_sources(engine_water_tests PRIVATE tests/tileset_ground_tests.cpp)
  target_link_libraries(engine_water_tests PRIVATE engine::tileset)
endif()
# S100: a lifted body beside a streamed tail of swaying palms, whose growth must reach the deform
# table's per-frame copies the water keeps (the forest's device loss); the palm is the flora
# capability's, linked as a host links it (its registrar names the mesh generator).
if(TARGET engine_water_tests AND TARGET engine::flora)
  # R396: the early compile's water module against the load's, over scenes that name a tree.
  target_sources(engine_water_tests PRIVATE tests/lifted_tail_tests.cpp tests/early_variant_tests.cpp)
  target_link_libraries(engine_water_tests PRIVATE engine::flora)
endif()
# The oasis pool stands in the dunes under the earth's sky with scattered rocks at its shore, which
# are three capabilities': linked as a host links them (their registrars name the generators; the
# dunes and the sky are linked above, for the wind street too), and the cases over that scene
# compiled only where all three are.
if(TARGET engine_water_tests AND TARGET engine::terrain AND TARGET engine::sky
   AND TARGET engine::scatter)
  target_link_libraries(engine_water_tests PRIVATE engine::scatter)
  target_compile_definitions(engine_water_tests PRIVATE ENGINE_WATER_TESTS_DUNES=1)
endif()
