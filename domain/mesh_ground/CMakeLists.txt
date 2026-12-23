# mesh_ground: "how high is the ground at x, z", answered from triangles, in the form every
# placement rule already takes (`scene_gen::HeightFn`; docs/subsystems/mesh_ground.md, T149).
#
# Not OPTIONAL: whoever seats a placement, checks one off the ground or finds a water body's bottom
# is not a capability, and a module that is not one may not depend on one (ADR-0027 decision 1). It
# registers nothing and costs a program that builds no ground nothing.
#
# It takes spans of positions and indices, so it depends on no mesh format: whoever holds clusters
# hands over triangles. `scene_gen::HeightFn` is a plain function pointer type, which the header
# spells for itself; only the tests link scene_gen, to hold the two to be one type.
engine_module(NAME mesh_ground LAYER domain
  DEPS base containers math
  SOURCES src/mesh_ground.cpp)

engine_module_tests(NAME mesh_ground
  SOURCES tests/mesh_ground_tests.cpp tests/size_table.cpp
  DEPS memory scene_gen)

# A million triangles built, a million heights asked at random and along a line, and the ground that
# is worst for a query (mesh_ground.md, "What it costs").
engine_module_bench(NAME mesh_ground SOURCES bench/mesh_ground_bench.cpp)
