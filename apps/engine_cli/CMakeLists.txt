# engine-cli: thin scriptable client; spawns engine-host and sends one method call.
# render_tests.cpp drives engine-host directly as well, because a scene id lives in the host and
# the CLI spawns one host per invocation: the whole render.* round trip is one process.
# ops_tests.cpp does both for content.build, session.events, engine.budgets, session.run_headless
# and engine.run_tests, since a session's runtime world also lives in the host.
engine_app(NAME engine_cli OUTPUT engine-cli
  SOURCES main.cpp
  # `sim` and `io` for --bisect, which reads two hash logs and two captures with no host.
  DEPS base containers json platform sim io
  E2E_TESTS tests/agent_events_tests.cpp tests/animation_methods_tests.cpp
            tests/cli_tests.cpp tests/render_tests.cpp tests/ops_tests.cpp tests/policy_tests.cpp
            tests/save_tests.cpp tests/npc_replay_tests.cpp tests/console_tests.cpp
            tests/content_build_parity_tests.cpp tests/content_build_clips_tests.cpp
            tests/profile_tests.cpp tests/script_methods_tests.cpp tests/world_bodies_tests.cpp
  # The engine-host these tests start opens a GPU device for render.* (render_tests.cpp, and
  # console_tests.cpp's captured frame) and for engine.budgets' device memory (ops_tests.cpp), and
  # so can wait for the machine-wide GPU lock (ADR-0049): those three files are `engine_cli.gpu`, in
  # a GPU chain. The rest — npc_replay_tests.cpp's 285 s of gate b66's 386 among them — start hosts
  # that open none, and are `engine_cli`, in the CPU pool (roadmap T170, what-to-run.md, "Tests
  # that open no device").
  E2E_DEVICE_FILES render_tests.cpp ops_tests.cpp console_tests.cpp
  # npc_replay_tests.cpp's two cases, 10^5 and 2 * 10^4 scheduled residents each streamed, saved,
  # loaded and replayed in three hosts, are most of the CPU half: 467 s and 115 s of its 645 s here
  # at 100 % CPU, and up to 594 s and 220 s in other rows' runs that day, against the 600 s every
  # other end-to-end test has. They are `engine_cli.npc_replay`, a test of their own whose limit is
  # twice the worst seen (814 s), and `engine_cli` is the rest, 63 s (roadmap T184; what-to-run.md,
  # "Checks on events, not seconds").
  E2E_OWN_FILES npc_replay_tests.cpp
  E2E_OWN_TIMEOUT 1650)
if(TARGET engine_engine_cli_tests)
  target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_HOST_PATH="$<TARGET_FILE:engine_engine_host>")
  add_dependencies(engine_engine_cli_tests engine_engine_host)
  # render_tests.cpp holds `render.capture` to engine-view's capture with the same flags, byte for
  # byte (docs/subsystems/renderer.md, "One request, two hosts"), so it runs engine-view too — after
  # the host it started has exited, since each takes the GPU lock for as long as it has a device. It
  # reads the pictures and the id buffer back with the image module, and checks a sky's reported sun
  # against the sky capability's own ephemeris where the build has it. engine-view is declared after
  # this file, which a generator expression and a dependency may name.
  target_compile_definitions(engine_engine_cli_tests PRIVATE
    ENGINE_VIEW_PATH="$<TARGET_FILE:engine_engine_view>")
  add_dependencies(engine_engine_cli_tests engine_engine_view)
  target_link_libraries(engine_engine_cli_tests PRIVATE engine::image)
  # And it predicts which raster path the host resolves under a test's device profile with the
  # function the host opens its device through (domain/gfx/test_profile.h, roadmap R193): that
  # header names no Vulkan type, and nothing here opens a device.
  target_link_libraries(engine_engine_cli_tests PRIVATE engine::gfx)
  if(TARGET engine::sky)
    target_link_libraries(engine_engine_cli_tests PRIVATE engine::sky)
    target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_CLI_TESTS_SKY=1)
  endif()
  # save_tests.cpp writes the player's action map and input log with the input module itself
  # (docs/subsystems/world.md, "The player"), and reads the save corpus under content/.
  target_link_libraries(engine_engine_cli_tests PRIVATE engine::input)
  # cli_tests.cpp's --bisect case writes its hash logs and captures with the sim module itself.
  target_link_libraries(engine_engine_cli_tests PRIVATE engine::sim)
  target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  # session.events reads a document's world.db when the host has the store capability; the case
  # that checks it writes one with the store itself, so it links it exactly when the host does.
  if(TARGET engine::store)
    target_link_libraries(engine_engine_cli_tests PRIVATE engine::store)
    target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_CLI_TESTS_STORE=1)
  endif()
  # session.run_headless moves `Mover` records when the host has the kinematics capability (and so
  # the entity store); without it the materialization report says why nothing moved, and the case
  # that checks the report checks that instead.
  if(TARGET engine::kinematics)
    target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_CLI_TESTS_KINEMATICS=1)
  endif()
  # animation.* plays clips in a session's running world when the host has the animation capability
  # (docs/subsystems/animation.md, "Through the protocol"); without it each answers 1006, which is
  # what the case then checks. The fixture is written by the test, so nothing is linked.
  if(TARGET engine::animation)
    target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_CLI_TESTS_ANIMATION=1)
  endif()
  # session.run_headless streams a partitioned document tile by tile when the host has the world
  # capability (docs/subsystems/world.md); without it the `stream` field is 1006 Unavailable.
  if(TARGET engine::world)
    target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_CLI_TESTS_WORLD=1)
  endif()
  # session.run_headless drops and rests `PhysicsProp` records when the host has the bodies
  # capability (world_bodies_tests.cpp); without it the records are of a type the build never heard
  # of, and the file's one case checks that the report says so.
  if(TARGET engine::bodies)
    target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_CLI_TESTS_BODIES=1)
  endif()
  # A world of 10^5 scheduled residents, streamed, saved, loaded and replayed (npc.md, "Held to the
  # clause"): the test writes its document with the generator itself, so it links the capability
  # exactly when the host has it and the world to stream it.
  if(TARGET engine::npc AND TARGET engine::world)
    target_link_libraries(engine_engine_cli_tests PRIVATE engine::npc)
    target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_CLI_TESTS_NPC=1)
  endif()
  # console_tests.cpp runs Luau scripts through `engine-host --console` and `engine-cli --console`
  # (apps.md, "The console") when the host has the scripting capability; without it the case checks
  # that --console says so and exits 2. The scripts are content/console/'s. script_methods_tests.cpp
  # nests a script to the module's own limit, which is not one number in every build.
  if(TARGET engine::scripting)
    target_link_libraries(engine_engine_cli_tests PRIVATE engine::scripting)
    target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_CLI_TESTS_SCRIPTING=1)
  endif()
  # engine-content, which the tissue case below makes its fixture with and the parity case
  # (content_build_parity_tests.cpp, T78) builds one manifest with beside engine-host's
  # content.build. The target is declared after this file, which a generator expression and a
  # dependency may name.
  target_compile_definitions(engine_engine_cli_tests PRIVATE
    ENGINE_CONTENT_PATH="$<TARGET_FILE:engine_engine_content>")
  add_dependencies(engine_engine_cli_tests engine_engine_content)
  # The parity case builds a palm, which needs the flora capability's mesh generator in both hosts.
  if(TARGET engine::flora)
    target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_CLI_TESTS_FLORA=1)
  endif()
  # content_build_clips_tests.cpp builds a manifest's "clips" through both hosts where they have the
  # audio capability, and without it checks that both say the clips were not built (T84). The word
  # is the build's, not the programs': asked what step it has, a program that lost the step's
  # registration would answer none, and the cases would pass by skipping.
  if(TARGET engine::audio)
    target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_CLI_TESTS_AUDIO=1)
  endif()
  # engine.run_tests runs the tissue validators when the host has the tissue capability; the case
  # makes its fixture with `engine-content tissue example`, which is built in the same
  # configurations. The case of a body not checked whole moves the layered fixture with the module
  # itself, so it links it exactly when the host has it.
  if(TARGET engine::tissue)
    target_link_libraries(engine_engine_cli_tests PRIVATE engine::tissue)
    target_compile_definitions(engine_engine_cli_tests PRIVATE ENGINE_CLI_TESTS_TISSUE=1)
  endif()
endif()
