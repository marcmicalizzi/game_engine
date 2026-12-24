# fracture capability (ADR-0027; docs/subsystems/fracture.md, roadmap S47): a solid broken into
# convex chunks before anything strikes it, by its material's law, in exact integer arithmetic.
#
# OPTIONAL creates ENGINE_WITH_FRACTURE (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its tests, and its bench from the build, and the rest
# of the tree still builds and passes. That is the proof that the capability is additive.
#
# Layer: domain. A kernel over core modules alone: a triangle mesh and a law in, chunks out, with
# no entity, no device and no file. Nothing registers itself, so WHOLE_ARCHIVE is not asked for:
# until something calls it, the linker drops all of it.

engine_module(NAME fracture LAYER domain OPTIONAL
  DEPS base containers math hash memory jobs
  SOURCES src/law.cpp src/cell.cpp src/solid.cpp src/sites.cpp src/fracture.cpp src/chunk_mesh.cpp)

# The case that hands every chunk to the physics backend is compiled where physics is: a test-only
# dependency, which a build with `ENGINE_WITH_PHYSICS=OFF` simply leaves out.
set(_fracture_test_sources
  tests/wide_tests.cpp tests/law_tests.cpp tests/fracture_tests.cpp tests/refusal_tests.cpp
  tests/chunk_mesh_tests.cpp tests/determinism_tests.cpp tests/size_table.cpp)
set(_fracture_test_deps "")
if(TARGET engine_physics)
  list(APPEND _fracture_test_sources tests/physics_hull_tests.cpp)
  list(APPEND _fracture_test_deps physics)
endif()
engine_module_tests(NAME fracture
  SOURCES ${_fracture_test_sources} DEPS ${_fracture_test_deps})

# A block by the graded law at three chunk counts, on one thread.
engine_module_bench(NAME fracture
  SOURCES bench/fracture_bench.cpp)
