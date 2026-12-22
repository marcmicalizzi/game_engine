# build.chain_order: a run with jobs starts the GPU chains first (roadmap T398;
# docs/ci/parts-and-the-line.md, "A suite starts its chains first").
#
#   cmake -DBUILD_DIR=<build dir> -DTABLE=<test-costs.txt> -DFLOOR=<cost>
#         -P cmake/CheckChainOrder.cmake
#
# Reads the CTestTestfile.cmake files the configure wrote, the ones CTest itself reads, and starts no
# `ctest`: this test runs inside a CTest run of the same build directory, and a second ctest there,
# even one that only lists, opens the run's own LastTest.log again. tools/test-costs.Tests.ps1 shows
# each refusal over files written there. What the finalize in cmake/EngineTesting.cmake promises, and
# this holds:
#   - every test labelled `gpu` holds a chain's lock, `gpu_device.<k>`, and has a COST;
#   - each such COST is above every other test's COST, and above every other test's TIMEOUT: CTest
#     places a test with no COST by the average seconds it has measured for it in the build tree,
#     which these files do not hold and the TIMEOUT bounds;
#   - within a chain the costs are the seconds still to run. The difference between a test's cost
#     and the next one's (the last one's and FLOOR) is the test's own seconds: at least one, never
#     more than the test's before it, and the table's where the table has a whole-test row for it.
# It opens no device and starts no test.

cmake_minimum_required(VERSION 3.28)

if("${BUILD_DIR}" STREQUAL "" OR "${TABLE}" STREQUAL "" OR "${FLOOR}" STREQUAL "")
  message(FATAL_ERROR "CheckChainOrder.cmake: BUILD_DIR, TABLE and FLOOR are required")
endif()
if(NOT EXISTS "${BUILD_DIR}/CTestTestfile.cmake")
  message(FATAL_ERROR "build.chain_order: ${BUILD_DIR}/CTestTestfile.cmake does not exist; configure first")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/EngineTestDeal.cmake")
engine_read_test_costs("${TABLE}")

# The commands CTest gives a CTestTestfile.cmake, here as functions that remember what they are told,
# so the files are evaluated as CTest evaluates them: their quoting, their subdirectories, and any
# script they include, under this process's environment. None of the five does anything else in
# script mode.
function(add_test name)
  set_property(GLOBAL APPEND PROPERTY _CHAIN_ORDER_TESTS "${name}")
  set_property(GLOBAL PROPERTY "_CHAIN_ORDER:${name}" 1)
endfunction()

# As CTest's: of the tests named, those already added; locks and labels add to what the test has, and
# the last value given to any other property holds. By position (ARGV<n>), because a value may be a
# list or empty.
function(set_tests_properties)
  set(_names "")
  set(_in_properties 0)
  set(_property "")
  math(EXPR _last "${ARGC} - 1")
  foreach(_i RANGE ${_last})
    set(_word "${ARGV${_i}}")
    if(NOT _in_properties)
      if("${_word}" STREQUAL "PROPERTIES")
        set(_in_properties 1)
      else()
        list(APPEND _names "${_word}")
      endif()
    elseif("${_property}" STREQUAL "")
      set(_property "${_word}")
    else()
      foreach(_name IN LISTS _names)
        get_property(_added GLOBAL PROPERTY "_CHAIN_ORDER:${_name}")
        if(_added AND _property MATCHES "^(RESOURCE_LOCK|LABELS)$")
          set_property(GLOBAL APPEND PROPERTY "_CHAIN_ORDER:${_name}:${_property}" ${_word})
        elseif(_added)
          set_property(GLOBAL PROPERTY "_CHAIN_ORDER:${_name}:${_property}" "${_word}")
        endif()
      endforeach()
      set(_property "")
    endif()
  endforeach()
endfunction()

# As CTest's: relative to the file that says it; a directory with no test file is passed over.
function(subdirs)
  foreach(_sub IN LISTS ARGN)
    if(NOT IS_ABSOLUTE "${_sub}")
      set(_sub "${CMAKE_CURRENT_LIST_DIR}/${_sub}")
    endif()
    if(EXISTS "${_sub}/CTestTestfile.cmake")
      include("${_sub}/CTestTestfile.cmake")
    endif()
  endforeach()
endfunction()
function(add_subdirectory dir)
  subdirs("${dir}")
endfunction()
function(set_directory_properties)
endfunction()

include("${BUILD_DIR}/CTestTestfile.cmake")

get_property(_tests GLOBAL PROPERTY _CHAIN_ORDER_TESTS)
if("${_tests}" STREQUAL "")
  message(FATAL_ERROR "build.chain_order: the CTest files of ${BUILD_DIR} add no test")
endif()
list(REMOVE_DUPLICATES _tests)

set(_chains "")     # the chains' numbers; _chain_<k> is that chain's `<cost>|<test>`
set(_without "")    # tests in a chain with no COST
set(_unlocked "")   # tests labelled gpu in no chain
set(_others "")     # `<number>|<test>|<property>` of the tests outside the chains
set(_other_count 0)
set(_lowest "")
foreach(_name IN LISTS _tests)
  get_property(_cost GLOBAL PROPERTY "_CHAIN_ORDER:${_name}:COST")
  get_property(_timeout GLOBAL PROPERTY "_CHAIN_ORDER:${_name}:TIMEOUT")
  get_property(_labels GLOBAL PROPERTY "_CHAIN_ORDER:${_name}:LABELS")
  get_property(_locks GLOBAL PROPERTY "_CHAIN_ORDER:${_name}:RESOURCE_LOCK")
  # Whole numbers from here on, which is what the finalize writes.
  string(REGEX REPLACE "\\..*$" "" _cost "${_cost}")
  string(REGEX REPLACE "\\..*$" "" _timeout "${_timeout}")
  set(_chain "")
  foreach(_lock IN LISTS _locks)
    if(_lock MATCHES "^gpu_device\\.([0-9]+)$")
      set(_chain "${CMAKE_MATCH_1}")
    endif()
  endforeach()

  if(NOT "${_chain}" STREQUAL "")
    if("${_cost}" STREQUAL "")
      list(APPEND _without "${_name}")
      continue()
    endif()
    if(NOT "${_chain}" IN_LIST _chains)
      list(APPEND _chains "${_chain}")
      set(_chain_${_chain} "")
    endif()
    list(APPEND _chain_${_chain} "${_cost}|${_name}")
    if("${_lowest}" STREQUAL "" OR _cost LESS _lowest)
      set(_lowest "${_cost}")
    endif()
  elseif("gpu" IN_LIST _labels)
    list(APPEND _unlocked "${_name}")
  else()
    math(EXPR _other_count "${_other_count} + 1")
    if(NOT "${_cost}" STREQUAL "")
      list(APPEND _others "${_cost}|${_name}|COST")
    endif()
    if(NOT "${_timeout}" STREQUAL "")
      list(APPEND _others "${_timeout}|${_name}|TIMEOUT")
    endif()
  endif()
endforeach()

if("${_chains}" STREQUAL "" AND "${_without}" STREQUAL "")
  if("${_unlocked}" STREQUAL "")
    message(STATUS "build.chain_order: no test of ${BUILD_DIR} is labelled gpu, so it has no chain to order")
    return()
  endif()
  # The one run that may do without its chains is the -NoDriver form that asks for it (roadmap T394):
  # the same three conditions, in the same words, as the script engine_write_gpu_chain_script
  # writes for CTest to include, which leaves the locks off under them and under nothing less. A run
  # that only hides the driver, as the pass under -SkipInvariantGpu does, keeps its chains, so there
  # a tree without them has lost them.
  if("$ENV{ENGINE_TEST_NO_DRIVER}" STREQUAL "1"
     AND "$ENV{VK_DRIVER_FILES}" MATCHES "no-vulkan-driver[.]json$"
     AND NOT EXISTS "$ENV{VK_DRIVER_FILES}")
    message(STATUS "build.chain_order: this run has no driver and its tests no chain, so there is no order to hold")
    return()
  endif()
endif()

set(_faults "")
if(NOT "${_unlocked}" STREQUAL "")
  string(JOIN ", " _names ${_unlocked})
  list(APPEND _faults "labelled gpu and in no chain: ${_names}")
endif()
if(NOT "${_without}" STREQUAL "")
  string(JOIN ", " _names ${_without})
  list(APPEND _faults "in a chain with no COST: ${_names}")
endif()
set(_highest 0)
if(NOT "${_lowest}" STREQUAL "")
  foreach(_other IN LISTS _others)
    string(REPLACE "|" ";" _other "${_other}")
    list(GET _other 0 _number)
    list(GET _other 1 _name)
    list(GET _other 2 _property)
    if(_number GREATER _highest)
      set(_highest "${_number}")
    endif()
    if(NOT _number LESS _lowest)
      list(APPEND _faults "${_name} is in no chain and its ${_property} ${_number} is not under the chains' lowest COST ${_lowest}")
    endif()
  endforeach()
endif()

set(_summary "")
list(SORT _chains COMPARE NATURAL)
foreach(_c IN LISTS _chains)
  list(SORT _chain_${_c} COMPARE NATURAL ORDER DESCENDING)
  list(LENGTH _chain_${_c} _n)
  set(_before "")
  set(_before_name "")
  foreach(_e RANGE 1 ${_n})
    math(EXPR _at "${_e} - 1")
    list(GET _chain_${_c} ${_at} _entry)
    string(REPLACE "|" ";" _entry "${_entry}")
    list(GET _entry 0 _cost)
    list(GET _entry 1 _name)
    if(_e EQUAL 1)
      list(APPEND _summary "gpu_device.${_c} ${_n} tests from ${_name} at ${_cost}")
    endif()
    set(_next "${FLOOR}")
    if(_e LESS _n)
      list(GET _chain_${_c} ${_e} _after)
      string(REGEX REPLACE "\\|.*$" "" _next "${_after}")
    endif()
    math(EXPR _seconds "${_cost} - ${_next}")
    get_property(_row GLOBAL PROPERTY "ENGINE_TEST_COST:${_name}:*")
    if(_seconds LESS 1)
      list(APPEND _faults "gpu_device.${_c}: ${_name}'s COST ${_cost} is not above ${_next}, what follows it")
    elseif(NOT "${_before}" STREQUAL "" AND _seconds GREATER _before)
      list(APPEND _faults "gpu_device.${_c}: ${_name} (${_seconds} s) is placed after ${_before_name} (${_before} s)")
    elseif(NOT "${_row}" STREQUAL "" AND _row GREATER 0 AND NOT _row EQUAL _seconds)
      list(APPEND _faults "gpu_device.${_c}: ${_name} is placed by ${_seconds} s and its row in the cost table says ${_row}")
    endif()
    set(_before "${_seconds}")
    set(_before_name "${_name}")
  endforeach()
endforeach()

if(NOT "${_faults}" STREQUAL "")
  string(JOIN "\n  " _text ${_faults})
  message(FATAL_ERROR "build.chain_order: ${BUILD_DIR} does not start its GPU chains first "
    "in the order of their remaining seconds (T398, _engine_finalize_tests in "
    "cmake/EngineTesting.cmake). Configure again if cmake/test-costs.txt is newer than the build tree.\n  ${_text}")
endif()
string(JOIN ", " _summary ${_summary})
message(STATUS "build.chain_order: the chains start first (${_summary}); the highest COST or TIMEOUT of "
  "the ${_other_count} tests outside them is ${_highest}")
