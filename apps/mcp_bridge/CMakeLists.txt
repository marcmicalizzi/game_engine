# engine-mcp: the MCP bridge (docs/plan/06-agent-tooling.md §6.3, docs/subsystems/apps.md). A
# Model Context Protocol server over stdio that spawns one engine-host and speaks the engine
# protocol to it, as engine-cli does — or, with --connect, attaches to a running host over its
# loopback WebSocket, which is what `net` (the client half of foundation/net) is for. It links no
# protocol or schema library: every tool's input schema is generated at startup from the host's
# own `schema.describe`, so the host is the one source of truth and the bridge cannot drift from it.
# It links `io` for two things: the host roots it started a host with, to open a path the host
# answers as `<root>://<relative>` through the same checks (read_blob, save_game's link), and
# `io::write_file_atomic`, by which every file it writes in its workspace is replaced (T189).
# The tests compile the bridge's sources but main.cpp in, as engine-editor's do, so a case can
# drive `HostClient` against a test's own loopback server (tests/host_client_tests.cpp).
set(_mcp_sources bridge.cpp host_client.cpp prompts.cpp schema_gen.cpp tools.cpp)
engine_app(NAME mcp_bridge OUTPUT engine-mcp
  SOURCES main.cpp ${_mcp_sources}
  DEPS base containers json ids log platform hash io net
  E2E_TESTS tests/mcp_tests.cpp tests/host_client_tests.cpp ${_mcp_sources})
target_compile_definitions(engine_mcp_bridge PRIVATE ENGINE_VERSION="${PROJECT_VERSION}")
# The bridge finds engine-host beside itself, so building one builds the other.
add_dependencies(engine_mcp_bridge engine_engine_host)
if(TARGET engine_mcp_bridge_tests)
  target_compile_definitions(engine_mcp_bridge_tests PRIVATE ENGINE_HOST_PATH="$<TARGET_FILE:engine_engine_host>")
  add_dependencies(engine_mcp_bridge_tests engine_engine_host)
  # The run_tests case writes a tissue body part of which cannot be checked with the module itself,
  # when the host has the validators. The bridge links none of it.
  if(TARGET engine::tissue)
    target_link_libraries(engine_mcp_bridge_tests PRIVATE engine::tissue)
    target_compile_definitions(engine_mcp_bridge_tests PRIVATE ENGINE_MCP_TESTS_TISSUE=1)
  endif()
  # The engine-host behind the bridge opens a GPU device for the render tools, and so can wait
  # for the machine-wide GPU lock (ADR-0049).
  engine_test_waits_for_gpu(mcp_bridge)
  # The MCP conformance client (tools/mcp-check.ps1) drives this engine-mcp as an agent's client
  # does and runs plan 06 §6.10's one-agent loop over it; its tests also prove it fails a stand-in
  # server that breaks the rules it checks. Named mcp_bridge.<part> so that `tools/dev.ps1 test
  # -Affected` runs it with the bridge's own tests; its capture and benchmark take the GPU lock.
  if(ENGINE_PWSH)
    add_test(NAME mcp_bridge.mcp_check
      COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
              -File "${CMAKE_SOURCE_DIR}/tools/mcp-check.Tests.ps1"
              -Mcp "$<TARGET_FILE:engine_mcp_bridge>"
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(mcp_bridge.mcp_check PROPERTIES LABELS "mcp_bridge;tools")
    engine_test_waits_for_gpu(mcp_bridge.mcp_check)
    # The same loop with the bridge attached to a running engine-host --listen (`-Connect`,
    # roadmap A6), and a second, plain WebSocket client on that host that must see the bridge's
    # journal entries arrive as events and read them: the shared-session proof.
    add_test(NAME mcp_bridge.mcp_check_connect
      COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
              -File "${CMAKE_SOURCE_DIR}/tools/mcp-check.ps1"
              -Mcp "$<TARGET_FILE:engine_mcp_bridge>" -Connect
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(mcp_bridge.mcp_check_connect PROPERTIES LABELS "mcp_bridge;tools")
    engine_test_waits_for_gpu(mcp_bridge.mcp_check_connect)
  endif()
endif()
