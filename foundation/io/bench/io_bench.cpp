// What a group of small reads costs through `io::read_queued` on Linux, the tunable
// `io.queued_reads` off (`pread` in order) against on (the kernel's ring), at depths 1, 16 and 128
// (roadmap W54; docs/subsystems/io.md, "Queued reads"). One scratch file, the same scattered
// ranges for every row, so two rows of one run are a ratio on that machine; neither is a cost
// anywhere else.
//
//   io.queued.cached.off/<depth>   4,096 reads of 4 KiB through a buffered handle, the file in the
//   io.queued.cached.on/<depth>    OS's cache after the first pass: the cost of the calls
//   io.queued.direct.off/<depth>   the same through an unbuffered handle (`O_DIRECT`), so every
//   io.queued.direct.on/<depth>    read reaches the device: the cost the queue's depth pays for
//
// Items are reads. A row prints one line and measures nothing it does not name: `on` where the
// kernel gives no ring would be `off` again, and `direct` on a file system that refuses unbuffered
// opens (a tmpfs) has no handle, so each says so and runs no read. A smoke run reads 256 ranges of
// a 4 MiB file.
#include <core/containers/vector.h>
#include <foundation/bench/bench.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>

#include <test_temp_dir.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>

using namespace engine;

namespace {

constexpr u64 k_read = io::k_unbuffered_alignment;  // 4 KiB, aligned for either handle

struct Fixture {
  std::unique_ptr<test::TempDir> tmp;
  io::FileHandle cached;
  io::FileHandle direct;
  Vector<io::AsyncRangeRead> requests;
  Vector<u8> storage;
  u8* dst = nullptr;
  u32 count = 0;
  bool ok = false;
};

Fixture& fixture() {
  static Fixture f;
  static bool made = false;
  if (made) return f;
  made = true;
  const u64 file_bytes = bench::smoke_mode() ? u64{4} << 20 : u64{256} << 20;
  f.count = bench::smoke_mode() ? 256 : 4096;
  f.tmp = std::make_unique<test::TempDir>("engine_io_bench");
  const std::string path = f.tmp->file("reads.bin");
  std::string block(1 << 20, '\0');
  u64 state = 20261223;
  for (char& c : block) {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    c = static_cast<char>(state >> 56);
  }
  if (io::write_file(path, block) != io::Status::Ok) return f;
  for (u64 at = block.size(); at < file_bytes; at += block.size())
    if (io::append_file(path, block) != io::Status::Ok) return f;
  if (f.cached.open(path) != io::Status::Ok) return f;
  (void)f.direct.open(path, io::ReadMode::unbuffered);  // refused on a tmpfs: its rows say so
  f.storage.resize(static_cast<usize>((u64{f.count} + 1) * k_read));
  const auto at = reinterpret_cast<std::uintptr_t>(f.storage.data());
  f.dst = f.storage.data() + ((k_read - at % k_read) % k_read);
  f.requests.resize(f.count);
  const u64 slots = file_bytes / k_read;
  for (u32 i = 0; i < f.count; ++i) {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    f.requests[i].offset = ((state >> 20) % slots) * k_read;
    f.requests[i].bytes = k_read;
    f.requests[i].dst = f.dst + u64{i} * k_read;
  }
  f.ok = true;
  return f;
}

void run(bench::State& state, bool direct, bool on) {
  Fixture& f = fixture();
  const u32 depth = static_cast<u32>(state.arg());
  tunables::Tunable* tunable = tunables::find("io.queued_reads");
  const io::FileHandle& file = direct ? f.direct : f.cached;
  const char* why = nullptr;
  if (!f.ok || tunable == nullptr)
    why = "no scratch file";
  else if (!file.valid())
    why = "this file system opens no unbuffered handle";
  else if (on && !io::queued_reads_ring_usable())
    why = "the kernel gives this process no ring";
  if (why != nullptr) {
    std::printf("io.queued.%s.%s/%u: not measured: %s\n", direct ? "direct" : "cached",
                on ? "on" : "off", depth, why);
    while (state.keep_running()) {
    }
    return;
  }
  for (io::AsyncRangeRead& r : f.requests)
    r.file = &file;
  std::string error;
  (void)tunable->set_from_text(on ? "on" : "off", &error);
  const std::span<io::AsyncRangeRead> group(f.requests.data(), f.requests.size());
  io::QueuedReadStats stats;
  bool all = io::read_queued(group, depth, nullptr, nullptr, &stats);  // warms the cache, untimed
  while (state.keep_running()) {
    all = io::read_queued(group, depth) && all;
    bench::keep(f.dst[0]);
  }
  tunable->reset();
  state.set_items(f.count);
  state.set_bytes(u64{f.count} * k_read);
  // Once a row and depth: the harness runs the body many times.
  static u32 said = 0;
  const u32 bit = (direct ? 1u : 0u) | (on ? 2u : 0u) | (depth == 1 ? 0u : depth == 16 ? 4u : 8u);
  if ((said >> bit & 1u) == 0) {
    said |= 1u << bit;
    std::printf("io.queued.%s.%s/%u: %u reads, most in flight %u, %s\n",
                direct ? "direct" : "cached", on ? "on" : "off", depth, f.count,
                stats.most_in_flight, all ? "all complete" : "SOME READS FAILED");
  }
}

}  // namespace

ENGINE_BENCH_ARGS(queued_cached_off, "io.queued.cached.off", 1, 16, 128) {
  run(state, false, false);
}
ENGINE_BENCH_ARGS(queued_cached_on, "io.queued.cached.on", 1, 16, 128) { run(state, false, true); }
ENGINE_BENCH_ARGS(queued_direct_off, "io.queued.direct.off", 1, 16, 128) {
  run(state, true, false);
}
ENGINE_BENCH_ARGS(queued_direct_on, "io.queued.direct.on", 1, 16, 128) { run(state, true, true); }
