#include <core/base/assert.h>
#include <core/log/log.h>
#include <core/time/time.h>
#include <foundation/io/roots.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <system_error>
#include <thread>
#include <utility>

#if ENGINE_PLATFORM_WINDOWS
#include <fcntl.h>  // _O_WRONLY, _O_CREAT, _O_BINARY, _O_NOINHERIT (overwrite_file)
#include <io.h>     // _wsopen_s, _write, _chsize_s, _close
#include <process.h>
#include <share.h>     // _SH_DENYNO
#include <sys/stat.h>  // _S_IREAD, _S_IWRITE
// The ranged reads below are the one place this module needs the OS directly: positional,
// concurrency-safe reads are `ReadFile` with an `OVERLAPPED` offset on Windows and `pread` on
// POSIX, and the standard library has neither.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

// The kernel's ring (io_uring), which `read_queued` reads through on Linux behind `io.queued_reads`
// (roadmap W54): the kernel's own header and its three system calls, no wrapper library.
#if ENGINE_PLATFORM_LINUX && __has_include(<linux/io_uring.h>)
#define ENGINE_IO_RING 1
#include <linux/io_uring.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#else
#define ENGINE_IO_RING 0
#endif

namespace engine::io {

namespace fs = std::filesystem;

namespace {

fs::path to_path(std::string_view utf8) {
  return fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string from_path(const fs::path& p) {
  const std::u8string s = p.u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

Status status_from(const std::error_code& ec) noexcept {
  if (!ec) return Status::Ok;
  const std::error_condition cond = ec.default_error_condition();
  if (cond == std::errc::no_such_file_or_directory) return Status::NotFound;
  if (cond == std::errc::permission_denied || cond == std::errc::operation_not_permitted) {
    return Status::PermissionDenied;
  }
  if (cond == std::errc::is_a_directory) return Status::IsDirectory;
  if (cond == std::errc::not_a_directory) return Status::NotDirectory;
  if (cond == std::errc::file_exists) return Status::AlreadyExists;
  if (cond == std::errc::invalid_argument) return Status::InvalidPath;
  return Status::IoError;
}

Status status_from_errno(int err) noexcept {
  switch (err) {
    case ENOENT: return Status::NotFound;
    case EACCES: return Status::PermissionDenied;
    case EISDIR: return Status::IsDirectory;
    case ENOTDIR: return Status::NotDirectory;
    case EEXIST: return Status::AlreadyExists;
    case EINVAL: return Status::InvalidPath;
    default: return Status::IoError;
  }
}

std::FILE* open_file(const fs::path& p, const char* mode) {
  std::FILE* f = nullptr;
#if ENGINE_PLATFORM_WINDOWS
  wchar_t wmode[8] = {};
  for (usize i = 0; mode[i] != '\0' && i < 7; ++i)
    wmode[i] = static_cast<wchar_t>(mode[i]);
  (void)_wfopen_s(&f, p.c_str(), wmode);
#else
  f = std::fopen(p.c_str(), mode);
#endif
  return f;
}

Status read_into(const fs::path& p, std::string& out) {
  std::error_code ec;
  if (fs::is_directory(p, ec)) return Status::IsDirectory;
  std::FILE* f = open_file(p, "rb");
  if (f == nullptr) return status_from_errno(errno);
  out.clear();
  const u64 size = fs::file_size(p, ec);
  if (!ec && size < (u64{1} << 40)) out.reserve(static_cast<usize>(size));
  char buf[64 * 1024];
  for (;;) {
    const usize n = std::fread(buf, 1, sizeof(buf), f);
    if (n > 0) out.append(buf, n);
    if (n < sizeof(buf)) break;
  }
  const bool failed = std::ferror(f) != 0;
  std::fclose(f);
  return failed ? Status::IoError : Status::Ok;
}

Status write_to(const fs::path& p, std::string_view data) {
  std::FILE* f = open_file(p, "wb");
  if (f == nullptr) return status_from_errno(errno);
  bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
  ok = std::fflush(f) == 0 && ok;
  ok = std::fclose(f) == 0 && ok;
  return ok ? Status::Ok : Status::IoError;
}

std::atomic<u32> g_temp_counter{0};

u32 process_id() noexcept {
#if ENGINE_PLATFORM_WINDOWS
  return static_cast<u32>(::_getpid());
#else
  return static_cast<u32>(::getpid());
#endif
}

// `<target>.<pid>.<counter>.tmp`: the temporary `write_file_atomic` and `publish_file` write
// beside their target. gfx's pipeline cache recognizes a killed process's by this shape
// (pipeline_cache.cpp, `is_cache_temp`), so it is one function and one shape.
std::string temp_beside(std::string_view native_path) {
  std::string temp_name(native_path);
  temp_name.push_back('.');
  temp_name.append(std::to_string(process_id()));
  temp_name.push_back('.');
  temp_name.append(std::to_string(g_temp_counter.fetch_add(1, std::memory_order_relaxed)));
  temp_name.append(".tmp");
  return temp_name;
}

bool valid_scheme(std::string_view scheme) noexcept {
  if (scheme.empty()) return false;
  for (const char c : scheme) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    if (!ok) return false;
  }
  return true;
}

}  // namespace

const char* status_name(Status status) noexcept {
  switch (status) {
    case Status::Ok: return "ok";
    case Status::NotFound: return "not found";
    case Status::PermissionDenied: return "permission denied";
    case Status::InvalidPath: return "invalid path";
    case Status::UnknownMount: return "unknown mount";
    case Status::ReadOnly: return "read-only mount";
    case Status::IsDirectory: return "is a directory";
    case Status::NotDirectory: return "not a directory";
    case Status::AlreadyExists: return "already exists";
    case Status::IoError: return "i/o error";
    case Status::InvalidArgument: return "invalid argument";
    case Status::NotRegular: return "not a regular file";
  }
  return "?";
}

// ---- path helpers ----------------------------------------------------------------------------

bool is_absolute_path(std::string_view path) noexcept {
  if (path.empty()) return false;
  if (path[0] == '/' || path[0] == '\\') return true;
  const bool drive = path.size() >= 2 && path[1] == ':' &&
                     ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z'));
  return drive;
}

std::string normalize_path(std::string_view path) {
  std::string out;
  usize i = 0;
  // Drive prefix.
  if (path.size() >= 2 && path[1] == ':' &&
      ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z'))) {
    out.push_back(path[0]);
    out.push_back(':');
    i = 2;
  }
  const auto separator = [](char c) noexcept { return c == '/' || c == '\\'; };
  // A UNC path's `//server/share` is its root and is kept whole: folded to one slash it would be
  // `/server/share`, a directory on whichever drive is current, and `..` never climbs above the
  // share, as it never climbs above `/` or `C:/`.
  const bool unc = i == 0 && path.size() >= 2 && separator(path[0]) && separator(path[1]);
  const bool rooted = unc || (i < path.size() && separator(path[i]));
  if (unc) {
    out = "//";
  } else if (rooted) {
    out.push_back('/');
  }

  Vector<std::string_view> parts;
  usize start = i;
  for (usize k = i; k <= path.size(); ++k) {
    if (k == path.size() || path[k] == '/' || path[k] == '\\') {
      const std::string_view part = path.substr(start, k - start);
      start = k + 1;
      if (part.empty() || part == ".") continue;
      if (part == "..") {
        if (!parts.empty() && parts.back() != ".." && !(unc && parts.size() <= 2)) {
          parts.pop_back();
        } else if (!rooted) {
          parts.push_back(part);
        }
        continue;
      }
      parts.push_back(part);
    }
  }
  for (u32 k = 0; k < parts.size(); ++k) {
    if (k > 0) out.push_back('/');
    out.append(parts[k]);
  }
  if (out.empty()) return ".";
  if (out.size() == 2 && out[1] == ':') out.push_back('/');  // "C:" -> "C:/"
  return out;
}

std::string join_path(std::string_view base, std::string_view relative) {
  if (relative.empty()) return normalize_path(base);
  if (is_absolute_path(relative) || base.empty()) return normalize_path(relative);
  std::string joined(base);
  joined.push_back('/');
  joined.append(relative);
  return normalize_path(joined);
}

std::string_view parent_path(std::string_view path) noexcept {
  const usize slash = path.find_last_of("/\\");
  if (slash == std::string_view::npos) return {};
  if (slash == 0) return path.substr(0, 1);
  return path.substr(0, slash);
}

std::string_view file_name(std::string_view path) noexcept {
  const usize slash = path.find_last_of("/\\");
  return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

std::string_view extension(std::string_view path) noexcept {
  const std::string_view name = file_name(path);
  const usize dot = name.find_last_of('.');
  if (dot == std::string_view::npos || dot == 0) return {};
  return name.substr(dot);
}

// ---- native operations -----------------------------------------------------------------------

Status read_file(std::string_view native_path, std::string& out) {
  return read_into(to_path(native_path), out);
}

Status write_file(std::string_view native_path, std::string_view data) {
  return write_to(to_path(native_path), data);
}

Status write_file_atomic(std::string_view native_path, std::string_view data) {
  const fs::path target = to_path(native_path);
  const fs::path temp = to_path(temp_beside(native_path));
  const Status written = write_to(temp, data);
  if (written != Status::Ok) {
    std::error_code ignored;
    fs::remove(temp, ignored);
    return written;
  }
  // Replacing a file that another process wrote moments ago can fail transiently on Windows
  // (an indexer or scanner still holds it); retry briefly before giving up.
  std::error_code ec;
  for (int attempt = 0;; ++attempt) {
    fs::rename(temp, target, ec);
    if (!ec) return Status::Ok;
    const Status s = status_from(ec);
    if ((s != Status::PermissionDenied && s != Status::IoError) || attempt >= 40) {
      std::error_code ignored;
      fs::remove(temp, ignored);
      return s;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

namespace {

// `publish_file`'s waits between renames, short first (F33's decision): a brief hold, the common
// one, costs what `write_file_atomic`'s 5 ms cadence cost, and the worst case (160 ms) is under its
// 200 ms, since one caller publishes on the walker's tick (F52).
constexpr u32 k_publish_waits_ms[] = {5, 5, 10, 20, 40, 80};
static_assert(std::size(k_publish_waits_ms) + 1 == k_publish_tries,
              "a publish tries one rename more than it waits");

// Whether the file at `native_path` holds exactly `data`. Read through a `FileHandle`, which
// shares reading, writing and deletion, so whoever holds the file does not stop the look; a file
// that will not open, or is another length, is not it.
bool holds_bytes(std::string_view native_path, std::string_view data) {
  FileHandle file;
  if (file.open(native_path) != Status::Ok || file.size() != data.size()) return false;
  char buf[64 * 1024];
  u64 at = 0;
  while (at < data.size()) {
    const u64 want = std::min<u64>(sizeof(buf), data.size() - at);
    u64 got = 0;
    if (file.read_at(at, buf, want, got) != Status::Ok || got != want) return false;
    if (std::memcmp(buf, data.data() + at, static_cast<usize>(want)) != 0) return false;
    at += want;
  }
  return true;
}

}  // namespace

Status publish_file(std::string_view native_path, std::string_view data, PublishReport* report) {
  PublishReport local;
  PublishReport& out = report != nullptr ? *report : local;
  out = PublishReport{};
  const fs::path target = to_path(native_path);
  const fs::path temp = to_path(temp_beside(native_path));
  const Status written = write_to(temp, data);
  if (written != Status::Ok) {
    std::error_code ignored;
    fs::remove(temp, ignored);
    return written;
  }
  // F30's rule, for any target whose bytes are its key's answer: a rename refused because the file
  // there is held (`PermissionDenied` or `IoError`, as `write_file_atomic` reads it) is a success
  // when that file is these bytes, and is otherwise tried again within the bound. The look comes
  // after a refusal and never before, so an unheld publish costs what `write_file_atomic` costs.
  for (u32 attempt = 1;; ++attempt) {
    out.renames = attempt;
    std::error_code ec;
    fs::rename(temp, target, ec);
    if (!ec) return Status::Ok;
    const Status s = status_from(ec);
    const bool held = s == Status::PermissionDenied || s == Status::IoError;
    if (held && holds_bytes(native_path, data)) {
      out.kept = true;
      std::error_code ignored;
      fs::remove(temp, ignored);
      return Status::Ok;
    }
    if (!held || attempt >= k_publish_tries) {
      std::error_code ignored;
      fs::remove(temp, ignored);
      return s;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(k_publish_waits_ms[attempt - 1]));
  }
}

namespace {

// `<name><suffix>.<digits>.<digits>.tmp` with `<name>` not empty: `temp_beside`'s shape for a
// target whose name ends in `suffix`.
bool is_publish_temp(std::string_view name, std::string_view suffix) noexcept {
  constexpr std::string_view k_tail = ".tmp";
  if (!name.ends_with(k_tail)) return false;
  name.remove_suffix(k_tail.size());
  for (u32 part = 0; part < 2; ++part) {
    const usize dot = name.rfind('.');
    if (dot == std::string_view::npos || dot + 1 == name.size()) return false;
    for (const char c : name.substr(dot + 1)) {
      if (c < '0' || c > '9') return false;
    }
    name = name.substr(0, dot);
  }
  return name.size() > suffix.size() && name.ends_with(suffix);
}

}  // namespace

u32 sweep_publish_temps(std::string_view dir, std::string_view suffix, i64 now_unix_ms,
                        i64 age_ms) {
  Vector<DirEntry> entries;
  if (dir.empty() || list_directory(dir, entries) != Status::Ok) return 0;
  u32 removed = 0;
  for (const DirEntry& entry : entries) {
    if (entry.is_directory || !is_publish_temp(entry.name, suffix)) continue;
    const std::string path = join_path(dir, entry.name);
    FileInfo info;
    if (stat_file(path, info) != Status::Ok) continue;
    if (now_unix_ms - info.modified_unix_ms <= age_ms) continue;
    if (remove_file(path) == Status::Ok) ++removed;
  }
  return removed;
}

Status append_file(std::string_view native_path, std::string_view data) {
  std::FILE* f = open_file(to_path(native_path), "ab");
  if (f == nullptr) return status_from_errno(errno);
  bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
  ok = std::fflush(f) == 0 && ok;
  ok = std::fclose(f) == 0 && ok;
  return ok ? Status::Ok : Status::IoError;
}

namespace {

// At and above this, a file whose length changes is removed and made again rather than cut or
// grown in place: 0.7 ms against 1.2 ms at 4 KiB, 4.8 ms against 1.2 ms at 16 KiB
// (doc.fs.overwrite_resize, doc.fs.recreate in domain/doc/bench).
constexpr u64 k_recreate_from = 8 * 1024;

// One attempt: open for writing alone without truncating, write from the start, cut to the length.
Status overwrite_once(const std::string& native, std::string_view data) {
  bool ok = true;
#if ENGINE_PLATFORM_WINDOWS
  const fs::path p = to_path(native);
  int fd = -1;
  // Shared, so a scanner or an indexer that opened the file after the last write does not make
  // this one fail.
  if (const errno_t e = _wsopen_s(&fd, p.c_str(), _O_WRONLY | _O_BINARY | _O_CREAT | _O_NOINHERIT,
                                  _SH_DENYNO, _S_IREAD | _S_IWRITE);
      e != 0)
    return status_from_errno(e);
  for (usize done = 0; ok && done < data.size();) {
    const usize chunk = std::min<usize>(data.size() - done, usize{1} << 30);
    const int wrote = _write(fd, data.data() + done, static_cast<unsigned>(chunk));
    ok = wrote > 0;
    if (ok) done += static_cast<usize>(wrote);
  }
  ok = _chsize_s(fd, static_cast<long long>(data.size())) == 0 && ok;
  ok = _close(fd) == 0 && ok;
#else
  const int fd = ::open(native.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0666);
  if (fd < 0) return status_from_errno(errno);
  for (usize done = 0; ok && done < data.size();) {
    const ssize_t wrote = ::write(fd, data.data() + done, data.size() - done);
    if (wrote < 0 && errno == EINTR) continue;
    ok = wrote > 0;
    if (ok) done += static_cast<usize>(wrote);
  }
  ok = ::ftruncate(fd, static_cast<off_t>(data.size())) == 0 && ok;
  ok = ::close(fd) == 0 && ok;
#endif
  return ok ? Status::Ok : Status::IoError;
}

}  // namespace

Status overwrite_file(std::string_view native_path, std::string_view data, u64 previous_size) {
  const std::string native(native_path);
  if (previous_size != k_unknown_file_size && previous_size != data.size() &&
      std::max<u64>(previous_size, data.size()) >= k_recreate_from) {
    std::error_code ignored;
    fs::remove(to_path(native), ignored);
  }
  for (int attempt = 0;; ++attempt) {
    Status s = overwrite_once(native, data);
    // The directory is made when the write finds it missing, not asked for first: nearly every
    // write is into a directory that is there.
    if (s == Status::NotFound) {
      const std::string_view parent = parent_path(native);
      if (parent.empty() || make_directories(parent) != Status::Ok) return s;
      s = overwrite_once(native, data);
    }
    if (s != Status::PermissionDenied || attempt >= 40) return s;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

Status stat_file(std::string_view native_path, FileInfo& out) {
  std::error_code ec;
  const fs::path p = to_path(native_path);
  const fs::file_status st = fs::status(p, ec);
  if (ec) return status_from(ec);
  if (!fs::exists(st)) return Status::NotFound;
  out.is_directory = fs::is_directory(st);
  out.size = out.is_directory ? 0 : fs::file_size(p, ec);
  if (ec) return status_from(ec);
  const fs::file_time_type mtime = fs::last_write_time(p, ec);
  if (ec) return status_from(ec);
  // file_time_type's epoch is unspecified; go through system_clock.
  const auto sys = std::chrono::clock_cast<std::chrono::system_clock>(mtime);
  out.modified_unix_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(sys.time_since_epoch()).count();
  return Status::Ok;
}

bool exists(std::string_view native_path) noexcept {
  std::error_code ec;
  return fs::exists(to_path(native_path), ec) && !ec;
}

Status list_directory(std::string_view native_path, Vector<DirEntry>& out) {
  out.clear();
  std::error_code ec;
  const fs::path p = to_path(native_path);
  const fs::file_status st = fs::status(p, ec);
  if (ec) return status_from(ec);
  if (!fs::exists(st)) return Status::NotFound;
  if (!fs::is_directory(st)) return Status::NotDirectory;
  for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec)) {
    DirEntry e;
    e.name = from_path(it->path().filename());
    e.is_directory = it->is_directory(ec);
    out.push_back(std::move(e));
  }
  if (ec) return status_from(ec);
  std::sort(out.begin(), out.end(),
            [](const DirEntry& a, const DirEntry& b) { return a.name < b.name; });
  return Status::Ok;
}

Status make_directories(std::string_view native_path) {
  // Asked first, because the answer is nearly always yes: `Vfs::write` and `Vfs::append` call this
  // for the parent of every file they write. MSVC's create_directories walks the path from its root
  // and creates every prefix in turn, each failing because it is there, which cost 4.3 ms on the
  // development machine (`doc.fs.make_directories`) where one stat costs 0.08 ms. A path that is
  // not a directory — missing, or something else in the way — goes to create_directories exactly
  // as before, so what it does and what it reports are unchanged.
  const fs::path p = to_path(native_path);
  std::error_code ec;
  if (fs::is_directory(p, ec)) return Status::Ok;
  ec.clear();
  fs::create_directories(p, ec);
  if (ec) return status_from(ec);
  return Status::Ok;
}

Status remove_file(std::string_view native_path) {
  std::error_code ec;
  const fs::path p = to_path(native_path);
  if (fs::is_directory(p, ec)) return Status::IsDirectory;
  const bool removed = fs::remove(p, ec);
  if (ec) return status_from(ec);
  return removed ? Status::Ok : Status::NotFound;
}

Status remove_directory_recursive(std::string_view native_path) {
  std::error_code ec;
  const fs::path p = to_path(native_path);
  if (!fs::exists(p, ec)) return Status::NotFound;
  if (!fs::is_directory(p, ec)) return Status::NotDirectory;
  fs::remove_all(p, ec);
  return status_from(ec);
}

Status rename_path(std::string_view from, std::string_view to) {
  std::error_code ec;
  fs::rename(to_path(from), to_path(to), ec);
  return status_from(ec);
}

// ---- Vfs -------------------------------------------------------------------------------------

Status Vfs::mount(std::string_view scheme, std::string_view native_root, bool writable) {
  if (!valid_scheme(scheme)) return Status::InvalidPath;
  if (find_mount(scheme) != nullptr) return Status::AlreadyExists;
  Mount m;
  m.scheme = std::string(scheme);
  m.root = normalize_path(native_root);
  m.writable = writable;
  mounts_.push_back(std::move(m));
  return Status::Ok;
}

bool Vfs::unmount(std::string_view scheme) noexcept {
  for (u32 i = 0; i < mounts_.size(); ++i) {
    if (mounts_[i].scheme == scheme) {
      mounts_.erase_at(i);
      return true;
    }
  }
  return false;
}

const Mount* Vfs::find_mount(std::string_view scheme) const noexcept {
  for (const Mount& m : mounts_) {
    if (m.scheme == scheme) return &m;
  }
  return nullptr;
}

Status Vfs::resolve(std::string_view path, std::string& native_out, bool for_write) const {
  const usize sep = path.find("://");
  if (sep == std::string_view::npos) {
    if (path.empty()) return Status::InvalidPath;
    native_out = normalize_path(path);
    return Status::Ok;
  }
  const std::string_view scheme = path.substr(0, sep);
  const std::string_view rel = path.substr(sep + 3);
  const Mount* m = find_mount(scheme);
  if (m == nullptr) return Status::UnknownMount;
  if (for_write && !m->writable) return Status::ReadOnly;
  if (is_absolute_path(rel)) return Status::InvalidPath;
  const std::string normalized = normalize_path(rel);
  if (normalized == ".." || normalized.starts_with("../") ||
      normalized.find(':') != std::string::npos) {
    return Status::InvalidPath;
  }
  native_out = normalized == "." ? m->root : join_path(m->root, normalized);
  return Status::Ok;
}

Status Vfs::read(std::string_view path, std::string& out) const {
  std::string native;
  const Status s = resolve(path, native);
  return s != Status::Ok ? s : read_file(native, out);
}

Status Vfs::write(std::string_view path, std::string_view data) const {
  std::string native;
  const Status s = resolve(path, native, /*for_write=*/true);
  if (s != Status::Ok) return s;
  const std::string_view parent = parent_path(native);
  if (!parent.empty()) {
    const Status made = io::make_directories(parent);
    if (made != Status::Ok) return made;
  }
  return write_file_atomic(native, data);
}

Status Vfs::append(std::string_view path, std::string_view data) const {
  std::string native;
  const Status s = resolve(path, native, /*for_write=*/true);
  if (s != Status::Ok) return s;
  const std::string_view parent = parent_path(native);
  if (!parent.empty()) {
    const Status made = io::make_directories(parent);
    if (made != Status::Ok) return made;
  }
  return append_file(native, data);
}

Status Vfs::stat(std::string_view path, FileInfo& out) const {
  std::string native;
  const Status s = resolve(path, native);
  return s != Status::Ok ? s : stat_file(native, out);
}

bool Vfs::exists(std::string_view path) const noexcept {
  std::string native;
  return resolve(path, native) == Status::Ok && io::exists(native);
}

Status Vfs::list(std::string_view path, Vector<DirEntry>& out) const {
  std::string native;
  const Status s = resolve(path, native);
  return s != Status::Ok ? s : list_directory(native, out);
}

Status Vfs::make_directories(std::string_view path) const {
  std::string native;
  const Status s = resolve(path, native, /*for_write=*/true);
  return s != Status::Ok ? s : io::make_directories(native);
}

Status Vfs::remove(std::string_view path) const {
  std::string native;
  const Status s = resolve(path, native, /*for_write=*/true);
  return s != Status::Ok ? s : remove_file(native);
}

// ---- async -----------------------------------------------------------------------------------

void read_async(jobs::JobSystem& jobs, AsyncRead& request) {
  request.counter.add(1);
  jobs::Job job;
  job.fn = [](void* p) {
    auto* r = static_cast<AsyncRead*>(p);
    r->status = read_file(r->path, r->data);
  };
  job.data = &request;
  job.counter = &request.counter;
  jobs.schedule(jobs::Pool::Efficiency, job);
}

bool wait_all(jobs::JobSystem& jobs, std::span<AsyncRead> requests) {
  bool ok = true;
  for (AsyncRead& r : requests) {
    jobs.wait(r.counter);
    ok = ok && r.status == Status::Ok;
  }
  return ok;
}

// ---- ranged reads ------------------------------------------------------------------------------

FileHandle::FileHandle(FileHandle&& other) noexcept
    : handle_(other.handle_),
      size_(other.size_),
      unbuffered_(other.unbuffered_),
      path_(std::move(other.path_)) {
#if ENGINE_PLATFORM_WINDOWS
  other.handle_ = nullptr;
#else
  other.handle_ = -1;
#endif
  other.size_ = 0;
  other.unbuffered_ = false;
}

FileHandle& FileHandle::operator=(FileHandle&& other) noexcept {
  if (this == &other) return *this;
  close();
  handle_ = other.handle_;
  size_ = other.size_;
  unbuffered_ = other.unbuffered_;
  path_ = std::move(other.path_);
#if ENGINE_PLATFORM_WINDOWS
  other.handle_ = nullptr;
#else
  other.handle_ = -1;
#endif
  other.size_ = 0;
  other.unbuffered_ = false;
  return *this;
}

void FileHandle::close() noexcept {
#if ENGINE_PLATFORM_WINDOWS
  if (handle_ != nullptr) ::CloseHandle(static_cast<HANDLE>(handle_));
  handle_ = nullptr;
#else
  if (handle_ >= 0) ::close(handle_);
  handle_ = -1;
#endif
  size_ = 0;
  unbuffered_ = false;
  path_.clear();
}

Status FileHandle::open(std::string_view native_path, ReadMode mode) {
  close();
  const bool unbuffered = mode == ReadMode::unbuffered;
#if ENGINE_PLATFORM_WINDOWS
  // FILE_FLAG_OVERLAPPED, because the point of this handle is concurrent positional reads: a
  // synchronous handle serializes them on the file object even when each names its own offset.
  // Shared for reading, writing and deletion, so holding a container open never stops a build
  // replacing it — `write_cluster_file` renames over the target, and a reader with an open
  // handle keeps reading the bytes it opened.
  const fs::path p = to_path(native_path);
  const DWORD flags = FILE_FLAG_OVERLAPPED | (unbuffered ? FILE_FLAG_NO_BUFFERING : 0);
  HANDLE h =
      ::CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, flags, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    const DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return Status::NotFound;
    if (err == ERROR_ACCESS_DENIED) return Status::PermissionDenied;
    if (err == ERROR_SHARING_VIOLATION) return Status::PermissionDenied;
    if (err == ERROR_INVALID_PARAMETER) return Status::InvalidArgument;
    return Status::IoError;
  }
  LARGE_INTEGER size{};
  if (::GetFileSizeEx(h, &size) == 0) {
    ::CloseHandle(h);
    return Status::IoError;
  }
  handle_ = h;
  size_ = static_cast<u64>(size.QuadPart);
#else
  std::string native(native_path);
#if defined(O_DIRECT)
  const int open_flags = O_RDONLY | (unbuffered ? O_DIRECT : 0);
#else
  if (unbuffered) return Status::InvalidArgument;
  const int open_flags = O_RDONLY;
#endif
  const int fd = ::open(native.c_str(), open_flags);
  if (fd < 0)
    return unbuffered && errno == EINVAL ? Status::InvalidArgument : status_from_errno(errno);
  struct stat st{};
  if (::fstat(fd, &st) != 0) {
    ::close(fd);
    return Status::IoError;
  }
  if (S_ISDIR(st.st_mode)) {
    ::close(fd);
    return Status::IsDirectory;
  }
  handle_ = fd;
  size_ = static_cast<u64>(st.st_size);
#endif
  unbuffered_ = unbuffered;
  path_.assign(native_path);
  return Status::Ok;
}

Status FileHandle::open_regular(std::string_view native_path) {
  close();
#if ENGINE_PLATFORM_WINDOWS
  // `open`'s flags, so `read_at` reads it as any handle. A directory does not open without
  // FILE_FLAG_BACKUP_SEMANTICS (ACCESS_DENIED), so it is told apart by its attributes; a device or
  // a pipe opens, and its type says what it is.
  const fs::path p = to_path(native_path);
  std::error_code ec;
  if (fs::is_directory(p, ec)) return Status::IsDirectory;
  HANDLE h =
      ::CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    const DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return Status::NotFound;
    if (err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION)
      return Status::PermissionDenied;
    return Status::IoError;
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (::GetFileType(h) != FILE_TYPE_DISK || ::GetFileInformationByHandle(h, &info) == 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    const bool directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    ::CloseHandle(h);
    return directory ? Status::IsDirectory : Status::NotRegular;
  }
  handle_ = h;
  size_ = (static_cast<u64>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
#else
  std::string native(native_path);
  // O_NONBLOCK: a FIFO's open waits for a writer without it. A regular file reads the same either
  // way, so the flag stays.
  const int fd = ::open(native.c_str(), O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
  if (fd < 0) return status_from_errno(errno);
  struct stat st{};
  if (::fstat(fd, &st) != 0) {
    ::close(fd);
    return Status::IoError;
  }
  if (!S_ISREG(st.st_mode)) {
    ::close(fd);
    return S_ISDIR(st.st_mode) ? Status::IsDirectory : Status::NotRegular;
  }
  handle_ = fd;
  size_ = static_cast<u64>(st.st_size);
#endif
  unbuffered_ = false;
  path_.assign(native_path);
  return Status::Ok;
}

Status FileHandle::open_regular_unmoved(std::string_view admitted_path) {
  if (const Status s = open_regular(admitted_path); s != Status::Ok) return s;
  // What the system says the open handle is, spelled as `Roots::admit` spells a canonical path
  // (forward slashes, no `\\?\` prefix), then compared as `path_is_under` compares, both ways.
  std::string now;
  bool known = false;
#if ENGINE_PLATFORM_WINDOWS
  std::wstring buf(512, L'\0');
  DWORD n = ::GetFinalPathNameByHandleW(static_cast<HANDLE>(handle_), buf.data(),
                                        static_cast<DWORD>(buf.size()),
                                        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  if (n >= buf.size()) {
    buf.assign(static_cast<usize>(n) + 1, L'\0');
    n = ::GetFinalPathNameByHandleW(static_cast<HANDLE>(handle_), buf.data(),
                                    static_cast<DWORD>(buf.size()),
                                    FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  }
  if (n > 0 && n < buf.size()) {
    // Converted as the roots convert a canonical path (roots.cpp's `from_wide`): no flags, so a
    // name that is not valid UTF-16 (an unpaired surrogate) takes the replacement character and
    // never fails the conversion; `fs::path::u8string` throws on one, which with exceptions
    // disabled ends the process.
    const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, buf.data(), static_cast<int>(n), nullptr, 0,
                                            nullptr, nullptr);
    if (bytes > 0) {
      now.assign(static_cast<usize>(bytes), '\0');
      ::WideCharToMultiByte(CP_UTF8, 0, buf.data(), static_cast<int>(n), now.data(), bytes, nullptr,
                            nullptr);
    }
    for (char& c : now) {
      if (c == '\\') c = '/';
    }
    if (now.starts_with("//?/UNC/")) {
      now = "//" + now.substr(8);
    } else if (now.starts_with("//?/")) {
      now = now.substr(4);
    }
    known = !now.empty();
  }
#else
  const std::string link = "/proc/self/fd/" + std::to_string(handle_);
  std::string buf(4096, '\0');
  const ssize_t n = ::readlink(link.c_str(), buf.data(), buf.size());
  if (n > 0 && static_cast<usize>(n) < buf.size()) {
    buf.resize(static_cast<usize>(n));
    now = std::move(buf);
    known = true;
  }
#endif
  // Unconfirmed (no `/proc`, a name the system would not give): this host cannot say what it
  // opened, so it reads nothing (`InvalidPath`). Confirmed elsewhere: what a missing file answers,
  // since at the admitted place there is no file, and a caller is never told whether one exists
  // where the link leads (`NotFound`).
  if (!known) {
    close();
    return Status::InvalidPath;
  }
  if (!path_is_under(now, admitted_path) || !path_is_under(admitted_path, now)) {
    close();
    return Status::NotFound;
  }
  return Status::Ok;
}

namespace {

bool aligned(u64 v) noexcept { return v % k_unbuffered_alignment == 0; }

// What a read of `bytes` at `offset` asks the OS for: clamped to the file's size so that "past the
// end" is one answer on both platforms, a short read, not an error — except unbuffered, where the
// length must stay a whole number of sectors and the OS itself stops at the end.
u64 wanted(u64 offset, u64 bytes, u64 size, bool unbuffered) noexcept {
  if (offset >= size) return 0;
  if (unbuffered) return bytes;
  return bytes <= size - offset ? bytes : size - offset;
}

}  // namespace

Status FileHandle::read_at(u64 offset, void* dst, u64 bytes, u64& read_out) const noexcept {
  read_out = 0;
  if (!valid()) return Status::InvalidArgument;
  if (bytes == 0) return Status::Ok;
  if (dst == nullptr) return Status::InvalidArgument;
  if (unbuffered_ &&
      (!aligned(offset) || !aligned(bytes) || !aligned(reinterpret_cast<std::uintptr_t>(dst))))
    return Status::InvalidArgument;
  const u64 want = wanted(offset, bytes, size_, unbuffered_);
  if (want == 0) return Status::Ok;
  auto* out = static_cast<u8*>(dst);
#if ENGINE_PLATFORM_WINDOWS
  // One event per call. It costs a couple of microseconds against a read of tens of kilobytes,
  // and it is what makes the reads independent: with a null event the completion is signalled on
  // the file handle itself, which two concurrent reads would then share.
  HANDLE event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (event == nullptr) return Status::IoError;
  Status status = Status::Ok;
  u64 done = 0;
  while (done < want) {
    const DWORD chunk =
        static_cast<DWORD>(want - done > 0x4000'0000ull ? 0x4000'0000ull : want - done);
    const u64 at = offset + done;
    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(at & 0xFFFF'FFFFull);
    ov.OffsetHigh = static_cast<DWORD>(at >> 32);
    ov.hEvent = event;
    ::ResetEvent(event);
    DWORD moved = 0;
    if (::ReadFile(static_cast<HANDLE>(handle_), out + done, chunk, &moved, &ov) == 0) {
      if (::GetLastError() != ERROR_IO_PENDING) {
        status = ::GetLastError() == ERROR_HANDLE_EOF ? Status::Ok : Status::IoError;
        break;
      }
      if (::GetOverlappedResult(static_cast<HANDLE>(handle_), &ov, &moved, TRUE) == 0) {
        status = ::GetLastError() == ERROR_HANDLE_EOF ? Status::Ok : Status::IoError;
        break;
      }
    }
    if (moved == 0) break;  // end of file
    done += moved;
    if (moved < chunk) break;  // the end of the file (an unbuffered read stops there short)
  }
  ::CloseHandle(event);
  read_out = std::min(done, size_ - offset);
  return status;
#else
  u64 done = 0;
  while (done < want) {
    const ssize_t moved = ::pread(handle_, out + done, static_cast<size_t>(want - done),
                                  static_cast<off_t>(offset + done));
    if (moved < 0) {
      if (errno == EINTR) continue;
      read_out = done;
      return status_from_errno(errno);
    }
    if (moved == 0) break;  // end of file
    done += static_cast<u64>(moved);
    // An unbuffered read stops short at the end; asking again would be a misaligned offset.
    if (unbuffered_) break;
  }
  read_out = std::min(done, size_ - offset);
  return Status::Ok;
#endif
}

namespace {

void run_range_read(void* p) noexcept {
  auto* r = static_cast<AsyncRangeRead*>(p);
  if (r->file == nullptr) {
    r->status = Status::InvalidArgument;
    r->read = 0;
    return;
  }
  r->status = r->file->read_at(r->offset, r->dst, r->bytes, r->read);
}

}  // namespace

void read_range_async(jobs::JobSystem& jobs, AsyncRangeRead& request, jobs::Counter& counter) {
  counter.add(1);
  jobs::Job job;
  job.fn = &run_range_read;
  job.data = &request;
  job.counter = &counter;
  jobs.schedule(jobs::Pool::Efficiency, job);
}

void read_ranges_async(jobs::JobSystem& jobs, std::span<AsyncRangeRead> requests,
                       jobs::Counter& counter) {
  for (AsyncRangeRead& request : requests)
    read_range_async(jobs, request, counter);
}

// ---- queued reads --------------------------------------------------------------------------

namespace {

// A request `read_queued` cannot issue: no handle, or misaligned on an unbuffered one.
bool refuse(AsyncRangeRead& r) noexcept {
  r.read = 0;
  if (r.file == nullptr || !r.file->valid() || (r.bytes != 0 && r.dst == nullptr)) {
    r.status = Status::InvalidArgument;
    return true;
  }
  if (r.file->unbuffered() && (!aligned(r.offset) || !aligned(r.bytes) ||
                               !aligned(reinterpret_cast<std::uintptr_t>(r.dst)))) {
    r.status = Status::InvalidArgument;
    return true;
  }
  r.status = Status::Ok;
  return false;
}

#if ENGINE_PLATFORM_WINDOWS

// The events a thread's queued reads signal, one per slot of its deepest queue, made on first use
// and closed when the thread ends: a read in flight has an event of its own, so two queued reads
// never share the handle's.
struct ThreadEvents {
  HANDLE events[k_max_queue_depth] = {};
  u32 count = 0;
  ~ThreadEvents() {
    for (u32 k = 0; k < count; ++k)
      ::CloseHandle(events[k]);
  }
  u32 ensure(u32 depth) noexcept {
    while (count < depth) {
      HANDLE e = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
      if (e == nullptr) break;
      events[count++] = e;
    }
    return count < depth ? count : depth;
  }
};
thread_local ThreadEvents t_events;

struct QueueSlot {
  OVERLAPPED ov{};
  u64 want = 0;
  bool pending = false;  // a ReadFile was issued and its result is to be collected
};

// The largest single read the queue issues; a longer request is read synchronously.
constexpr u64 k_queued_chunk = 0x4000'0000ull;

void issue(AsyncRangeRead& r, QueueSlot& slot, HANDLE event) noexcept {
  slot.pending = false;
  if (refuse(r)) return;
  slot.want = wanted(r.offset, r.bytes, r.file->size(), r.file->unbuffered());
  if (slot.want == 0) return;
  if (slot.want > k_queued_chunk) {
    r.status = r.file->read_at(r.offset, r.dst, r.bytes, r.read);
    return;
  }
  slot.ov = OVERLAPPED{};
  slot.ov.Offset = static_cast<DWORD>(r.offset & 0xFFFF'FFFFull);
  slot.ov.OffsetHigh = static_cast<DWORD>(r.offset >> 32);
  slot.ov.hEvent = event;
  ::ResetEvent(event);
  // Through the handle the file was opened with (its own `const` contract): the read names its
  // offset and its event, so it touches nothing another read in flight uses.
  HANDLE h = static_cast<HANDLE>(r.file->native());
  if (::ReadFile(h, r.dst, static_cast<DWORD>(slot.want), nullptr, &slot.ov) != 0) {
    slot.pending = true;  // done at once (cached); its count is collected like the rest
    return;
  }
  const DWORD err = ::GetLastError();
  if (err == ERROR_IO_PENDING) {
    slot.pending = true;
  } else if (err != ERROR_HANDLE_EOF) {
    r.status = Status::IoError;
  }
}

void collect(AsyncRangeRead& r, QueueSlot& slot) noexcept {
  if (!slot.pending) return;
  slot.pending = false;
  DWORD moved = 0;
  if (::GetOverlappedResult(static_cast<HANDLE>(r.file->native()), &slot.ov, &moved, TRUE) == 0) {
    if (::GetLastError() != ERROR_HANDLE_EOF) r.status = Status::IoError;
    moved = 0;
  }
  const u64 left = r.file->size() > r.offset ? r.file->size() - r.offset : 0;
  r.read = std::min<u64>(moved, left);
}

#endif

#if ENGINE_IO_RING

// ---- the kernel's ring (Linux, roadmap W54) --------------------------------------------------
//
// One ring a thread, as Windows keeps its events a thread: made on first use, as deep as the
// deepest queue the thread asked, unmapped and closed when the thread ends. A group's reads are
// written to the submission queue and handed to the kernel `depth` at a time; their completions
// come back in whatever order the device answered, and are **held until their turn**: a slot is
// reused only after the completion of the request it held has run, which is the contract's order
// (docs/subsystems/io.md, "Queued reads").

ENGINE_LOG_CATEGORY_DEFINE(log_io, "io");

int ring_setup(u32 entries, io_uring_params& params) noexcept {
  return static_cast<int>(::syscall(__NR_io_uring_setup, entries, &params));
}

int ring_enter(int fd, u32 to_submit, u32 min_complete, u32 flags) noexcept {
  // The signal set's size is a `usize`: an `int` passed through `syscall`'s `...` fills half of the
  // stack slot the kernel's last argument is read from.
  return static_cast<int>(
      ::syscall(__NR_io_uring_enter, fd, to_submit, min_complete, flags, nullptr, usize{0}));
}

// Whether this kernel gives the process a ring that reads: the setup call answers (a container's
// seccomp profile and `kernel.io_uring_disabled` both refuse it), the two rings come as one
// mapping (Linux 5.4), and the kernel's own table of operations says it has the plain read
// (`IORING_OP_READ`, Linux 5.6). Asked once a process.
struct RingProbe {
  bool usable = false;
  int error = 0;  // the setup call's `errno`; 0 where it answered
};
RingProbe probe_ring() noexcept {
  io_uring_params params{};
  const int fd = ring_setup(1, params);
  if (fd < 0) return RingProbe{false, errno};
  bool usable = (params.features & IORING_FEAT_SINGLE_MMAP) != 0;
  if (usable) {
    // The probe's header and its operations, as bytes: the header ends in a flexible array, which
    // C++ has no member for.
    constexpr u32 k_ops = 64;
    static_assert(IORING_OP_READ < k_ops);
    alignas(io_uring_probe) unsigned char
        raw[sizeof(io_uring_probe) + k_ops * sizeof(io_uring_probe_op)] = {};
    usable = ::syscall(__NR_io_uring_register, fd, IORING_REGISTER_PROBE, raw, k_ops) == 0;
    io_uring_probe_op read_op{};
    std::memcpy(&read_op,
                raw + sizeof(io_uring_probe) + usize{IORING_OP_READ} * sizeof(io_uring_probe_op),
                sizeof(read_op));
    usable = usable && (read_op.flags & IO_URING_OP_SUPPORTED) != 0;
  }
  ::close(fd);
  return RingProbe{usable, 0};
}

const RingProbe& ring_probe() noexcept {
  static const RingProbe probe = probe_ring();
  return probe;
}

// What the first group read with the switch on goes by, said in the log then and never again: a
// process asked for the ring and refused one reads the same bytes, so nothing else would tell.
// Apart from the probe, which a caller may ask before the log's category exists.
bool ring_chosen() noexcept {
  static const bool chosen = [] {
    const RingProbe& probe = ring_probe();
    if (probe.usable) {
      ENGINE_LOG_INFO(log_io, "queued reads go through the kernel's ring");
    } else {
      ENGINE_LOG_WARN(log_io, "the kernel gives no ring: queued reads stay pread in order",
                      log::field("setup_errno", probe.error));
    }
    return probe.usable;
  }();
  return chosen;
}

u32 load_acquire(const u32* p) noexcept { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
void store_release(u32* p, u32 v) noexcept { __atomic_store_n(p, v, __ATOMIC_RELEASE); }

struct ThreadRing {
  int fd = -1;
  u32 entries = 0;  // the submission queue's size: a power of two, at least the depth asked
  void* rings = MAP_FAILED;
  usize rings_bytes = 0;
  void* sqes_map = MAP_FAILED;
  usize sqes_bytes = 0;
  io_uring_sqe* sqes = nullptr;
  io_uring_cqe* cqes = nullptr;
  u32* sq_head = nullptr;
  u32* sq_tail = nullptr;
  u32* cq_head = nullptr;
  u32* cq_tail = nullptr;
  u32 sq_mask = 0;
  u32 cq_mask = 0;
  u32 tail = 0;  // the submission queue's tail, which only this thread writes
  // A group is reading through the ring. A completion that itself calls `read_queued` finds it
  // set and reads its own group with `pread`: the ring holds the outer group's reads, and a second
  // group reaping them, or growing the ring under them, would lose them.
  bool busy = false;

  ~ThreadRing() { release(); }

  void release() noexcept {
    if (sqes_map != MAP_FAILED) ::munmap(sqes_map, sqes_bytes);
    if (rings != MAP_FAILED) ::munmap(rings, rings_bytes);
    if (fd >= 0) ::close(fd);
    sqes_map = MAP_FAILED;
    rings = MAP_FAILED;
    fd = -1;
    entries = 0;
  }

  // A ring at least `depth` deep, or false: the thread then has none, and the group is read as
  // with the switch off.
  bool ensure(u32 depth) noexcept {
    if (fd >= 0 && entries >= depth) return true;
    release();
    io_uring_params params{};
    fd = ring_setup(depth, params);
    if (fd < 0) return false;
    if ((params.features & IORING_FEAT_SINGLE_MMAP) == 0) {
      release();
      return false;
    }
    rings_bytes =
        std::max<usize>(params.sq_off.array + usize{params.sq_entries} * sizeof(u32),
                        params.cq_off.cqes + usize{params.cq_entries} * sizeof(io_uring_cqe));
    rings = ::mmap(nullptr, rings_bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd,
                   IORING_OFF_SQ_RING);
    sqes_bytes = usize{params.sq_entries} * sizeof(io_uring_sqe);
    sqes_map = ::mmap(nullptr, sqes_bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd,
                      IORING_OFF_SQES);
    if (rings == MAP_FAILED || sqes_map == MAP_FAILED) {
      release();
      return false;
    }
    auto* base = static_cast<u8*>(rings);
    sq_head = reinterpret_cast<u32*>(base + params.sq_off.head);
    sq_tail = reinterpret_cast<u32*>(base + params.sq_off.tail);
    cq_head = reinterpret_cast<u32*>(base + params.cq_off.head);
    cq_tail = reinterpret_cast<u32*>(base + params.cq_off.tail);
    sq_mask = *reinterpret_cast<u32*>(base + params.sq_off.ring_mask);
    cq_mask = *reinterpret_cast<u32*>(base + params.cq_off.ring_mask);
    cqes = reinterpret_cast<io_uring_cqe*>(base + params.cq_off.cqes);
    sqes = static_cast<io_uring_sqe*>(sqes_map);
    // The queue names its entries through an index array; entry k is always index k here.
    auto* array = reinterpret_cast<u32*>(base + params.sq_off.array);
    for (u32 k = 0; k < params.sq_entries; ++k)
      array[k] = k;
    tail = *sq_tail;
    entries = params.sq_entries;
    return true;
  }
};
thread_local ThreadRing t_ring;

struct RingSlot {
  u32 request = 0;
  bool pending = false;  // a read of this slot's request is queued or with the kernel
  u64 want = 0;          // what the request asks the OS for (`wanted`)
  u64 done = 0;          // the bytes that have landed
};

// The largest read the ring is given; a longer request is read synchronously, as on Windows.
constexpr u64 k_ring_chunk = 0x4000'0000ull;

// One group's run through the thread's ring. At most one read a slot is queued or with the
// kernel, and there are `depth` slots, so neither queue of the ring can fill.
struct RingRun {
  ThreadRing& ring;
  std::span<AsyncRangeRead> requests;
  RingSlot* slots;
  u32 depth;
  u32 queued = 0;     // written to the submission queue and not yet taken by the kernel
  u32 in_kernel = 0;  // taken and not yet reaped
  u32 most = 0;       // the most the kernel held at once

  // Queues the read of the bytes slot `s` still wants.
  void queue(u32 s) noexcept {
    RingSlot& slot = slots[s];
    const AsyncRangeRead& r = requests[slot.request];
    io_uring_sqe& e = ring.sqes[ring.tail & ring.sq_mask];
    e = io_uring_sqe{};
    e.opcode = IORING_OP_READ;
    e.fd = r.file->native();
    e.off = r.offset + slot.done;
    e.addr = reinterpret_cast<std::uintptr_t>(static_cast<u8*>(r.dst) + slot.done);
    e.len = static_cast<u32>(slot.want - slot.done);
    e.user_data = s;
    store_release(ring.sq_tail, ++ring.tail);
    ++queued;
    slot.pending = true;
  }

  // The request, read where it stands by `read_at`: what answers when the ring will not.
  void read_blocking(u32 s) noexcept {
    AsyncRangeRead& r = requests[slots[s].request];
    slots[s].pending = false;
    r.status = r.file->read_at(r.offset, r.dst, r.bytes, r.read);
  }

  void issue(u32 index) noexcept {
    const u32 s = index % depth;
    AsyncRangeRead& r = requests[index];
    slots[s] = RingSlot{index, false, 0, 0};
    if (refuse(r)) return;
    slots[s].want = wanted(r.offset, r.bytes, r.file->size(), r.file->unbuffered());
    if (slots[s].want == 0) return;
    if (slots[s].want > k_ring_chunk) {
      read_blocking(s);
      return;
    }
    queue(s);
  }

  // A completion of slot `s`: each answer is the one `read_at`'s loop gives the same result of
  // `pread`. A short read asks for the rest (an unbuffered one stops, since the rest would be
  // misaligned), an interrupted one asks again, the end of the file ends the request short, and
  // an error is the request's status with the bytes that had landed.
  void landed(u32 s, i32 result) noexcept {
    RingSlot& slot = slots[s];
    AsyncRangeRead& r = requests[slot.request];
    slot.pending = false;
    if (result == -EINTR) {
      queue(s);
      return;
    }
    if (result == -EAGAIN) {
      // The kernel would have had to wait and will not for this handle (on older kernels one
      // opened `O_NONBLOCK`, as `open_regular`'s are, is never queued behind its pages): `pread`
      // waits.
      read_blocking(s);
      return;
    }
    if (result < 0) {
      r.status = status_from_errno(-result);
      r.read = slot.done;
      return;
    }
    slot.done += static_cast<u64>(result);
    if (result > 0 && slot.done < slot.want && !r.file->unbuffered()) {
      queue(s);
      return;
    }
    r.read = std::min(slot.done, r.file->size() - r.offset);
  }

  void reap() noexcept {
    u32 head = *ring.cq_head;
    const u32 tail = load_acquire(ring.cq_tail);
    while (head != tail) {
      const io_uring_cqe& c = ring.cqes[head & ring.cq_mask];
      ++head;
      --in_kernel;
      landed(static_cast<u32>(c.user_data), c.res);
    }
    store_release(ring.cq_head, head);
  }

  // The reads the kernel refused to take, read where they stand and taken off the queue.
  void take_back() noexcept {
    const u32 head = load_acquire(ring.sq_head);
    for (u32 t = head; t != ring.tail; ++t)
      read_blocking(static_cast<u32>(ring.sqes[t & ring.sq_mask].user_data));
    ring.tail = head;
    store_release(ring.sq_tail, head);
    queued = 0;
  }

  // One system call: hands the kernel what is queued, waits for a completion when `wait`, and
  // reaps what has landed.
  void enter(bool wait) noexcept {
    int took = 0;
    do {
      took = ring_enter(ring.fd, queued, wait ? 1u : 0u, wait ? IORING_ENTER_GETEVENTS : 0u);
    } while (took < 0 && errno == EINTR);
    if (took <= 0 && queued > 0) {
      take_back();
    } else if (took < 0) {
      // Only the wait failed. The reads the kernel holds still land in the caller's buffers, so
      // the group cannot return before them: let the kernel run and look again.
      ::sched_yield();
    } else {
      queued -= static_cast<u32>(took);
      in_kernel += static_cast<u32>(took);
      most = std::max(most, in_kernel);
    }
    reap();
  }
};

bool read_queued_ring(ThreadRing& ring, std::span<AsyncRangeRead> requests, u32 depth,
                      ReadCompleted on_completed, void* context, QueuedReadStats* stats) noexcept {
  const u32 n = static_cast<u32>(requests.size());
  RingSlot slots[k_max_queue_depth];
  RingRun run{ring, requests, slots, depth};
  ring.busy = true;
  // A request is handed to the kernel by the group's next system call: the one that waits for the
  // request whose turn it is, or, while turns are being served from what has already landed, once
  // half the depth is waiting, so that a group out of the cache is a call per half depth and not
  // one a read.
  const u32 flush_at = std::max<u32>(1, depth / 2);
  bool ok = true;
  u32 issued = 0;
  for (; issued < depth; ++issued)
    run.issue(issued);
  for (u32 done = 0; done < n; ++done) {
    const u32 s = done % depth;
    while (slots[s].pending)
      run.enter(true);
    ok = ok && requests[done].complete();
    if (on_completed != nullptr) on_completed(context, done);
    if (issued < n) {
      run.issue(issued);
      ++issued;
    }
    if (run.queued >= flush_at && !slots[(done + 1) % depth].pending) run.enter(false);
  }
  ENGINE_ASSERT(run.queued == 0 && run.in_kernel == 0, "a queued read outlived its group");
  ring.busy = false;
  if (stats != nullptr) stats->most_in_flight = std::max<u32>(run.most, 1);
  return ok;
}

#endif  // ENGINE_IO_RING

// Off, `read_queued` on Linux is `pread` in order, as it was before the ring (W54). Windows queues
// overlapped reads whatever this says.
tunables::Bool tunable_queued_reads{
    "io.queued_reads", false,
    "Linux: read_queued reads through the kernel's ring (io_uring), depth reads in flight, "
    "where the kernel allows one; off, pread in order"};

}  // namespace

bool queued_reads_ring_usable() noexcept {
#if ENGINE_IO_RING
  return ring_probe().usable;
#else
  return false;
#endif
}

bool read_queued(std::span<AsyncRangeRead> requests, u32 depth, ReadCompleted on_completed,
                 void* context, QueuedReadStats* stats) noexcept {
  const u32 n = static_cast<u32>(requests.size());
  if (stats != nullptr) *stats = QueuedReadStats{n, 0};
  if (n == 0) return true;
  depth = std::clamp<u32>(depth, 1, k_max_queue_depth);
  if (depth > n) depth = n;
  bool ok = true;
#if ENGINE_PLATFORM_WINDOWS
  depth = t_events.ensure(depth);
  if (depth == 0) {
    // No event could be made: read them one at a time, as `read_at` does with its own.
    for (u32 i = 0; i < n; ++i) {
      AsyncRangeRead& r = requests[i];
      if (!refuse(r)) r.status = r.file->read_at(r.offset, r.dst, r.bytes, r.read);
      ok = ok && r.complete();
      if (on_completed != nullptr) on_completed(context, i);
    }
    if (stats != nullptr) stats->most_in_flight = n > 0 ? 1 : 0;
    return ok;
  }
  QueueSlot slots[k_max_queue_depth];
  u32 issued = 0;
  u32 most = 0;
  for (; issued < depth; ++issued)
    issue(requests[issued], slots[issued], t_events.events[issued]);
  most = issued;
  for (u32 done = 0; done < n; ++done) {
    const u32 s = done % depth;
    collect(requests[done], slots[s]);
    ok = ok && requests[done].complete();
    if (on_completed != nullptr) on_completed(context, done);
    if (issued < n) {
      issue(requests[issued], slots[s], t_events.events[s]);
      ++issued;
    }
  }
  if (stats != nullptr) stats->most_in_flight = most;
#else
#if ENGINE_IO_RING
  // The switch, read once a group; then the process's probe, and the thread's ring (free, and as
  // deep as asked). Where any of them says no, the group is read as it always was.
  if (tunable_queued_reads.get() && ring_chosen() && !t_ring.busy && t_ring.ensure(depth))
    return read_queued_ring(t_ring, requests, depth, on_completed, context, stats);
#endif
  for (u32 i = 0; i < n; ++i) {
    AsyncRangeRead& r = requests[i];
    if (!refuse(r)) r.status = r.file->read_at(r.offset, r.dst, r.bytes, r.read);
    ok = ok && r.complete();
    if (on_completed != nullptr) on_completed(context, i);
  }
  if (stats != nullptr) stats->most_in_flight = 1;
#endif
  return ok;
}

Status read_file_range(std::string_view native_path, u64 offset, void* dst, u64 bytes,
                       u64& read_out) {
  read_out = 0;
  FileHandle file;
  const Status opened = file.open(native_path);
  if (opened != Status::Ok) return opened;
  return file.read_at(offset, dst, bytes, read_out);
}

}  // namespace engine::io
