# walk_poc: the fixture game module that proves engine-view's game runner (game/walk_poc/README.md,
# docs/subsystems/apps.md "--game: running a game module"; roadmap P41). Built only with the hotload
# capability, like every game module; nothing in the engine links it, engine-view loads it by path
# (`--game build/<preset>/bin/game/walk_poc.dll`) and tools/package-game.ps1 ships it.
engine_game_module(NAME walk_poc
  SOURCES walk_poc.cpp
  SCHEMAS walk_poc.schema)
# The same fixture with the creator (roadmap P52, hotload ABI 9; README "The creator"): its own
# build, so `walk_poc` keeps its two actions and its HUD, and run the same way
# (`--game build/<preset>/bin/game/walk_poc_creator.dll`).
engine_game_module(NAME walk_poc_creator
  SOURCES walk_poc.cpp
  SCHEMAS walk_poc.schema)
if(TARGET engine_game_walk_poc_creator)
  target_compile_definitions(engine_game_walk_poc_creator PRIVATE WALK_POC_CREATOR=1)
endif()

# engine-view's end-to-end cases run it, and two test builds of it the runner must handle: one that
# declares an action no map has (refused when it loads) and one that fails from game_tick (the
# session ends with the error). The edges point down, from the game to the app's tests, as
# sandbox_npc's to the hotload bench do, so the engine knows nothing about any game.
if(TARGET engine_game_walk_poc AND TARGET engine_engine_view_tests)
  set(_tests "${CMAKE_CURRENT_BINARY_DIR}/test_builds")
  engine_game_module(NAME walk_poc_bad_action OUTPUT_DIRECTORY "${_tests}"
    SOURCES walk_poc.cpp SCHEMAS walk_poc.schema)
  target_compile_definitions(engine_game_walk_poc_bad_action PRIVATE WALK_POC_TEST=1)
  engine_game_module(NAME walk_poc_failing OUTPUT_DIRECTORY "${_tests}"
    SOURCES walk_poc.cpp SCHEMAS walk_poc.schema)
  target_compile_definitions(engine_game_walk_poc_failing PRIVATE WALK_POC_TEST=2)
  # Two more for the props and the walker (apps.md "The game contract", roadmap P43): a build that
  # places no props and touches no walker, so a scene with and without the game can be held to the
  # same picture, and one named walk_poc_teleport that teleports the walker at tick 50, so a
  # recording's replay with the same module, without one, and with another can each be checked.
  engine_game_module(NAME walk_poc_no_props OUTPUT_DIRECTORY "${_tests}"
    SOURCES walk_poc.cpp SCHEMAS walk_poc.schema)
  target_compile_definitions(engine_game_walk_poc_no_props PRIVATE WALK_POC_TEST=3)
  engine_game_module(NAME walk_poc_teleport OUTPUT_DIRECTORY "${_tests}"
    SOURCES walk_poc.cpp SCHEMAS walk_poc.schema)
  target_compile_definitions(engine_game_walk_poc_teleport PRIVATE WALK_POC_TEST=4)
  # And one named walk_poc_actor that walks the scene's actor `bar` round a circle on the ground,
  # plays and stops its clip (ABI 5; apps.md "Actors"), for the actor cases end to end.
  engine_game_module(NAME walk_poc_actor OUTPUT_DIRECTORY "${_tests}"
    SOURCES walk_poc.cpp SCHEMAS walk_poc.schema)
  target_compile_definitions(engine_game_walk_poc_actor PRIVATE WALK_POC_TEST=5)
  # And one named walk_poc_loading that draws its own loading line (`game_loading`) and holds its
  # first tick until the ground under the feet has collision (`game_ready_milestone`; ABI 7, W79).
  engine_game_module(NAME walk_poc_loading OUTPUT_DIRECTORY "${_tests}"
    SOURCES walk_poc.cpp SCHEMAS walk_poc.schema)
  target_compile_definitions(engine_game_walk_poc_loading PRIVATE WALK_POC_TEST=6)
  # And two for ABI 8 (roadmap P51; apps.md "Actors"): walk_poc_aligned places the actor `bar` on
  # slopes with `actor_place_aligned` and samples the ground's normal; walk_poc_abi7 is the actor
  # build declared as a module built against ABI 7 is, reading the actor's state into ABI 5's
  # 136 bytes, which a host of ABI 8 must still serve without writing past them.
  engine_game_module(NAME walk_poc_aligned OUTPUT_DIRECTORY "${_tests}"
    SOURCES walk_poc.cpp SCHEMAS walk_poc.schema)
  target_compile_definitions(engine_game_walk_poc_aligned PRIVATE WALK_POC_TEST=7)
  engine_game_module(NAME walk_poc_abi7 OUTPUT_DIRECTORY "${_tests}"
    SOURCES walk_poc.cpp SCHEMAS walk_poc.schema)
  target_compile_definitions(engine_game_walk_poc_abi7 PRIVATE WALK_POC_TEST=8)
  # And walk_poc_level, the aligned build with its first placement through `actor_place`, for the
  # test that holds `up` = (0,1,0) to the level placement's picture.
  engine_game_module(NAME walk_poc_level OUTPUT_DIRECTORY "${_tests}"
    SOURCES walk_poc.cpp SCHEMAS walk_poc.schema)
  target_compile_definitions(engine_game_walk_poc_level PRIVATE WALK_POC_TEST=9)
  # And walk_poc_shape for ABI 9 (roadmap P52, the creator; apps.md "Actors"): the creator every
  # build has, with the actor's clip stopped, its first tick's refused shape calls recorded and the
  # run's HUD lines unsaid, so a capture differs by the actor's shape alone.
  engine_game_module(NAME walk_poc_shape OUTPUT_DIRECTORY "${_tests}"
    SOURCES walk_poc.cpp SCHEMAS walk_poc.schema)
  target_compile_definitions(engine_game_walk_poc_shape PRIVATE WALK_POC_TEST=10)
  # And walk_poc_world for ABI 10 (roadmap A43; apps.md "What a module can ask the world"): a module
  # of its own source, stateless, that asks the casts, the supports and the water in the case's own
  # scene and ends the run with every answer.
  engine_game_module(NAME walk_poc_world OUTPUT_DIRECTORY "${_tests}" SOURCES world_probe.cpp)
  # And walk_poc_wind for ABI 13's wind (roadmap W151; apps.md "The wind a module reads and sets"):
  # stateless, it reads, sets, gusts and lets go of the session's wind on fixed ticks and ends the
  # run with every answer, held against the frames' records (apps/engine_view/tests/wind_view_tests.cpp).
  engine_game_module(NAME walk_poc_wind OUTPUT_DIRECTORY "${_tests}" SOURCES wind_probe.cpp)
  # And walk_poc_white for ABI 14's white (roadmap R400; apps.md "The scene's white, moved by a
  # game"): it reads the white and asks to move it on fixed ticks and ends the run with every answer,
  # held with no device (apps/engine_view/tests/game_runner_tests.cpp). Its state is its tick, so the
  # case can start a new run.
  engine_game_module(NAME walk_poc_white OUTPUT_DIRECTORY "${_tests}"
    SOURCES white_probe.cpp SCHEMAS white_probe.schema)
  add_dependencies(engine_engine_view_tests engine_game_walk_poc_white)
  # And walk_poc_accumulation for ABI 15's frame accumulation (roadmap R496; apps.md "The
  # accumulation, switched by a game"): an options screen's switch thrown on fixed ticks, held with
  # no device (game_accumulation_tests.cpp) and in a live window (game_accumulation_view_tests.cpp).
  engine_game_module(NAME walk_poc_accumulation OUTPUT_DIRECTORY "${_tests}"
    SOURCES accumulation_probe.cpp SCHEMAS accumulation_probe.schema)
  add_dependencies(engine_engine_view_tests engine_game_walk_poc_accumulation)
  add_dependencies(engine_engine_view_tests engine_game_walk_poc_world)
  add_dependencies(engine_engine_view_tests engine_game_walk_poc_wind)
  add_dependencies(engine_engine_view_tests engine_game_walk_poc_level engine_game_walk_poc_shape)
  add_dependencies(engine_engine_view_tests engine_game_walk_poc engine_game_walk_poc_bad_action
                   engine_game_walk_poc_failing engine_game_walk_poc_no_props
                   engine_game_walk_poc_teleport engine_game_walk_poc_actor
                   engine_game_walk_poc_loading engine_game_walk_poc_aligned
                   engine_game_walk_poc_abi7)
  target_compile_definitions(engine_engine_view_tests PRIVATE
    WALK_POC_PATH="$<TARGET_FILE:engine_game_walk_poc>"
    WALK_POC_BAD_ACTION_PATH="$<TARGET_FILE:engine_game_walk_poc_bad_action>"
    WALK_POC_FAILING_PATH="$<TARGET_FILE:engine_game_walk_poc_failing>"
    WALK_POC_NO_PROPS_PATH="$<TARGET_FILE:engine_game_walk_poc_no_props>"
    WALK_POC_TELEPORT_PATH="$<TARGET_FILE:engine_game_walk_poc_teleport>"
    WALK_POC_ACTOR_PATH="$<TARGET_FILE:engine_game_walk_poc_actor>"
    WALK_POC_LOADING_PATH="$<TARGET_FILE:engine_game_walk_poc_loading>"
    WALK_POC_ALIGNED_PATH="$<TARGET_FILE:engine_game_walk_poc_aligned>"
    WALK_POC_ABI7_PATH="$<TARGET_FILE:engine_game_walk_poc_abi7>"
    WALK_POC_LEVEL_PATH="$<TARGET_FILE:engine_game_walk_poc_level>"
    WALK_POC_SHAPE_PATH="$<TARGET_FILE:engine_game_walk_poc_shape>"
    WALK_POC_WORLD_PATH="$<TARGET_FILE:engine_game_walk_poc_world>"
    WALK_POC_WIND_PATH="$<TARGET_FILE:engine_game_walk_poc_wind>"
    WALK_POC_WHITE_PATH="$<TARGET_FILE:engine_game_walk_poc_white>"
    WALK_POC_ACCUMULATION_PATH="$<TARGET_FILE:engine_game_walk_poc_accumulation>"
    WALK_POC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
  # The hot-reload case compiles a second build of the fixture, a field added, into its own
  # scratch directory with the exported command, as foundation/hotload's tests do.
  engine_game_module_build_command(engine_engine_view_tests)
endif()
# engine-view itself depends on the fixture being built, so `--game build/<preset>/bin/game/
# walk_poc.dll` works after building the app alone.
if(TARGET engine_game_walk_poc AND TARGET engine_engine_view)
  add_dependencies(engine_engine_view engine_game_walk_poc engine_game_walk_poc_creator)
endif()
