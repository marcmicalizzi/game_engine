# water_live capability (ADR-0027; docs/subsystems/water_live.md): the water's shallow-water step
# on the card, domain/water_state's reference scheme as a compute shader in single precision, held
# to the reference's cases and measured at three grids (roadmap W175).
#
# OPTIONAL creates ENGINE_WITH_WATER_LIVE (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its shader, its tests, and its bench from the build, and
# the rest of the tree still builds and passes. That is the proof that the capability is additive.
# No WHOLE_ARCHIVE: the module registers nothing statically.

# The capability graph (docs/plan/08-toolchain.md section 8.5). `water_state` is itself an optional
# capability and this one links it (its Config, and the reference the device cases are held to),
# so the edge is declared: with that capability switched off, this one is switched off too.
engine_capability_requires(water_live water_state)

# The step's shader (shaders/water_step.slang), six entries in one module. `-fp-mode precise` is
# what puts SPIR-V's NoContraction on every float operation: Slang 2026.17's `precise` alone, with
# -emit-spirv-directly, emits none (docs/experiments/water-step-on-the-card.md, "Contraction").
# shaders/water_fall.slang is a fall's ring beside the step (W255), under the same flag, and
# shaders/water_fall_toe.slang the toe's branch of its foot (W377), a module of its own that a fall
# at the default never makes.
# shaders/water_step_wet.slang is the step's own source again with the wet workgroups' lines in it
# (W403): a module of its own, so the plain one's bytes are what they were.
# shaders/water_tiles.slang is the tiles' apply and check (W253), a module of its own for the same
# reason. It includes no file.
engine_shaders(NAME water_live SOURCES shaders/water_step.slang shaders/water_fall.slang
    shaders/water_step_wet.slang shaders/water_fall_toe.slang shaders/water_tiles.slang
  FLAGS -fp-mode precise)

engine_module(NAME water_live LAYER systems OPTIONAL
  DEPS base containers math log gfx sim schemas tunables water_state
  SOURCES src/water_live.cpp src/live_water.cpp src/mixed_area.cpp src/tiles.cpp
    src/tile_bodies.cpp src/live_fall.cpp src/device_fall.cpp src/tile_levels.cpp
    src/tile_rates.cpp src/tile_table.cpp src/device_tiles.cpp)
if(TARGET engine_water_live AND TARGET engine_shaders_water_live)
  target_link_libraries(engine_water_live PRIVATE engine_shaders_water_live)
endif()

# DEVICE_FILES: the reference's cases on the card open a device; the stance and the refusals do not.
engine_module_tests(NAME water_live
  SOURCES tests/water_live_tests.cpp tests/water_live_device_tests.cpp tests/live_water_tests.cpp
    tests/live_water_device_tests.cpp tests/size_table.cpp tests/live_water_meets_tests.cpp
    tests/live_water_edge_kinds_tests.cpp
    tests/live_front_tests.cpp tests/live_front_device_tests.cpp
    tests/water_live_edge_device_tests.cpp tests/riser_device_tests.cpp
    tests/mixed_area_tests.cpp tests/mixed_area_device_tests.cpp tests/edge_runs_device_tests.cpp
    tests/tiles_tests.cpp tests/mixed_area_live_tests.cpp tests/tile_bodies_tests.cpp
    tests/tiles_steady_tests.cpp tests/live_water_trial_tests.cpp
    tests/wet_groups_tests.cpp tests/wet_groups_device_tests.cpp
    tests/live_water_trial_device_tests.cpp tests/edge_run_values_device_tests.cpp
    tests/wet_cells_tests.cpp tests/live_region_fill_tests.cpp tests/wet_piece_tests.cpp
    tests/live_fall_tests.cpp tests/device_fall_tests.cpp tests/carried_device_tests.cpp
    tests/tile_levels_tests.cpp tests/winding_reach_tests.cpp tests/tile_rates_tests.cpp
    tests/tile_table_tests.cpp tests/device_tiles_tests.cpp
  # scene_gen: the drawn front's measurement (W250, tests/live_front.h) makes the hollow's ground
  # from its ridges and basins, the waves' own arithmetic.
  DEPS scene_gen
  DEVICE_FILES water_live_device_tests.cpp live_water_device_tests.cpp live_front_device_tests.cpp
    wet_groups_device_tests.cpp
    water_live_edge_device_tests.cpp riser_device_tests.cpp mixed_area_device_tests.cpp
    edge_runs_device_tests.cpp mixed_area_live_tests.cpp live_water_trial_device_tests.cpp
    edge_run_values_device_tests.cpp still_pool_settled_tests.cpp device_fall_tests.cpp
    live_body_motion_tests.cpp carried_device_tests.cpp device_tiles_tests.cpp)
# The SPIR-V case reads the embedded module, and the device cases hold it to the reference.
if(TARGET engine_water_live_tests AND TARGET engine_shaders_water_live)
  target_link_libraries(engine_water_live_tests PRIVATE engine_shaders_water_live)
endif()
# W373: the still pool's third arm (tests/still_pool_settled_tests.cpp), a live area made at its
# level and stepped on the card to show it stays at rest, drawn by the renderer beside the baked
# body over one hollow. The renderer, the water capability's bodies and the terrain's basin are linked as a host
# links them (their registrars name the generators), and the file is compiled only where all three
# are; it is one of the DEVICE_FILES above, which need not be compiled in every configuration.
if(TARGET engine_water_live_tests AND TARGET engine::renderer AND TARGET engine::water
   AND TARGET engine::terrain)
  # R422's measurement (tests/live_body_motion_tests.cpp) is drawn by the renderer over the same
  # ground, so it is compiled where the still pool's arm is; its one case is `doctest::skip()` and
  # no CTest run names it until the row is decided.
  target_sources(engine_water_live_tests PRIVATE tests/still_pool_settled_tests.cpp
    tests/live_body_motion_tests.cpp)
  target_link_libraries(engine_water_live_tests PRIVATE engine::renderer)
  engine_test_generators(engine_water_live_tests water terrain)
endif()

# The step's GPU time at three grids and three states, both forms of the arithmetic; and over a
# generated winding reach by its tiles and its wet share (W435, tests/winding_reach.h).
engine_module_bench(NAME water_live
  SOURCES bench/water_live_bench.cpp bench/water_live_reach_bench.cpp)
