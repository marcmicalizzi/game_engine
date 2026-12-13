// The side files' lock, ids and reads (side_file.h; protocol.md, "Two hosts, one side file").
#include "strict_json.h"

#include <core/platform/random.h>
#include <core/platform/thread.h>
#include <core/time/time.h>
#include <domain/doc/document_store.h>
#include <domain/protocol/side_file.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <span>

#if ENGINE_PLATFORM_WINDOWS
// The operating system's own file lock is the point of this file: `LockFileEx` here, `flock`
// below; the standard library has neither.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace engine::protocol {

namespace {

std::filesystem::path native_of(std::string_view utf8) {
  return std::filesystem::path(
      std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

// A wait that starts short, since nearly every holder lets go within a millisecond or two, and
// grows to a few looks a frame for a holder that is saving a large document.
u32 next_pause(u32 pause_ms) noexcept { return pause_ms >= 16 ? 16 : pause_ms * 2; }

// `detail::queue_side_file_ids_for_test`: the next draws, in order, before any random one.
std::atomic<u64> g_queued_ids[2];  // zero: none (C++20 value-initializes an atomic)

u64 queued_id() noexcept {
  for (std::atomic<u64>& queued : g_queued_ids) {
    const u64 id = queued.exchange(0);
    if (id != 0) return id;
  }
  return 0;
}

}  // namespace

bool SideFileLock::acquire(std::string_view native_path, i64 timeout_ms, std::string& message) {
  release();
  std::string lock_path(native_path);
  lock_path += ".lock";
  const std::filesystem::path path = native_of(lock_path);
  const i64 deadline = time::monotonic_ns() + (timeout_ms > 0 ? timeout_ms : 0) * 1'000'000;
  u32 pause_ms = 1;
#if ENGINE_PLATFORM_WINDOWS
  for (;;) {
    // Every sharing mode, so that a reader of the lock file, a second holder's open and a scanner
    // all open it; the lock is the byte range, not the handle's exclusivity.
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD failure = 0;
    if (h == INVALID_HANDLE_VALUE) {
      failure = GetLastError();
      if (failure != ERROR_SHARING_VIOLATION && failure != ERROR_ACCESS_DENIED) {
        message = lock_path + ": cannot be opened (Windows error " + std::to_string(failure) + ")";
        return false;
      }
    } else {
      OVERLAPPED at = {};
      if (LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at)) {
        handle_ = h;
        return true;
      }
      failure = GetLastError();
      CloseHandle(h);
      if (failure != ERROR_LOCK_VIOLATION && failure != ERROR_IO_PENDING) {
        message = lock_path + ": cannot be locked (Windows error " + std::to_string(failure) + ")";
        return false;
      }
    }
    if (time::monotonic_ns() >= deadline) break;
    platform::sleep_ms(pause_ms);
    pause_ms = next_pause(pause_ms);
  }
#else
  const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
  if (fd < 0) {
    message = lock_path + ": cannot be opened (" + std::strerror(errno) + ")";
    return false;
  }
  // `flock` locks belong to the open file description, so two opens in one process exclude each
  // other as two processes do (a POSIX record lock would not: it is the process's).
  for (;;) {
    if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
      fd_ = fd;
      return true;
    }
    if (errno != EWOULDBLOCK && errno != EINTR) {
      message = lock_path + ": cannot be locked (" + std::strerror(errno) + ")";
      ::close(fd);
      return false;
    }
    if (time::monotonic_ns() >= deadline) break;
    platform::sleep_ms(pause_ms);
    pause_ms = next_pause(pause_ms);
  }
  ::close(fd);
#endif
  message = lock_path + ": another host process has held it for " + std::to_string(timeout_ms) +
            " ms; try again, and if it stays held, find the host that has stopped";
  return false;
}

void SideFileLock::release() noexcept {
#if ENGINE_PLATFORM_WINDOWS
  if (handle_ == nullptr) return;
  OVERLAPPED at = {};
  (void)UnlockFileEx(static_cast<HANDLE>(handle_), 0, 1, 0, &at);
  CloseHandle(static_cast<HANDLE>(handle_));
  handle_ = nullptr;
#else
  if (fd_ < 0) return;
  (void)::flock(fd_, LOCK_UN);
  ::close(fd_);
  fd_ = -1;
#endif
}

bool SideFileLock::held() const noexcept {
#if ENGINE_PLATFORM_WINDOWS
  return handle_ != nullptr;
#else
  return fd_ >= 0;
#endif
}

bool lock_side_file(const io::Vfs& vfs, std::string_view path, SideFileLock& lock,
                    RpcError& error) {
  std::string native;
  const io::Status s = vfs.resolve(path, native, /*for_write=*/true);
  if (s != io::Status::Ok) {
    error = make_error(codes::k_io_error, std::string(path) + ": " + io::status_name(s));
    return false;
  }
  // The lock file is beside the side file, in the document's directory, which a document that
  // exists always has.
  if (const io::Status made = io::make_directories(io::parent_path(native));
      made != io::Status::Ok) {
    error = make_error(codes::k_io_error, std::string(path) + ": " + io::status_name(made));
    return false;
  }
  std::string message;
  if (!lock.acquire(native, k_side_file_lock_timeout_ms, message)) {
    error = make_error(codes::k_io_error, std::move(message));
    return false;
  }
  return true;
}

namespace {

// 64 random bits: the system's secure source, or with none the clock and the process's address
// space, which are still different in every process, all an id here needs.
u64 random_bits() noexcept {
  u8 bytes[8] = {};
  u64 bits = 0;
  if (platform::secure_random(std::span<u8>(bytes, sizeof(bytes)))) {
    for (const u8 b : bytes)
      bits = (bits << 8) | b;
    return bits;
  }
  return (static_cast<u64>(time::monotonic_ns()) * 0x9E3779B97F4A7C15ull) ^
         static_cast<u64>(time::wall_unix_ms()) ^
         static_cast<u64>(reinterpret_cast<std::uintptr_t>(&bits));
}

}  // namespace

u64 fresh_side_file_id(bool (*taken)(const void* context, u64 id), const void* context) {
  constexpr u64 k_range = u64{1} << 53;
  for (;;) {
    // A case's own draw first (`detail::queue_side_file_ids_for_test`), held to the same test.
    u64 id = queued_id();
    if (id == 0) id = random_bits();
    id %= k_range;
    if (id == 0 || (taken != nullptr && taken(context, id))) continue;
    return id;
  }
}

u64 fresh_side_file_id_above(u64 floor) {
  constexpr u64 k_top = (u64{1} << 53) - 1;
  if (floor >= k_top) return 0;
  const u64 room = k_top - floor;
  const u64 span = room < k_side_file_id_span ? room : k_side_file_id_span;
  // A case's own draws first (`detail::queue_side_file_ids_for_test`), each held to the window: one
  // at or below the floor is refused, as an id the table once held is.
  for (u64 id = queued_id(); id != 0; id = queued_id()) {
    if (id > floor && id - floor <= span) return id;
  }
  return floor + 1 + random_bits() % span;
}

namespace detail {

bool read_side_json(const io::Vfs& vfs, std::string_view path, JsonValue& value, bool& present,
                    RpcError& error) {
  value = JsonValue();
  std::string text;
  const io::Status s = vfs.read(path, text);
  present = s == io::Status::Ok;
  if (s == io::Status::NotFound) return true;
  if (s != io::Status::Ok) {
    error = make_error(codes::k_io_error, std::string(path) + ": " + io::status_name(s));
    return false;
  }
  // Strictly (strict_json.h): a ledger item, a lease or a transaction given one key twice is not a
  // file any host wrote, and is refused whole rather than read by the key's order.
  if (const JsonParseResult r = parse_strict_json(text, value); !r.ok) {
    error = make_error(codes::k_io_error, std::string(path) + ": " + strict_json_error(r));
    return false;
  }
  return true;
}

namespace {
std::atomic<u32> g_fail_writes{0};  // fail_next_side_writes_for_test
}  // namespace

void fail_next_side_writes_for_test(u32 count) noexcept { g_fail_writes.store(count); }

void queue_side_file_ids_for_test(u64 first, u64 second) noexcept {
  g_queued_ids[0].store(first);
  g_queued_ids[1].store(second);
}

bool write_side_json(const io::Vfs& vfs, std::string_view path, const JsonValue& value,
                     RpcError& error) {
  for (u32 n = g_fail_writes.load(); n > 0;) {
    if (g_fail_writes.compare_exchange_weak(n, n - 1)) {
      error = make_error(codes::k_io_error, std::string(path) + ": failed for the test");
      return false;
    }
  }
  std::string text = write_json(value);
  text.push_back('\n');
  std::string message;
  if (!doc::DocumentStore::write_side_file(vfs, path, text, &message)) {
    error = make_error(codes::k_io_error, std::move(message));
    return false;
  }
  return true;
}

bool map_side_json(const schema::TypeInfo& type, void* object, void (*reset)(void* object),
                   const JsonValue& value, std::string_view path, RpcError& error) {
  std::string first;
  for (u16 version = type.version; version >= 1; --version) {
    reset(object);
    schema::ReadContext ctx;
    const bool read = version == type.version
                          ? schema::from_json(type, object, value, ctx)
                          : schema::from_json_versioned(type, object, value, version, ctx);
    if (read) return true;
    if (version == type.version) {
      first = "invalid";
      if (!ctx.diagnostics.empty()) first += ": " + ctx.diagnostics[0].message;
    }
  }
  reset(object);
  error = make_error(codes::k_io_error, std::string(path) + ": " + first);
  return false;
}

}  // namespace detail

}  // namespace engine::protocol
