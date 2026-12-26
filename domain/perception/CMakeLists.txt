# perception capability (ADR-0027): what a creature or a guard heard. A sound event spreads over
# the navigation region graph as a bounded best-first flood, so a wall between two regions blocks
# it and a way through carries it, and the answer is which listeners heard it and how loud (plan
# 05 §5.15). Gameplay hearing, not the audible mix: it links no audio module. Scent is a later
# stage.
#
# OPTIONAL creates ENGINE_WITH_PERCEPTION (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its tests, and its bench from the build, and the rest
# of the tree still builds and passes. That is the proof that the capability is additive.
# WHOLE_ARCHIVE keeps the module's static registration objects (its tunables and schema types)
# from being dropped by the linker because nothing references them.

# The capability graph (docs/plan/08-toolchain.md section 8.5). `nav` and `events` are themselves
# optional capabilities and this one links them, so the edges are declared: with either switched
# off, this capability is switched off too, with a line on the configure's status output and a
# row in modules.json's disabled_capabilities, instead of failing a configure that is perfectly
# legitimate.
engine_capability_requires(perception nav)
engine_capability_requires(perception events)

# The capability's own event type (ADR-0007). It lives here, not in the shared schemas/
# directory, so that adding it touches no file this capability does not own; CAPABILITY ties it
# to the same switch, so it leaves the build with it.
engine_schema_library(NAME perception_schemas SCHEMAS schemas/perception.schema CAPABILITY perception)

engine_module(NAME perception LAYER domain OPTIONAL WHOLE_ARCHIVE
  DEPS base containers math hash nav events tunables perception_schemas
  SOURCES src/hearing.cpp src/sound_inbox.cpp)

engine_module_tests(NAME perception
  SOURCES tests/hearing_tests.cpp tests/hearing_graph_tests.cpp tests/sound_inbox_tests.cpp
          tests/size_table.cpp)

# What one event costs against its budget and against the world's size
# (docs/subsystems/perception.md, "Performance notes").
engine_module_bench(NAME perception
  SOURCES bench/perception_bench.cpp)
