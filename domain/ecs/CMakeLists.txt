# ecs: flecs as the runtime entity store (docs/plan/03-data-model.md §3.4), plus the tick
# pipeline of docs/plan/05-simulation.md §5.2, the job-system adapter, and the log sink. The
# library is exposed directly, not wrapped; see docs/subsystems/ecs.md for why.
#
# OPTIONAL (ADR-0027): ENGINE_WITH_ECS=OFF, and the minimal build, take the module, its tests,
# its bench, and the flecs fetch with it. The dependency pin lives in cmake/EngineEcs.cmake.
engine_module(NAME ecs LAYER domain
  OPTIONAL CAPABILITY ecs
  DEPS base containers ids json jobs log math memory platform schema schemas sim time doc
  EXTERNAL_DEPS flecs::flecs_static
  SOURCES src/sim_world.cpp src/os_api.cpp src/components.cpp src/systems.cpp
          src/identity.cpp src/world_commands.cpp src/materialize.cpp src/scheduled_tick.cpp
          src/tick_hash.cpp src/record_tiers.cpp)

# engine_module() has already recorded the capability as disabled and created nothing; the rest
# of this file configures targets, so it stops here rather than guarding each one.
if(NOT TARGET engine_ecs)
  return()
endif()

# flecs' headers are third-party: SYSTEM so their warnings never reach our -Werror, and PUBLIC
# because <flecs.h> is part of this module's public headers — that is the point of the module.
target_include_directories(engine_ecs SYSTEM PUBLIC
  $<TARGET_PROPERTY:flecs::flecs_static,INTERFACE_INCLUDE_DIRECTORIES>)

# The components the seam-1 tests register: two of them declared in a `.schema` file and
# compiled by schemac like any other schema, because "a component comes from the IDL" is only a
# real claim if the test's components do (ADR-0028 seam 1). CAPABILITY ties the generated module
# to ENGINE_WITH_ECS, so the minimal build takes it with the rest.
engine_schema_library(NAME ecs_test_types
  SCHEMAS tests/ecs_demo.schema
  CAPABILITY ecs)

engine_module_tests(NAME ecs
  SOURCES tests/ecs_tests.cpp tests/component_tests.cpp tests/system_tests.cpp
          tests/identity_tests.cpp tests/world_command_tests.cpp tests/materialize_tests.cpp
          tests/scheduled_tick_tests.cpp tests/size_table.cpp tests/tick_hash_tests.cpp
          tests/door_cadence_tests.cpp tests/record_tiers_tests.cpp
  DEPS ecs_test_types doc input io)

# The E6 half that measures flecs: 10^5 entities with relationships and a hierarchy, four
# systems a tick, worker scaling, query latency, and churn (docs/experiments/e6-ecs-store.md).
#
# materialize_bench.cpp is the materialization driver over the entity store's hook: 10^4 and 10^5
# document records into a fresh world, the no-change pass after it, and a 1% change
# (docs/subsystems/sim.md, "Performance notes"). writeback_bench.cpp is the write-back flush at
# 10^3 to 10^5 watched entities, tracked and scanning every entity (ecs.md, "Write-back by change
# detection"). record_tiers_bench.cpp is a tier pass over 10^5 members that changes nothing, and
# one arrival merged into them (ecs.md, "The tier pass over materialized records").
engine_module_bench(NAME ecs
  SOURCES bench/ecs_bench.cpp bench/materialize_bench.cpp bench/tick_hash_bench.cpp
          bench/writeback_bench.cpp bench/record_tiers_bench.cpp
  DEPS ecs_test_types doc)
# The bench reports the process working set, which is psapi's on Windows and /proc/self/statm's
# on Linux.
if(WIN32 AND TARGET engine_ecs_bench)
  target_link_libraries(engine_ecs_bench PRIVATE psapi)
endif()
