# File access: status-returning native file operations, the mount-table VFS, and asynchronous
# reads on the job system's Efficiency pool, and files mapped read-only (`mapped_file.h`, T182).
engine_module(NAME io LAYER foundation
  DEPS base containers jobs log time tunables
  SOURCES src/vfs.cpp src/mapped_file.cpp src/roots.cpp)

engine_module_tests(NAME io
  SOURCES tests/vfs_tests.cpp tests/mapped_file_tests.cpp tests/roots_tests.cpp
          tests/queued_ring_tests.cpp)

# A group of small reads through `read_queued`, `io.queued_reads` off against on (W54;
# docs/subsystems/io.md, "Benchmarks").
engine_module_bench(NAME io
  SOURCES bench/io_bench.cpp
  DEPS tunables)
