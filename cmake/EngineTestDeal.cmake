# The parts' deal and the cost table it reads, as functions that need no project: the configure
# calls them (cmake/EngineTesting.cmake reads the table, _engine_test_parts in
# cmake/EngineModule.cmake deals), and so do `tools/test-costs.ps1 -Predict` and the tool's test,
# in script mode (`cmake -P`), so the deal a prediction or a fixture shows is the configure's own
# and not a second copy of it (roadmap T88; docs/ci/what-to-run.md, "Parts dealt by cost").

#   engine_read_test_costs(<file>)
# Reads cmake/test-costs.txt into the global properties ENGINE_TEST_COST:<test>:<basename>. One
# line a file, `<test> <basename> <whole seconds>`; `#` starts a comment, so a row may end in one
# (tools/test-costs.ps1 writes where the number came from there). A line of any other shape stops
# the configure. A missing file is an empty table. The basename `*` is a whole CTest test's seconds
# (`engine_cli * 386`), which the GPU chains are dealt by (engine_deal_gpu_chains, below); a parted
# test's parts are costed by their files instead.
function(engine_read_test_costs file)
  if(NOT EXISTS "${file}")
    return()
  endif()
  file(STRINGS "${file}" _lines)
  foreach(_line IN LISTS _lines)
    string(REGEX REPLACE "#.*$" "" _line "${_line}")
    string(STRIP "${_line}" _line)
    if(_line STREQUAL "")
      continue()
    endif()
    if(NOT _line MATCHES "^([A-Za-z0-9_.]+)[ \t]+([A-Za-z0-9_.+-]+|\\*)[ \t]+([0-9]+)$")
      message(FATAL_ERROR "${file}: '${_line}' is not `<test> <basename> <whole seconds>`")
    endif()
    set_property(GLOBAL PROPERTY "ENGINE_TEST_COST:${CMAKE_MATCH_1}:${CMAKE_MATCH_2}" "${CMAKE_MATCH_3}")
  endforeach()
endfunction()

#   engine_deal_test_files(<test> <parts> <basenames> <out>)
# Deals <basenames> (a list) over <parts> parts and sets, in the caller's scope, <out>_<k> (the
# basenames of part k, from 0) and <out>_load_<k> (the table's seconds over them). The files the
# table gives seconds for go first, longest first (equal costs by name), each to the part with the
# least so far, the lowest-numbered of equal ones: longest-processing-time first, within a third of
# the best possible deal. The files it does not name follow in name order, round the parts from the
# first, adding nothing to a load; with an empty table that is the name-order deal every part had
# before the table.
function(engine_deal_test_files test parts names out)
  set(_names ${names})
  list(REMOVE_DUPLICATES _names)
  list(SORT _names)

  # The costed files as "<seconds, zero-padded>|<name>", so a string sort is a numeric one; sorted
  # ascending and then regrouped, highest cost first and each cost's names ascending.
  set(_costed "")
  set(_uncosted "")
  foreach(_base IN LISTS _names)
    get_property(_cost GLOBAL PROPERTY "ENGINE_TEST_COST:${test}:${_base}")
    if("${_cost}" STREQUAL "")
      list(APPEND _uncosted "${_base}")
    else()
      string(LENGTH "${_cost}" _digits)
      set(_padded "${_cost}")
      while(_digits LESS 9)
        string(PREPEND _padded "0")
        math(EXPR _digits "${_digits} + 1")
      endwhile()
      list(APPEND _costed "${_padded}|${_base}")
    endif()
  endforeach()
  list(SORT _costed)
  set(_by_cost "")
  set(_group "")
  set(_group_cost "")
  foreach(_entry IN LISTS _costed)
    string(REPLACE "|" ";" _pair "${_entry}")
    list(GET _pair 0 _c)
    if(NOT "${_c}" STREQUAL "${_group_cost}")
      list(PREPEND _by_cost ${_group})
      set(_group "")
      set(_group_cost "${_c}")
    endif()
    list(APPEND _group "${_entry}")
  endforeach()
  list(PREPEND _by_cost ${_group})

  math(EXPR _last "${parts} - 1")
  foreach(_k RANGE 0 ${_last})
    set(_part_${_k} "")
    set(_load_${_k} 0)
  endforeach()
  foreach(_entry IN LISTS _by_cost)
    string(REPLACE "|" ";" _pair "${_entry}")
    list(GET _pair 0 _cost)
    list(GET _pair 1 _base)
    math(EXPR _cost "${_cost} + 0")   # drops the padding
    set(_best 0)
    foreach(_k RANGE 1 ${_last})
      if(_load_${_k} LESS _load_${_best})
        set(_best ${_k})
      endif()
    endforeach()
    list(APPEND _part_${_best} "${_base}")
    math(EXPR _load_${_best} "${_load_${_best}} + ${_cost}")
  endforeach()
  set(_i 0)
  foreach(_base IN LISTS _uncosted)
    math(EXPR _k "${_i} % ${parts}")
    list(APPEND _part_${_k} "${_base}")
    math(EXPR _i "${_i} + 1")
  endforeach()

  foreach(_k RANGE 0 ${_last})
    set(${out}_${_k} "${_part_${_k}}" PARENT_SCOPE)
    set(${out}_load_${_k} "${_load_${_k}}" PARENT_SCOPE)
  endforeach()
endfunction()

#   engine_check_part_budget(<test> <parts> <basenames> <budget> <out>)
# Whether every part of <test>, its <basenames> dealt over <parts> by engine_deal_test_files, fits
# <budget> seconds by the table (roadmap T250): <out> is empty when it does, and otherwise the
# sentence a refusal says, which names the part past it and the smallest count of parts whose deal
# fits, or says that none does when one file alone is past it. The count is found by dealing again
# with one more part at a time; it ends, because a deal with a part for each costed file puts each
# alone, and every file fits by then.
function(engine_check_part_budget test parts names budget out)
  engine_deal_test_files(${test} ${parts} "${names}" _d)
  set(_worst 0)
  set(_worst_k 0)
  math(EXPR _last "${parts} - 1")
  foreach(_k RANGE 0 ${_last})
    if(_d_load_${_k} GREATER _worst)
      set(_worst ${_d_load_${_k}})
      set(_worst_k ${_k})
    endif()
  endforeach()
  if(NOT _worst GREATER budget)
    set(${out} "" PARENT_SCOPE)
    return()
  endif()
  math(EXPR _part "${_worst_k} + 1")
  set(_msg "${test}.${_part} is ${_worst} s by the cost table, past the ${budget} s of work a part has")
  set(_largest 0)
  set(_largest_name "")
  foreach(_base IN LISTS names)
    get_property(_c GLOBAL PROPERTY "ENGINE_TEST_COST:${test}:${_base}")
    if(NOT "${_c}" STREQUAL "" AND _c GREATER _largest)
      set(_largest ${_c})
      set(_largest_name "${_base}")
    endif()
  endforeach()
  if(_largest GREATER budget)
    string(APPEND _msg "; no count of parts fits it, since ${_largest_name} alone is ${_largest} s")
  else()
    set(_n ${parts})
    # A variable, not `while(TRUE)`: a script-mode run (`cmake -P`, the prediction and its test) has
    # no policies set, and under CMP0012's old behaviour an older CMake (the Linux containers' 3.28)
    # reads TRUE as an undefined variable and never enters the loop.
    set(_fit 0)
    while(NOT _fit)
      math(EXPR _n "${_n} + 1")
      engine_deal_test_files(${test} ${_n} "${names}" _e)
      set(_max 0)
      math(EXPR _last "${_n} - 1")
      foreach(_k RANGE 0 ${_last})
        if(_e_load_${_k} GREATER _max)
          set(_max ${_e_load_${_k}})
        endif()
      endforeach()
      if(NOT _max GREATER budget)
        set(_fit 1)
      endif()
    endwhile()
    string(APPEND _msg "; PARTS ${_n} fits it (its largest part ${_max} s)")
  endif()
  set(${out} "${_msg}" PARENT_SCOPE)
endfunction()

#   engine_deal_gpu_chains(<chains> <items> <out>)
# Deals the GPU chains (roadmap T89; docs/ci/what-to-run.md, "Two GPU chains"): <items> is a list of
# `<name>=<seconds>` or a bare `<name>` for one whose seconds nobody measured, each item one CTest
# test or a group of tests that must run one at a time anyway (they share another resource lock),
# and <out>_<k> (from 0) is the names chain k runs, <out>_load_<k> their seconds. The deal is
# engine_deal_test_files' own, the parts' deal — longest first, each to the chain with the least so
# far, the lowest-numbered of equal ones, the unmeasured after them in name order round the chains —
# with the items' seconds put where it reads a file's, under a test name no table can hold (it
# starts with a dot), so a prediction in script mode and the configure deal the same way.
function(engine_deal_gpu_chains chains items out)
  set(_names "")
  foreach(_item IN LISTS items)
    if(_item MATCHES "^([^=]+)=([0-9]+)$")
      list(APPEND _names "${CMAKE_MATCH_1}")
      set_property(GLOBAL PROPERTY "ENGINE_TEST_COST:.gpu_chains:${CMAKE_MATCH_1}" "${CMAKE_MATCH_2}")
    else()
      list(APPEND _names "${_item}")
      set_property(GLOBAL PROPERTY "ENGINE_TEST_COST:.gpu_chains:${_item}" "")
    endif()
  endforeach()
  engine_deal_test_files(.gpu_chains ${chains} "${_names}" _deal)
  math(EXPR _last "${chains} - 1")
  foreach(_k RANGE 0 ${_last})
    set(${out}_${_k} "${_deal_${_k}}" PARENT_SCOPE)
    set(${out}_load_${_k} "${_deal_load_${_k}}" PARENT_SCOPE)
  endforeach()
endfunction()

#   engine_write_gpu_chain_script(<file> <entries>)
# Writes the script that gives the GPU chains' locks to the tests when `ctest` starts, except in a
# -NoDriver run (roadmap T394; docs/ci/what-to-run.md, "Two GPU chains"). <entries> is a list
# of `<test>=<lock>[,<lock>...]`: every RESOURCE_LOCK the test holds in a run with a driver, its
# chain's and any other (the desktop's `e2e_apps`), so the line says the same thing whether CTest
# adds a second RESOURCE_LOCK to a test's first or replaces it. It is a -NoDriver run when
# ENGINE_TEST_NO_DRIVER is `1` and the Vulkan loader is pointed at the missing file that
# tools/lib/NoDriver.psm1 names, which sets both; the variable alone, left in somebody's shell, is a
# run that may open a device, and it holds the chains like every other.
# CTest reads the file, so it uses only what a CTest script has: `if` and `set_tests_properties`.
function(engine_write_gpu_chain_script file entries)
  set(_text "# Written by the configure (engine_write_gpu_chain_script, cmake/EngineTestDeal.cmake).\n")
  string(APPEND _text "if(NOT (\"\$ENV{ENGINE_TEST_NO_DRIVER}\" STREQUAL \"1\"\n")
  string(APPEND _text "        AND \"\$ENV{VK_DRIVER_FILES}\" MATCHES \"no-vulkan-driver[.]json\$\"\n")
  string(APPEND _text "        AND NOT EXISTS \"\$ENV{VK_DRIVER_FILES}\"))\n")
  foreach(_entry IN LISTS entries)
    if(NOT _entry MATCHES "^([^=]+)=([^=]+)$")
      message(FATAL_ERROR "engine_write_gpu_chain_script: '${_entry}' is not `<test>=<lock>[,<lock>...]`")
    endif()
    set(_name "${CMAKE_MATCH_1}")
    string(REPLACE "," ";" _locks "${CMAKE_MATCH_2}")
    string(APPEND _text "  set_tests_properties([=[${_name}]=] PROPERTIES RESOURCE_LOCK \"${_locks}\")\n")
  endforeach()
  string(APPEND _text "endif()\n")
  file(WRITE "${file}" "${_text}")
endfunction()

#   engine_order_gpu_chain(<tests> <floor> <out>)
# The order one GPU chain's tests start in, as the CTest COST each gets (roadmap T398;
# docs/ci/parts-and-the-line.md, "A suite starts its chains first"): <tests> is the chain's CTest
# tests as `<test>=<seconds>`, or a bare `<test>` for one nobody measured, and <out> is
# `<test>=<cost>` in the order they start. That order is the deal's own over a single chain: longest
# first, equal ones by name, the unmeasured last by name. A test's cost is <floor> and the chain's
# seconds still to run when it starts, its own included, so costs fall along the chain; an
# unmeasured test counts one second, so no two of a chain are equal.
function(engine_order_gpu_chain tests floor out)
  if("${tests}" STREQUAL "")
    set(${out} "" PARENT_SCOPE)
    return()
  endif()
  engine_deal_gpu_chains(1 "${tests}" _one)
  list(REVERSE _one_0)
  set(_cost "${floor}")
  set(_ordered "")
  foreach(_test IN LISTS _one_0)
    # Where engine_deal_gpu_chains has just put the item's seconds.
    get_property(_seconds GLOBAL PROPERTY "ENGINE_TEST_COST:.gpu_chains:${_test}")
    if("${_seconds}" STREQUAL "" OR _seconds LESS 1)
      set(_seconds 1)
    endif()
    math(EXPR _cost "${_cost} + ${_seconds}")
    list(PREPEND _ordered "${_test}=${_cost}")
  endforeach()
  set(${out} "${_ordered}" PARENT_SCOPE)
endfunction()
