# build.module_rules: what a module's declaration is held to at configure time, over small projects
# configured by this build's cmake (roadmap F35; cmake/EngineTesting.cmake registers it).
#
#   cmake -DWORK=<directory> -DGENERATOR=<generator> -DMAKE_PROGRAM=<file>
#         -P cmake/CheckModuleRules.cmake
#
# Two rules of cmake/EngineModule.cmake: the capability graph (engine_capability_requires), whose
# names are one name in any case as their switches are, and the reading behind CONFIG_INVARIANT
# (_engine_check_config_invariant), which knows a CMake command in any case as CMake does. Each
# project is a CMakeLists.txt of no language under WORK that includes EngineModule.cmake, so a rule
# is seen as a configure sees it: the exit code and the sentence. The projects are configured with
# the tree's own generator and build program, never the default of the machine, which may have
# neither `make` nor what else CMake would pick; they need no compiler.

cmake_minimum_required(VERSION 3.28)

foreach(_required IN ITEMS WORK GENERATOR MAKE_PROGRAM)
  if(NOT ${_required})
    message(FATAL_ERROR "build.module_rules: -D${_required}=... is required")
  endif()
endforeach()
file(TO_CMAKE_PATH "${WORK}" WORK)
string(RANDOM LENGTH 12 ALPHABET "0123456789abcdef" _id)
set(_dir "${WORK}/module-rules-${_id}")
set(_failures 0)
set(_projects 0)

# Configures `body` and holds the answer: `verdict` is OK or REFUSED, and every string after `says`
# is in what cmake printed, its line wraps taken out. ARGN is `says <text>... [args <argument>...]`.
function(_expect what verdict body)
  cmake_parse_arguments(PARSE_ARGV 3 E "" "" "says;args")
  math(EXPR _projects "${_projects} + 1")
  set(_projects "${_projects}" PARENT_SCOPE)
  set(_src "${_dir}/${_projects}")
  file(WRITE "${_src}/CMakeLists.txt"
    "cmake_minimum_required(VERSION 3.28)\nproject(module_rules NONE)\n"
    "include(\"${CMAKE_CURRENT_FUNCTION_LIST_DIR}/EngineModule.cmake\")\n${body}")
  execute_process(COMMAND "${CMAKE_COMMAND}" -G "${GENERATOR}" "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}"
      -S "${_src}" -B "${_src}/build" ${E_args}
    RESULT_VARIABLE _code OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
  string(REGEX REPLACE "[ \t\r\n]+" " " _text "${_err} ${_out}")
  set(_ok TRUE)
  if((_code EQUAL 0 AND NOT verdict STREQUAL "OK") OR
     (NOT _code EQUAL 0 AND NOT verdict STREQUAL "REFUSED"))
    set(_ok FALSE)
  endif()
  foreach(_say IN LISTS E_says)
    string(FIND "${_text}" "${_say}" _at)
    if(_at EQUAL -1)
      set(_ok FALSE)
    endif()
  endforeach()
  if(_ok)
    message(STATUS "  ok   ${what}")
  else()
    message(STATUS "  FAIL ${what}\n       expected ${verdict} saying: ${E_says}\n       exit ${_code}: ${_text}")
    math(EXPR _failures "${_failures} + 1")
    set(_failures "${_failures}" PARENT_SCOPE)
  endif()
endfunction()

# --- the capability graph --------------------------------------------------------------------------

# `beta`'s switch is declared in upper case, as physics' and nav's are, and its requirement is not.
set(_linked [[
engine_module(NAME alpha LAYER domain OPTIONAL)
engine_capability_requires(beta alpha)
engine_module(NAME beta LAYER domain OPTIONAL CAPABILITY BETA DEPS alpha)
]])
_expect("a capability declared in the other case than its requirement is switched off with it" OK
  "${_linked}" says "beta [domain] skipped (it requires alpha, and ENGINE_WITH_ALPHA=OFF)"
  args -DENGINE_WITH_ALPHA=OFF)
_expect("and with everything on, its declared edge is found" OK "${_linked}"
  says "beta [domain] (capability BETA) deps: alpha")
# With no link to stop the configure, the requirement was dropped without a word.
_expect("a requirement no link repeats is kept too" OK [[
engine_module(NAME alpha LAYER domain OPTIONAL)
engine_capability_requires(BETA alpha)
engine_module(NAME beta LAYER domain OPTIONAL)
]] says "beta [domain] skipped (it requires alpha, and ENGINE_WITH_ALPHA=OFF)"
  args -DENGINE_WITH_ALPHA=OFF)
set(_chain [[
engine_module(NAME alpha LAYER domain OPTIONAL)
engine_capability_requires(beta alpha)
engine_module(NAME beta LAYER domain OPTIONAL CAPABILITY BETA)
engine_capability_requires(gamma BETA)
engine_module(NAME gamma LAYER domain OPTIONAL DEPS alpha)
]])
_expect("a requirement is followed through one spelled in the other case" OK "${_chain}"
  says "gamma [domain] skipped (it requires BETA, and it requires alpha, and ENGINE_WITH_ALPHA=OFF)"
  args -DENGINE_WITH_ALPHA=OFF)
_expect("and so is a dependency on what it leads to" OK "${_chain}"
  says "gamma [domain] (capability gamma) deps: alpha")
_expect("a cycle is one however its names are spelled" REFUSED [[
engine_capability_requires(alpha BETA)
engine_capability_requires(beta ALPHA)
engine_module(NAME alpha LAYER domain OPTIONAL)
]] says "requires itself through")
_expect("an edge nobody declared is refused as before" REFUSED [[
engine_module(NAME alpha LAYER domain OPTIONAL)
engine_module(NAME beta LAYER domain OPTIONAL CAPABILITY BETA DEPS alpha)
]] says "the BETA capability depends on 'alpha'" "without declaring it")

# --- CONFIG_INVARIANT's reading of the module's CMakeLists.txt -------------------------------------

set(_inside "is inside a capability conditional and is not about the module's tests")
_expect("a capability conditional round something that is not a test is refused" REFUSED [[
if(TARGET engine::alpha)
  add_custom_target(extra)
endif()
_engine_check_config_invariant(probe)
]] says "${_inside}")
_expect("the same behind IF( is refused" REFUSED [[
IF(TARGET engine::alpha)
  add_custom_target(extra)
ENDIF()
_engine_check_config_invariant(probe)
]] says "${_inside}")
_expect("and behind If (" REFUSED [[
If (TARGET engine::alpha)
  add_custom_target(extra)
EndIf ()
_engine_check_config_invariant(probe)
]] says "${_inside}")
_expect("and in an elseif( of a plain conditional" REFUSED [[
if(PROBE)
  set(_a 1)
elseif(TARGET engine::alpha)
  add_custom_target(extra)
endif()
_engine_check_config_invariant(probe)
]] says "${_inside}")
_expect("and in an ELSEIF( of one" REFUSED [[
if(PROBE)
  set(_a 1)
ELSEIF(TARGET engine::alpha)
  add_custom_target(extra)
endif()
_engine_check_config_invariant(probe)
]] says "${_inside}")
_expect("and in the ELSE( of one round tests" REFUSED [[
IF(TARGET engine::alpha)
  list(APPEND _probe_tests tests/alpha_tests.cpp)
ELSE()
  add_custom_target(extra)
ENDIF()
_engine_check_config_invariant(probe)
]] says "${_inside}")
_expect("a conditional in upper case round the tests is accepted, flow control and all" OK [[
IF(ENGINE_WITH_ALPHA)
  FOREACH(_t IN ITEMS a b)
    list(APPEND _probe_tests tests/${_t}_tests.cpp)
  ENDFOREACH()
ENDIF()
_engine_check_config_invariant(probe)
]])
_expect("an ENDIF( closes the if( before it" OK [[
if(TARGET engine::alpha)
  list(APPEND _probe_tests tests/alpha_tests.cpp)
ENDIF()
add_custom_target(always)
_engine_check_config_invariant(probe)
]])

file(REMOVE_RECURSE "${_dir}")
if(_failures GREATER 0)
  message(FATAL_ERROR "build.module_rules: ${_failures} of ${_projects} cases failed")
endif()
message(STATUS "build.module_rules: ${_projects} cases passed")
