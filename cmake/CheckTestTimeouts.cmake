# build.test_timeouts: every test of a configured tree has a TIMEOUT (roadmap T324;
# docs/ci/what-to-run.md, "Every test has a timeout").
#
#   cmake -DCTEST=<ctest> -DBUILD_DIR=<build dir> -P cmake/CheckTestTimeouts.cmake
#
# Reads CTest's own listing of the tree (`ctest --show-only=json-v1`), which is what a run will do,
# rather than what CMake's properties said at configure: the finalize in cmake/EngineTesting.cmake
# gives a test with no TIMEOUT of its own work plus queue, and a test registered after it ran (a
# deferred call of the top directory's), or one whose TIMEOUT was set to 0, would still have none.
# A test with none runs under the invocation's default and, if it never converges, for hours.

if(NOT CTEST OR NOT BUILD_DIR)
  message(FATAL_ERROR "CheckTestTimeouts.cmake: CTEST and BUILD_DIR are required")
endif()

execute_process(COMMAND "${CTEST}" --test-dir "${BUILD_DIR}" --show-only=json-v1
  OUTPUT_VARIABLE _json ERROR_VARIABLE _stderr RESULT_VARIABLE _code)
if(NOT _code EQUAL 0)
  message(FATAL_ERROR "build.test_timeouts: `ctest --test-dir ${BUILD_DIR} --show-only=json-v1` "
    "exited ${_code}: ${_stderr}")
endif()

string(JSON _tests ERROR_VARIABLE _no_tests GET "${_json}" tests)
if(_no_tests)
  message(FATAL_ERROR "build.test_timeouts: the listing of ${BUILD_DIR} has no `tests` array (${_no_tests})")
endif()
string(JSON _count LENGTH "${_tests}")
if(_count EQUAL 0)
  message(FATAL_ERROR "build.test_timeouts: the listing of ${BUILD_DIR} holds no test")
endif()

set(_missing "")
set(_shortest "")
set(_longest "")
math(EXPR _last "${_count} - 1")
foreach(_i RANGE ${_last})
  string(JSON _test GET "${_tests}" ${_i})
  string(JSON _name GET "${_test}" name)
  set(_timeout "")
  string(JSON _properties ERROR_VARIABLE _no_properties GET "${_test}" properties)
  if(NOT _no_properties)
    string(JSON _n LENGTH "${_properties}")
    if(_n GREATER 0)
      math(EXPR _plast "${_n} - 1")
      foreach(_p RANGE ${_plast})
        string(JSON _pname GET "${_properties}" ${_p} name)
        if(_pname STREQUAL "TIMEOUT")
          string(JSON _timeout GET "${_properties}" ${_p} value)
          break()
        endif()
      endforeach()
    endif()
  endif()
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
    "have no TIMEOUT (or 0) in CTest's listing: ${_names}. Each runs under the invocation's default "
    "and, if it never converges, for hours; register it before the finalize in "
    "cmake/EngineTesting.cmake runs, or give it a TIMEOUT where it is registered (T324)")
endif()
message(STATUS "build.test_timeouts: ${_count} of ${_count} tests have a TIMEOUT; the shortest "
  "${_shortest} s (${_shortest_name}), the longest ${_longest} s (${_longest_name})")
