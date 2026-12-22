# rocks capability (ADR-0027; docs/subsystems/rocks.md, roadmap G62): the deterministic rock
# solver — a shape's parameters and a seed in, a closed mesh out — for boulders, outcrops and scree.
#
# OPTIONAL creates ENGINE_WITH_ROCKS (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its schema types, and its tests from the build, and the
# rest of the tree still builds and passes — a scene's `.rock.json` mesh is then refused with the
# mesh-generator registry's sentence. That is the proof that the capability is additive.
# WHOLE_ARCHIVE keeps the module's static registration objects — its schema types and the mesh
# generators "rock", "deposit" and "ledge" — from being dropped by the linker because nothing references them.
#
# Pure CPU arithmetic over core modules and the mesh types it emits: `assets` for the mesh
# (`assets::MeshData`) and the generator registry, `geometry` for the cluster build its container
# is made by. `gfx` for one header, `domain/gfx/formation.h`: the world formation's f64 twin the
# shader is held to (W85), which a cliff's bedding reads so its beds are the terrain's bands; no
# device is ever made. No GPU or ECS. The placement generators write sampled recipes through io.

# The capability's own types (ADR-0007): the shapes' parameters and the rock file. CAPABILITY ties
# them to the same switch, so they leave the build with it.
# DEPS schemas: a cliff carries the scene's `engine.scene.Formation` (W85; rocks.md, "Geology").
engine_schema_library(NAME rocks_schemas SCHEMAS schemas/rocks.schema DEPS schemas CAPABILITY rocks)

engine_module(NAME rocks LAYER domain OPTIONAL WHOLE_ARCHIVE
  GENERATOR mesh:rock mesh:deposit mesh:ledge placement:cliffs placement:deposits placement:ledges
  DEPS base containers math hash json schema log io image assets geometry materials texture scene_gen
       gfx tunables rocks_schemas
  SOURCES src/solver.cpp src/cliff.cpp src/rocks.cpp src/cliffs_generator.cpp src/geology.cpp
          src/surface_bake.cpp src/deposits.cpp src/deposits_generator.cpp
          src/exposure.cpp src/ledges.cpp src/ledges_generator.cpp
          src/cliff_benches.cpp)

# NO_DEVICE: the cases reach gfx for its formation packing and the renderer's scene types, and open
# no device; they run in the CPU pool, not a GPU chain (roadmap T170, what-to-run.md).
engine_module_tests(NAME rocks NO_DEVICE
  SOURCES tests/rocks_tests.cpp tests/cliff_tests.cpp tests/cliffs_generator_tests.cpp
          tests/size_table.cpp tests/geology_tests.cpp tests/surface_bake_tests.cpp tests/deposits_tests.cpp
          tests/formation_tests.cpp tests/deposits_exclusion_tests.cpp
          tests/deposits_cone_tests.cpp tests/exposure_tests.cpp tests/ledges_tests.cpp
          tests/deposits_rest_tests.cpp tests/deposits_limit_tests.cpp
          tests/deposits_far_tests.cpp tests/deposits_site_tests.cpp
          tests/deposits_tiling_tests.cpp)

# The committed recipes in content/rocks/ are pinned by hash; the test finds them through
# test_paths.h, by this path or in a test bundle.
if(TARGET engine_rocks_tests)
  target_compile_definitions(engine_rocks_tests PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
endif()
