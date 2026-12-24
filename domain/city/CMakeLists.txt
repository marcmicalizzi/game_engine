# city capability (ADR-0027; docs/subsystems/city.md): Island City's whole-island plan — coastline,
# districts, street graph, blocks, lots, parks and civic reservations — and the hierarchical building
# grammar that turns one lot into a building description with its occupancy summary, the
# validators whose pass rate is E18's yield, and the proxy scene fragment the owner's fly-through
# draws (plan 13 §13.2, plan 07 §7.6).
#
# OPTIONAL creates ENGINE_WITH_CITY (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its schema library, its tests, and its bench from the
# build, and the rest of the tree still builds and passes — engine-content then refuses `city`
# with a sentence. That is the proof that the capability is additive.
#
# WHOLE_ARCHIVE keeps the one thing the module registers at static initialization: the placement
# generator "city" (src/scene_generator.cpp, ADR-0046), which nothing references — the renderer's
# scene reader and the world ring find it in `scene_gen`'s registry by name. Its schema types
# register from `city_schemas`, which every caller links through this module, and nothing ticks.

# The capability's own types (ADR-0007): the island's parameters and style tables, the plan file
# and the building description. Here and not in the shared schemas/ directory, so adding them
# touches no file this capability does not own; CAPABILITY ties them to the same switch.
engine_schema_library(NAME city_schemas SCHEMAS schemas/city.schema CAPABILITY city)

# `schemas` is the proxy fragment's (an `engine.scene.Scene`, schemas/scene.schema); `jobs` the
# performance pool that generates many buildings at once; `io` the plan and fragment files;
# `scene_gen` the registry the generator "city" registers into; `tunables` the interior cells'
# distances and budgets (P30), registered at static initialization like the generator.
engine_module(NAME city LAYER domain OPTIONAL WHOLE_ARCHIVE GENERATOR placement:city
  DEPS base containers math hash json schema schemas io log jobs city_schemas scene_gen tunables
  SOURCES src/params.cpp src/plan.cpp src/plan_io.cpp src/building.cpp src/walls.cpp
          src/interior.cpp src/interior_cells.cpp
          src/point_tower.cpp src/tower_limits.cpp
          src/validate.cpp src/fragment.cpp src/scene_generator.cpp)

engine_module_tests(NAME city
  SOURCES tests/plan_tests.cpp tests/building_tests.cpp tests/validate_tests.cpp
          tests/interior_tests.cpp
          tests/point_tower_tests.cpp tests/scene_generator_tests.cpp tests/size_table.cpp)

# The plan, one building, and the validators over one building (plan 11 §11.8); one floor's rooms
# and an update of the interior cells that moves nothing (P30).
engine_module_bench(NAME city
  SOURCES bench/city_bench.cpp bench/interior_bench.cpp)
