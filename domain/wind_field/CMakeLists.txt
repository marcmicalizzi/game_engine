# wind_field capability (ADR-0027): the reference of a wind that knows what stands in it (W210, W214).
#
# OPTIONAL creates ENGINE_WITH_WIND_FIELD (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its tests, and its bench from the build, and the rest
# of the tree still builds and passes. That is the proof that the capability is additive.
# WHOLE_ARCHIVE and GENERATOR wind:field (W215): src/tile_builder.cpp registers the tile's builder in
# gfx's registry (domain/gfx/wind_place.h) from a static object nothing references, which a static
# library without the whole-archive link would drop; every host that reads a scene links it
# through engine_host_generators().

engine_module(NAME wind_field LAYER domain OPTIONAL WHOLE_ARCHIVE GENERATOR wind:field
  # hash: the key a built tile is kept under (W216).
  DEPS base containers hash math gfx
  SOURCES src/wind_field.cpp src/multigrid.cpp src/tile_builder.cpp)

engine_module_tests(NAME wind_field
  SOURCES tests/wind_field_tests.cpp tests/multigrid_tests.cpp tests/tile_builder_tests.cpp
          tests/size_table.cpp)

# The build of one direction over a city block, and the terrain's shelter index over a km².
engine_module_bench(NAME wind_field
  SOURCES bench/wind_field_bench.cpp)
