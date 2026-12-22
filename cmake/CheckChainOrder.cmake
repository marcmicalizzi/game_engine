# build.chain_order: a run with jobs starts the GPU chains first (roadmap T398;
# docs/ci/parts-and-the-line.md, "A suite starts its chains first").
#
#   cmake -DCTEST=<ctest> -DBUILD_DIR=<build dir> -DTABLE=<test-costs.txt> -DFLOOR=<cost>
#         -P cmake/CheckChainOrder.cmake
#   cmake -DLISTING=<listing.json> -DTABLE=... -DFLOOR=... -P cmake/CheckChainOrder.cmake
#
# Reads CTest's own listing of the tree (`ctest --show-only=json-v1`), or one written to a file,
# which is how tools/test-costs.Tests.ps1 shows each refusal. What the finalize in
# cmake/EngineTesting.cmake promises, and this holds:
#   - every test labelled `gpu` holds a chain's lock, `gpu_device.<k>`, and has a COST;
#   - each such COST is above every other test's COST, and above every other test's TIMEOUT: CTest
#     places a test with no COST by the average seconds it has measured for it in the build tree,
#     which no listing shows and the TIMEOUT bounds;
#   - within a chain the costs are the seconds still to run. The difference between a test's cost
#     and the next one's (the last one's and FLOOR) is the test's own seconds: at least one, never
#     more than the test's before it, and the table's where the table has a whole-test row for it.
# It opens no device and starts no test.

cmake_minimum_required(VERSION 3.28)

if("${TABLE}" STREQUAL "" OR "${FLOOR}" STREQUAL "")
  message(FATAL_ERROR "CheckChainOrder.cmake: TABLE and FLOOR are required")
endif()
if(LISTING)
  set(_where "${LISTING}")
  file(READ "${LISTING}" _json)
elseif(CTEST AND BUILD_DIR)
  set(_where "${BUILD_DIR}")
  execute_process(COMMAND "${CTEST}" --test-dir "${BUILD_DIR}" --show-only=json-v1
    OUTPUT_VARIABLE _json ERROR_VARIABLE _stderr RESULT_VARIABLE _code)
  if(NOT _code EQUAL 0)
    message(FATAL_ERROR "build.chain_order: `ctest --test-dir ${BUILD_DIR} --show-only=json-v1` "
      "exited ${_code}: ${_stderr}")
  endif()
else()
  message(FATAL_ERROR "CheckChainOrder.cmake: CTEST and BUILD_DIR, or LISTING, are required")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/EngineTestDeal.cmake")
engine_read_test_costs("${TABLE}")

string(JSON _tests ERROR_VARIABLE _no_tests GET "${_json}" tests)
if(_no_tests)
  message(FATAL_ERROR "build.chain_order: the listing of ${_where} has no `tests` array (${_no_tests})")
endif()
string(JSON _count LENGTH "${_tests}")
if(_count EQUAL 0)
  message(FATAL_ERROR "build.chain_order: the listing of ${_where} holds no test")
endif()

set(_chains "")     # the chains' numbers; _chain_<k> is that chain's `<cost>|<test>`
set(_without "")    # tests in a chain with no COST
set(_unlocked "")   # tests labelled gpu in no chain
set(_others "")     # `<number>|<test>|<property>` of the tests outside the chains
set(_other_count 0)
set(_lowest "")
math(EXPR _last "${_count} - 1")
foreach(_i RANGE ${_last})
  string(JSON _test GET "${_tests}" ${_i})
  string(JSON _name GET "${_test}" name)
  set(_cost "")
  set(_timeout "")
  set(_chain "")
  set(_gpu FALSE)
  string(JSON _properties ERROR_VARIABLE _no_properties GET "${_test}" properties)
  if(NOT _no_properties)
    string(JSON _n LENGTH "${_properties}")
    if(_n GREATER 0)
      math(EXPR _plast "${_n} - 1")
      foreach(_p RANGE ${_plast})
        string(JSON _pname GET "${_properties}" ${_p} name)
        if(NOT _pname MATCHES "^(COST|TIMEOUT|LABELS|RESOURCE_LOCK)$")
          continue()
        endif()
        string(JSON _value GET "${_properties}" ${_p} value)
        if(_pname STREQUAL "COST")
          string(REGEX REPLACE "\\..*$" "" _cost "${_value}")      # the listing's numbers are reals
        elseif(_pname STREQUAL "TIMEOUT")
          string(REGEX REPLACE "\\..*$" "" _timeout "${_value}")
        elseif(_pname STREQUAL "LABELS")
          # Not the label `gpu_lock`, which is a module's.
          if(_value MATCHES "(^|[^A-Za-z0-9_.])gpu($|[^A-Za-z0-9_.])")
            set(_gpu TRUE)
          endif()
        elseif(_value MATCHES "(^|[^A-Za-z0-9_.])gpu_device\\.([0-9]+)")
          set(_chain "${CMAKE_MATCH_2}")
        endif()
      endforeach()
    endif()
  endif()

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
  elseif(_gpu)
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
    message(STATUS "build.chain_order: no test of ${_where} is labelled gpu, so it has no chain to order")
    return()
  endif()
  # A run with no driver (tools/dev.ps1 test -NoDriver, and a gate's first halves) opens no device,
  # so nothing there needs the chains, and a listing taken inside it may show none.
  if(NOT "$ENV{VK_DRIVER_FILES}" STREQUAL "" AND NOT EXISTS "$ENV{VK_DRIVER_FILES}")
    message(STATUS "build.chain_order: this run has no driver and its listing no chain, so there is no order to hold")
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
  message(FATAL_ERROR "build.chain_order: the listing of ${_where} does not start its GPU chains first "
    "in the order of their remaining seconds (T398, _engine_finalize_tests in "
    "cmake/EngineTesting.cmake). Configure again if cmake/test-costs.txt is newer than the build tree.\n  ${_text}")
endif()
string(JOIN ", " _summary ${_summary})
message(STATUS "build.chain_order: the chains start first (${_summary}); the highest COST or TIMEOUT of "
  "the ${_other_count} tests outside them is ${_highest}")
