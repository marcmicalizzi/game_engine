# scene_gen: the scene-generator registry (ADR-0046; docs/subsystems/scene_gen.md). The two kinds a
# generator is — a ground provider and a placement generator — and the table the scene reader
# (systems/renderer) and the world ring (systems/world) look them up in by the name a scene gives.
#
# Not OPTIONAL: it is the registration point every generator attaches through, below every module
# that reads a scene or streams a tile, and a build with no generator at all still has the renderer's
# own ground (the waves) registered in it. Nothing here names a generator; a capability registers
# its descriptor from its own source with a `scene_gen::Registrar`, and is `WHOLE_ARCHIVE` so the
# linker keeps the registrar.
#
# `schemas` for the scene's entries as the reader parsed them (`engine.scene.Terrain`,
# `engine.scene.WorldRings`), `json` for a placement entry's parameters, `jobs` for the pool a
# generator is offered, and `geometry` for the rings: a ground's ring chunk is a cluster LOD DAG the
# renderer uploads, so the rings' table names `geometry::ClusterLodMesh`.
#
# `src/exclusion.cpp` (G135) is where nothing is placed: the holes, channels and water a generator leaves empty.
# `src/site.cpp` (G144) is what the ground is like at a point: the terrain variables a placement's rules read.
# `src/seat.cpp` (G201) is how a host seats a placement by its footprint: 17 ground queries, never up.
# `src/terrain_features.cpp` is the one piece of ground arithmetic here: a scene terrain's ridges and
# basins, which every ground provider adds the same way, beside the entry's type in one copy; and
# `src/terrain_holes.cpp` its holes (W87), which the renderer's meshes and the collision both read.
# `src/water_outline.cpp` (W188) is a water body's polygon, checked and asked: the one answer every reader of a body's shape takes.
# `src/derived_root.cpp` (T119) is the one rule for the derived-data root a host hands a generator,
# which is why `io` (the walk, the directories) and `platform` (the executable's repository) are here.
# `src/scene_text.cpp` (F55) is a scene file's one grammar, which every reader of a scene file calls:
# here because every such reader links this module already, below the renderer and the world sound.
# `src/flood.cpp` (S97, W325) is the flood of a hollow from a seed: a filling body's mesh and the cook's check of it.
# `src/open_reach.cpp` (W325) is where an open body's water can get to; `tunables` for its switch,
# which the scene's read and the content build both ask.
engine_module(NAME scene_gen LAYER domain
  DEPS base containers math hash json schema schemas jobs log geometry io platform tunables
  SOURCES src/registry.cpp src/terrain_features.cpp src/terrain_holes.cpp src/exclusion.cpp
          src/site.cpp src/derived_root.cpp src/seat.cpp src/far_tile.cpp src/georeference.cpp
          src/water_outline.cpp src/scene_text.cpp src/flood.cpp src/open_reach.cpp)

engine_module_tests(NAME scene_gen
  SOURCES tests/scene_gen_tests.cpp tests/size_table.cpp tests/terrain_holes_tests.cpp tests/exclusion_tests.cpp
          tests/site_tests.cpp tests/footprint_list_tests.cpp tests/derived_root_tests.cpp tests/seat_tests.cpp
          tests/georeference_tests.cpp tests/scene_text_tests.cpp tests/open_reach_tests.cpp)
engine_module_bench(NAME scene_gen SOURCES bench/site_bench.cpp)
