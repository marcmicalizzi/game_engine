// Queued reads through the kernel's ring (roadmap W54; docs/subsystems/io.md, "Queued reads"):
// what `io::read_queued` does on Linux with the tunable `io.queued_reads` on, held against what it
// does with it off.
//
// **A case that needs the ring does not pass where there is none.** Each is decorated
// `doctest::skip(!ring())`, the tree's way for a case to say it did not run (the long forms use it
// too), so doctest counts it skipped, and the first case below, which always runs, says why in the
// log. The kernel refuses a ring under a container's default seccomp profile, with
// `kernel.io_uring_disabled` set, and before Linux 5.6; no other platform has one.
#include "queued_reads_switch.h"

#include <core/containers/vector.h>
#include <core/memory/memory.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#if ENGINE_PLATFORM_LINUX
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace engine;
using namespace engine::io;

namespace {

using TempDir = test::TempDir;

bool ring() { return queued_reads_ring_usable(); }

// Bytes that say where they are: a 32-bit mix of the offset's word, so a range read from the wrong
// place, or a buffer another read landed in, differs in every word.
std::string pattern(usize bytes) {
  std::string out(bytes, '\0');
  for (usize i = 0; i < bytes; ++i) {
    u32 w = static_cast<u32>(i / 4) * 2654435761u;
    w ^= w >> 15;
    out[i] = static_cast<char>(w >> (8 * (i % 4)));
  }
  return out;
}

// Whether the file system the scratch directories are on reads unbuffered (a tmpfs and some
// overlay mounts refuse `O_DIRECT` at open). Asked once, for the decorator of the case that needs
// both that and the ring.
bool direct() {
  static const bool can = [] {
    const TempDir tmp("engine_io_direct_probe");
    const std::string path = join_path(tmp.path(), "probe.bin");
    if (write_file(path, std::string(8192, 'x')) != Status::Ok) return false;
    FileHandle file;
    return file.open(path, ReadMode::unbuffered) == Status::Ok;
  }();
  return can;
}

struct Order {
  Vector<u32> seen;
};
void note(void* context, u32 index) noexcept {
  static_cast<Order*>(context)->seen.push_back(index);
}

// One read of the sweep: where, how much, and through which handle (`none` names no file).
struct Range {
  u64 offset = 0;
  u64 bytes = 0;
  bool none = false;
  bool null_dst = false;
};

constexpr char k_untouched = '\x5A';

struct Sweep {
  Vector<AsyncRangeRead> requests;
  Vector<u8> storage;  // every destination, one after another, each range's own
  u8* base = nullptr;  // aligned to the unbuffered alignment
  usize bytes = 0;
  Order order;
  QueuedReadStats stats;
  bool all = false;
};

// Reads `ranges` of `file` at `depth`, every destination filled with `k_untouched` first so that
// a byte written past what a read reports shows.
void run_sweep(Sweep& out, const FileHandle& file, const Vector<Range>& ranges, u32 depth) {
  constexpr u64 a = k_unbuffered_alignment;
  u64 total = 0;
  for (const Range& r : ranges)
    total += (r.bytes + a - 1) / a * a + a;  // a sector's gap after each
  out.storage.assign(static_cast<usize>(total + a), static_cast<u8>(k_untouched));
  const auto at = reinterpret_cast<std::uintptr_t>(out.storage.data());
  out.base = out.storage.data() + ((a - at % a) % a);
  out.bytes = static_cast<usize>(total);
  out.requests.clear();
  out.requests.resize(ranges.size());
  u64 cursor = 0;
  for (usize i = 0; i < ranges.size(); ++i) {
    AsyncRangeRead& q = out.requests[i];
    q.file = ranges[i].none ? nullptr : &file;
    q.offset = ranges[i].offset;
    q.bytes = ranges[i].bytes;
    q.dst = ranges[i].null_dst ? nullptr : out.base + cursor;
    q.read = 0xDEAD;  // a request's count is always written, whatever it held
    q.status = Status::IoError;
    cursor += (ranges[i].bytes + a - 1) / a * a + a;
  }
  out.order.seen.clear();
  out.all = read_queued(std::span<AsyncRangeRead>(out.requests.data(), out.requests.size()), depth,
                        &note, &out.order, &out.stats);
}

// The two paths' answers, held to each other: status for status, count for count, byte for byte
// (the untouched bytes too), the completions in the requests' order.
void check_same(const Sweep& off, const Sweep& on, const Vector<Range>& ranges, u32 depth) {
  CAPTURE(depth);
  CHECK(on.all == off.all);
  REQUIRE(on.requests.size() == off.requests.size());
  for (usize i = 0; i < ranges.size(); ++i) {
    CAPTURE(i);
    CAPTURE(ranges[i].offset);
    CAPTURE(ranges[i].bytes);
    CHECK(status_name(on.requests[i].status) == status_name(off.requests[i].status));
    CHECK(on.requests[i].read == off.requests[i].read);
  }
  REQUIRE(on.bytes == off.bytes);
  CHECK(std::memcmp(on.base, off.base, on.bytes) == 0);
  REQUIRE(on.order.seen.size() == ranges.size());
  for (u32 i = 0; i < on.order.seen.size(); ++i)
    CHECK(on.order.seen[i] == i);
  CHECK(on.stats.requests == ranges.size());
  CHECK(on.stats.most_in_flight >= 1);
  CHECK(on.stats.most_in_flight <= std::min<u32>(depth, static_cast<u32>(ranges.size())));
}

// The open descriptors of this process: a ring is one, so making one, keeping one and closing one
// each show here.
u32 open_descriptors() {
  u32 n = 0;
  std::error_code ec;
  for (std::filesystem::directory_iterator it("/proc/self/fd", ec), end; !ec && it != end;
       it.increment(ec))
    ++n;
  return n;
}

struct ValidGroup {
  Vector<AsyncRangeRead> requests;
  std::string dst;
};
// `count` whole reads of `span` bytes, each into its own bytes.
void fill_valid(ValidGroup& g, const FileHandle& file, u32 count, u64 span) {
  g.requests.clear();
  g.requests.resize(count);
  g.dst.assign(count * span, k_untouched);
  for (u32 i = 0; i < count; ++i) {
    g.requests[i].file = &file;
    g.requests[i].offset = (u64{i} * 7919u) % (file.size() - span);
    g.requests[i].bytes = span;
    g.requests[i].dst = g.dst.data() + u64{i} * span;
  }
}

}  // namespace

// **What this run could test, said where the log shows it**, and what holds with or without a
// ring: the switch is off unless a case holds it on, and off the POSIX path is the one-at-a-time
// read it was (its statistic says one in flight, which a ring would not). It fails when the
// tunable is missing, renamed or on by default, or when the off path stops being `pread` in order.
TEST_CASE("io: io.queued_reads is off, and the ring's probe says what ran") {
  tunables::Tunable* tunable = tunables::find("io.queued_reads");
  REQUIRE(tunable != nullptr);
  CHECK(tunable->is_default());
  std::string value;
  tunable->append_value(value);
  CHECK(value == "false");
  if (ring()) {
    MESSAGE("the kernel gives this process a ring: the ring's cases run");
  } else {
    MESSAGE(
        "skipped: the kernel gives this process no ring (io_uring_setup refused, or no plain "
        "read): the ring's cases are skipped, not passed");
  }
#if !ENGINE_PLATFORM_WINDOWS
  TempDir tmp("engine_io_ring");
  const std::string path = join_path(tmp.path(), "off.bin");
  REQUIRE(write_file(path, pattern(64 * 1024)) == Status::Ok);
  FileHandle file;
  REQUIRE(file.open(path) == Status::Ok);
  ValidGroup g;
  fill_valid(g, file, 32, 1000);
  QueuedReadStats stats;
  CHECK(read_queued(std::span<AsyncRangeRead>(g.requests.data(), g.requests.size()), 8, nullptr,
                    nullptr, &stats));
  CHECK(stats.most_in_flight == 1);
#endif
}

// **The ring reads what `pread` reads** (W54): a sweep of ranges of one buffered handle — aligned
// and not, one byte, across a page, crossing the end, starting at the end and past it, zero
// length, a megabyte, no file, no destination — read with the switch off and then on at five
// depths. It fails when any range's status, count or bytes differ between the two, when a byte
// outside what a read reported is written, or when a completion comes out of the requests' order.
TEST_CASE("io ring: a sweep of ranges equals the pread path, status for status" *
          doctest::skip(!ring())) {
  REQUIRE(ring());
  TempDir tmp("engine_io_ring");
  const std::string path = join_path(tmp.path(), "sweep.bin");
  constexpr u64 k_size = 3 * 1024 * 1024 + 777;  // not a whole page, so the end is inside one
  const std::string data = pattern(k_size);
  REQUIRE(write_file(path, data) == Status::Ok);
  FileHandle file;
  REQUIRE(file.open(path) == Status::Ok);

  Vector<Range> ranges;
  constexpr u64 a = k_unbuffered_alignment;
  ranges.push_back({0, a});                    // aligned
  ranges.push_back({a, 3 * a});                // aligned, several pages
  ranges.push_back({1, 1});                    // one byte
  ranges.push_back({a - 1, 2});                // across a page boundary
  ranges.push_back({12345, 6789});             // neither end aligned
  ranges.push_back({5, 0});                    // zero length
  ranges.push_back({k_size - 100, a});         // crossing the end: short
  ranges.push_back({k_size - 1, 1});           // the last byte
  ranges.push_back({k_size, 16});              // at the end: empty
  ranges.push_back({k_size + 5 * a, 16});      // past the end: empty
  ranges.push_back({0, 16, true});             // no file: refused alone
  ranges.push_back({64, 16, false, true});     // no destination: refused alone
  ranges.push_back({a * 7 + 3, 1024 * 1024});  // a megabyte
  ranges.push_back({0, k_size + 1000});        // the whole file and more
  for (u32 i = 0; i < 40; ++i)                 // and scattered small ones, to pass every depth
    ranges.push_back({(u64{i} * 104729u) % (k_size - 5000), 1 + (u64{i} * 131u) % 5000});

  for (const u32 depth : {1u, 3u, 16u, 128u, 1000u}) {
    Sweep off;
    run_sweep(off, file, ranges, depth);
    CHECK(off.stats.most_in_flight == 1);
    Sweep on;
    {
      const test::QueuedReadsOn held;
      run_sweep(on, file, ranges, depth);
    }
    check_same(off, on, ranges, depth);
    // And the off path's own answers are the file's, so "equal" is not two wrongs.
    CHECK(off.requests[0].complete());
    CHECK(off.requests[6].status == Status::Ok);
    CHECK(off.requests[6].read == 100);
    CHECK(off.requests[10].status == Status::InvalidArgument);
    CHECK(off.requests[11].status == Status::InvalidArgument);
    CHECK(off.requests[13].read == k_size);
    CHECK(std::string_view(static_cast<const char*>(off.requests[12].dst), 1024 * 1024) ==
          std::string_view(data).substr(a * 7 + 3, 1024 * 1024));
  }
}

// **The same through an unbuffered handle** (`O_DIRECT`), where the kernel reads straight from
// the device and a short read at the end must not be asked for again: aligned ranges, one crossing
// the end, one at the end, and misaligned ones refused alone. It needs a ring and a file system
// that opens unbuffered, and is skipped without either. It fails as the buffered sweep does.
TEST_CASE("io ring: an unbuffered sweep equals the pread path" *
          doctest::skip(!ring() || !direct())) {
  REQUIRE(ring());
  TempDir tmp("engine_io_ring");
  const std::string path = join_path(tmp.path(), "direct.bin");
  constexpr u64 a = k_unbuffered_alignment;
  constexpr u64 k_size = 100 * a + 300;
  REQUIRE(write_file(path, pattern(k_size)) == Status::Ok);
  FileHandle file;
  REQUIRE(file.open(path, ReadMode::unbuffered) == Status::Ok);
  Vector<Range> ranges;
  ranges.push_back({0, a});
  ranges.push_back({a, 4 * a});
  ranges.push_back({99 * a, 2 * a});  // crossing the end: one sector and 300 bytes
  ranges.push_back({100 * a, a});     // the last, partial sector
  ranges.push_back({101 * a, a});     // past the end: empty
  ranges.push_back({100, a});         // a misaligned offset: refused alone
  ranges.push_back({0, a + 1});       // a misaligned length: refused alone
  ranges.push_back({0, 0});           // zero length
  for (u32 i = 0; i < 40; ++i)
    ranges.push_back({(u64{i} * 37u % 99) * a, (1 + i % 3) * a});
  for (const u32 depth : {1u, 4u, 32u}) {
    Sweep off;
    run_sweep(off, file, ranges, depth);
    Sweep on;
    {
      const test::QueuedReadsOn held;
      run_sweep(on, file, ranges, depth);
    }
    check_same(off, on, ranges, depth);
    CHECK(off.requests[2].status == Status::Ok);
    CHECK(off.requests[2].read == a + 300);
    CHECK(off.requests[3].read == 300);
    CHECK(off.requests[5].status == Status::InvalidArgument);
    CHECK(off.requests[6].status == Status::InvalidArgument);
  }
}

// **The queue is as deep as asked and no deeper**: 200 whole reads at each depth, and the most the
// kernel held at once is the depth exactly (the group's size when the depth is clamped past it).
// It fails when the ring path hands the kernel one read at a time (a queue in name only), or more
// than `depth`, which would have a caller's ring of `depth` buffers read into twice at once.
TEST_CASE("io ring: the most in flight reaches the depth and never passes it" *
          doctest::skip(!ring())) {
  REQUIRE(ring());
  TempDir tmp("engine_io_ring");
  const std::string path = join_path(tmp.path(), "depth.bin");
  const std::string data = pattern(1 << 20);
  REQUIRE(write_file(path, data) == Status::Ok);
  FileHandle file;
  REQUIRE(file.open(path) == Status::Ok);
  const test::QueuedReadsOn held;
  constexpr u32 k_count = 200;
  constexpr u64 k_span = 2000;
  for (const u32 depth : {1u, 2u, 4u, 16u, 128u, 1000u}) {
    CAPTURE(depth);
    ValidGroup g;
    fill_valid(g, file, k_count, k_span);
    QueuedReadStats stats;
    CHECK(read_queued(std::span<AsyncRangeRead>(g.requests.data(), g.requests.size()), depth,
                      nullptr, nullptr, &stats));
    CHECK(stats.requests == k_count);
    CHECK(stats.most_in_flight == std::min(depth, k_count));
    for (u32 i = 0; i < k_count; ++i)
      CHECK(std::string_view(g.dst).substr(u64{i} * k_span, k_span) ==
            std::string_view(data).substr(static_cast<usize>(g.requests[i].offset), k_span));
  }
}

namespace {

constexpr u32 k_ring_depth = 4;
constexpr u64 k_ring_span = 4096;
struct Staging {
  std::string buffers[k_ring_depth];
  Vector<AsyncRangeRead>* requests = nullptr;
  const std::string* data = nullptr;
  std::string copied;
  u32 wrong = 0;  // completions whose buffer did not hold their own request's bytes
  u32 next = 0;
  u32 out_of_turn = 0;
};
void copy_out(void* context, u32 index) noexcept {
  auto& s = *static_cast<Staging*>(context);
  const AsyncRangeRead& r = (*s.requests)[index];
  if (index != s.next++) ++s.out_of_turn;
  const std::string_view got(s.buffers[index % k_ring_depth].data(), r.read);
  if (got != std::string_view(*s.data).substr(static_cast<usize>(r.offset), r.read)) ++s.wrong;
  s.copied.append(got);
}

}  // namespace

// **Completions are handed over in the requests' order, each before its slot is read into again**
// — the rule the tile set's reader rests on: it reads every run into a ring of `depth` staging
// buffers and copies each out in its completion. Here 512 reads go through four buffers, from
// offsets that run backwards through the file so that no two reads of a buffer hold the same
// bytes. The kernel completes reads in its own order; **this case fails if the ring path issues
// request i + depth before it has run request i's completion** (the buffer then holds a later
// read's bytes when it is copied: `wrong` counts them and `copied` differs), or if it runs a
// completion when it arrives, not in its turn (`out_of_turn`).
TEST_CASE("io ring: a ring of depth buffers is copied out whole, each before it is reused" *
          doctest::skip(!ring())) {
  REQUIRE(ring());
  TempDir tmp("engine_io_ring");
  const std::string path = join_path(tmp.path(), "staging.bin");
  constexpr u32 k_count = 512;
  const std::string data = pattern(k_count * k_ring_span);
  REQUIRE(write_file(path, data) == Status::Ok);
  FileHandle file;
  REQUIRE(file.open(path) == Status::Ok);
  Staging staging;
  for (std::string& b : staging.buffers)
    b.assign(k_ring_span, k_untouched);
  Vector<AsyncRangeRead> requests;
  requests.resize(k_count);
  std::string expected;
  for (u32 i = 0; i < k_count; ++i) {
    requests[i].file = &file;
    requests[i].offset = u64{k_count - 1 - i} * k_ring_span;
    requests[i].bytes = k_ring_span;
    requests[i].dst = staging.buffers[i % k_ring_depth].data();
    expected.append(data, static_cast<usize>(requests[i].offset), k_ring_span);
  }
  staging.requests = &requests;
  staging.data = &data;
  const test::QueuedReadsOn held;
  QueuedReadStats stats;
  CHECK(read_queued(std::span<AsyncRangeRead>(requests.data(), requests.size()), k_ring_depth,
                    &copy_out, &staging, &stats));
  CHECK(stats.most_in_flight == k_ring_depth);
  CHECK(staging.next == k_count);
  CHECK(staging.out_of_turn == 0);
  CHECK(staging.wrong == 0);
  CHECK(staging.copied == expected);
}

// **A thread's ring is made once, kept, and closed with the thread.** On a thread of its own: no
// group with the switch off makes a ring; the first with it on makes one (one more descriptor);
// a second of the same depth and a shallower one make none and allocate nothing; a deeper group
// replaces the ring and does not add one; and when the thread has ended the process has the
// descriptors it had before. It fails when a ring is made a group, leaked when a deeper one is
// asked, or left open after its thread.
//
// What "allocates nothing" stands on: `mem::allocations_on_thread` counts the engine allocator's
// allocations on the thread, and the ring path makes none of any kind after the ring exists; the
// ring's own memory is the kernel's, mapped when the ring is made, which no allocation counter
// sees and the descriptor count stands in for.
TEST_CASE("io ring: a thread keeps one ring, grows it, and closes it when it ends" *
          doctest::skip(!ring())) {
  REQUIRE(ring());
  TempDir tmp("engine_io_ring");
  const std::string path = join_path(tmp.path(), "thread.bin");
  REQUIRE(write_file(path, pattern(1 << 20)) == Status::Ok);
  FileHandle file;
  REQUIRE(file.open(path) == Status::Ok);
  struct Seen {
    u32 start = 0, off = 0, first = 0, second = 0, shallower = 0, deeper = 0;
    u64 allocated = 0;
    bool ok = true;
  } seen;
  ValidGroup groups[5];
  for (ValidGroup& g : groups)
    fill_valid(g, file, 300, 1500);
  const test::QueuedReadsOn held;
  tunables::Tunable* tunable = held.tunable;
  const u32 before = open_descriptors();
  std::thread worker([&] {
    const auto read = [&](ValidGroup& g, u32 depth) {
      seen.ok =
          read_queued(std::span<AsyncRangeRead>(g.requests.data(), g.requests.size()), depth) &&
          seen.ok;
    };
    seen.start = open_descriptors();
    tunable->reset();  // off: `pread`, and no ring
    read(groups[0], 16);
    seen.off = open_descriptors();
    std::string error;
    seen.ok = tunable->set_from_text("on", &error) && seen.ok;
    read(groups[1], 16);
    seen.first = open_descriptors();
    const u64 allocations = mem::allocations_on_thread();
    read(groups[2], 16);
    read(groups[3], 5);
    seen.allocated = mem::allocations_on_thread() - allocations;
    seen.shallower = open_descriptors();
    read(groups[4], 200);
    seen.deeper = open_descriptors();
  });
  worker.join();
  CHECK(seen.ok);
  CHECK(seen.start == before);
  CHECK(seen.off == seen.start);
  CHECK(seen.first == seen.start + 1);
  CHECK(seen.allocated == 0);
  CHECK(seen.shallower == seen.first);
  CHECK(seen.deeper == seen.first);
  CHECK(open_descriptors() == before);
}

// **Reads of pages the cache does not hold, through a handle opened without waiting.** The file
// is written through and its pages dropped first (where the kernel honours the advice), so these
// reads do not complete inside the call that submits them, as every cached read does: their
// completions arrive later and in the device's order. The handle is `open_regular`'s, which is
// `O_NONBLOCK`: an older kernel answers such a read "would wait" and never queues it, and the
// request is then read by `read_at`, which waits (Linux 6.18, where this was written, queues it
// all the same, so that answer was met here only by forcing it). It fails when a late completion
// is handed over out of turn or lost, or when a refused read is reported as an error or left
// short.
TEST_CASE("io ring: a handle opened without waiting reads what pread reads" *
          doctest::skip(!ring())) {
  REQUIRE(ring());
  TempDir tmp("engine_io_ring");
  const std::string path = join_path(tmp.path(), "nowait.bin");
  constexpr u64 k_size = 2 * 1024 * 1024 + 123;
  REQUIRE(write_file(path, pattern(k_size)) == Status::Ok);
  Vector<Range> ranges;
  for (u32 i = 0; i < 64; ++i)
    ranges.push_back({(u64{i} * 104729u) % (k_size - 9000), 1 + (u64{i} * 131u) % 9000});
  ranges.push_back({k_size - 50, 4096});  // crossing the end
  const auto evict = [&] {
#if ENGINE_PLATFORM_LINUX
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    REQUIRE(fd >= 0);
    CHECK(::fsync(fd) == 0);
    CHECK(::posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED) == 0);
    ::close(fd);
#endif
  };
  for (const u32 depth : {1u, 8u, 64u}) {
    FileHandle file;
    REQUIRE(file.open_regular(path) == Status::Ok);
    evict();
    Sweep on;
    {
      const test::QueuedReadsOn held;
      run_sweep(on, file, ranges, depth);
    }
    Sweep off;
    run_sweep(off, file, ranges, depth);
    check_same(off, on, ranges, depth);
    CHECK(off.requests[0].complete());
    CHECK(off.requests[64].read == 50);
  }
}

namespace {

struct Nested {
  const FileHandle* file = nullptr;
  const std::string* data = nullptr;
  u32 groups = 0;
  u32 wrong = 0;
};
// A completion that reads a group of its own.
void read_inside(void* context, u32 index) noexcept {
  auto& n = *static_cast<Nested*>(context);
  if (index % 16 != 0) return;
  char dst[4][512];
  AsyncRangeRead inner[4];
  for (u32 k = 0; k < 4; ++k) {
    inner[k].file = n.file;
    inner[k].offset = u64{index} * 100 + k * 7000;
    inner[k].bytes = sizeof(dst[k]);
    inner[k].dst = dst[k];
  }
  if (!read_queued(std::span<AsyncRangeRead>(inner, 4), 4)) ++n.wrong;
  for (u32 k = 0; k < 4; ++k)
    if (std::string_view(dst[k], sizeof(dst[k])) !=
        std::string_view(*n.data).substr(static_cast<usize>(inner[k].offset), sizeof(dst[k])))
      ++n.wrong;
  ++n.groups;
}

}  // namespace

// **A completion may read a group of its own.** The thread's ring holds the outer group's reads
// while its completions run, so a group read from inside one goes by `pread` and leaves the ring
// alone. It fails when the inner group reaps the outer group's completions (the outer reads then
// never land, or land in the inner group's slots) or replaces the ring under them.
TEST_CASE("io ring: a completion that reads a group of its own disturbs neither" *
          doctest::skip(!ring())) {
  REQUIRE(ring());
  TempDir tmp("engine_io_ring");
  const std::string path = join_path(tmp.path(), "nested.bin");
  const std::string data = pattern(1 << 20);
  REQUIRE(write_file(path, data) == Status::Ok);
  FileHandle file;
  REQUIRE(file.open(path) == Status::Ok);
  const test::QueuedReadsOn held;
  ValidGroup g;
  fill_valid(g, file, 200, 3000);
  Nested nested{&file, &data};
  QueuedReadStats stats;
  CHECK(read_queued(std::span<AsyncRangeRead>(g.requests.data(), g.requests.size()), 16,
                    &read_inside, &nested, &stats));
  CHECK(stats.most_in_flight == 16);
  CHECK(nested.groups == 13);
  CHECK(nested.wrong == 0);
  for (u32 i = 0; i < 200; ++i)
    CHECK(std::string_view(g.dst).substr(u64{i} * 3000, 3000) ==
          std::string_view(data).substr(static_cast<usize>(g.requests[i].offset), 3000));
}
