# The machine-wide GPU lock in C++ (docs/subsystems/gpu_lock.md, ADR-0049): the protocol's file,
# the benchmark harness's lease, and the hold a process keeps while it has a GPU device open,
# which gfx::Device takes when the test environment's switch is on. PowerShell has the other
# implementation, tools/lib/MachineLock.psm1.
engine_module(NAME gpu_lock LAYER foundation
  DEPS base containers json platform time
  SOURCES src/gpu_lock.cpp src/device_hold.cpp src/liveness.cpp src/hold_log.cpp)

engine_module_tests(NAME gpu_lock
  SOURCES tests/gpu_lock_tests.cpp tests/device_hold_tests.cpp tests/hold_log_tests.cpp
          tests/give_up_tests.cpp)

# A process that holds the lock the way a process with a device does, for the cases that need a
# parent and a child, a crash, or an exit code. Named engine_* so tools/package-tests.ps1 carries
# it into a bundle's bin/ like every other executable a test starts.
if(TARGET engine_gpu_lock_tests)
  add_executable(engine_gpu_lock_probe tests/probe_main.cpp)
  target_link_libraries(engine_gpu_lock_probe PRIVATE engine::gpu_lock engine::platform)
  engine_apply_warnings(engine_gpu_lock_probe)
  add_dependencies(engine_gpu_lock_tests engine_gpu_lock_probe)
  target_compile_definitions(engine_gpu_lock_tests PRIVATE
    ENGINE_GPU_LOCK_PROBE_PATH="$<TARGET_FILE:engine_gpu_lock_probe>"
    ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

  # A test executable whose cases fail and give up on request (roadmap T423): it links the shared
  # test main, whose exit code is what give_up_tests.cpp reads, and is registered with CTest
  # nowhere, since most of its runs end red on purpose. It starts the probe above as its child.
  add_executable(engine_gpu_lock_give_up_probe tests/give_up_probe.cpp)
  target_link_libraries(engine_gpu_lock_give_up_probe PRIVATE
    engine::gpu_lock engine::platform engine_test_main)
  engine_apply_warnings(engine_gpu_lock_give_up_probe)
  add_dependencies(engine_gpu_lock_give_up_probe engine_gpu_lock_probe)
  target_compile_definitions(engine_gpu_lock_give_up_probe PRIVATE
    ENGINE_GPU_LOCK_PROBE_PATH="$<TARGET_FILE:engine_gpu_lock_probe>")
  add_dependencies(engine_gpu_lock_tests engine_gpu_lock_give_up_probe)
  target_compile_definitions(engine_gpu_lock_tests PRIVATE
    ENGINE_GPU_LOCK_GIVE_UP_PROBE_PATH="$<TARGET_FILE:engine_gpu_lock_give_up_probe>")
endif()
