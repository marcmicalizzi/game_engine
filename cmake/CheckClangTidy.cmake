# build.clang_tidy.self_test and build.clang_tidy.adopted: the adoption list's rules and what
# ENGINE_CLANG_TIDY does to a target (roadmap T16; docs/ci/clang-tidy.md; cmake/EngineClangTidy.cmake).
#
#   cmake -DSELF_TEST=ON -P cmake/CheckClangTidy.cmake
#   cmake -DWORK=<directory> -DCXX=<clang++> -DGENERATOR=<generator> -P cmake/CheckClangTidy.cmake
#
# The first runs the list's reader over lists written here: needs nothing but CMake, so it runs in
# every configuration. The second writes a small project under WORK that includes
# EngineClangTidy.cmake with the switch on and a list of its own, and builds four libraries the way
# engine_module() would have: an adopted module with a finding (the build must stop, naming the
# check), one not on the list with the same finding (it must build, and say the finding), an
# adopted module that is clean itself and includes a header with a finding from the one not on the
# list and compiles a generated source with a finding (it must build), and that a list naming a
# module nobody declared stops the configure. It is registered only where the compiler is Clang
# and its clang-tidy is installed, since nothing else can run it.

cmake_minimum_required(VERSION 3.28)
include("${CMAKE_CURRENT_LIST_DIR}/EngineClangTidy.cmake")

set(_failures 0)

if(SELF_TEST)
  # _expect(<what> <text> <modules expected> <fragment of the refusal, or empty for none>)
  function(_expect what text modules fragment)
    string(REPLACE "\n" ";" _lines "${text}")
    engine_clang_tidy_read_list(_lines _modules _errors)
    set(_bad FALSE)
    if(NOT "${_modules}" STREQUAL "${modules}")
      set(_bad TRUE)
    endif()
    if("${fragment}" STREQUAL "")
      if(_errors)
        set(_bad TRUE)
      endif()
    else()
      list(LENGTH _errors _count)
      string(FIND "${_errors}" "${fragment}" _at)
      if(NOT _count EQUAL 1 OR _at EQUAL -1)
        set(_bad TRUE)
      endif()
    endif()
    if(_bad)
      message(SEND_ERROR "build.clang_tidy.self_test: ${what}: modules '${_modules}', refusals '${_errors}'")
      math(EXPR _failures "${_failures} + 1")
      set(_failures ${_failures} PARENT_SCOPE)
    endif()
  endfunction()

  _expect("a sorted list with comments and an empty line" "# why\nbase\n<empty>\n# more\nhash\nids" "base;hash;ids" "")
  _expect("a list of comments alone" "# nothing adopted yet" "" "")
  _expect("a module out of order" "hash\nbase" "hash;base" "'base' comes after 'hash'")
  _expect("a module listed twice" "base\nbase" "base;base" "'base' is listed twice")
  _expect("a line with a reason and no module" ": clean since the survey" "" "line 1 names no module")
  _expect("a module with words after it" "base\nhash is clean" "base" "line 2 names no module")
  _expect("a comment that is not in the first column" "base\n  # indented" "base" "line 2 names no module")
  _expect("a directory where a name belongs" "core/base" "" "line 1 names no module")
  _expect("a name in capitals" "Base" "" "line 1 names no module")

  # The file's reader keeps the file's line numbers: an empty line is a line.
  set(_list "${CMAKE_CURRENT_LIST_DIR}/clang-tidy-adopted.txt")
  engine_clang_tidy_read_file("${_list}" _lines)
  list(LENGTH _lines _read)
  file(READ "${_list}" _text)
  string(REGEX MATCHALL "\n" _newlines "${_text}")
  list(LENGTH _newlines _expected)
  if(NOT _read EQUAL _expected)
    message(SEND_ERROR "build.clang_tidy.self_test: the list has ${_expected} lines and its reader gave ${_read}")
    math(EXPR _failures "${_failures} + 1")
  endif()
  engine_clang_tidy_read_list(_lines _modules _errors)
  if(_errors)
    message(SEND_ERROR "build.clang_tidy.self_test: cmake/clang-tidy-adopted.txt is refused: ${_errors}")
    math(EXPR _failures "${_failures} + 1")
  endif()

  if(_failures GREATER 0)
    message(FATAL_ERROR "build.clang_tidy.self_test: ${_failures} case(s) not as expected")
  endif()
  list(LENGTH _modules _count)
  message(STATUS "build.clang_tidy.self_test: every case as expected; the list names ${_count} module(s)")
  return()
endif()

if(NOT WORK OR NOT CXX OR NOT GENERATOR)
  message(FATAL_ERROR "CheckClangTidy.cmake: WORK, CXX and GENERATOR are required (or SELF_TEST=ON)")
endif()

set(_root "${WORK}/clang_tidy_check")
file(REMOVE_RECURSE "${_root}")
set(_src "${_root}/src")
# NULL where nullptr belongs: modernize-use-nullptr, a check the root's .clang-tidy turns on.
set(_finding "#include <cstddef>\nint first_or_zero(const int* values) {\n  if (values == NULL) {\n    return 0;\n  }\n  return *values;\n}\n")
file(WRITE "${_src}/core/adopted/src/adopted.cpp" "${_finding}")
file(WRITE "${_src}/core/open/src/open.cpp" "${_finding}")
file(WRITE "${_src}/core/open/include/core/open/open.h"
  "#pragma once\n#include <cstddef>\ninline bool is_null(const int* p) {\n  return p == NULL;\n}\n")
file(WRITE "${_src}/core/clean/src/clean.cpp"
  "#include \"core/open/open.h\"\nbool clean_is_null(const int* p) {\n  return is_null(p);\n}\n")
file(WRITE "${_src}/adopted.txt" "adopted\nclean\n")
file(WRITE "${_src}/missing.txt" "adopted\nclean\nnobody\n")
string(REPLACE "\n" "\\n" _generated "${_finding}")
string(REPLACE "\"" "\\\"" _generated "${_generated}")
file(WRITE "${_src}/CMakeLists.txt" "cmake_minimum_required(VERSION 3.28)
project(clang_tidy_check CXX)
set(CMAKE_CXX_STANDARD 20)
set(ENGINE_CLANG_TIDY ON)
set(ENGINE_CLANG_TIDY_CONFIG \"${CMAKE_CURRENT_LIST_DIR}/../.clang-tidy\")
set_property(GLOBAL PROPERTY ENGINE_MODULES adopted open clean)
include(\"${CMAKE_CURRENT_LIST_DIR}/EngineClangTidy.cmake\")
function(fixture_module name)
  add_library(engine_\${name} STATIC \${ARGN})
  target_include_directories(engine_\${name} PUBLIC \"\${CMAKE_SOURCE_DIR}/core/open/include\")
  engine_apply_clang_tidy(engine_\${name} \${name} \"\${CMAKE_SOURCE_DIR}/core/\${name}\")
endfunction()
fixture_module(adopted core/adopted/src/adopted.cpp)
fixture_module(open core/open/src/open.cpp)
file(WRITE \"\${CMAKE_BINARY_DIR}/generated/made.cpp\" \"${_generated}\")
fixture_module(clean core/clean/src/clean.cpp \"\${CMAKE_BINARY_DIR}/generated/made.cpp\")
engine_clang_tidy_finalize()
")

function(_run what expect_ok fragment)
  execute_process(COMMAND ${ARGN} RESULT_VARIABLE _result OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
  set(_all "${_out}${_err}")
  set(_bad FALSE)
  if(expect_ok AND NOT _result EQUAL 0)
    set(_bad TRUE)
  elseif(NOT expect_ok AND _result EQUAL 0)
    set(_bad TRUE)
  endif()
  if(NOT "${fragment}" STREQUAL "")
    string(FIND "${_all}" "${fragment}" _at)
    if(_at EQUAL -1)
      set(_bad TRUE)
    endif()
  endif()
  if(_bad)
    message(SEND_ERROR "build.clang_tidy.adopted: ${what}: exit ${_result}, wanted '${fragment}' in:\n${_all}")
    math(EXPR _failures "${_failures} + 1")
    set(_failures ${_failures} PARENT_SCOPE)
  endif()
  set(_last_output "${_all}" PARENT_SCOPE)
endfunction()

set(_configure "${CMAKE_COMMAND}" -S "${_src}" -G "${GENERATOR}" "-DCMAKE_CXX_COMPILER=${CXX}" -DCMAKE_BUILD_TYPE=Debug)
_run("the configure, with a list naming the two adopted modules" TRUE "a finding is an error in 2 adopted module(s)"
  ${_configure} -B "${_root}/build" "-DENGINE_CLANG_TIDY_LIST=${_src}/adopted.txt")
_run("an adopted module with a finding stops the build, by the check's name" FALSE "[modernize-use-nullptr,-warnings-as-errors]"
  "${CMAKE_COMMAND}" --build "${_root}/build" --target engine_adopted)
_run("the same finding in a module not on the list is said and builds" TRUE "[modernize-use-nullptr]"
  "${CMAKE_COMMAND}" --build "${_root}/build" --target engine_open)
_run("an adopted module is not held to a header of one not on the list, nor to a generated source" TRUE ""
  "${CMAKE_COMMAND}" --build "${_root}/build" --target engine_clean)
string(FIND "${_last_output}" "use-nullptr" _at)
if(NOT _at EQUAL -1)
  message(SEND_ERROR "build.clang_tidy.adopted: the clean module's build names a finding:\n${_last_output}")
  math(EXPR _failures "${_failures} + 1")
endif()
_run("a list naming a module nobody declared stops the configure" FALSE "'nobody' is no module"
  ${_configure} -B "${_root}/build-missing" "-DENGINE_CLANG_TIDY_LIST=${_src}/missing.txt")

if(_failures GREATER 0)
  message(FATAL_ERROR "build.clang_tidy.adopted: ${_failures} case(s) not as expected (the project is kept: ${_root})")
endif()
file(REMOVE_RECURSE "${_root}")
message(STATUS "build.clang_tidy.adopted: every case as expected")
