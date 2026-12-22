#pragma once

// The file operations the protocol rests on, shared by the harness's lease (gpu_lock.cpp) and
// the device hold (device_hold.cpp). Internal to the module.

#include <core/base/types.h>
#include <foundation/gpu_lock/gpu_lock.h>

#include <string>
#include <string_view>

namespace engine::gpu_lock::detail {

// getenv, spelled the way MSVC compiles without a deprecation warning.
std::string environment(const char* name);
// Sets a variable in this process's environment, where the children it starts from now on
// inherit it (the C runtime's copy and, on Windows, the OS block CreateProcess hands a child).
// An empty value removes it.
void set_environment(const char* name, const std::string& value);

u64 current_pid() noexcept;
std::string current_host();
// This executable's full path, forward slashes; empty when the OS will not say.
std::string executable_path();

// Reads the whole file. False when it does not exist (`exists` false) or cannot be opened now
// (`exists` true: a writer has it exclusively, which is what "being written" looks like).
bool read_text(const std::string& path, std::string& out, bool& exists);

// Create-new, or nothing: the atomic step the protocol rests on.
enum class CreateResult : u8 { Created, Exists, Failed };
CreateResult create_exclusive(const std::string& path, std::string_view body);

// Writes `body` beside `path` and moves it over, so a reader sees the old file or the new one.
bool replace_atomically(const std::string& path, std::string_view body);

// Breaks the lock whose bytes were `judged`, and only that one (moved aside, compared, deleted,
// or put back when somebody replaced it in between).
bool break_stale(const std::string& path, const std::string& judged);

// Deletes a file, retrying for a second: on Windows a reader that has it open without
// FILE_SHARE_DELETE — every other tool's poll, for the moment it reads — makes the delete fail,
// and a release that gave up there would leave the GPU spoken for until the lease ran out.
bool remove_file(const std::string& path);

// Appends one line to a file, in one write, so lines from several processes do not interleave.
void append_line(const std::string& path, std::string_view line);

struct ParsedLock {
  bool readable = false;
  std::string owner;
  std::string purpose;
  std::string started;
  std::string expires;
  std::string host;
  u64 pid = 0;
  // The holder's mark ("a holder that ends", below): its file's name in `<lock>.alive`, which
  // platform's kind of mark it is, and which file the system said it was to the process that made
  // it. All empty in a lock written by anything that keeps no mark.
  std::string alive;
  std::string alive_kind;
  std::string alive_id;
};
ParsedLock parse_lock(std::string_view text);

// What a holder writes into its lock about the mark it keeps open: ParsedLock's three fields.
struct AliveMark {
  std::string name;
  std::string kind;
  std::string id;
};

// The protocol's JSON object (the fields GPU-LOCK.md names; readers look them up by name). With a
// mark, three more fields after them (`alive`, `alive_kind`, `alive_id`), which a reader that does
// not know them never asks for.
std::string lock_body(std::string_view owner, std::string_view purpose, u64 pid,
                      std::string_view started, i64 expires_unix_s, std::string_view host,
                      const AliveMark* mark = nullptr);

// ---- a holder that ends (docs/subsystems/gpu_lock.md, "A holder that ends gives the card back";
// roadmap T387) -----------------------------------------------------------------------------------
//
// A mark is an empty file in `<lock path>.alive` that its maker keeps open, in a way the system
// itself undoes when the process ends however it ends: on Windows a handle whose sharing mode
// refuses every writer, elsewhere a shared flock(2). The lock's body names it. A waiter at the
// head of the line asks the system the one question it answers without a process id or a clock —
// may this file be opened for writing (Windows), may it be locked exclusively (flock) — and a yes
// for a mark that is still at its name says that every handle on it is closed.
//
// **The rule the judgement rests on: a mark's handle is closed only after the mark's name has been
// removed while the handle was still open, or by the system when the process ends.** A mark whose
// name cannot be removed is kept open for the life of the process. So a mark that is at its name,
// that nobody holds, and that is the file its maker said it was, belongs to a process that is
// gone; a release, which removes the name first, is never mistaken for a death.
//
// The rule is about every close in the process, not only this class's: a bug elsewhere that closes
// a handle twice can hit the mark's number. On Windows the handle refuses such a close; on both
// systems the holder asks at each refresh of its lease whether the mark is still held and, if it is
// not, drops it and writes the lock without the three fields, so that a waiter falls back to the
// lease. What is left is the time from such a close to the next refresh.
//
// A mark's handle is inherited by the processes its holder starts, so a mark stays held while any
// child that took its parent's handles lives.
//
// One object is a mark this process made (and names in its lock) or a mark of its parent's that it
// joined (opened the same shared way, so the mark stays held while a child that uses the card on
// the dead parent's hold still lives).
class MarkHandle {
 public:
  MarkHandle() noexcept = default;
  ~MarkHandle() { release(); }
  MarkHandle(const MarkHandle&) = delete;
  MarkHandle& operator=(const MarkHandle&) = delete;

  // Makes a mark for the lock at `lock_path` and holds it. False — and then the hold names no
  // mark and is waited out by its lease, as every hold was — when the directory cannot be made,
  // the file cannot be created, the system will not say which file it is, or **the question a
  // waiter will ask does not get the answer "held" from this process itself** (a file system that
  // does not keep sharing modes or locks). Also removes marks left by processes that are gone
  // (older than k_alive_orphan_s, and free).
  bool make(const std::string& lock_path, u64 pid);
  // Opens the mark `lock` names and holds it beside its maker. False when the lock names none of
  // this platform's kind, or it is gone, or it is not the file named.
  bool join(const std::string& lock_path, const ParsedLock& lock);
  // A mark this process made: its name is removed, then the handle is closed — or kept for the
  // life of the process when the name could not be removed. A joined mark: closed. Idempotent.
  void release() noexcept;

  // The waiter's question asked of this object's own mark: false when the system would no longer
  // answer "held", so the handle was closed behind this object's back (or the name was removed).
  bool still_held() const;
  // For a mark that is no longer held: its name is removed, so that nobody can judge it from here
  // on, and the handle is forgotten and never closed, since its number may be somebody else's now.
  void abandon() noexcept;
  // The module's tests only: closes the handle as a bug elsewhere would, and says whether that
  // closed it (on Windows the protection refuses it) — or, past the protection, for good.
  bool stray_close_for_test(bool past_the_protection) noexcept;

  bool made() const noexcept { return raw_ != k_no_handle && made_; }
  bool joined() const noexcept { return raw_ != k_no_handle && !made_; }
  const AliveMark& mark() const noexcept { return mark_; }

 private:
  static constexpr i64 k_no_handle = -1;
  AliveMark mark_;
  std::string path_;
  i64 raw_ = k_no_handle;  // a HANDLE or a file descriptor
  bool made_ = false;
};

// What a waiter may conclude from the bytes it read at `lock_path` (parsed into `lock`): `Ended`
// only when the lock names a mark of this platform's kind, on this host, by a well-formed name,
// that is at its name, that nobody holds, and that is the file the holder said it was. `Alive`
// when somebody holds it. `Unknown` for everything else — no mark, another host, another
// platform's kind, a mark that is gone or cannot be opened, a person's lock — and a caller treats
// `Unknown` as it treats `Alive`: the lease decides, as it always did. Never waits, never writes.
HolderLife judge_holder(const std::string& lock_path, const ParsedLock& lock, const Identity& self);

// After a verified break of the lock whose bytes parsed into `lock`: removes the mark it named,
// if it is well-formed, at its name and free. Best effort; a mark left behind is swept later.
void remove_mark_of(const std::string& lock_path, const ParsedLock& lock) noexcept;

// The module's tests only: MarkHandle::stray_close_for_test on this process's own hold.
bool stray_close_of_the_holds_mark_for_test(bool past_the_protection) noexcept;

// While a hold is armed, SIGINT and SIGTERM delete its file before the process dies, as long as
// its lease has not run out (after that the file may be somebody else's). One file at a time: a
// process holds the lock through one path.
void arm_signal_release(const std::string& path, i64 expires_unix_s);
void update_signal_expiry(i64 expires_unix_s);
void disarm_signal_release();
// What that handler does to the file, on its own (roadmap T397): one delete of the path the hold
// copied into a fixed buffer when it took the lock, while its lease has not run out, and at most
// once a hold. No allocation of this module's, no mutex, no wait, no second try. Nothing when no
// hold of this process wrote the lock.
void delete_armed_lock() noexcept;

// Wall-clock Unix seconds.
i64 now_unix_s();

// ---- the line (gpu_lock.h, "the line") --------------------------------------------------------

// Where a ticket stands at one look.
struct LinePlace {
  bool lined = false;  // false: this process has no ticket (the line's directory cannot be made)
  u32 ahead = 0;       // live tickets before this one; 0 is "try the lock"
  u32 waiting = 0;     // live tickets, this one included
  Waiter first;        // the head of the line when ahead > 0
};

// One ask's place in the line. Entered once, looked at from the loop that tries the lock (which
// is also what keeps it alive), and left when the lock is taken or the ask ends.
class Ticket {
 public:
  Ticket() noexcept = default;
  ~Ticket() { leave(); }
  Ticket(const Ticket&) = delete;
  Ticket& operator=(const Ticket&) = delete;

  // Writes the ticket. False when the line's directory cannot be made or written: the caller
  // then asks as a tool without tickets does, which is the protocol as it was.
  bool enter(const std::string& lock_path, const Identity& self, std::string_view purpose,
             i64 declared_s, i64 ticket_lease_s);
  // Refreshes this ticket when a third of its lease has gone (or it was removed while this
  // process stalled), removes the dead tickets it sees, and says where this one stands.
  LinePlace look();
  void leave() noexcept;
  bool entered() const noexcept { return entered_; }

 private:
  bool write(i64 now_s);

  std::string directory_;
  std::string name_;
  std::string path_;
  std::string owner_;
  std::string purpose_;
  std::string host_;
  u64 pid_ = 0;
  i64 arrived_ms_ = 0;
  i64 declared_s_ = 0;
  i64 lease_s_ = 0;
  i64 refresh_at_s_ = 0;
  bool entered_ = false;
};

// Whether nobody is waiting: no live ticket in the lock's line (the dead ones it finds are
// removed). An ask that finds the line empty tries the lock without a ticket — nobody is there to
// be passed — and takes one only if that fails, so an uncontended take writes no file but the
// lock's own (and its mark, where the hold keeps one).
bool line_is_empty(const std::string& lock_path, i64 ticket_lease_s);

// "first of 3 in the line", or "behind 2 of the 4 in the line, first 'owner' (pid 1): purpose,
// waiting 12 s"; empty when the process has no ticket.
std::string describe_place(const LinePlace& place, i64 now_unix_ms);

}  // namespace engine::gpu_lock::detail
