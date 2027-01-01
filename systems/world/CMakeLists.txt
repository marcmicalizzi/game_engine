# world capability (ADR-0027; docs/subsystems/world.md): world tile streaming. The tile grid, the
# observer set and the tile ring, and the consumers a tile's activation and deactivation call — a
# tile's ruins as instances the renderer adds and removes between frames, the tile of a partitioned
# document through the materialization driver, and the tile's projections and snapshot in the
# persistent store that reconciliation reads.
#
# OPTIONAL creates ENGINE_WITH_WORLD (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its tests, and its bench from the build, and the rest
# of the tree still builds and passes. That is the proof that the capability is additive.
# WHOLE_ARCHIVE keeps the module's static registration objects — the tunables and the schema types —
# from being dropped by the linker because nothing references them.

# The capability graph (docs/plan/08-toolchain.md section 8.5). The store is part of what a tile
# is: reconciliation reads the tile's projections from it and deactivation writes them (05 §5.5),
# so a build without `foundation/store` has no tile streaming either, and says so on the configure's
# output instead of failing it.
engine_capability_requires(world store)

# The capability's own types (ADR-0007): a tile's projection in the store and the world log's line
# (world_tiles.schema), a save game's manifest (world_save.schema), and the document's world
# settings record, its seed (world_settings.schema, W11), and the switch of a layer a game shows and
# hides with the state it left it in (world_layers.schema, W412). In `engine.world`, the runtime
# world's namespace, but files of this capability's own — the engine's `schemas/world.schema`
# already owns the name `world` — so ENGINE_WITH_WORLD=OFF takes them out too.
engine_schema_library(NAME world_schemas
  SCHEMAS schemas/world_tiles.schema schemas/world_save.schema schemas/world_settings.schema
          schemas/world_layers.schema
  CAPABILITY world)

# `input` for the player of a headless world, an observer an input log steers (input_observer.h).
# `scene_gen` for the generator consumers (ADR-0046): the placements consumer (placement_tiles.h)
# holds what the scene's placement generators — the ruins, the city — put on a tile, and the ground
# consumer (ground_tiles.h) a tile of the scene's ground with its record in the store — the dunes'
# tile and overlay — each generator found in the scene-generator registry by the name the scene gave
# it. So the world links no generator, names none, and a world without one (a game with no desert)
# streams its document and its store as it always did.
set(_world_deps base containers math hash log time ids jobs tunables json io input schema schemas
                sim doc renderer store world_schemas scene_gen profiling)
set(_world_sources src/tile_ring.cpp src/world.cpp src/world_log.cpp src/tile_store.cpp
                   src/state_hash.cpp src/save_game.cpp src/input_observer.cpp
                   src/store_tiles.cpp src/document_tiles.cpp src/placement_tiles.cpp
                   src/layer_switches.cpp
                   src/ground_tiles.cpp src/scene_consumers.cpp src/drawn_tiles.cpp
                   src/tile_meshes.cpp src/handoff_cells.cpp src/door_events.cpp)

engine_module(NAME world LAYER systems OPTIONAL WHOLE_ARCHIVE
  DEPS ${_world_deps}
  SOURCES ${_world_sources})

# scene_order_tests.cpp registers a ground and a placement generator of its own, so it needs no
# capability and runs in every configuration that has the world.
set(_world_tests tests/world_tests.cpp tests/tile_store_tests.cpp tests/consumer_tests.cpp
                 tests/save_tests.cpp tests/hostile_save_tests.cpp
                 tests/scene_order_tests.cpp tests/drawn_tiles_tests.cpp
                 tests/tile_meshes_tests.cpp tests/tile_mesh_textures_tests.cpp
                 tests/size_table.cpp tests/door_events_tests.cpp
                 # W412: a layer a game can switch, over a fake world.
                 tests/layer_switch_tests.cpp
                 # T131 with W118: when a tile is admitted, released and built, and on which
                 # thread, over fixture generators of the test's own.
                 tests/tile_admission_tests.cpp
                 # W453: the surface the tiles stand on owns the description its sampler reads.
                 tests/placement_stand_tests.cpp
                 # G201 stage 2: a streamed tile's trees seated where the whole read seats them,
                 # over a ground and a generator of the test's own.
                 tests/seat_tiles_tests.cpp
                 # G197: a placement's form by ring, the load's rule and the consumer's read of
                 # it, over a generator of the test's own.
                 tests/ring_forms_tests.cpp
                 # G198: a resident field's far form offered to that rule and drawn past the first ring.
                 tests/far_offered_tests.cpp
                 # G205: a tile's near hand-off placements handed by the cells their band
                 # reaches, over a generator of the test's own.
                 tests/handoff_cells_tests.cpp
                 # W449: what a tile draws while the mesh room refuses its meshes, over a
                 # generator of the test's own.
                 tests/refused_tiles_tests.cpp
                 # R485: the ground texels two frames of a recorded camera path have in common.
                 # Here because this suite opens no device and is dealt into no parts.
                 tests/ground_window_tests.cpp)
if(TARGET engine::ruins)
  # The placements consumer over a streamed ruins entry: the ruins reach it through the registry,
  # so the test links the capability as a host does.
  list(APPEND _world_tests tests/placement_tiles_tests.cpp)
endif()
if(TARGET engine::terrain)
  # The ground consumer over the dunes, which reach it through the registry: linked as a host would.
  list(APPEND _world_tests tests/ground_tiles_tests.cpp)
endif()
if(TARGET engine::ruins AND TARGET engine::terrain)
  list(APPEND _world_tests tests/ruins_on_dunes_tests.cpp)
endif()
if(TARGET engine::city)
  # The placements consumer over a streamed city: its per-tile query, reached through the registry.
  list(APPEND _world_tests tests/city_tiles_tests.cpp)
endif()
if(TARGET engine::rocks)
  # The consumer's derived-data root (T119): a streamed deposits entry, reached through the registry.
  list(APPEND _world_tests tests/placement_roots_tests.cpp)
  # G198: a dense tile of deposits as its near meshes and as its far tile, built as a host builds them.
  list(APPEND _world_tests tests/far_tile_deposits_tests.cpp)
endif()
# doc_test_types: a type renamed with `@alias` (engine.doc.test.Marker, formerly Beacon) for the cases
# that read a save and an event written before a rename (roadmap D41).
set(_world_test_deps doc_test_types)
if(TARGET engine::bodies)
  # W412: what rests on a thing whose layer is switched off, over real bodies.
  list(APPEND _world_tests tests/layer_switch_bodies_tests.cpp)
  list(APPEND _world_test_deps bodies)
endif()
# NO_DEVICE: the cases read scenes and lay tiles out with the renderer's CPU half and open no
# device (roadmap T170, what-to-run.md, "Tests that open no device").
engine_module_tests(NAME world NO_DEVICE SOURCES ${_world_tests} DEPS ${_world_test_deps})
engine_test_generators(engine_world_tests authored city rocks ruins sky terrain)
if(TARGET engine_world_tests)
  # Where ground_window_tests.cpp finds the committed camera paths (tests/support/test_paths.h).
  target_compile_definitions(engine_world_tests PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
endif()

# The ring's update over a moving observer at the default rings, a first fill, and one tile's round
# trip through the store; the ruins consumer's activation is measured where it runs, in E35's
# flythrough (docs/experiments/e35-world-streaming.md).
engine_module_bench(NAME world
  SOURCES bench/world_bench.cpp)
