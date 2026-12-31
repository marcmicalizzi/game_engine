# Test infrastructure: doctest (MIT, single header) fetched at configure time,
# one shared main, and the banned-pattern lint registered as a CTest test.

if(NOT ENGINE_BUILD_TESTS)
  return()
endif()

include(CTest)
include(FetchContent)

# Only the single header is used. SOURCE_SUBDIR points at a directory that does not exist so
# FetchContent skips doctest's own CMakeLists.txt (whose minimum version predates CMake 4).
FetchContent_Declare(doctest
  GIT_REPOSITORY https://github.com/doctest/doctest.git
  GIT_TAG        v2.4.11
  GIT_SHALLOW    TRUE
  SOURCE_SUBDIR  cmake-not-used)
FetchContent_MakeAvailable(doctest)

add_library(engine_test_main STATIC "${CMAKE_SOURCE_DIR}/tests/support/test_main.cpp")
# Treat doctest as a system header so our warning policy applies only to our code, and let it
# include the real standard headers so string_view and friends stringify in assertions.
target_include_directories(engine_test_main SYSTEM PUBLIC "${doctest_SOURCE_DIR}")
target_compile_definitions(engine_test_main PUBLIC DOCTEST_CONFIG_USE_STD_HEADERS)
target_include_directories(engine_test_main PUBLIC "${CMAKE_SOURCE_DIR}/tests/support")

# **clang 22 turns doctest's `__COUNTER__` into 1,797 errors, and it is doctest's, not ours.**
# `-Wc2y-extensions` is new in clang 22 and fires on `__COUNTER__`, which C standardized only in
# C2y; `DOCTEST_ANONYMOUS(x)` is `DOCTEST_CAT(x, __COUNTER__)`, so every `TEST_CASE` in the tree
# trips it and `-Werror` ends the build. Found on the Gentoo GPU server, which ships clang 22.1.8
# (docs/ci/remote-linux.md); the container's clang 18 has no such warning.
#
# Marking doctest SYSTEM above is not enough: clang suppresses diagnostics *inside* a system
# header, and this one is reported at the expansion site, which is our `.cpp`. So the suppression
# has to be named, and it is named as narrowly as it can be — one diagnostic, on Clang 22 and
# newer only, carried by `engine_test_main`'s INTERFACE so that it reaches test executables and
# **nothing else in the tree**. No engine translation unit uses `__COUNTER__`; if one ever does,
# it will still be warned about, because the flag is not on that target.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 22)
  target_compile_options(engine_test_main INTERFACE -Wno-c2y-extensions)
  message(STATUS "clang ${CMAKE_CXX_COMPILER_VERSION}: -Wno-c2y-extensions on test targets (doctest's __COUNTER__)")
endif()
# The test main calls platform::require_cpu_baseline() first (ADR-0031), so every test
# executable carries the check without its module having to ask for it. engine::platform is
# declared later (core layer, and this file is included before add_subdirectory(core)); CMake
# resolves the link at generate time, the same way engine_bench_main links engine::bench.
target_link_libraries(engine_test_main PUBLIC engine::platform)

# The GPU lock's two numbers for a test (ADR-0049, docs/subsystems/gpu_lock.md). A test takes the
# machine-wide lock when it, or a process it starts, opens a GPU device, and waits for it when
# somebody else has it; the test main sets every wait in the test's tree to give up this many
# seconds after the test started — later by the time each process has held the lock, since that
# is work (T171) — with exit code 75, which CTest reports as a skip. Half an hour
# is GPU-LOCK.md's rule 9 — a short job waits up to thirty minutes, because a measurement group's
# lease is ten to thirty — and so it outlasts anything short that holds the card, and not a
# diffusion batch or an hour of benchmarks, which a test should not sit behind.
set(ENGINE_TEST_GPU_LOCK_WAIT_S 1800 CACHE STRING
  "Seconds a test's processes may wait for the machine-wide GPU lock before giving up (exit 75)")
# And what a test that can wait has for its own work on top of that: the ten minutes the
# end-to-end tests have always had (cmake/EngineModule.cmake says why ten), which is also four
# times the slowest GPU module test (renderer, about 140 s in msvc-debug). A test that can wait
# gets TIMEOUT = work + queue, so a wait that ends at the deadline and then does all of the test's
# work still ends inside it. The linux-server presets raise it to 3,600 (CMakePresets.json): the
# Pascal server's renderer suite takes about 37 minutes (2,195 s and 2,207 s on gates b30 and b32,
# 2026-10-20), so its work alone was spending the queue budget too, and batch 33's heavier flora
# scenes (G73, R65) took it past 2,400 s and into a timeout.
set(ENGINE_TEST_WORK_TIMEOUT_S 600 CACHE STRING
  "Seconds of work a test that can wait for the GPU lock has on top of the wait")
target_compile_definitions(engine_test_main PRIVATE
  ENGINE_TEST_GPU_LOCK_WAIT_S=${ENGINE_TEST_GPU_LOCK_WAIT_S})

# **Every test has a TIMEOUT** (roadmap T324; docs/ci/what-to-run.md, "Every test has a
# timeout"). A test that can wait for the card gets work plus queue above. Every other test that
# has none of its own gets _engine_test_timeout_s from the finalize below, 1,500 s, one figure set
# here and changed here, for every preset: the number
# CTest's `TimeOut` default (DART_TESTING_TIMEOUT, which include(CTest) writes into
# DartConfiguration.tcl) already holds, and which those tests ran under in a plain `ctest` run
# until T324 (shown 2026-12-09: docs/ci/test-timeouts.md, "The demonstration"). Set on the test,
# the bound is in the files CTest reads, where `build.test_timeouts` checks it, and holds wherever the
# property is read, whatever the invocation's configuration file says. Not longer: the longest
# such test at the merge gate of 2026-12-08 was `flora`, 847 s in `msvc-no-ecs` beside three suites
# and the containers (819 s in `msvc-debug`, 509 s in `linux-clang-debug`), 1.8 times under it, and
# a longer bound buys nothing measured and costs every hang the difference. Not a multiple of its
# row in cmake/test-costs.txt: the table holds the parted and the `gpu` tests, which carry a
# TIMEOUT already, and no other.
set(_engine_test_timeout_s 1500)
# Seconds per test source file, which a parted test's files are dealt by (_engine_test_parts in
# cmake/EngineModule.cmake; docs/ci/what-to-run.md, "Parts dealt by cost"). One line a file,
# `<test> <basename> <seconds>`; `#` starts a comment. tools/test-costs.ps1 writes it from a CTest
# log of a run with doctest's `--duration=true`, which every module and end-to-end test has. The
# reader and the deal are cmake/EngineTestDeal.cmake's, which needs no project, so the tool's
# prediction and its test run the configure's own deal in script mode.
include("${CMAKE_SOURCE_DIR}/cmake/EngineTestDeal.cmake")
set(_engine_cost_file "${CMAKE_SOURCE_DIR}/cmake/test-costs.txt")
if(EXISTS "${_engine_cost_file}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_engine_cost_file}")
  engine_read_test_costs("${_engine_cost_file}")
endif()

#   _engine_test_directories(<dir> <out>)
# <dir> and every directory under it that CMake processed, depth first.
function(_engine_test_directories dir out)
  set(_all "${dir}")
  get_property(_subs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
  foreach(_s IN LISTS _subs)
    _engine_test_directories("${_s}" _more)
    list(APPEND _all ${_more})
  endforeach()
  set(${out} "${_all}" PARENT_SCOPE)
endfunction()

# Tests that assert an upper bound on wall-clock time carry the label `wall_clock`, set where each
# is registered (`engine_module_tests(... WALL_CLOCK)`, roadmap T87), and run with nothing beside
# them in their CTest invocation (RUN_SERIAL) when the run has jobs (`tools/dev.ps1 test -Jobs`, the
# Linux test presets' `execution.jobs`): `tileset` holds one height lookup beside a building window
# to 50 ms, and `scene_collision` one tile's activation and one prefetch wait to 120 ms. Every other
# timing check in the tree is a lower bound, a synthetic clock, or a ratio, which load cannot break
# (docs/ci/what-to-run.md, "Jobs"). Both say WALL_CLOCK where they are registered; nothing is
# labelled from here.

# How many GPU chains a CTest run with jobs has (roadmap T89; docs/ci/what-to-run.md, "Two GPU
# chains"): the tests labelled `gpu` are dealt over this many resource locks, `gpu_device.1` to
# `gpu_device.<n>`, so that many of them run at once in one invocation, and the machine-wide GPU
# lock orders their devices' holds as it orders two suites' (ADR-0049). Gate b66's `msvc-debug`
# chain was 4,480 s of its 4,496 s, and 2,096 s of that no test had a device open.
#
# `auto` (the default) derives the number at every configure, from two things:
#   - the machine-wide lock can order the chains' devices: its directory exists, so the protocol
#     is in use (gpu_lock.md, "Elsewhere, and the limits"). Where it cannot, one chain, since
#     nothing would stop two tests' devices being open at once;
#   - a test's queue budget covers the other chains (roadmap T171). Every wait in a test's tree
#     gives up once the test's time off the card — its waits and its CPU work between holds —
#     reaches ENGINE_TEST_GPU_LOCK_WAIT_S (the deadline moves by each process's holds,
#     gpu_lock.md, "How a hold works"), and a test may work for ENGINE_TEST_WORK_TIMEOUT_S.
#     Beside n - 1 other chains on a card that bounds the suite its holds take turns with theirs,
#     so its time off the card is up to (n - 1) * card + cpu <= n * WORK_S, and
#     n <= WAIT_S / WORK_S: 1,800 / 600 gives the two chains on every preset with the default
#     work, and the linux-server presets' 7,200 s of work — the Titan Xp's renderer parts run
#     1,500 to 1,900 s alone (gate b66b) — give one, where two had renderer.2 to .4 and
#     engine_view.3 give up after their 1,800 s on gate b67 (docs/ci/what-to-run.md, "One chain
#     where a test outruns its deadline"). Two is the most it gives: more has not been measured.
# A whole number overrides it, and is told when it breaks the second rule.
set(_engine_gpu_lock_dir "")
if(DEFINED ENV{ENGINE_GPU_LOCK} AND NOT "$ENV{ENGINE_GPU_LOCK}" STREQUAL "")
  get_filename_component(_engine_gpu_lock_dir "$ENV{ENGINE_GPU_LOCK}" DIRECTORY)
elseif(WIN32)
  set(_engine_gpu_lock_dir "D:/workspace")
else()
  set(_engine_gpu_lock_dir "/tmp")
endif()
math(EXPR _engine_gpu_chains_fit "${ENGINE_TEST_GPU_LOCK_WAIT_S} / ${ENGINE_TEST_WORK_TIMEOUT_S}")
if(NOT IS_DIRECTORY "${_engine_gpu_lock_dir}" OR _engine_gpu_chains_fit LESS 2)
  set(_engine_gpu_chains_auto 1)
else()
  set(_engine_gpu_chains_auto 2)
endif()
# A build tree configured before T171 holds the number T89's configure derived, which nobody
# chose and which stays in the cache: read it as `auto` once. (A first configure has no cache
# file yet, so a -D given to it is kept.)
if(EXISTS "${CMAKE_BINARY_DIR}/CMakeCache.txt" AND NOT DEFINED CACHE{_ENGINE_TEST_GPU_CHAINS_AUTO_RULE})
  unset(ENGINE_TEST_GPU_CHAINS CACHE)
endif()
set(_ENGINE_TEST_GPU_CHAINS_AUTO_RULE 1 CACHE INTERNAL "ENGINE_TEST_GPU_CHAINS is auto unless set (T171)")
set(ENGINE_TEST_GPU_CHAINS auto CACHE STRING
  "GPU-labelled tests a CTest run with jobs runs at once (resource locks gpu_device.1..n), ordered by the machine-wide GPU lock: auto, or a whole number")
if(ENGINE_TEST_GPU_CHAINS STREQUAL "auto")
  set(_engine_gpu_chains ${_engine_gpu_chains_auto})
elseif(ENGINE_TEST_GPU_CHAINS MATCHES "^[1-9][0-9]*$")
  set(_engine_gpu_chains ${ENGINE_TEST_GPU_CHAINS})
  if(_engine_gpu_chains GREATER 1 AND _engine_gpu_chains GREATER _engine_gpu_chains_fit)
    message(WARNING "ENGINE_TEST_GPU_CHAINS is ${_engine_gpu_chains}, but a test with "
      "${ENGINE_TEST_WORK_TIMEOUT_S} s of work beside ${_engine_gpu_chains} chains can outrun its "
      "${ENGINE_TEST_GPU_LOCK_WAIT_S} s lock deadline and give up (exit 75) at its next wait")
  endif()
else()
  message(FATAL_ERROR "ENGINE_TEST_GPU_CHAINS is '${ENGINE_TEST_GPU_CHAINS}', not auto or a whole number of chains")
endif()

#   _engine_test_seconds(<test> <out>)
# A test's seconds as the cost table gives them (cmake/test-costs.txt): a part's, the files the
# deal gave it (_engine_test_parts); any other test's, its whole-test row (`<test> * <seconds>`).
# Empty when nobody measured it.
function(_engine_test_seconds test out)
  get_property(_part GLOBAL PROPERTY "ENGINE_TEST_PART_COST:${test}")
  get_property(_whole GLOBAL PROPERTY "ENGINE_TEST_COST:${test}:*")
  if(NOT "${_part}" STREQUAL "" AND _part GREATER 0)
    set(${out} "${_part}" PARENT_SCOPE)
  elseif(NOT "${_whole}" STREQUAL "")
    set(${out} "${_whole}" PARENT_SCOPE)
  else()
    set(${out} "" PARENT_SCOPE)
  endif()
endfunction()

# What the COST of a test in a GPU chain starts from (roadmap T398; docs/ci/parts-and-the-line.md,
# "A suite starts its chains first"). CTest starts the costlier test first, and places a test with
# no COST by the average seconds it has measured for it in this build tree, which a test's TIMEOUT
# bounds. So the floor is one figure above every TIMEOUT in the tree (the largest a preset gives is
# the GPU server's 9,000 s), and `build.chain_order` below holds that it is.
set(_engine_chain_cost_floor 100000)

#   _engine_finalize_tests()
# Deferred to the end of the top-level CMakeLists.txt, when every test of every directory exists.
# What a parallel CTest run needs, set by label and property so that a test registered anywhere —
# a module's, an app's, a tool's, one this file has never seen — is held to it:
#   - `gpu` (engine_test_waits_for_gpu: the test or a process it starts can open a device and so
#     wait for the machine-wide GPU lock) adds one GPU chain's RESOURCE_LOCK, `gpu_device.<k>`, so
#     no more than ENGINE_TEST_GPU_CHAINS such tests of one invocation run at once (above). The
#     chains are dealt by the cost table's seconds (engine_deal_gpu_chains, EngineTestDeal.cmake),
#     and tests that share another resource lock — the desktop's — are dealt as one, since they
#     run one at a time whichever chain holds them. The chain's lock is not set here as a property,
#     which a run could not take back: it goes into a script CTest includes when it starts
#     (_engine_gpu_chain_script, below), so a run given no driver does without it (roadmap T394).
#     It gives the test a COST too, above every other test's, so a run with jobs starts the chains
#     first (T398, _engine_chain_cost_floor);
#   - `desktop` adds RESOURCE_LOCK `e2e_apps` (windows and input devices, one of each; engine_app):
#     an app that can open a window. A headless app's end-to-end test has `e2e` and not this;
#   - `wall_clock` (above) adds RUN_SERIAL;
#   - a test with no TIMEOUT of its own gets `_engine_test_timeout_s`, 1,500 s (above;
#     roadmap T324), so that every test of every directory ends;
#   - every test gets ENGINE_TEST_DEVICES in its environment, which it and every process it starts
#     inherit (roadmap T170; docs/ci/what-to-run.md, "Tests that open no device"): `forbidden`
#     without `gpu`, so a `gfx::Device::create` anywhere in its tree ends that process with a line
#     and a failure instead of opening a device outside the chains, and `report` with it, which the
#     test main turns into a marker file and reports, at the end of a run that passed, a test that
#     never tried to open one (foundation/gpu_lock/device_hold.h, tests/support/test_main.cpp);
#   - every test gets its own name as ENGINE_TEST_NAME, inherited the same way (roadmap T397): a
#     device hold writes it into the GPU lock's purpose, so the line that breaks a dead holder's
#     lock says which test left it.
# A RESOURCE_LOCK orders the tests of one `ctest` and nothing else: two invocations at once (the
# gate's suites side by side) still share the card through the lock itself (ADR-0049), and so do
# two chains of one invocation.
#
# The script that gives the chains' locks at test time (engine_write_gpu_chain_script). It is written
# at every configure, empty of tests when none is labelled `gpu`, because cmake/gpu_chains, the
# tree's last directory, names it to CTest whatever it holds, and CTest stops on a missing one.
set(_engine_gpu_chain_script "${CMAKE_BINARY_DIR}/gpu-chains.cmake")
function(_engine_finalize_tests)
  _engine_test_directories("${CMAKE_SOURCE_DIR}" _dirs)
  set(_gpu_tests "")
  set(_given 0)
  set(_registered 0)
  foreach(_dir IN LISTS _dirs)
    get_property(_tests DIRECTORY "${_dir}" PROPERTY TESTS)
    foreach(_test IN LISTS _tests)
      math(EXPR _registered "${_registered} + 1")
      get_property(_timeout TEST "${_test}" DIRECTORY "${_dir}" PROPERTY TIMEOUT)
      if("${_timeout}" STREQUAL "" OR "${_timeout}" STREQUAL "0")
        set_property(TEST "${_test}" DIRECTORY "${_dir}" PROPERTY TIMEOUT ${_engine_test_timeout_s})
        math(EXPR _given "${_given} + 1")
      endif()
      get_property(_labels TEST "${_test}" DIRECTORY "${_dir}" PROPERTY LABELS)
      get_property(_locks TEST "${_test}" DIRECTORY "${_dir}" PROPERTY RESOURCE_LOCK)
      if("desktop" IN_LIST _labels AND NOT "e2e_apps" IN_LIST _locks)
        set_property(TEST "${_test}" DIRECTORY "${_dir}" APPEND PROPERTY RESOURCE_LOCK e2e_apps)
      endif()
      if("wall_clock" IN_LIST _labels)
        set_property(TEST "${_test}" DIRECTORY "${_dir}" PROPERTY RUN_SERIAL TRUE)
      endif()
      if("gpu" IN_LIST _labels)
        list(APPEND _gpu_tests "${_test}")
        set_property(GLOBAL PROPERTY "_ENGINE_GPU_TEST_DIR:${_test}" "${_dir}")
        set_property(TEST "${_test}" DIRECTORY "${_dir}" APPEND PROPERTY ENVIRONMENT "ENGINE_TEST_DEVICES=report")
      else()
        set_property(TEST "${_test}" DIRECTORY "${_dir}" APPEND PROPERTY ENVIRONMENT "ENGINE_TEST_DEVICES=forbidden")
      endif()
      set_property(TEST "${_test}" DIRECTORY "${_dir}" APPEND PROPERTY ENVIRONMENT "ENGINE_TEST_NAME=${_test}")
    endforeach()
  endforeach()
  message(STATUS "Test timeouts: ${_given} tests with none of their own given ${_engine_test_timeout_s} s (T324)")
  # How many tests the two checks below must find in the CTest files, at the least: counted from
  # CMake's own properties, so a reader that loses some is refused (T403, ReadCTestFiles.cmake).
  set_property(TEST build.test_timeouts build.chain_order DIRECTORY "${CMAKE_SOURCE_DIR}"
    APPEND PROPERTY ENVIRONMENT "ENGINE_TEST_REGISTERED=${_registered}")

  # One item a test, or a group of the tests that share a resource lock other than a chain's; its
  # seconds the sum of what was measured, and none when nothing of it was.
  set(_items "")
  foreach(_test IN LISTS _gpu_tests)
    get_property(_dir GLOBAL PROPERTY "_ENGINE_GPU_TEST_DIR:${_test}")
    get_property(_locks TEST "${_test}" DIRECTORY "${_dir}" PROPERTY RESOURCE_LOCK)
    list(FILTER _locks EXCLUDE REGEX "^gpu_device")
    if(_locks)
      list(SORT _locks)
      list(GET _locks 0 _group)
      set(_item "@${_group}")
    else()
      set(_item "${_test}")
    endif()
    get_property(_members GLOBAL PROPERTY "_ENGINE_GPU_ITEM:${_item}")
    if("${_members}" STREQUAL "")
      list(APPEND _items "${_item}")
      set_property(GLOBAL PROPERTY "_ENGINE_GPU_ITEM_SECONDS:${_item}" "")
    endif()
    set_property(GLOBAL APPEND PROPERTY "_ENGINE_GPU_ITEM:${_item}" "${_test}")
    _engine_test_seconds("${_test}" _s)
    if(NOT "${_s}" STREQUAL "")
      get_property(_sum GLOBAL PROPERTY "_ENGINE_GPU_ITEM_SECONDS:${_item}")
      if("${_sum}" STREQUAL "")
        set(_sum 0)
      endif()
      math(EXPR _sum "${_sum} + ${_s}")
      set_property(GLOBAL PROPERTY "_ENGINE_GPU_ITEM_SECONDS:${_item}" "${_sum}")
    endif()
  endforeach()
  if(NOT _items)
    engine_write_gpu_chain_script("${_engine_gpu_chain_script}" "")
    return()
  endif()
  set(_deal_items "")
  set(_unmeasured 0)
  foreach(_item IN LISTS _items)
    get_property(_sum GLOBAL PROPERTY "_ENGINE_GPU_ITEM_SECONDS:${_item}")
    if("${_sum}" STREQUAL "")
      list(APPEND _deal_items "${_item}")
      math(EXPR _unmeasured "${_unmeasured} + 1")
    else()
      list(APPEND _deal_items "${_item}=${_sum}")
    endif()
  endforeach()
  engine_deal_gpu_chains(${_engine_gpu_chains} "${_deal_items}" _chain)   # EngineTestDeal.cmake

  math(EXPR _last "${_engine_gpu_chains} - 1")
  set(_summary "")
  set(_chained "")   # `<test>=<every lock it holds with a driver>`, the script's entries
  foreach(_k RANGE 0 ${_last})
    math(EXPR _n "${_k} + 1")
    set(_count 0)
    set(_chain_tests "")
    foreach(_item IN LISTS _chain_${_k})
      get_property(_members GLOBAL PROPERTY "_ENGINE_GPU_ITEM:${_item}")
      foreach(_test IN LISTS _members)
        get_property(_dir GLOBAL PROPERTY "_ENGINE_GPU_TEST_DIR:${_test}")
        get_property(_locks TEST "${_test}" DIRECTORY "${_dir}" PROPERTY RESOURCE_LOCK)
        list(APPEND _locks "gpu_device.${_n}")
        list(JOIN _locks "," _held)
        list(APPEND _chained "${_test}=${_held}")
        math(EXPR _count "${_count} + 1")
        _engine_test_seconds("${_test}" _s)
        if("${_s}" STREQUAL "")
          list(APPEND _chain_tests "${_test}")
        else()
          list(APPEND _chain_tests "${_test}=${_s}")
        endif()
      endforeach()
    endforeach()
    # The chain's tests start before every test outside the chains, longest first (T398).
    engine_order_gpu_chain("${_chain_tests}" ${_engine_chain_cost_floor} _ordered)   # EngineTestDeal.cmake
    foreach(_entry IN LISTS _ordered)
      string(REPLACE "=" ";" _entry "${_entry}")
      list(GET _entry 0 _name)
      list(GET _entry 1 _cost)
      get_property(_dir GLOBAL PROPERTY "_ENGINE_GPU_TEST_DIR:${_name}")
      set_property(TEST "${_name}" DIRECTORY "${_dir}" PROPERTY COST ${_cost})
    endforeach()
    list(APPEND _summary "gpu_device.${_n} ${_count} tests ${_chain_load_${_k}} s")
  endforeach()
  engine_write_gpu_chain_script("${_engine_gpu_chain_script}" "${_chained}")
  string(JOIN ", " _summary ${_summary})
  list(LENGTH _gpu_tests _total)
  message(STATUS "GPU chains: ${_engine_gpu_chains} (ENGINE_TEST_GPU_CHAINS ${ENGINE_TEST_GPU_CHAINS}) over ${_total} gpu-labelled tests (${_summary} by cmake/test-costs.txt; ${_unmeasured} unmeasured)")
endfunction()
cmake_language(DEFER CALL _engine_finalize_tests)

# A path a test is compiled with goes to the sources that read it, not to the whole target, so that
# the rest of a target's sources compile the same in every checkout (roadmap T395).
include(EngineTestPaths)

# The finalize's promise, read back from the CTestTestfile.cmake files the configure wrote (roadmap
# T324) and never through a second ctest (T403; cmake/ReadCTestFiles.cmake says why): a test
# registered after the finalize ran (a deferred call of the top directory's), or one whose TIMEOUT
# was set to 0, would have none, and this fails naming it.
add_test(NAME build.test_timeouts
  COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
          -P "${CMAKE_SOURCE_DIR}/cmake/CheckTestTimeouts.cmake")
set_tests_properties(build.test_timeouts PROPERTIES LABELS "build")
engine_test_starts(build.test_timeouts)   # reads the CTest files of the tree, starts nothing (T279)

# And the chains' order, read back from the same files (roadmap T398): every test in a chain costs
# more than any test outside them can, and a chain's costs fall by its tests' seconds, longest first.
add_test(NAME build.chain_order
  COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
          "-DTABLE=${_engine_cost_file}" "-DFLOOR=${_engine_chain_cost_floor}"
          -P "${CMAKE_SOURCE_DIR}/cmake/CheckChainOrder.cmake")
set_tests_properties(build.chain_order PROPERTIES LABELS "build")
engine_test_starts(build.chain_order)   # the same files, and nothing started (T279)

# Banned-pattern lint as a test so CI cannot forget it.
find_program(ENGINE_PWSH NAMES pwsh powershell)
if(ENGINE_PWSH)
  add_test(NAME lint.banned_patterns
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/lint.ps1" -Root "${CMAKE_SOURCE_DIR}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(lint.banned_patterns PROPERTIES LABELS "lint")

  # And the lint's own tests, over fixture trees in a temporary directory: the rules it enforces
  # include ADR-0028 seam 5's confinement of <flecs.h>, and a rule that silently stops matching
  # is worse than no rule.
  add_test(NAME tools.lint
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/lint.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.lint PROPERTIES LABELS "tools")

  # The slot pool script (T75) over a throwaway repository and two worktrees in a temporary directory.
  add_test(NAME tools.slot
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/slot.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.slot PROPERTIES LABELS "tools")

  # How every tools test here starts its child pwsh (tools/lib/TestChild.psm1, T297): a child that
  # never ran is told from one that answered, over hosts of the test's own that cannot start.
  add_test(NAME tools.test_child
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/test-child.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.test_child PROPERTIES LABELS "tools")

  # The merge gate and the step after it (T217): tools.gate is the module's functions and the
  # refusals that start one process (seconds), in every configuration; tools.gate_scenarios runs the
  # real scripts over a throwaway repository whose tools/ are stand-ins (eight minutes alone: no build, test,
  # container or device, and no push but to a bare repository beside it). The scripts are the same
  # in every configuration, so the scenarios are registered once, in msvc-debug (docs/ci/gate.md),
  # after every module has declared its switch (ENGINE_WITH_ECS is not defined yet here).
  add_test(NAME tools.gate
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/gate.Tests.ps1" -Part unit
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.gate PROPERTIES LABELS "tools")
  function(_engine_register_gate_scenarios)
    if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND CMAKE_BUILD_TYPE STREQUAL "Debug"
       AND NOT ENGINE_MINIMAL AND ENGINE_WITH_ECS AND NOT ENGINE_ASAN)
      add_test(NAME tools.gate_scenarios
        COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
                -File "${CMAKE_SOURCE_DIR}/tools/gate.Tests.ps1" -Part scenarios
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
      # Its own TIMEOUT (T263): the scenarios ran 447 to 494 s alone and 942 s beside a loaded
      # machine once the occupancy step's gates joined them (T260), and CTest's default is 1500 s. A
      # gate runs it beside a suite, so the number is said here and is twice the worst seen.
      set_tests_properties(tools.gate_scenarios PROPERTIES LABELS "tools" TIMEOUT 3000)
    endif()
  endfunction()
  cmake_language(DEFER CALL _engine_register_gate_scenarios)

  # What a hosted job's public annotations say of a red build or suite (tools/ci/annotate-failure.ps1,
  # docs/ci/hosted-ci.md), over logs written in the test.
  add_test(NAME tools.annotate_failure
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/ci/annotate-failure.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.annotate_failure PROPERTIES LABELS "tools")

  # The disk-write reporter's arithmetic (T185) over canned counter samples: no counter is read.
  add_test(NAME tools.disk_writes
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/disk-writes.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.disk_writes PROPERTIES LABELS "tools")

  # The per-pass GPU metrics reader's join (R219, docs/subsystems/bench.md) over synthetic exports
  # in Nsight's jsonlines row shape: no Nsight runs and no device is opened.
  add_test(NAME tools.gpu_pass_metrics
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/gpu-pass-metrics.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.gpu_pass_metrics PROPERTIES LABELS "tools")

  # The startup trace's reader (T308, docs/subsystems/profiling.md) over traces written in the test:
  # every time counts from `main`, one trace alone and a pair. No engine binary runs.
  add_test(NAME tools.startup_trace_summary
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/startup-trace-summary.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.startup_trace_summary PROPERTIES LABELS "tools")

  # What an image holds and what a launch of it costs (T308): an image and a linker's map written in
  # the test, and launches of a stand-in. No engine binary, no linker, no device.
  add_test(NAME tools.launch_image
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/launch-image.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.launch_image PROPERTIES LABELS "tools")

  # The miscompile scan's matcher (T197, docs/experiments/msvc-ob2-avx2-miscompile.md) over canned
  # listings: no compiler runs, so it holds on every system though the scan itself is MSVC's.
  add_test(NAME tools.miscompile_scan
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/miscompile-scan.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.miscompile_scan PROPERTIES LABELS "tools")

  # The capability scaffold (ADR-0027) generates into a temporary tree and checks the result.
  add_test(NAME tools.new_capability
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/new-capability.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.new_capability PROPERTIES LABELS "tools")

  # The generator-service tool (docs/content-generation.md), offline: the ComfyUI workflow
  # conversion against a synthetic /object_info, and the provenance sidecar through the Tripo
  # folder backend, which needs no service. Nothing here reaches a network or spends a credit. The
  # sidecar is held to this tree's own generated schema, never the newest tree's (T400).
  add_test(NAME tools.generate
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/generate.Tests.ps1" -BuildDir "${CMAKE_BINARY_DIR}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.generate PROPERTIES LABELS "tools")
  # What it reads from the build tree is the schema compiler's JSON Schema for the sidecar, written
  # by the generated schema library's build: no program, but a built file, and with it stale the
  # sidecar is held to an older schema (T279).
  engine_test_starts(tools.generate engine_schemas_impl)

  # The E10 harness's judging and report (the STALE BINARIES caveat, the low-coverage mark) over a
  # synthetic report, and its staleness check against this tree's own binaries when they exist. No
  # GPU and no captures.
  add_test(NAME tools.e10_harness
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/e10-harness.Tests.ps1" -BuildDir "${CMAKE_BINARY_DIR}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.e10_harness PROPERTIES LABELS "tools")
  # The three programs the harness asks for their build stamps, from inside its script (T279).
  engine_test_starts(tools.e10_harness engine_engine_content engine_engine_image engine_engine_view)

  # The Blender wrapper (docs/content-generation.md, "Blender"), through a PowerShell stand-in for
  # Blender: the refusals, the command line and environment Blender gets, and the provenance
  # sidecar a declared output earns. No Blender and no GPU.
  add_test(NAME tools.blender_run
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/blender-run.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.blender_run PROPERTIES LABELS "tools")

  # The material pack's two scripts (docs/subsystems/materials.md): packing a staging directory of
  # stand-in sets and its refusals, and fetching — the pinned hash, the manifest's file hashes, the
  # licence file, and a destination left untouched by a refused pack. No network and no image.
  add_test(NAME tools.materials_pack
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/materials-pack.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.materials_pack PROPERTIES LABELS "tools")

  # E39's measurement script (tools/hdr-measure.ps1, roadmap R80): its refusals, a dry run's plan
  # (every picture waits for a quiet machine, none lifts the present ceiling), a run through
  # stand-ins for engine-cli and engine-view, and its turn on the GPU over a lock of the test's own
  # (T525). No GPU and no window.
  add_test(NAME tools.hdr_measure
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/hdr-measure.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.hdr_measure PROPERTIES LABELS "tools")

  # The static town's measuring script (tools/static-town.ps1, roadmap W433): its refusals, a dry
  # run's plan and a run through stand-ins for engine-content and engine-view. No GPU and no window.
  add_test(NAME tools.static_town
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/static-town.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.static_town PROPERTIES LABELS "tools")

  # "Documentation moves with the code" (AGENTS.md), over this tree: a module has a page, an ADR
  # is numbered and indexed, and every link resolves. It reads files, so it runs under every
  # preset including the minimal ones, where the documentation is the same documentation.
  add_test(NAME docs_check
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/docs-check.ps1" -Root "${CMAKE_SOURCE_DIR}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(docs_check PROPERTIES LABELS "docs")

  # And the check's own tests, over fixture trees in a temporary directory.
  add_test(NAME tools.docs_check
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/docs-check.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.docs_check PROPERTIES LABELS "tools")

  # The machine-lock protocol (tools/lib/MachineLock.psm1, tools/gpu-lock.ps1) over lock files in
  # a scratch directory: the GPU lock is shared with tools outside this repository and the Linux
  # build lock with every checkout on the machine, so its rules are tested as rules.
  add_test(NAME tools.machine_lock
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/machine-lock.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.machine_lock PROPERTIES LABELS "tools")

  # Which tests a change can reach (tools/lib/Affected.psm1, `tools/dev.ps1 test -Affected`): the
  # rule an agent's pre-handover run rests on, tested over a module graph written in the test, and
  # this tree's own declarations: every target a module's test runs is the module's own or one its
  # tests declare they start (roadmap T264), read from this tree's CTest files and ninja.
  add_test(NAME tools.affected
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/affected.Tests.ps1"
            -BuildDir "${CMAKE_BINARY_DIR}" -NinjaExe "${CMAKE_MAKE_PROGRAM}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.affected PROPERTIES LABELS "tools")
  engine_test_starts(tools.affected)   # asks ninja about the tree and reads its files: starts nothing (T279)

  # The no-driver form (tools/lib/NoDriver.psm1, `tools/dev.ps1 test -NoDriver`): its five
  # variables set together and put back, nothing without the switch; and the GPU chains' locks, which
  # a run has with a driver and not without one (roadmap T394): over a tree written in the test by
  # CTest's own listing, and over this one by the files CTest reads, with no second ctest in it
  # (T403, ReadCTestFiles.cmake). No test runs, no GPU, no lock.
  add_test(NAME tools.no_driver
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/no-driver.Tests.ps1"
            -Tree "${CMAKE_BINARY_DIR}" -CMakeExe "${CMAKE_COMMAND}" -CTestExe "${CMAKE_CTEST_COMMAND}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.no_driver PROPERTIES LABELS "tools")
  engine_test_starts(tools.no_driver)   # cmake over the tree's CTest files: starts nothing built (T279)

  # When a build tree is configured (tools/lib/BuildTree.psm1, roadmap T320): a cache beside a
  # build.ninja that holds a build statement, and `tools/dev.ps1 build` and `test` configuring again
  # or refusing otherwise, run against a stand-in cmake in a scratch root. No real build.
  add_test(NAME tools.build_tree
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/build-tree.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.build_tree PROPERTIES LABELS "tools")

  # Which Linux build volumes `tools/linux-build.ps1 -Prune -Stale` removes
  # (tools/lib/LinuxVolumes.psm1), over a machine written down in the test: the sweep deletes
  # build trees on a daemon every checkout shares, so its rule is tested as a rule. No daemon is
  # contacted.
  add_test(NAME tools.linux_build
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/linux-build.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.linux_build PROPERTIES LABELS "tools")
  # The licence check ADR-0014 promised (tools/license-check.ps1): the record in
  # third_party/LICENSES.md against the policy, against every FetchContent_Declare, and against the
  # licence files this preset's configure fetched into its _deps — so every CI job that configures
  # reads the code's own licences, not only the record's word for them.
  add_test(NAME lint.licenses
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/license-check.ps1" -Root "${CMAKE_SOURCE_DIR}"
            -BuildDir "${CMAKE_BINARY_DIR}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(lint.licenses PROPERTIES LABELS "lint")
  engine_test_starts(lint.licenses)   # the licence files the configure fetched into _deps: starts nothing (T279)

  # And its rules, over fixture trees in a temporary directory.
  add_test(NAME tools.license_check
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/license-check.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.license_check PROPERTIES LABELS "tools")

  # The notices a package and an SDK carry (tools/lib/ThirdPartyNotices.psm1, roadmap T458): the
  # rules and the three scripts over fixture trees, then this preset's fetched sources, so a
  # dependency whose licence text no package could find fails here and not at the packaging.
  add_test(NAME tools.package_notices
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/package-notices.Tests.ps1" -BuildDir "${CMAKE_BINARY_DIR}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.package_notices PROPERTIES LABELS "tools")
  engine_test_starts(tools.package_notices)   # the sources the configure fetched into _deps: starts nothing built (T279)

  # The frame-budget gate's rules (tools/lib/FrameBudget.psm1, ADR-0018) over summaries written in
  # the test, and the committed budget file read: no GPU. The gate itself flies the scenes on the
  # budget's machine, at the merge (docs/ci/what-to-run.md, "Frame budgets").
  add_test(NAME tools.frame_budget
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/frame-budget.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.frame_budget PROPERTIES LABELS "tools")

  # And its turn on the GPU (roadmap T525): the wait for a quiet machine before the lock, one hold a
  # flight, and no verdict moved by it, over a stand-in for the machine, a stand-in for engine-view and
  # a lock file of the test's own. No GPU, no nvidia-smi and not the machine's lock.
  add_test(NAME tools.frame_budget_turn
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/frame-budget-turn.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.frame_budget_turn PROPERTIES LABELS "tools")

  # The card's watts beside a flight (tools/lib/BoardPower.psm1, roadmap T257): canned nvidia-smi
  # lines reduced over measured windows, a stand-in sampler started and stopped, and the two flight
  # tools over stand-ins for engine-view. No GPU and no nvidia-smi.
  add_test(NAME tools.board_power
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/board-power.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.board_power PROPERTIES LABELS "tools")

  # A flight's turn on the GPU (tools/lib/FlightTurn.psm1, roadmap T523): the wait for a quiet machine
  # before the lock and never inside it, over a stand-in for the machine, a stand-in for engine-view
  # and a lock file of the test's own. No GPU, no nvidia-smi and not the machine's lock.
  add_test(NAME tools.flythrough
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/flythrough.Tests.ps1"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.flythrough PROPERTIES LABELS "tools")

  # The game author's kit (tools/export-game-sdk.ps1, tools/new-game-repo.ps1, templates/game-repo;
  # docs/game-authoring.md, roadmap P42), one script as two tests (T489). The first is what the
  # exporter refuses to write over (T481, T484, T488), over stand-in repositories in the test's
  # scratch directory: no build, no program of one, no device, no window, so it runs in every
  # configuration and on every system with the label `tools` alone and holds no lock. Until T489 it was
  # the first minutes of the test below, which held a GPU chain and the desktop through them.
  # The finalize's TIMEOUT is enough: docs/ci/what-to-run.md, "A script that needs the card only at
  # its end is two tests", has its seconds.
  add_test(NAME tools.game_sdk_refusals
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/export-game-sdk.Tests.ps1" -Part refusals
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.game_sdk_refusals PROPERTIES LABELS "tools")
  # Not handed the tree, so the tree check would not ask: said because its script's other part, the
  # test below, starts five of this build's targets and this part starts none (T279).
  engine_test_starts(tools.game_sdk_refusals)

  # The second, end to end from this build: an SDK exported into the
  # test's scratch directory, the template instantiated from it, its module built with the SDK's
  # relocatable command, run offscreen for 20 frames with a report, and packed with the SDK's
  # package-game.ps1. It runs engine-view, which takes the GPU lock itself, so it has the
  # end-to-end tests' lock, timeout and skip code; where the build has no hotload capability (no
  # module, no SDK) and off Windows it says so and passes.
  math(EXPR _game_sdk_timeout "${ENGINE_TEST_WORK_TIMEOUT_S} + ${ENGINE_TEST_GPU_LOCK_WAIT_S}")
  add_test(NAME tools.game_sdk
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/export-game-sdk.Tests.ps1" -Part build -BuildDir "${CMAKE_BINARY_DIR}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  # `gpu` too, since its engine-view takes the lock: the finalize below gives it a GPU chain's
  # resource lock with that, and `ctest -L gpu` lists it with the other tests that can wait; and
  # `desktop`, since that engine-view is engine-view, which gives it the desktop's (engine_app).
  set_tests_properties(tools.game_sdk PROPERTIES LABELS "tools;e2e;gpu;desktop"
    TIMEOUT ${_game_sdk_timeout} SKIP_RETURN_CODE 75)
  # What tools/export-game-sdk.ps1 copies out of this build and the test then runs, none of it on
  # the command line (T279): the four programs, the worked example's module, and the schema
  # compiler, which as a host tool is the build's and is left out of the record.
  engine_test_starts(tools.game_sdk engine_engine_view engine_engine_content engine_engine_host
                     engine_engine_cli engine_game_walk_poc engine_schemac)

  # The cost table's writer (tools/test-costs.ps1, cmake/test-costs.txt) over CTest logs and a
  # case-to-file map written in the test, the configure's deal (cmake/EngineTestDeal.cmake) over
  # fixture tables in script mode, and the prediction over a hand-written CTestTestfile: this
  # build's cmake, no build of its own and no GPU.
  add_test(NAME tools.test_costs
    COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/tools/test-costs.Tests.ps1" -Cmake "${CMAKE_COMMAND}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.test_costs PROPERTIES LABELS "tools")
else()
  message(WARNING "pwsh not found; lint.banned_patterns, tools.lint, tools.new_capability, tools.generate, tools.e10_harness, tools.blender_run, docs_check, tools.docs_check, tools.machine_lock, tools.affected, tools.frame_budget, and tools.linux_build tests not registered")
  message(WARNING "pwsh not found; lint.banned_patterns, lint.licenses, tools.lint, tools.new_capability, tools.generate, tools.e10_harness, tools.blender_run, docs_check, tools.docs_check, tools.machine_lock, tools.affected, tools.license_check, tools.package_notices and tools.frame_budget tests not registered")
endif()

# The CI documentation gate is bash, because it runs on the hosted Linux runner
# (.github/workflows/ci.yml); its tests build throwaway git repositories, so they need git too.
#
# Finding bash on Windows takes care: C:/Windows/System32/bash.exe is the WSL launcher, comes
# first on PATH, and on a machine with no distribution installed it fails instead of running a
# script. Git for Windows ships a real bash beside git, so that one is tried first and whichever
# candidate is picked has to prove it can run a command before a test is registered on it.
find_program(ENGINE_GIT NAMES git)

set(_engine_bash_candidates "")
if(WIN32 AND ENGINE_GIT)
  get_filename_component(_engine_git_bin "${ENGINE_GIT}" DIRECTORY)
  cmake_path(SET _engine_git_bash NORMALIZE "${_engine_git_bin}/../bin/bash.exe")
  cmake_path(SET _engine_usr_bash NORMALIZE "${_engine_git_bin}/../usr/bin/bash.exe")
  list(APPEND _engine_bash_candidates "${_engine_git_bash}" "${_engine_usr_bash}")
endif()
find_program(ENGINE_BASH_ON_PATH NAMES bash)
if(ENGINE_BASH_ON_PATH)
  list(APPEND _engine_bash_candidates "${ENGINE_BASH_ON_PATH}")
endif()

set(ENGINE_BASH "")
foreach(_candidate IN LISTS _engine_bash_candidates)
  if(NOT EXISTS "${_candidate}")
    continue()
  endif()
  execute_process(COMMAND "${_candidate}" -c "command -v git"
    RESULT_VARIABLE _engine_bash_status OUTPUT_QUIET ERROR_QUIET)
  if(_engine_bash_status EQUAL 0)
    set(ENGINE_BASH "${_candidate}")
    break()
  endif()
endforeach()

if(ENGINE_BASH)
  add_test(NAME tools.docs_gate
    COMMAND "${ENGINE_BASH}" "${CMAKE_SOURCE_DIR}/tools/docs-gate.test.sh"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(tools.docs_gate PROPERTIES LABELS "tools")
  message(STATUS "docs gate tests: ${ENGINE_BASH}")
else()
  message(STATUS "no bash that can run git; tools.docs_gate test not registered")
endif()
