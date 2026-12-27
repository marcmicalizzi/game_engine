# support capability (ADR-0027): support graphs, the answer to "when this element is damaged, what
# is no longer held up?" (plan 05 §5.8, roadmap S46).
#
# OPTIONAL creates ENGINE_WITH_SUPPORT (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its tests, and its bench from the build, and the rest
# of the tree still builds and passes. That is the proof that the capability is additive.
# WHOLE_ARCHIVE keeps the generated schema types' registration objects from being dropped by the
# linker because nothing references them.

# The capability's own component and settings types (ADR-0007). They live here, not in the shared
# schemas/ directory, so that adding them touches no file this capability does not own;
# CAPABILITY ties them to the same switch, so they leave the build with it.
engine_schema_library(NAME support_schemas SCHEMAS schemas/support.schema CAPABILITY support)

engine_module(NAME support LAYER domain OPTIONAL WHOLE_ARCHIVE
  DEPS base containers math hash support_schemas
  SOURCES src/graph.cpp src/state.cpp)

engine_module_tests(NAME support
  SOURCES tests/support_tests.cpp tests/reference_tests.cpp tests/size_table.cpp)

# A damage query in one house of a settlement of N, and a graph's build (plan 11 §11.8).
engine_module_bench(NAME support
  SOURCES bench/support_bench.cpp)
