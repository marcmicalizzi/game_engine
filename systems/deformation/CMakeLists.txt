# deformation capability (ADR-0027, ADR-0026): a materialized entity with a `world::Transform` and a
# `deformation::DeformableVolume` gets a cage in the physics world its host made, and what the cages
# of that world cost is held against ADR-0029's two budgets (docs/subsystems/deformation.md).
#
# OPTIONAL creates ENGINE_WITH_DEFORMATION (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its tests, and its bench from the build, and the rest
# of the tree still builds and passes. That is the proof that the capability is additive.
# WHOLE_ARCHIVE keeps the generated schema types' static registration objects from being dropped by
# the linker because nothing references them.

# The capability graph (docs/plan/08-toolchain.md section 8.5). Volumes hang on entities and their
# cages live in a physics world. `bodies` is here because its step is what advances them in a
# scheduled world: the library links none of its code, the tests and the bench do.
engine_capability_requires(deformation ecs physics bodies)

# The capability's own component type (ADR-0007).
engine_schema_library(NAME deformation_schemas SCHEMAS schemas/deformation.schema
  CAPABILITY deformation DEPS schemas)

engine_module(NAME deformation LAYER systems OPTIONAL WHOLE_ARCHIVE
  DEPS base containers math log ids sim ecs physics schema schemas deformation_schemas
  SOURCES src/deformation.cpp)

# The tests tick the engine's scheduler with `bodies` stepping the world, at one worker and at four.
engine_module_tests(NAME deformation
  SOURCES tests/deformation_tests.cpp tests/size_table.cpp
  DEPS bodies jobs memory)

# A tick through the component beside a step of the bare physics world.
engine_module_bench(NAME deformation
  SOURCES bench/deformation_bench.cpp
  DEPS bodies jobs)
