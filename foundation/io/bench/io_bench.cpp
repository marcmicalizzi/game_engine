// The cache sweep on a large folder (roadmap F54; docs/subsystems/io.md, "Writing a file"): what a
// scene load with the cache on pays to find a publish's stale temporaries among the cluster
// cache's entries. `io.sweep.list_sorted` is what the sweep did until F54 — `list_directory`, a
// string and a kind a name and a sort — and `io.sweep.in_place` is `sweep_publish_temps` as it is,
// over the same folder: 30,000 empty files named as the cache names its entries, four fresh
// temporaries among them (found, asked their age, kept), so both walk a warm directory and
// neither removes anything. A cold listing is not this bench's: the files were made a moment ago.
#include <core/time/time.h>
#include <foundation/bench/bench.h>
#include <foundation/io/vfs.h>

#include <test_temp_dir.h>

#include <cstdio>
#include <string>

using namespace engine;

namespace {

void fill_cache(const engine::test::TempDir& tmp, u32 entries) {
  char name[64];
  for (u32 i = 0; i < entries; ++i) {
    std::snprintf(name, sizeof(name), "%016llx.clusters",
                  static_cast<unsigned long long>(i) * 0x9e3779b97f4a7c15ull);
    (void)io::write_file(io::join_path(tmp.path(), name), "");
  }
  for (u32 i = 0; i < 4; ++i) {
    std::snprintf(name, sizeof(name), "%016llx.clusters.%u.%u.tmp",
                  static_cast<unsigned long long>(i + 1) * 0xc2b2ae3d27d4eb4full, 4000 + i, i);
    (void)io::write_file(io::join_path(tmp.path(), name), "x");
  }
}

// The CTest smoke run asks whether it runs at all; a folder of a few hundred names answers that.
u32 entries_of(const bench::State& state) {
  return bench::smoke_mode() ? 256u : static_cast<u32>(state.arg());
}

}  // namespace

ENGINE_BENCH_ARGS(sweep_list_sorted, "io.sweep.list_sorted", 30000) {
  engine::test::TempDir tmp("engine_io_bench");
  fill_cache(tmp, entries_of(state));
  Vector<io::DirEntry> entries;
  while (state.keep_running()) {
    bench::keep(io::list_directory(tmp.path(), entries));
    bench::keep(entries.size());
  }
  state.set_items(entries_of(state));
}

ENGINE_BENCH_ARGS(sweep_in_place, "io.sweep.in_place", 30000) {
  engine::test::TempDir tmp("engine_io_bench");
  fill_cache(tmp, entries_of(state));
  const i64 now_ms = time::wall_unix_ms();
  io::SweepReport report;
  while (state.keep_running()) {
    bench::keep(io::sweep_publish_temps(tmp.path(), ".clusters", now_ms, io::k_publish_temp_age_ms,
                                        &report));
    bench::keep(report.names);
  }
  state.set_items(entries_of(state));
}
