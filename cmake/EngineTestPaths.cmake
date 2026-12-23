# A path a test is compiled with goes to the sources that read it, not to the whole target (roadmap
# T395; docs/ci/test-paths.md).
#
# A test learns where its executables and its data are from compile definitions that hold absolute
# paths of the checkout (ENGINE_SOURCE_DIR, ENGINE_APP_PATH, ...; tests/support/test_paths.h). Set on
# a target they are on the compile line of every source of it, and a compiler cache shared between
# checkouts then has a different line for the same source in each. A definition is still declared
# where it always was, target_compile_definitions(engine_<m>_tests PRIVATE X="<path>"), engine_app()'s
# ENGINE_APP_PATH included, so nobody has to know this file to write one. At the end of the
# configure, when every directory has declared its targets, _engine_test_paths_to_readers() takes
# each definition that holds an absolute path off its test or bench target and gives it to the
# sources of that target that name the macro, as a source property.
#
# A source names a macro when its text holds the name, or the text of a header it includes does,
# followed through the headers found beside the file, in tests/support and in the target's own
# include directories (the hostile-input harness's fuzz_runner.h and hotload's
# hotload_test_support.h read some). tests/support/test_paths.h is not followed: it explains the
# macros by name and reads none. A comment that names one counts; that costs a compile and breaks
# nothing.
#
# It runs after engine_finalize_modules(), which reads the targets' definitions for the executables a
# test starts (EngineTestReach.cmake), so what `-Affected` selects does not change.
#
# **The readers are found at configure.** A source that starts to read a macro in a tree configured
# before does not compile until the tree is configured again; `tools/dev.ps1 build` knows the
# compiler's message by the names in build/<preset>/test_paths.txt, and configures and builds once
# more (tools/lib/BuildTree.psm1, Find-MissingTestPath). Making every test source a configure
# dependency instead would configure the tree at each edit of a test.
#
# **A test source that does not read one has it defined as a word, X=X_not_given_configure_again**,
# never undefined. Tests ask `#if defined(WALK_POC_PATH)` before their cases, so with the macro
# undefined a source that gained such a block since the last configure would compile without its cases
# and pass, and the merge gate configures only a tree that has no build.ninja. With the word, defined()
# answers what it did when the target held the path, and any use is an undeclared identifier. The word
# holds no path, so it is the same in every checkout. An app's own source compiled into its tests as
# well (apps/engine_view/flags.cpp) is not given one: a source property would reach the app too.

# Whether a compile definition's value is an absolute path, or a target's file, which is one.
function(_engine_test_path_is_path definition out)
  set(_is FALSE)
  if("${definition}" MATCHES "^[A-Za-z_][A-Za-z0-9_]*=\"?([A-Za-z]:)?[/\\\\]" OR
     "${definition}" MATCHES "^[A-Za-z_][A-Za-z0-9_]*=\"?\\$<TARGET_FILE:")
    set(_is TRUE)
  endif()
  set(${out} ${_is} PARENT_SCOPE)
endfunction()

# Reads one file once: which of `names` its text holds, and what it includes that could be a test
# header (a quoted include, or an angled one with no directory: <test_paths.h>, not <core/x.h>).
function(_engine_test_paths_read file names)
  get_property(_done GLOBAL PROPERTY "_ENGINE_TP_DONE:${file}")
  if(_done)
    return()
  endif()
  set_property(GLOBAL PROPERTY "_ENGINE_TP_DONE:${file}" TRUE)
  file(READ "${file}" _text)
  set(_named "")
  foreach(_name IN LISTS names)
    string(FIND "${_text}" "${_name}" _at)
    if(NOT _at EQUAL -1)
      list(APPEND _named "${_name}")
    endif()
  endforeach()
  string(REGEX MATCHALL "#[ \t]*include[ \t]*(\"[^\"\n]+\"|<[A-Za-z0-9_]+\\.(h|inl|inc)>)" _lines "${_text}")
  set(_includes "")
  foreach(_line IN LISTS _lines)
    string(REGEX REPLACE "^.*include[ \t]*[\"<](.*)[\">]$" "\\1" _include "${_line}")
    list(APPEND _includes "${_include}")
  endforeach()
  set_property(GLOBAL PROPERTY "_ENGINE_TP_NAMED:${file}" "${_named}")
  set_property(GLOBAL PROPERTY "_ENGINE_TP_INCLUDES:${file}" "${_includes}")
endfunction()

# The names a source reads, its own and its test headers'. `dirs` is where an include is looked for
# after the including file's own directory.
function(_engine_test_paths_of source names dirs out)
  set(_explains "${CMAKE_SOURCE_DIR}/tests/support/test_paths.h")
  set(_pending "${source}")
  set(_seen "")
  set(_found "")
  while(_pending)
    list(POP_FRONT _pending _file)
    if("${_file}" IN_LIST _seen OR "${_file}" STREQUAL "${_explains}")
      continue()
    endif()
    list(APPEND _seen "${_file}")
    _engine_test_paths_read("${_file}" "${names}")
    get_property(_named GLOBAL PROPERTY "_ENGINE_TP_NAMED:${_file}")
    get_property(_includes GLOBAL PROPERTY "_ENGINE_TP_INCLUDES:${_file}")
    list(APPEND _found ${_named})
    cmake_path(GET _file PARENT_PATH _here)
    foreach(_include IN LISTS _includes)
      foreach(_dir IN ITEMS "${_here}" ${dirs})
        cmake_path(SET _path NORMALIZE "${_dir}/${_include}")
        if(EXISTS "${_path}")
          list(APPEND _pending "${_path}")
          break()
        endif()
      endforeach()
    endforeach()
  endwhile()
  list(REMOVE_DUPLICATES _found)
  set(${out} "${_found}" PARENT_SCOPE)
endfunction()

function(_engine_test_paths_to_readers)
  # The test and bench executables, by the main they link, wherever they were declared.
  _engine_test_directories("${CMAKE_SOURCE_DIR}" _dirs)   # EngineTesting.cmake
  set(_targets "")
  set(_names "")
  foreach(_dir IN LISTS _dirs)
    get_property(_all DIRECTORY "${_dir}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_t IN LISTS _all)
      get_property(_type TARGET ${_t} PROPERTY TYPE)
      if(NOT _type STREQUAL "EXECUTABLE")
        continue()
      endif()
      get_property(_links TARGET ${_t} PROPERTY LINK_LIBRARIES)
      if(NOT "engine_test_main" IN_LIST _links AND NOT "engine_bench_main" IN_LIST _links)
        continue()
      endif()
      # The target's definitions, parted into the ones that hold a path and the rest.
      get_property(_defs TARGET ${_t} PROPERTY COMPILE_DEFINITIONS)
      set(_paths "")
      set(_rest "")
      foreach(_def IN LISTS _defs)
        _engine_test_path_is_path("${_def}" _is)
        if(_is)
          list(APPEND _paths "${_def}")
          string(REGEX REPLACE "=.*$" "" _name "${_def}")
          list(APPEND _names "${_name}")
        else()
          list(APPEND _rest "${_def}")
        endif()
      endforeach()
      if(_paths)
        list(REMOVE_DUPLICATES _paths)
        list(APPEND _targets ${_t})
        set(_paths_${_t} "${_paths}")
        set_property(TARGET ${_t} PROPERTY COMPILE_DEFINITIONS "${_rest}")
      endif()
    endforeach()
  endforeach()
  list(REMOVE_DUPLICATES _names)
  list(SORT _names)

  set(_report "")
  foreach(_name IN LISTS _names)
    string(APPEND _report "name|${_name}\n")
  endforeach()
  set(_unread "")
  set(_source_count 0)
  set(_reader_count 0)
  foreach(_t IN LISTS _targets)
    get_property(_target_dir TARGET ${_t} PROPERTY SOURCE_DIR)
    set(_look "${CMAKE_SOURCE_DIR}/tests/support")
    get_property(_include_dirs TARGET ${_t} PROPERTY INCLUDE_DIRECTORIES)
    foreach(_inc IN LISTS _include_dirs)
      if(NOT _inc MATCHES "\\$<" AND IS_ABSOLUTE "${_inc}")
        list(APPEND _look "${_inc}")
      endif()
    endforeach()
    set(_target_names "")
    foreach(_def IN LISTS _paths_${_t})
      string(REGEX REPLACE "=.*$" "" _name "${_def}")
      if("${_name}" IN_LIST _target_names)
        message(FATAL_ERROR "engine test paths: ${_t} defines ${_name} twice with two values (docs/ci/test-paths.md)")
      endif()
      list(APPEND _target_names "${_name}")
      set(_def_${_name} "${_def}")
    endforeach()
    set(_read "")
    get_property(_sources TARGET ${_t} PROPERTY SOURCES)
    foreach(_source IN LISTS _sources)
      if(_source MATCHES "\\$<" OR NOT _source MATCHES "\\.(c|cc|cpp|cxx)$")
        continue()
      endif()
      if(NOT IS_ABSOLUTE "${_source}")
        set(_source "${_target_dir}/${_source}")
      endif()
      cmake_path(NORMAL_PATH _source)
      if(NOT EXISTS "${_source}")
        continue()   # generated by the build; no generator writes one of these macros
      endif()
      math(EXPR _source_count "${_source_count} + 1")
      _engine_test_paths_of("${_source}" "${_names}" "${_look}" _source_names)
      set(_reads FALSE)
      file(RELATIVE_PATH _in_tree "${CMAKE_SOURCE_DIR}" "${_source}")
      # Over the target's own names: one the source names and the target does not define is another
      # target's macro, in a comment or a header, or one off here.
      foreach(_name IN LISTS _target_names)
        if("${_name}" IN_LIST _source_names)
          set(_reads TRUE)
          list(APPEND _read "${_name}")
          string(APPEND _report "reader|${_t}|${_source}|${_name}\n")
          set(_give "${_def_${_name}}")
        elseif("${_in_tree}" MATCHES "(^|/)(tests|bench)/")
          set(_give "${_name}=${_name}_not_given_configure_again")
        else()
          continue()   # an app's source, compiled into its tests too
        endif()
        # A source property is the directory's, so two targets of one directory that compile one
        # source share it: the same value is given once, and two values cannot be told apart.
        get_property(_have SOURCE "${_source}" TARGET_DIRECTORY ${_t} PROPERTY COMPILE_DEFINITIONS)
        set(_given FALSE)
        foreach(_old IN LISTS _have)
          if("${_old}" STREQUAL "${_give}")
            set(_given TRUE)
          elseif("${_old}" MATCHES "^${_name}=")
            message(FATAL_ERROR "engine test paths: ${_source} is compiled by two targets of one "
              "directory that give ${_name} two values; name one of them otherwise (docs/ci/test-paths.md)")
          endif()
        endforeach()
        if(NOT _given)
          set_property(SOURCE "${_source}" TARGET_DIRECTORY ${_t} APPEND PROPERTY
            COMPILE_DEFINITIONS "${_give}")
        endif()
      endforeach()
      if(_reads)
        math(EXPR _reader_count "${_reader_count} + 1")
      endif()
    endforeach()
    foreach(_name IN LISTS _target_names)
      if(NOT "${_name}" IN_LIST _read)
        list(APPEND _unread "${_t}:${_name}")
      endif()
    endforeach()
  endforeach()
  file(WRITE "${CMAKE_BINARY_DIR}/test_paths.txt" "${_report}")
  list(LENGTH _targets _target_count)
  message(STATUS "engine test paths: ${_reader_count} of ${_source_count} sources of ${_target_count} test and bench targets read a path and are compiled with it (T395)")
  if(_unread)
    list(JOIN _unread ", " _unread)
    message(STATUS "engine test paths: read by no source, so given to none: ${_unread}")
  endif()
endfunction()
cmake_language(DEFER CALL _engine_test_paths_to_readers)

# What the build was given, read back from its own compile database: no translation unit of an engine
# target holds the checkout's path in a definition but the readers listed above. A path declared some
# other way (on a library, by a deferred call after this one, wrapped in a generator expression) is
# named here instead of being paid for in every checkout. The self-test runs the rule over lines
# written in it, so a check that stopped matching fails there.
add_test(NAME build.test_paths.self_test
  COMMAND "${CMAKE_COMMAND}" -DSELF_TEST=ON -P "${CMAKE_SOURCE_DIR}/cmake/CheckTestPaths.cmake")
set_tests_properties(build.test_paths.self_test PROPERTIES LABELS "build")
if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_EXPORT_COMPILE_COMMANDS)
  add_test(NAME build.test_paths
    COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}"
            -P "${CMAKE_SOURCE_DIR}/cmake/CheckTestPaths.cmake")
  set_tests_properties(build.test_paths PROPERTIES LABELS "build")
  # Handed the build tree, and reads the compile database the configure wrote: it starts nothing
  # (engine_test_starts, cmake/EngineTestReach.cmake, roadmap T279).
  engine_test_starts(build.test_paths)
endif()
