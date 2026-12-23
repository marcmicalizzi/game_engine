# clang-tidy run by the build, a module at a time (roadmap T16; docs/ci/clang-tidy.md).
#
#   ENGINE_CLANG_TIDY (cmake/EngineOptions.cmake, OFF in every preset): the targets engine_module()
#   and engine_app() make compile each source through clang-tidy with the root's .clang-tidy, before
#   the compiler sees it. Nothing else does: a module's tests and bench, a game module, the embedded
#   shaders, third-party targets and host tools are not passed through here, and a source under the
#   build directory (schemac's output) is marked SKIP_LINTING.
#
#   cmake/clang-tidy-adopted.txt names the modules in which a finding is an error. Everywhere else
#   a finding is a line in the build's log and the build goes on, which is what the survey reads.
#
# What a target is held to is said by two arguments, both given on the command line so the root's
# .clang-tidy stays the one statement of the checks:
#
#   --header-filter      an adopted module: the directories of the adopted modules declared so far,
#                        its own among them, so its build stops only on a file some adopted module
#                        owns and never on a header of a dependency that has not been adopted. Any
#                        other target: the six layer directories of this checkout, anchored at the
#                        source directory (the root file's own filter is unanchored, and would take
#                        build/<preset>/core/... for the engine's).
#   --warnings-as-errors `*`, for an adopted module only.
#
# The list is read and its form checked at every configure, whatever the switch says, so a
# configure on a machine with no clang-tidy still refuses a bad line; that a named module exists is
# checked by engine_clang_tidy_finalize(), once every module has been declared. The rules for the
# list are one function, which cmake/CheckClangTidy.cmake runs over lists written there.

#   engine_clang_tidy_read_list(<lines var> <out modules> <out errors>)
#
# Over the file's lines, by the name of a list in the caller's scope. A line is a comment (`#` in
# its first column), empty, or one module's name and nothing else. Sets <out modules> to the names
# in the file's order and <out errors> to one sentence per line refused.
function(engine_clang_tidy_read_list lines_var out_modules out_errors)
  set(_modules "")
  set(_errors "")   # a list: no sentence below holds a semicolon
  set(_previous "")
  set(_number 0)
  foreach(_line IN LISTS ${lines_var})
    math(EXPR _number "${_number} + 1")
    if(_line STREQUAL "<empty>" OR _line MATCHES "^#")
      continue()
    endif()
    if(NOT _line MATCHES "^[a-z][a-z0-9_]*$")
      list(APPEND _errors "line ${_number} names no module: a line is a module's name as engine_module() declares it, lower case, with nothing before or after it, or a comment with `#` in its first column")
      continue()
    endif()
    if(_line IN_LIST _modules)
      list(APPEND _errors "line ${_number}: '${_line}' is listed twice")
    elseif(NOT _previous STREQUAL "" AND _line STRLESS _previous)
      list(APPEND _errors "line ${_number}: '${_line}' comes after '${_previous}' and the list is sorted (two changes that each add a module then meet in different lines)")
    endif()
    list(APPEND _modules "${_line}")
    set(_previous "${_line}")
  endforeach()
  set(${out_modules} "${_modules}" PARENT_SCOPE)
  set(${out_errors} "${_errors}" PARENT_SCOPE)
endfunction()

#   engine_clang_tidy_read_file(<file> <out lines>): the file's lines, an empty one as `<empty>`
#   (a CMake list drops an empty element, and the line numbers in a refusal must be the file's).
function(engine_clang_tidy_read_file file out_lines)
  file(READ "${file}" _text)
  string(REPLACE "\r\n" "\n" _text "${_text}")
  string(REGEX REPLACE "\n$" "" _text "${_text}")
  string(REPLACE ";" "<semicolon>" _text "${_text}")
  string(REPLACE "[" "<lb>" _text "${_text}")
  string(REPLACE "]" "<rb>" _text "${_text}")
  string(REPLACE "\n\n" "\n<empty>\n" _text "${_text}")
  string(REPLACE "\n\n" "\n<empty>\n" _text "${_text}")
  string(REGEX REPLACE "^\n" "<empty>\n" _text "${_text}")
  string(REPLACE "\n" ";" _lines "${_text}")
  set(${out_lines} "${_lines}" PARENT_SCOPE)
endfunction()

if(CMAKE_SCRIPT_MODE_FILE)
  return()   # cmake/CheckClangTidy.cmake wants the two functions above and no configure
endif()

if(NOT DEFINED ENGINE_CLANG_TIDY_LIST)
  set(ENGINE_CLANG_TIDY_LIST "${CMAKE_SOURCE_DIR}/cmake/clang-tidy-adopted.txt")
endif()
if(NOT DEFINED ENGINE_CLANG_TIDY_CONFIG)
  set(ENGINE_CLANG_TIDY_CONFIG "${CMAKE_SOURCE_DIR}/.clang-tidy")
endif()

set_property(DIRECTORY "${CMAKE_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ENGINE_CLANG_TIDY_LIST}")
engine_clang_tidy_read_file("${ENGINE_CLANG_TIDY_LIST}" _engine_tidy_lines)
engine_clang_tidy_read_list(_engine_tidy_lines _engine_tidy_adopted _engine_tidy_errors)
if(_engine_tidy_errors)
  string(JOIN "\n  " _engine_tidy_shown ${_engine_tidy_errors})
  message(FATAL_ERROR "${ENGINE_CLANG_TIDY_LIST} (docs/ci/clang-tidy.md, \"The adoption list\"):\n  ${_engine_tidy_shown}")
endif()
set_property(GLOBAL PROPERTY ENGINE_CLANG_TIDY_ADOPTED "${_engine_tidy_adopted}")
set_property(GLOBAL PROPERTY ENGINE_CLANG_TIDY_ADOPTED_DIRS "")

if(ENGINE_CLANG_TIDY)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR MSVC)
    message(FATAL_ERROR "ENGINE_CLANG_TIDY=ON wants a Clang preset (linux-clang-debug): clang-tidy reads the "
      "compiler's own command line, and ${CMAKE_CXX_COMPILER_ID}'s is not one it reads whole")
  endif()
  # The compiler's own tidy first: a tidy of another release reads the same flags differently and
  # has a different list of checks, so a count taken with it is a count of something else.
  string(REGEX MATCH "^[0-9]+" _engine_tidy_major "${CMAKE_CXX_COMPILER_VERSION}")
  find_program(ENGINE_CLANG_TIDY_EXE NAMES "clang-tidy-${_engine_tidy_major}" clang-tidy
    DOC "clang-tidy, for ENGINE_CLANG_TIDY")
  if(NOT ENGINE_CLANG_TIDY_EXE)
    message(FATAL_ERROR "ENGINE_CLANG_TIDY=ON and no clang-tidy-${_engine_tidy_major} or clang-tidy was found")
  endif()
  execute_process(COMMAND "${ENGINE_CLANG_TIDY_EXE}" --version
    OUTPUT_VARIABLE _engine_tidy_version ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
  string(REGEX MATCH "version [0-9.]+" _engine_tidy_version "${_engine_tidy_version}")
  list(LENGTH _engine_tidy_adopted _engine_tidy_count)
  message(STATUS "clang-tidy: ${ENGINE_CLANG_TIDY_EXE} (${_engine_tidy_version}); a finding is an error in ${_engine_tidy_count} adopted module(s)")
  if(NOT _engine_tidy_version MATCHES "^version ${_engine_tidy_major}\\.")
    message(WARNING "clang-tidy is ${_engine_tidy_version} and the compiler is ${CMAKE_CXX_COMPILER_VERSION}: "
      "its findings are not the ones docs/ci/clang-tidy.md counted")
  endif()
endif()

#   engine_clang_tidy_note_module(<module> <module directory>)
#
# Records an adopted module's directory, whatever the switch says. engine_apply_clang_tidy() calls
# it; engine_module() calls it alone for a module with no sources, which has no target to tidy and
# whose headers are held to the list through the adopted modules that include them.
function(engine_clang_tidy_note_module module directory)
  get_property(_adopted GLOBAL PROPERTY ENGINE_CLANG_TIDY_ADOPTED)
  if("${module}" IN_LIST _adopted)
    get_property(_dirs GLOBAL PROPERTY ENGINE_CLANG_TIDY_ADOPTED_DIRS)
    if(NOT "${directory}" IN_LIST _dirs)
      set_property(GLOBAL APPEND PROPERTY ENGINE_CLANG_TIDY_ADOPTED_DIRS "${directory}")
    endif()
  endif()
endfunction()

function(_engine_clang_tidy_regex_quote text out)
  string(REGEX REPLACE "([][+.*()^$?|{}\\\\])" "\\\\\\1" _quoted "${text}")
  set(${out} "${_quoted}" PARENT_SCOPE)
endfunction()

#   engine_apply_clang_tidy(<target> <module> <module directory>)
#
# Called by engine_module() and engine_app() for each target that has sources: with the switch on,
# sets the target's CXX_CLANG_TIDY as the head of this file says.
function(engine_apply_clang_tidy target module directory)
  engine_clang_tidy_note_module("${module}" "${directory}")
  if(NOT ENGINE_CLANG_TIDY)
    return()
  endif()
  get_property(_adopted GLOBAL PROPERTY ENGINE_CLANG_TIDY_ADOPTED)
  set(_command "${ENGINE_CLANG_TIDY_EXE}" "--config-file=${ENGINE_CLANG_TIDY_CONFIG}" --quiet)
  if("${module}" IN_LIST _adopted)
    get_property(_dirs GLOBAL PROPERTY ENGINE_CLANG_TIDY_ADOPTED_DIRS)
    set(_quoted_dirs "")
    foreach(_dir IN LISTS _dirs)
      _engine_clang_tidy_regex_quote("${_dir}" _quoted)
      list(APPEND _quoted_dirs "${_quoted}")
    endforeach()
    string(JOIN "|" _alternatives ${_quoted_dirs})
    list(APPEND _command "--header-filter=^(${_alternatives})/" "--warnings-as-errors=*")
  else()
    _engine_clang_tidy_regex_quote("${CMAKE_SOURCE_DIR}" _quoted)
    list(APPEND _command "--header-filter=^${_quoted}/(core|foundation|domain|systems|apps|game)/")
  endif()
  set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "${_command}")
  # Generated code is not the tree's to mend: schemac's output is compiled as a module's source.
  get_target_property(_sources ${target} SOURCES)
  foreach(_source IN LISTS _sources)
    get_filename_component(_absolute "${_source}" ABSOLUTE)
    string(FIND "${_absolute}" "${CMAKE_BINARY_DIR}/" _at)
    if(_at EQUAL 0)
      set_source_files_properties("${_source}" PROPERTIES SKIP_LINTING ON)
    endif()
  endforeach()
endfunction()

#   engine_clang_tidy_finalize(): every module the list names was declared, or belongs to a
#   capability this configuration has switched off (ENGINE_MINIMAL must still configure).
function(engine_clang_tidy_finalize)
  get_property(_adopted GLOBAL PROPERTY ENGINE_CLANG_TIDY_ADOPTED)
  get_property(_declared GLOBAL PROPERTY ENGINE_MODULES)
  get_property(_disabled GLOBAL PROPERTY ENGINE_DISABLED_MODULES)
  foreach(_module IN LISTS _adopted)
    if(NOT "${_module}" IN_LIST _declared AND NOT "${_module}" IN_LIST _disabled)
      message(FATAL_ERROR "${ENGINE_CLANG_TIDY_LIST}: '${_module}' is no module engine_module() or engine_app() "
        "declares; take the line out, or name the module as its CMakeLists.txt does (docs/ci/clang-tidy.md, \"The adoption list\")")
    endif()
  endforeach()
endfunction()
