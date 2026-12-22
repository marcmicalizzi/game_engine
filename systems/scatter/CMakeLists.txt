# scatter capability (ADR-0027, ADR-0046; docs/subsystems/scatter.md): the scatter generator (plan
# 07 §7.6, roadmap G37), which places instances of a few meshes over the ground deterministically,
# by rule — a tiled, seeded Poisson-disc per kind, a density field, slope, height and region rules,
# exclusions and a budget — as the placement generator "scatter" in the scene-generator registry.
#
# OPTIONAL creates ENGINE_WITH_SCATTER (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its schema library and its tests from the build, and the
# rest of the tree still builds and passes — the renderer then refuses a scene naming "scatter"
# with the registry's sentence. That is the proof that the capability is additive. WHOLE_ARCHIVE
# keeps the registrar (src/scene_generator.cpp), which nothing references, from being dropped.

# The layer's types (ADR-0007): `engine.scatter.Layer` and what it holds, the capability's own so
# the switch takes them out with it.
engine_schema_library(NAME scatter_schemas SCHEMAS schemas/scatter.schema CAPABILITY scatter)

# `scene_gen` for the registry and the ground a placement stands on; `texture` for a `.tex` mask
# (density or exclusion); `io` for the mask, an excluded layer's file and the procedural rock's
# GLB; `jobs` for a whole read's tiles on the performance pool. No renderer, no document: what it
# makes is `scene_gen::Placements`, which the scene reader and the world's placements consumer turn
# into instances.
engine_module(NAME scatter LAYER systems OPTIONAL WHOLE_ARCHIVE GENERATOR placement:scatter
  DEPS base containers math hash json schema schemas io log jobs time geometry scene_gen texture
       scatter_schemas
  SOURCES src/placer.cpp src/rock.cpp src/scene_generator.cpp)

# scatter_tests.cpp: the placer on the CPU over a synthetic ground (determinism, tiling, spacing,
# rules, density, exclusions, budget, the pinned hash) and through the registry.
# scatter_scene_tests.cpp: a scene naming a layer read by the renderer's reader, and on a GPU the
# placed rocks in the capture's ids channel standing on the drawn ground.
# scatter_seam_tests.cpp: the exclusion by earlier placements and the moving ground, on the placer
# and through the world's placements consumer (world: a non-capability module).
# scatter_dense_tests.cpp: a dense tile's bytes pinned, and how the placer reaches them (W236).
# scatter_keep_tests.cpp: a large placement kept past its kind's `far` by its size (W84): the
# renderer's rule, the placer, the registry and the world's consumer over a streamed field.
engine_module_tests(NAME scatter
  SOURCES tests/scatter_tests.cpp tests/scatter_scene_tests.cpp tests/scatter_seam_tests.cpp tests/scatter_exclusion_tests.cpp
          tests/scatter_site_tests.cpp tests/scatter_dense_tests.cpp tests/scatter_keep_tests.cpp
          tests/size_table.cpp
  DEPS renderer gfx world)

# The scattered variant of desert-endless is held field for field to the scene beside it.
if(TARGET engine_scatter_tests)
  target_compile_definitions(engine_scatter_tests PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
endif()
# The moving ground's case through the world's consumer stands its layers on the dunes, which are
# the terrain capability's: linked as a host links it (its registrar names the provider), and the
# case compiled only where it is.
if(TARGET engine_scatter_tests AND TARGET engine::terrain)
  target_link_libraries(engine_scatter_tests PRIVATE engine::terrain)
  target_compile_definitions(engine_scatter_tests PRIVATE ENGINE_SCATTER_TESTS_DUNES=1)
endif()
# The rock field's case reads a scene whose kinds name the rock solver's recipes (`.rock.json`,
# docs/subsystems/rocks.md): the rocks capability linked as a host links it, for its mesh
# generator's registrar, and the case compiled only where it is. The scatter itself names none.
if(TARGET engine_scatter_tests AND TARGET engine::rocks)
  target_link_libraries(engine_scatter_tests PRIVATE engine::rocks)
  target_compile_definitions(engine_scatter_tests PRIVATE ENGINE_SCATTER_TESTS_ROCKS=1)
endif()
engine_module_bench(NAME scatter SOURCES bench/scatter_bench.cpp)
