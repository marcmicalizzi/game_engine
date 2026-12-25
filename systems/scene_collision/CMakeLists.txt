# scene_collision capability (ADR-0027; docs/subsystems/scene_collision.md): static collision
# bodies from the scene round a walker — the ground as a heightfield a tile from the scene's ground
# provider, the placements as a compound a tile of each piece's LOD-cut proxy — kept by a world
# consumer as the walker's tile ring moves, for a `physics::CharacterBody` to walk on.
#
# OPTIONAL creates ENGINE_WITH_SCENE_COLLISION (ON by default): switching it off, or configuring
# with ENGINE_MINIMAL=ON, removes this module, its tests, and its bench from the build, and the rest
# of the tree still builds and passes — engine-view then walks by following the ground
# (docs/subsystems/apps.md, "Walking"). That is the proof that the capability is additive.
# WHOLE_ARCHIVE keeps the module's tunables from being dropped by the linker because nothing
# references them.

# The capability graph (docs/plan/08-toolchain.md section 8.5). It links physics (the bodies) and
# the world (the ring and its consumer table), both optional capabilities, so the edges are
# declared: with either switched off — the minimal build, or ENGINE_WITH_PHYSICS=OFF — this one is
# off too, with a line on the configure's output, instead of failing the configure.
engine_capability_requires(scene_collision physics world)

# `renderer` for the scene as loaded (its meshes' DAGs, its instances, its streamed placement
# entries), `scene_gen` for the ground provider's interface and the placement generators' registry,
# `geometry` for the DAG a proxy is cut from. No generator is a dependency: a host links the ones it
# carries (ADR-0046).

# The collision debug draw's line pass (collision_draw.h, P62): one compute shader beside the module,
# registered at the renderer's frame-pass point.
engine_shaders(NAME scene_collision SOURCES shaders/collision_lines.slang)

engine_module(NAME scene_collision LAYER systems OPTIONAL WHOLE_ARCHIVE
  DEPS base containers math hash jobs log time tunables schemas geometry gfx scene_gen
       renderer physics world sim profiling
  SOURCES src/scene_collision.cpp src/collision_draw.cpp src/proxy_source.cpp)
if(TARGET engine_scene_collision_impl AND TARGET engine_shaders_scene_collision)
  target_link_libraries(engine_scene_collision_impl PRIVATE engine_shaders_scene_collision)
endif()

set(_collision_tests tests/scene_collision_tests.cpp tests/size_table.cpp tests/terrain_hole_tests.cpp
                     tests/far_forest_tests.cpp tests/collision_draw_tests.cpp
                     tests/tile_mesh_tests.cpp tests/world_query_tests.cpp
                     tests/authored_mesh_tests.cpp tests/instance_collision_tests.cpp
                     tests/kilometre_mesh_tests.cpp tests/terrain_space_tests.cpp
                     tests/cut_seam_tests.cpp)
if(TARGET engine::terrain)
  # The ground refresh under a time-lapse, on the committed erg's dunes and the renderer's own
  # cadence rule: the terrain reaches the collision through the registry, so the test links it as
  # a host does.
  list(APPEND _collision_tests tests/time_lapse_tests.cpp)
endif()
if(TARGET engine::tileset)
  # A walker on an authored ground: the `tiles` provider reaches the collision through the registry,
  # so the test links the tile-set capability as a host does.
  list(APPEND _collision_tests tests/tileset_ground_tests.cpp)
  # And in a channel cut into it (W89): the collision reads the cut heights the set was built with.
  list(APPEND _collision_tests tests/channel_cut_tests.cpp)
endif()
if(TARGET engine::village AND TARGET engine::structures)
  # A walker in a village's house (S89): the house reaches the collision as its tile's mesh, built
  # from its recipe through the registry, so the test links the two capabilities as a host does;
  # and a walker on the stair of each house type the rural filler builds (dwellings, which the
  # village requires).
  list(APPEND _collision_tests tests/structure_walk_tests.cpp)
endif()
# No WALL_CLOCK since T199: the build-ahead cases count what ran where and at once instead of
# bounding a fill's time, which three suites at once made the scheduler's (docs/ci/what-to-run.md,
# "Jobs"). DEVICE_FILES: the debug draw's three cases open a device; the other 71 s of the suite (gate b66)
# do not, and run as `scene_collision` in the CPU pool, the draw as `scene_collision.gpu` in a GPU
# chain (roadmap T170, what-to-run.md, "Tests that open no device").
engine_module_tests(NAME scene_collision SOURCES ${_collision_tests}
  DEVICE_FILES collision_draw_tests.cpp)
if(TARGET engine_scene_collision_tests)
  target_compile_definitions(engine_scene_collision_tests PRIVATE
    ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  if(TARGET engine::terrain)
    target_link_libraries(engine_scene_collision_tests PRIVATE engine::terrain)
  endif()
  if(TARGET engine::tileset)
    target_link_libraries(engine_scene_collision_tests PRIVATE engine::tileset)
  endif()
  if(TARGET engine::village AND TARGET engine::structures)
    target_link_libraries(engine_scene_collision_tests PRIVATE engine::village engine::structures
                                                               engine::dwellings)
  endif()
  # The committed erg names a sky (ADR-0048), which the scene reader finds through the registry too.
  if(TARGET engine::sky)
    target_link_libraries(engine_scene_collision_tests PRIVATE engine::sky)
  endif()
endif()

# A tile's activation (a heightfield and a compound of 100 pieces), and a character step among them.
engine_module_bench(NAME scene_collision
  SOURCES bench/scene_collision_bench.cpp)
