# particles capability (ADR-0027; docs/subsystems/particles.md, roadmap R474): sparks and dust,
# simulated in a pool of a fixed size, on the CPU as the reference and on a card held to it. It
# draws nothing yet: the forward pass its sprites need is R46's.
#
# OPTIONAL creates ENGINE_WITH_PARTICLES (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its schema types, its shader, its tests and its bench from
# the build, and the rest of the tree still builds and passes. WHOLE_ARCHIVE keeps the module's
# static registration objects: the schema types, the ParticleEmitter mapping and the tunables.

# The capability graph (docs/plan/08-toolchain.md section 8.5): it ticks through
# `ecs::register_system`, so with the ECS off it is off too.
engine_capability_requires(particles ecs)

# Emitter, ParticleEmitter and its mapping (ADR-0007). They import `world.schema` for `Transform`.
engine_schema_library(NAME particles_schemas SCHEMAS schemas/particles.schema
  CAPABILITY particles DEPS schemas)

# The step on the card. `-fp-mode precise` puts NoContraction on every float operation, which
# `precise` alone does not (systems/water_live/CMakeLists.txt has the reading).
engine_shaders(NAME particles SOURCES shaders/particle_step.slang FLAGS -fp-mode precise)

engine_module(NAME particles LAYER systems OPTIONAL WHOLE_ARCHIVE
  DEPS base containers math hash log ids sim ecs schema schemas tunables gfx particles_schemas
  SOURCES src/kernel.cpp src/ledger.cpp src/particles.cpp src/device_particles.cpp)
# A WHOLE_ARCHIVE module is an interface over its `_impl` library, which the shader header is for.
if(TARGET engine_particles_impl AND TARGET engine_shaders_particles)
  target_link_libraries(engine_particles_impl PRIVATE engine_shaders_particles)
endif()

# doc: the tests materialize ParticleEmitter records through the driver and the entity store's hook.
# memory: they count the allocations a tick makes.
engine_module_tests(NAME particles
  SOURCES tests/kernel_tests.cpp tests/ledger_tests.cpp tests/particles_tests.cpp
    tests/device_particles_tests.cpp tests/size_table.cpp
  DEPS doc memory
  DEVICE_FILES device_particles_tests.cpp)
# kernel_tests.cpp reads the embedded module for a fused or an undecorated operation.
if(TARGET engine_particles_tests AND TARGET engine_shaders_particles)
  target_link_libraries(engine_particles_tests PRIVATE engine_shaders_particles)
endif()

# The step over 2^12 to 2^18 particles, and a ledger's tick at its budget.
engine_module_bench(NAME particles
  SOURCES bench/particles_bench.cpp)
