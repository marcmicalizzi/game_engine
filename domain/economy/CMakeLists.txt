# economy capability (ADR-0027): stocks, prices and standings that answer events and settle back
# (docs/subsystems/economy.md; docs/plan/05-simulation.md §5.7). The mechanism only: which goods
# exist, what an event does to them and what a price means are the game's.
#
# OPTIONAL creates ENGINE_WITH_ECONOMY (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its schema types and its tests from the build, and the
# rest of the tree still builds and passes. WHOLE_ARCHIVE keeps the module's static registration
# objects (its tunable and its event types) from being dropped by the linker.

# The capability graph (docs/plan/08-toolchain.md §8.5). `events` is itself an optional capability
# and this one links it, so the edge is declared: with the event bus switched off, this capability
# is switched off too instead of failing the configure.
engine_capability_requires(economy events)

# The capability's own event types (ADR-0007): what a game pushes with, and what the economy says.
engine_schema_library(NAME economy_schemas SCHEMAS schemas/economy.schema CAPABILITY economy)

engine_module(NAME economy LAYER domain OPTIONAL WHOLE_ARCHIVE
  DEPS base containers hash ids time schema sim events tunables economy_schemas
  SOURCES src/decay.cpp src/economy.cpp)

# A game's event for the rule tests, tied to the same switch.
engine_schema_library(NAME economy_test_types SCHEMAS tests/economy_test.schema CAPABILITY economy)

engine_module_tests(NAME economy
  SOURCES tests/decay_tests.cpp tests/economy_tests.cpp tests/economy_bus_tests.cpp
          tests/size_table.cpp
  DEPS jobs memory economy_test_types)
