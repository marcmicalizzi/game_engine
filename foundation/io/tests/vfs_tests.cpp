#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

#if !ENGINE_PLATFORM_WINDOWS
#include <sys/stat.h>  // mkfifo
#endif

using namespace engine;
using namespace engine::io;

// Scratch space is `engine::test::TempDir`: one unguessable directory per object, so a second
// copy of this binary cannot delete this one's fixtures (tests/support/test_temp_dir.h).
using TempDir = test::TempDir;

TEST_CASE("io: path helpers normalize and decompose") {
  CHECK(normalize_path("a\\b/./c/../d") == "a/b/d");
  CHECK(normalize_path("/a//b/") == "/a/b");
  CHECK(normalize_path("../x") == "../x");
  CHECK(normalize_path("a/../..") == "..");
  CHECK(normalize_path("/../a") == "/a");
  CHECK(normalize_path("") == ".");
  CHECK(normalize_path("./") == ".");
  CHECK(normalize_path("C:\\work\\..\\repo") == "C:/repo");
  CHECK(normalize_path("C:") == "C:/");
  CHECK(join_path("a/b", "c") == "a/b/c");
  CHECK(join_path("a/b", "../c") == "a/c");
  CHECK(join_path("a/b", "/abs") == "/abs");
  CHECK(join_path("", "x") == "x");
  CHECK(parent_path("a/b/c.json") == "a/b");
  CHECK(parent_path("c.json").empty());
  CHECK(parent_path("/c") == "/");
  CHECK(file_name("a/b/c.json") == "c.json");
  CHECK(file_name("c.json") == "c.json");
  CHECK(extension("a/b.tar.gz") == ".gz");
  CHECK(extension("a/.hidden").empty());
  CHECK(extension("a/noext").empty());
  CHECK(is_absolute_path("/x"));
  CHECK(is_absolute_path("D:\\x"));
  CHECK_FALSE(is_absolute_path("x/y"));
  CHECK(std::string_view(status_name(Status::NotFound)) == "not found");
}

TEST_CASE("io: a UNC path keeps its server and share through normalize_path and join_path") {
  // Folded to one leading slash, //server/share/x is /server/share/x: a directory on whichever
  // drive is current, which every caller then opened in place of the share.
  CHECK(normalize_path("//server/share/a/../b") == "//server/share/b");
  CHECK(normalize_path("\\\\server\\share\\a\\") == "//server/share/a");
  CHECK(normalize_path("//server/share/../../x") == "//server/share/x");
  CHECK(normalize_path("//server/share") == "//server/share");
  CHECK(join_path("//server/share", "x") == "//server/share/x");
  CHECK(join_path("//server/share/a", "../b") == "//server/share/b");
  CHECK(join_path("a/b", "//server/share/x") == "//server/share/x");
  CHECK(is_absolute_path("//server/share"));
  // One leading slash is still one.
  CHECK(normalize_path("/a//b") == "/a/b");
}

TEST_CASE("io: native read, write, stat, list, remove") {
  TempDir tmp("engine_io");
  const std::string file = join_path(tmp.path(), "sub/dir/hello.txt");
  std::string data;
  CHECK(read_file(file, data) == Status::NotFound);
  CHECK(make_directories(parent_path(file)) == Status::Ok);
  CHECK(write_file(file, "hello") == Status::Ok);
  CHECK(read_file(file, data) == Status::Ok);
  CHECK(data == "hello");
  CHECK(write_file_atomic(file, "world!") == Status::Ok);
  CHECK(read_file(file, data) == Status::Ok);
  CHECK(data == "world!");
  FileInfo info;
  CHECK(stat_file(file, info) == Status::Ok);
  CHECK(info.size == 6);
  CHECK_FALSE(info.is_directory);
  CHECK(info.modified_unix_ms > 1'600'000'000'000ll);
  CHECK(stat_file(parent_path(file), info) == Status::Ok);
  CHECK(info.is_directory);
  CHECK(stat_file(join_path(tmp.path(), "missing"), info) == Status::NotFound);
  CHECK(exists(file));
  CHECK_FALSE(exists(join_path(tmp.path(), "missing")));

  CHECK(write_file(join_path(tmp.path(), "sub/dir/b.txt"), "") == Status::Ok);
  Vector<DirEntry> entries;
  CHECK(list_directory(join_path(tmp.path(), "sub/dir"), entries) == Status::Ok);
  REQUIRE(entries.size() == 2);
  CHECK(entries[0].name == "b.txt");
  CHECK(entries[1].name == "hello.txt");
  CHECK(list_directory(join_path(tmp.path(), "sub"), entries) == Status::Ok);
  REQUIRE(entries.size() == 1);
  CHECK(entries[0].is_directory);
  CHECK(list_directory(file, entries) == Status::NotDirectory);
  CHECK(list_directory(join_path(tmp.path(), "nope"), entries) == Status::NotFound);

  CHECK(read_file(join_path(tmp.path(), "sub"), data) == Status::IsDirectory);
  CHECK(remove_file(join_path(tmp.path(), "sub")) == Status::IsDirectory);
  CHECK(remove_file(file) == Status::Ok);
  CHECK(remove_file(file) == Status::NotFound);
  CHECK(rename_path(join_path(tmp.path(), "sub/dir/b.txt"), join_path(tmp.path(), "sub/c.txt")) ==
        Status::Ok);
  CHECK(exists(join_path(tmp.path(), "sub/c.txt")));
  CHECK(remove_directory_recursive(join_path(tmp.path(), "sub")) == Status::Ok);
  CHECK_FALSE(exists(join_path(tmp.path(), "sub")));
  CHECK(remove_directory_recursive(join_path(tmp.path(), "sub")) == Status::NotFound);
  // No temporary files left behind by the atomic write.
  CHECK(list_directory(tmp.path(), entries) == Status::Ok);
  CHECK(entries.empty());
}

TEST_CASE("io: make_directories on a directory that is there, one that is not, and a file") {
  TempDir tmp("engine_io");
  const std::string deep = join_path(tmp.path(), "a/b/c");
  // Missing: every level made, as create_directories always did.
  CHECK(make_directories(deep) == Status::Ok);
  FileInfo info;
  REQUIRE(stat_file(deep, info) == Status::Ok);
  CHECK(info.is_directory);
  // There: Ok again, and nothing touched (the check that answers it without creating anything).
  CHECK(make_directories(deep) == Status::Ok);
  CHECK(make_directories(tmp.path()) == Status::Ok);
  // A file where a directory is asked for, at the leaf or on the way: refused as before, and the
  // file left alone.
  const std::string file = join_path(tmp.path(), "a/f.txt");
  REQUIRE(write_file(file, "x") == Status::Ok);
  CHECK(make_directories(file) != Status::Ok);
  CHECK(make_directories(join_path(file, "under")) != Status::Ok);
  std::string data;
  CHECK(read_file(file, data) == Status::Ok);
  CHECK(data == "x");
}

TEST_CASE("io: overwrite_file writes in place, cuts, grows, makes, and remakes when told") {
  TempDir tmp("engine_io");
  const std::string file = join_path(tmp.path(), "new/dir/file.json");
  std::string data;
  // Not there, nor its directory: made.
  CHECK(overwrite_file(file, "hello, world") == Status::Ok);
  CHECK(read_file(file, data) == Status::Ok);
  CHECK(data == "hello, world");
  // Shorter: the old tail is cut off, not left behind.
  CHECK(overwrite_file(file, "bye") == Status::Ok);
  CHECK(read_file(file, data) == Status::Ok);
  CHECK(data == "bye");
  // Longer, and empty.
  CHECK(overwrite_file(file, "a longer text than before") == Status::Ok);
  CHECK(read_file(file, data) == Status::Ok);
  CHECK(data == "a longer text than before");
  CHECK(overwrite_file(file, "") == Status::Ok);
  CHECK(read_file(file, data) == Status::Ok);
  CHECK(data.empty());
  // Told the old length of a large file whose length changes, it removes it and makes it again:
  // the same bytes either way, in both directions, and when the length it was told is wrong.
  const std::string big(20000, 'b');
  const std::string bigger(30000, 'c');
  CHECK(overwrite_file(file, big, 0) == Status::Ok);
  CHECK(read_file(file, data) == Status::Ok);
  CHECK(data == big);
  CHECK(overwrite_file(file, bigger, big.size()) == Status::Ok);
  CHECK(read_file(file, data) == Status::Ok);
  CHECK(data == bigger);
  CHECK(overwrite_file(file, big, bigger.size()) == Status::Ok);
  CHECK(read_file(file, data) == Status::Ok);
  CHECK(data == big);
  CHECK(overwrite_file(file, "small", 12345) == Status::Ok);
  CHECK(read_file(file, data) == Status::Ok);
  CHECK(data == "small");
  // A directory in the way is not a file.
  CHECK(overwrite_file(join_path(tmp.path(), "new"), "x") != Status::Ok);
  // Nothing else left in the directory: no temporaries, unlike a rename would need.
  Vector<DirEntry> entries;
  CHECK(list_directory(join_path(tmp.path(), "new/dir"), entries) == Status::Ok);
  REQUIRE(entries.size() == 1);
  CHECK(entries[0].name == "file.json");
}

namespace {

// Bytes that are not all alike, so a look that compared only lengths, or only the first of
// `publish_file`'s 64 KiB reads, would be caught.
std::string publish_pattern(usize n) {
  std::string out(n, '\0');
  for (usize i = 0; i < n; ++i)
    out[i] = static_cast<char>('a' + i % 23);
  return out;
}

// The temporaries a publish leaves beside its target in `dir`.
u32 temps_in(const std::string& dir) {
  Vector<DirEntry> entries;
  REQUIRE(list_directory(dir, entries) == Status::Ok);
  u32 n = 0;
  for (const DirEntry& e : entries) {
    if (e.name.ends_with(".tmp")) ++n;
  }
  return n;
}

}  // namespace

// **A publish over a held target** (roadmap F33; io.md, "Writing a file"). Held here as MSVC's
// runtime opens a file (an `ifstream` shares reading and writing, never deletion), which is what
// stops a rename on Windows, as F30's micromap case holds its pack. The same bytes there are the
// answer: kept, Ok, after the one refused rename. On POSIX a held file stops no rename, and the
// publish replaces it.
TEST_CASE("io: publish_file over a held target of the same bytes keeps it and leaves no temp") {
  TempDir tmp("engine_io");
  const std::string file = join_path(tmp.path(), "entry.bin");
  const std::string bytes = publish_pattern(100000);
  PublishReport report;
  REQUIRE(publish_file(file, bytes, &report) == Status::Ok);
  CHECK(report.renames == 1);
  CHECK_FALSE(report.kept);
  {
    std::ifstream holder(file, std::ios::binary);
    REQUIRE(holder.is_open());
    CHECK(publish_file(file, bytes, &report) == Status::Ok);
    CHECK(report.renames == 1);
#if ENGINE_PLATFORM_WINDOWS
    CHECK(report.kept);
#else
    CHECK_FALSE(report.kept);
#endif
    CHECK(temps_in(tmp.path()) == 0);
  }
  std::string data;
  REQUIRE(read_file(file, data) == Status::Ok);
  CHECK(data == bytes);
  CHECK(temps_in(tmp.path()) == 0);
}

// Other bytes there are not the answer: on Windows the publish is refused `k_publish_tries` times
// in all (a count, never a clock) and fails with the rename's status, the file there untouched;
// released, the other bytes replace it in one rename on every platform.
TEST_CASE("io: publish_file over a held target of other bytes retries to its bound, no temp left") {
  TempDir tmp("engine_io");
  const std::string file = join_path(tmp.path(), "entry.bin");
  const std::string first = publish_pattern(100000);
  std::string other = first;
  // The same length, and past the first 64 KiB read: only the bytes tell the two apart.
  other[99000] = other[99000] == 'a' ? 'b' : 'a';
  REQUIRE(publish_file(file, first) == Status::Ok);
  PublishReport report;
  {
    std::ifstream holder(file, std::ios::binary);
    REQUIRE(holder.is_open());
    const Status published = publish_file(file, other, &report);
    CHECK_FALSE(report.kept);
#if ENGINE_PLATFORM_WINDOWS
    CHECK(published != Status::Ok);
    CHECK(report.renames == k_publish_tries);
#else
    CHECK(published == Status::Ok);
    CHECK(report.renames == 1);
#endif
    CHECK(temps_in(tmp.path()) == 0);
  }
  std::string data;
  REQUIRE(read_file(file, data) == Status::Ok);
#if ENGINE_PLATFORM_WINDOWS
  CHECK(data == first);
#else
  CHECK(data == other);
#endif
  CHECK(publish_file(file, other, &report) == Status::Ok);
  CHECK(report.renames == 1);
  CHECK_FALSE(report.kept);
  REQUIRE(read_file(file, data) == Status::Ok);
  CHECK(data == other);
  CHECK(temps_in(tmp.path()) == 0);
}

// **A publish that never waits** (roadmap F52; io.md, "Writing a file"): what a tick's thread
// asks. Over a held file of other bytes it is one rename and the look, by count and never by a
// clock, then the rename's status with the file there untouched and no temporary; over a held file
// of the same bytes it is the success the waiting form gives; and with nobody holding the target
// it is the waiting form exactly. On POSIX a held file stops no rename, so only the last is seen.
TEST_CASE("io: publish_file that never waits tries one rename and the look, no temp left") {
  TempDir tmp("engine_io");
  const std::string file = join_path(tmp.path(), "entry.bin");
  const std::string first = publish_pattern(100000);
  std::string other = first;
  other[99000] = other[99000] == 'a' ? 'b' : 'a';
  PublishReport report;
  REQUIRE(publish_file(file, first, &report, PublishWait::never) == Status::Ok);
  CHECK(report.renames == 1);
  CHECK_FALSE(report.kept);
  {
    std::ifstream holder(file, std::ios::binary);
    REQUIRE(holder.is_open());
    CHECK(publish_file(file, first, &report, PublishWait::never) == Status::Ok);
    CHECK(report.renames == 1);
#if ENGINE_PLATFORM_WINDOWS
    CHECK(report.kept);
#else
    CHECK_FALSE(report.kept);
#endif
    const Status published = publish_file(file, other, &report, PublishWait::never);
    CHECK(report.renames == 1);
    CHECK_FALSE(report.kept);
#if ENGINE_PLATFORM_WINDOWS
    CHECK(published != Status::Ok);
#else
    CHECK(published == Status::Ok);
#endif
    CHECK(temps_in(tmp.path()) == 0);
  }
  std::string data;
  REQUIRE(read_file(file, data) == Status::Ok);
#if ENGINE_PLATFORM_WINDOWS
  CHECK(data == first);
#else
  CHECK(data == other);
#endif
  // Released: the next publish of the entry lands, which is what the failure left it to.
  CHECK(publish_file(file, other, &report, PublishWait::never) == Status::Ok);
  CHECK(report.renames == 1);
  REQUIRE(read_file(file, data) == Status::Ok);
  CHECK(data == other);
  CHECK(temps_in(tmp.path()) == 0);
}

// **A publish's stale temporaries** (roadmap F53; io.md, "Writing a file"): the sweep removes
// `temp_beside`'s shape for the suffix it is given, and only once it is older than the age; a
// target, another suffix's temporary, a name with no stem, one counter or a counter that is not
// digits are left. A shape read wrongly (the suffix ignored, one group taken for two) is caught
// by the names kept; an age read the wrong way round by the first sweep.
TEST_CASE("io: sweep_publish_temps removes a target's stale temporaries and nothing else") {
  TempDir tmp("engine_io");
  const char* removed[] = {"0123456789abcdef.clusters.4812.3.tmp", "a.clusters.7.80.tmp"};
  const char* kept[] = {"0123456789abcdef.clusters", "0123456789abcdef.tex.4812.3.tmp",
                        ".clusters.4812.3.tmp",      "0123456789abcdef.clusters.4812.tmp",
                        "a.clusters.7.x0.tmp",       "a.clusters.7.80.tmp.part"};
  for (const char* name : removed)
    REQUIRE(write_file(join_path(tmp.path(), name), "x") == Status::Ok);
  for (const char* name : kept)
    REQUIRE(write_file(join_path(tmp.path(), name), "x") == Status::Ok);
  // A directory of the shape is no publish's temporary, and is neither counted nor removed.
  const std::string shaped_dir = join_path(tmp.path(), "d.clusters.1.2.tmp");
  REQUIRE(make_directories(shaped_dir) == Status::Ok);
  FileInfo info;
  REQUIRE(stat_file(join_path(tmp.path(), removed[0]), info) == Status::Ok);
  // A minute old: another process's write may still be under way. The report says what the walk
  // saw (F54): every entry of the directory, and the files of the shape whatever their age.
  SweepReport report;
  CHECK(sweep_publish_temps(tmp.path(), ".clusters", info.modified_unix_ms + 60 * 1000,
                            k_publish_temp_age_ms, &report) == 0);
  CHECK(report.names == std::size(removed) + std::size(kept) + 1);
  CHECK(report.temps == 2);
  CHECK(report.removed == 0);
  CHECK(sweep_publish_temps(tmp.path(), ".clusters",
                            info.modified_unix_ms + k_publish_temp_age_ms + 60 * 1000,
                            k_publish_temp_age_ms, &report) == 2);
  CHECK(report.names == std::size(removed) + std::size(kept) + 1);
  CHECK(report.temps == 2);
  CHECK(report.removed == 2);
  for (const char* name : removed)
    CHECK_FALSE(exists(join_path(tmp.path(), name)));
  for (const char* name : kept)
    CHECK(exists(join_path(tmp.path(), name)));
  CHECK(exists(shaped_dir));
  CHECK(sweep_publish_temps(join_path(tmp.path(), "missing"), ".clusters", 0, k_publish_temp_age_ms,
                            &report) == 0);
  CHECK(report.names == 0);
}

// **The sweep on a folder of many names** (roadmap F54): 2,000 entries named as the cluster cache
// names them — more than one read of a directory returns, so the walk is held across its refills —
// and a few temporaries among them. The walk sees every name, finds exactly the temporaries and
// removes the stale ones, which is what the listing and sort it replaced found. The forest's
// 30,000 are the bench's (`io.sweep.*`): making that many files costs a Windows suite a minute.
TEST_CASE("io: sweep_publish_temps finds the few temporaries among many names") {
  TempDir tmp("engine_io");
  constexpr u32 k_entries = 2000;
  char name[64];
  for (u32 i = 0; i < k_entries; ++i) {
    std::snprintf(name, sizeof(name), "%016llx.clusters",
                  static_cast<unsigned long long>(i) * 0x9e3779b97f4a7c15ull);
    REQUIRE(write_file(join_path(tmp.path(), name), "") == Status::Ok);
  }
  const char* temps[] = {"0000000000000001.clusters.4812.3.tmp",
                         "ffffffffffffffff.clusters.99.12.tmp",
                         "8000000000000000.clusters.7.0.tmp"};
  for (const char* temp : temps)
    REQUIRE(write_file(join_path(tmp.path(), temp), "x") == Status::Ok);
  REQUIRE(write_file(join_path(tmp.path(), "8000000000000000.tex.7.0.tmp"), "x") == Status::Ok);
  FileInfo info;
  REQUIRE(stat_file(join_path(tmp.path(), temps[0]), info) == Status::Ok);
  SweepReport report;
  CHECK(sweep_publish_temps(tmp.path(), ".clusters",
                            info.modified_unix_ms + k_publish_temp_age_ms + 60 * 1000,
                            k_publish_temp_age_ms, &report) == 3);
  CHECK(report.names == k_entries + 4);
  CHECK(report.temps == 3);
  for (const char* temp : temps)
    CHECK_FALSE(exists(join_path(tmp.path(), temp)));
  CHECK(exists(join_path(tmp.path(), "8000000000000000.tex.7.0.tmp")));
  Vector<DirEntry> entries;
  REQUIRE(list_directory(tmp.path(), entries) == Status::Ok);
  CHECK(entries.size() == k_entries + 1);
}

// A publish that cannot write its temporary (no directory) tries no rename and leaves nothing.
TEST_CASE("io: publish_file into a missing directory fails at once and leaves nothing") {
  TempDir tmp("engine_io");
  PublishReport report;
  CHECK(publish_file(join_path(tmp.path(), "no/such/entry.bin"), "x", &report) != Status::Ok);
  CHECK(report.renames == 0);
  CHECK_FALSE(report.kept);
  Vector<DirEntry> entries;
  CHECK(list_directory(tmp.path(), entries) == Status::Ok);
  CHECK(entries.empty());
}

TEST_CASE("io: mounts resolve virtual paths and refuse escapes") {
  TempDir tmp("engine_io");
  Vfs vfs;
  CHECK(vfs.mount("content", join_path(tmp.path(), "content")) == Status::Ok);
  CHECK(vfs.mount("cache", join_path(tmp.path(), "cache"), /*writable=*/true) == Status::Ok);
  CHECK(vfs.mount("content", tmp.path()) == Status::AlreadyExists);
  CHECK(vfs.mount("Bad-Scheme", tmp.path()) == Status::InvalidPath);
  CHECK(vfs.mounts().size() == 2);
  REQUIRE(vfs.find_mount("cache") != nullptr);
  CHECK(vfs.find_mount("cache")->writable);

  std::string native;
  CHECK(vfs.resolve("content://levels/a.json", native) == Status::Ok);
  CHECK(native == join_path(tmp.path(), "content/levels/a.json"));
  CHECK(vfs.resolve("content://./levels//b.json", native) == Status::Ok);
  CHECK(native == join_path(tmp.path(), "content/levels/b.json"));
  CHECK(vfs.resolve("content://", native) == Status::Ok);
  CHECK(native == join_path(tmp.path(), "content"));
  CHECK(vfs.resolve("content://../secret", native) == Status::InvalidPath);
  CHECK(vfs.resolve("content://a/../../secret", native) == Status::InvalidPath);
  CHECK(vfs.resolve("content:///abs", native) == Status::InvalidPath);
  CHECK(vfs.resolve("content://C:/x", native) == Status::InvalidPath);
  CHECK(vfs.resolve("nope://x", native) == Status::UnknownMount);
  CHECK(vfs.resolve("content://x", native, /*for_write=*/true) == Status::ReadOnly);
  CHECK(vfs.resolve("cache://x", native, /*for_write=*/true) == Status::Ok);
  CHECK(vfs.resolve("relative\\native.txt", native) == Status::Ok);
  CHECK(native == "relative/native.txt");
  CHECK(vfs.resolve("", native) == Status::InvalidPath);

  // Writing through the writable mount creates directories and reads back.
  CHECK(vfs.write("cache://ddc/ab/cd.bin", "bytes") == Status::Ok);
  std::string data;
  CHECK(vfs.read("cache://ddc/ab/cd.bin", data) == Status::Ok);
  CHECK(data == "bytes");
  CHECK(vfs.exists("cache://ddc/ab/cd.bin"));
  CHECK_FALSE(vfs.exists("cache://ddc/ab/missing.bin"));
  CHECK(vfs.append("cache://logs/j.jsonl", "a\n") == Status::Ok);
  CHECK(vfs.append("cache://logs/j.jsonl", "b\n") == Status::Ok);
  CHECK(vfs.read("cache://logs/j.jsonl", data) == Status::Ok);
  CHECK(data == "a\nb\n");
  CHECK(vfs.append("content://j.jsonl", "x") == Status::ReadOnly);
  CHECK(vfs.write("content://x.txt", "no") == Status::ReadOnly);
  Vector<DirEntry> entries;
  CHECK(vfs.list("cache://ddc", entries) == Status::Ok);
  REQUIRE(entries.size() == 1);
  CHECK(entries[0].name == "ab");
  FileInfo info;
  CHECK(vfs.stat("cache://ddc/ab/cd.bin", info) == Status::Ok);
  CHECK(info.size == 5);
  CHECK(vfs.remove("cache://ddc/ab/cd.bin") == Status::Ok);
  CHECK_FALSE(vfs.exists("cache://ddc/ab/cd.bin"));
  CHECK(vfs.unmount("cache"));
  CHECK_FALSE(vfs.unmount("cache"));
  CHECK(vfs.resolve("cache://x", native) == Status::UnknownMount);
}

TEST_CASE("io: asynchronous reads complete on the job system") {
  TempDir tmp("engine_io");
  constexpr int k_files = 6;
  AsyncRead requests[k_files + 1];
  for (int i = 0; i < k_files; ++i) {
    requests[i].path = join_path(tmp.path(), "f" + std::to_string(i) + ".txt");
    REQUIRE(write_file(requests[i].path, std::string(static_cast<usize>(i) * 1000, 'x')) ==
            Status::Ok);
  }
  requests[k_files].path = join_path(tmp.path(), "missing.txt");

  jobs::JobSystemConfig config;
  config.performance_workers = 2;
  config.efficiency_workers = 2;
  config.pin_threads = false;
  jobs::JobSystem js(config);
  for (AsyncRead& r : requests)
    read_async(js, r);
  CHECK_FALSE(wait_all(js, requests));  // the missing file fails
  for (int i = 0; i < k_files; ++i) {
    CHECK(requests[i].done());
    CHECK(requests[i].status == Status::Ok);
    CHECK(requests[i].data.size() == static_cast<usize>(i) * 1000);
  }
  CHECK(requests[k_files].status == Status::NotFound);
  CHECK(wait_all(js, std::span<AsyncRead>(requests, k_files)));
}

// ---- ranged reads ------------------------------------------------------------------------------

namespace {

// A pattern whose every byte is a function of its offset, so a range read that lands at the wrong
// place is caught by its contents and not only by its length.
std::string range_fixture(usize bytes) {
  std::string out(bytes, '\0');
  for (usize i = 0; i < bytes; ++i)
    out[i] = static_cast<char>((i * 31u + 7u) & 0xFFu);
  return out;
}

}  // namespace

TEST_CASE("io: a file handle reads byte ranges, short at the end and empty past it") {
  TempDir tmp("engine_io");
  const std::string path = join_path(tmp.path(), "ranges.bin");
  const std::string data = range_fixture(100000);
  REQUIRE(write_file(path, data) == Status::Ok);

  FileHandle file;
  REQUIRE(file.open(path) == Status::Ok);
  CHECK(file.valid());
  CHECK(file.size() == data.size());
  CHECK(file.path() == path);

  std::string buffer(4096, '\1');
  u64 read = 0;
  // A range out of the middle: the bytes are the file's, and nothing past the range is touched.
  CHECK(file.read_at(1234, buffer.data(), 1000, read) == Status::Ok);
  CHECK(read == 1000);
  CHECK(std::string_view(buffer).substr(0, 1000) == std::string_view(data).substr(1234, 1000));
  CHECK(buffer[1000] == '\1');

  // The first and the last byte, which is where an off-by-one in the offset arithmetic shows.
  CHECK(file.read_at(0, buffer.data(), 1, read) == Status::Ok);
  CHECK(read == 1);
  CHECK(buffer[0] == data[0]);
  CHECK(file.read_at(data.size() - 1, buffer.data(), 1, read) == Status::Ok);
  CHECK(read == 1);
  CHECK(buffer[0] == data.back());

  // **Past the end is short, not a failure.** A caller that wanted the whole range compares
  // `read` against what it asked for; one reading "the rest of the file" needs no stat first.
  CHECK(file.read_at(data.size() - 10, buffer.data(), 4096, read) == Status::Ok);
  CHECK(read == 10);
  CHECK(file.read_at(data.size(), buffer.data(), 4096, read) == Status::Ok);
  CHECK(read == 0);
  CHECK(file.read_at(data.size() + 1000, buffer.data(), 4096, read) == Status::Ok);
  CHECK(read == 0);

  // A zero-length read is Ok and touches nothing, so a caller with an empty section — which is
  // what an unskinned mesh's binding stream is — needs no special case.
  CHECK(file.read_at(0, nullptr, 0, read) == Status::Ok);
  CHECK(read == 0);

  // Moved, the handle keeps reading and the source is closed.
  FileHandle moved = std::move(file);
  CHECK_FALSE(file.valid());
  CHECK(moved.valid());
  CHECK(moved.read_at(50, buffer.data(), 8, read) == Status::Ok);
  CHECK(read == 8);
  CHECK(std::string_view(buffer).substr(0, 8) == std::string_view(data).substr(50, 8));
  moved.close();
  CHECK_FALSE(moved.valid());
  CHECK(moved.read_at(0, buffer.data(), 8, read) == Status::InvalidArgument);

  FileHandle missing;
  CHECK(missing.open(join_path(tmp.path(), "nothing.bin")) == Status::NotFound);

  // The one-shot form, for a caller with one range and no job system.
  CHECK(read_file_range(path, 900, buffer.data(), 64, read) == Status::Ok);
  CHECK(read == 64);
  CHECK(std::string_view(buffer).substr(0, 64) == std::string_view(data).substr(900, 64));
  CHECK(read_file_range(join_path(tmp.path(), "nothing.bin"), 0, buffer.data(), 8, read) ==
        Status::NotFound);
}

// `open_regular` (protocol.md, "What it costs"): a reader of a path someone else named opens only a
// regular file and never waits at the open. A FIFO with no writer blocks a plain `open` until one
// appears, which held a host's dispatch for as long; here it is refused unread, at once.
TEST_CASE("io: open_regular opens a regular file and refuses anything else without waiting") {
  TempDir tmp("engine_io");
  const std::string path = join_path(tmp.path(), "plain.bin");
  REQUIRE(write_file(path, std::string("twelve bytes")) == Status::Ok);
  FileHandle file;
  REQUIRE(file.open_regular(path) == Status::Ok);
  CHECK(file.size() == 12);
  std::string buffer(16, '\0');
  u64 read = 0;
  CHECK(file.read_at(0, buffer.data(), 16, read) == Status::Ok);
  CHECK(read == 12);
  CHECK(buffer.substr(0, 12) == "twelve bytes");

  REQUIRE(make_directories(join_path(tmp.path(), "folder")) == Status::Ok);
  CHECK(file.open_regular(join_path(tmp.path(), "folder")) == Status::IsDirectory);
  CHECK_FALSE(file.valid());
  CHECK(file.open_regular(join_path(tmp.path(), "nothing.bin")) == Status::NotFound);
#if ENGINE_PLATFORM_WINDOWS
  // The null device opens with CreateFileW and is a character device, not a file on a disk.
  CHECK(file.open_regular("NUL") == Status::NotRegular);
  CHECK_FALSE(file.valid());
#else
  const std::string fifo = join_path(tmp.path(), "pipe");
  REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
  CHECK(file.open_regular(fifo) == Status::NotRegular);  // returns: nobody ever writes to it
  CHECK_FALSE(file.valid());
#endif
}

TEST_CASE("io: many ranges of one file read concurrently on the efficiency pool") {
  TempDir tmp("engine_io");
  const std::string path = join_path(tmp.path(), "concurrent.bin");
  const std::string data = range_fixture(1 << 20);
  REQUIRE(write_file(path, data) == Status::Ok);

  FileHandle file;
  REQUIRE(file.open(path) == Status::Ok);

  jobs::JobSystemConfig config;
  config.performance_workers = 2;
  config.efficiency_workers = 2;
  config.pin_threads = false;
  jobs::JobSystem js(config);

  // 128 scattered ranges of one handle through one counter. Scattered rather than sequential
  // because that is what makes a shared file position visible: with one, a read that ran between
  // another read's seek and its transfer would come back with the wrong bytes.
  constexpr u32 k_count = 128;
  constexpr u64 k_span = 3000;
  Vector<AsyncRangeRead> requests;
  std::string dst(k_count * k_span, '\0');
  requests.resize(k_count);
  for (u32 i = 0; i < k_count; ++i) {
    requests[i].file = &file;
    requests[i].offset = (u64{i} * 7919u) % (data.size() - k_span);
    requests[i].bytes = k_span;
    requests[i].dst = dst.data() + u64{i} * k_span;
  }
  jobs::Counter counter;
  read_ranges_async(js, std::span<AsyncRangeRead>(requests.data(), requests.size()), counter);
  js.wait(counter);
  CHECK(counter.done());
  for (u32 i = 0; i < k_count; ++i) {
    CHECK(requests[i].complete());
    CHECK_MESSAGE(std::string_view(dst).substr(u64{i} * k_span, k_span) ==
                      std::string_view(data).substr(static_cast<usize>(requests[i].offset), k_span),
                  "range " << i << " at " << requests[i].offset);
  }

  // A read past the end through the same path is short and therefore not complete, and a request
  // naming no file is refused rather than taking a worker down with it.
  AsyncRangeRead tail[2];
  tail[0].file = &file;
  tail[0].offset = data.size() - 100;
  tail[0].bytes = 4096;
  tail[0].dst = dst.data();
  tail[1].bytes = 16;
  tail[1].dst = dst.data();
  jobs::Counter tail_counter;
  read_ranges_async(js, std::span<AsyncRangeRead>(tail, 2), tail_counter);
  js.wait(tail_counter);
  CHECK(tail[0].status == Status::Ok);
  CHECK(tail[0].read == 100);
  CHECK_FALSE(tail[0].complete());
  CHECK(tail[1].status == Status::InvalidArgument);
}

// ---- queued reads (W54) ------------------------------------------------------------------------

namespace {

struct Order {
  Vector<u32> seen;
};
void note(void* context, u32 index) noexcept {
  static_cast<Order*>(context)->seen.push_back(index);
}

}  // namespace

// **A deep queue from one thread** (io.md, "Queued reads"): 128 scattered ranges of one handle
// with up to `depth` in flight, each checked against the offset that produced it, completed in the
// requests' order at every depth; a request naming no file fails alone.
TEST_CASE("io: queued reads land every range at every depth, in order") {
  TempDir tmp("engine_io");
  const std::string path = join_path(tmp.path(), "queued.bin");
  const std::string data = range_fixture(1 << 20);
  REQUIRE(write_file(path, data) == Status::Ok);
  FileHandle file;
  REQUIRE(file.open(path) == Status::Ok);
  CHECK_FALSE(file.unbuffered());
  constexpr u32 k_count = 128;
  constexpr u64 k_span = 3000;
  for (const u32 depth : {1u, 8u, 32u, 128u, 1000u}) {
    Vector<AsyncRangeRead> requests;
    requests.resize(k_count + 1);
    std::string dst((k_count + 1) * k_span, '\0');
    for (u32 i = 0; i < k_count; ++i) {
      requests[i].file = &file;
      requests[i].offset = (u64{i} * 7919u) % (data.size() - k_span);
      requests[i].bytes = k_span;
      requests[i].dst = dst.data() + u64{i} * k_span;
    }
    requests[k_count].bytes = 16;  // no file
    requests[k_count].dst = dst.data();
    Order order;
    QueuedReadStats stats;
    CHECK_FALSE(read_queued(std::span<AsyncRangeRead>(requests.data(), requests.size()), depth,
                            &note, &order, &stats));
    CHECK(stats.requests == k_count + 1);
    CHECK(stats.most_in_flight >= 1);
    CHECK(stats.most_in_flight <= std::min(depth, k_count + 1));
    REQUIRE(order.seen.size() == k_count + 1);
    for (u32 i = 0; i <= k_count; ++i)
      CHECK(order.seen[i] == i);
    for (u32 i = 0; i < k_count; ++i) {
      CHECK(requests[i].complete());
      CHECK_MESSAGE(
          std::string_view(dst).substr(u64{i} * k_span, k_span) ==
              std::string_view(data).substr(static_cast<usize>(requests[i].offset), k_span),
          "depth " << depth << ", range " << i << " at " << requests[i].offset);
    }
    CHECK(requests[k_count].status == Status::InvalidArgument);
  }
  // Past the end is short, as `read_at` is; a zero-length request is complete and reads nothing.
  AsyncRangeRead tail[2];
  std::string small(4096, '\0');
  tail[0].file = &file;
  tail[0].offset = data.size() - 100;
  tail[0].bytes = 4096;
  tail[0].dst = small.data();
  tail[1].file = &file;
  tail[1].offset = 5;
  CHECK_FALSE(read_queued(std::span<AsyncRangeRead>(tail, 2), 4));
  CHECK(tail[0].status == Status::Ok);
  CHECK(tail[0].read == 100);
  CHECK(tail[1].complete());
  CHECK(tail[1].read == 0);
}

namespace {

constexpr u32 k_ring_depth = 4;
constexpr u64 k_ring_span = 4000;
struct Ring {
  std::string buffers[k_ring_depth];
  Vector<AsyncRangeRead>* requests = nullptr;
  std::string copied;
};
void copy_out(void* context, u32 index) noexcept {
  auto& r = *static_cast<Ring*>(context);
  r.copied.append(r.buffers[index % k_ring_depth].data(), (*r.requests)[index].read);
}

}  // namespace

// **A ring of `depth` buffers serves any number of requests**: request i + depth is issued only
// after request i's completion ran, so the completion may copy out of the buffer the next request
// will read into.
TEST_CASE("io: a queued read's buffer is reusable depth requests on") {
  TempDir tmp("engine_io");
  const std::string path = join_path(tmp.path(), "ring.bin");
  const std::string data = range_fixture(256 * 1024);
  REQUIRE(write_file(path, data) == Status::Ok);
  FileHandle file;
  REQUIRE(file.open(path) == Status::Ok);
  constexpr u32 k_count = 64;
  Ring ring;
  for (std::string& b : ring.buffers)
    b.assign(k_ring_span, '\0');
  Vector<AsyncRangeRead> requests;
  requests.resize(k_count);
  for (u32 i = 0; i < k_count; ++i) {
    requests[i].file = &file;
    requests[i].offset = u64{i} * k_ring_span;
    requests[i].bytes = k_ring_span;
    requests[i].dst = ring.buffers[i % k_ring_depth].data();
  }
  ring.requests = &requests;
  CHECK(read_queued(std::span<AsyncRangeRead>(requests.data(), requests.size()), k_ring_depth,
                    &copy_out, &ring));
  CHECK(ring.copied == std::string_view(data).substr(0, k_count * k_ring_span));
}

// **Unbuffered reads**: aligned ranges read through the device and not the cache, the same bytes;
// a misaligned offset, length or destination is refused alone, never read wrong. A file system
// that cannot read unbuffered (a container's overlay) refuses at open, and the case says so.
TEST_CASE("io: an unbuffered handle reads aligned ranges and refuses misaligned ones") {
  TempDir tmp("engine_io");
  const std::string path = join_path(tmp.path(), "direct.bin");
  const std::string data = range_fixture(64 * 1024 + 300);
  REQUIRE(write_file(path, data) == Status::Ok);
  FileHandle file;
  const Status opened = file.open(path, ReadMode::unbuffered);
  if (opened != Status::Ok) {
    MESSAGE("this file system does not read unbuffered: " << status_name(opened));
    return;
  }
  CHECK(file.unbuffered());
  constexpr u64 a = k_unbuffered_alignment;
  // An aligned buffer: over-allocated and rounded up.
  std::string storage(9 * a, '\0');
  const auto base = reinterpret_cast<std::uintptr_t>(storage.data());
  char* dst = storage.data() + ((a - base % a) % a);
  AsyncRangeRead r[4];
  r[0].file = &file;  // two sectors from the second
  r[0].offset = a;
  r[0].bytes = 2 * a;
  r[0].dst = dst;
  r[1].file = &file;  // the last sectors, running past the end: short, to the byte
  r[1].offset = 16 * a;
  r[1].bytes = 2 * a;
  r[1].dst = dst + 2 * a;
  r[2].file = &file;  // a misaligned offset
  r[2].offset = 100;
  r[2].bytes = a;
  r[2].dst = dst + 4 * a;
  r[3].file = &file;  // a misaligned destination
  r[3].offset = 0;
  r[3].bytes = a;
  r[3].dst = dst + 4 * a + 1;
  CHECK_FALSE(read_queued(std::span<AsyncRangeRead>(r, 4), 4));
  CHECK(r[0].complete());
  CHECK(std::string_view(dst, 2 * a) == std::string_view(data).substr(a, 2 * a));
  CHECK(r[1].status == Status::Ok);
  CHECK(r[1].read == data.size() - 16 * a);
  CHECK(std::string_view(dst + 2 * a, r[1].read) == std::string_view(data).substr(16 * a));
  CHECK(r[2].status == Status::InvalidArgument);
  CHECK(r[3].status == Status::InvalidArgument);
  u64 got = 0;
  CHECK(file.read_at(3, dst, a, got) == Status::InvalidArgument);
  CHECK(file.read_at(0, dst, a, got) == Status::Ok);
  CHECK(got == a);
  CHECK(std::string_view(dst, a) == std::string_view(data).substr(0, a));
}
