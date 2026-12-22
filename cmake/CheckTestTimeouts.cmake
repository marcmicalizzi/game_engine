# build.test_timeouts: every test of a configured tree has a TIMEOUT (roadmap T324;
# docs/ci/what-to-run.md, "Every test has a timeout").
#
#   cmake -DBUILD_DIR=<build dir> -P cmake/CheckTestTimeouts.cmake
#
# Reads the CTestTestfile.cmake files of the tree (ReadCTestFiles.cmake, which says why no `ctest` is
# asked), which is what a run will do, rather than what CMake's properties said at configure: the
# finalize in cmake/EngineTesting.cmake gives a test with no TIMEOUT of its own its default, and a
# test registered after it ran (a deferred call of the top directory's), or one whose TIMEOUT was
# set to 0, would still have none. A test with none runs under the invocation's default and, if it
# never converges, for hours. tools/test-costs.Tests.ps1 shows each refusal over files written there.

cmake_minimum_required(VERSION 3.28)

if("${BUILD_DIR}" STREQUAL "")
  message(FATAL_ERROR "CheckTestTimeouts.cmake: BUILD_DIR is required")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/ReadCTestFiles.cmake")
engine_read_ctest_files(build.test_timeouts "${BUILD_DIR}" _tests)
list(LENGTH _tests _count)

set(_missing "")
set(_shortest "")
set(_longest "")
foreach(_name IN LISTS _tests)
  engine_ctest_property("${_name}" TIMEOUT _timeout)
  if("${_timeout}" STREQUAL "" OR NOT _timeout GREATER 0)
    list(APPEND _missing "${_name}")
    continue()
  endif()
  if("${_shortest}" STREQUAL "" OR _timeout LESS _shortest)
    set(_shortest "${_timeout}")
    set(_shortest_name "${_name}")
  endif()
  if("${_longest}" STREQUAL "" OR _timeout GREATER _longest)
    set(_longest "${_timeout}")
    set(_longest_name "${_name}")
  endif()
endforeach()

list(LENGTH _missing _missing_count)
if(_missing_count GREATER 0)
  string(JOIN ", " _names ${_missing})
  message(FATAL_ERROR "build.test_timeouts: ${_missing_count} of ${_count} tests in ${BUILD_DIR} "
    "have no TIMEOUT (or 0) in the CTest files: ${_names}. Each runs under whatever default the invocation "
    "reads, or none; register it before the finalize in "
    "cmake/EngineTesting.cmake runs, or give it a TIMEOUT where it is registered (T324)")
endif()
message(STATUS "build.test_timeouts: ${_count} of ${_count} tests have a TIMEOUT; the shortest "
  "${_shortest} s (${_shortest_name}), the longest ${_longest} s (${_longest_name})")
