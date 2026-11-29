# wind_field capability (ADR-0027): the reference of a wind that knows what stands in it (W210, W214).
#
# OPTIONAL creates ENGINE_WITH_WIND_FIELD (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its tests, and its bench from the build, and the rest
# of the tree still builds and passes. That is the proof that the capability is additive.
# WHOLE_ARCHIVE keeps the module's static registration objects — the scheduler entry, tunables,
# schema types — from being dropped by the linker because nothing references them.

engine_module(NAME wind_field LAYER domain OPTIONAL WHOLE_ARCHIVE
  DEPS base containers math
  SOURCES src/wind_field.cpp)

engine_module_tests(NAME wind_field
  SOURCES tests/wind_field_tests.cpp tests/size_table.cpp)

# The build of one direction over a city block, and the terrain's shelter index over a km².
engine_module_bench(NAME wind_field
  SOURCES bench/wind_field_bench.cpp)
