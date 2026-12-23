# build.test_paths: the checkout's path is on the compile line of the test sources that read it and of
# no other (roadmap T395; docs/ci/test-paths.md; cmake/EngineTestPaths.cmake registers it).
#
#   cmake -DBUILD_DIR=<build/preset> -DSOURCE_ROOT=<checkout> -P cmake/CheckTestPaths.cmake
#   cmake -DSELF_TEST=ON -P cmake/CheckTestPaths.cmake
#
# Reads compile_commands.json, which is what the build compiles with, against test_paths.txt, the
# readers the configure found (`reader|<target>|<source>|<macro>`). Only definitions are read: the
# paths of sources and include directories are the ones the compiler cache rewrites itself. Third-party
# targets are not looked at; the engine's own start with `engine_`.

cmake_minimum_required(VERSION 3.28)

# Over the fields of a compile database (`command`, `file`, `output`, in the order CMake writes them)
# and the readers' lines, both by the name of a list in the caller's scope, and the paths to look for.
# Sets `violations`, `clean` (engine translation units with no such definition) and `holding` (the
# ones that have one and are readers of it).
function(_engine_check_test_paths fields_var readers_var roots)
  # A definition is read up to the first space, so a checkout whose path has one is looked for by
  # what comes before it.
  set(_needles "")
  foreach(_root IN LISTS roots)
    string(REGEX REPLACE " .*$" "" _root "${_root}")
    list(APPEND _needles "${_root}")
  endforeach()
  set(_violations "")
  set(_clean 0)
  set(_holding 0)
  set(_command "")
  set(_file "")
  foreach(_field IN LISTS ${fields_var})
    if(_field MATCHES "^\n *\"command\": \"(.*)\",?$")
      set(_command "${CMAKE_MATCH_1}")
      continue()
    elseif(_field MATCHES "^\n *\"file\": \"(.*)\",?$")
      set(_file "${CMAKE_MATCH_1}")
      string(REPLACE "\\\\" "/" _file "${_file}")   # JSON's `\\` is one backslash
      continue()
    elseif(NOT _field MATCHES "CMakeFiles[/\\\\]+(engine_[^/\\\\]+)\\.dir[/\\\\]")
      continue()
    endif()
    set(_target "${CMAKE_MATCH_1}")
    string(REGEX MATCHALL "[-/]D[A-Za-z_][A-Za-z0-9_]*=[^ ]*" _defs "${_command}")
    set(_holds FALSE)
    foreach(_def IN LISTS _defs)
      set(_has FALSE)
      foreach(_needle IN LISTS _needles)
        string(FIND "${_def}" "${_needle}" _at)
        if(NOT _at EQUAL -1)
          set(_has TRUE)
        endif()
      endforeach()
      if(NOT _has)
        continue()
      endif()
      set(_holds TRUE)
      string(REGEX REPLACE "^.D([A-Za-z0-9_]+)=.*$" "\\1" _name "${_def}")
      if(NOT "reader|${_target}|${_file}|${_name}" IN_LIST ${readers_var})
        list(APPEND _violations "${_target} compiles ${_file} with the checkout's path in ${_name}, which that source does not read")
      endif()
    endforeach()
    if(_holds)
      math(EXPR _holding "${_holding} + 1")
    else()
      math(EXPR _clean "${_clean} + 1")
    endif()
  endforeach()
  set(violations "${_violations}" PARENT_SCOPE)
  set(clean ${_clean} PARENT_SCOPE)
  set(holding ${_holding} PARENT_SCOPE)
endfunction()

if(SELF_TEST)
  set(_failures 0)
  macro(_expect name want_violations want_clean want_holding)
    list(LENGTH violations _n)
    if(NOT _n EQUAL ${want_violations} OR NOT clean EQUAL ${want_clean} OR NOT holding EQUAL ${want_holding})
      message(SEND_ERROR "self-test '${name}': ${_n} violation(s), ${clean} clean, ${holding} holding; expected ${want_violations}, ${want_clean}, ${want_holding}: ${violations}")
      math(EXPR _failures "${_failures} + 1")
    else()
      message(STATUS "self-test '${name}': as expected")
    endif()
  endmacro()
  # One translation unit's three fields, as compile_commands.json has them.
  macro(_unit target file definitions)
    list(APPEND _fields
      "\n  \"command\": \"cl ${definitions} -c ${file}\","
      "\n  \"file\": \"${file}\","
      "\n  \"output\": \"x/CMakeFiles/${target}.dir/a.obj\"")
  endmacro()
  set(_readers "name|ENGINE_SOURCE_DIR" "reader|engine_a_tests|/tree/a/reads.cpp|ENGINE_SOURCE_DIR")

  set(_fields "")
  _unit(engine_a_tests /tree/a/reads.cpp "-DX=1 -DENGINE_SOURCE_DIR=/tree")
  _unit(engine_a_tests /tree/a/plain.cpp "-DX=1 -DENGINE_SOURCE_DIR=ENGINE_SOURCE_DIR_not_given_configure_again -I/tree/a/include")
  _engine_check_test_paths(_fields _readers "/tree;/tree/build")
  _expect("the reader has it, the other source the word for it and an include directory" 0 1 1)

  set(_fields "")
  _unit(engine_a_tests /tree/a/plain.cpp "-DENGINE_SOURCE_DIR=/tree")
  _engine_check_test_paths(_fields _readers "/tree;/tree/build")
  _expect("a source that does not read it" 1 0 1)

  set(_fields "")
  _unit(engine_a_tests /tree/a/reads.cpp "-DENGINE_SOURCE_DIR=/tree -DENGINE_APP_PATH=/tree/build/bin/a")
  _engine_check_test_paths(_fields _readers "/tree;/tree/build")
  _expect("a reader of one macro given another" 1 0 1)

  set(_fields "")
  _unit(engine_b /tree/b/lib.cpp "/DROOT=/out/bin")
  _unit(other /tree/c/dep.cpp "-DROOT=/tree")
  _engine_check_test_paths(_fields _readers "/tree;/out")
  _expect("a library with the build tree's path, and a target that is not the engine's" 1 0 1)

  if(_failures GREATER 0)
    message(FATAL_ERROR "build.test_paths.self_test: ${_failures} case(s) not as expected")
  endif()
  message(STATUS "build.test_paths.self_test: every case as expected")
  return()
endif()

if(NOT BUILD_DIR OR NOT SOURCE_ROOT)
  message(FATAL_ERROR "CheckTestPaths.cmake: BUILD_DIR and SOURCE_ROOT are required (or SELF_TEST=ON)")
endif()
foreach(_needed IN ITEMS compile_commands.json test_paths.txt)
  if(NOT EXISTS "${BUILD_DIR}/${_needed}")
    message(FATAL_ERROR "build.test_paths: ${BUILD_DIR}/${_needed} does not exist; configure first")
  endif()
endforeach()
file(STRINGS "${BUILD_DIR}/test_paths.txt" _readers ENCODING UTF-8)
# As cmake/CheckCpuBaseline.cmake reads it: one field a line, and the characters that mean something
# to a CMake list replaced first.
file(READ "${BUILD_DIR}/compile_commands.json" _text)
string(REPLACE ";" "<semicolon>" _text "${_text}")
string(REPLACE "[" "<lb>" _text "${_text}")
string(REPLACE "]" "<rb>" _text "${_text}")
string(REGEX MATCHALL "\n *\"(command|file|output)\": \"[^\n]*" _fields "${_text}")
_engine_check_test_paths(_fields _readers "${SOURCE_ROOT};${BUILD_DIR}")
message(STATUS "build.test_paths: ${clean} engine translation units hold no path of the checkout in a definition, ${holding} do")
if(clean EQUAL 0 OR holding EQUAL 0)
  message(FATAL_ERROR "build.test_paths: one of the two counts is 0, so the compile database was not read as it is written")
endif()
if(violations)
  list(LENGTH violations _n)
  string(JOIN "\n  " _shown ${violations})
  message(FATAL_ERROR "build.test_paths: ${_n} definition(s) hold the checkout's path where nothing reads them, "
    "so that source's compile line differs in every checkout (cmake/EngineTestPaths.cmake, docs/ci/test-paths.md):\n  ${_shown}")
endif()
