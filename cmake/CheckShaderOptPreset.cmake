# tools.shader_opt_preset: the large-function pass list against the compiler it was read from
# (roadmap F31; docs/experiments/resolve-cold-compile.md, "Where slangc's memory goes";
# cmake/EngineShaders.cmake, ENGINE_SHADER_OPT_LARGE_FUNCTION).
#
#   cmake -DWORK=<directory> -DSLANGC=<slangc> -DSOURCE=<file.slang> -DPASSES=<a|b|...>
#         -P cmake/CheckShaderOptPreset.cmake
#
# The material resolve's modules compile with `-O0` and an explicit list of spirv-opt passes: Slang's
# HIGH preset, the one `-O2` runs, with its two RedundancyElimination passes made block-local. Nothing
# in the build compares that list with the preset, and a Slang release that changed the preset would
# compile the list without a word, a different optimizer from the one measured. So this compiles one
# of those sources twice with the build's own slangc and flags: once at `-O2`, once at `-O0` with the
# list as given (`|`-separated) and its block-local passes made global again. The two must be the
# same bytes. When they are not, the preset moved: re-read it in the release's source and update the
# list (and ENGINE_SHADER_OPT_LARGE_FUNCTION_SLANG) together.

cmake_minimum_required(VERSION 3.28)

foreach(_required IN ITEMS WORK SLANGC SOURCE PASSES)
  if(NOT ${_required})
    message(FATAL_ERROR "tools.shader_opt_preset: -D${_required}=... is required")
  endif()
endforeach()

string(REPLACE "|" ";" _large "${PASSES}")
set(_high "")
set(_local 0)
foreach(_pass IN LISTS _large)
  if(_pass STREQUAL "--local-redundancy-elimination")
    list(APPEND _high --redundancy-elimination)
    math(EXPR _local "${_local} + 1")
  else()
    list(APPEND _high "${_pass}")
  endif()
endforeach()
list(LENGTH _high _count)
if(NOT _local EQUAL 2)
  message(FATAL_ERROR "tools.shader_opt_preset: the list has ${_local} block-local redundancy-elimination passes; the large-function preset makes exactly HIGH's two local")
endif()

file(TO_CMAKE_PATH "${WORK}" WORK)
string(RANDOM LENGTH 12 ALPHABET "0123456789abcdef" _id)
set(_dir "${WORK}/shader-opt-preset-${_id}")
file(MAKE_DIRECTORY "${_dir}")

# The build's own arguments (engine_shaders()), but for the optimizer's.
set(_common -target spirv -profile spirv_1_6 -emit-spirv-directly -fvk-use-entrypoint-name)
execute_process(
  COMMAND "${SLANGC}" "${SOURCE}" ${_common} -O2 -warnings-disable 41012 -o "${_dir}/o2.spv"
  RESULT_VARIABLE _o2_status OUTPUT_VARIABLE _o2_out ERROR_VARIABLE _o2_out)
execute_process(
  COMMAND "${SLANGC}" "${SOURCE}" ${_common} -O0 -Xspirv-opt... ${_high} -X. -warnings-disable 41012
          -o "${_dir}/list.spv"
  RESULT_VARIABLE _list_status OUTPUT_VARIABLE _list_out ERROR_VARIABLE _list_out)
if(NOT _o2_status EQUAL 0 OR NOT _list_status EQUAL 0)
  message(FATAL_ERROR "tools.shader_opt_preset: a compile failed (-O2: ${_o2_status}, the list: ${_list_status})\n${_o2_out}\n${_list_out}")
endif()

file(SIZE "${_dir}/o2.spv" _o2_size)
file(SIZE "${_dir}/list.spv" _list_size)
file(SHA256 "${_dir}/o2.spv" _o2_hash)
file(SHA256 "${_dir}/list.spv" _list_hash)
get_filename_component(_name "${SOURCE}" NAME)
if(NOT _o2_hash STREQUAL _list_hash)
  message(FATAL_ERROR "tools.shader_opt_preset: ${_name} at -O2 is ${_o2_size} bytes (${_o2_hash}); at -O0 with "
    "the ${_count} passes of ENGINE_SHADER_OPT_LARGE_FUNCTION, both redundancy eliminations global, it is "
    "${_list_size} bytes (${_list_hash}). The list is no longer this slangc's HIGH preset: re-read "
    "glslang_optimizeSPIRV in the release's source/slang-glslang/slang-glslang.cpp and update the list and "
    "ENGINE_SHADER_OPT_LARGE_FUNCTION_SLANG together (cmake/EngineShaders.cmake). Kept: ${_dir}")
endif()
file(REMOVE_RECURSE "${_dir}")
message(STATUS "  ok   ${_name}: -O2 and -O0 with the ${_count} passes (both redundancy eliminations global) write the same ${_o2_size} bytes")
