// engine_gfx_specialization_probe: a process that sets one specialization constant past the limit,
// for specialization_tests.cpp to start as a child (roadmap R501; docs/subsystems/gfx.md,
// "Specialization constants"). The refusal is an ENGINE_VERIFY, which ends the process in every
// configuration, so no case can meet it in its own.
//
//   engine_gfx_specialization_probe past-limit
//
// It fills the table, says so on stdout, and sets one constant more; a table that took it would
// have the probe say that too and exit 0. Any other command line prints the usage and exits 2,
// having set nothing: the check that starts every built executable asks each for its help.
//
// It calls `require_cpu_baseline()` first, as every main does, which links the initializer that
// keeps a failure to a line on stderr and an exit code: no dialog waits for a click.
#include <core/platform/cpu_baseline.h>
#include <domain/gfx/pipeline.h>

#include <cstdio>
#include <cstring>

#if !defined(_WIN32)
#include <sys/resource.h>
#endif

using namespace engine;

int main(int argc, char** argv) {
  platform::require_cpu_baseline();
  if (argc != 2 || std::strcmp(argv[1], "past-limit") != 0) {
    std::fprintf(stderr, "usage: engine_gfx_specialization_probe past-limit\n");
    return 2;
  }
#if !defined(_WIN32)
  // A core file per run is not what the test is for.
  rlimit no_core{0, 0};
  (void)::setrlimit(RLIMIT_CORE, &no_core);
#endif
  gfx::Specialization spec;
  for (u32 i = 0; i < gfx::k_max_specialization; ++i)
    spec.set(1000u + i, i);
  std::printf("probe: %u constants set\n", spec.count);
  std::fflush(stdout);
  spec.set(1000u + gfx::k_max_specialization, 1u);
  std::printf("probe: one past the limit was taken, %u constants set\n", spec.count);
  std::fflush(stdout);
  return 0;
}
