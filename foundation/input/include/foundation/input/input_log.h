#pragma once

// An input log and its replay (docs/plan/05-simulation.md §5.10: "input log + event log =>
// replay. CI runs replays and asserts identical persistent-state hashes").
//
// The file is JSON lines. The first line is a header; every line after it is one event as an
// array with the tick first, so the file sorts and diffs by tick and stays small:
//
//     {"columns":["tick","source","code","value","device"],"map":123456789,
//      "type":"engine.input.log","version":1}
//     [0,"key",26,1.0,0]
//     [4,"key",26,0.0,0]
//     [4,"gamepad_axis",0,0.5,0]
//
// The header's `map` is the ActionMap hash the log was recorded against. Replaying into a state
// whose map hashes differently is refused rather than silently reinterpreted: the same
// scancode means a different action, so the replay would diverge from the session it came from.
//
// A write that came from outside the session's own devices (roadmap T316: a tool that places the
// camera of a running viewer) is a line of its own, an object with one key, before the events of
// the tick the session took it at, in a log whose header says version 3:
//
//     {"outside":[4,1,[1.5,-0.1,2.25]]}
//
// the tick, a kind the recording application defines, and up to `k_outside_write_values` numbers
// (`OutsideWrite`, below). Like the session block, this module stores them and hands them back
// and never reads what they mean.
//
// A header may also carry a `session`: one JSON object the *recording application* owns — what
// it was drawing, where its camera started, the tick rate, the version of whatever it computes
// from the events — which this module stores and hands back without reading. It is how
// `engine-view --record-input` makes a log self-describing (docs/subsystems/apps.md) without the
// input module learning what a camera is. A log without one writes no key, so the line is
// byte-for-byte what it was before sessions existed and the device corpus stays canonical.
//
//     InputLog log;
//     log.set_map(map);
//     for (const RawEvent& e : events) log.record(e);
//     log.save("replays/run.jsonl");
//     ...
//     InputState fresh(map);
//     log.replay(fresh, SimTick{0}, SimTick{600}, {.on_tick = &check, .user = &expected});

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>
#include <core/time/time.h>
#include <foundation/input/input.h>
#include <foundation/io/vfs.h>

#include <atomic>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace engine::input {

// Bumped when the line format changes. A log from a newer version is refused. Version 2 (T216) is
// a journal's (`InputLogJournal`): version 1's lines and `{"through":<tick>}` lines between them.
// Version 3 (T316, 2026-12-23) is a log that holds an **outside write** (`OutsideWrite`): versions
// 1 and 2's lines and `{"outside":[...]}` lines among them, and in its header `"journal":true`
// when it is a journal, since the version no longer says which of the two it is.
// `save` still writes version 1 for a log that holds no outside write, so a log saved whole is
// the bytes it always was, and a journal opened for a session that takes none is version 2's.
//
// **What a bump owes the save** (T216's review, L3): `k_log_version` is what the loader reads and
// `k_saved_log_version` what `save` writes (the save corpus pins the second). A change to the
// lines `save` writes bumps `k_saved_log_version` too, with a migration row in the save table; a
// change to the journal's lines alone (through lines and what follows them) bumps this one only.
//
// **Why version 3 did not move the saved version** (T316): `save` writes the new line, and
// version 3 in the header with it, only for a log that holds an outside write; a log with none
// is written by the code and to the bytes it was, which `outside_write_tests.cpp` pins against
// the committed recordings. Nothing records an outside write into a save's player log today. The
// row that first does owes the save table its row: a save's manifest names
// `k_saved_log_version` for a log it holds, and would be naming the wrong one.
inline constexpr u32 k_log_version = 3;
inline constexpr u32 k_saved_log_version = 1;
inline constexpr u32 k_journal_log_version = 2;        // a journal with no outside write (T216)
inline constexpr u32 k_outside_write_log_version = 3;  // the first that holds an outside write
static_assert(k_saved_log_version <= k_log_version,
              "input log: a save may not write a version the loader refuses");
static_assert(k_journal_log_version <= k_log_version &&
                  k_outside_write_log_version <= k_log_version,
              "input log: a journal may not write a version the loader refuses");
inline constexpr const char* k_log_type = "engine.input.log";

// The most ticks from a loaded log's first event to its last (T190): seven days at the 240 Hz a
// session ticks at by default (7 x 86,400 x 240). A replay walks every tick of its range, the
// empty ones too, so the span is work a file chooses; `load` refuses a longer one by name. The
// committed recordings span under 600.
inline constexpr u64 k_max_log_tick_span = 145'152'000;

// **A write that came from outside** (roadmap T316; docs/subsystems/input.md, "A write from
// outside"): something other than a device changed the session at a tick's boundary, and a replay
// has to make the same change at the same tick or it is not the session. The first is a tool
// placing a running viewer's camera (`camera.set` and `camera.teleport`, docs/subsystems/apps.md).
// `kind` is the recording application's own number and `values` its own numbers, `count` of them;
// this module orders the entry by its tick, writes it, reads it back to the same bits and never
// learns what it means, as with the header's session block.
//
// **Why twelve numbers, and why doubles.** The largest write the viewer takes is a camera's: a
// position and a look-at target, each three f64 (a world position is f64 on the processor,
// ADR-0053), a yaw, a pitch, a field of view and a near plane (f32, each exact as a double), and a
// flag for whether the target is given: eleven. Twelve is that with one to spare, and makes the
// entry 112 bytes with no padding. A double holds every one of them exactly; a write that needs
// more is two entries at one tick, which replay in the order they were recorded.
//
// **Within a tick an outside write comes before the tick's events**: the session takes it at a
// frame's boundary, before it feeds the ticks of that frame, so the entry is stamped with the
// first tick fed after it and a replay hands it over before that tick begins. Two at one tick are
// handed over in the order they were recorded.
inline constexpr u32 k_outside_write_values = 12;
struct OutsideWrite {
  SimTick tick{0};
  u32 kind = 0;   // the recording application's; any 32-bit number
  u32 count = 0;  // how many of `values` the entry holds, at most k_outside_write_values
  f64 values[k_outside_write_values] = {};  // finite; zero past `count`

  bool operator==(const OutsideWrite&) const = default;
};

// What `record_outside` and a journal's append hold an entry to: `count` within the payload and
// every value of it finite (a NaN or an infinity has no spelling the loader takes, and one such
// line would make the whole log unloadable).
bool outside_write_valid(const OutsideWrite& write) noexcept;

// Called after every tick of a replay, with the state the tick ended in. Declared at namespace
// scope because a nested struct's default member initializers cannot serve as a default argument
// inside the enclosing class (GCC and Clang reject it).
using ReplayTickFn = void (*)(void* user, SimTick tick, const InputState& state);
struct ReplayOptions {
  ReplayTickFn on_tick = nullptr;
  void* user = nullptr;
};

// The tick loop a replay runs, for a caller that feeds a few ticks at a time — a frame's worth —
// rather than a whole log in one call: for every tick from `from` to `to` inclusive, `begin_tick`,
// every event of `events` stamped with that tick, `end_tick`, then `on_tick`. `events` must be in
// tick order; the search starts at `cursor`, skips anything stamped before `from`, and the return
// value is the index of the first event not fed, which is the next call's `cursor`. Nothing is fed
// when `to < from`.
//
// `InputLog::replay` is this function over the log's events, and a live session that stamps its
// events with the tick they will be fed at can call it on its own pending batch — which is how
// `engine-view --interactive` guarantees that a session and its replay run the same loop, not two
// loops that were meant to agree (docs/subsystems/apps.md, "The replay guarantee").
u32 feed_ticks(InputState& state, std::span<const RawEvent> events, u32 cursor, SimTick from,
               SimTick to, const ReplayOptions& options = {});

// **The same loop over a log that holds outside writes** (T316). Before each tick begins, every
// entry of `outside` stamped with that tick is handed to `visitor.on_write`, in recorded order;
// then the tick runs as above. Both spans are in tick order and each has its own cursor; entries
// and events stamped before `from` are skipped, and the return value is the pair of cursors for
// the next call. With no `on_write` the entries are passed over and the states are those of the
// call above. Nothing is kept: the function pointer and its context are the call's, there is no
// listener and no thread, and the caller applies the write (the camera, the teleport) itself.
using OutsideWriteFn = void (*)(void* user, const OutsideWrite& write);
struct OutsideVisitor {
  OutsideWriteFn on_write = nullptr;
  void* user = nullptr;
};
struct ReplayCursor {
  u32 event = 0;
  u32 outside = 0;
};
ReplayCursor feed_ticks(InputState& state, std::span<const RawEvent> events,
                        std::span<const OutsideWrite> outside, ReplayCursor cursor, SimTick from,
                        SimTick to, const OutsideVisitor& visitor,
                        const ReplayOptions& options = {});

class InputLog {
 public:
  InputLog() = default;

  // The map the events are being recorded against; its hash goes in the header.
  void set_map(const ActionMap& map) noexcept { map_hash_ = map.hash(); }
  void set_map_hash(u64 value) noexcept { map_hash_ = value; }
  u64 map_hash() const noexcept { return map_hash_; }

  // The recording application's own header block (see the file comment): an object, or null for
  // none. Saved under `session` and loaded back as it was; this module never reads it.
  void set_session(JsonValue session) { session_ = std::move(session); }
  const JsonValue& session() const noexcept { return session_; }

  // The refusal `replay` makes, on its own: false, with both hashes in `error`, when `state` has
  // no map or its map hashes differently from the one this log was recorded against. A caller
  // that feeds the log a frame at a time through `feed_ticks` checks this once, before the first.
  bool check_map(const InputState& state, std::string* error = nullptr) const;

  // Appends. Ticks must not go backwards; replay walks the events with a single cursor.
  void record(const RawEvent& event);
  // Appends an outside write (T316; `OutsideWrite`, above), stamped by the caller with the tick
  // the session took it at. False, and nothing appended, for an entry `outside_write_valid`
  // refuses: its numbers came through a socket, so that is a refusal and never an assert. Ticks
  // must not go backwards among the outside writes; the events' ticks are their own run, and the
  // two are merged by tick when the log is saved or replayed. The values past `count` are stored
  // as zero.
  [[nodiscard]] bool record_outside(const OutsideWrite& write);
  // Events and outside writes both.
  void clear() noexcept;
  std::span<const RawEvent> events() const noexcept { return {events_.data(), events_.size()}; }
  std::span<const OutsideWrite> outside_writes() const noexcept {
    return {outside_.data(), outside_.size()};
  }
  // The events' count and whether there are none; an outside write is not an event.
  u32 size() const noexcept { return events_.size(); }
  bool empty() const noexcept { return events_.empty(); }
  // The range of ticks the log covers, events and outside writes; from > to when it has neither.
  SimTick first_tick() const noexcept;
  SimTick last_tick() const noexcept;
  // A journal's last `through` line: the tick its recorder had reached when it last wrote, past
  // the last event when nothing was pressed since (T216). Zero for a log saved whole, which has
  // none; `has_through` tells the two apart.
  SimTick through() const noexcept { return through_; }
  bool has_through() const noexcept { return has_through_; }

  // **A journal's torn tail** (T216's review, M1; input.md, "A journal"). A process that ends in
  // the middle of an append leaves a last line cut, or events with no through line after them. A
  // version-2 log loads to its last whole through line and drops the rest: the unterminated or
  // unparsable last line and every event after that through line, which the session had not yet
  // vouched for. What was dropped is here, and the load logs it once by name (`input.log`, "input
  // log: a journal's torn tail was dropped", with the path and these fields). A version-1 log is
  // a whole save and stays strict: a cut line refuses it.
  struct DroppedTail {
    bool dropped = false;
    SimTick through{0};  // the last whole through tick (zero with none), where a replay stops
    u64 events = 0;      // whole events after it, dropped
    u64 bytes = 0;       // the bytes after that line, dropped
    u64 outside = 0;     // whole outside writes after it, dropped (T316)
  };
  const DroppedTail& dropped_tail() const noexcept { return dropped_; }

  io::Status save(std::string_view native_path) const;
  // Replaces the log's contents. On failure the log is left empty and `error` says why.
  io::Status load(std::string_view native_path, std::string* error = nullptr);

  using TickFn = ReplayTickFn;

  // Feeds the recorded events into `state` tick by tick, from `from` to `to` inclusive,
  // including the ticks with no events (the state still ages: a press stops being new).
  // False, with a message, when the state has no map or its map hashes differently.
  bool replay(InputState& state, SimTick from, SimTick to, const ReplayOptions& options = {},
              std::string* error = nullptr) const;
  // The same, with the log's outside writes handed to `visitor` before the tick each is stamped
  // with begins (`feed_ticks`' second form).
  bool replay(InputState& state, SimTick from, SimTick to, const OutsideVisitor& visitor,
              const ReplayOptions& options = {}, std::string* error = nullptr) const;

 private:
  void forget() noexcept;

  Vector<RawEvent> events_;
  Vector<OutsideWrite> outside_;
  u64 map_hash_ = 0;
  JsonValue session_;
  SimTick through_{0};
  bool has_through_ = false;
  DroppedTail dropped_;
};

// **A recording that reaches the disk as it is made** (roadmap T216; docs/subsystems/input.md,
// "A journal"). A live session holds its `InputLog` in memory and saves it whole at its end; a
// process that dies first took the whole log with it, which is what happened to the owner's walk
// of 2026-11-22. A journal is the same file written as it goes: the header when the session starts
// (version 2), then every `append` the events recorded since the last and one `{"through":<tick>}`
// line naming the tick the session had reached, so a replay of a journal runs to that tick
// (`InputLog::through`) even when nothing was pressed after the last event.
//
//     {"columns":[...],"map":123,"session":{...},"type":"engine.input.log","version":2}
//     [0,"key",26,1.0,0]
//     {"through":240}
//     [252,"key",26,0.0,0]
//     {"through":480}
//
// A journal opened for a session that can take a write from outside is version 3, its header
// carrying `"journal":true`, with `{"outside":[...]}` lines among the events (T316).
//
// **What an append costs.** No allocation: each line is formatted into a stack buffer and written
// through the file the journal holds open, then flushed to the OS, so a process that dies after
// `append` returns loses none of it (the OS's cache holds it; a machine that loses power may). The
// file is opened once, by `open`, and closed by `close` or the destructor; `InputLog::save` to the
// same path replaces it whole once it is closed, which is how a session's normal end leaves the
// version-1 bytes it always left.
class InputLogJournal {
 public:
  InputLogJournal() = default;
  ~InputLogJournal();
  ENGINE_NON_COPYABLE(InputLogJournal);

  // Creates (or truncates) the file and writes the header: the map's hash and the recording
  // application's session block, as `InputLog::save` writes them, at version 2. With
  // `outside_writes` (T316: the session can take a write from outside, which its host knows when
  // it starts) the header is version 3 and says `"journal":true`, so a build from before outside
  // writes refuses the file by its version instead of misreading a line; without it the journal
  // is the bytes it always was, and an append that carries an outside write is refused.
  io::Status open(std::string_view native_path, u64 map_hash, const JsonValue& session,
                  bool outside_writes = false);
  // Writes `events` (in tick order, ticks not before the last append's) and a through line.
  io::Status append(std::span<const RawEvent> events, SimTick through) noexcept;
  // The same with the outside writes taken since the last append (in tick order): the two runs
  // are written merged by tick, a tick's outside writes before its events, as `save` writes them.
  // An entry `outside_write_valid` refuses, or any entry in a journal opened without
  // `outside_writes`, refuses the append before a byte of it is written; the journal stays good.
  io::Status append(std::span<const RawEvent> events, std::span<const OutsideWrite> outside,
                    SimTick through) noexcept;
  void close() noexcept;
  // **Taken by a session's end** (T216's review, H1): closes the journal for good. `open` refuses
  // from then on, so a recorder that steps once more cannot reopen the path — an open truncates —
  // over the whole log the session's end is writing there, or over the journal it left standing.
  // Set before the close, and read by the recorder (`taken`) before it opens or appends.
  void take() noexcept;
  bool taken() const noexcept { return taken_.load(std::memory_order_acquire); }
  bool is_open() const noexcept { return file_ != nullptr; }
  // What has been written: events and through lines, and the last tick a through line named.
  u64 events_written() const noexcept { return events_written_; }
  u64 outside_written() const noexcept { return outside_written_; }
  u64 appends() const noexcept { return appends_; }
  SimTick through() const noexcept { return through_; }

 private:
  void* file_ = nullptr;  // a std::FILE*
  u64 events_written_ = 0;
  u64 outside_written_ = 0;
  u64 appends_ = 0;
  SimTick through_{0};
  bool failed_ = false;
  bool outside_writes_ = false;
  std::atomic<bool> taken_{false};
};

}  // namespace engine::input
