# engine-view: the window on systems/renderer (docs/plan/02-architecture.md §2.2,
# docs/subsystems/renderer.md). The flags, the window and its swapchain, the event loop, the
# capture, and the JSON summary; every pass that draws lives in the renderer module, which
# engine-host is the second consumer of. --frames N --capture out.png is how agents and CI look
# at it.
# `json` builds the one block of the summary that has nulls in it, and `bench` is there for
# foundation/bench/machine_state.h: the summary says what else the machine was doing, in the
# same shape and with the same thresholds the CPU benchmarks use (docs/subsystems/bench.md).
#
# `--animate` needs the animation capability, which needs `domain/ecs`, and both are optional
# (ADR-0027). An app is not a capability and cannot declare `engine_capability_requires`, so it
# does the same thing by hand: link the module when this configuration has it, define
# ENGINE_VIEW_ANIMATION so the glue compiles, and otherwise build an engine-view that refuses
# `--animate` with a sentence. `msvc-minimal` is the proof that the second half works.
#
# `--interactive` is the first owner of a window that turns its events into `input::RawEvent`s
# (window_input.cpp) for something to fly (fly_camera.cpp), and the first to step the time-lapse's
# rates on keys (time_controls.cpp): `input` for the bindings, the tick state and the log,
# `tunables` for the camera's speeds and tick rate.
# `gpu_lock` by name since roadmap T387: the two ends that run no exit handler (a lost device's
# `_Exit`, the fault hook) let the GPU lock go themselves (session_records.cpp).
set(_view_deps base containers hash math time jobs log platform window image io gfx renderer json
               schema schemas bench input tunables gpu_lock)
if(TARGET engine::animation)
  # The glue itself is animation.cpp (animation.h): which meshes are clip sources, which instances
  # play, the world on the session's tick, the summary's hashes; compiled only with the capability.
  list(APPEND _view_deps ids assets animation)
  # The player's body (player.cpp, `--player`; apps.md "The player's body") is a load-time actor:
  # compiled with the glue, empty without the hotload capability that carries the actors.
  set(_view_animation animation.cpp player.cpp)
endif()

# The camera and the conversion are compiled into the tests as well as the app: the trajectory of
# the committed session fixture is checked with no GPU and no window (tests/fly_tests.cpp), which
# is the half of the replay test that runs on every machine CI has. The walk mode (walk.cpp) is the
# camera's too, and walks on the scene's ground provider in every configuration.
set(_view_interactive fly_camera.cpp window_input.cpp time_controls.cpp wind_controls.cpp walk.cpp)
if(TARGET engine::scene_collision)
  # The walker's collision (walk.h, docs/subsystems/scene_collision.md): a `physics::CharacterBody`
  # on the static bodies the scene-collision capability keeps round it. Both capabilities are
  # optional (ADR-0027), so this is `--animate`'s hand-made switch again: linked where they are
  # configured, and without them the walker follows the ground, which the minimal build proves.
  list(APPEND _view_deps physics scene_collision world sim)
endif()
# A test's device profile, honoured only under a test's main (domain/gfx/test_profile.h, roadmaps
# T181 and R193: engine-host opens its device through the same function): the decision is checked
# with no GPU in tests/test_device_tests.cpp.
set(_view_tests tests/test_device_tests.cpp
                tests/view_tests.cpp tests/mesh_view_tests.cpp tests/fly_tests.cpp
                tests/interactive_tests.cpp tests/time_controls_tests.cpp
                tests/wind_controls_tests.cpp tests/walk_tests.cpp
                tests/walk_view_tests.cpp tests/far_tests.cpp tests/frame_loop_tests.cpp
                tests/game_view_tests.cpp tests/startup_trace_view_tests.cpp
                tests/loading_view_tests.cpp tests/static_world_view_tests.cpp
                ${_view_interactive})
# The startup trace's feed (startup.h, `StartupTrace::feed`): the window loop's per-frame decision,
# which no test can run in a window, driven with no GPU in tests/startup_feed_tests.cpp (T211).
list(APPEND _view_tests tests/startup_feed_tests.cpp startup.cpp)
# A camera from outside (camera_door.h, roadmap T241): `--listen` serves the protocol's loopback
# listener, so `protocol` and `net`; the mailbox and the methods with no GPU in
# tests/camera_door_tests.cpp, and a client placing an offscreen run's camera end to end in
# tests/listen_view_tests.cpp.
list(APPEND _view_deps protocol net)
list(APPEND _view_tests tests/camera_door_tests.cpp tests/listen_view_tests.cpp camera_door.cpp)
# The flags as one table (flags.h, T243): the parser and the usage walk it, and the case walks it
# with no GPU in every configuration (tests/flags_tests.cpp).
list(APPEND _view_tests tests/flags_tests.cpp flags.cpp)
# The load thread's hand-over to the main thread (main_thread_call.h, W227): no window, no GPU.
list(APPEND _view_tests tests/main_thread_call_tests.cpp)
# A lost device's turn (session_records.h, T212): the synthetic fly session replayed offscreen with
# the test seam making a frame wait answer "lost"; its records, report, trace and exit code.
list(APPEND _view_tests tests/device_lost_view_tests.cpp)
# A fault's turn (session_records.h, T216): the same session replayed offscreen with the test seam
# making a frame fault, by a real access violation in the child; its records, report, crash file,
# trace and exit code.
list(APPEND _view_tests tests/crash_view_tests.cpp)
# What both frame loops record of a frame and the report's long frames by cause (frame_records.h,
# long_frames.h, T212), and the recording's journal, the seam's parse and the crash block (T216):
# the window loop's calls driven with no device and no window.
list(APPEND _view_tests tests/frame_records_tests.cpp frame_records.cpp long_frames.cpp
            crash_records.cpp)
# How a run steps its ground's rebuilds (replay_ground.h, W247 and W248): the rule with no GPU, and
# a replay over a small ground that rebuilds, waiting and stepped behind, with a device.
list(APPEND _view_tests tests/replay_ground_tests.cpp replay_ground.cpp)
if(TARGET engine::tileset)
  # A scene naming a built tile set drawn offscreen, the set written by engine-content beside it;
  # and a provider no build has refused with a sentence that lists `tiles` (tileset.md).
  list(APPEND _view_tests tests/tiles_view_tests.cpp)
  # The walker's read-ahead of an authored ground, with no GPU (tileset.md, "Reading ahead of a
  # walker", W235).
  list(APPEND _view_tests tests/walk_ground_tests.cpp)
endif()
if(TARGET engine::tileset AND TARGET engine::village AND TARGET engine::dwellings
   AND TARGET engine::structures)
  # A village on a tile set's ground flown in at a door (village.md, "In a scene"): the houses
  # stand as instances with clusters, the flight's inside frames are one building seen from within,
  # nothing dropped or withheld. Its scene needs the ground, the plan, the filler and the mesher.
  list(APPEND _view_tests tests/village_view_tests.cpp)
endif()
if(TARGET engine::tileset AND TARGET engine::routes AND TARGET engine::world)
  # What a placement entry plans for the ground and the shapes it occupies (R144; scene_gen.md):
  # a routes entry's treads planned at the read against the same treads pasted, two editing entries,
  # a planned opening against an authored hole, and the shapes keeping a later entry off them on
  # both hosts' paths. No GPU; here because only a host links the tile set, the routes and the world.
  list(APPEND _view_tests tests/ground_plan_tests.cpp)
endif()
if(TARGET engine::ruins)
  # A scene's `ruins` entry drawn end to end (docs/subsystems/ruins.md): the renderer's scene reader
  # expands it through the registry, and the test writes the kit of boxes and counts the pieces with
  # the assembler. The walk into one of a ruin's walls writes the same kit beside the committed
  # ruins-walk scene (docs/subsystems/apps.md, "Walking").
  list(APPEND _view_tests tests/ruins_view_tests.cpp tests/walk_ruins_view_tests.cpp)
  # A --game module's `nearest_placement` answered from the scene, whatever the ring holds (roadmap
  # P44; tests/game_placements_tests.cpp): compiled with the ruins, which the proof streams.
  list(APPEND _view_tests tests/game_placements_tests.cpp)
endif()
if(TARGET engine::water AND TARGET engine::terrain)
  # The wind's keys replayed offscreen over an open basin, a record a frame (W151; apps.md, "The
  # wind on three keys"): the basin's ground and its water need both.
  list(APPEND _view_tests tests/wind_view_tests.cpp)
endif()
if(TARGET engine::water AND TARGET engine::terrain AND TARGET engine::scatter AND TARGET engine::sky)
  # A walk into the committed oasis pool (docs/subsystems/water.md, "Wading"): slowed by the depth,
  # stopped at the chest, replayed offscreen to the same trajectory. Its scene needs all four.
  list(APPEND _view_tests tests/walk_water_view_tests.cpp)
endif()
if(TARGET engine::flora AND TARGET engine::authored AND TARGET engine::world)
  # A streamed world's own trees (renderer.md, "Authored instances per tile"): the whole read's
  # picture where every tile is in the inner ring, and no pixel changed by a ring's handover.
  list(APPEND _view_tests tests/authored_view_tests.cpp)
endif()
if(TARGET engine::bridges AND TARGET engine::authored AND TARGET engine::world)
  # A mesh room too small for its tiles (W449; world.md, "A tile the room refuses draws what it
  # can"): each tile's post, the scene's own mesh, drawn beside a bridge the room refused, the
  # records' counts and the summary's, and the posts' pixels under a held camera.
  list(APPEND _view_tests tests/refused_tiles_view_tests.cpp)
endif()
if(TARGET engine::litter AND TARGET engine::world)
  # A placement's form by ring (G197; renderer.md, "A placement's form by ring"): a streamed
  # litter entry's patches drawn as their rings' cuts, fewer pairs, and no pixel changed by a
  # ring's handover.
  list(APPEND _view_tests tests/ring_forms_view_tests.cpp)
endif()
if(TARGET engine::flora AND TARGET engine::scatter AND TARGET engine::world)
  # A swaying mesh's form by ring (G204; renderer.md, "A swaying mesh's form by ring"): a streamed
  # scatter of ferns drawn as swaying cuts and still ones, fewer pairs, and no pixel changed by a
  # ring's handover between two forms at rest or two that sway.
  list(APPEND _view_tests tests/sway_forms_view_tests.cpp)
endif()
if(TARGET engine::flora)
  # A walk along a megaflora's major limb, replayed offscreen (docs/subsystems/flora.md,
  # "Megaflora"): the elder-grove scene's ancient trees solved by the test to find the limb.
  list(APPEND _view_tests tests/walk_limb_view_tests.cpp)
endif()
# The participating medium (brief-volumetrics, systems/volumetrics): a scene's `medium` block drawn by its
# frame pass where the capability is configured; ENGINE_VIEW_VOLUMETRICS below says so to main.cpp.
if(TARGET engine::volumetrics)
  list(APPEND _view_deps volumetrics)
endif()
# The rain a scene's sky names (W407, systems/precipitation; view_rain.h): ENGINE_VIEW_PRECIPITATION
# below says to view_rain.cpp, its one reader, that the capability is configured.
if(TARGET engine::precipitation)
  list(APPEND _view_deps precipitation)
endif()
# Its reader with no device, in every configuration: what a scene without rain registers, and that
# the rain is off until its tunable is on.
list(APPEND _view_tests tests/view_rain_tests.cpp view_rain.cpp)
# The scene generators this configuration has (ADR-0046; docs/subsystems/scene_gen.md, "Which
# generators a host carries"): the build's one list, every module tagged GENERATOR, linked for their
# registrars, which is what makes `--scene` read a terrain that names the dunes or the tile set's
# `tiles` (docs/subsystems/tileset.md; tests/tiles_view_tests.cpp) and a scene's ruins and city,
# `--world` stream them, and a generator's mesh (`.flora.json`, and `--mesh x.flora.json`) draw.
# Nothing here calls one: the renderer's scene reader and the world's placements consumer find each
# by the name a scene gives. engine-host and engine-editor link the same list, and the configure
# stops if the three differ.
engine_host_generators(engine_view _view_deps)
# A scene's live domain of water (live_water_view.cpp, docs/subsystems/water_live.md, "A scene's
# domain"; ADR-0081 decision 13): engine-view links `sim` in every configuration (it is not optional,
# and a scheduler with no executor needs no ECS), and the capability where it is configured, with
# the switch below read in that one file. Without it a scene whose domain is live is refused.
list(APPEND _view_deps sim schema schemas)
set(_view_live_water live_water_view.cpp)
if(TARGET engine::water_live)
  list(APPEND _view_deps water_live)
endif()
# The live basin offscreen: the ticks stepped and the volume; without the capability, the refusal.
list(APPEND _view_tests tests/live_water_view_tests.cpp)
list(APPEND _view_tests tests/live_water_claim_tests.cpp)  # R266: a start body is not drawn twice
# A live domain beside the scene's baked water (W223): the rule by the drawn water, the edges.
list(APPEND _view_tests tests/live_water_meets_tests.cpp)
# A scene's edge kinds (W279): an outflow-only edge takes nothing in, an open one does.
list(APPEND _view_tests tests/live_water_edges_tests.cpp)
# A live grid body at its finest level at any `--lod` (W226): the ids at two thresholds.
list(APPEND _view_tests tests/live_water_lod_tests.cpp)
# A scene's list of areas (W252, W312): two not baked refused, a mixed one carried baked.
list(APPEND _view_tests tests/live_water_areas_tests.cpp)
# The switch for looking at a mixed area live (W335): off as before, on a body per awake tile.
list(APPEND _view_tests tests/live_water_look_tests.cpp)
if(TARGET engine::world)
  # `--world`: a streamed scene's tile ring with the camera as its observer (world_view.cpp,
  # docs/subsystems/world.md). The world capability is optional (ADR-0027), so this is the same
  # hand-made switch as `--animate`'s: linked where it is configured, `--world` refused elsewhere.
  list(APPEND _view_deps world sim)
  set(_view_world world_view.cpp)
endif()
# `--game`: a hot-reloadable game module run from the walking session (game_runner.cpp,
# docs/subsystems/apps.md "--game: running a game module"). The module host is the hotload
# capability (ADR-0027), so this is `--animate`'s hand-made switch again: linked where it is
# configured, and without it `--game` says the build has no module host. The tick a module reads is
# a schema type of this app's (game_tick.schema), registered so a module can resolve its fields by
# name. The runner is compiled into the tests too: its hot reload and its refusals are checked with
# no GPU and no window (tests/game_runner_tests.cpp).
engine_schema_library(NAME game_runner_schemas SCHEMAS game_tick.schema CAPABILITY hotload)
if(TARGET engine::hotload)
  list(APPEND _view_deps hotload game_runner_schemas)
  # The props a module places (game_props.cpp; apps.md "The game contract", roadmap P43) are the
  # runner's table and the renderer's tail; the table is checked with no GPU (game_props_tests.cpp)
  # and the tail end to end (game_props_view_tests.cpp); the actors a module moves (ABI 5, S88)
  # end to end beside them (game_actors_view_tests.cpp, which needs the animation build too).
  set(_view_game game_runner.cpp game_hud.cpp game_props.cpp game_accumulation.cpp)
  # The accumulation as a game's own setting (ABI 15, R496): with no device, and a live window.
  list(APPEND _view_tests tests/game_accumulation_tests.cpp tests/game_accumulation_view_tests.cpp
                          game_accumulation.cpp)
  list(APPEND _view_tests tests/game_runner_tests.cpp tests/game_props_tests.cpp
                          tests/game_props_view_tests.cpp tests/game_actors_view_tests.cpp
                          tests/player_view_tests.cpp tests/player_rest_tests.cpp tests/player_look_tests.cpp
                          tests/player_boom_tests.cpp tests/player_orbit_tests.cpp
                          tests/player_gait_tests.cpp
                          game_runner.cpp game_props.cpp)
  # Every reader of a scene file gives one answer (F55; scene_gen.md, "A scene file's one
  # grammar"): the load, the props read, the actor read and the world sound's, linked together here.
  list(APPEND _view_tests tests/scene_grammar_tests.cpp)
  # How a run ends and what clock its frames are drawn by (roadmap P44): the result panel, the new
  # run, and the drawn sun on the runner's clock, end to end (tests/game_end_tests.cpp). The HUD's
  # sizing (tests/game_hud_tests.cpp) lays ImGui's frame out with no device, so the overlay is
  # compiled into the tests too and they link imgui below.
  list(APPEND _view_tests tests/game_end_tests.cpp tests/game_hud_tests.cpp game_hud.cpp)
  # The HUD on an HDR target and the game's own art (ABI 6, roadmap P49): the fixture's panel image
  # and font line captured in sdr8, hdr10 and scrgb, end to end (tests/game_hud_hdr_view_tests.cpp).
  list(APPEND _view_tests tests/game_hud_hdr_view_tests.cpp)
  # What a module can ask the world (ABI 10, roadmap A43; apps.md "What a module can ask the
  # world"): the casts, the supports and the water in the oasis pool with a tree, a post that
  # declares a perch and a boulder, end to end, replayed offscreen.
  if(TARGET engine::water AND TARGET engine::flora AND TARGET engine::scene_collision AND
     TARGET engine::terrain AND TARGET engine::scatter AND TARGET engine::sky)
    list(APPEND _view_tests tests/world_queries_view_tests.cpp)
  endif()
  # A game's sound (roadmap S111; apps.md "Sound a module plays"): the scene's `sound` block, the
  # world_sound capability's stage and `--audio`, hand-made like `--animate`'s switch. Without the
  # capability the runner has no stage and a module's sound calls answer `Unsupported`. The end to
  # end case listens through the null backend's WAV, never a device (game_sound_view_tests.cpp).
  if(TARGET engine::world_sound)
    list(APPEND _view_deps world_sound)
    list(APPEND _view_game game_sound.cpp)
    list(APPEND _view_tests tests/game_sound_view_tests.cpp game_sound.cpp)
  endif()
endif()
if(TARGET engine::animation)
  # The animation-LOD glue is a header beside main.cpp (`anim_lod.h`) rather than a block inside
  # it, because it is the pattern a game copies and because it is worth testing on its own: the
  # observer set, the per-view weights, the frustum gate and the band scale are arithmetic, and
  # these cases drive them with no GPU and no world. Without the capability the header is not
  # compiled at all, which is what the minimal build proves.
  list(APPEND _view_tests tests/anim_lod_tests.cpp)
  # The rule by what the eye can see, end to end (A44; animation.md, "The LOD policy: what the eye
  # can see"): one small bar at 100 m at two resolutions and with a bias, `--animate --offscreen`.
  list(APPEND _view_tests tests/anim_visibility_view_tests.cpp)
endif()

engine_app(NAME engine_view OUTPUT engine-view
  SOURCES main.cpp flags.cpp camera_door.cpp report.cpp session_records.cpp crash_records.cpp frame_records.cpp long_frames.cpp startup.cpp loading.cpp memory_report.cpp replay_ground.cpp
          view_rain.cpp
          ${_view_interactive} ${_view_world}
          ${_view_game}
          ${_view_animation} ${_view_live_water}
  DEPS ${_view_deps} profiling
  # Eight parts, engine_view.1 to engine_view.8 (T399; four since T77, one test before that). A part
  # has one half-hour budget for its time off the card, waits and all, and four parts ran out of it
  # eight times in the merge gates of 2026-12-19 to 2026-12-21, each then run whole a second time,
  # alone (docs/ci/parts-and-the-line.md, "The viewer in eight parts").
  E2E_TESTS ${_view_tests} E2E_PARTS 8)
# engine-view presents, so it is one of the few targets that see the Vulkan backend set
# (domain/gfx/backend/vulkan/: the swapchain, the device's instance for the surface); the renderer
# it drives does not (docs/subsystems/gfx.md, "The RHI surface and the backend surface").
target_link_libraries(engine_engine_view PRIVATE engine::gfx_vulkan)
# The loading presentation (loading.h; apps.md, "The loading presentation") lays its line and bar
# out with Dear ImGui in every configuration, as the HUD does with a game: ImGui is fetched in every
# one (cmake/EngineImgui.cmake).
target_link_libraries(engine_engine_view PRIVATE imgui)
if(TARGET engine::volumetrics)
  target_compile_definitions(engine_engine_view PRIVATE ENGINE_VIEW_VOLUMETRICS=1)
  if(TARGET engine_engine_view_tests)
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_VOLUMETRICS=1)
  endif()
endif()
if(TARGET engine::precipitation)
  target_compile_definitions(engine_engine_view PRIVATE ENGINE_VIEW_PRECIPITATION=1)
  if(TARGET engine_engine_view_tests)
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_PRECIPITATION=1)
  endif()
endif()

if(TARGET engine_engine_view_tests)
  # The frame loop's allocations on the three path scenes (tests/frame_loop_tests.cpp;
  # docs/subsystems/renderer.md, "The frame loop allocates nothing"): the CI metric of AGENTS.md's
  # rule, a test of its own because its three flights would double `engine_view`'s run. Its cases
  # are marked skip, which the `engine_view` run honours; this one runs them alone.
  add_test(NAME engine_view.frame_loop
    COMMAND engine_engine_view_tests --duration=true --no-skip "--test-case=frame loop*")
  # `desktop`: engine-view's, so the desktop's resource lock (cmake/EngineModule.cmake, engine_app).
  set_tests_properties(engine_view.frame_loop PROPERTIES
    LABELS "unit;e2e;engine_view;frame_loop;desktop" TIMEOUT ${ENGINE_TEST_WORK_TIMEOUT_S})
  engine_test_waits_for_gpu(engine_view.frame_loop)
  # The session fixture, its trajectory and the default map live under content/, found relative to
  # the source tree (or the test bundle's copy of it: tests/support/test_paths.h).
  target_compile_definitions(engine_engine_view_tests PRIVATE
    ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  if(TARGET engine::terrain)
    # The cases over a dune scene skip only in a build whose engine-view has no dunes to draw it.
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_TESTS_DUNES=1)
    # The overlook flown with its transfer count on (roadmap R227): beside the frame loop's and not
    # in it, because that test is near its work allowance. Only where there are dunes, as its one
    # case is: elsewhere it would be a test that runs no case.
    add_test(NAME engine_view.frame_transfer
      COMMAND engine_engine_view_tests --duration=true --no-skip
              "--test-case=frame transfer loop*")
    set_tests_properties(engine_view.frame_transfer PROPERTIES
      LABELS "unit;e2e;engine_view;frame_loop;desktop" TIMEOUT ${ENGINE_TEST_WORK_TIMEOUT_S})
    engine_test_waits_for_gpu(engine_view.frame_transfer)
    # The same loop under a texture ceiling (W169): a test of its own, since `.frame_loop`'s flights
    # fill its budget. Registered here because the file's cases are compiled only with the dunes.
    add_test(NAME engine_view.frame_loop_ceiling
      COMMAND engine_engine_view_tests --duration=true --no-skip
              "--test-case=ceiling frame loop*")
    set_tests_properties(engine_view.frame_loop_ceiling PROPERTIES
      LABELS "unit;e2e;engine_view;frame_loop;desktop" TIMEOUT ${ENGINE_TEST_WORK_TIMEOUT_S})
    engine_test_waits_for_gpu(engine_view.frame_loop_ceiling)
  endif()
  if(TARGET engine::cover)
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_TESTS_COVER=1)
  endif()
  if(TARGET engine::flora)
    # The mixed animated scene's palm (mesh_view_tests.cpp) only where a `.flora.json` draws.
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_TESTS_FLORA=1)
  endif()
endif()

if(TARGET engine::animation)
  # `engine_app(NAME engine_view)` builds the target `engine_engine_view`, and its end-to-end test
  # executable is that name plus `_tests`; both need the switch, because the test drives the flag.
  target_compile_definitions(engine_engine_view PRIVATE ENGINE_VIEW_ANIMATION=1)
  if(TARGET engine_engine_view_tests)
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_ANIMATION=1)
  endif()
endif()
if(TARGET engine::world)
  target_compile_definitions(engine_engine_view PRIVATE ENGINE_VIEW_WORLD=1)
  if(TARGET engine_engine_view_tests)
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_WORLD=1)
  endif()
endif()
# The frame record's walk (apps.md, "The frame record's walk") reads an authored ground's reader
# counters through the tile-set capability's typed accessor where it is linked; without it the
# reader's numbers are zero.
if(TARGET engine::tileset)
  target_compile_definitions(engine_engine_view PRIVATE ENGINE_VIEW_TILESET=1)
  if(TARGET engine_engine_view_tests)
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_TILESET=1)
  endif()
endif()
if(TARGET engine::scene_collision)
  target_compile_definitions(engine_engine_view PRIVATE ENGINE_VIEW_WALK_PHYSICS=1)
  if(TARGET engine_engine_view_tests)
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_WALK_PHYSICS=1)
  endif()
endif()
# Wading (docs/subsystems/water.md, "Wading"): the walker asks the water capability for the depth
# at its feet, the same hand-made switch as `--animate`'s. Without it a scene with water is refused
# by the reader, and the walker has nothing to wade in.
if(TARGET engine::water)
  target_compile_definitions(engine_engine_view PRIVATE ENGINE_VIEW_WATER=1)
  if(TARGET engine_engine_view_tests)
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_WATER=1)
  endif()
elseif(TARGET engine_engine_view_tests)
  # Read as a value by tests/live_water_lod_tests.cpp (W226), so it is always defined there.
  target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_WATER=0)
endif()
if(TARGET engine::water_live)
  target_compile_definitions(engine_engine_view PRIVATE ENGINE_VIEW_WATER_LIVE=1)
  if(TARGET engine_engine_view_tests)
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_WATER_LIVE=1)
  endif()
elseif(TARGET engine_engine_view_tests)
  # The case reads the switch as a value (tests/live_water_view_tests.cpp), so it is always defined.
  target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_WATER_LIVE=0)
endif()
if(TARGET engine::hotload AND TARGET engine::world_sound)
  target_compile_definitions(engine_engine_view PRIVATE ENGINE_VIEW_WORLD_SOUND=1)
  if(TARGET engine_engine_view_tests)
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_WORLD_SOUND=1)
  endif()
endif()
if(TARGET engine::hotload)
  target_compile_definitions(engine_engine_view PRIVATE ENGINE_VIEW_GAME=1)
  # The HUD is laid out by Dear ImGui and drawn by the overlay pass (game_hud.h, ADR-0054).
  target_link_libraries(engine_engine_view PRIVATE imgui)
  if(TARGET engine_engine_view_tests)
    target_compile_definitions(engine_engine_view_tests PRIVATE ENGINE_VIEW_GAME=1)
    target_link_libraries(engine_engine_view_tests PRIVATE imgui)  # game_hud.cpp, in the tests
    # A permissively licensed font the HDR HUD case hands the fixture as its own (Roboto, Apache
    # 2.0), from the ImGui checkout the build already fetched: nothing is committed.
    if(DEFINED imgui_SOURCE_DIR)
      target_compile_definitions(engine_engine_view_tests PRIVATE
        ENGINE_VIEW_TEST_FONT="${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf")
    endif()
    # tools/package-game.ps1's test packs this build's engine-view and walk_poc with PowerShell 7
    # and plays the zip where it is unpacked (tests/game_view_tests.cpp).
    if(ENGINE_PWSH)
      target_compile_definitions(engine_engine_view_tests PRIVATE
        ENGINE_PWSH_PATH="${ENGINE_PWSH}" ENGINE_BUILD_DIR_PATH="${CMAKE_BINARY_DIR}")
    endif()
  endif()
endif()
# The mesh end-to-end test also drives engine-content; apps/engine_content/CMakeLists.txt adds
# the build dependency, since that target is declared after this one.
