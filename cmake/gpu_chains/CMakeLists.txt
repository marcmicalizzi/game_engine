# The GPU chains' locks, given to the tests when `ctest` starts (roadmap T394;
# docs/ci/what-to-run.md, "Two GPU chains"). No test and no target is declared here.
#
# A directory of its own, added last from the top-level CMakeLists.txt, because of where CTest reads
# a TEST_INCLUDE_FILES script: a directory's scripts come before that directory's own tests, and a
# property given to a test CTest has not met yet is dropped without a word. In the last directory
# the script comes after every test of the tree. tools.no_driver fails if that stops being so.
#
# _engine_finalize_tests (cmake/EngineTesting.cmake) writes the script, after this file is read and
# before anything can run a test.
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${CMAKE_BINARY_DIR}/gpu-chains.cmake")
