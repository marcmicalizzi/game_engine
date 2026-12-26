# flora capability (ADR-0027; docs/subsystems/flora.md): the deterministic tree solver — a species'
# parameters and a seed in, a mesh out — whose first species is the date palm.
#
# OPTIONAL creates ENGINE_WITH_FLORA (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its schema types, and its tests from the build, and the
# rest of the tree still builds and passes. That is the proof that the capability is additive.
# WHOLE_ARCHIVE keeps the module's static registration objects — its schema types — from being
# dropped by the linker because nothing references them.
#
# Pure CPU arithmetic over core modules and the mesh types it emits: `assets` for the mesh
# (`assets::MeshData`), `geometry` for the cluster build its container is made by, `materials` for
# the tiled sets its parts sample and `texture` for the records that say how their images are built
# (flora.md, "Materials"). No GPU, no ECS, no io: the callers read the file and the material pack
# and hand over the text and the pack.

# The capability's own types (ADR-0007): a species' parameters and the flora file. CAPABILITY ties
# them to the same switch, so they leave the build with it.
engine_schema_library(NAME flora_schemas SCHEMAS schemas/flora.schema CAPABILITY flora)

engine_module(NAME flora LAYER domain OPTIONAL WHOLE_ARCHIVE GENERATOR mesh:flora placement:sward
  DEPS base containers math hash json schema image assets geometry materials texture scene_gen flora_schemas profiling
  SOURCES src/atlas_share.cpp src/palm.cpp src/motion.cpp src/kit.cpp src/broadleaf.cpp src/conifer.cpp src/flora.cpp
          src/birch.cpp src/willow.cpp src/orchard.cpp src/ancient.cpp src/impostor.cpp src/shrub.cpp
          src/fern.cpp src/tuft.cpp src/herb.cpp src/companion.cpp src/species.cpp src/maturity.cpp
          src/sward.cpp src/sward_placement.cpp src/roots.cpp src/root_stem.cpp src/shrub_growth.cpp src/alpine.cpp
          src/regeneration.cpp src/axis_taper.cpp src/sward_steps.cpp)

# Three parts, flora.1 to flora.3, dealt by cmake/test-costs.txt: the whole suite took 1,226 s of
# the 1,500 s a test is given on a loaded machine (G302, 2026-12-16), and two parts would hold 612 s,
# past the 600 s of work a part has (ENGINE_TEST_WORK_TIMEOUT_S).
engine_module_tests(NAME flora PARTS 3
  SOURCES tests/flora_tests.cpp tests/species_tests.cpp tests/allometry_tests.cpp tests/atlas_share_tests.cpp
          tests/impostor_tests.cpp tests/understory_tests.cpp tests/sward_tests.cpp tests/sward_exclusion_tests.cpp tests/sward_forms_tests.cpp tests/sward_cover_tests.cpp tests/sward_crowns_tests.cpp
          tests/sward_step_border_tests.cpp
          tests/determinism_tests.cpp tests/size_table.cpp tests/growth_rules_tests.cpp tests/maturity_tests.cpp tests/roots_tests.cpp tests/shrub_growth_tests.cpp tests/shrub_far_form_tests.cpp tests/alpine_tests.cpp
          tests/regeneration_tests.cpp tests/axis_taper_tests.cpp tests/skirt_tests.cpp
          tests/sward_mix_tests.cpp tests/sward_far_share_tests.cpp tests/sward_band_tests.cpp)
# The growth-form tests read the meadow's recipes from content/test-scenes/meadow (G137). The target
# is absent where the capability is switched off (ENGINE_MINIMAL, ENGINE_WITH_FLORA=OFF).
if(TARGET engine_flora_tests)
  target_compile_definitions(engine_flora_tests PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
endif()
