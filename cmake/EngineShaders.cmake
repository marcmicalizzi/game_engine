# Shader compilation (ADR-0008): Slang prebuilt compiler fetched per host platform, `.slang`
# files compiled to SPIR-V at build time, and the bytes embedded in generated headers so tests
# and tools need no file lookup. Runtime loading through the VFS and a hash-keyed cache arrive
# with the renderer's shader library.
#
#   engine_shaders(NAME <name> SOURCES <file.slang>... [LARGE_FUNCTION_SOURCES <file.slang>...]
#                  [PROFILE spirv_1_6] [FLAGS ...] [DEPENDS <included.slang>...])
#
# Each source's `#include "..."` graph is walked at configure time and every file it reaches is
# added to that source's build dependencies, so editing a shared header (brdf.slang,
# scene.slang) rebuilds exactly the shaders that include it and nothing else. Reading a dozen
# small files costs nothing at configure time, and the scan is not registered as a configure
# dependency on purpose: re-running CMake on every shader save would cost far more than it
# saves, and while iterating on a shader it is gfx::ShaderLibrary's hot reload that recompiles,
# not the build. The consequence is that *adding or removing* an `#include` line needs a
# reconfigure to be seen; DEPENDS is the escape hatch for a file the scan cannot resolve (a
# generated header, or one reached through a macro) and stays supported.
#
# Produces the static library engine_shaders_<name> whose include directory holds <stem>.spv.h for
# every source, each declaring
#   namespace engine::shaders { inline constexpr std::size_t k_<stem>_spirv_size = <n>;
#                               alignas(4) extern const unsigned char k_<stem>_spirv[<n>]; }
# aligned for VkShaderModuleCreateInfo, and whose sources are one <stem>.spv.cpp a module defining
# the bytes (cmake/EmbedFile.cmake; roadmap F39: the bytes in the header cost the source that included
# the resolve's sixteen 18.5 GB of a compiler's commit). Every entry point in a file is compiled; entry point
# names are preserved in the SPIR-V.

include(FetchContent)

option(ENGINE_SHADERS "Fetch the Slang compiler and build shaders" ON)
set(ENGINE_SLANG_VERSION "2026.17.1" CACHE STRING "Slang release to fetch")

# The optimizer a compile runs (roadmap F31; docs/experiments/resolve-cold-compile.md, "Where
# slangc's memory goes"). `-O2` is Slang's own HIGH preset of spirv-opt passes, which every shader
# compiles with but the large-function sources. The large-function preset is the
# same 46 passes in the same order, given to spirv-opt as flags after `-O0` (which then runs exactly
# them: -O0 plus the HIGH list as flags writes -O2's bytes, checked on 2026-11-29), with one change.
# A source takes it by being listed under LARGE_FUNCTION_SOURCES instead of SOURCES. The change:
# its two RedundancyElimination passes are LocalRedundancyElimination. The global pass numbers values
# across the whole dominator tree and copies its table at every node, and on a module that slangc
# inlines into one function of 300,000 instructions (the material resolve's) that copy is the
# compile's peak: 29,982 MiB for the largest variant, 2,383 MiB with the local pass.
#
# Where the list comes from: Slang's HIGH preset, `glslang_optimizeSPIRV` in
# source/slang-glslang/slang-glslang.cpp (Slang is Apache-2.0 WITH LLVM-exception,
# third_party/LICENSES.md), read on Slang's master branch and confirmed against the release named in
# ENGINE_SHADER_OPT_LARGE_FUNCTION_SLANG by bytes: -O0 plus the list with both passes global writes
# -O2's SPIR-V. So the list belongs to that release, and nothing else would say when it stops being
# -O2 minus one change: the configure stops below on any other ENGINE_SLANG_VERSION, and
# tools.shader_opt_preset (cmake/CheckShaderOptPreset.cmake) compiles one large-function source both
# ways with this build's slangc and fails when the bytes differ. On a release change, re-read the
# preset in that release's source, keep Slang's order, update the list and the release together.
set(ENGINE_SHADER_OPT_LARGE_FUNCTION_SLANG "2026.17.1")
set(ENGINE_SHADER_OPT_LARGE_FUNCTION
  --wrap-opkill --eliminate-dead-branches --merge-return --inline-entry-points-exhaustive
  --eliminate-dead-functions --eliminate-dead-code-aggressive --private-to-local
  --eliminate-local-single-block --eliminate-local-single-store --eliminate-dead-code-aggressive
  --scalar-replacement=100 --convert-local-access-chains --eliminate-local-single-block
  --eliminate-local-single-store --eliminate-dead-code-aggressive --compact-ids
  --eliminate-local-multi-store --eliminate-dead-code-aggressive --ccp --eliminate-dead-code-aggressive
  --loop-unroll --eliminate-dead-branches
  --local-redundancy-elimination   # HIGH: --redundancy-elimination
  --combine-access-chains --simplify-instructions --scalar-replacement=100
  --convert-local-access-chains --eliminate-local-single-block --eliminate-local-single-store
  --eliminate-dead-code-aggressive --ssa-rewrite --eliminate-dead-code-aggressive --vector-dce
  --eliminate-dead-inserts --eliminate-dead-branches --simplify-instructions --if-conversion
  --copy-propagate-arrays --reduce-load-size --eliminate-dead-code-aggressive --merge-blocks
  --local-redundancy-elimination   # HIGH: --redundancy-elimination
  --eliminate-dead-branches --merge-blocks --simplify-instructions --compact-ids)
# Before the fetch, so a release change stops here and not after a download.
if(ENGINE_SHADERS AND NOT ENGINE_SLANG_VERSION STREQUAL ENGINE_SHADER_OPT_LARGE_FUNCTION_SLANG)
  message(FATAL_ERROR "engine shaders: ENGINE_SLANG_VERSION is ${ENGINE_SLANG_VERSION}, but "
    "ENGINE_SHADER_OPT_LARGE_FUNCTION was read from Slang ${ENGINE_SHADER_OPT_LARGE_FUNCTION_SLANG}'s "
    "HIGH preset. Re-read the preset in the new release's source/slang-glslang/slang-glslang.cpp "
    "(glslang_optimizeSPIRV), keep its order with the two redundancy-elimination passes made local, "
    "update the list and ENGINE_SHADER_OPT_LARGE_FUNCTION_SLANG together in cmake/EngineShaders.cmake, "
    "and run tools.shader_opt_preset (docs/experiments/resolve-cold-compile.md, \"Where slangc's memory goes\").")
endif()

if(ENGINE_SHADERS)
  if(WIN32)
    set(_slang_archive "slang-${ENGINE_SLANG_VERSION}-windows-x86_64.zip")
    set(_slangc_name "slangc.exe")
  else()
    set(_slang_archive "slang-${ENGINE_SLANG_VERSION}-linux-x86_64.tar.gz")
    set(_slangc_name "slangc")
  endif()
  FetchContent_Declare(slang
    URL "https://github.com/shader-slang/slang/releases/download/v${ENGINE_SLANG_VERSION}/${_slang_archive}")
  FetchContent_MakeAvailable(slang)
  find_program(ENGINE_SLANGC NAMES ${_slangc_name}
    PATHS "${slang_SOURCE_DIR}/bin" NO_DEFAULT_PATH REQUIRED)
  message(STATUS "engine: slangc ${ENGINE_SLANG_VERSION} at ${ENGINE_SLANGC}")
endif()

# The shader compile cache (roadmap T76; docs/ci/what-to-run.md, "The shader cache";
# tools/shader_meter/src/shader_cache.h). Empty is off, which is the build as it always was. A
# directory is the machine's store: every engine_shaders() compile goes through tools/shader_meter
# with it, a compile some checkout already made is copied from it, and any other runs and is stored.
# tools/dev.ps1 configure sets it in an agent's worktree and the gate's (and anywhere with
# ENGINE_SHADER_CACHE=1), tools/linux-build.ps1 in every container; ENGINE_SHADER_CACHE=0 in the
# environment of a build turns it off for that build without a configure.
set(ENGINE_SHADER_CACHE_DIR "" CACHE PATH
  "The machine-wide shader compile cache's store (empty: no cache)")

# What the compiler is, for the cache's key: a SHA-256 over the release's version and every file of
# its bin and lib directories (slangc, the compiler library it loads, glslang, the LLVM backend), so
# a different release or a patched DLL is a different key and never a wrong hit. Hashed at every
# configure (about 120 MB, a fraction of a second); the package changes only at a configure.
function(_engine_slang_identity out_var)
  get_filename_component(_bin "${ENGINE_SLANGC}" DIRECTORY)
  get_filename_component(_package "${_bin}" DIRECTORY)
  file(GLOB _files LIST_DIRECTORIES false "${_bin}/*" "${_package}/lib/*")
  list(SORT _files)
  set(_text "slang ${ENGINE_SLANG_VERSION}\n")
  foreach(_file IN LISTS _files)
    file(SHA256 "${_file}" _hash)
    get_filename_component(_name "${_file}" NAME)
    string(APPEND _text "${_name} ${_hash}\n")
  endforeach()
  string(SHA256 _id "${_text}")
  set(${out_var} "${_id}" PARENT_SCOPE)
endfunction()

if(ENGINE_SHADERS AND ENGINE_SHADER_CACHE_DIR)
  _engine_slang_identity(ENGINE_SLANG_IDENTITY)
  string(SUBSTRING "${ENGINE_SLANG_IDENTITY}" 0 12 _short)
  message(STATUS "engine shaders: compile cache at ${ENGINE_SHADER_CACHE_DIR} (slangc ${_short})")
elseif(ENGINE_SHADERS)
  message(STATUS "engine shaders: compile cache off (ENGINE_SHADER_CACHE_DIR is empty)")
endif()

# The heavy compiles share a pool (roadmap T118; docs/ci/what-to-run.md, "Heavy shaders share a
# pool"; cmake/EngineShaderCosts.cmake has the line, the share and why). A shader is heavy when
# cmake/shader-costs.txt gives it a peak at or above ENGINE_SHADER_HEAVY_MB; its slangc compile is
# given the Ninja job pool `engine_shader_heavy`, so no more than ENGINE_SHADER_HEAVY_JOBS of them
# run at once while every light shader and every C++ step runs as parallel as the build's jobs
# allow. Every compile runs under tools/shader_meter, which writes its peak memory and seconds
# beside the SPIR-V (`<stem>.cost`), and build.shader_pool (cmake/CheckShaderCosts.cmake) holds the
# table against those measurements and the pool against build.ninja, so a shader that grows past
# the line fails a test instead of joining the next build's peak unannounced. A generator with no
# pools (anything but Ninja) ignores JOB_POOL and configures as before.
include("${CMAKE_CURRENT_LIST_DIR}/EngineShaderCosts.cmake")
# The embedded SPIR-V's two lines (roadmap F39; docs/ci/what-to-run.md, "Embedded SPIR-V: a module a
# translation unit"): a module's header declares and holds no byte, so it stays under the header
# size whatever the module, and a module's own translation unit, the only one that holds its bytes,
# compiles under the ceiling, as the meter measures it.
set(ENGINE_SHADER_EMBED_HEADER_BYTES 1024)
set(ENGINE_SHADER_EMBED_CEILING_MB 1024)
set(ENGINE_SHADER_HEAVY_JOBS "auto" CACHE STRING
  "How many heavy shader compiles run at once: `auto` (as many of the largest as fit in a third of this machine's physical memory, at least one) or a whole number")
set(_engine_shader_cost_file "${CMAKE_SOURCE_DIR}/cmake/shader-costs.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_engine_shader_cost_file}")
engine_read_shader_costs("${_engine_shader_cost_file}")

# The quoted #include directives of one file, resolved against the including file's own
# directory first (which is how slangc resolves them) and then against the top-level source's
# directory. Angle-bracket includes are the compiler's own and are not tracked; a directive that
# resolves to nothing is left to slangc to complain about.
function(_engine_scan_shader_includes source root out_var)
  set(_found "")
  if(EXISTS "${source}")
    get_filename_component(_dir "${source}" DIRECTORY)
    file(STRINGS "${source}" _lines REGEX "^[ \t]*#[ \t]*include[ \t]*\"")
    foreach(_line IN LISTS _lines)
      string(REGEX REPLACE "^[ \t]*#[ \t]*include[ \t]*\"([^\"]+)\".*$" "\\1" _rel "${_line}")
      if(NOT "${_rel}" STREQUAL "${_line}")
        set(_candidate "${_dir}/${_rel}")
        if(NOT EXISTS "${_candidate}")
          set(_candidate "${root}/${_rel}")
        endif()
        if(EXISTS "${_candidate}")
          get_filename_component(_abs "${_candidate}" ABSOLUTE)
          list(APPEND _found "${_abs}")
        endif()
      endif()
    endforeach()
  endif()
  set(${out_var} "${_found}" PARENT_SCOPE)
endfunction()

# Every file `source` reaches through those directives, transitively. A file is visited once, so
# a cycle terminates; sixty-four files is a shader's include graph several times over and the
# guard is there so a configure can never hang on one.
function(_engine_shader_include_tree source out_var)
  get_filename_component(_root "${source}" DIRECTORY)
  set(_pending "${source}")
  set(_seen "${source}")
  set(_result "")
  set(_guard 0)
  while(_pending)
    list(POP_FRONT _pending _current)
    _engine_scan_shader_includes("${_current}" "${_root}" _includes)
    foreach(_inc IN LISTS _includes)
      if(NOT "${_inc}" IN_LIST _seen)
        list(APPEND _seen "${_inc}")
        list(APPEND _result "${_inc}")
        list(APPEND _pending "${_inc}")
      endif()
    endforeach()
    math(EXPR _guard "${_guard} + 1")
    if(_guard GREATER 64)
      break()
    endif()
  endwhile()
  set(${out_var} "${_result}" PARENT_SCOPE)
endfunction()

#   LARGE_FUNCTION_SOURCES <file.slang>...: sources compiled with the large-function optimizer, in
#   the same call and the same output directory as SOURCES. One directory on purpose: a shader moved
#   to a call of its own would leave its old `<stem>.spv.h` in every existing build tree, on the
#   include path ahead of the new one, and that tree would embed the old bytes (seen on 2026-11-29).
function(engine_shaders)
  set(_one NAME PROFILE)
  set(_multi SOURCES LARGE_FUNCTION_SOURCES FLAGS DEPENDS)
  cmake_parse_arguments(SH "" "${_one}" "${_multi}" ${ARGN})
  if(NOT SH_NAME OR (NOT SH_SOURCES AND NOT SH_LARGE_FUNCTION_SOURCES))
    message(FATAL_ERROR "engine_shaders: NAME and SOURCES (or LARGE_FUNCTION_SOURCES) are required")
  endif()
  if(NOT SH_PROFILE)
    set(SH_PROFILE spirv_1_6)
  endif()
  set(_large_abs "")
  foreach(_src IN LISTS SH_LARGE_FUNCTION_SOURCES)
    get_filename_component(_abs "${_src}" ABSOLUTE)
    list(APPEND _large_abs "${_abs}")
    set_property(GLOBAL APPEND PROPERTY ENGINE_SHADER_LARGE_FUNCTION_SOURCES "${_abs}")
  endforeach()
  list(APPEND SH_SOURCES ${SH_LARGE_FUNCTION_SOURCES})
  set(_target engine_shaders_${SH_NAME})
  if(NOT ENGINE_SHADERS)
    add_library(${_target} INTERFACE)
    message(STATUS "engine shaders: ${SH_NAME} skipped (ENGINE_SHADERS is OFF)")
    return()
  endif()

  set(_gen "${CMAKE_CURRENT_BINARY_DIR}/shaders/${SH_NAME}")
  set(_headers "")
  set(_data_sources "")
  set(_included "")
  foreach(_inc IN LISTS SH_DEPENDS)
    get_filename_component(_inc_abs "${_inc}" ABSOLUTE)
    list(APPEND _included "${_inc_abs}")
  endforeach()
  foreach(_src IN LISTS SH_SOURCES)
    get_filename_component(_abs "${_src}" ABSOLUTE)
    get_filename_component(_stem "${_src}" NAME_WE)
    set(_spv "${_gen}/${_stem}.spv")
    set(_header "${_gen}/include/shaders/${_stem}.spv.h")
    _engine_shader_include_tree("${_abs}" _scanned)
    if("${_abs}" IN_LIST _large_abs)
      set(_opt -O0 -Xspirv-opt... ${ENGINE_SHADER_OPT_LARGE_FUNCTION} -X.)
    else()
      set(_opt -O2)
    endif()
    # The meter's measurement is an output beside the SPIR-V, so a build that lost it compiles
    # the shader again rather than leave the check without its number.
    set(_cost "${_gen}/${_stem}.cost")
    engine_shader_is_heavy("${_stem}" _heavy)
    set(_pool "")
    if(_heavy)
      set(_pool JOB_POOL ${ENGINE_SHADER_HEAVY_POOL})
    endif()
    file(RELATIVE_PATH _spv_rel "${CMAKE_BINARY_DIR}" "${_spv}")
    set_property(GLOBAL APPEND PROPERTY ENGINE_SHADER_POOL_ENTRIES
      "${_stem}|${_heavy}|${_spv_rel}|${_cost}")
    # With the cache on, the meter is told the store, the compiler's identity and which arguments
    # are the source and the output; the compile's own arguments are the same either way, so a
    # SPIR-V served from the store is the one this command makes without it.
    set(_cache_args "")
    if(ENGINE_SHADER_CACHE_DIR)
      set(_cache_args --cache "${ENGINE_SHADER_CACHE_DIR}" --compiler "${ENGINE_SLANG_IDENTITY}"
                      --source "${_abs}" --output "${_spv}")
    endif()
    add_custom_command(
      OUTPUT "${_spv}" "${_cost}"
      COMMAND engine_shader_meter ${_cache_args} "${_cost}" "${ENGINE_SLANGC}" "${_abs}"
              -target spirv -profile ${SH_PROFILE} -emit-spirv-directly
              -fvk-use-entrypoint-name ${_opt} -warnings-disable 41012 ${SH_FLAGS}
              -o "${_spv}"
      DEPENDS "${_abs}" ${_included} ${_scanned}
      ${_pool}
      COMMENT "slangc: ${_src}"
      VERBATIM)
    # The header declares, the source defines (roadmap F39): no translation unit but the module's own
    # holds its bytes.
    set(_data "${_gen}/src/${_stem}.spv.cpp")
    add_custom_command(
      OUTPUT "${_header}" "${_data}"
      COMMAND "${CMAKE_COMMAND}"
              "-DINPUT=${_spv}" "-DOUTPUT=${_header}" "-DSOURCE=${_data}"
              "-DINCLUDE=shaders/${_stem}.spv.h" "-DSYMBOL=k_${_stem}_spirv"
              -P "${CMAKE_SOURCE_DIR}/cmake/EmbedFile.cmake"
      DEPENDS "${_spv}" "${CMAKE_SOURCE_DIR}/cmake/EmbedFile.cmake"
      COMMENT "embed: ${_stem}.spv"
      VERBATIM)
    list(APPEND _headers "${_header}")
    list(APPEND _data_sources "${_data}")
    set_property(GLOBAL APPEND PROPERTY ENGINE_SHADER_EMBED_ENTRIES
      "${_stem}|${_header}|${_data}|${_target}")
    # Manifest entry for the runtime shader library (gfx::ShaderLibrary): where the source and
    # the SPIR-V live and how slangc was invoked, so a running app can recompile on edit.
    set(_args "\"-target\", \"spirv\", \"-profile\", \"${SH_PROFILE}\", \"-emit-spirv-directly\", \"-fvk-use-entrypoint-name\"")
    foreach(_flag IN LISTS _opt)
      string(APPEND _args ", \"${_flag}\"")
    endforeach()
    string(APPEND _args ", \"-warnings-disable\", \"41012\"")
    foreach(_flag IN LISTS SH_FLAGS)
      string(APPEND _args ", \"${_flag}\"")
    endforeach()
    set_property(GLOBAL APPEND PROPERTY ENGINE_SHADER_MANIFEST_ENTRIES
      "{\"name\": \"${_stem}\", \"source\": \"${_abs}\", \"spirv\": \"${_spv}\", \"args\": [${_args}]}")
  endforeach()
  add_custom_target(${_target}_build DEPENDS ${_headers} ${_data_sources})
  # The modules' bytes: a static library of one translation unit a module, so a binary links only the
  # modules it names, and every one is compiled through the meter as its launcher, which writes the
  # compile's peak beside the source for build.shader_pool (`<stem>.spv.cpp.cost`; roadmap F39). No
  # compiler cache in front: the meter would measure the cache's process, and a module's compile is
  # a second or two.
  add_library(${_target} STATIC ${_data_sources} ${_headers})
  add_dependencies(${_target} ${_target}_build engine_shader_meter)
  set_property(GLOBAL APPEND PROPERTY ENGINE_SHADER_BUILD_TARGETS ${_target}_build)
  target_include_directories(${_target} PUBLIC "${_gen}/include")
  engine_apply_warnings(${_target})
  if(NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # One literal a module, longer than the 65,536 characters C++ promises (EmbedFile.cmake). Clang
    # alone reports it under -Wpedantic; GCC does not diagnose an overlength string in C++, so it
    # keeps every warning it has.
    target_compile_options(${_target} PRIVATE -Wno-overlength-strings)
  endif()
  set_target_properties(${_target} PROPERTIES
    UNITY_BUILD OFF
    CXX_COMPILER_LAUNCHER "$<TARGET_FILE:engine_shader_meter>;--beside-source;.cost")
  message(STATUS "engine shaders: ${SH_NAME} (${SH_PROFILE})")
endfunction()

# Writes build/<preset>/shaders/manifest.json listing every shader declared with
# engine_shaders(): name, source, SPIR-V output, slangc arguments, and the compiler path.
# gfx::ShaderLibrary::load_manifest() reads it to load shaders from files and to recompile
# them when their sources change while an app runs.
function(engine_write_shader_manifest)
  # Every shader of the build as one target, so a build can compile them before anything else and
  # keep the C++ jobs away from the heavy compiles (tools/remote-build.ps1; roadmap F31). Declared
  # before the early return, so a build with no shaders has it too, empty.
  add_custom_target(engine_shaders_all)
  if(NOT ENGINE_SHADERS)
    return()
  endif()
  get_property(_entries GLOBAL PROPERTY ENGINE_SHADER_MANIFEST_ENTRIES)
  string(JOIN ",\n    " _joined ${_entries})
  file(WRITE "${CMAKE_BINARY_DIR}/shaders/manifest.json"
    "{\n  \"slangc\": \"${ENGINE_SLANGC}\",\n  \"shaders\": [\n    ${_joined}\n  ]\n}\n")
  list(LENGTH _entries _count)
  message(STATUS "engine shaders: manifest with ${_count} shaders at ${CMAKE_BINARY_DIR}/shaders/manifest.json")
  get_property(_build_targets GLOBAL PROPERTY ENGINE_SHADER_BUILD_TARGETS)
  if(_build_targets)
    add_dependencies(engine_shaders_all ${_build_targets})
  endif()
  _engine_shader_pool_finalize()
endfunction()

# The pool's half of the manifest, when every engine_shaders() call has been made: the table's rows
# checked against the tree's sources, the depth settled, the pool declared, and the list of every
# compile with its class written to build/<preset>/shaders/pool.txt for build.shader_pool.
function(_engine_shader_pool_finalize)
  # A row is known when a .slang source of that name exists anywhere in the tree's layers, not
  # only among this configuration's shaders: a capability switched off (ENGINE_MINIMAL) drops its
  # shaders from the build but its row is still right for the builds that carry it.
  set(_known "")
  foreach(_layer IN ITEMS core foundation domain systems apps game tools)
    file(GLOB_RECURSE _sources LIST_DIRECTORIES false "${CMAKE_SOURCE_DIR}/${_layer}/*.slang")
    foreach(_source IN LISTS _sources)
      get_filename_component(_stem "${_source}" NAME_WE)
      list(APPEND _known "${_stem}")
    endforeach()
  endforeach()
  engine_check_shader_cost_names("${_engine_shader_cost_file}" ${_known})

  get_property(_pool_entries GLOBAL PROPERTY ENGINE_SHADER_POOL_ENTRIES)
  set(_heavy_peaks "")
  set(_heavy_names "")
  foreach(_entry IN LISTS _pool_entries)
    string(REPLACE "|" ";" _fields "${_entry}")
    list(GET _fields 0 _stem)
    list(GET _fields 1 _heavy)
    if(_heavy)
      get_property(_mb GLOBAL PROPERTY ENGINE_SHADER_COST_MB:${_stem})
      list(APPEND _heavy_peaks "${_mb}")
      list(APPEND _heavy_names "${_stem}")
    endif()
  endforeach()

  # What is free, not what is installed (EngineShaderCosts.cmake says why); read once, here, so the
  # depth is the configure's and build.shader_pool can hold build.ninja to it.
  cmake_host_system_information(RESULT _physical_mb QUERY TOTAL_PHYSICAL_MEMORY)
  cmake_host_system_information(RESULT _free_mb QUERY AVAILABLE_PHYSICAL_MEMORY)
  if(_free_mb GREATER _physical_mb OR _free_mb LESS 1)
    set(_free_mb "${_physical_mb}")
  endif()
  if(ENGINE_SHADER_HEAVY_JOBS STREQUAL "auto")
    engine_shader_pool_depth("${_free_mb}" _depth ${_heavy_peaks})
    set(_how "auto: a third of ${_free_mb} MiB free of ${_physical_mb}")
  elseif(ENGINE_SHADER_HEAVY_JOBS MATCHES "^[1-9][0-9]*$")
    set(_depth "${ENGINE_SHADER_HEAVY_JOBS}")
    set(_how "ENGINE_SHADER_HEAVY_JOBS")
  else()
    message(FATAL_ERROR "ENGINE_SHADER_HEAVY_JOBS is '${ENGINE_SHADER_HEAVY_JOBS}': `auto` or a whole number of at least 1")
  endif()
  set_property(GLOBAL APPEND PROPERTY JOB_POOLS "${ENGINE_SHADER_HEAVY_POOL}=${_depth}")

  set(_text "line_mb ${ENGINE_SHADER_HEAVY_MB}\nceiling_mb ${ENGINE_SHADER_PEAK_CEILING_MB}\npool ${ENGINE_SHADER_HEAVY_POOL}\ndepth ${_depth}\n")
  foreach(_entry IN LISTS _pool_entries)
    string(APPEND _text "shader ${_entry}\n")
  endforeach()
  file(WRITE "${CMAKE_BINARY_DIR}/shaders/pool.txt" "${_text}")
  # The embedded modules for build.shader_pool's second half (roadmap F39): each header, its data
  # source and the library that holds it, by generator expression, so the check knows a built one.
  get_property(_embed_entries GLOBAL PROPERTY ENGINE_SHADER_EMBED_ENTRIES)
  set(_embed "ceiling_mb ${ENGINE_SHADER_EMBED_CEILING_MB}\nheader_bytes ${ENGINE_SHADER_EMBED_HEADER_BYTES}\n")
  foreach(_entry IN LISTS _embed_entries)
    string(REPLACE "|" ";" _fields "${_entry}")
    list(GET _fields 0 _stem)
    list(GET _fields 1 _header)
    list(GET _fields 2 _data)
    list(GET _fields 3 _embed_target)
    string(APPEND _embed "embed ${_stem}|${_header}|${_data}|$<TARGET_FILE:${_embed_target}>\n")
  endforeach()
  file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/shaders/embed.txt" CONTENT "${_embed}")
  list(LENGTH _heavy_names _heavy_count)
  string(JOIN " " _heavy_shown ${_heavy_names})
  message(STATUS "engine shaders: ${_heavy_count} heavy (at or above ${ENGINE_SHADER_HEAVY_MB} MiB), at most ${_depth} at once (${_how}): ${_heavy_shown}")

  if(ENGINE_BUILD_TESTS)
    add_test(NAME tools.shader_costs
      COMMAND "${CMAKE_COMMAND}" -DSELF_TEST=ON "-DWORK=${CMAKE_BINARY_DIR}/Testing/Temporary"
              "-DMETER=$<TARGET_FILE:engine_shader_meter>"
              -P "${CMAKE_SOURCE_DIR}/cmake/CheckShaderCosts.cmake")
    set_tests_properties(tools.shader_costs PROPERTIES LABELS "tools")
    # The embedded SPIR-V's writer (cmake/EmbedFile.cmake, roadmap F39) read back to bytes over every
    # byte value and the piece boundaries: a byte written wrong or a piece dropped compiles silently.
    if(ENGINE_PWSH)
      add_test(NAME tools.embed_file
        COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
                -File "${CMAKE_SOURCE_DIR}/tools/embed-file.Tests.ps1" -Cmake "${CMAKE_COMMAND}"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
      set_tests_properties(tools.embed_file PROPERTIES LABELS "tools")
      # The reader of the meter's measurements (tools/embed-costs.ps1, roadmap F40), over build trees
      # written in the test: nothing is compiled.
      add_test(NAME tools.embed_costs
        COMMAND "${ENGINE_PWSH}" -NoProfile -ExecutionPolicy Bypass
                -File "${CMAKE_SOURCE_DIR}/tools/embed-costs.Tests.ps1"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
      set_tests_properties(tools.embed_costs PROPERTIES LABELS "tools")
    endif()
    # The shader cache's key, ingredient by ingredient, over two copies of a small shader tree
    # compiled by this build's slangc (cmake/CheckShaderCache.cmake). It never touches the
    # machine's store: it makes one of its own under WORK.
    add_test(NAME tools.shader_cache
      COMMAND "${CMAKE_COMMAND}" "-DWORK=${CMAKE_BINARY_DIR}/Testing/Temporary"
              "-DMETER=$<TARGET_FILE:engine_shader_meter>" "-DSLANGC=${ENGINE_SLANGC}"
              -P "${CMAKE_SOURCE_DIR}/cmake/CheckShaderCache.cmake")
    set_tests_properties(tools.shader_cache PROPERTIES LABELS "tools")
    # The large-function pass list against this build's slangc, by bytes (roadmap F31): the first
    # large-function source compiled at -O2 and at -O0 with the list's two block-local passes made
    # global again must write the same SPIR-V, or the release's HIGH preset is no longer what the
    # list was read from. The first source is the plain resolve, the smallest of them: seconds.
    get_property(_large_sources GLOBAL PROPERTY ENGINE_SHADER_LARGE_FUNCTION_SOURCES)
    if(_large_sources)
      list(GET _large_sources 0 _opt_source)
      string(JOIN "|" _opt_passes ${ENGINE_SHADER_OPT_LARGE_FUNCTION})
      add_test(NAME tools.shader_opt_preset
        COMMAND "${CMAKE_COMMAND}" "-DWORK=${CMAKE_BINARY_DIR}/Testing/Temporary"
                "-DSLANGC=${ENGINE_SLANGC}" "-DSOURCE=${_opt_source}" "-DPASSES=${_opt_passes}"
                -P "${CMAKE_SOURCE_DIR}/cmake/CheckShaderOptPreset.cmake")
      set_tests_properties(tools.shader_opt_preset PROPERTIES LABELS "tools")
    endif()
    if(CMAKE_GENERATOR MATCHES "Ninja")
      add_test(NAME build.shader_pool
        COMMAND "${CMAKE_COMMAND}" "-DBINARY_DIR=${CMAKE_BINARY_DIR}"
                -P "${CMAKE_SOURCE_DIR}/cmake/CheckShaderCosts.cmake")
      set_tests_properties(build.shader_pool PROPERTIES LABELS "build")
      # Handed the build tree: build.ninja and the cost files beside what is built; nothing started
      # (engine_test_starts, cmake/EngineTestReach.cmake, roadmap T279).
      engine_test_starts(build.shader_pool)
    else()
      message(STATUS "engine shaders: build.shader_pool reads build.ninja; not registered for ${CMAKE_GENERATOR}")
    endif()
  endif()
endfunction()
