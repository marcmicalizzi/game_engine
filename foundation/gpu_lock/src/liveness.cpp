// A holder that ends gives the card back (lock_file.h, "a holder that ends"; docs/subsystems/
// gpu_lock.md; roadmap T387): the mark a device hold keeps open, and what a waiter may conclude
// from it.
//
// Everything here leans on two things the operating system does, and on nothing this module
// computes: it lets go of a process's open files when the process ends, however it ends
// (Microsoft Learn, "Terminating a Process": "All kernel objects are closed"; flock(2): the lock
// goes when every descriptor of its open file description is closed), and it refuses an open
// (Windows) or a lock (flock) that conflicts with one somebody still has. No process id is looked
// up — an id comes back as another process — and no clock is read for the judgement.

#include "lock_file.h"

#include <core/time/time.h>
#include <foundation/gpu_lock/gpu_lock.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <random>
#include <string>
#include <string_view>

#if ENGINE_PLATFORM_WINDOWS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <cstdint>
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace engine::gpu_lock {

namespace fs = std::filesystem;

namespace {

// Which question a waiter asks of a mark, and so which waiters may judge it: one platform's mark
// is never judged by the other's rule (a lock directory seen from both sides of a virtual
// machine's shared folder), and a change to either rule takes a new name.
#if ENGINE_PLATFORM_WINDOWS
constexpr std::string_view k_kind = "windows-share-1";
#else
constexpr std::string_view k_kind = "flock-1";
#endif

// "p-" + pid, 10 digits + "-" + made at, Unix ms, 16 digits + "-" + 8 hex digits + ".alive". Fixed
// width and a closed alphabet: the name comes out of a file any tool may write, and it is opened
// and removed, so nothing that is not exactly this shape is ever taken for a mark.
constexpr usize k_mark_name_size = 2 + 10 + 1 + 16 + 1 + 8 + 6;

bool mark_name_ok(std::string_view name) {
  if (name.size() != k_mark_name_size || name.substr(0, 2) != "p-" || name[12] != '-' ||
      name[29] != '-' || name.substr(38) != ".alive") {
    return false;
  }
  auto all = [&](usize at, usize count, bool hex) {
    for (usize i = at; i < at + count; ++i) {
      const char c = name[i];
      const bool digit = c >= '0' && c <= '9';
      if (!digit && !(hex && c >= 'a' && c <= 'f')) return false;
    }
    return true;
  };
  return all(2, 10, false) && all(13, 16, false) && all(30, 8, true);
}

std::string mark_path(const std::string& lock_path, std::string_view name) {
  std::string path = alive_directory(lock_path);
  path.push_back('/');
  path.append(name);
  return path;
}

// What the system said when a mark was asked the waiter's question.
enum class Look : u8 {
  Missing,  // no file at the name
  Held,     // refused, because somebody has it open as a holder does
  Free,     // granted: nobody has it open that way
  Unsure,   // anything else: no rights, being deleted, an error with no meaning here
};

#if ENGINE_PLATFORM_WINDOWS

HANDLE as_handle(i64 raw) { return reinterpret_cast<HANDLE>(static_cast<intptr_t>(raw)); }
i64 as_raw(HANDLE handle) { return static_cast<i64>(reinterpret_cast<intptr_t>(handle)); }

// Which file a handle is: the volume's serial number and the file's index on it. A waiter compares
// what it opened with what the holder wrote, so a name that reaches a different file from where
// the waiter stands is never judged.
std::string identity_of(HANDLE handle) {
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(handle, &info)) return {};
  char text[64];
  std::snprintf(text, sizeof(text), "%08lx-%08lx%08lx",
                static_cast<unsigned long>(info.dwVolumeSerialNumber),
                static_cast<unsigned long>(info.nFileIndexHigh),
                static_cast<unsigned long>(info.nFileIndexLow));
  return std::string(text);
}

// The waiter's question: may this file be opened for writing? A holder has it open for reading
// and shares it for reading and deleting only, and "Creating and Opening Files" gives the answer
// for that pair: no second call that asks to write is valid, whoever makes it and in whatever
// order. The waiter's own handle shares everything, so it is in nobody's way for the instant it
// lives — except a child joining its parent's mark at that instant. It can be let in to be in the
// way only when nobody holds the file, so that parent is gone and this waiter is about to say so:
// the child's next try comes too late. A child started through platform::Process holds the mark
// from its birth and is not in this case; gpu_lock.md says which children are.
//
// FILE_READ_ATTRIBUTES is what identity_of asks with.
Look look_at(const std::string& path, std::string& id) {
  const HANDLE handle = ::CreateFileA(path.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    const DWORD error = ::GetLastError();
    if (error == ERROR_SHARING_VIOLATION) return Look::Held;
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return Look::Missing;
    return Look::Unsure;
  }
  id = identity_of(handle);
  (void)::CloseHandle(handle);
  return Look::Free;
}

// Opens a mark as a holder does: for reading, shared for reading (a joining child) and deleting
// (the maker's own removal of the name while it holds the file), never for writing.
//
// Two flags on the handle. Inherited: a child this process starts with its handles
// (platform::Process does) keeps the mark held for as long as it lives, whether or not it knows
// what a mark is. Protected from close: a stray CloseHandle of this number elsewhere in the
// process — a double close of a handle whose number came back — fails instead of making a live
// holder look ended.
i64 open_held(const std::string& path, bool create, std::string& id) {
  const HANDLE handle =
      ::CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                    create ? CREATE_NEW : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return -1;
  constexpr DWORD k_flags = HANDLE_FLAG_INHERIT | HANDLE_FLAG_PROTECT_FROM_CLOSE;
  (void)::SetHandleInformation(handle, k_flags, k_flags);
  id = identity_of(handle);
  return as_raw(handle);
}

// A close by somebody who does not know what the handle is. True when it closed.
bool close_stray(i64 raw) { return ::CloseHandle(as_handle(raw)) != 0; }

void close_raw(i64 raw) {
  (void)::SetHandleInformation(as_handle(raw), HANDLE_FLAG_PROTECT_FROM_CLOSE, 0);
  (void)::CloseHandle(as_handle(raw));
}

// Removes a name. True when the name is gone or going: deleted, or marked for deletion at the
// last close ("the file deletion does not occur until the last handle to the file is closed", and
// opens fail meanwhile), or not there.
bool remove_name(const std::string& path) {
  if (::DeleteFileA(path.c_str()) != 0) return true;
  const DWORD error = ::GetLastError();
  return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

#else

// The kernel this process runs on, as it names one boot of itself. Two processes that read the
// same value share one kernel, and so one table of flock locks; a container sees its host's.
std::string boot_id() {
  const int fd = ::open("/proc/sys/kernel/random/boot_id", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return {};
  char buffer[64] = {};
  const ssize_t n = ::read(fd, buffer, sizeof(buffer) - 1);
  (void)::close(fd);
  if (n <= 0) return {};
  std::string id(buffer, static_cast<usize>(n));
  while (!id.empty() && (id.back() == '\n' || id.back() == '\r' || id.back() == ' '))
    id.pop_back();
  return id;
}

// Which file a descriptor is: the kernel's boot, the device and the inode. Equal for two
// processes only when they share a kernel and reach the same inode through the same mounted file
// system, which is exactly when a flock one of them holds is visible to the other. Empty where
// there is no boot id to read (not Linux): no mark is made there.
std::string identity_of(int fd) {
  struct stat st{};
  if (::fstat(fd, &st) != 0) return {};
  std::string id = boot_id();
  if (id.empty()) return {};
  char text[64];
  std::snprintf(text, sizeof(text), "/%llx/%llx", static_cast<unsigned long long>(st.st_dev),
                static_cast<unsigned long long>(st.st_ino));
  id.append(text);
  return id;
}

// The waiter's question: may this file be locked exclusively, now? A holder has a shared flock on
// it, and a file never has both kinds at once (flock(2)); descriptors from separate opens are
// separate even inside one process. Granted, the lock is given straight back.
//
// "At its name" is asked after the lock is granted, not before: a holder that releases removes
// the name and then closes, so a waiter that opened the file a moment earlier is granted the lock
// on a file whose name is already gone, and that is a release, not an end. (Windows needs no such
// second look: there the open itself is refused until the holder's handle is closed, and by then
// the name cannot be opened.)
Look look_at(const std::string& path, std::string& id) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return errno == ENOENT ? Look::Missing : Look::Unsure;
  Look result = Look::Unsure;
  if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
    struct stat held{};
    struct stat named{};
    if (::fstat(fd, &held) != 0) {
      result = Look::Unsure;
    } else if (::stat(path.c_str(), &named) != 0) {
      result = errno == ENOENT ? Look::Missing : Look::Unsure;
    } else if (named.st_dev != held.st_dev || named.st_ino != held.st_ino) {
      result = Look::Missing;  // another file stands at the name: not the one that was locked
    } else {
      id = identity_of(fd);
      result = Look::Free;
    }
    (void)::flock(fd, LOCK_UN);
  } else if (errno == EWOULDBLOCK) {
    result = Look::Held;
  }
  (void)::close(fd);
  return result;
}

// Opens a mark as a holder does: a shared flock, on a descriptor every child keeps across exec
// (no O_CLOEXEC, on purpose). The child's copy is the same open file description and so the same
// lock: it goes when the last copy is closed, so a child keeps the mark held for as long as it
// lives, whether or not it knows what a mark is.
i64 open_held(const std::string& path, bool create, std::string& id) {
  const int flags = O_RDONLY | (create ? (O_CREAT | O_EXCL) : 0);
  const int fd = ::open(path.c_str(), flags, 0644);
  if (fd < 0) return -1;
  if (::flock(fd, LOCK_SH | LOCK_NB) != 0) {
    (void)::close(fd);
    if (create) (void)::unlink(path.c_str());
    return -1;
  }
  id = identity_of(fd);
  return static_cast<i64>(fd);
}

// A close by somebody who does not know what the descriptor is. True when it closed: nothing here
// can refuse it.
bool close_stray(i64 raw) { return ::close(static_cast<int>(raw)) == 0; }

void close_raw(i64 raw) { (void)::close(static_cast<int>(raw)); }

bool remove_name(const std::string& path) { return ::unlink(path.c_str()) == 0 || errno == ENOENT; }

#endif

// Removes the marks processes that are gone left behind: old, and free. A mark removed by mistake
// costs nothing but the early judgement — a lock that names a missing mark is waited out by its
// lease — so the sweep can never put two holders on the card.
void sweep(const std::string& directory) {
  std::error_code ec;
  const auto now = fs::file_time_type::clock::now();
  for (fs::directory_iterator it(fs::path(directory), ec), end; !ec && it != end;
       it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (!mark_name_ok(name)) continue;
    std::error_code time_ec;
    const auto written = fs::last_write_time(it->path(), time_ec);
    if (time_ec) continue;
    const i64 age_s = std::chrono::duration_cast<std::chrono::seconds>(now - written).count();
    if (age_s < k_alive_orphan_s) continue;
    const std::string path = directory + "/" + name;
    std::string id;
    if (look_at(path, id) == Look::Free) (void)remove_name(path);
  }
}

// Whether the lock names a mark this platform knows how to open.
bool names_a_mark(const detail::ParsedLock& lock) {
  return lock.readable && mark_name_ok(lock.alive) && lock.alive_kind == k_kind &&
         !lock.alive_id.empty();
}

bool may_judge(const detail::ParsedLock& lock, const Identity& self) {
  // A person's lock is never a tool's to break, and a mark on another host, or of another
  // platform's kind, is not one this process can ask the system about.
  return names_a_mark(lock) && lock.owner != "marc" && !lock.host.empty() && !self.host.empty() &&
         lock.host == self.host;
}

}  // namespace

std::string alive_directory(const std::string& lock_path) { return lock_path + ".alive"; }

HolderLife holder_life(const std::string& lock_path, const Identity& self) {
  std::string text;
  bool exists = false;
  if (!detail::read_text(lock_path, text, exists)) return HolderLife::Unknown;
  return detail::judge_holder(lock_path, detail::parse_lock(text), self);
}

namespace detail {

bool MarkHandle::make(const std::string& lock_path, u64 pid) {
  release();
  const std::string directory = alive_directory(lock_path);
  std::error_code ec;
  fs::create_directory(fs::path(directory), ec);
  if (!fs::is_directory(fs::path(directory), ec)) return false;
  sweep(directory);

  std::random_device entropy;
  char name[64];
  std::snprintf(name, sizeof(name), "p-%010llu-%016llu-%08x.alive",
                static_cast<unsigned long long>(pid % 10'000'000'000ull),
                static_cast<unsigned long long>(time::wall_unix_ms()),
                static_cast<unsigned>(entropy()));
  std::string path = directory + "/" + name;
  std::string id;
  const i64 raw = open_held(path, /*create=*/true, id);
  if (raw == k_no_handle) return false;
  // The waiter's own question, asked by the holder of itself before any lock names the mark: a
  // file system that would tell a waiter "free" while this process holds the file (one that keeps
  // no sharing modes, or emulates flock per process) says so here, and the hold goes on without a
  // mark. Nobody names this file yet, so closing it is nobody's false death.
  std::string seen;
  if (id.empty() || look_at(path, seen) != Look::Held) {
    (void)remove_name(path);
    close_raw(raw);
    return false;
  }
  raw_ = raw;
  made_ = true;
  path_ = std::move(path);
  mark_.name = name;
  mark_.kind.assign(k_kind);
  mark_.id = std::move(id);
  return true;
}

bool MarkHandle::join(const std::string& lock_path, const ParsedLock& lock) {
  release();
  // Fewer conditions than a judgement has: holding a mark is the safe direction, so a child that
  // could not judge its parent's lock (no host name in its environment) still holds it.
  if (!names_a_mark(lock)) return false;
  std::string path = mark_path(lock_path, lock.alive);
  std::string id;
  const i64 raw = open_held(path, /*create=*/false, id);
  if (raw == k_no_handle) return false;
  if (id != lock.alive_id) {
    close_raw(raw);
    return false;
  }
  raw_ = raw;
  made_ = false;
  path_ = std::move(path);
  mark_ = AliveMark{lock.alive, lock.alive_kind, lock.alive_id};
  return true;
}

void MarkHandle::release() noexcept {
  if (raw_ == k_no_handle) return;
  const i64 raw = raw_;
  raw_ = k_no_handle;
  // The name first, while the handle is open (lock_file.h's rule). A name that will not go leaves
  // the handle open until the process ends: held is the one answer that is never wrong about a
  // live process.
  const bool close_it = !made_ || remove_name(path_);
  made_ = false;
  mark_.name.clear();
  mark_.kind.clear();
  mark_.id.clear();
  path_.clear();
  if (close_it) close_raw(raw);
}

bool MarkHandle::still_held() const {
  if (raw_ == k_no_handle) return false;
  std::string id;
  return look_at(path_, id) == Look::Held;
}

void MarkHandle::abandon() noexcept {
  if (raw_ == k_no_handle) return;
  if (made_) (void)remove_name(path_);
  raw_ = k_no_handle;
  made_ = false;
  mark_ = AliveMark{};
  path_.clear();
}

bool MarkHandle::stray_close_for_test(bool past_the_protection) noexcept {
  if (raw_ == k_no_handle) return false;
  if (!past_the_protection) return close_stray(raw_);
  close_raw(raw_);
  return true;
}

HolderLife judge_holder(const std::string& lock_path, const ParsedLock& lock,
                        const Identity& self) {
  if (!may_judge(lock, self)) return HolderLife::Unknown;
  std::string id;
  switch (look_at(mark_path(lock_path, lock.alive), id)) {
    case Look::Held: return HolderLife::Alive;
    // Free, and the very file the holder named: every handle on it is closed, and its name was
    // never removed, which only the end of its maker's process leaves behind.
    case Look::Free: return id == lock.alive_id ? HolderLife::Ended : HolderLife::Unknown;
    case Look::Missing:
    case Look::Unsure: break;
  }
  return HolderLife::Unknown;
}

void remove_mark_of(const std::string& lock_path, const ParsedLock& lock) noexcept {
  if (!mark_name_ok(lock.alive)) return;
  const std::string path = mark_path(lock_path, lock.alive);
  std::string id;
  if (look_at(path, id) == Look::Free) (void)remove_name(path);
}

}  // namespace detail

}  // namespace engine::gpu_lock
