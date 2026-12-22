# bodies capability (ADR-0027): a materialized entity with a `world::Transform` and a `bodies::Body`
# gets a rigid body in the physics world its host made; `PhysicsProp` records materialize into the
# two (docs/subsystems/bodies.md).
#
# OPTIONAL creates ENGINE_WITH_BODIES (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its tests, and its bench from the build, and the rest
# of the tree still builds and passes. That is the proof that the capability is additive.
# WHOLE_ARCHIVE keeps the module's static registration objects — the schema types and the
# PhysicsProp mapping — from being dropped by the linker because nothing references them.

# The capability graph (docs/plan/08-toolchain.md section 8.5). Bodies hang on entities and live in
# a physics world, and both `ecs` and `physics` are themselves optional: with either switched off
# this capability is switched off too, with a line saying so, instead of failing the configure.
engine_capability_requires(bodies ecs physics)

# The capability's own component and record types, and the PhysicsProp mapping (ADR-0007). They
# import `world.schema` for `Transform`, so the generated module links the engine's `schemas`.
engine_schema_library(NAME bodies_schemas SCHEMAS schemas/bodies.schema
  CAPABILITY bodies DEPS schemas)

engine_module(NAME bodies LAYER systems OPTIONAL WHOLE_ARCHIVE
  DEPS base containers math log ids sim ecs physics schema schemas bodies_schemas
  SOURCES src/bodies.cpp)

# The tests materialize `PhysicsProp` records through the driver and the entity store's hook, so
# they reach the document model too, and they step the world at one and at four workers.
engine_module_tests(NAME bodies
  SOURCES tests/bodies_tests.cpp tests/size_table.cpp
  DEPS doc jobs)

# A tick over props that lie still, and over props that are falling.
engine_module_bench(NAME bodies SOURCES bench/bodies_bench.cpp)
