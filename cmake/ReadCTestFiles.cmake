# What CTest will run in a configured tree, read in script mode (`cmake -P`) from the
# CTestTestfile.cmake files the generator wrote, the ones CTest itself reads. For the checks that run
# as tests of that tree (build.test_timeouts, build.chain_order): `ctest --show-only` there would
# open its own log in place of the one the run around them is still writing (roadmap T403;
# docs/ci/test-timeouts.md, "The check"). It opens no device and starts nothing.

# The commands CTest gives a CTestTestfile.cmake, here as functions that remember what they are told,
# so the files are evaluated as CTest evaluates them: their quoting, their subdirectories, and any
# script they include, under this process's environment. None of the five does anything else in
# script mode. A second test of one name is a test of its own to CTest: here `<name> (2)`.
function(add_test name)
  get_property(_ids GLOBAL PROPERTY "_CTEST_FILES_IDS:${name}")
  list(LENGTH _ids _n)
  set(_id "${name}")
  if(_n GREATER 0)
    math(EXPR _n "${_n} + 1")
    set(_id "${name} (${_n})")
  endif()
  set_property(GLOBAL APPEND PROPERTY "_CTEST_FILES_IDS:${name}" "${_id}")
  set_property(GLOBAL APPEND PROPERTY _CTEST_FILES_TESTS "${_id}")
endfunction()

# As CTest's: every test of a name given that is already added; locks and labels add to what the test
# has, and the last value given to any other property holds. By position (ARGV<n>), because a value
# may be a list or empty.
function(set_tests_properties)
  set(_ids "")
  set(_in_properties 0)
  set(_property "")
  math(EXPR _last "${ARGC} - 1")
  foreach(_i RANGE ${_last})
    set(_word "${ARGV${_i}}")
    if(NOT _in_properties)
      if("${_word}" STREQUAL "PROPERTIES")
        set(_in_properties 1)
      else()
        get_property(_added GLOBAL PROPERTY "_CTEST_FILES_IDS:${_word}")
        list(APPEND _ids ${_added})
      endif()
    elseif("${_property}" STREQUAL "")
      set(_property "${_word}")
    else()
      foreach(_id IN LISTS _ids)
        if(_property MATCHES "^(RESOURCE_LOCK|LABELS)$")
          set_property(GLOBAL APPEND PROPERTY "_CTEST_FILES:${_id}:${_property}" ${_word})
        else()
          set_property(GLOBAL PROPERTY "_CTEST_FILES:${_id}:${_property}" "${_word}")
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
# CTest adds a directory's LABELS to its tests here. Not read: no directory of the tree has any, and
# the finalize in EngineTesting.cmake goes by a test's own.
function(set_directory_properties)
endfunction()

#   engine_read_ctest_files(<check> <build dir> <out>)
# Sets <out> to the tree's tests, in the files' order; a tree with none stops the script in <check>'s
# name, and so does one with fewer than ENGINE_TEST_REGISTERED, the count the finalize puts in the
# checks' environment from CMake's own list of tests: a test this reader does not see is one no check
# holds. More is right, since a deferred call may add tests after the finalize. Without the variable (a
# script run by hand) nothing is compared.
# engine_ctest_property(<test> <property> <out>) is then a test's property, empty without one.
function(engine_read_ctest_files check build_dir out)
  if(NOT EXISTS "${build_dir}/CTestTestfile.cmake")
    message(FATAL_ERROR "${check}: ${build_dir}/CTestTestfile.cmake does not exist; configure first")
  endif()
  include("${build_dir}/CTestTestfile.cmake")
  get_property(_tests GLOBAL PROPERTY _CTEST_FILES_TESTS)
  if("${_tests}" STREQUAL "")
    message(FATAL_ERROR "${check}: the CTest files of ${build_dir} add no test")
  endif()
  list(LENGTH _tests _seen)
  set(_registered "$ENV{ENGINE_TEST_REGISTERED}")
  if(NOT "${_registered}" STREQUAL "" AND _seen LESS _registered)
    message(FATAL_ERROR "${check}: the CTest files of ${build_dir} add ${_seen} tests and the configure "
      "registered ${_registered}, so some are not seen here (cmake/ReadCTestFiles.cmake)")
  endif()
  set(${out} "${_tests}" PARENT_SCOPE)
endfunction()
function(engine_ctest_property test property out)
  get_property(_value GLOBAL PROPERTY "_CTEST_FILES:${test}:${property}")
  set(${out} "${_value}" PARENT_SCOPE)
endfunction()
